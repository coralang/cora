/**
 * @file Parser.h
 * @brief Declares the recursive-descent Cora parser, import-target parsing,
 *        literal decoding, and the diagnostic bridge.
 *
 * The parser consumes a token pool produced by the lexer and appends compact
 * nodes, extra-data words, and diagnostics to an existing `ast::AST`. It
 * performs syntax analysis only; names and types are not resolved. Import
 * specifiers and literal spellings are decoded here so later phases consume
 * structured values instead of re-parsing token text.
 */
#ifndef CORA_PARSE_PARSER_H
#define CORA_PARSE_PARSER_H

#include <Cora/AST/AST.h>
#include <Cora/Core/DiagnosticCodes.h>
#include <Cora/Lexer/Token.h>
#include <Cora/Parser/Config.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cora::diag {
class DiagnosticEngine;  ///< Sink for translated parser diagnostics.
}

namespace cora::parser {

using namespace cora::core;  ///< Source spans and file identities.
using namespace cora::diag;  ///< Diagnostic IDs and severities.
using Token = cora::Token;   ///< Lexical token type.
using Tag = Token::Tag;      ///< Token tag type.

// -----------------------------------------------------------------------
// Import targets
// -----------------------------------------------------------------------
/**
 * @brief Result of parsing one import target.
 *
 * The importer receives `module` without surrounding quotes and, when the
 * source selected individual declarations, the names in `symbols` in source
 * order. Duplicate selected names are preserved.
 */
struct ImportSpec {
    bool valid = false;  ///< True when the specifier parsed successfully.
    std::string module;  ///< Module path without surrounding quotes.
    std::vector<std::string>
        symbols;  ///< Selected symbols; empty means whole module.
};

/**
 * @brief Parses an import target such as `"calc"` or `"std::io::{a, b}"`.
 *
 * The target must include its surrounding quotes. Empty modules, empty
 * selection slots, stray braces, and a trailing comma are rejected.
 *
 * @param[in] text Import target including surrounding quotes.
 * @return Parsed specifier; `valid` is false on malformed input.
 */
[[nodiscard]] ImportSpec parseImportSpec(std::string_view text);

/**
 * @brief Checks whether `text` is a syntactically valid import target.
 *
 * @param[in] text Import target including surrounding quotes.
 * @return True when `parseImportSpec` would report a valid specifier.
 */
[[nodiscard]] bool isValidImportSyntax(std::string_view text);

// -----------------------------------------------------------------------
// Literal decoding
// -----------------------------------------------------------------------
/**
 * @brief Failure details from a literal parser.
 */
struct LiteralError {
    std::string message;  ///< Human-readable failure reason.
    std::size_t offset =
        0;  ///< Byte offset in the input where decoding failed.
};

/**
 * @brief Decoded integer literal and its target type information.
 */
struct IntegerLiteral {
    std::uint64_t value = 0;  ///< Magnitude; sign is stored separately.
    bool negative = false;    ///< True when the literal was negated.
    unsigned base = 10;       ///< Numeric base (2, 8, 10, or 16).
    unsigned bit_width = 64;  ///< Target width selected by suffix or default.
    bool is_signed = true;    ///< True for signed target types.
    bool has_suffix = false;  ///< True when a type suffix was present.
    std::string suffix;       ///< Suffix text such as `u8` or `i32`.
};

/**
 * @brief Decoded floating-point literal and its target type information.
 */
struct FloatLiteral {
    double value = 0.0;       ///< Decoded value.
    unsigned bit_width = 64;  ///< Target width selected by suffix or default.
    bool has_suffix = false;  ///< True when a type suffix was present.
    std::string suffix;       ///< Suffix text such as `f32`.
};

/**
 * @brief Parses an integer literal.
 *
 * Supports base prefixes, digit separators, and target-width suffixes.
 * Overflow and malformed digits are reported through `error`.
 *
 * @param[in] text Literal text, optionally signed and suffixed.
 * @param[out] error Optional failure details.
 * @return Decoded literal, or `std::nullopt` on malformed input/overflow.
 */
[[nodiscard]] std::optional<IntegerLiteral> parseIntegerLiteral(
    std::string_view text, LiteralError* error = nullptr);

/**
 * @brief Parses a floating-point literal.
 *
 * Supports decimal and hexadecimal spellings plus `f32`/`f64` suffixes.
 *
 * @param[in] text Literal text, optionally signed and suffixed.
 * @param[out] error Optional failure details.
 * @return Decoded literal, or `std::nullopt` on malformed input.
 */
[[nodiscard]] std::optional<FloatLiteral> parseFloatLiteral(
    std::string_view text, LiteralError* error = nullptr);

/**
 * @brief Decodes a quoted string literal into UTF-8 bytes.
 *
 * Escape processing covers C escapes, octal, hexadecimal, and Unicode
 * scalar values.
 *
 * @param[in] text Literal text including surrounding quotes.
 * @param[out] error Optional failure details.
 * @return Decoded bytes, or `std::nullopt` on a malformed escape or quote.
 */
[[nodiscard]] std::optional<std::string> decodeStringLiteral(
    std::string_view text, LiteralError* error = nullptr);

/**
 * @brief Decodes a quoted character literal.
 *
 * @param[in] text Literal text including surrounding quotes.
 * @param[out] error Optional failure details.
 * @return Unicode scalar value, or `std::nullopt` when not exactly one
 *         scalar.
 */
[[nodiscard]] std::optional<char32_t> decodeCharLiteral(
    std::string_view text, LiteralError* error = nullptr);

/**
 * @brief Recursive-descent declaration/statement parser with Pratt
 *        expressions.
 *
 * Declarations and statements are parsed by dedicated recursive-descent
 * routines. Expressions use precedence climbing (Pratt parsing), so each
 * binary operator consumes one left and one right operand and precedence
 * is carried as an integer rather than encoded in a routine per level.
 *
 * The parser borrows the destination `AST` and its token pool; both must
 * outlive the parser. Construction does not parse; `parse()` performs the
 * pass and returns the same tree. The parser is single-threaded.
 *
 * Recovery is statement- and declaration-oriented: on a syntax error the
 * parser records a diagnostic and skips to a synchronization token when
 * `Config::errorRecovery` is enabled.
 */
class Parser final {
   public:
    /**
     * @brief Creates a parser over `source`.
     *
     * The source bytes are copied into the parser-owned tree and scanned by
     * the lexer. Construction does not parse; `parse()` performs the pass.
     *
     * @param[in] source Source bytes.
     * @param[in] config Parser policy.
     */
    explicit Parser(std::string_view source, Config config = {});

