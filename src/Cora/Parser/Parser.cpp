/**
 * @file Parser.cpp
 * @brief Implements the recursive-descent parser, Pratt expression parsing,
 *        import-target parsing, literal decoding, error recovery, and
 *        top-level declaration ranges.
 *
 * The implementation classifies tokens with small stateless helpers, builds
 * compact nodes through `makeNode`, and records one `DeclInfo` per top-level
 * declaration for incremental reuse. Every parse routine is bounded by the
 * configured error limit; recovery skips to declaration, statement, or member
 * boundaries rather than aborting the file.
 */

#include <Cora/Lexer/Lexer.h>
#include <Cora/Parser/Parser.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace cora::parser {
namespace {
using ast::Node;         ///< Short alias for AST node types.
using Tag = Token::Tag;  ///< Short alias for lexer token tags.

/**
 * @brief Returns true when `index` names a real node.
 *
 * @param[in] index Candidate node index.
 * @return True unless `index` is `NNull`.
 */
[[nodiscard]] std::string tokenDisplayName(Token::Tag tag) {
    std::ostringstream out;
    out << tag;
    return out.str();
}

[[nodiscard]] bool isNode(Node::NIndex index) noexcept {
    return index != Node::NNull;
}

/**
 * @brief Returns true when `tag` is a closing delimiter.
 *
 * @param[in] tag Token tag.
 * @return True for `)`, `]`, and `}`.
 */
[[nodiscard]] bool isClosing(Tag tag) noexcept {
    return tag == Tag::T_RPAREN || tag == Tag::T_RBRACKET ||
           tag == Tag::T_RCURLY;
}

/**
 * @brief Returns true when `tag` is an opening delimiter.
 *
 * @param[in] tag Token tag.
 * @return True for `(`, `[`, and `{`.
 */
[[nodiscard]] bool isOpen(Tag tag) noexcept {
    return tag == Tag::T_LPAREN || tag == Tag::T_LBRACKET ||
           tag == Tag::T_LCURLY;
}

/**
 * @brief Returns true when `tag` can carry an identifier spelling.
 *
 * `self` is reserved by the language but the grammar sample uses it as the
 * explicit method receiver, so the parser accepts it where a binding name is
 * expected.
 *
 * @param[in] tag Token tag.
 * @return True for ordinary identifiers and `self`.
 */
[[nodiscard]] bool isIdentifierLike(Tag tag) noexcept {
    return tag == Tag::T_IDENT || tag == Tag::T_SELF;
}

/**
 * @brief Returns true when `tag` denotes a literal value.
 *
 * Boolean and null primitives are lexed as identifiers, so they are handled
 * by `parsePrimary` rather than listed here.
 *
 * @param[in] tag Token tag.
 * @return True for numeric, string, and character literals.
 */
[[nodiscard]] bool isLiteral(Tag tag) noexcept {
    return tag == Tag::T_INTLIT || tag == Tag::T_FLTLIT ||
           tag == Tag::T_STRLIT || tag == Tag::T_CHARLIT;
}

/**
 * @brief Returns true when `tag` is an assignment operator.
 *
 * @param[in] tag Token tag.
 * @return True for `=`, compound assignments, and `:=`.
 */
[[nodiscard]] bool isAssignmentOperator(Tag tag) noexcept {
    switch (tag) {
        case Tag::T_ASSIGN:
        case Tag::T_PLUSEQ:
        case Tag::T_MINUSEQ:
        case Tag::T_MULEQ:
        case Tag::T_DIVEQ:
        case Tag::T_MODEQ:
        case Tag::T_ANDEQ:
        case Tag::T_OREQ:
        case Tag::T_XOREQ:
        case Tag::T_SHLEQ:
        case Tag::T_SHREQ:
        case Tag::T_COLONEQ:
            return true;
        default:
            return false;
    }
}

/**
 * @brief Returns true when `tag` may prefix a unary expression.
 *
 * @param[in] tag Token tag.
 * @return True for sign, logical, bitwise, address, dereference, and
 *         increment/decrement prefixes.
 */
[[nodiscard]] bool isUnaryPrefix(Tag tag) noexcept {
    switch (tag) {
        case Tag::T_MINUS:
        case Tag::T_PLUS:
        case Tag::T_NOT:
        case Tag::T_KW_NOT:
        case Tag::T_BITNOT:
        case Tag::T_BITAND:
        case Tag::T_MUL:
        case Tag::T_INC:
        case Tag::T_DEC:
            return true;
        default:
            return false;
    }
}

/**
 * @brief Returns true when `tag` ends a statement during recovery.
 *
 * @param[in] tag Token tag.
 * @return True for `;`, `}`, and end of file.
 */
[[nodiscard]] bool isStatementBoundary(Tag tag) noexcept {
    switch (tag) {
        case Tag::T_SEMI:
        case Tag::T_RCURLY:
        case Tag::T_EOF:
            return true;
        default:
            return false;
    }
}

/**
 * @brief Returns true when `tag` can begin a top-level declaration.
 *
 * @param[in] tag Token tag.
 * @return True for import, type, function, and binding keywords.
 */
[[nodiscard]] bool isDeclarationStarter(Tag tag) noexcept {
    switch (tag) {
        case Tag::T_IMPORT:
        case Tag::T_STRUCT:
        case Tag::T_ENUM:
        case Tag::T_UNION:
        case Tag::T_USING:
        case Tag::T_FUNC:
        case Tag::T_PUB:
        case Tag::T_EXTERN:
        case Tag::T_STATIC:
        case Tag::T_LET:
        case Tag::T_CONST:
            return true;
        default:
            return false;
    }
}

/**
 * @brief Returns true when `tag` can start a statement.
 *
 * Semicolons are optional between statements, so a statement that ends
 * immediately before a control-flow keyword is complete rather than missing
 * a terminator.
 *
 * @param[in] tag Token tag.
 * @return True for statement-starter keywords.
 */
[[nodiscard]] bool isStatementStarter(Tag tag) noexcept {
    switch (tag) {
        case Tag::T_IF:
        case Tag::T_WHILE:
        case Tag::T_FOR:
        case Tag::T_RETURN:
        case Tag::T_BREAK:
        case Tag::T_CONTINUE:
        case Tag::T_DEFER:
        case Tag::T_GOTO:
        case Tag::T_MATCH:
        case Tag::T_UNSAFE:
        case Tag::T_LCURLY:
            return true;
        default:
            return false;
    }
}

/**
 * @brief Returns true when `tag` ends or implicitly follows a statement.
 */
[[nodiscard]] bool atStatementEnd(Tag tag) noexcept {
    return isStatementBoundary(tag) || isDeclarationStarter(tag) ||
           isStatementStarter(tag);
}

/**
 * @brief Returns true when `tag` can begin an expression.
 *
 * @param[in] tag Token tag.
 * @return True for literals, prefix operators, identifiers, grouping,
 *         array/struct literals, and anonymous functions.
 */
[[nodiscard]] bool isExpressionStarter(Tag tag) noexcept {
    if (isLiteral(tag) || isUnaryPrefix(tag)) {
        return true;
    }
    switch (tag) {
        case Tag::T_IDENT:
        case Tag::T_SELF:
        case Tag::T_LPAREN:
        case Tag::T_LBRACKET:
        case Tag::T_LCURLY:
        case Tag::T_FUNC:
        case Tag::T_MATCH:
        case Tag::T_UNSAFE:
            return true;
        default:
            return false;
    }
}
}  // namespace

// -----------------------------------------------------------------------
// Construction / lifecycle
// -----------------------------------------------------------------------

Parser::Parser(std::string_view source, Config config) : m_config(config) {
    m_ast.source.assign(source);
    m_ast.tokens = lexer::lex(m_ast.source);
}

Parser::ListRange Parser::commitList(std::size_t start) {
    const std::size_t count = m_list_scratch.size() - start;
    ListRange range;
    if (count != 0) {
        range.at = static_cast<Node::EIndex>(m_ast.extra_data.size());
        m_ast.extra_data.push_back(static_cast<std::uint32_t>(count));
        m_ast.extra_data.insert(
            m_ast.extra_data.end(),
            m_list_scratch.begin() + static_cast<std::ptrdiff_t>(start),
            m_list_scratch.end());
        range.count = static_cast<std::uint32_t>(count);
    }
    m_list_scratch.resize(start);
    return range;
}

const ast::AST& Parser::parse() {
    m_ast.tags.clear();
    m_ast.main_token.clear();
    m_ast.data_column.clear();
    m_ast.extra_data.clear();
    m_ast.extra_data.push_back(Node::ENull);
    m_ast.root = Node::NNull;
    m_ast.errors.clear();
    m_ast.decls.clear();
    m_ast.node_first_token.clear();
    m_ast.node_last_token.clear();
    m_list_scratch.clear();
    m_cursor = 0;
    m_limit = contentTokenCount();
    m_emitting = true;

    for (std::size_t index = 0; index < m_limit; ++index) {
        const Tag tag = m_ast.tokenTag(index);
        if (tag > Tag::ERROR_START && tag < Tag::ERROR_END) {
            DiagID id = DiagID::err_invalid_token;
            if (tag == Tag::T_ERR_UNTERMINATED_STRING)
                id = DiagID::err_unterminated_string;
            else if (tag == Tag::T_ERR_UNTERMINATED_CHAR)
                id = DiagID::err_unterminated_char;
            else if (tag == Tag::T_ERR_UNTERMINATED_COMMENT)
                id = DiagID::err_unterminated_comment;
            else if (tag == Tag::T_ERR_INVALID_UTF8)
                id = DiagID::err_invalid_utf8;
            const std::string message =
                id == DiagID::err_invalid_token
                    ? format_diag(id, std::string_view(tokenDisplayName(tag)))
                    : format_diag(id);
            report(id, tokenSpan(static_cast<Node::TIndex>(index)), message);
        }
    }

    parseTopLevelList();
    finishRoot();
    return m_ast;
}

void Parser::finishRoot() {
    Node::Data data{};
    const ListRange declarations = commitList(0);
    data.list.start = declarations.at;
    data.list.len = declarations.count;
    const Node::TIndex first =
        m_ast.decls.empty() ? Node::TNull : m_ast.decls.front().first_token;
    const Node::TIndex last =
        m_ast.decls.empty() ? Node::TNull : m_ast.decls.back().last_token;
    m_ast.root = m_ast.addNode(Node::Tag::Root, Node::TNull, data, first, last);
}

void Parser::addParsedDecl(Node::NIndex node, std::size_t node_begin,
                           std::size_t extra_begin) {
    if (!isNode(node)) {
        return;
    }

    Node::TIndex first = m_ast.firstToken(node);
    Node::TIndex last = m_ast.lastToken(node);
    if (first == Node::TNull) {
        first = m_ast.mainToken(node);
    }
    if (last == Node::TNull) {
        last = first;
    }

    ast::DeclInfo decl;
    decl.node = node;
    decl.node_begin = static_cast<Node::NIndex>(node_begin);
    decl.node_end = static_cast<Node::NIndex>(m_ast.nodeCount());
    decl.extra_begin = static_cast<Node::EIndex>(extra_begin);
    decl.extra_end = static_cast<Node::EIndex>(m_ast.extra_data.size());
    decl.first_token = first;
    decl.last_token = last;
    if (first != Node::TNull) {
        decl.start_offset =
            static_cast<std::uint32_t>(m_ast.token(first).loc.start);
    }
    if (last != Node::TNull) {
        decl.end_offset = static_cast<std::uint32_t>(m_ast.token(last).loc.end);
    }
    m_ast.decls.push_back(decl);
    appendListItem(node);
}

// -----------------------------------------------------------------------
// Cursor / token helpers
// -----------------------------------------------------------------------
Token Parser::peek(std::size_t lookahead) const {
    const std::size_t limit = std::min(m_limit, m_ast.tokenCount());
    const std::size_t index = m_cursor + lookahead;
    // Once the parser stops emitting (the error limit was reached),
    // `advance`
    // no longer moves, so every token must read as the end of the file;
    // otherwise a loop or recursion waiting for the next token never
    // ends.
    if (m_emitting && index < limit) {
        return m_ast.token(index);
    }

    Token eof{};
    eof.tag = Tag::T_EOF;
    std::size_t offset = m_ast.source.size();
    if (limit < m_ast.tokenCount()) {
        offset = m_ast.tokenStart(limit);
    }
    eof.loc.start = static_cast<std::uint32_t>(offset);
    eof.loc.end = static_cast<std::uint32_t>(offset);
    return eof;
}

