/**
 * @file AstGen.cpp
 * @brief Implements the AST-to-CIR lowering pass.
 */

#include <Cora/AST/Views.h>
#include <Cora/AstGen/AstGen.h>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cora {
namespace {

using NodeTag = ast::Node::Tag;
using TokenTag = Token::Tag;

/**
 * @brief Maps a binary operator token to its CIR opcode.
 *
 * @param[in] tag Operator token.
 * @return Corresponding arithmetic, bitwise, or comparison opcode.
 */
[[nodiscard]] cir::Op binaryOp(TokenTag tag) noexcept {
    switch (tag) {
        case TokenTag::T_PLUS:
            return cir::Op::Add;
        case TokenTag::T_MINUS:
            return cir::Op::Sub;
        case TokenTag::T_MUL:
            return cir::Op::Mul;
        case TokenTag::T_DIV:
            return cir::Op::Div;
        case TokenTag::T_MOD:
            return cir::Op::Mod;
        case TokenTag::T_BITAND:
        case TokenTag::T_ANDAND:
        case TokenTag::T_KW_AND:
            return cir::Op::And;
        case TokenTag::T_BITOR:
        case TokenTag::T_OROR:
        case TokenTag::T_KW_OR:
            return cir::Op::Or;
        case TokenTag::T_XOR:
        case TokenTag::T_KW_XOR:
            return cir::Op::Xor;
        case TokenTag::T_SHL:
            return cir::Op::Shl;
        case TokenTag::T_SHR:
            return cir::Op::Shr;
        case TokenTag::T_EQ:
            return cir::Op::Eq;
        case TokenTag::T_NEQ:
            return cir::Op::Ne;
        case TokenTag::T_LT:
            return cir::Op::Lt;
        case TokenTag::T_LTEQ:
            return cir::Op::Le;
        case TokenTag::T_GT:
            return cir::Op::Gt;
        case TokenTag::T_GTEQ:
            return cir::Op::Ge;
        default:
            return cir::Op::Add;
    }
}

/**
 * @brief Maps a compound-assignment token to its underlying operator.
 *
 * @param[in] tag Assignment token.
 * @return Underlying opcode, or `Op::Invalid` for a plain assignment.
 */
[[nodiscard]] cir::Op compoundOp(TokenTag tag) noexcept {
    switch (tag) {
        case TokenTag::T_PLUSEQ:
            return cir::Op::Add;
        case TokenTag::T_MINUSEQ:
            return cir::Op::Sub;
        case TokenTag::T_MULEQ:
            return cir::Op::Mul;
        case TokenTag::T_DIVEQ:
            return cir::Op::Div;
        case TokenTag::T_MODEQ:
            return cir::Op::Mod;
        case TokenTag::T_ANDEQ:
            return cir::Op::And;
        case TokenTag::T_OREQ:
            return cir::Op::Or;
        case TokenTag::T_XOREQ:
            return cir::Op::Xor;
        case TokenTag::T_SHLEQ:
            return cir::Op::Shl;
        case TokenTag::T_SHREQ:
            return cir::Op::Shr;
        default:
            return cir::Op::Invalid;
    }
}

/**
 * @brief Parses an integer literal spelling.
 *
 * Underscores are ignored, and binary, octal, and hexadecimal prefixes are
 * honored. Invalid or oversized text yields zero.
 *
 * @param[in] text Literal spelling.
 * @return Parsed value.
 */
[[nodiscard]] std::uint64_t parseInteger(std::string_view text) {
    std::string digits;
    digits.reserve(text.size());
    for (const char ch : text) {
        if (ch != '_') {
            digits.push_back(ch);
        }
    }
    std::string_view view(digits);
    int base = 10;
    if (view.size() > 2 && view[0] == '0') {
        switch (view[1]) {
            case 'x':
            case 'X':
                base = 16;
                view.remove_prefix(2);
                break;
            case 'b':
            case 'B':
                base = 2;
                view.remove_prefix(2);
                break;
            case 'o':
            case 'O':
                base = 8;
                view.remove_prefix(2);
                break;
            default:
                break;
        }
    }
    std::uint64_t value = 0;
    const auto result =
        std::from_chars(view.data(), view.data() + view.size(), value, base);
    return result.ec == std::errc{} ? value : 0;
}

/**
 * @brief Decodes a character literal spelling.
 *
 * @param[in] text Literal spelling including quotes.
 * @return Character code, or zero when the literal is empty.
 */
[[nodiscard]] std::uint32_t parseCharacter(std::string_view text) {
    if (text.size() < 2 || text.front() != '\'') {
        return 0;
    }
    std::size_t end = text.rfind('\'');
    if (end == 0 || end == std::string_view::npos) {
        end = text.size();
    }
    std::string_view body = text.substr(1, end - 1);
    if (body.empty()) {
        return 0;
    }
    if (body[0] != '\\' || body.size() < 2) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(body[0]));
    }
    switch (body[1]) {
        case 'n':
            return '\n';
        case 't':
            return '\t';
        case 'r':
            return '\r';
        case '0':
            return 0;
        case '\\':
            return '\\';
        case '\'':
            return '\'';
        case '"':
            return '"';
        default:
            return static_cast<std::uint32_t>(
                static_cast<unsigned char>(body[1]));
    }
}