    /**
     * @brief Parses the full token stream.
     *
     * @return Const reference to the populated tree.
     */
    [[nodiscard]] const ast::AST& parse();

    /// @brief Returns the owned tree.
    [[nodiscard]] ast::AST& ast() noexcept { return m_ast; }
    /// @brief Returns the owned tree.
    [[nodiscard]] const ast::AST& ast() const noexcept { return m_ast; }

   private:
    /**
     * @brief Half-open range of node or token words in `AST::extra_data`.
     */
    struct ListRange {
        ast::Node::EIndex at =
            ast::Node::ENull;     ///< First list word, or `ENull`.
        std::uint32_t count = 0;  ///< Number of list words.
    };

    /**
     * @brief Marks the start of a list under construction.
     *
     * Lists are staged in `m_list_scratch` so nested parse routines can
     * append their own temporaries without interleaving the outer list.
     *
     * @return Scratch index of the first list element.
     */
    [[nodiscard]] std::size_t beginList() noexcept {
        return m_list_scratch.size();
    }
    /**
     * @brief Appends one word to the list under construction.
     *
     * @param[in] item Node or token index to append.
     */
    void appendListItem(ast::Node::NIndex item) {
        m_list_scratch.push_back(item);
    }
    /**
     * @brief Commits a staged list to `AST::extra_data`.
     *
     * The words from `start` through the current scratch end are copied
     * into the tree and then popped, restoring any enclosing list.
     *
     * @param[in] start Scratch index returned by `beginList`.
     * @return Committed extra-data range.
     */
    [[nodiscard]] ListRange commitList(std::size_t start);

    /**
     * @brief Finalizes the root node and declaration ranges.
     */
    void finishRoot();
    /**
     * @brief Records a parsed top-level declaration range.
     *
     * @param[in] node Declaration root node.
     * @param[in] node_begin First node index owned by the declaration.
     * @param[in] extra_begin First extra-data index owned by the declaration.
     */
    void addParsedDecl(ast::Node::NIndex node, std::size_t node_begin,
                       std::size_t extra_begin);