Token::Tag Parser::peekTag(std::size_t lookahead) const {
    return peek(lookahead).tag;
}

Token Parser::advance() {
    if (atEnd()) {
        return peek();
    }
    return m_ast.token(m_cursor++);
}

bool Parser::check(Token::Tag tag) const { return peekTag() == tag; }

bool Parser::match(Token::Tag tag) {
    if (!check(tag)) {
        return false;
    }
    (void)advance();
    return true;
}

bool Parser::expect(Token::Tag tag) {
    if (match(tag)) {
        return true;
    }
    errorExpected(tag);

    if (!m_config.errorRecovery || !m_emitting) {
        return false;
    }

    if (isClosing(tag) && isClosing(peekTag())) {
        (void)advance();
        return true;
    }

    if (isClosing(tag)) {
        const Tag found = peekTag();
        if (found == Tag::T_SEMI || found == Tag::T_COMMA ||
            found == Tag::T_LCURLY || found == Tag::T_RCURLY ||
            found == Tag::T_ELSE || found == Tag::T_EOF) {
            return true;
        }
    }

    if (!atEnd() && !isOpen(peekTag()) && !isClosing(peekTag()) &&
        peekTag(1) == tag) {
        (void)advance();
        (void)advance();
        return true;
    }
    return false;
}

bool Parser::atEnd() const {
    const std::size_t limit = std::min(m_limit, m_ast.tokenCount());
    return !m_emitting || m_cursor >= limit;
}

ast::Node::TIndex Parser::currentIndex() const noexcept {
    const std::size_t limit = std::min(m_limit, m_ast.tokenCount());
    if (m_cursor >= limit) {
        return Node::TNull;
    }
    return static_cast<Node::TIndex>(m_cursor);
}

ast::Node::TIndex Parser::previousIndex() const noexcept {
    if (m_cursor == 0) {
        return Node::TNull;
    }
    return static_cast<Node::TIndex>(m_cursor - 1);
}

std::size_t Parser::contentTokenCount() const noexcept {
    if (m_ast.tokenCount() == 0) {
        return 0;
    }
    return m_ast.tokenTag(m_ast.tokenCount() - 1) == Tag::T_EOF
               ? m_ast.tokenCount() - 1
               : m_ast.tokenCount();
}

void Parser::markLimitIfNeeded() { m_limit = contentTokenCount(); }

bool Parser::isIdentifierText(std::size_t index, std::string_view text) const {
    if (index >= m_ast.tokenCount()) {
        return false;
    }
    return m_ast.tokenText(static_cast<Node::TIndex>(index)) == text;
}

bool Parser::looksLikeGenericArgs() const {
    if (!check(Tag::T_LT)) {
        return false;
    }

    // Require `name<...` to be adjacent, which makes ordinary comparisons
    // such as `a < b` much less likely to be mistaken for generic args.
    const std::size_t open = m_cursor;
    if (open == 0 || m_ast.tokenEnd(open - 1) != m_ast.tokenStart(open)) {
        return false;
    }

    std::size_t index = open + 1;
    int depth = 1;
    const std::size_t limit = std::min(m_limit, m_ast.tokenCount());
    const std::size_t scan_end = std::min(limit, index + 128);

    for (; index < scan_end; ++index) {
        const Tag tag = m_ast.tokenTag(index);
        switch (tag) {
            case Tag::T_LT:
                ++depth;
                break;
            case Tag::T_GT:
                --depth;
                break;
            case Tag::T_SHR:
                depth -= 2;
                break;
            case Tag::T_IDENT:
            case Tag::T_SELF:
            case Tag::T_INTLIT:
            case Tag::T_STRLIT:
            case Tag::T_CHARLIT:
            case Tag::T_COMMA:
            case Tag::T_COLONCOLON:
            case Tag::T_DOT:
            case Tag::T_DOTDOT:
            case Tag::T_LBRACKET:
            case Tag::T_RBRACKET:
            case Tag::T_LPAREN:
            case Tag::T_RPAREN:
            case Tag::T_MUL:
            case Tag::T_BITAND:
            case Tag::T_QUESTION:
            case Tag::T_CONST:
                break;
            default:
                return false;
        }

        if (depth <= 0) {
            const Tag next =
                index + 1 < limit ? m_ast.tokenTag(index + 1) : Tag::T_EOF;
            return next == Tag::T_LPAREN || next == Tag::T_LCURLY ||
                   next == Tag::T_COLONCOLON || next == Tag::T_DOT ||
                   next == Tag::T_SEMI || next == Tag::T_COMMA ||
                   next == Tag::T_RPAREN || next == Tag::T_RBRACKET ||
                   next == Tag::T_RCURLY || next == Tag::T_EOF;
        }
    }
    return false;
}

// -----------------------------------------------------------------------
// Diagnostics
// -----------------------------------------------------------------------
void Parser::report(DiagID id, SourceSpan span, std::string message,
                    Severity severity) {
    if (!m_emitting) {
        return;
    }

    if (m_config.maxErrors != 0 && m_ast.errors.size() >= m_config.maxErrors) {
        m_emitting = false;
        return;
    }

    ast::ParseError error;
    error.severity = severity;
    error.id = id;
    error.span = span;
    error.message = std::move(message);
    m_ast.errors.push_back(std::move(error));
    if (!m_config.errorRecovery) {
        m_emitting = false;
    }
}

void Parser::errorExpected(Token::Tag expected) {
    const Token found = peek();
    const std::string message =
        format_diag(DiagID::err_expected_token,
                    std::string_view(tokenDisplayName(expected)),
                    std::string_view(tokenDisplayName(found.tag)));
    report(DiagID::err_expected_token, tokenSpan(found), message);
}

void Parser::errorUnexpectedEof() {
    report(DiagID::err_unexpected_eof, tokenSpan(peek()),
           format_diag(DiagID::err_unexpected_eof));
}

void Parser::errorUnclosed(Token::Tag delimiter) {
    const std::string message =
        format_diag(DiagID::err_unclosed_delimiter,
                    std::string_view(tokenDisplayName(delimiter)));
    report(DiagID::err_unclosed_delimiter, tokenSpan(peek()), message);
}

void Parser::warnMissingSemicolon() {
    report(DiagID::warn_missing_semicolon, tokenSpan(peek()),
           format_diag(DiagID::warn_missing_semicolon), Severity::Warning);
}

SourceSpan Parser::tokenSpan(ast::Node::TIndex index) const {
    if (index == Node::TNull || index >= m_ast.tokenCount()) {
        const Token eof = peek();
        return SourceSpan{m_ast.file_id,
                          static_cast<std::uint32_t>(eof.loc.start),
                          static_cast<std::uint32_t>(eof.loc.end)};
    }
    return SourceSpan{m_ast.file_id,
                      static_cast<std::uint32_t>(m_ast.tokenStart(index)),
                      static_cast<std::uint32_t>(m_ast.tokenEnd(index))};
}

SourceSpan Parser::tokenSpan(const Token& token) const {
    return SourceSpan{m_ast.file_id,
                      static_cast<std::uint32_t>(token.loc.start),
                      static_cast<std::uint32_t>(token.loc.end)};
}

// -----------------------------------------------------------------------
// Recovery
// -----------------------------------------------------------------------
void Parser::synchronizeStatement() {
    const std::size_t start = cursor();
    int depth = 0;
    while (!atEnd()) {
        const Tag tag = peekTag();
        if (isOpen(tag)) {
            ++depth;
        } else if (isClosing(tag)) {
            if (depth == 0) {
                if (tag == Tag::T_RCURLY) {
                    return;
                }
                (void)advance();
                return;
            }
            --depth;
        } else if (depth == 0 && tag == Tag::T_SEMI) {
            (void)advance();
            return;
        } else if (depth == 0 && cursor() > start &&
                   (isDeclarationStarter(tag) || tag == Tag::T_IF ||
                    tag == Tag::T_WHILE || tag == Tag::T_FOR ||
                    tag == Tag::T_RETURN || tag == Tag::T_BREAK ||
                    tag == Tag::T_CONTINUE || tag == Tag::T_DEFER)) {
            return;
        }
        (void)advance();
    }
}

void Parser::synchronizeTopLevel() {
    const std::size_t start = cursor();
    int depth = 0;
    while (!atEnd()) {
        const Tag tag = peekTag();
        if (isOpen(tag)) {
            ++depth;
        } else if (isClosing(tag)) {
            if (depth == 0) {
                (void)advance();
                return;
            }
            --depth;
        } else if (depth == 0 && tag == Tag::T_SEMI) {
            (void)advance();
            return;
        } else if (depth == 0 && cursor() > start &&
                   (isDeclarationStarter(tag) ||
                    (m_config.allowTopLevelExpressions &&
                     isExpressionStarter(tag)))) {
            return;
        }
        (void)advance();
    }
}

void Parser::synchronizeMember() {
    int depth = 0;
    while (!atEnd()) {
        const Tag tag = peekTag();
        if (isOpen(tag)) {
            ++depth;
        } else if (isClosing(tag)) {
            if (depth == 0) {
                return;
            }
            --depth;
        } else if (depth == 0 && (tag == Tag::T_COMMA || tag == Tag::T_SEMI)) {
            (void)advance();
            return;
        }
        (void)advance();
    }
}

// -----------------------------------------------------------------------
// Top-level declarations
// -----------------------------------------------------------------------
void Parser::parseTopLevelList() {
    while (!atEnd()) {
        if (match(Tag::T_DOC_COMMENT)) {
            continue;
        }
        if (match(Tag::T_SEMI)) {
            continue;
        }

        const std::size_t node_begin = m_ast.nodeCount();
        const std::size_t extra_begin = m_ast.extra_data.size();
        const std::size_t token_start = cursor();
        const ast::Node::NIndex node = parseTopLevelDecl();
        if (cursor() == token_start && !atEnd()) {
            (void)advance();
        }
        if (!isNode(node)) {
            continue;
        }

        if (m_ast.firstToken(node) == Node::TNull) {
            m_ast.setNodeRange(node, static_cast<Node::TIndex>(token_start),
                               previousIndex());
        }
        addParsedDecl(node, node_begin, extra_begin);
    }
}

ast::Node::NIndex Parser::parseTopLevelDecl() {
    switch (peekTag()) {
        case Tag::T_IMPORT:
            return parseImportDecl();
        case Tag::T_STRUCT:
            return parseStructDecl(true);
        case Tag::T_UNION:
            return parseUnionDecl(true);
        case Tag::T_ENUM:
            return parseEnumDecl(true);
        case Tag::T_USING:
            return parseTypeDecl();
        case Tag::T_FUNC:
            return parseFnDecl();
        case Tag::T_LET:
        case Tag::T_CONST:
            if (peekTag(1) == Tag::T_FUNC) {
                const std::size_t start = cursor();
                (void)advance();
                const ast::Node::NIndex fn = parseFnDecl();
                if (isNode(fn)) {
                    m_ast.setNodeRange(fn, static_cast<Node::TIndex>(start),
                                       m_ast.lastToken(fn));
                }
                return fn;
            }
            return parseVarDecl(true);
        case Tag::T_IDENT:
        case Tag::T_SELF:
            if (peekTag(1) == Tag::T_COLONEQ &&
                m_config.allowTopLevelExpressions) {
                return parseShorthandDecl(true);
            }
            if (peekTag(1) == Tag::T_COLON) {
                return parseTypedDecl(true);
            }
            // Return-type-first function declaration: `int main() { ... }`.
            if (isIdentifierLike(peekTag(1)) && peekTag(2) == Tag::T_LPAREN) {
                const std::size_t start = cursor();
                (void)parseType();
                const Node::TIndex name = currentIndex();
                (void)advance();
                const ast::Node::NIndex fn =
                    parseFnAfterName(static_cast<Node::TIndex>(start), name);
                if (isNode(fn)) {
                    m_ast.setNodeRange(fn, static_cast<Node::TIndex>(start),
                                       m_ast.lastToken(fn));
                }
                return fn;
            }
            break;
        case Tag::T_PUB:
        case Tag::T_EXTERN:
        case Tag::T_STATIC: {
            const std::size_t start = cursor();
            (void)advance();
            const ast::Node::NIndex inner = parseTopLevelDecl();
            if (isNode(inner)) {
                m_ast.setNodeRange(inner, static_cast<Node::TIndex>(start),
                                   m_ast.lastToken(inner));
            }
            return inner;
        }
        default:
            break;
    }

    if (m_config.allowTopLevelExpressions) {
        // Script-style files may contain control-flow statements such as
        // `if`, `for`, and `while` at file scope.
        return parseStatement();
    }

    errorExpected(Tag::T_STRUCT);
    synchronizeTopLevel();
    return makeMalformed();
}