/**
 * @brief Removes the surrounding quotes from a string literal.
 *
 * @param[in] text Literal spelling.
 * @return Contents without quotes.
 */
[[nodiscard]] std::string_view stringContents(std::string_view text) {
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        text.remove_prefix(1);
        text.remove_suffix(1);
    }
    return text;
}

/**
 * @brief RAII counter for the lowering recursion depth.
 */
class DepthGuard final {
   public:
    /**
     * @brief Increments the watched counter.
     *
     * @param[in,out] depth Counter to increment.
     */
    explicit DepthGuard(std::size_t& depth) : m_depth(depth) { ++m_depth; }
    /// @brief Decrements the watched counter.
    ~DepthGuard() { --m_depth; }

    DepthGuard(const DepthGuard&) = delete;
    DepthGuard& operator=(const DepthGuard&) = delete;
    DepthGuard(DepthGuard&&) = delete;
    DepthGuard& operator=(DepthGuard&&) = delete;

   private:
    std::size_t& m_depth;  ///< Watched counter.
};

}  // namespace

AstGen::AstGen(const ast::AST& ast, cir::Module& module)
    : m_ast(ast), m_module(module) {}

void AstGen::generate() {
    m_module.clear();
    m_scopes.clear();
    m_depth = 0;

    m_module.line_starts.push_back(0);
    for (std::size_t index = 0; index < m_ast.source.size(); ++index) {
        if (m_ast.source[index] == '\n') {
            m_module.line_starts.push_back(
                static_cast<std::uint32_t>(index + 1));
        }
    }

    for (const ast::DeclInfo& decl : m_ast.decls) {
        lowerTopLevel(decl.node);
    }
}

void AstGen::beginChunk(ast::NodeIndex decl) {
    cir::Chunk chunk;
    const std::uint32_t start = m_ast.firstToken(decl) == ast::Node::TNull
                                    ? 0
                                    : m_ast.tokenStart(m_ast.firstToken(decl));
    chunk.decl_src_start = start;
    m_module.chunks.push_back(std::move(chunk));
    m_chunk_index = m_module.chunks.size() - 1;
    m_decl_start = start;
    m_scopes.clear();
}

bool AstGen::isExported(ast::NodeIndex node) const {
    const ast::TokenIndex first = m_ast.firstToken(node);
    if (first == ast::Node::TNull) {
        return false;
    }
    return m_ast.tokenTag(first) == Token::Tag::T_PUB;
}

void AstGen::addDecl(std::string_view name, ast::NodeIndex node,
                     cir::DeclKind kind, std::uint32_t chunk_index) {
    cir::Decl decl;
    decl.name.assign(name);
    decl.kind = kind;
    decl.is_export = isExported(node);
    decl.chunk_index = chunk_index;
    m_module.decls.push_back(std::move(decl));
}

void AstGen::lowerTopLevel(ast::NodeIndex node) {
    if (node == ast::Node::NNull || node >= m_ast.nodeCount()) {
        return;
    }
    switch (m_ast.tag(node)) {
        case NodeTag::ImportDecl: {
            std::string name;
            const ast::IndexList path =
                m_ast.extraList(m_ast.data(node).list.start);
            if (!path.empty()) {
                for (std::size_t index = 0; index < path.count; ++index) {
                    const std::string_view piece = text(path[index]);
                    if (m_ast.tokenTag(path[index]) ==
                        Token::Tag::T_COLONCOLON) {
                        // Leading current-module marker: `import ::vec;`.
                        name += "::";
                        continue;
                    }
                    if (!name.empty() && !name.ends_with("::")) {
                        name += "::";
                    }
                    if (m_ast.tokenTag(path[index]) == Token::Tag::T_STRLIT) {
                        name += stringContents(piece);
                    } else {
                        name += piece;
                    }
                }
            } else {
                const std::string_view piece = text(m_ast.mainToken(node));
                name = m_ast.tokenTag(m_ast.mainToken(node)) ==
                               Token::Tag::T_STRLIT
                           ? std::string(stringContents(piece))
                           : std::string(piece);
            }
            if (!name.empty()) {
                m_module.imports.push_back(cir::Import{std::move(name)});
            }
            break;
        }
        case NodeTag::FnDecl:
            lowerFunction(node);
            break;
        case NodeTag::LetDecl:
        case NodeTag::ConstDecl:
            lowerGlobal(node);
            break;
        case NodeTag::StructDecl: {
            const std::string_view name = text(m_ast.mainToken(node));
            addDecl(name, node, cir::DeclKind::Type, cir::NO_DECL);
            break;
        }
        case NodeTag::TypeDecl: {
            const std::string_view name = text(m_ast.mainToken(node));
            addDecl(name, node, cir::DeclKind::Type, cir::NO_DECL);
            break;
        }
        default:
            break;
    }
}