    /**
     * @brief Returns the token `lookahead` positions ahead without consuming
     * it.
     *
     * @param[in] lookahead Number of tokens to skip.
     * @return Token at the lookahead position, or `T_EOF` past the end.
     */
    [[nodiscard]] Token peek(std::size_t lookahead = 0) const;
    /**
     * @brief Returns the tag `lookahead` positions ahead.
     *
     * @param[in] lookahead Number of tokens to skip.
     * @return Token tag at the lookahead position.
     */
    [[nodiscard]] Token::Tag peekTag(std::size_t lookahead = 0) const;
    /**
     * @brief Consumes and returns the current token.
     *
     * @return Consumed token, or `T_EOF` at the end.
     */
    [[nodiscard]] Token advance();
    /**
     * @brief Returns true when the current token has `tag`.
     *
     * @param[in] tag Tag to test.
     * @return True on a match.
     */
    [[nodiscard]] bool check(Token::Tag tag) const;
    /**
     * @brief Consumes the current token when it has `tag`.
     *
     * @param[in] tag Tag to match.
     * @return True when the token was consumed.
     */
    [[nodiscard]] bool match(Token::Tag tag);
    /**
     * @brief Consumes `tag` or reports an expected-token error.
     *
     * @param[in] tag Expected tag.
     * @return True when the token was consumed.
     */
    [[nodiscard]] bool expect(Token::Tag tag);
    /**
     * @brief Returns true when the cursor is at end of input.
     *
     * @return True at `T_EOF`.
     */
    [[nodiscard]] bool atEnd() const;
    /**
     * @brief Returns the current token cursor.
     *
     * @return Zero-based token index.
     */
    [[nodiscard]] std::size_t cursor() const noexcept { return m_cursor; }
    /**
     * @brief Returns the AST token index of the current token.
     *
     * @return Token index, or `TNull` when unavailable.
     */
    [[nodiscard]] ast::Node::TIndex currentIndex() const noexcept;
    /**
     * @brief Returns the AST token index of the previous token.
     *
     * @return Token index, or `TNull` when unavailable.
     */
    [[nodiscard]] ast::Node::TIndex previousIndex() const noexcept;
    /**
     * @brief Returns the number of non-sentinel tokens.
     *
     * @return Content token count.
     */
    [[nodiscard]] std::size_t contentTokenCount() const noexcept;
    /**
     * @brief Enforces `Config::maxErrors` by disabling emission.
     *
     * Called after recording a diagnostic; once the limit is reached,
     * further errors are suppressed and recovery accelerates.
     */
    void markLimitIfNeeded();

    /**
     * @brief Records a parser diagnostic.
     *
     * @param[in] id Stable diagnostic ID.
     * @param[in] span Source range associated with the error.
     * @param[in] message Human-readable description.
     * @param[in] severity Diagnostic severity.
     */
    void report(DiagID id, core::SourceSpan span, std::string message,
                Severity severity = Severity::Error);
    /**
     * @brief Reports an unexpected token where `expected` was required.
     *
     * @param[in] expected Required token tag.
     */
    void errorExpected(Token::Tag expected);
    /// @brief Reports an unexpected end of input.
    void errorUnexpectedEof();
    /**
     * @brief Reports an unclosed delimiter.
     *
     * @param[in] delimiter Opening delimiter tag.
     */
    void errorUnclosed(Token::Tag delimiter);
    /// @brief Reports a missing semicolon as a warning.
    void warnMissingSemicolon();
    /**
     * @brief Returns the source span of an AST token index.
     *
     * @param[in] index Token index.
     * @return Source span; invalid when the index is unavailable.
     */
    [[nodiscard]] core::SourceSpan tokenSpan(ast::Node::TIndex index) const;
    /**
     * @brief Returns the source span of a token value.
     *
     * @param[in] token Token to locate.
     * @return Source span derived from the token's byte range.
     */
    [[nodiscard]] core::SourceSpan tokenSpan(const Token& token) const;

    /// @brief Skips tokens until a statement boundary or a safe restart.
    void synchronizeStatement();
    /// @brief Skips tokens until a top-level declaration boundary.
    void synchronizeTopLevel();
    /// @brief Skips tokens until a struct-member boundary.
    void synchronizeMember();