ast::Node::NIndex Parser::parseImportDecl() {
    const std::size_t start = cursor();
    (void)advance();

    Node::TIndex target = Node::TNull;
    const std::size_t path_start = m_list_scratch.size();
    if (check(Tag::T_STRLIT)) {
        target = currentIndex();
        (void)advance();
        if (!isValidImportSyntax(m_ast.tokenText(target))) {
            report(DiagID::err_expected_token, tokenSpan(target),
                   "invalid import path or selected-symbol list");
        }
    } else if (check(Tag::T_IDENT) || check(Tag::T_COLONCOLON)) {
        // A leading `::` selects the current module root, as in `import
        // ::vec;`. Keep the marker token in the path list so lowering can
        // reproduce the spelling.
        if (match(Tag::T_COLONCOLON)) {
            appendListItem(previousIndex());
        }
        if (check(Tag::T_IDENT)) {
            target = currentIndex();
            appendListItem(currentIndex());
            (void)advance();
        } else {
            errorExpected(Tag::T_IDENT);
        }

        while (match(Tag::T_COLONCOLON)) {
            if (check(Tag::T_LCURLY)) {
                // Selected-symbol list: `std::io::{cout, cin}`.
                (void)advance();
                while (!atEnd() && !check(Tag::T_RCURLY)) {
                    if (check(Tag::T_IDENT) || check(Tag::T_SELF)) {
                        (void)advance();
                    } else if (match(Tag::T_COMMA)) {
                        continue;
                    } else {
                        (void)advance();
                    }
                }
                if (!expect(Tag::T_RCURLY)) {
                    errorUnclosed(Tag::T_LCURLY);
                }
                break;
            }
            if (check(Tag::T_IDENT)) {
                appendListItem(currentIndex());
                (void)advance();
            } else {
                errorExpected(Tag::T_IDENT);
                break;
            }
        }
    } else if (match(Tag::T_LT)) {
        int depth = 1;
        while (!atEnd() && depth > 0) {
            if (check(Tag::T_LT)) {
                ++depth;
            } else if (check(Tag::T_GT)) {
                --depth;
            }
            (void)advance();
        }
        if (depth > 0) {
            errorUnclosed(Tag::T_LT);
        }
    } else {
        errorExpected(Tag::T_STRLIT);
    }

    (void)match(Tag::T_SEMI);

    const ListRange path = commitList(path_start);
    Node::Data data{};
    data.list.start = path.at;
    data.list.len = path.count;
    return makeNode(Node::Tag::ImportDecl, target, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseStructDecl(bool named) {
    const std::size_t start = cursor();
    (void)match(Tag::T_STRUCT);

    Node::TIndex name = Node::TNull;
    if (named) {
        if (check(Tag::T_IDENT)) {
            name = currentIndex();
            (void)advance();
        } else {
            errorExpected(Tag::T_IDENT);
        }
    }

    skipGenericParams();

    const std::size_t field_list = beginList();
    if (match(Tag::T_SEMI)) {
        // Forward declaration: `struct Point;`.
        Node::Data data{};
        data.list.start = Node::ENull;
        data.list.len = 0;
        return makeNode(Node::Tag::StructDecl, name, data,
                        static_cast<Node::TIndex>(start), previousIndex());
    }
    if (!expect(Tag::T_LCURLY)) {
        synchronizeMember();
        Node::Data data{};
        data.list.start = Node::ENull;
        data.list.len = 0;
        return makeNode(Node::Tag::StructDecl, name, data,
                        static_cast<Node::TIndex>(start), previousIndex());
    }

    while (!atEnd() && !check(Tag::T_RCURLY)) {
        if (match(Tag::T_DOC_COMMENT)) {
            continue;
        }
        if (match(Tag::T_COMMA) || match(Tag::T_SEMI)) {
            continue;
        }

        const std::size_t before = cursor();
        const ast::Node::NIndex field = parseStructMember();
        if (isNode(field)) {
            appendListItem(field);
        }
        if (cursor() == before) {
            (void)advance();
        }
    }

    if (!expect(Tag::T_RCURLY)) {
        errorUnclosed(Tag::T_LCURLY);
    }
    (void)match(Tag::T_SEMI);

    const ListRange fields = commitList(field_list);
    Node::Data data{};
    data.list.start = fields.at;
    data.list.len = fields.count;
    return makeNode(Node::Tag::StructDecl, name, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseUnionDecl(bool named) {
    const std::size_t start = cursor();
    (void)advance();

    Node::TIndex name = Node::TNull;
    if (named) {
        if (check(Tag::T_IDENT)) {
            name = currentIndex();
            (void)advance();
        } else {
            errorExpected(Tag::T_IDENT);
        }
    }

    skipGenericParams();

    const std::size_t member_list = beginList();
    if (match(Tag::T_SEMI)) {
        Node::Data data{};
        data.list.start = Node::ENull;
        data.list.len = 0;
        return makeNode(Node::Tag::StructDecl, name, data,
                        static_cast<Node::TIndex>(start), previousIndex());
    }
    if (!expect(Tag::T_LCURLY)) {
        synchronizeMember();
        Node::Data data{};
        data.list.start = Node::ENull;
        data.list.len = 0;
        return makeNode(Node::Tag::StructDecl, name, data,
                        static_cast<Node::TIndex>(start), previousIndex());
    }

    while (!atEnd() && !check(Tag::T_RCURLY)) {
        if (match(Tag::T_DOC_COMMENT) || match(Tag::T_COMMA) ||
            match(Tag::T_SEMI)) {
            continue;
        }

        const std::size_t before = cursor();
        const ast::Node::NIndex member = parseStructMember();
        if (isNode(member)) {
            appendListItem(member);
        }
        if (cursor() == before) {
            (void)advance();
        }
    }

    if (!expect(Tag::T_RCURLY)) {
        errorUnclosed(Tag::T_LCURLY);
    }
    (void)match(Tag::T_SEMI);

    const ListRange members = commitList(member_list);
    Node::Data data{};
    data.list.start = members.at;
    data.list.len = members.count;
    return makeNode(Node::Tag::StructDecl, name, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseEnumDecl(bool named) {
    const std::size_t start = cursor();
    (void)advance();

    Node::TIndex name = Node::TNull;
    if (named) {
        if (check(Tag::T_IDENT)) {
            name = currentIndex();
            (void)advance();
        } else {
            errorExpected(Tag::T_IDENT);
        }
    }

    skipGenericParams();

    if (match(Tag::T_COLON)) {
        (void)parseType();
    }

    const std::size_t member_list = beginList();
    if (match(Tag::T_SEMI)) {
        Node::Data data{};
        data.list.start = Node::ENull;
        data.list.len = 0;
        return makeNode(Node::Tag::StructDecl, name, data,
                        static_cast<Node::TIndex>(start), previousIndex());
    }
    if (!expect(Tag::T_LCURLY)) {
        synchronizeMember();
        Node::Data data{};
        data.list.start = Node::ENull;
        data.list.len = 0;
        return makeNode(Node::Tag::StructDecl, name, data,
                        static_cast<Node::TIndex>(start), previousIndex());
    }

    while (!atEnd() && !check(Tag::T_RCURLY)) {
        if (match(Tag::T_DOC_COMMENT) || match(Tag::T_COMMA) ||
            match(Tag::T_SEMI)) {
            continue;
        }

        (void)match(Tag::T_PUB);
        if (check(Tag::T_CONST) && peekTag(1) == Tag::T_FUNC) {
            (void)advance();
        }
        if (check(Tag::T_FUNC)) {
            const ast::Node::NIndex method = parseFnDecl();
            if (isNode(method)) {
                appendListItem(method);
            }
            continue;
        }

        if (!check(Tag::T_IDENT)) {
            errorExpected(Tag::T_IDENT);
            synchronizeMember();
            continue;
        }

        const Node::TIndex member_name = currentIndex();
        (void)advance();

        Node::NIndex payload = Node::NNull;
        if (match(Tag::T_LPAREN)) {
            if (!check(Tag::T_RPAREN)) {
                payload = parseType();
                while (match(Tag::T_COMMA)) {
                    if (check(Tag::T_RPAREN)) {
                        break;
                    }
                    (void)parseType();
                }
            }
            (void)expect(Tag::T_RPAREN);
        }

        Node::NIndex value = Node::NNull;
        if (match(Tag::T_ASSIGN)) {
            value = parseExpression(1, false);
        }

        Node::Data data{};
        data.pair.a = payload;
        data.pair.b = value;
        appendListItem(makeNode(Node::Tag::FieldDecl, member_name, data,
                                member_name, previousIndex()));
    }

    if (!expect(Tag::T_RCURLY)) {
        errorUnclosed(Tag::T_LCURLY);
    }
    (void)match(Tag::T_SEMI);

    const ListRange members = commitList(member_list);
    Node::Data data{};
    data.list.start = members.at;
    data.list.len = members.count;
    return makeNode(Node::Tag::StructDecl, name, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseStructMember() {
    if (match(Tag::T_PUB)) {
        // Visibility applies to the member that follows.
    }
    if (check(Tag::T_CONST) && peekTag(1) == Tag::T_FUNC) {
        (void)advance();
    }
    if (check(Tag::T_STATIC) && peekTag(1) == Tag::T_FUNC) {
        (void)advance();
    }

    switch (peekTag()) {
        case Tag::T_FUNC:
            return parseFnDecl();
        case Tag::T_STRUCT:
            return parseStructDecl(peekTag(1) != Tag::T_LCURLY);
        case Tag::T_UNION:
            return parseUnionDecl(peekTag(1) != Tag::T_LCURLY);
        case Tag::T_ENUM:
            return parseEnumDecl(true);
        case Tag::T_USING:
            return parseTypeDecl();
        default:
            break;
    }

    if (isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_LPAREN) {
        // Constructor-style member: `Pair(f: T, s: U) -> Pair<T, U> { ... }`.
        const std::size_t start = cursor();
        const Node::TIndex name = currentIndex();
        (void)advance();
        return parseFnAfterName(static_cast<Node::TIndex>(start), name);
    }

    if (!check(Tag::T_IDENT)) {
        errorExpected(Tag::T_IDENT);
        synchronizeMember();
        return makeMalformed();
    }

    const Node::TIndex name = currentIndex();
    (void)advance();

    Node::NIndex type = Node::NNull;
    if (match(Tag::T_COLON)) {
        type = parseType();
    } else {
        errorExpected(Tag::T_COLON);
    }

    Node::NIndex init = Node::NNull;
    if (match(Tag::T_ASSIGN)) {
        init = parseExpression();
    }

    Node::Data data{};
    data.pair.a = type;
    data.pair.b = init;
    return makeNode(Node::Tag::FieldDecl, name, data, name, previousIndex());
}

ast::Node::NIndex Parser::parseTypeDecl() {
    const std::size_t start = cursor();
    (void)advance();

    Node::TIndex name = Node::TNull;
    if (check(Tag::T_IDENT)) {
        name = currentIndex();
        (void)advance();
    } else {
        errorExpected(Tag::T_IDENT);
    }

    skipGenericParams();
    (void)expect(Tag::T_ASSIGN);

    Node::NIndex target = Node::NNull;
    if (check(Tag::T_STRUCT)) {
        target = parseStructDecl(false);
    } else if (check(Tag::T_UNION)) {
        target = parseUnionDecl(false);
    } else if (check(Tag::T_ENUM)) {
        target = parseEnumDecl(false);
    } else {
        target = parseType();
    }

    (void)match(Tag::T_SEMI);

    Node::Data data{};
    data.pair.a = target;
    return makeNode(Node::Tag::TypeDecl, name, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseFnDecl() {
    const std::size_t start = cursor();
    (void)advance();
    return parseFnRest(static_cast<Node::TIndex>(start), true);
}

ast::Node::NIndex Parser::parseFnRest(ast::Node::TIndex start_token,
                                      bool allow_name) {
    // Destructors are written `func ~Name()`, keep the `~` in the range.
    if (match(Tag::T_BITNOT)) {
    }

    Node::TIndex name = Node::TNull;
    const std::size_t param_list = beginList();
    if (allow_name && check(Tag::T_LPAREN)) {
        // Method form: `func(self: *Point) translate(dx: i32) -> void`.
        // The receiver parameter list is merged in front of the regular
        // parameters so lowering sees one uniform signature.
        parseParamList(true);
        if (check(Tag::T_IDENT) || check(Tag::T_SELF)) {
            name = currentIndex();
            (void)advance();
        } else {
            errorExpected(Tag::T_IDENT);
        }
        skipGenericParams();
        parseParamList(true);
    } else {
        if (allow_name && isIdentifierLike(peekTag())) {
            name = currentIndex();
            (void)advance();
        } else if (allow_name) {
            errorExpected(Tag::T_IDENT);
        }

        skipGenericParams();

        // Qualified out-of-line definitions: `func Pair<T, U>::print()`.
        while (match(Tag::T_COLONCOLON)) {
            if (isIdentifierLike(peekTag())) {
                name = currentIndex();
                (void)advance();
            } else {
                errorExpected(Tag::T_IDENT);
                break;
            }
            skipGenericParams();
        }
        parseParamList(true);
    }

    return finishFn(start_token, name, param_list);
}

ast::Node::NIndex Parser::parseFnAfterName(ast::Node::TIndex start_token,
                                           ast::Node::TIndex name) {
    const std::size_t param_list = beginList();
    skipGenericParams();
    parseParamList(true);
    return finishFn(start_token, name, param_list);
}

ast::Node::NIndex Parser::finishFn(ast::Node::TIndex start_token,
                                   ast::Node::TIndex name,
                                   std::size_t param_list) {
    Node::NIndex return_type = Node::NNull;
    if (match(Tag::T_ARROW)) {
        return_type = parseType();
    } else if (check(Tag::T_IDENT) || check(Tag::T_SELF) || check(Tag::T_MUL) ||
               check(Tag::T_BITAND) || check(Tag::T_LBRACKET) ||
               check(Tag::T_FUNC) || check(Tag::T_LPAREN)) {
        // Bare return type before the body, e.g. `func main() void {`.
        return_type = parseType();
    }

    Node::NIndex body = Node::NNull;
    if (check(Tag::T_LCURLY)) {
        body = parseBody();
    } else {
        (void)match(Tag::T_SEMI);
    }

    appendListItem(return_type);
    const ListRange params = commitList(param_list);
    Node::Data data{};
    data.pair.a = params.at;
    data.pair.b = body;

    return makeNode(Node::Tag::FnDecl, name, data, start_token,
                    previousIndex());
}

void Parser::parseParamList(bool named) {
    if (!expect(Tag::T_LPAREN)) {
        return;
    }

    while (!atEnd() && !check(Tag::T_RPAREN)) {
        if (match(Tag::T_COMMA) || match(Tag::T_SEMI)) {
            continue;
        }

        const std::size_t before = cursor();
        const Node::NIndex param = parseParam(named);
        if (isNode(param)) {
            appendListItem(param);
        }
        if (cursor() == before) {
            (void)advance();
        }
    }

    if (!expect(Tag::T_RPAREN)) {
        errorUnclosed(Tag::T_LPAREN);
    }
}

ast::Node::NIndex Parser::parseParam(bool named) {
    const std::size_t start = cursor();

    while (check(Tag::T_CONST)) {
        (void)advance();
    }

    bool variadic = false;
    if (check(Tag::T_DOTDOT)) {
        variadic = true;
        (void)advance();
        if (check(Tag::T_DOT)) {
            (void)advance();
        }
    }

    Node::TIndex name = Node::TNull;
    Node::NIndex type = Node::NNull;

    if (named && isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_COLON) {
        name = currentIndex();
        (void)advance();
        (void)advance();
        type = parseType();
    } else {
        type = parseType();
        if (named && isIdentifierLike(peekTag()) &&
            peekTag(1) == Tag::T_COLON) {
            // Recovery for a misplaced type: treat the trailing name as
            // the binding and keep the already parsed type.
            name = currentIndex();
            (void)advance();
            (void)advance();
            (void)parseType();
        }
    }

    Node::NIndex default_value = Node::NNull;
    if (match(Tag::T_ASSIGN)) {
        default_value = parseExpression();
    }

    Node::Data data{};
    data.pair.a = type;
    data.pair.b = default_value;
    const Node::TIndex main =
        name != Node::TNull ? name : static_cast<Node::TIndex>(start);
    (void)variadic;
    return makeNode(Node::Tag::Param, main, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

void Parser::skipGenericParams() {
    if (!check(Tag::T_LT)) {
        return;
    }

    (void)advance();
    int depth = 1;
    while (!atEnd() && depth > 0) {
        const Tag tag = peekTag();
        if (tag == Tag::T_LT) {
            ++depth;
        } else if (tag == Tag::T_GT) {
            --depth;
        } else if (tag == Tag::T_SHR) {
            depth -= 2;
        }
        (void)advance();
    }
    if (depth > 0) {
        errorUnclosed(Tag::T_LT);
    }
}

void Parser::skipGenericArgs() { skipGenericParams(); }

// -----------------------------------------------------------------------
// Statements / declarations
// -----------------------------------------------------------------------
ast::Node::NIndex Parser::parseVarDecl(bool consume_semicolon) {
    const std::size_t start = cursor();
    const Node::Tag tag =
        peekTag() == Tag::T_CONST ? Node::Tag::ConstDecl : Node::Tag::LetDecl;
    (void)advance();

    Node::TIndex name = Node::TNull;
    if (check(Tag::T_IDENT)) {
        name = currentIndex();
        (void)advance();
    } else {
        errorExpected(Tag::T_IDENT);
    }

    Node::NIndex type = Node::NNull;
    if (match(Tag::T_COLON)) {
        type = parseType();
    }

    Node::NIndex init = Node::NNull;
    if (match(Tag::T_ASSIGN) || match(Tag::T_COLONEQ)) {
        init = parseExpression();
    }

    if (consume_semicolon && !match(Tag::T_SEMI)) {
        if (!atStatementEnd(peekTag())) {
            warnMissingSemicolon();
            synchronizeStatement();
        }
    }

    Node::Data data{};
    data.pair.a = type;
    data.pair.b = init;
    return makeNode(tag, name, data, static_cast<Node::TIndex>(start),
                    previousIndex());
}

ast::Node::NIndex Parser::parseShorthandDecl(bool consume_semicolon) {
    const std::size_t start = cursor();
    const Node::TIndex name = currentIndex();
    (void)advance();
    (void)expect(Tag::T_COLONEQ);
    const Node::NIndex init = parseExpression();

    if (consume_semicolon && !match(Tag::T_SEMI)) {
        if (!atStatementEnd(peekTag())) {
            warnMissingSemicolon();
            synchronizeStatement();
        }
    }

    Node::Data data{};
    data.pair.a = Node::NNull;
    data.pair.b = init;
    return makeNode(Node::Tag::LetDecl, name, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseTypedDecl(bool consume_semicolon) {
    const std::size_t start = cursor();
    const Node::TIndex name = currentIndex();
    (void)advance();
    (void)expect(Tag::T_COLON);

    const Node::NIndex type = parseType();
    Node::NIndex init = Node::NNull;
    if (match(Tag::T_ASSIGN) || match(Tag::T_COLONEQ)) {
        init = parseExpression();
    }

    if (consume_semicolon && !match(Tag::T_SEMI)) {
        if (!atStatementEnd(peekTag())) {
            warnMissingSemicolon();
            synchronizeStatement();
        }
    }

    Node::Data data{};
    data.pair.a = type;
    data.pair.b = init;
    return makeNode(Node::Tag::LetDecl, name, data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseStatement() {
    switch (peekTag()) {
        case Tag::T_LCURLY:
            return parseBlock();
        case Tag::T_IF:
            return parseIf();
        case Tag::T_WHILE:
            return parseWhile();
        case Tag::T_FOR:
            return parseFor();
        case Tag::T_RETURN:
            return parseReturn();
        case Tag::T_BREAK:
            return parseBreak(true);
        case Tag::T_CONTINUE:
            return parseContinue();
        case Tag::T_GOTO:
            return parseGoto();
        case Tag::T_DEFER:
            return parseDefer();
        case Tag::T_UNSAFE: {
            (void)advance();
            return parseBody();
        }
        case Tag::T_LET:
        case Tag::T_CONST:
            if (peekTag(1) == Tag::T_FUNC) {
                const std::size_t start = cursor();
                (void)advance();
                const ast::Node::NIndex fn = parseFnDecl();
                if (isNode(fn)) {
                    m_ast.setNodeRange(fn, static_cast<Node::TIndex>(start),
                                       m_ast.lastToken(fn));
                }
                return fn;
            }
            return parseVarDecl(true);
        case Tag::T_IMPORT:
            return parseImportDecl();
        case Tag::T_STRUCT:
            return parseStructDecl(true);
        case Tag::T_UNION:
            return parseUnionDecl(true);
        case Tag::T_ENUM:
            return parseEnumDecl(true);
        case Tag::T_USING:
            return parseTypeDecl();
        case Tag::T_FUNC:
            return parseFnDecl();
        case Tag::T_PUB:
        case Tag::T_STATIC: {
            const std::size_t start = cursor();
            (void)advance();
            const ast::Node::NIndex inner = parseStatement();
            if (isNode(inner)) {
                m_ast.setNodeRange(inner, static_cast<Node::TIndex>(start),
                                   m_ast.lastToken(inner));
            }
            return inner;
        }
        case Tag::T_IDENT:
        case Tag::T_SELF:
            if (peekTag(1) == Tag::T_COLONEQ) {
                return parseShorthandDecl(true);
            }
            if (peekTag(1) == Tag::T_COLON) {
                const Tag after = peekTag(2);
                // A label is `name:` followed by a statement; a typed
                // declaration is `name: Type` followed by `;`, `=` or `:=`.
                if (after == Tag::T_RETURN || after == Tag::T_IF ||
                    after == Tag::T_WHILE || after == Tag::T_FOR ||
                    after == Tag::T_BREAK || after == Tag::T_CONTINUE ||
                    after == Tag::T_GOTO || after == Tag::T_MATCH ||
                    after == Tag::T_LCURLY || after == Tag::T_FUNC ||
                    after == Tag::T_CONST || after == Tag::T_SEMI ||
                    after == Tag::T_RCURLY) {
                    return parseLabel();
                }
                return parseTypedDecl(true);
            }
            break;
        default:
            break;
    }

    return parseExpressionStatement();
}

ast::Node::NIndex Parser::parseBlock() {
    const std::size_t start = cursor();
    if (!expect(Tag::T_LCURLY)) {
        return makeMalformed();
    }

    const std::size_t statement_list = beginList();
    while (!atEnd() && !check(Tag::T_RCURLY)) {
        if (match(Tag::T_DOC_COMMENT)) {
            continue;
        }
        if (match(Tag::T_SEMI)) {
            continue;
        }

        const std::size_t before = cursor();
        const Node::NIndex statement = parseStatement();
        if (isNode(statement)) {
            appendListItem(statement);
        }
        if (cursor() == before) {
            (void)advance();
        }
    }

    if (!expect(Tag::T_RCURLY)) {
        errorUnclosed(Tag::T_LCURLY);
    }

    const ListRange statements = commitList(statement_list);
    Node::Data data{};
    data.list.start = statements.at;
    data.list.len = statements.count;
    return makeNode(Node::Tag::Block, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseBody() {
    if (check(Tag::T_LCURLY)) {
        return parseBlock();
    }
    return parseStatement();
}

ast::Node::NIndex Parser::parseIf() {
    const std::size_t start = cursor();
    (void)advance();

    Node::NIndex cond = Node::NNull;
    if (check(Tag::T_LPAREN)) {
        cond = parseParen();
    } else {
        cond = parseExpression(1, false);
    }

    Node::NIndex then_body = parseBody();
    Node::NIndex else_body = Node::NNull;
    if (match(Tag::T_ELSE)) {
        if (check(Tag::T_IF)) {
            else_body = parseIf();
        } else {
            else_body = parseBody();
        }
    }

    Node::Data data{};
    if (else_body == Node::NNull) {
        data.conditional.cond = cond;
        data.conditional.then_blk = then_body;
        return makeNode(Node::Tag::IfSimple, static_cast<Node::TIndex>(start),
                        data, static_cast<Node::TIndex>(start),
                        previousIndex());
    }

    const std::size_t parts_start = beginList();
    appendListItem(cond);
    appendListItem(then_body);
    appendListItem(else_body);
    const ListRange parts = commitList(parts_start);
    data.list.start = parts.at;
    data.list.len = parts.count;
    return makeNode(Node::Tag::IfFull, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseWhile() {
    const std::size_t start = cursor();
    (void)advance();

    Node::NIndex cond = Node::NNull;
    if (check(Tag::T_LPAREN)) {
        cond = parseParen();
    } else {
        cond = parseExpression(1, false);
    }

    const Node::NIndex body = parseBody();

    Node::Data data{};
    data.conditional.cond = cond;
    data.conditional.then_blk = body;
    return makeNode(Node::Tag::While, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseFor() {
    const std::size_t start = cursor();
    (void)advance();

    const std::size_t part_list = beginList();
    if (!check(Tag::T_LPAREN)) {
        // Parenthesis-free range loop: `for item in list { ... }`.
        if (isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_IN) {
            const std::size_t binding_start = cursor();
            const Node::TIndex binding_token = currentIndex();
            (void)advance();
            (void)advance();
            const Node::NIndex iterable = parseExpression(1, false);
            const Node::NIndex body = parseBody();

            Node::Data binding_data{};
            binding_data.pair.a = Node::NNull;
            binding_data.pair.b = Node::NNull;
            const Node::NIndex binding =
                makeNode(Node::Tag::LetDecl, binding_token, binding_data,
                         static_cast<Node::TIndex>(binding_start),
                         static_cast<Node::TIndex>(binding_start));

            appendListItem(binding);
            appendListItem(iterable);
            appendListItem(body);
            const ListRange parts = commitList(part_list);
            Node::Data data{};
            data.list.start = parts.at;
            data.list.len = parts.count;
            return makeNode(Node::Tag::ForRange,
                            static_cast<Node::TIndex>(start), data,
                            static_cast<Node::TIndex>(start), previousIndex());
        }

        (void)match(Tag::T_RPAREN);
        const Node::NIndex body = parseBody();
        appendListItem(body);
        const ListRange parts = commitList(part_list);
        Node::Data data{};
        data.list.start = parts.at;
        data.list.len = parts.count;
        return makeNode(Node::Tag::ForC, static_cast<Node::TIndex>(start), data,
                        static_cast<Node::TIndex>(start), previousIndex());
    }
    (void)advance();

    // `for (item in iterable)`
    if (isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_IN) {
        const std::size_t binding_start = cursor();
        const Node::TIndex binding_token = currentIndex();
        (void)advance();
        (void)advance();
        const Node::NIndex iterable = parseExpression();
        (void)expect(Tag::T_RPAREN);
        const Node::NIndex body = parseBody();

        Node::Data binding_data{};
        binding_data.pair.a = Node::NNull;
        binding_data.pair.b = Node::NNull;
        const Node::NIndex binding =
            makeNode(Node::Tag::LetDecl, binding_token, binding_data,
                     static_cast<Node::TIndex>(binding_start),
                     static_cast<Node::TIndex>(binding_start));

        appendListItem(binding);
        appendListItem(iterable);
        appendListItem(body);
        const ListRange parts = commitList(part_list);
        Node::Data data{};
        data.list.start = parts.at;
        data.list.len = parts.count;
        return makeNode(Node::Tag::ForRange, static_cast<Node::TIndex>(start),
                        data, static_cast<Node::TIndex>(start),
                        previousIndex());
    }

    // `for (item : iterable)` is a range-for whose binding is annotated
    // with an expression rather than a type.
    bool colon_range = false;
    if (isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_COLON) {
        int depth = 0;
        for (std::size_t index = m_cursor + 2; index < m_limit; ++index) {
            const Tag tag = m_ast.tokenTag(index);
            if (isOpen(tag)) {
                ++depth;
            } else if (isClosing(tag)) {
                if (depth == 0 && tag == Tag::T_RPAREN) {
                    colon_range = true;
                    break;
                }
                if (depth > 0) {
                    --depth;
                }
            } else if (depth == 0 && tag == Tag::T_SEMI) {
                break;
            }
        }
    }

    if (colon_range) {
        const std::size_t binding_start = cursor();
        const Node::TIndex binding_token = currentIndex();
        (void)advance();
        (void)advance();
        const Node::NIndex iterable = parseExpression();
        (void)expect(Tag::T_RPAREN);
        const Node::NIndex body = parseBody();

        Node::Data binding_data{};
        binding_data.pair.a = Node::NNull;
        binding_data.pair.b = Node::NNull;
        const Node::NIndex binding =
            makeNode(Node::Tag::LetDecl, binding_token, binding_data,
                     static_cast<Node::TIndex>(binding_start),
                     static_cast<Node::TIndex>(binding_start));

        appendListItem(binding);
        appendListItem(iterable);
        appendListItem(body);
        const ListRange parts = commitList(part_list);
        Node::Data data{};
        data.list.start = parts.at;
        data.list.len = parts.count;
        return makeNode(Node::Tag::ForRange, static_cast<Node::TIndex>(start),
                        data, static_cast<Node::TIndex>(start),
                        previousIndex());
    }

    const Node::NIndex init = parseForInit();
    if (!isNode(init)) {
        (void)match(Tag::T_SEMI);
    } else {
        (void)expect(Tag::T_SEMI);
    }

    Node::NIndex cond = Node::NNull;
    if (!check(Tag::T_SEMI) && !check(Tag::T_RPAREN)) {
        cond = parseExpression(1, false);
    }
    (void)expect(Tag::T_SEMI);

    Node::NIndex step = Node::NNull;
    if (!check(Tag::T_RPAREN) && !atEnd()) {
        step = parseExpression(1, false);
    }
    (void)expect(Tag::T_RPAREN);

    const Node::NIndex body = parseBody();
    appendListItem(init);
    appendListItem(cond);
    appendListItem(step);
    appendListItem(body);

    const ListRange parts = commitList(part_list);
    Node::Data data{};
    data.list.start = parts.at;
    data.list.len = parts.count;
    return makeNode(Node::Tag::ForC, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseForInit() {
    if (check(Tag::T_LET) || check(Tag::T_CONST)) {
        return parseVarDecl(false);
    }

    if (isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_COLONEQ) {
        return parseShorthandDecl(false);
    }

    if (isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_COLON) {
        return parseTypedDecl(false);
    }

    if (check(Tag::T_SEMI) || check(Tag::T_RPAREN) || atEnd()) {
        return Node::NNull;
    }

    return parseExpression(1, false);
}

ast::Node::NIndex Parser::parseReturn() {
    const std::size_t start = cursor();
    (void)advance();

    Node::NIndex value = Node::NNull;
    if (!isStatementBoundary(peekTag()) && !isStatementStarter(peekTag())) {
        value = parseExpression();
    }
    (void)match(Tag::T_SEMI);

    Node::Data data{};
    data.pair.a = value;
    return makeNode(Node::Tag::Return, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseBreak(bool is_break) {
    const std::size_t start = cursor();
    (void)advance();
    (void)match(Tag::T_SEMI);

    Node::Data data{};
    return makeNode(is_break ? Node::Tag::Break : Node::Tag::Continue,
                    static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseContinue() { return parseBreak(false); }

ast::Node::NIndex Parser::parseGoto() {
    const std::size_t start = cursor();
    (void)advance();

    Node::NIndex target = Node::NNull;
    if (isIdentifierLike(peekTag())) {
        const Node::TIndex name = currentIndex();
        (void)advance();
        Node::Data name_data{};
        target = makeNode(Node::Tag::Identifier, name, name_data, name, name);
    } else {
        errorExpected(Tag::T_IDENT);
    }
    (void)match(Tag::T_SEMI);

    Node::Data data{};
    data.pair.a = target;
    return makeNode(Node::Tag::ExprStmt, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseLabel() {
    const std::size_t start = cursor();
    const Node::TIndex name = currentIndex();
    (void)advance();
    (void)expect(Tag::T_COLON);

    Node::Data name_data{};
    const Node::NIndex label =
        makeNode(Node::Tag::Identifier, name, name_data, name, name);

    Node::Data data{};
    data.pair.a = label;
    return makeNode(Node::Tag::ExprStmt, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseDefer() {
    const std::size_t start = cursor();
    (void)advance();
    const Node::NIndex body = parseStatement();

    Node::Data data{};
    data.pair.a = body;
    return makeNode(Node::Tag::Defer, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseExpressionStatement() {
    const std::size_t start = cursor();
    const Node::NIndex value = parseExpression();
    if (!match(Tag::T_SEMI)) {
        if (!atStatementEnd(peekTag())) {
            warnMissingSemicolon();
            synchronizeStatement();
        }
    }

    Node::Data data{};
    data.pair.a = value;
    return makeNode(Node::Tag::ExprStmt, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

// -----------------------------------------------------------------------
// Expressions
// -----------------------------------------------------------------------
ast::Node::NIndex Parser::parseExpression(int min_precedence,
                                          bool allow_struct_init) {
    Node::NIndex lhs = parseUnary(allow_struct_init);

    for (;;) {
        const Tag tag = peekTag();
        if (isAssignmentOperator(tag) && min_precedence <= 1) {
            const Node::TIndex op = currentIndex();
            (void)advance();
            const Node::NIndex rhs = parseExpression(1, allow_struct_init);
            Node::Data data{};
            data.binary.lhs = lhs;
            data.binary.rhs = rhs;
            lhs = makeNode(Node::Tag::Assign, op, data, m_ast.firstToken(lhs),
                           m_ast.lastToken(rhs));
            continue;
        }

        const int prec = precedence(tag);
        if (prec == 0 || prec < min_precedence) {
            break;
        }

        const Node::TIndex op = currentIndex();
        (void)advance();
        const int next_min = rightAssociative(tag) ? prec : prec + 1;
        const Node::NIndex rhs = parseExpression(next_min, allow_struct_init);

        Node::Data data{};
        data.binary.lhs = lhs;
        data.binary.rhs = rhs;
        lhs = makeNode(Node::Tag::Binary, op, data, m_ast.firstToken(lhs),
                       m_ast.lastToken(rhs));
    }

    return lhs;
}

ast::Node::NIndex Parser::parseUnary(bool allow_struct_init) {
    if (isUnaryPrefix(peekTag())) {
        const std::size_t start = cursor();
        const Node::TIndex op = currentIndex();
        (void)advance();
        const Node::NIndex operand = parseUnary(allow_struct_init);

        Node::Data data{};
        data.pair.a = operand;
        return makeNode(Node::Tag::Unary, op, data,
                        static_cast<Node::TIndex>(start),
                        m_ast.lastToken(operand));
    }

    return parsePostfix(parsePrimary(allow_struct_init), allow_struct_init);
}

ast::Node::NIndex Parser::parsePostfix(ast::Node::NIndex base,
                                       bool allow_struct_init) {
    for (;;) {
        switch (peekTag()) {
            case Tag::T_LPAREN: {
                const std::size_t open = cursor();
                const ListRange args = parseArguments();
                Node::Data data{};
                data.call.callee = base;
                data.call.extra = args.at;
                base =
                    makeNode(Node::Tag::Call, static_cast<Node::TIndex>(open),
                             data, m_ast.firstToken(base), previousIndex());
                break;
            }
            case Tag::T_DOT:
            case Tag::T_ARROW:
            case Tag::T_COLONCOLON: {
                (void)advance();
                Node::TIndex field = Node::TNull;
                if (check(Tag::T_IDENT)) {
                    field = currentIndex();
                    (void)advance();
                } else {
                    errorExpected(Tag::T_IDENT);
                }
                Node::Data data{};
                data.pair.a = base;
                data.pair.b = field;
                base = makeNode(Node::Tag::FieldAccess, field, data,
                                m_ast.firstToken(base), previousIndex());
                break;
            }
            case Tag::T_LBRACKET: {
                const std::size_t open = cursor();
                (void)advance();
                Node::NIndex index = Node::NNull;

                if (check(Tag::T_COLON)) {
                    // Open-start slice `arr[:hi]`.
                    (void)advance();
                    const Node::NIndex hi = check(Tag::T_RBRACKET)
                                                ? Node::NNull
                                                : parseExpression();
                    const std::size_t range_start = beginList();
                    if (hi != Node::NNull) {
                        appendListItem(hi);
                    }
                    const ListRange parts = commitList(range_start);
                    Node::Data range_data{};
                    range_data.list.start = parts.at;
                    range_data.list.len = parts.count;
                    index = makeNode(
                        Node::Tag::ArrayInit, static_cast<Node::TIndex>(open),
                        range_data, static_cast<Node::TIndex>(open),
                        previousIndex());
                } else {
                    const Node::NIndex lo = parseExpression();
                    if (match(Tag::T_COLON)) {
                        const Node::NIndex hi = check(Tag::T_RBRACKET)
                                                    ? Node::NNull
                                                    : parseExpression();
                        const std::size_t range_start = beginList();
                        appendListItem(lo);
                        if (hi != Node::NNull) {
                            appendListItem(hi);
                        }
                        const ListRange parts = commitList(range_start);
                        Node::Data range_data{};
                        range_data.list.start = parts.at;
                        range_data.list.len = parts.count;
                        index = makeNode(
                            Node::Tag::ArrayInit,
                            static_cast<Node::TIndex>(open), range_data,
                            static_cast<Node::TIndex>(open), previousIndex());
                    } else {
                        index = lo;
                    }
                }

                (void)expect(Tag::T_RBRACKET);
                Node::Data data{};
                data.binary.lhs = base;
                data.binary.rhs = index;
                base = makeNode(Node::Tag::IndexExpr,
                                static_cast<Node::TIndex>(open), data,
                                m_ast.firstToken(base), previousIndex());
                break;
            }
            case Tag::T_INC:
            case Tag::T_DEC: {
                const Node::TIndex op = currentIndex();
                (void)advance();
                Node::Data data{};
                data.pair.a = base;
                base = makeNode(Node::Tag::Unary, op, data,
                                m_ast.firstToken(base), previousIndex());
                break;
            }
            case Tag::T_LCURLY:
                if (allow_struct_init) {
                    base = parseStructInit(base, allow_struct_init);
                    break;
                }
                return base;
            default:
                return base;
        }
    }
}

ast::Node::NIndex Parser::parsePrimary(bool allow_struct_init) {
    const std::size_t start = cursor();
    const Tag tag = peekTag();

    if (tag > Tag::ERROR_START && tag < Tag::ERROR_END) {
        return makeMalformed();
    }

    if (isLiteral(tag)) {
        const Node::TIndex token = currentIndex();
        (void)advance();
        Node::Tag node_tag = Node::Tag::Malformed;
        switch (tag) {
            case Tag::T_INTLIT:
                node_tag = Node::Tag::IntLit;
                break;
            case Tag::T_FLTLIT:
                node_tag = Node::Tag::FloatLit;
                break;
            case Tag::T_STRLIT:
                node_tag = Node::Tag::StringLit;
                break;
            case Tag::T_CHARLIT:
                node_tag = Node::Tag::CharLit;
                break;
            default:
                break;
        }

        Node::Data data{};
        return makeNode(node_tag, token, data, token, token);
    }

    switch (tag) {
        case Tag::T_IDENT:
        case Tag::T_SELF: {
            const Node::TIndex name = currentIndex();
            const std::string_view spelling = m_ast.tokenText(name);
            (void)advance();

            // `true`, `false`, and `null` are primitives rather than
            // keywords, but keep their literal node kinds.
            if (spelling == "true" || spelling == "false") {
                Node::Data data{};
                return makeNode(Node::Tag::BoolLit, name, data, name, name);
            }
            if (spelling == "null") {
                Node::Data data{};
                return makeNode(Node::Tag::NullLit, name, data, name, name);
            }

            if (check(Tag::T_LT) && looksLikeGenericArgs()) {
                skipGenericArgs();
                if (check(Tag::T_LCURLY) && allow_struct_init) {
                    return parseStructInit(
                        makeNode(Node::Tag::Identifier, name, Node::Data{},
                                 name, previousIndex()),
                        allow_struct_init);
                }
            }

            Node::Data data{};
            const Node::NIndex identifier = makeNode(
                Node::Tag::Identifier, name, data, name, previousIndex());
            if (check(Tag::T_LCURLY) && allow_struct_init) {
                return parseStructInit(identifier, allow_struct_init);
            }
            return identifier;
        }
        case Tag::T_LPAREN:
            return parseParen();
        case Tag::T_LBRACKET:
            if (peekTag(1) == Tag::T_RBRACKET && peekTag(2) == Tag::T_LPAREN) {
                return parseClosure(static_cast<Node::TIndex>(start));
            }
            return parseArrayInit();
        case Tag::T_LCURLY:
            if (allow_struct_init) {
                return parseStructInit(Node::NNull, allow_struct_init);
            }
            break;
        case Tag::T_FUNC: {
            (void)advance();
            return parseFnRest(static_cast<Node::TIndex>(start), false);
        }
        case Tag::T_MATCH:
            return parseMatch();
        case Tag::T_UNSAFE: {
            (void)advance();
            return parseBody();
        }
        default:
            break;
    }

    errorExpected(Tag::T_IDENT);
    return makeMalformed();
}

ast::Node::NIndex Parser::parseStructInit(ast::Node::NIndex type,
                                          bool allow_struct_init) {
    const std::size_t start = cursor();
    if (!expect(Tag::T_LCURLY)) {
        return makeMalformed();
    }

    const std::size_t field_list = beginList();
    while (!atEnd() && !check(Tag::T_RCURLY)) {
        if (match(Tag::T_COMMA) || match(Tag::T_SEMI)) {
            continue;
        }

        if (!check(Tag::T_IDENT)) {
            errorExpected(Tag::T_IDENT);
            synchronizeMember();
            continue;
        }

        const Node::TIndex field = currentIndex();
        (void)advance();

        Node::NIndex value = Node::NNull;
        if (match(Tag::T_COLON) || match(Tag::T_ASSIGN)) {
            value = parseExpression(1, allow_struct_init);
        } else if (check(Tag::T_COMMA) || check(Tag::T_RCURLY) ||
                   check(Tag::T_SEMI)) {
            Node::Data data{};
            value = makeNode(Node::Tag::Identifier, field, data, field, field);
        } else {
            errorExpected(Tag::T_COLON);
            value = makeMalformed();
        }

        appendListItem(field);
        appendListItem(value);

        if (!match(Tag::T_COMMA) && !match(Tag::T_SEMI) &&
            !check(Tag::T_RCURLY)) {
            errorExpected(Tag::T_COMMA);
            synchronizeMember();
        }
    }

    if (!expect(Tag::T_RCURLY)) {
        errorUnclosed(Tag::T_LCURLY);
    }

    const ListRange fields = commitList(field_list);
    Node::Data data{};
    data.call.callee = type;
    data.call.extra = fields.at;

    const Node::TIndex first = type != Node::NNull
                                   ? m_ast.firstToken(type)
                                   : static_cast<Node::TIndex>(start);
    return makeNode(Node::Tag::StructInit, static_cast<Node::TIndex>(start),
                    data, first, previousIndex());
}

ast::Node::NIndex Parser::parseParen() {
    const std::size_t start = cursor();
    if (!expect(Tag::T_LPAREN)) {
        return makeMalformed();
    }

    const std::size_t item_list = beginList();
    while (!atEnd() && !check(Tag::T_RPAREN)) {
        if (check(Tag::T_COMMA) || check(Tag::T_SEMI)) {
            (void)advance();
            continue;
        }

        if (isIdentifierLike(peekTag()) && peekTag(1) == Tag::T_COLON) {
            // Named tuple element or destructuring annotation:
            // `(x: i32, y: f64)`. The AST keeps the name as a plain
            // identifier; the annotation is consumed for syntax fidelity.
            const Node::TIndex name = currentIndex();
            (void)advance();
            (void)advance();
            (void)parseType();
            Node::Data data{};
            appendListItem(
                makeNode(Node::Tag::Identifier, name, data, name, name));
        } else {
            appendListItem(parseExpression());
        }

        if (!match(Tag::T_COMMA)) {
            break;
        }
    }

    const bool closed = expect(Tag::T_RPAREN);
    if (!closed) {
        errorUnclosed(Tag::T_LPAREN);
    }

    const std::size_t count = m_list_scratch.size() - item_list;
    if (count == 1) {
        const Node::NIndex inner = m_list_scratch[item_list];
        m_list_scratch.resize(item_list);
        Node::Data data{};
        data.pair.a = inner;
        return makeNode(Node::Tag::Paren, static_cast<Node::TIndex>(start),
                        data, static_cast<Node::TIndex>(start),
                        previousIndex());
    }

    const ListRange items = commitList(item_list);
    Node::Data data{};
    data.list.start = items.at;
    data.list.len = items.count;
    return makeNode(Node::Tag::ArrayInit, static_cast<Node::TIndex>(start),
                    data, static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseArrayInit() {
    const std::size_t start = cursor();
    if (!expect(Tag::T_LBRACKET)) {
        return makeMalformed();
    }

    const std::size_t element_list = beginList();
    while (!atEnd() && !check(Tag::T_RBRACKET)) {
        if (match(Tag::T_COMMA) || match(Tag::T_SEMI)) {
            continue;
        }

        const std::size_t before = cursor();
        appendListItem(parseExpression());
        if (cursor() == before) {
            (void)advance();
            continue;
        }

        if (!match(Tag::T_COMMA) && !match(Tag::T_SEMI) &&
            !check(Tag::T_RBRACKET)) {
            errorExpected(Tag::T_COMMA);
            synchronizeStatement();
        }
    }

    if (!expect(Tag::T_RBRACKET)) {
        errorUnclosed(Tag::T_LBRACKET);
    }

    const ListRange elements = commitList(element_list);
    Node::Data data{};
    data.list.start = elements.at;
    data.list.len = elements.count;
    return makeNode(Node::Tag::ArrayInit, static_cast<Node::TIndex>(start),
                    data, static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseMatch() {
    const std::size_t start = cursor();
    (void)advance();

    if (check(Tag::T_LPAREN)) {
        (void)parseParen();
    } else if (!isStatementBoundary(peekTag())) {
        (void)parseExpression(1, false);
    }

    const std::size_t arm_list = beginList();
    if (!expect(Tag::T_LCURLY)) {
        synchronizeMember();
        Node::Data data{};
        data.list.start = Node::ENull;
        data.list.len = 0;
        return makeNode(Node::Tag::Block, static_cast<Node::TIndex>(start),
                        data, static_cast<Node::TIndex>(start),
                        previousIndex());
    }

    while (!atEnd() && !check(Tag::T_RCURLY)) {
        if (match(Tag::T_COMMA) || match(Tag::T_SEMI) ||
            match(Tag::T_DOC_COMMENT)) {
            continue;
        }

        const std::size_t pattern_start = cursor();
        (void)parseExpression(1, false);
        if (!expect(Tag::T_FATARROW)) {
            synchronizeMember();
            continue;
        }

        const Node::NIndex value =
            check(Tag::T_LCURLY) ? parseBlock() : parseExpression(1, true);

        Node::Data statement_data{};
        statement_data.pair.a = value;
        Node::TIndex first = currentIndex();
        if (isNode(value)) {
            first = m_ast.firstToken(value);
            if (first == Node::TNull) {
                first = static_cast<Node::TIndex>(pattern_start);
            }
        }
        if (first == Node::TNull) {
            first = static_cast<Node::TIndex>(pattern_start);
        }
        appendListItem(makeNode(Node::Tag::ExprStmt, first, statement_data,
                                first, previousIndex()));
    }

    if (!expect(Tag::T_RCURLY)) {
        errorUnclosed(Tag::T_LCURLY);
    }

    const ListRange arms = commitList(arm_list);
    Node::Data data{};
    data.list.start = arms.at;
    data.list.len = arms.count;
    return makeNode(Node::Tag::Block, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

ast::Node::NIndex Parser::parseClosure(ast::Node::TIndex start_token) {
    (void)expect(Tag::T_LBRACKET);
    (void)expect(Tag::T_RBRACKET);

    const std::size_t param_list = beginList();
    parseParamList(true);
    return finishFn(start_token, Node::TNull, param_list);
}

Parser::ListRange Parser::parseArguments() {
    const std::size_t arg_list = beginList();
    if (!expect(Tag::T_LPAREN)) {
        return {};
    }

    while (!atEnd() && !check(Tag::T_RPAREN)) {
        if (match(Tag::T_COMMA) || match(Tag::T_SEMI)) {
            continue;
        }

        const std::size_t before = cursor();
        appendListItem(parseExpression());
        if (cursor() == before) {
            (void)advance();
            continue;
        }

        if (!match(Tag::T_COMMA) && !match(Tag::T_SEMI) &&
            !check(Tag::T_RPAREN)) {
            errorExpected(Tag::T_COMMA);
            synchronizeStatement();
        }
    }

    if (!expect(Tag::T_RPAREN)) {
        errorUnclosed(Tag::T_LPAREN);
    }
    return commitList(arg_list);
}

// -----------------------------------------------------------------------
// Types
// -----------------------------------------------------------------------
ast::Node::NIndex Parser::parseType() {
    const std::size_t start = cursor();

    while (check(Tag::T_CONST)) {
        (void)advance();
    }

    Node::NIndex type = Node::NNull;

    if (check(Tag::T_MUL) || check(Tag::T_BITAND)) {
        const Node::TIndex op = currentIndex();
        (void)advance();
        const Node::NIndex pointee = parseType();
        Node::Data data{};
        data.pair.a = pointee;
        type = makeNode(Node::Tag::TypePointer, op, data,
                        static_cast<Node::TIndex>(start),
                        m_ast.lastToken(pointee));
    } else if (check(Tag::T_DOTDOT)) {
        (void)advance();
        (void)match(Tag::T_DOT);
        type = parseType();
    } else if (check(Tag::T_LBRACKET)) {
        const Node::TIndex open = currentIndex();
        (void)advance();
        if (match(Tag::T_RBRACKET)) {
            Node::Data data{};
            data.binary.lhs = Node::NNull;
            data.binary.rhs = Node::NNull;
            type = makeNode(Node::Tag::TypeArray, open, data, open,
                            previousIndex());
        } else {
            const Node::NIndex element = parseType();
            Node::NIndex length = Node::NNull;
            if (match(Tag::T_SEMI)) {
                length = parseExpression(1, true);
            }
            (void)expect(Tag::T_RBRACKET);
            Node::Data data{};
            data.binary.lhs = element;
            data.binary.rhs = length;
            type = makeNode(Node::Tag::TypeArray, open, data, open,
                            previousIndex());
        }
    } else if (check(Tag::T_FUNC)) {
        type = parseTypeFn();
    } else if (check(Tag::T_LPAREN)) {
        // Tuple type: `(i32, f64, u8)`. The compact AST has no tuple-type
        // node, so the first element represents the type and the remaining
        // elements are parsed for syntax and diagnostics.
        const Node::TIndex open = currentIndex();
        (void)advance();
        type = parseType();
        while (match(Tag::T_COMMA)) {
            if (check(Tag::T_RPAREN)) {
                break;
            }
            (void)parseType();
        }
        (void)expect(Tag::T_RPAREN);
        if (type != Node::NNull) {
            m_ast.setNodeRange(type, open, previousIndex());
        }
    } else if (check(Tag::T_IDENT) || check(Tag::T_SELF)) {
        const Node::TIndex name = currentIndex();
        (void)advance();

        while (match(Tag::T_COLONCOLON)) {
            if (check(Tag::T_IDENT) || check(Tag::T_SELF)) {
                (void)advance();
            } else {
                errorExpected(Tag::T_IDENT);
                break;
            }
        }

        if (check(Tag::T_LT)) {
            skipGenericArgs();
        }

        Node::Data data{};
        type = makeNode(Node::Tag::TypeName, name, data, name, previousIndex());
    } else {
        errorExpected(Tag::T_IDENT);
        type = makeMalformed();
    }

    for (;;) {
        if (match(Tag::T_LBRACKET)) {
            const Node::TIndex open = previousIndex();
            if (match(Tag::T_COLON)) {
                // Slice suffix: `&i32[:]`.
                (void)expect(Tag::T_RBRACKET);
                Node::Data data{};
                data.binary.lhs = type;
                data.binary.rhs = Node::NNull;
                type = makeNode(Node::Tag::TypeArray, open, data,
                                m_ast.firstToken(type), previousIndex());
            } else if (match(Tag::T_RBRACKET)) {
                Node::Data data{};
                data.binary.lhs = type;
                data.binary.rhs = Node::NNull;
                type = makeNode(Node::Tag::TypeArray, open, data,
                                m_ast.firstToken(type), previousIndex());
            } else {
                const Node::NIndex length = parseExpression(1, true);
                (void)expect(Tag::T_RBRACKET);
                Node::Data data{};
                data.binary.lhs = type;
                data.binary.rhs = length;
                type = makeNode(Node::Tag::TypeArray, open, data,
                                m_ast.firstToken(type), previousIndex());
            }
            continue;
        }

        if (match(Tag::T_QUESTION)) {
            m_ast.setNodeRange(type, static_cast<Node::TIndex>(start),
                               previousIndex());
            continue;
        }
        break;
    }

    if (type != Node::NNull) {
        m_ast.setNodeRange(type, static_cast<Node::TIndex>(start),
                           m_ast.lastToken(type));
    }
    return type;
}

ast::Node::NIndex Parser::parseTypeFn() {
    const std::size_t start = cursor();
    (void)advance();

    const std::size_t param_list = beginList();
    if (match(Tag::T_LPAREN)) {
        while (!atEnd() && !check(Tag::T_RPAREN)) {
            if (match(Tag::T_COMMA) || match(Tag::T_SEMI)) {
                continue;
            }
            appendListItem(parseType());
            (void)(match(Tag::T_COMMA) || match(Tag::T_SEMI));
        }
        (void)expect(Tag::T_RPAREN);
    }

    Node::NIndex return_type = Node::NNull;
    if (match(Tag::T_ARROW)) {
        return_type = parseType();
    }

    const std::uint32_t param_count =
        static_cast<std::uint32_t>(m_list_scratch.size() - param_list);
    (void)param_count;
    appendListItem(return_type);
    const ListRange params = commitList(param_list);
    Node::Data data{};
    data.pair.a = params.at;
    data.pair.b = Node::NNull;
    return makeNode(Node::Tag::TypeFn, static_cast<Node::TIndex>(start), data,
                    static_cast<Node::TIndex>(start), previousIndex());
}

// -----------------------------------------------------------------------
// Generic / helper routines
// -----------------------------------------------------------------------
ast::Node::NIndex Parser::makeMalformed() {
    const Node::TIndex token = currentIndex();
    const Tag tag = peekTag();
    if (token != Node::TNull && tag != Tag::T_EOF && !isClosing(tag)) {
        (void)advance();
    }

    Node::Data data{};
    return makeNode(Node::Tag::Malformed, token, data, token, token);
}

ast::Node::NIndex Parser::makeNode(ast::Node::Tag tag,
                                   ast::Node::TIndex main_token,
                                   const ast::Node::Data& data,
                                   ast::Node::TIndex first,
                                   ast::Node::TIndex last) {
    if (last == Node::TNull) {
        last = first;
    }
    return m_ast.addNode(tag, main_token, data, first, last);
}

int Parser::precedence(Token::Tag tag) noexcept {
    switch (tag) {
        case Tag::T_OROR:
        case Tag::T_KW_OR:
            return 1;
        case Tag::T_ANDAND:
        case Tag::T_KW_AND:
            return 2;
        case Tag::T_BITOR:
            return 3;
        case Tag::T_XOR:
        case Tag::T_KW_XOR:
            return 4;
        case Tag::T_BITAND:
            return 5;
        case Tag::T_EQ:
        case Tag::T_NEQ:
            return 6;
        case Tag::T_LT:
        case Tag::T_GT:
        case Tag::T_LTEQ:
        case Tag::T_GTEQ:
            return 7;
        case Tag::T_SHL:
        case Tag::T_SHR:
            return 8;
        case Tag::T_PLUS:
        case Tag::T_MINUS:
            return 9;
        case Tag::T_MUL:
        case Tag::T_DIV:
        case Tag::T_MOD:
            return 10;
        default:
            return 0;
    }
}

bool Parser::rightAssociative(Token::Tag tag) noexcept {
    return isAssignmentOperator(tag);
}

bool Parser::isAssignment(Token::Tag tag) noexcept {
    return isAssignmentOperator(tag);
}

bool Parser::startsExpression(Token::Tag tag) noexcept {
    return isExpressionStarter(tag);
}

bool Parser::startsDeclaration(Token::Tag tag) noexcept {
    return isDeclarationStarter(tag);
}

// =======================================================================
// Import targets
// =======================================================================
[[nodiscard]] ImportSpec parseImportSpec(std::string_view text) {
    ImportSpec spec;
    if (text.size() < 3 || text.front() != '"' || text.back() != '"') {
        return spec;
    }

    text.remove_prefix(1);
    text.remove_suffix(1);
    if (text.empty()) {
        return spec;
    }

    const std::size_t selection = text.find("::{");
    if (selection == std::string_view::npos) {
        if (text.find('{') != std::string_view::npos ||
            text.find('}') != std::string_view::npos) {
            return spec;
        }
        spec.module.assign(text);
        spec.valid = !spec.module.empty();
        return spec;
    }

    spec.module.assign(text.substr(0, selection));
    if (spec.module.empty()) {
        return spec;
    }

    std::string_view symbols = text.substr(selection + 3);
    if (symbols.empty() || symbols.back() != '}') {
        return spec;
    }
    symbols.remove_suffix(1);

    bool expect_symbol = true;
    std::size_t start = 0;
    for (std::size_t index = 0; index <= symbols.size(); ++index) {
        const bool at_end = index == symbols.size();
        if (at_end && start >= symbols.size() && index != 0) {
            // A trailing comma leaves an empty selected-symbol slot.
            return spec;
        }
        const char ch = at_end ? ',' : symbols[index];
        if (ch == ',') {
            std::string_view symbol = symbols.substr(start, index - start);
            while (!symbol.empty() &&
                   (symbol.front() == ' ' || symbol.front() == '\t')) {
                symbol.remove_prefix(1);
            }
            while (!symbol.empty() &&
                   (symbol.back() == ' ' || symbol.back() == '\t')) {
                symbol.remove_suffix(1);
            }
            if (symbol.empty()) {
                if (expect_symbol) {
                    return spec;
                }
            } else {
                spec.symbols.emplace_back(symbol);
                expect_symbol = false;
            }
            start = index + 1;
        } else if (ch != ' ' && ch != '\t') {
            expect_symbol = false;
        }
    }

    if (expect_symbol) {
        return spec;
    }
    spec.valid = true;
    return spec;
}

[[nodiscard]] bool isValidImportSyntax(std::string_view text) {
    return parseImportSpec(text).valid;
}

// =======================================================================
// Literal decoding
// =======================================================================

namespace {
/**
 * @brief Stores a failure message when an error sink is supplied.
 *
 * @param[out] error Optional error sink.
 * @param[in] message Failure reason.
 * @param[in] offset Byte offset where decoding failed.
 */
void set_error(LiteralError* error, std::string message,
               std::size_t offset = 0) {
    if (error != nullptr) {
        error->message = std::move(message);
        error->offset = offset;
    }
}

/**
 * @brief Returns the numeric value of one hexadecimal digit.
 *
 * @param[in] ch Character to decode.
 * @return Value in `[0, 15]`, or `-1` when not a hex digit.
 */
[[nodiscard]] int hex_value(char ch) noexcept {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

/**
 * @brief Removes every `_` digit separator.
 *
 * @param[in] text Numeric text.
 * @return Text without separators.
 */
[[nodiscard]] std::string remove_separators(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (char ch : text) {
        if (ch != '_') {
            result.push_back(ch);
        }
    }
    return result;
}

/**
 * @brief One recognized numeric type suffix.
 */
struct Suffix {
    std::string_view text;  ///< Suffix spelling such as `u8`.
    unsigned bit_width;     ///< Target width in bits.
    bool is_signed;         ///< Signedness of the target type.
    bool floating;          ///< True for `f32`/`f64`.
};

/**
 * @brief Matches a known numeric suffix at the end of `text`.
 *
 * Hexadecimal integers whose trailing digits resemble `f32`/`f64` are
 * not reinterpreted when `allow_float` is false.
 *
 * @param[in] text Literal text.
 * @param[out] body Literal text with the suffix removed.
 * @param[in] allow_float True to consider floating-point suffixes.
 * @return Matched suffix, or null when none applies.
 */
[[nodiscard]] const Suffix* match_suffix(std::string_view text,
                                         std::string_view& body,
                                         bool allow_float) noexcept {
    static constexpr Suffix suffixes[] = {
        {"isize", 64, true, false}, {"usize", 64, false, false},
        {"i128", 128, true, false}, {"u128", 128, false, false},
        {"i64", 64, true, false},   {"u64", 64, false, false},
        {"i32", 32, true, false},   {"u32", 32, false, false},
        {"i16", 16, true, false},   {"u16", 16, false, false},
        {"i8", 8, true, false},     {"u8", 8, false, false},
        {"f64", 64, true, true},    {"f32", 32, true, true},
    };

    for (const Suffix& suffix : suffixes) {
        if (!allow_float && suffix.floating) {
            continue;
        }
        if (text.size() <= suffix.text.size() || !text.ends_with(suffix.text)) {
            continue;
        }
        const std::string_view candidate =
            text.substr(0, text.size() - suffix.text.size());
        if (candidate.empty()) {
            continue;
        }
        // A hexadecimal integer may end in hex digits that look like
        // an `f32`/`f64` suffix. Do not reinterpret those digits.
        if (suffix.floating &&
            (candidate.starts_with("0x") || candidate.starts_with("0X"))) {
            continue;
        }
        body = candidate;
        return &suffix;
    }
    return nullptr;
}

/**
 * @brief Parses digits in `base` with overflow checking.
 *
 * @param[in] text Digits only; separators must already be removed.
 * @param[in] base Numeric base in `[2, 16]`.
 * @param[out] value Parsed value on success.
 * @return True when every character is a valid digit and no overflow
 *         occurs.
 */
[[nodiscard]] bool parse_unsigned_digits(std::string_view text, unsigned base,
                                         std::uint64_t& value) noexcept {
    if (text.empty()) {
        return false;
    }
    value = 0;
    for (char ch : text) {
        const int digit = hex_value(ch);
        if (digit < 0 || static_cast<unsigned>(digit) >= base) {
            return false;
        }
        if (value > (std::numeric_limits<std::uint64_t>::max() -
                     static_cast<std::uint64_t>(digit)) /
                        base) {
            return false;
        }
        value = value * base + static_cast<std::uint64_t>(digit);
    }
    return true;
}

/**
 * @brief Decodes one UTF-8 scalar at `index`.
 *
 * Rejects overlong forms, surrogates, values above `U+10FFFF`,
 * truncated sequences, and invalid continuation bytes.
 *
 * @param[in] text Source bytes.
 * @param[in] index Offset of the first sequence byte.
 * @param[out] value Decoded scalar on success.
 * @param[out] length Encoded byte length on success.
 * @return True when a valid scalar was decoded.
 */
[[nodiscard]] bool decode_utf8(std::string_view text, std::size_t index,
                               char32_t& value, std::size_t& length) noexcept {
    if (index >= text.size()) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(text[index]);
    if (first < 0x80) {
        value = first;
        length = 1;
        return true;
    }
    unsigned count = 0;
    char32_t result = 0;
    if ((first & 0xE0) == 0xC0) {
        count = 2;
        result = first & 0x1F;
    } else if ((first & 0xF0) == 0xE0) {
        count = 3;
        result = first & 0x0F;
    } else if ((first & 0xF8) == 0xF0) {
        count = 4;
        result = first & 0x07;
    } else {
        return false;
    }
    if (index + count > text.size()) {
        return false;
    }
    for (unsigned offset = 1; offset < count; ++offset) {
        const unsigned char next =
            static_cast<unsigned char>(text[index + offset]);
        if ((next & 0xC0) != 0x80) {
            return false;
        }
        result = (result << 6) | (next & 0x3F);
    }
    if ((count == 2 && result < 0x80) || (count == 3 && result < 0x800) ||
        (count == 4 && result < 0x10000) || result > 0x10FFFF ||
        (result >= 0xD800 && result <= 0xDFFF)) {
        return false;
    }
    value = result;
    length = count;
    return true;
}

/**
 * @brief Decodes one backslash escape starting at `index`.
 *
 * Supports C short escapes, one to three octal digits, `\xNN`,
 * `\uXXXX`, `\UXXXXXXXX`, and `\u{...}`.
 *
 * @param[in] text Quoted-literal text.
 * @param[in,out] index Offset of the backslash; advanced past the
 *        consumed escape on success.
 * @param[out] value Decoded scalar on success.
 * @return True when the escape is complete and in range.
 */
[[nodiscard]] bool parse_escape(std::string_view text, std::size_t& index,
                                char32_t& value) {
    if (index >= text.size() || text[index] != '\\') {
        return false;
    }
    ++index;
    if (index >= text.size()) {
        return false;
    }
    const char escape = text[index++];
    switch (escape) {
        case 'a':
            value = 0x07;
            return true;
        case 'b':
            value = 0x08;
            return true;
        case 'f':
            value = 0x0C;
            return true;
        case 'n':
            value = 0x0A;
            return true;
        case 'r':
            value = 0x0D;
            return true;
        case 't':
            value = 0x09;
            return true;
        case 'v':
            value = 0x0B;
            return true;
        case '\\':
        case '\'':
        case '"':
        case '?':
            value = static_cast<unsigned char>(escape);
            return true;
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7': {
            unsigned result = static_cast<unsigned>(escape - '0');
            for (unsigned count = 1; count < 3 && index < text.size() &&
                                     text[index] >= '0' && text[index] <= '7';
                 ++count) {
                result = result * 8 + static_cast<unsigned>(text[index] - '0');
                ++index;
            }
            value = result;
            return true;
        }
        case 'x': {
            unsigned result = 0;
            unsigned count = 0;
            while (count < 2 && index < text.size()) {
                const int digit = hex_value(text[index]);
                if (digit < 0) {
                    break;
                }
                result = result * 16 + static_cast<unsigned>(digit);
                ++index;
                ++count;
            }
            if (count == 0) {
                return false;
            }
            value = result;
            return true;
        }
        case 'u':
        case 'U': {
            unsigned count = escape == 'u' ? 4 : 8;
            if (escape == 'u' && index < text.size() && text[index] == '{') {
                ++index;
                char32_t result = 0;
                unsigned digits = 0;
                while (index < text.size() && text[index] != '}') {
                    const int digit = hex_value(text[index]);
                    if (digit < 0 || digits >= 8) {
                        return false;
                    }
                    result = (result << 4) | static_cast<char32_t>(digit);
                    ++index;
                    ++digits;
                }
                if (index >= text.size() || text[index] != '}' || digits == 0 ||
                    result > 0x10FFFF ||
                    (result >= 0xD800 && result <= 0xDFFF)) {
                    return false;
                }
                ++index;
                value = result;
                return true;
            }
            char32_t result = 0;
            for (unsigned digit_index = 0; digit_index < count; ++digit_index) {
                if (index >= text.size()) {
                    return false;
                }
                const int digit = hex_value(text[index]);
                if (digit < 0) {
                    return false;
                }
                result = (result << 4) | static_cast<char32_t>(digit);
                ++index;
            }
            if (result > 0x10FFFF || (result >= 0xD800 && result <= 0xDFFF)) {
                return false;
            }
            value = result;
            return true;
        }
        default:
            return false;
    }
}

/**
 * @brief Decodes the body of a quoted string or character literal.
 *
 * @param[in] text Literal text including both quotes.
 * @param[in] quote Required opening/closing quote character.
 * @param[out] error Optional failure details.
 * @return Decoded scalars, or `std::nullopt` on a malformed literal.
 */
[[nodiscard]] std::optional<std::vector<char32_t>> decode_quoted(
    std::string_view text, char quote, LiteralError* error) {
    if (text.size() < 2 || text.front() != quote || text.back() != quote) {
        set_error(error, "malformed quoted literal");
        return std::nullopt;
    }

    std::vector<char32_t> values;
    for (std::size_t index = 1; index + 1 < text.size();) {
        if (text[index] == '\\') {
            char32_t value = 0;
            if (!parse_escape(text, index, value)) {
                set_error(error, "invalid escape sequence", index);
                return std::nullopt;
            }
            values.push_back(value);
            continue;
        }

        char32_t value = 0;
        std::size_t length = 0;
        if (!decode_utf8(text, index, value, length)) {
            set_error(error, "invalid UTF-8 in literal", index);
            return std::nullopt;
        }
        values.push_back(value);
        index += length;
    }
    return values;
}
}  // namespace

[[nodiscard]] static std::string encode_utf8(char32_t value);

std::optional<IntegerLiteral> parseIntegerLiteral(std::string_view text,
                                                  LiteralError* error) {
    if (text.empty()) {
        set_error(error, "empty integer literal");
        return std::nullopt;
    }

    IntegerLiteral result;
    if (text.front() == '+' || text.front() == '-') {
        result.negative = text.front() == '-';
        text.remove_prefix(1);
    }

    std::string_view body = text;
    const Suffix* suffix = match_suffix(text, body, false);
    if (suffix != nullptr) {
        result.has_suffix = true;
        result.suffix.assign(suffix->text);
        result.bit_width = suffix->bit_width;
        result.is_signed = suffix->is_signed;
    }

    const std::string cleaned = remove_separators(body);
    std::string_view digits = cleaned;
    if (digits.size() >= 2 && digits[0] == '0') {
        switch (digits[1]) {
            case 'x':
            case 'X':
                result.base = 16;
                digits.remove_prefix(2);
                break;
            case 'b':
            case 'B':
                result.base = 2;
                digits.remove_prefix(2);
                break;
            case 'o':
            case 'O':
                result.base = 8;
                digits.remove_prefix(2);
                break;
            default:
                break;
        }
    }

    if (digits.empty() ||
        !parse_unsigned_digits(digits, result.base, result.value)) {
        set_error(error, "invalid or overflowing integer literal");
        return std::nullopt;
    }
    if (result.negative &&
        result.value > static_cast<std::uint64_t>(
                           std::numeric_limits<std::int64_t>::max()) +
                           1) {
        set_error(error, "integer literal is out of range");
        return std::nullopt;
    }
    return result;
}

std::optional<FloatLiteral> parseFloatLiteral(std::string_view text,
                                              LiteralError* error) {
    if (text.empty()) {
        set_error(error, "empty floating-point literal");
        return std::nullopt;
    }

    FloatLiteral result;
    std::string_view body = text;
    const Suffix* suffix = match_suffix(text, body, true);
    if (suffix != nullptr && suffix->floating) {
        result.has_suffix = true;
        result.suffix.assign(suffix->text);
        result.bit_width = suffix->bit_width;
    }

    const std::string cleaned = remove_separators(body);
    double value = 0.0;
    if (cleaned.size() > 2 && cleaned[0] == '0' &&
        (cleaned[1] == 'x' || cleaned[1] == 'X')) {
        const auto parsed =
            std::from_chars(cleaned.data() + 2, cleaned.data() + cleaned.size(),
                            value, std::chars_format::hex);
        if (parsed.ec != std::errc{} ||
            parsed.ptr != cleaned.data() + cleaned.size()) {
            set_error(error, "invalid hexadecimal floating-point literal");
            return std::nullopt;
        }
    } else {
        const auto parsed =
            std::from_chars(cleaned.data(), cleaned.data() + cleaned.size(),
                            value, std::chars_format::general);
        if (parsed.ec != std::errc{} ||
            parsed.ptr != cleaned.data() + cleaned.size()) {
            set_error(error, "invalid floating-point literal");
            return std::nullopt;
        }
    }
    result.value = value;
    return result;
}

std::optional<std::string> decodeStringLiteral(std::string_view text,
                                               LiteralError* error) {
    const auto values = decode_quoted(text, '"', error);
    if (!values) {
        return std::nullopt;
    }
    std::string result;
    for (char32_t value : *values) {
        result.append(encode_utf8(value));
    }
    return result;
}

std::optional<char32_t> decodeCharLiteral(std::string_view text,
                                          LiteralError* error) {
    const auto values = decode_quoted(text, '\'', error);
    if (!values) {
        return std::nullopt;
    }
    if (values->size() != 1) {
        set_error(error, "character literal must contain one scalar value");
        return std::nullopt;
    }
    return values->front();
}

/**
 * @brief Encodes one Unicode scalar value as UTF-8 bytes.
 *
 * @param[in] value Scalar value to encode.
 * @return UTF-8 encoding of `value`.
 */
[[nodiscard]] static std::string encode_utf8(char32_t value) {
    std::string result;
    if (value <= 0x7F) {
        result.push_back(static_cast<char>(value));
    } else if (value <= 0x7FF) {
        result.push_back(static_cast<char>(0xC0 | (value >> 6)));
        result.push_back(static_cast<char>(0x80 | (value & 0x3F)));
    } else if (value <= 0xFFFF) {
        result.push_back(static_cast<char>(0xE0 | (value >> 12)));
        result.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
        result.push_back(static_cast<char>(0x80 | (value & 0x3F)));
    } else {
        result.push_back(static_cast<char>(0xF0 | (value >> 18)));
        result.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3F)));
        result.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
        result.push_back(static_cast<char>(0x80 | (value & 0x3F)));
    }
    return result;
}

}  // namespace cora::parser