void AstGen::lowerFunction(ast::NodeIndex node) {
    const ast::FnDeclView fn = ast::viewFnDecl(m_ast, node);
    const std::string_view name = text(m_ast.mainToken(node));

    if (!fn.has_body()) {
        addDecl(name, node, cir::DeclKind::Function, cir::NO_DECL);
        return;
    }

    beginChunk(node);
    m_scopes.emplace_back();

    const cir::Ref return_type = lowerType(m_ast.returnType(node));
    std::vector<cir::Ref> params;
    for (const ast::NodeIndex param : m_ast.parameters(node)) {
        if (param == ast::Node::NNull || param >= m_ast.nodeCount()) {
            continue;
        }
        const std::string_view param_name = text(m_ast.mainToken(param));
        const cir::Ref param_type = lowerType(m_ast.data(param).pair.a);
        const cir::Ref param_ref =
            emit(cir::Op::Param, intern(param_name), param_type, param);
        params.push_back(param_ref);
        (void)declareLocal(param_name, param_type, param, 0);
    }

    const cir::Ref body = lowerBody(fn.body, true);

    const auto offset = static_cast<std::uint32_t>(chunk().extra.size());
    chunk().extra.push_back(intern(name));
    chunk().extra.push_back(return_type);
    chunk().extra.push_back(static_cast<std::uint32_t>(params.size()));
    for (const cir::Ref param : params) {
        chunk().extra.push_back(param);
    }
    chunk().extra.push_back(body);
    (void)emit(cir::Op::Function, offset, 0, node);

    addDecl(name, node, cir::DeclKind::Function, m_chunk_index);
}

void AstGen::lowerGlobal(ast::NodeIndex node) {
    const std::string_view name = text(m_ast.mainToken(node));
    beginChunk(node);
    m_scopes.emplace_back();

    const cir::Ref type = lowerType(m_ast.data(node).pair.a);
    const std::uint32_t flags = m_ast.tag(node) == NodeTag::ConstDecl
                                    ? cir::ALLOCA_CONST
                                    : cir::ALLOCA_MUTABLE;
    const cir::Ref alloca = declareLocal(name, type, node, flags);
    const ast::NodeIndex init = m_ast.data(node).pair.b;
    if (init != ast::Node::NNull) {
        const cir::Ref value = lowerExpr(init);
        (void)emit(cir::Op::Store, alloca, value, node);
    }

    addDecl(name, node, cir::DeclKind::Global, m_chunk_index);
}

cir::Ref AstGen::lowerType(ast::NodeIndex node) {
    if (node == ast::Node::NNull || node >= m_ast.nodeCount()) {
        return cir::VOID_REF;
    }
    if (m_depth >= c_max_depth) {
        return emit(cir::Op::Invalid, 0, 0, node);
    }
    DepthGuard guard(m_depth);
    switch (m_ast.tag(node)) {
        case NodeTag::TypeName: {
            const std::string_view spelling = text(m_ast.mainToken(node));
            return emit(cir::Op::TypeName, intern(spelling),
                        static_cast<std::uint32_t>(spelling.size()), node);
        }
        case NodeTag::TypePointer: {
            const cir::Ref pointee = lowerType(m_ast.data(node).pair.a);
            const cir::Op op =
                m_ast.tokenTag(m_ast.mainToken(node)) == Token::Tag::T_BITAND
                    ? cir::Op::RefType
                    : cir::Op::PtrType;
            return emit(op, pointee, 0, node);
        }
        case NodeTag::TypeArray: {
            const cir::Ref element = lowerType(m_ast.data(node).binary.lhs);
            const ast::NodeIndex length = m_ast.data(node).binary.rhs;
            const cir::Ref count =
                length == ast::Node::NNull ? cir::ZERO_REF : lowerExpr(length);
            return emit(cir::Op::ArrayType, element, count, node);
        }
        case NodeTag::TypeFn: {
            const ast::IndexList parts =
                m_ast.extraList(m_ast.data(node).pair.a);
            std::vector<cir::Ref> params;
            if (parts.count > 0) {
                for (std::size_t index = 0; index + 1 < parts.count; ++index) {
                    params.push_back(lowerType(parts[index]));
                }
            }
            const ast::NodeIndex return_node =
                parts.count == 0 ? ast::Node::NNull : parts[parts.count - 1];
            const cir::Ref return_type = lowerType(return_node);
            return emit(cir::Op::FnType, return_type, addRefList(params), node);
        }
        default:
            return cir::VOID_REF;
    }
}