    /// @brief Parses every top-level declaration into the root node.
    void parseTopLevelList();
    /**
     * @brief Dispatches on the current token to a top-level declaration.
     *
     * @return Parsed declaration node, or a malformed node after recovery.
     */
    ast::Node::NIndex parseTopLevelDecl();
    /**
     * @brief Parses an `import` declaration.
     *
     * @return Import declaration node.
     */
    ast::Node::NIndex parseImportDecl();
    /**
     * @brief Parses a struct declaration.
     *
     * @param[in] named True when the declaration began with a name.
     * @return Struct declaration node.
     */
    ast::Node::NIndex parseStructDecl(bool named);
    /**
     * @brief Parses a union declaration or forward declaration.
     *
     * Unions share the `StructDecl` node tag because the AST has no distinct
     * union node; their member layout is stored in the same field list.
     *
     * @param[in] named True when the declaration began with a name.
     * @return Union declaration node.
     */
    ast::Node::NIndex parseUnionDecl(bool named);
    /**
     * @brief Parses an enum declaration or forward declaration.
     *
     * Enumerators and methods are stored as `FieldDecl` and `FnDecl` members
     * of a `StructDecl` node, matching the AST's record-like shape.
     *
     * @param[in] named True when the declaration began with a name.
     * @return Enum declaration node.
     */
    ast::Node::NIndex parseEnumDecl(bool named);
    /**
     * @brief Parses a `type` alias declaration.
     *
     * @return Type declaration node.
     */
    ast::Node::NIndex parseTypeDecl();
    /**
     * @brief Parses a function declaration and body.
     *
     * @return Function declaration node.
     */
    ast::Node::NIndex parseFnDecl();
    /**
     * @brief Parses a `let`, `var`, or `const` declaration.
     *
     * @param[in] consume_semicolon True to require the terminating semicolon.
     * @return Binding declaration node.
     */
    ast::Node::NIndex parseVarDecl(bool consume_semicolon = true);
    /**
     * @brief Parses `name := value` shorthand declarations.
     *
     * @param[in] consume_semicolon True to require the terminating semicolon.
     * @return Binding declaration node.
     */
    ast::Node::NIndex parseShorthandDecl(bool consume_semicolon = true);
    /**
     * @brief Parses `name : type = value` declarations without a keyword.
     *
     * This is the declaration form used by the language examples, for
     * example `sum : u32 = 0;`.
     *
     * @param[in] consume_semicolon True to require the terminating semicolon.
     * @return Binding declaration node.
     */
    ast::Node::NIndex parseTypedDecl(bool consume_semicolon = true);
    /**
     * @brief Parses one statement.
     *
     * @return Statement node.
     */
    ast::Node::NIndex parseStatement();
    /**
     * @brief Parses a braced block.
     *
     * @return Block node.
     */
    ast::Node::NIndex parseBlock();
    /**
     * @brief Parses a block or a single statement body.
     *
     * @return Body node.
     */
    ast::Node::NIndex parseBody();
    /**
     * @brief Parses an `if`/`else` statement.
     *
     * @return Conditional node.
     */
    ast::Node::NIndex parseIf();
    /**
     * @brief Parses a `while` loop.
     *
     * @return Loop node.
     */
    ast::Node::NIndex parseWhile();
    /**
     * @brief Parses a C-style or range-based `for` loop.
     *
     * @return Loop node.
     */
    ast::Node::NIndex parseFor();
    /**
     * @brief Parses the init/condition/step part of a C-style `for`.
     *
     * @return One of the loop parts, or a malformed node.
     */
    ast::Node::NIndex parseForInit();
    /**
     * @brief Parses a `return` statement.
     *
     * @return Return node.
     */
    ast::Node::NIndex parseReturn();
    /**
     * @brief Parses `break` or `continue`.
     *
     * @param[in] is_break True for `break`, false for `continue`.
     * @return Jump node.
     */
    ast::Node::NIndex parseBreak(bool is_break);
    /**
     * @brief Parses a `continue` statement.
     *
     * @return Continue node.
     */
    ast::Node::NIndex parseContinue();
    /**
     * @brief Parses a `goto` statement.
     *
     * @return Expression-statement node holding the target label.
     */
    ast::Node::NIndex parseGoto();
    /**
     * @brief Parses a `label:` statement prefix.
     *
     * @return Expression-statement node holding the label name.
     */
    ast::Node::NIndex parseLabel();
    /**
     * @brief Parses a `defer` statement.
     *
     * @return Defer node.
     */
    ast::Node::NIndex parseDefer();
    /**
     * @brief Parses an expression used as a statement.
     *
     * @return Expression statement node.
     */
    ast::Node::NIndex parseExpressionStatement();

