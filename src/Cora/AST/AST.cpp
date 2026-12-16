/**
 * @file AST.cpp
 * @brief Implements AST construction, extra-data storage, token/span
 *        lookup, validation, dumping, and incremental declaration copying.
 */

#include <Cora/AST/AST.h>
#include <Cora/AST/Printer.h>
#include <Cora/Lexer/Lexer.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string_view>
#include <utility>
#include <vector>

namespace cora::ast {
namespace {
/**
 * @brief Rebases a node reference by `delta`.
 *
 * @param[in] value Node reference; `Null` is preserved.
 * @param[in] delta Signed index delta.
 * @return Rebased reference.
 */
[[nodiscard]] NodeIndex shiftNode(NodeIndex value,
                                  std::int64_t delta) noexcept {
    if (value == Node::Null) {
        return value;
    }
    return static_cast<NodeIndex>(static_cast<std::int64_t>(value) + delta);
}

/**
 * @brief Rebases an extra-data reference by `delta`.
 *
 * @param[in] value Extra-data reference; `ENull` is preserved.
 * @param[in] delta Signed index delta.
 * @return Rebased reference.
 */
[[nodiscard]] Node::EIndex shiftExtra(Node::EIndex value,
                                      std::int64_t delta) noexcept {
    if (value == Node::ENull) {
        return value;
    }
    return static_cast<Node::EIndex>(static_cast<std::int64_t>(value) + delta);
}

/**
 * @brief Rebases a token reference by `delta`.
 *
 * @param[in] value Token reference; `TNull` is preserved.
 * @param[in] delta Signed index delta.
 * @return Rebased reference.
 */
[[nodiscard]] TokenIndex shiftToken(TokenIndex value,
                                    std::int64_t delta) noexcept {
    if (value == Node::TNull) {
        return value;
    }
    return static_cast<TokenIndex>(static_cast<std::int64_t>(value) + delta);
}

/**
 * @brief Rebases every child reference stored in a node payload.
 *
 * @param[in] tag Node tag selecting the active payload member.
 * @param[in,out] data Payload to patch.
 * @param[in] node_delta Delta applied to node references.
 * @param[in] token_delta Delta applied to token references.
 * @param[in] extra_delta Delta applied to extra-data references.
 */
void patchNodeData(Node::Tag tag, Node::Data& data, std::int64_t node_delta,
                   std::int64_t token_delta, std::int64_t extra_delta) {
    const auto node = [node_delta](NodeIndex value) {
        return shiftNode(value, node_delta);
    };
    const auto extra = [extra_delta](Node::EIndex value) {
        return shiftExtra(value, extra_delta);
    };

    switch (tag) {
        case Node::Tag::Root:
        case Node::Tag::Block:
        case Node::Tag::IfFull:
        case Node::Tag::ForC:
        case Node::Tag::ForRange:
        case Node::Tag::ArrayInit:
        case Node::Tag::Tuple:
        case Node::Tag::TypeTuple:
        case Node::Tag::GenericParams:
        case Node::Tag::CaptureClause:
        case Node::Tag::SwitchCase:
        case Node::Tag::SliceExpr:
        case Node::Tag::StructDecl:
        case Node::Tag::UnionDecl:
        case Node::Tag::EnumDecl:
        case Node::Tag::TypeDecl:
            data.list.start = extra(data.list.start);
            break;
        case Node::Tag::FnDecl:
        case Node::Tag::Closure:
        case Node::Tag::TypeFn:
            data.pair.a = extra(data.pair.a);
            data.pair.b = node(data.pair.b);
            break;
        case Node::Tag::Call:
        case Node::Tag::StructInit:
        case Node::Tag::GenericArgs:
        case Node::Tag::CompoundArrayInit:
        case Node::Tag::SwitchStmt:
            data.call.callee = node(data.call.callee);
            data.call.extra = extra(data.call.extra);
            break;
        case Node::Tag::IfSimple:
        case Node::Tag::While:
            data.conditional.cond = node(data.conditional.cond);
            data.conditional.then_blk = node(data.conditional.then_blk);
            break;
        case Node::Tag::Binary:
        case Node::Tag::Assign:
        case Node::Tag::IndexExpr:
        case Node::Tag::TypeArray:
            data.binary.lhs = node(data.binary.lhs);
            data.binary.rhs = node(data.binary.rhs);
            break;
        case Node::Tag::LetDecl:
        case Node::Tag::ConstDecl:
        case Node::Tag::FieldDecl:
        case Node::Tag::Param:
        case Node::Tag::EnumVariant:
        case Node::Tag::TupleItem:
        case Node::Tag::GenericParam:
            data.pair.a = node(data.pair.a);
            data.pair.b = node(data.pair.b);
            break;
        case Node::Tag::FieldAccess:
            data.pair.a = node(data.pair.a);
            data.pair.b = shiftToken(data.pair.b, token_delta);
            break;
        case Node::Tag::Return:
        case Node::Tag::ExprStmt:
        case Node::Tag::Paren:
        case Node::Tag::Unary:
        case Node::Tag::Defer:
        case Node::Tag::GotoStmt:
        case Node::Tag::LabelStmt:
        case Node::Tag::Unsafe:
        case Node::Tag::TypePointer:
        case Node::Tag::TypeConst:
        case Node::Tag::TypeSlice:
        case Node::Tag::TypeOptional:
            data.pair.a = node(data.pair.a);
            break;
        case Node::Tag::ImportDecl:
        case Node::Tag::EmptyStmt:
        case Node::Tag::Break:
        case Node::Tag::Continue:
        case Node::Tag::Capture:
        case Node::Tag::Identifier:
        case Node::Tag::IntLit:
        case Node::Tag::FloatLit:
        case Node::Tag::StringLit:
        case Node::Tag::CharLit:
        case Node::Tag::BoolLit:
        case Node::Tag::NullLit:
        case Node::Tag::StructRest:
        case Node::Tag::TypeName:
        case Node::Tag::Malformed:
        case Node::Tag::Count:
            break;
    }
}
}  // namespace

AST::AST() { extra_data.push_back(Node::ENull); }

void AST::clear() {
    source.clear();
    tokens.tags.clear();
    tokens.starts.clear();
    tags.clear();
    main_token.clear();
    data_column.clear();
    extra_data.clear();
    extra_data.push_back(Node::ENull);
    errors.clear();
    decls.clear();
    node_first_token.clear();
    node_last_token.clear();
    root = Node::Null;
}

void AST::reserve(std::size_t node_capacity, std::size_t extra_capacity,
                  std::size_t token_capacity) {
    tags.reserve(node_capacity);
    main_token.reserve(node_capacity);
    data_column.reserve(node_capacity);
    node_first_token.reserve(node_capacity);
    node_last_token.reserve(node_capacity);
    extra_data.reserve(extra_capacity + 1);
    tokens.tags.reserve(token_capacity);
    tokens.starts.reserve(token_capacity);
    decls.reserve(16);
}

NodeIndex AST::addNode(Tag tag_value, TokenIndex main_token_value) {
    return addNode(tag_value, main_token_value, Node::Data{});
}

NodeIndex AST::addNode(Tag tag_value, TokenIndex main_token_value,
                       const Node::Data& data) {
    return addNode(tag_value, main_token_value, data, main_token_value,
                   main_token_value);
}

NodeIndex AST::addNode(Tag tag_value, TokenIndex main_token_value,
                       const Node::Data& data, TokenIndex first_token,
                       TokenIndex last_token) {
    const NodeIndex index = static_cast<NodeIndex>(tags.size());
    tags.push_back(tag_value);
    main_token.push_back(main_token_value);
    data_column.push_back(data);
    node_first_token.push_back(first_token);
    node_last_token.push_back(last_token);
    return index;
}

void AST::setNodeData(NodeIndex index, const Node::Data& data) {
    if (index < tags.size()) {
        data_column[index] = data;
    }
}

void AST::setNodeRange(NodeIndex index, TokenIndex first_token,
                       TokenIndex last_token) {
    if (index < tags.size()) {
        node_first_token[index] = first_token;
        node_last_token[index] = last_token;
    }
}

TokenIndex AST::firstToken(NodeIndex index) const noexcept {
    if (index >= tags.size()) {
        return Node::TNull;
    }
    return node_first_token[index];
}

TokenIndex AST::lastToken(NodeIndex index) const noexcept {
    if (index >= tags.size()) {
        return Node::TNull;
    }
    return node_last_token[index];
}

Node::EIndex AST::addExtra(const NodeIndex* items, std::size_t count) {
    if (items == nullptr || count == 0) {
        return Node::ENull;
    }
    const ExtraIndex at = static_cast<ExtraIndex>(extra_data.size());
    extra_data.insert(extra_data.end(), items, items + count);
    return at;
}

Node::EIndex AST::addExtra(const std::vector<NodeIndex>& items) {
    return addExtra(items.data(), items.size());
}

IndexList AST::extra(ExtraIndex at, std::uint32_t count) const {
    if (at == Node::ENull || count == 0 || at >= extra_data.size()) {
        return {};
    }
    const std::size_t begin = static_cast<std::size_t>(at) + 1;
    if (begin >= extra_data.size()) {
        return {};
    }
    const std::size_t available = extra_data.size() - begin;
    const std::size_t actual =
        std::min<std::size_t>(static_cast<std::size_t>(count), available);
    return IndexList{extra_data.data() + begin, actual};
}

IndexList AST::extraList(ExtraIndex at) const {
    if (at == Node::ENull || at >= extra_data.size()) {
        return {};
    }
    return extra(at, extra_data[at]);
}

NodeIndex AST::paramType(NodeIndex param) const noexcept {
    if (param >= tags.size() || tags[param] != Tag::Param) {
        return Node::Null;
    }
    return data_column[param].pair.a;
}

NodeIndex AST::paramDefault(NodeIndex param) const noexcept {
    if (param >= tags.size() || tags[param] != Tag::Param) {
        return Node::Null;
    }
    return data_column[param].pair.b;
}

IndexList AST::parameters(NodeIndex fn) const noexcept {
    if (fn >= tags.size() || tags[fn] != Tag::FnDecl) {
        return {};
    }
    const Node::EIndex at = data_column[fn].pair.a;
    if (at == Node::ENull || at >= extra_data.size()) {
        return {};
    }
    const std::uint32_t total = extra_data[at];
    if (total <= 1) {
        return {};
    }
    return extra(at, total - 1);
}

NodeIndex AST::returnType(NodeIndex fn) const noexcept {
    if (fn >= tags.size() || tags[fn] != Tag::FnDecl) {
        return Node::Null;
    }
    const Node::EIndex at = data_column[fn].pair.a;
    if (at == Node::ENull || at >= extra_data.size()) {
        return Node::Null;
    }
    const std::uint32_t total = extra_data[at];
    if (total == 0 || at + total >= extra_data.size()) {
        return Node::Null;
    }
    return extra_data[at + total];
}

void AST::copyTokens(const TokenStream& stream) { tokens = stream; }

std::size_t AST::contentTokenCount() const noexcept {
    if (tokens.tags.empty()) {
        return 0;
    }
    const std::size_t last = tokens.tags.size() - 1;
    return tokens.tags[last] == Token::Tag::T_EOF ? last : tokens.tags.size();
}

Token AST::token(TokenIndex index) const {
    Token value{};
    if (index == Node::TNull || index >= tokens.tags.size()) {
        return value;
    }
    value.tag = static_cast<Token::Tag>(tokens.tags[index]);
    value.loc.start = tokens.starts[index];
    value.loc.end = tokenLoc(index).end;
    return value;
}

std::string_view AST::tokenText(TokenIndex index) const {
    if (index == Node::TNull || index >= tokens.starts.size()) {
        return {};
    }
    const std::size_t start = tokens.starts[index];
    const std::size_t end = tokenLoc(index).end;
    if (start >= source.size() || end < start) {
        return {};
    }
    return std::string_view(source).substr(start, end - start);
}

core::SourceSpan AST::tokenSpan(TokenIndex index) const {
    if (index == Node::TNull || index >= tokens.starts.size()) {
        return core::SourceSpan{file_id, 0, 0};
    }
    const Token::Loc loc = tokenLoc(index);
    return core::SourceSpan{file_id, static_cast<std::uint32_t>(loc.start),
                            static_cast<std::uint32_t>(loc.end)};
}

Token::Loc AST::tokenLoc(TokenIndex index) const noexcept {
    Token::Loc loc{};
    if (index == Node::TNull || index >= tokens.starts.size()) {
        return loc;
    }
    loc.start = tokens.starts[index];
    if (loc.start >= source.size()) {
        loc.end = static_cast<std::uint32_t>(source.size());
        return loc;
    }
    // The design stores only start offsets. Re-lex the single token to find
    // its exact length; the scanner reports offsets relative to the slice, so
    // add the slice base back to recover an absolute end offset.
    const std::string_view rest = std::string_view(source).substr(loc.start);
    lexer::Lexer scanner(rest);
    const Token scanned = scanner.next();
    const std::uint64_t absolute_end =
        static_cast<std::uint64_t>(loc.start) + scanned.loc.end;
    loc.end = absolute_end <= source.size()
                  ? static_cast<std::uint32_t>(absolute_end)
                  : static_cast<std::uint32_t>(source.size());
    if (loc.end < loc.start) {
        loc.end = static_cast<std::uint32_t>(source.size());
    }
    return loc;
}

std::string_view AST::tokenVal(TokenIndex index) const noexcept {
    return tokenText(index);
}

core::SourceSpan AST::span(NodeIndex index) const {
    const TokenIndex first = firstToken(index);
    if (first == Node::TNull) {
        return core::SourceSpan{file_id, 0, 0};
    }
    const TokenIndex last = lastToken(index);
    const Token::Loc begin = tokenLoc(first);
    const Token::Loc finish = last == Node::TNull ? begin : tokenLoc(last);
    return core::SourceSpan{file_id, begin.start, finish.end};
}

DeclInfo AST::appendDeclaration(const AST& src, const DeclInfo& decl,
                                std::int64_t token_delta,
                                std::int64_t byte_delta) {
    DeclInfo result;
    if (decl.node_begin >= decl.node_end ||
        decl.node_begin >= src.nodeCount()) {
        return result;
    }

    const std::size_t node_begin = decl.node_begin;
    const std::size_t node_end =
        std::min<std::size_t>(decl.node_end, src.nodeCount());
    const std::size_t extra_begin =
        std::min<std::size_t>(decl.extra_begin, src.extra_data.size());
    const std::size_t extra_end =
        std::min<std::size_t>(decl.extra_end, src.extra_data.size());

    const NodeIndex node_base = static_cast<NodeIndex>(nodeCount());
    const Node::EIndex extra_base =
        static_cast<Node::EIndex>(extra_data.size());
    const std::int64_t node_delta = static_cast<std::int64_t>(node_base) -
                                    static_cast<std::int64_t>(decl.node_begin);

    for (std::size_t index = node_begin; index < node_end; ++index) {
        const auto source_index = static_cast<NodeIndex>(index);
        const Node::Tag tag_value = src.tags[source_index];
        Node::Data data = src.data_column[source_index];
        patchNodeData(tag_value, data, node_delta, token_delta,
                      static_cast<std::int64_t>(extra_base) -
                          static_cast<std::int64_t>(decl.extra_begin));
        (void)addNode(
            tag_value, shiftToken(src.main_token[source_index], token_delta),
            data, shiftToken(src.node_first_token[source_index], token_delta),
            shiftToken(src.node_last_token[source_index], token_delta));
    }

    if (extra_begin < extra_end) {
        extra_data.insert(
            extra_data.end(),
            src.extra_data.begin() + static_cast<std::ptrdiff_t>(extra_begin),
            src.extra_data.begin() + static_cast<std::ptrdiff_t>(extra_end));
    }

    // Rebase list elements after the copy, now that the destination offsets
    // are known.
    for (std::size_t index = node_begin; index < node_end; ++index) {
        const std::size_t copied = node_base + (index - node_begin);
        const Node::Tag tag_value = tags[copied];
        const Node::Data& data = data_column[copied];
        std::uint32_t at = Node::ENull;
        bool token_list = false;
        bool field_pairs = false;
        switch (tag_value) {
            case Node::Tag::Root:
            case Node::Tag::Block:
            case Node::Tag::StructDecl:
            case Node::Tag::ArrayInit:
            case Node::Tag::ForC:
            case Node::Tag::ForRange:
            case Node::Tag::IfFull:
                at = data.list.start;
                break;
            case Node::Tag::FnDecl:
            case Node::Tag::TypeFn:
                at = data.pair.a;
                break;
            case Node::Tag::Call:
                at = data.call.extra;
                break;
            case Node::Tag::StructInit:
                at = data.call.extra;
                field_pairs = true;
                break;
            case Node::Tag::ImportDecl:
                at = data.list.start;
                token_list = true;
                break;
            default:
                continue;
        }
        if (at == Node::ENull || at >= extra_data.size()) {
            continue;
        }
        const std::uint32_t count = extra_data[at];
        for (std::uint32_t item = 0; item < count; ++item) {
            const std::size_t position = at + 1 + item;
            if (position >= extra_data.size()) {
                break;
            }
            if (token_list || (field_pairs && (item % 2) == 0)) {
                extra_data[position] =
                    shiftToken(extra_data[position], token_delta);
            } else {
                extra_data[position] =
                    shiftNode(extra_data[position], node_delta);
            }
        }
    }

    result.node = shiftNode(decl.node, node_delta);
    result.node_begin = node_base;
    result.node_end = static_cast<NodeIndex>(nodeCount());
    result.extra_begin = extra_base;
    result.extra_end = static_cast<Node::EIndex>(extra_data.size());
    result.first_token = shiftToken(decl.first_token, token_delta);
    result.last_token = shiftToken(decl.last_token, token_delta);
    result.start_offset = static_cast<std::uint32_t>(
        static_cast<std::int64_t>(decl.start_offset) + byte_delta);
    result.end_offset = static_cast<std::uint32_t>(
        static_cast<std::int64_t>(decl.end_offset) + byte_delta);
    return result;
}

void AST::dump(std::ostream& out) const { Printer::print(*this, out); }

bool AST::validate(std::string* error) const {
    const auto fail = [error](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (node_first_token.size() != tags.size() ||
        node_last_token.size() != tags.size() ||
        main_token.size() != tags.size() || data_column.size() != tags.size()) {
        return fail("AST node columns are out of sync");
    }
    for (std::size_t index = 0; index < tags.size(); ++index) {
        const TokenIndex first = node_first_token[index];
        const TokenIndex last = node_last_token[index];
        if (first != Node::TNull &&
            (first >= tokens.tags.size() ||
             (last != Node::TNull && last >= tokens.tags.size()))) {
            return fail("AST node token range is out of bounds");
        }
        if (first != Node::TNull && last != Node::TNull && first > last) {
            return fail("AST node token range is reversed");
        }
    }
    if (root != Node::Null && root >= tags.size()) {
        return fail("AST root is out of bounds");
    }
    for (const DeclInfo& decl : decls) {
        if (decl.node != Node::Null && decl.node >= tags.size()) {
            return fail("AST declaration node is out of bounds");
        }
    }
    return true;
}

}  // namespace cora::ast