cir::Ref AstGen::lowerExpr(ast::NodeIndex node) {
    if (node == ast::Node::NNull || node >= m_ast.nodeCount()) {
        return cir::VOID_REF;
    }
    if (m_depth >= c_max_depth) {
        return emit(cir::Op::Invalid, 0, 0, node);
    }
    DepthGuard guard(m_depth);

    switch (m_ast.tag(node)) {
        case NodeTag::Identifier: {
            const std::string_view name = text(m_ast.mainToken(node));
            const cir::Ref local = lookupLocal(name);
            if (local != cir::VOID_REF) {
                return emit(cir::Op::Load, local, 0, node);
            }
            return emit(cir::Op::DeclRef, intern(name), cir::NO_IMPORT, node);
        }
        case NodeTag::IntLit: {
            const std::uint64_t value =
                parseInteger(text(m_ast.mainToken(node)));
            return emit(cir::Op::IntLiteral, static_cast<std::uint32_t>(value),
                        static_cast<std::uint32_t>(value >> 32U), node);
        }
        case NodeTag::FloatLit: {
            const std::string_view spelling = text(m_ast.mainToken(node));
            return emit(cir::Op::FloatLiteral, intern(spelling),
                        static_cast<std::uint32_t>(spelling.size()), node);
        }
        case NodeTag::StringLit: {
            const std::string_view contents =
                stringContents(text(m_ast.mainToken(node)));
            return emit(cir::Op::StringLiteral, intern(contents),
                        static_cast<std::uint32_t>(contents.size()), node);
        }
        case NodeTag::CharLit:
            return emit(cir::Op::CharLiteral,
                        parseCharacter(text(m_ast.mainToken(node))), 0, node);
        case NodeTag::BoolLit:
            return emit(cir::Op::BoolLiteral,
                        text(m_ast.mainToken(node)) == "true" ? cir::TRUE_REF
                                                              : cir::FALSE_REF,
                        0, node);
        case NodeTag::NullLit:
            return emit(cir::Op::NullLiteral, 0, 0, node);
        case NodeTag::Unary: {
            const cir::Ref operand = lowerExpr(m_ast.data(node).pair.a);
            switch (m_ast.tokenTag(m_ast.mainToken(node))) {
                case TokenTag::T_NOT:
                case TokenTag::T_KW_NOT:
                    return emit(cir::Op::Not, operand, 0, node);
                case TokenTag::T_BITNOT:
                    return emit(cir::Op::BitNot, operand, 0, node);
                case TokenTag::T_MINUS:
                    return emit(cir::Op::Neg, operand, 0, node);
                case TokenTag::T_MUL:
                    return emit(cir::Op::Load, operand, 0, node);
                case TokenTag::T_BITAND:
                    return emit(cir::Op::AddrOf, operand, 0, node);
                case TokenTag::T_INC:
                case TokenTag::T_DEC: {
                    const bool postfix = m_ast.firstToken(node) !=
                                         m_ast.mainToken(node);
                    std::uint32_t flags = 0;
                    if (postfix) {
                        flags |= cir::INCDEC_POSTFIX;
                    }
                    if (m_ast.tokenTag(m_ast.mainToken(node)) ==
                        TokenTag::T_DEC) {
                        flags |= cir::INCDEC_DECREMENT;
                    }
                    return emit(cir::Op::IncDec, operand, flags, node);
                }
                default:
                    return operand;
            }
        }
        case NodeTag::Binary: {
            const TokenTag binary_token = m_ast.tokenTag(m_ast.mainToken(node));
            if (binary_token == TokenTag::T_ANDAND ||
                binary_token == TokenTag::T_OROR ||
                binary_token == TokenTag::T_KW_AND ||
                binary_token == TokenTag::T_KW_OR) {
                return lowerShortCircuit(
                    node, binary_token == TokenTag::T_ANDAND ||
                              binary_token == TokenTag::T_KW_AND);
            }
            const cir::Ref lhs = lowerExpr(m_ast.data(node).binary.lhs);
            const cir::Ref rhs = lowerExpr(m_ast.data(node).binary.rhs);
            return emit(binaryOp(binary_token), lhs, rhs, node);
        }
        case NodeTag::Assign: {
            const ast::NodeIndex lhs_node = m_ast.data(node).binary.lhs;
            const cir::Ref target = lowerLValue(lhs_node);
            const cir::Ref rhs = lowerExpr(m_ast.data(node).binary.rhs);
            const cir::Op compound =
                compoundOp(m_ast.tokenTag(m_ast.mainToken(node)));
            cir::Ref value = rhs;
            if (compound != cir::Op::Invalid) {
                const cir::Ref current = emit(cir::Op::Load, target, 0, node);
                value = emit(compound, current, rhs, node);
            }
            return emit(cir::Op::Store, target, value, node);
        }
        case NodeTag::Call: {
            const ast::CallView call = ast::viewCall(m_ast, node);
            const cir::Ref callee = lowerExpr(call.callee);
            std::vector<cir::Ref> args;
            args.reserve(call.args.size());
            for (const ast::NodeIndex arg : call.args) {
                args.push_back(lowerExpr(arg));
            }
            return emit(cir::Op::Call, callee, addRefList(args), node);
        }
        case NodeTag::FieldAccess: {
            const cir::Ref base = lowerExpr(m_ast.data(node).pair.a);
            const ast::TokenIndex field =
                m_ast.data(node).pair.b != ast::Node::TNull
                    ? m_ast.data(node).pair.b
                    : m_ast.mainToken(node);
            return emit(cir::Op::FieldAccess, base, intern(text(field)), node);
        }
        case NodeTag::IndexExpr: {
            const cir::Ref base = lowerExpr(m_ast.data(node).binary.lhs);
            const cir::Ref index = lowerExpr(m_ast.data(node).binary.rhs);
            return emit(cir::Op::Index, base, index, node);
        }
        case NodeTag::ArrayInit: {
            const ast::IndexList items =
                m_ast.extraList(m_ast.data(node).list.start);
            std::vector<cir::Ref> values;
            values.reserve(items.count);
            for (const ast::NodeIndex item : items) {
                values.push_back(lowerExpr(item));
            }
            return emit(cir::Op::TupleInit, cir::ZERO_REF, addRefList(values),
                        node);
        }
        case NodeTag::StructInit: {
            const cir::Ref type = lowerExpr(m_ast.data(node).call.callee);
            const ast::IndexList fields =
                m_ast.extraList(m_ast.data(node).call.extra);
            std::vector<cir::Ref> members;
            members.reserve(fields.count);
            for (std::size_t index = 0; index + 1 < fields.count; index += 2) {
                members.push_back(intern(text(fields[index])));
                members.push_back(lowerExpr(fields[index + 1]));
            }
            return emit(cir::Op::StructInit, type, addRefList(members), node);
        }
        case NodeTag::Paren:
            return lowerExpr(m_ast.data(node).pair.a);
        case NodeTag::Block:
            return lowerBlock(node, false);
        case NodeTag::FnDecl: {
            const std::string_view name = text(m_ast.mainToken(node));
            return emit(cir::Op::DeclRef, intern(name), cir::NO_IMPORT, node);
        }
        default:
            return emit(cir::Op::Invalid, 0, 0, node);
    }
}