    /**
     * @brief Parses the parameter list, return type, and body of a function.
     *
     * @param[in] start_token Token index where the function declaration begins.
     * @param[in] allow_name True when a name may follow `fn`.
     * @return Function declaration node.
     */
    ast::Node::NIndex parseFnRest(ast::Node::TIndex start_token,
                                  bool allow_name);
    /**
     * @brief Parses the parameter list, return type, and body of a function
     *        whose name has already been consumed.
     *
     * Used by struct constructors (`Pair(f: T, s: U) -> Pair<T, U>`) and by
     * return-type-first function declarations (`int main()`).
     *
     * @param[in] start_token Token index where the declaration begins.
     * @param[in] name Already-consumed name token, or `TNull`.
     * @return Function declaration node.
     */
    ast::Node::NIndex parseFnAfterName(ast::Node::TIndex start_token,
                                       ast::Node::TIndex name);
    /**
     * @brief Parses a function return type and body, then commits the node.
     *
     * @param[in] start_token Token index where the declaration begins.
     * @param[in] name Name token, or `TNull` for closures and methods.
     * @param[in] param_list Scratch index where the parameter list began.
     * @return Function declaration node.
     */
    ast::Node::NIndex finishFn(ast::Node::TIndex start_token,
                               ast::Node::TIndex name, std::size_t param_list);
    /**
     * @brief Parses one function parameter.
     *
     * @param[in] named True when parameters carry names.
     * @return Parameter node.
     */
    ast::Node::NIndex parseParam(bool named);
    /**
     * @brief Parses a parenthesized parameter list.
     *
     * Parameter nodes are staged in the parser's shared list scratch so
     * the caller can merge receiver and method parameters before commit.
     *
     * @param[in] named True when parameters carry names.
     */
    void parseParamList(bool named);
    /// @brief Skips a generic parameter list, if present.
    void skipGenericParams();
    /// @brief Skips a generic argument list, if present.
    void skipGenericArgs();
    /**
     * @brief Parses one struct field or method.
     *
     * @return Member node.
     */
    ast::Node::NIndex parseStructMember();
    /**
     * @brief Returns true when the cursor starts generic arguments.
     *
     * @return True when `<` begins a plausible generic argument list.
     */
    [[nodiscard]] bool looksLikeGenericArgs() const;
    /**
     * @brief Returns true when token `index` spells `text`.
     *
     * @param[in] index Token index.
     * @param[in] text Expected identifier text.
     * @return True on an exact match.
     */
    [[nodiscard]] bool isIdentifierText(std::size_t index,
                                        std::string_view text) const;

    /**
     * @brief Parses a Pratt-style expression.
     *
     * @param[in] min_precedence Minimum binding power to consume.
     * @param[in] allow_struct_init True to allow `Name{...}` literals.
     * @return Expression node.
     */
    ast::Node::NIndex parseExpression(int min_precedence = 1,
                                      bool allow_struct_init = true);
    /**
     * @brief Parses a unary or prefix expression.
     *
     * @param[in] allow_struct_init True to allow struct literals.
     * @return Expression node.
     */
    ast::Node::NIndex parseUnary(bool allow_struct_init);
    /**
     * @brief Parses postfix projections, calls, and indexing.
     *
     * @param[in] base Already-parsed base expression.
     * @param[in] allow_struct_init True to allow struct literals.
     * @return Expression node with postfix operators applied.
     */
    ast::Node::NIndex parsePostfix(ast::Node::NIndex base,
                                   bool allow_struct_init);
    /**
     * @brief Parses a primary expression.
     *
     * @param[in] allow_struct_init True to allow struct literals.
     * @return Expression node.
     */
    ast::Node::NIndex parsePrimary(bool allow_struct_init);
    /**
     * @brief Parses a struct initializer after a type name.
     *
     * @param[in] type Type-name node.
     * @param[in] allow_struct_init True to allow the literal.
     * @return Struct-initializer node.
     */
    ast::Node::NIndex parseStructInit(ast::Node::NIndex type,
                                      bool allow_struct_init);
    /**
     * @brief Parses a parenthesized expression.
     *
     * @return Parenthesized node.
     */
    ast::Node::NIndex parseParen();
    /**
     * @brief Parses an array initializer.
     *
     * @return Array-initializer node.
     */
    ast::Node::NIndex parseArrayInit();
    /**
     * @brief Parses a `match` expression.
     *
     * The arms are lowered into a `Block` node whose members are expression
     * statements, which keeps the fixed AST vocabulary.
     *
     * @return Block node representing the match arms.
     */
    ast::Node::NIndex parseMatch();
    /**
     * @brief Parses a closure such as `[](a: u32) -> u32 { ... }`.
     *
     * @param[in] start_token Token index of the opening `[`.
     * @return Anonymous function declaration node.
     */
    ast::Node::NIndex parseClosure(ast::Node::TIndex start_token);
    /**
     * @brief Parses a call argument list.
     *
     * Arguments are staged in the shared list scratch and committed as one
     * contiguous extra-data range.
     *
     * @return Committed argument range.
     */
    ListRange parseArguments();

    /**
     * @brief Parses a type annotation.
     *
     * @return Type node.
     */
    ast::Node::NIndex parseType();
    /**
     * @brief Parses a function type annotation.
     *
     * @return Function-type node.
     */
    ast::Node::NIndex parseTypeFn();

    /**
     * @brief Creates a malformed placeholder node.
     *
     * @return Malformed node index.
     */
    [[nodiscard]] ast::Node::NIndex makeMalformed();
    /**
     * @brief Appends a node with an explicit token range.
     *
     * @param[in] tag Node kind.
     * @param[in] main_token Primary token.
     * @param[in] data Tag-specific payload.
     * @param[in] first First token owned by the node.
     * @param[in] last Last token owned by the node.
     * @return Node index.
     */
    [[nodiscard]] ast::Node::NIndex makeNode(ast::Node::Tag tag,
                                             ast::Node::TIndex main_token,
                                             const ast::Node::Data& data,
                                             ast::Node::TIndex first,
                                             ast::Node::TIndex last);
    /**
     * @brief Returns the binding power of a binary operator.
     *
     * @param[in] tag Operator token.
     * @return Precedence; zero when the token is not binary.
     */
    [[nodiscard]] static int precedence(Token::Tag tag) noexcept;
    /**
     * @brief Returns true when a binary operator is right-associative.
     *
     * @param[in] tag Operator token.
     * @return True for right-associative operators.
     */
    [[nodiscard]] static bool rightAssociative(Token::Tag tag) noexcept;
    /**
     * @brief Returns true when a token is an assignment operator.
     *
     * @param[in] tag Token to classify.
     * @return True for simple and compound assignments.
     */
    [[nodiscard]] static bool isAssignment(Token::Tag tag) noexcept;
    /**
     * @brief Returns true when a token can begin an expression.
     *
     * @param[in] tag Token to classify.
     * @return True for expression-start tokens.
     */
    [[nodiscard]] static bool startsExpression(Token::Tag tag) noexcept;
    /**
     * @brief Returns true when a token can begin a declaration.
     *
     * @param[in] tag Token to classify.
     * @return True for declaration-start tokens.
     */
    [[nodiscard]] static bool startsDeclaration(Token::Tag tag) noexcept;

   private:
    ast::AST m_ast;            ///< Parser-owned destination tree.
    Config m_config;           ///< Parser policy.
    std::size_t m_cursor = 0;  ///< Current token index.
    std::size_t m_limit = 0;   ///< Error limit threshold.
    bool m_emitting = true;    ///< False after the error limit is reached.
    std::vector<ast::Node::NIndex>
        m_list_scratch;  ///< Reusable stack for list construction.
};

/**
 * @brief Translates an AST's parse errors into rich diagnostics.
 *
 * @param[in] ast Tree whose `errors` vector is read.
 * @param[in,out] diagnostics Engine that receives the diagnostics.
 */
void reportDiagnostics(const ast::AST& ast,
                       cora::diag::DiagnosticEngine& diagnostics);

}  // namespace cora::parser

#endif  // CORA_PARSE_PARSER_H