cir::Ref AstGen::lowerLValue(ast::NodeIndex node) {
    if (node != ast::Node::NNull && node < m_ast.nodeCount() &&
        m_ast.tag(node) == NodeTag::Identifier) {
        const cir::Ref local = lookupLocal(text(m_ast.mainToken(node)));
        if (local != cir::VOID_REF) {
            return local;
        }
    }
    return lowerExpr(node);
}

cir::Ref AstGen::lowerShortCircuit(ast::NodeIndex node, bool is_and) {
    const cir::Ref bool_type = emit(cir::Op::TypeName, intern("bool"), 4, node);
    const auto alloca_extra =
        static_cast<std::uint32_t>(chunk().extra.size());
    chunk().extra.push_back(intern(is_and ? "$and" : "$or"));
    chunk().extra.push_back(cir::ALLOCA_MUTABLE);
    const cir::Ref temp =
        emit(cir::Op::Alloca, bool_type, alloca_extra, node);

    const cir::Ref lhs = lowerExpr(m_ast.data(node).binary.lhs);
    (void)emit(cir::Op::Store, temp, lhs, node);

    std::vector<cir::Ref> rhs_members;
    const cir::Ref rhs = lowerExpr(m_ast.data(node).binary.rhs);
    rhs_members.push_back(emit(cir::Op::Store, temp, rhs, node));
    const cir::Ref rhs_block = emitBlock(rhs_members, node);
    const cir::Ref empty_block = emitBlock({}, node);

    const auto offset = static_cast<std::uint32_t>(chunk().extra.size());
    chunk().extra.push_back(is_and ? rhs_block : empty_block);
    chunk().extra.push_back(is_and ? empty_block : rhs_block);
    (void)emit(cir::Op::CondBr, lhs, offset, node);
    return emit(cir::Op::Load, temp, 0, node);
}

void AstGen::lowerStmt(ast::NodeIndex node, std::vector<cir::Ref>& out) {
    if (node == ast::Node::NNull || node >= m_ast.nodeCount()) {
        return;
    }
    if (m_depth >= c_max_depth) {
        out.push_back(emit(cir::Op::Invalid, 0, 0, node));
        return;
    }
    DepthGuard guard(m_depth);

    switch (m_ast.tag(node)) {
        case NodeTag::Block:
            out.push_back(lowerBlock(node, false));
            break;
        case NodeTag::ExprStmt: {
            const ast::NodeIndex value = m_ast.data(node).pair.a;
            if (value != ast::Node::NNull) {
                out.push_back(lowerExpr(value));
            }
            break;
        }
        case NodeTag::LetDecl:
        case NodeTag::ConstDecl: {
            const std::string_view name = text(m_ast.mainToken(node));
            const cir::Ref type = lowerType(m_ast.data(node).pair.a);
            const std::uint32_t flags = m_ast.tag(node) == NodeTag::ConstDecl
                                            ? cir::ALLOCA_CONST
                                            : cir::ALLOCA_MUTABLE;
            const cir::Ref alloca = declareLocal(name, type, node, flags);
            out.push_back(alloca);
            const ast::NodeIndex init = m_ast.data(node).pair.b;
            if (init != ast::Node::NNull) {
                const cir::Ref value = lowerExpr(init);
                out.push_back(emit(cir::Op::Store, alloca, value, node));
            }
            break;
        }
        case NodeTag::Return: {
            const ast::NodeIndex value = m_ast.data(node).pair.a;
            const cir::Ref result =
                value == ast::Node::NNull ? cir::VOID_REF : lowerExpr(value);
            runAllDefers(out);
            out.push_back(emit(cir::Op::Ret, result, 0, node));
            break;
        }
        case NodeTag::IfSimple:
        case NodeTag::IfFull:
        case NodeTag::While:
        case NodeTag::ForC:
        case NodeTag::ForRange:
            lowerControlFlow(node, out);
            break;
        case NodeTag::Defer: {
            const ast::NodeIndex body = m_ast.data(node).pair.a;
            const cir::Ref block = lowerBody(body, false);
            if (!m_scopes.empty()) {
                m_scopes.back().defers.push_back(block);
            }
            break;
        }
        case NodeTag::Break:
            runLoopDefers(out);
            out.push_back(emit(cir::Op::Break, 0, 0, node));
            break;
        case NodeTag::Continue:
            runLoopDefers(out);
            out.push_back(emit(cir::Op::Continue, 0, 0, node));
            break;
        default:
            out.push_back(lowerExpr(node));
            break;
    }
}

void AstGen::lowerControlFlow(ast::NodeIndex node, std::vector<cir::Ref>& out) {
    switch (m_ast.tag(node)) {
        case NodeTag::IfSimple: {
            const cir::Ref cond = lowerExpr(m_ast.data(node).conditional.cond);
            const cir::Ref then_block =
                lowerBody(m_ast.data(node).conditional.then_blk, false);
            const cir::Ref else_block = emitBlock({}, node);
            const auto offset =
                static_cast<std::uint32_t>(chunk().extra.size());
            chunk().extra.push_back(then_block);
            chunk().extra.push_back(else_block);
            out.push_back(emit(cir::Op::CondBr, cond, offset, node));
            break;
        }
        case NodeTag::IfFull: {
            const ast::IndexList parts =
                m_ast.extraList(m_ast.data(node).list.start);
            if (parts.count < 3) {
                break;
            }
            const cir::Ref cond = lowerExpr(parts[0]);
            const cir::Ref then_block = lowerBody(parts[1], false);
            const cir::Ref else_block = lowerBody(parts[2], false);
            const auto offset =
                static_cast<std::uint32_t>(chunk().extra.size());
            chunk().extra.push_back(then_block);
            chunk().extra.push_back(else_block);
            out.push_back(emit(cir::Op::CondBr, cond, offset, node));
            break;
        }
        case NodeTag::While: {
            const cir::Ref cond = lowerExpr(m_ast.data(node).conditional.cond);
            const cir::Ref body =
                lowerBody(m_ast.data(node).conditional.then_blk, false, true);
            out.push_back(emitLoop({cond, body}, node));
            break;
        }
        case NodeTag::ForC: {
            const ast::ForCView loop = ast::viewForC(m_ast, node);
            if (loop.init != ast::Node::NNull) {
                if (m_ast.tag(loop.init) == NodeTag::LetDecl ||
                    m_ast.tag(loop.init) == NodeTag::ConstDecl) {
                    lowerStmt(loop.init, out);
                } else {
                    out.push_back(lowerExpr(loop.init));
                }
            }
            const cir::Ref cond = loop.cond == ast::Node::NNull
                                      ? cir::TRUE_REF
                                      : lowerExpr(loop.cond);
            const cir::Ref body = lowerBody(loop.body, false, true);
            std::vector<cir::Ref> members{cond, body};
            if (loop.step != ast::Node::NNull) {
                members.push_back(lowerExpr(loop.step));
            }
            out.push_back(emitLoop(members, node));
            break;
        }
        case NodeTag::ForRange: {
            const ast::ForRangeView loop = ast::viewForRange(m_ast, node);
            m_scopes.emplace_back();
            cir::Ref binding = cir::VOID_REF;
            if (loop.binding != ast::Node::NNull &&
                loop.binding < m_ast.nodeCount()) {
                binding = declareLocal(
                    text(m_ast.mainToken(loop.binding)),
                    lowerType(m_ast.data(loop.binding).pair.a), loop.binding,
                    0);
            }
            const cir::Ref iterable = lowerExpr(loop.iterable);
            if (binding != cir::VOID_REF) {
                (void)emit(cir::Op::Store, binding, iterable, node);
            }
            const cir::Ref body = lowerBody(loop.body, false, true);
            m_scopes.pop_back();
            out.push_back(emitLoop({iterable, body}, node));
            break;
        }
        default:
            break;
    }
}

cir::Ref AstGen::lowerBody(ast::NodeIndex node, bool function_body,
                           bool loop_body) {
    if (m_depth >= c_max_depth) {
        return emitBlock({}, node);
    }
    DepthGuard guard(m_depth);
    if (node == ast::Node::NNull) {
        return emitBlock({}, node);
    }
    if (m_ast.tag(node) == NodeTag::Block) {
        return lowerBlock(node, function_body, loop_body);
    }

    m_scopes.emplace_back();
    m_scopes.back().is_loop = loop_body;
    std::vector<cir::Ref> members;
    lowerStmt(node, members);
    if (function_body) {
        if (!endsWithTerminator(members)) {
            runAllDefers(members);
            members.push_back(emit(cir::Op::Ret, cir::VOID_REF, 1, node));
        }
    } else if (!endsWithTerminator(members)) {
        const Scope& scope = m_scopes.back();
        for (const cir::Ref defer : std::views::reverse(scope.defers)) {
            members.push_back(emit(cir::Op::RunDefer, defer, 0, node));
        }
    }
    m_scopes.pop_back();
    return emitBlock(members, node);
}

cir::Ref AstGen::lowerBlock(ast::NodeIndex node, bool function_body,
                            bool loop_body) {
    if (m_depth >= c_max_depth) {
        return emitBlock({}, node);
    }
    DepthGuard guard(m_depth);
    m_scopes.emplace_back();
    m_scopes.back().is_loop = loop_body;
    std::vector<cir::Ref> members;

    const ast::IndexList statements =
        m_ast.extraList(m_ast.data(node).list.start);
    bool returned = false;
    for (std::size_t index = 0; index < statements.count; ++index) {
        const ast::NodeIndex statement = statements[index];
        if (endsWithTerminator(members)) {
            break;
        }
        const bool is_tail = function_body && index + 1 == statements.count &&
                             statement != ast::Node::NNull &&
                             m_ast.tag(statement) == NodeTag::ExprStmt &&
                             m_ast.data(statement).pair.a != ast::Node::NNull;
        if (is_tail) {
            const cir::Ref value = lowerExpr(m_ast.data(statement).pair.a);
            runAllDefers(members);
            members.push_back(emit(cir::Op::Ret, value, 0, statement));
            returned = true;
        } else {
            lowerStmt(statement, members);
        }
    }

    if (function_body && !returned) {
        if (!endsWithTerminator(members)) {
            runAllDefers(members);
            members.push_back(emit(cir::Op::Ret, cir::VOID_REF, 1, node));
        }
    } else if (!function_body && !endsWithTerminator(members)) {
        const Scope& scope = m_scopes.back();
        for (const cir::Ref defer : std::views::reverse(scope.defers)) {
            members.push_back(emit(cir::Op::RunDefer, defer, 0, node));
        }
    }

    m_scopes.pop_back();
    return emitBlock(members, node);
}

void AstGen::runAllDefers(std::vector<cir::Ref>& out) {
    for (const Scope& scope : std::views::reverse(m_scopes)) {
        for (const cir::Ref defer : std::views::reverse(scope.defers)) {
            out.push_back(emit(cir::Op::RunDefer, defer, 0, ast::Node::NNull));
        }
    }
}

void AstGen::runLoopDefers(std::vector<cir::Ref>& out) {
    for (const Scope& scope : std::views::reverse(m_scopes)) {
        for (const cir::Ref defer : std::views::reverse(scope.defers)) {
            out.push_back(emit(cir::Op::RunDefer, defer, 0, ast::Node::NNull));
        }
        if (scope.is_loop) {
            break;
        }
    }
}

bool AstGen::endsWithTerminator(const std::vector<cir::Ref>& members) {
    if (members.empty()) {
        return false;
    }
    const cir::Ref ref = members.back();
    if (!cir::isInstruction(ref) ||
        static_cast<std::size_t>(ref) >= chunk().op.size()) {
        return false;
    }
    return cir::isTerminator(chunk().op[ref]);
}

std::uint32_t AstGen::addExtraWord(std::uint32_t value) {
    const auto offset = static_cast<std::uint32_t>(chunk().extra.size());
    chunk().extra.push_back(value);
    return offset;
}

std::uint32_t AstGen::addRefList(const std::vector<cir::Ref>& items) {
    const auto offset = static_cast<std::uint32_t>(chunk().extra.size());
    chunk().extra.push_back(static_cast<std::uint32_t>(items.size()));
    chunk().extra.insert(chunk().extra.end(), items.begin(), items.end());
    return offset;
}

cir::StringRef AstGen::intern(std::string_view text_value) {
    return chunk().strings.intern(text_value);
}

cir::Ref AstGen::emit(cir::Op op, std::uint32_t a, std::uint32_t b,
                      ast::NodeIndex src) {
    return chunk().emit(op, a, b, srcOffset(src));
}

cir::Ref AstGen::emitBlock(const std::vector<cir::Ref>& members,
                           ast::NodeIndex src) {
    return emit(cir::Op::Block, addRefList(members), 0, src);
}

cir::Ref AstGen::emitLoop(const std::vector<cir::Ref>& members,
                          ast::NodeIndex src) {
    return emit(cir::Op::Loop, addRefList(members), 0, src);
}

std::uint32_t AstGen::srcOffset(ast::NodeIndex node) const {
    if (node == ast::Node::NNull || node >= m_ast.nodeCount()) {
        return 0;
    }
    ast::TokenIndex token = m_ast.firstToken(node);
    if (token == ast::Node::TNull) {
        token = m_ast.mainToken(node);
    }
    if (token == ast::Node::TNull) {
        return 0;
    }
    const std::uint32_t start = m_ast.tokenStart(token);
    return start >= m_decl_start ? start - m_decl_start : 0;
}

std::string_view AstGen::text(ast::TokenIndex token) const {
    return m_ast.tokenText(token);
}

cir::Ref AstGen::lookupLocal(std::string_view name) const {
    for (const Scope& scope : std::views::reverse(m_scopes)) {
        const auto found = scope.locals.find(name);
        if (found != scope.locals.end()) {
            return found->second;
        }
    }
    return cir::VOID_REF;
}

cir::Ref AstGen::declareLocal(std::string_view name, cir::Ref type,
                              ast::NodeIndex src, std::uint32_t flags) {
    const auto offset = static_cast<std::uint32_t>(chunk().extra.size());
    chunk().extra.push_back(intern(name));
    chunk().extra.push_back(flags);
    const cir::Ref alloca = emit(cir::Op::Alloca, type, offset, src);
    if (!name.empty() && !m_scopes.empty()) {
        m_scopes.back().locals.emplace(name, alloca);
    }
    return alloca;
}

}  // namespace cora
