/**
 * @file Printer.cpp
 * @brief Implements the human-readable CIR renderer.
 */

#include <Cora/CIR/Printer.h>
#include <Cora/CIR/Views.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cora::cir {
namespace {

constexpr std::size_t c_indent_width = 4;

/**
 * @brief Writes indentation for `level` nested blocks.
 *
 * @param[in,out] out Destination stream.
 * @param[in] level Nesting depth, where zero means no indentation.
 */
void writeIndent(std::ostream& out, std::size_t level) {
    for (std::size_t index = 0; index < level * c_indent_width; ++index) {
        out.put(' ');
    }
}

/**
 * @brief Returns true when `ref` names an instruction with a payload.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] ref Reference to test.
 * @return True when both opcode and payload columns contain `ref`.
 */
[[nodiscard]] bool validInstruction(const Chunk& chunk, Ref ref) noexcept {
    return isInstruction(ref) && ref < chunk.op.size() &&
           ref < chunk.data.size();
}

/**
 * @brief Returns true when `ref` is a valid instruction with opcode `op`.
 */
[[nodiscard]] bool isOp(const Chunk& chunk, Ref ref, Op op) noexcept {
    return validInstruction(chunk, ref) && chunk.op[ref] == op;
}

/**
 * @brief Returns true when a `Function` has a complete extra-record header.
 */
[[nodiscard]] bool hasFunctionHeader(const Chunk& chunk, Ref ref) noexcept {
    if (!isOp(chunk, ref, Op::Function)) {
        return false;
    }
    const std::size_t base = static_cast<std::size_t>(chunk.data[ref].a);
    return base <= chunk.extra.size() && chunk.extra.size() - base > 2;
}

/**
 * @brief Returns true for type-construction instructions.
 */
[[nodiscard]] bool isTypeOp(Op op) noexcept {
    switch (op) {
        case Op::TypeName:
        case Op::PtrType:
        case Op::ConstPtrType:
        case Op::RefType:
        case Op::RefMutType:
        case Op::ArrayType:
        case Op::FnType:
        case Op::StructType:
            return true;
        default:
            return false;
    }
}

/**
 * @brief Returns true for instructions consumed by higher-level syntax.
 *
 * Types are resolved into type syntax, and parameters are folded into the
 * function signature, so neither is printed as a standalone body statement.
 */
[[nodiscard]] bool isElidedOp(Op op) noexcept {
    return isTypeOp(op) || op == Op::Param;
}

/**
 * @brief Returns true for instructions that own nested block regions.
 */
[[nodiscard]] bool isStructuralOp(Op op) noexcept {
    switch (op) {
        case Op::Block:
        case Op::Loop:
        case Op::CondBr:
        case Op::ForIn:
        case Op::Comptime:
            return true;
        default:
            return false;
    }
}

/**
 * @brief Returns the lowercase label for a structural opcode.
 */
[[nodiscard]] std::string_view structuralLabel(Op op) noexcept {
    switch (op) {
        case Op::Block:
            return "block";
        case Op::Loop:
            return "loop";
        case Op::CondBr:
            return "condbr";
        case Op::ForIn:
            return "for_in";
        case Op::Comptime:
            return "comptime";
        default:
            return "instruction";
    }
}

/**
 * @brief Returns true when `text` is a simple ASCII identifier.
 */
[[nodiscard]] bool isIdentifier(std::string_view text) noexcept {
    if (text.empty()) {
        return false;
    }
    const auto alpha = [](char value) noexcept {
        return (value >= 'a' && value <= 'z') ||
               (value >= 'A' && value <= 'Z') || value == '_';
    };
    const auto digit = [](char value) noexcept {
        return value >= '0' && value <= '9';
    };
    if (!alpha(text.front())) {
        return false;
    }
    for (const char value : text) {
        if (!alpha(value) && !digit(value)) {
            return false;
        }
    }
    return true;
}

/**
 * @brief Renders one instruction or pseudo-value reference.
 *
 * @param[in] ref Reference to render.
 * @return `%n` for instructions, or a symbolic name for reserved values.
 */
[[nodiscard]] std::string refName(Ref ref) {
    switch (ref) {
        case VOID_REF:
            return "void";
        case TRUE_REF:
            return "true";
        case FALSE_REF:
            return "false";
        case ZERO_REF:
            return "0";
        case ONE_REF:
            return "1";
        default:
            return '%' + std::to_string(ref);
    }
}

/**
 * @brief Returns the lowercase hexadecimal digit for `value & 0xF`.
 */
[[nodiscard]] char hexDigit(std::uint32_t value) noexcept {
    static constexpr char c_digits[] = "0123456789abcdef";
    return c_digits[value & 0xFU];
}

/**
 * @brief Escapes control characters and quotes in `text`.
 */
[[nodiscard]] std::string escapeText(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char raw : text) {
        const auto byte = static_cast<unsigned char>(raw);
        switch (byte) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            case '\0':
                out += "\\0";
                break;
            default:
                if (byte < 0x20U || byte == 0x7FU) {
                    out += "\\x";
                    out += hexDigit(byte >> 4U);
                    out += hexDigit(byte);
                } else {
                    out += raw;
                }
                break;
        }
    }
    return out;
}

/**
 * @brief Quotes and escapes `text`.
 */
[[nodiscard]] std::string quoteText(std::string_view text) {
    std::string out = "\"";
    out += escapeText(text);
    out += '"';
    return out;
}

/**
 * @brief Renders `text` bare when it is an identifier, otherwise quoted.
 */
[[nodiscard]] std::string bareOrQuoted(std::string_view text) {
    return isIdentifier(text) ? std::string(text) : quoteText(text);
}

/**
 * @brief Renders a string-pool slice as a quoted literal.
 */
[[nodiscard]] std::string quoted(const Chunk& chunk, StringRef offset,
                                 std::uint32_t length) {
    if (!chunk.strings.contains(offset, length)) {
        return "\"<invalid>\"";
    }
    if (offset == NO_STRING) {
        return "\"\"";
    }
    return quoteText(chunk.strings.at(offset));
}

/**
 * @brief Renders an interned string by its pool offset.
 */
[[nodiscard]] std::string quotedRef(const Chunk& chunk, StringRef offset) {
    if (offset == NO_STRING) {
        return "\"\"";
    }
    const std::string_view text = chunk.strings.at(offset);
    if (!chunk.strings.contains(offset,
                                static_cast<std::uint32_t>(text.size()))) {
        return "\"<invalid>\"";
    }
    return quoteText(text);
}

/**
 * @brief Renders an interned name as an identifier when possible.
 */
[[nodiscard]] std::string identifierOrQuoted(const Chunk& chunk,
                                             StringRef offset) {
    if (offset == NO_STRING) {
        return "\"\"";
    }
    const std::string_view text = chunk.strings.at(offset);
    if (!chunk.strings.contains(offset,
                                static_cast<std::uint32_t>(text.size()))) {
        return "\"<invalid>\"";
    }
    return bareOrQuoted(text);
}

/**
 * @brief Renders a type-name spelling from the string pool.
 */
[[nodiscard]] std::string typeNameText(const Chunk& chunk, StringRef offset,
                                       std::uint32_t length) {
    if (!chunk.strings.contains(offset, length)) {
        return "\"<invalid>\"";
    }
    if (offset == NO_STRING) {
        return "\"\"";
    }
    return bareOrQuoted(chunk.strings.at(offset));
}

/**
 * @brief Renders a character literal with escapes for non-printable bytes.
 */
[[nodiscard]] std::string charLiteral(std::uint32_t code) {
    std::string out = "'";
    switch (code) {
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\0':
            out += "\\0";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\'':
            out += "\\'";
            break;
        default:
            if (code >= 0x20U && code < 0x7FU) {
                out.push_back(static_cast<char>(code));
            } else if (code <= 0xFFU) {
                out += "\\x";
                out += hexDigit(code >> 4U);
                out += hexDigit(code);
            } else {
                std::string digits;
                std::uint32_t value = code;
                while (value != 0) {
                    digits.insert(digits.begin(), hexDigit(value));
                    value >>= 4U;
                }
                if (digits.empty()) {
                    digits = "0";
                }
                out += "\\u{";
                out += digits;
                out += '}';
            }
            break;
    }
    out += '\'';
    return out;
}

/**
 * @brief Returns the 64-bit immediate of an `IntLiteral`.
 */
[[nodiscard]] std::uint64_t literalValue(const InstData& data) noexcept {
    return static_cast<std::uint64_t>(data.a) |
           (static_cast<std::uint64_t>(data.b) << 32U);
}

/**
 * @brief Renders a boolean operand reference.
 */
[[nodiscard]] std::string boolText(Ref ref) {
    switch (ref) {
        case TRUE_REF:
            return "true";
        case FALSE_REF:
            return "false";
        default:
            return refName(ref);
    }
}

/**
 * @brief Renders a compact constant reference for type syntax.
 */
[[nodiscard]] std::string constantText(const Chunk& chunk, Ref ref) {
    if (isReserved(ref)) {
        return refName(ref);
    }
    if (!validInstruction(chunk, ref)) {
        return refName(ref);
    }
    const InstData& data = chunk.data[ref];
    switch (chunk.op[ref]) {
        case Op::IntLiteral:
            return std::to_string(literalValue(data));
        case Op::BoolLiteral:
            return boolText(data.a);
        case Op::NullLiteral:
            return "null";
        case Op::CharLiteral:
            return charLiteral(data.a);
        default:
            return refName(ref);
    }
}

/**
 * @brief Renders references with delimiters.
 */
[[nodiscard]] std::string joinRefs(std::span<const Ref> refs,
                                   std::string_view open,
                                   std::string_view close) {
    std::string out(open);
    for (std::size_t index = 0; index < refs.size(); ++index) {
        if (index != 0) {
            out += ", ";
        }
        out += refName(refs[index]);
    }
    out += close;
    return out;
}

/**
 * @brief Renders one instruction using lowercase, ZIR-like syntax.
 *
 * This formatter resolves type references inline and is shared by the raw
 * per-instruction API and the structured module renderer.
 */
class Syntax {
   public:
    explicit Syntax(const Chunk& chunk)
        : m_chunk(chunk), m_type_active(chunk.op.size(), 0) {}

    /**
     * @brief Renders `%n = ...` for one instruction.
     */
    [[nodiscard]] std::string instruction(Ref ref) const {
        if (!validInstruction(m_chunk, ref)) {
            return refName(ref) + " = Invalid";
        }
        return refName(ref) + " = " + inlineInstruction(ref);
    }

    /**
     * @brief Renders an instruction without its `%n = ` prefix.
     */
    [[nodiscard]] std::string inlineInstruction(Ref ref) const {
        if (!validInstruction(m_chunk, ref)) {
            return "Invalid";
        }
        const Op op = m_chunk.op[ref];
        const InstData& data = m_chunk.data[ref];
        switch (op) {
            case Op::IntLiteral:
                return "int(" + std::to_string(literalValue(data)) + ")";
            case Op::FloatLiteral:
                return "float(" + quoted(m_chunk, data.a, data.b) + ")";
            case Op::StringLiteral:
                return "str(" + quoted(m_chunk, data.a, data.b) + ")";
            case Op::BoolLiteral:
                return "bool(" + boolText(data.a) + ")";
            case Op::NullLiteral:
                return "null";
            case Op::Alloca: {
                const AllocaView view = viewAlloca(m_chunk, ref);
                const std::string name = data.b < m_chunk.extra.size()
                                             ? quotedRef(m_chunk, view.name)
                                             : "\"<invalid>\"";
                std::string out = "alloca(" + name + ", " + type(view.type);
                if ((view.flags & ALLOCA_CONST) != 0) {
                    out += ", const";
                }
                if ((view.flags & ALLOCA_MUTABLE) != 0) {
                    out += ", mut";
                }
                constexpr std::uint32_t c_known = ALLOCA_CONST | ALLOCA_MUTABLE;
                const std::uint32_t unknown = view.flags & ~c_known;
                if (unknown != 0) {
                    out += ", flags=" + std::to_string(unknown);
                }
                out += ')';
                return out;
            }
            case Op::Load:
                return "load(" + refName(data.a) + ")";
            case Op::Store:
                return "store(" + refName(data.a) + ", " + refName(data.b) +
                       ")";
            case Op::Add:
                return binary("add", data);
            case Op::Sub:
                return binary("sub", data);
            case Op::Mul:
                return binary("mul", data);
            case Op::Div:
                return binary("div", data);
            case Op::Mod:
                return binary("mod", data);
            case Op::And:
                return binary("and", data);
            case Op::Or:
                return binary("or", data);
            case Op::Xor:
                return binary("xor", data);
            case Op::Shl:
                return binary("shl", data);
            case Op::Shr:
                return binary("shr", data);
            case Op::Eq:
                return binary("eq", data);
            case Op::Ne:
                return binary("ne", data);
            case Op::Lt:
                return binary("lt", data);
            case Op::Le:
                return binary("le", data);
            case Op::Gt:
                return binary("gt", data);
            case Op::Ge:
                return binary("ge", data);
            case Op::BoolAnd:
                return binary("bool_and", data);
            case Op::BoolOr:
                return binary("bool_or", data);
            case Op::Not:
                return "not(" + refName(data.a) + ")";
            case Op::Neg:
                return "neg(" + refName(data.a) + ")";
            case Op::BitNot:
                return "bit_not(" + refName(data.a) + ")";
            case Op::AddrOf:
                return "addr_of(" + refName(data.a) + ")";
            case Op::AddrOfMut:
                return "addr_of_mut(" + refName(data.a) + ")";
            case Op::Block: {
                std::span<const Ref> members;
                if (isOp(m_chunk, ref, Op::Block)) {
                    members = viewBlock(m_chunk, ref);
                }
                return "block" + joinRefs(members, "(", ")");
            }
            case Op::Loop: {
                std::span<const Ref> members;
                if (isOp(m_chunk, ref, Op::Loop)) {
                    members = viewLoop(m_chunk, ref);
                }
                return "loop" + joinRefs(members, "(", ")");
            }
            case Op::CondBr: {
                const CondBrView view = viewCondBr(m_chunk, ref);
                return "condbr(" + refName(view.cond) + ", " +
                       refName(view.then_block) + ", " +
                       refName(view.else_block) + ")";
            }
            case Op::Br:
                return "br(" + refName(data.a) + ")";
            case Op::Ret: {
                const std::string kind = data.b == 1 ? "ret_implicit" : "ret";
                return kind + "(" +
                       (data.a == VOID_REF ? std::string() : refName(data.a)) +
                       ")";
            }
            case Op::RunDefer:
                return "run_defer(" + refName(data.a) + ")";
            case Op::Call: {
                const CallView view = viewCall(m_chunk, ref);
                if (data.b >= m_chunk.extra.size()) {
                    return "call " + refName(view.callee) + "(<invalid>)";
                }
                return "call " + refName(view.callee) +
                       joinRefs(view.args, "(", ")");
            }
            case Op::IntrinsicCall: {
                std::string out = "intrinsic_call(#" + std::to_string(data.a);
                if (data.b >= m_chunk.extra.size()) {
                    out += ", <invalid>";
                } else {
                    const std::span<const Ref> args =
                        viewRefList(m_chunk, data.b);
                    if (!args.empty()) {
                        out += ", " + joinRefs(args, "", "");
                    }
                }
                out += ')';
                return out;
            }
            case Op::StructInit: {
                const StructInitView view = viewStructInit(m_chunk, ref);
                std::string out = "struct_init(" + type(view.type) + ", ";
                if (data.b >= m_chunk.extra.size()) {
                    out += "<invalid>";
                } else {
                    out += '{';
                    for (std::size_t at = 0; at + 1 < view.fields.size();
                         at += 2) {
                        if (at != 0) {
                            out += ", ";
                        }
                        out += identifierOrQuoted(m_chunk, view.fields[at]);
                        out += ": " + refName(view.fields[at + 1]);
                    }
                    out += '}';
                    if (view.fields.size() % 2 != 0) {
                        out += " <malformed>";
                    }
                }
                out += ')';
                return out;
            }
            case Op::FieldAccess:
                return "field_access(" + refName(data.a) + ", " +
                       quotedRef(m_chunk, data.b) + ")";
            case Op::Index:
                return "index(" + refName(data.a) + ", " + refName(data.b) +
                       ")";
            case Op::TupleInit: {
                std::string out = "tuple_init(" + type(data.a) + ", ";
                if (data.b >= m_chunk.extra.size()) {
                    out += "<invalid>";
                } else {
                    const std::span<const Ref> values =
                        viewRefList(m_chunk, data.b);
                    out += joinRefs(values, "{", "}");
                }
                out += ')';
                return out;
            }
            case Op::Slice: {
                std::string out = "slice(" + refName(data.a);
                const std::size_t position = data.b;
                if (position < m_chunk.extra.size() &&
                    m_chunk.extra.size() - position >= 2) {
                    out += ", " + refName(m_chunk.extra[position]) + ", " +
                           refName(m_chunk.extra[position + 1]);
                } else {
                    out += ", <invalid>";
                }
                out += ')';
                return out;
            }
            case Op::Unsupported:
                return "unsupported(" + quoted(m_chunk, data.a, data.b) + ")";
            case Op::Comptime:
                return "comptime(stmts=" + refName(data.a) +
                       ", value=" + refName(data.b) + ")";
            case Op::Typed:
                return "as(" + refName(data.a) + ", " + type(data.b) + ")";
            case Op::ForIn: {
                const ForInView view = viewForIn(m_chunk, ref);
                std::string out = "for_in(" + refName(view.iterable);
                if (view.binding != VOID_REF) {
                    out += ", binding=" + refName(view.binding);
                }
                out += ", body=" + refName(view.body) + ")";
                return out;
            }
            case Op::IncDec: {
                const bool postfix = (data.b & INCDEC_POSTFIX) != 0;
                const bool decrement = (data.b & INCDEC_DECREMENT) != 0;
                std::string out = decrement ? (postfix ? "post_dec(" : "dec(")
                                            : (postfix ? "post_inc(" : "inc(");
                out += refName(data.a);
                constexpr std::uint32_t c_known =
                    INCDEC_POSTFIX | INCDEC_DECREMENT;
                const std::uint32_t unknown = data.b & ~c_known;
                if (unknown != 0) {
                    out += ", flags=" + std::to_string(unknown);
                }
                out += ')';
                return out;
            }
            case Op::TypeName:
            case Op::PtrType:
            case Op::ConstPtrType:
            case Op::RefType:
            case Op::RefMutType:
            case Op::ArrayType:
            case Op::FnType:
            case Op::StructType:
                return "type(" + type(ref) + ")";
            case Op::Function: {
                const FunctionView view = viewFunction(m_chunk, ref);
                const std::span<const Ref> params =
                    viewFunctionParams(m_chunk, ref);
                const std::string name = hasFunctionHeader(m_chunk, ref)
                                             ? quotedRef(m_chunk, view.name)
                                             : "\"<invalid>\"";
                std::string out = "func(" + name + ", params=[";
                for (std::size_t index = 0; index < params.size(); ++index) {
                    if (index != 0) {
                        out += ", ";
                    }
                    out += parameter(params[index]);
                }
                out += "], ret=" + type(view.ret_type) +
                       ", body=" + refName(view.body) + ")";
                return out;
            }
            case Op::Param:
                return "param(" + quotedRef(m_chunk, data.a) + ", " +
                       type(data.b) + ")";
            case Op::DeclRef: {
                const DeclRefView view = viewDeclRef(m_chunk, ref);
                std::string out = "decl_ref(" + quotedRef(m_chunk, view.name);
                if (view.import_idx != NO_IMPORT) {
                    out += ", import=#" + std::to_string(view.import_idx);
                }
                out += ')';
                return out;
            }
            case Op::CharLiteral:
                return "char(" + charLiteral(data.a) + ")";
            case Op::Break:
                return "break";
            case Op::Continue:
                return "continue";
            case Op::Invalid:
            case Op::Count:
                return "invalid";
        }
        return "invalid";
    }

    /**
     * @brief Renders a function parameter for a signature.
     */
    [[nodiscard]] std::string parameter(Ref param_ref) const {
        if (!isOp(m_chunk, param_ref, Op::Param)) {
            return refName(param_ref) + ": <invalid>";
        }
        const InstData& data = m_chunk.data[param_ref];
        std::string name = identifierOrQuoted(m_chunk, data.a);
        if (name == "\"\"") {
            name = "_";
        }
        return name + ": " + type(data.b);
    }

    /**
     * @brief Resolves a type reference into readable type syntax.
     */
    [[nodiscard]] std::string type(Ref ref) const {
        if (ref == VOID_REF) {
            return "void";
        }
        if (isReserved(ref) || !validInstruction(m_chunk, ref)) {
            return refName(ref);
        }
        if (m_type_active[ref] != 0) {
            return refName(ref);
        }
        m_type_active[ref] = 1;
        std::string out = computeType(ref);
        m_type_active[ref] = 0;
        return out;
    }

   private:
    [[nodiscard]] std::string binary(std::string_view name,
                                     const InstData& data) const {
        return std::string(name) + "(" + refName(data.a) + ", " +
               refName(data.b) + ")";
    }

    [[nodiscard]] std::string computeType(Ref ref) const {
        const InstData& data = m_chunk.data[ref];
        switch (m_chunk.op[ref]) {
            case Op::TypeName:
                return typeNameText(m_chunk, data.a, data.b);
            case Op::PtrType:
                return "*" + type(data.a);
            case Op::ConstPtrType:
                return "*const " + type(data.a);
            case Op::RefType:
                return "&" + type(data.a);
            case Op::RefMutType:
                return "&mut " + type(data.a);
            case Op::ArrayType:
                return "[" + type(data.a) + "; " +
                       constantText(m_chunk, data.b) + "]";
            case Op::FnType: {
                std::string out = "fn(";
                if (data.b >= m_chunk.extra.size()) {
                    out += "<invalid>";
                } else {
                    const std::span<const Ref> params =
                        viewRefList(m_chunk, data.b);
                    for (std::size_t index = 0; index < params.size();
                         ++index) {
                        if (index != 0) {
                            out += ", ";
                        }
                        out += type(params[index]);
                    }
                }
                out += ") -> " + type(data.a);
                return out;
            }
            case Op::StructType: {
                if (data.a >= m_chunk.extra.size()) {
                    return "struct <invalid>";
                }
                const StructTypeView view = viewStructType(m_chunk, ref);
                std::string out = "struct {";
                for (std::size_t at = 0; at + 2 < view.fields.size(); at += 3) {
                    if (at != 0) {
                        out += ", ";
                    }
                    out += identifierOrQuoted(m_chunk, view.fields[at]);
                    out += ": " + type(view.fields[at + 1]);
                    if (view.fields[at + 2] != VOID_REF) {
                        out +=
                            " = " + constantText(m_chunk, view.fields[at + 2]);
                    }
                }
                out += '}';
                if (view.fields.size() % 3 != 0) {
                    out += " <malformed>";
                }
                return out;
            }
            default:
                return refName(ref);
        }
    }

    const Chunk& m_chunk;
    mutable std::vector<std::uint8_t> m_type_active;
};

/**
 * @brief Finds the last `Function` instruction in `chunk`.
 */
[[nodiscard]] std::optional<Ref> findFunctionRoot(const Chunk& chunk) {
    std::optional<Ref> root;
    for (Ref ref = 0; ref < chunk.op.size(); ++ref) {
        if (chunk.op[ref] == Op::Function) {
            root = ref;
        }
    }
    return root;
}

/**
 * @brief Returns the source keyword for a declaration without a body.
 */
[[nodiscard]] std::string_view declKeyword(DeclKind kind) noexcept {
    switch (kind) {
        case DeclKind::Function:
            return "func";
        case DeclKind::Type:
            return "type";
        case DeclKind::Global:
            return "global";
        case DeclKind::Test:
            return "test";
        case DeclKind::Comptime:
            return "comptime";
    }
    return "decl";
}

/**
 * @brief Renders an owner-qualified declaration name.
 */
[[nodiscard]] std::string qualifiedName(std::string_view owner,
                                        std::string_view name) {
    if (owner.empty()) {
        return bareOrQuoted(name);
    }
    return bareOrQuoted(owner) + "::" + bareOrQuoted(name);
}

/**
 * @brief Prints a declaration that has no rendered function body.
 */
void printDeclOnly(const Decl& decl, std::ostream& out,
                   std::string_view note = {}) {
    if (decl.is_export) {
        out << "pub ";
    }
    if (decl.is_extern) {
        out << "extern ";
    }
    out << declKeyword(decl.kind) << ' ' << qualifiedName(decl.owner, decl.name)
        << ';';
    if (!note.empty()) {
        out << "  ; " << note;
    }
    out << '\n';
}

/**
 * @brief Renders one chunk through a dependency-ordered instruction tree.
 */
class ChunkRenderer {
   public:
    ChunkRenderer(const Chunk& chunk, std::ostream& out)
        : m_chunk(chunk),
          m_out(out),
          m_syntax(chunk),
          m_emitted(chunk.op.size(), 0),
          m_active(chunk.op.size(), 0) {}

    /**
     * @brief Prints a function root and its body.
     */
    void printFunction(Ref root, const Decl* decl) {
        const bool valid_root = isOp(m_chunk, root, Op::Function);
        if (root < m_emitted.size()) {
            m_emitted[root] = 1;
        }
        if (root < m_active.size()) {
            m_active[root] = 1;
        }
        const FunctionView view =
            valid_root ? viewFunction(m_chunk, root) : FunctionView{};

        std::string prefix;
        if (decl != nullptr) {
            if (decl->is_export) {
                prefix += "pub ";
            }
            if (decl->is_extern) {
                prefix += "extern ";
            }
            if (decl->kind == DeclKind::Test) {
                prefix += "test ";
            }
        }
        std::string name = valid_root && hasFunctionHeader(m_chunk, root)
                               ? identifierOrQuoted(m_chunk, view.name)
                               : "\"<invalid>\"";
        if (decl != nullptr && !decl->owner.empty()) {
            name = bareOrQuoted(decl->owner) + "::" + name;
        }
        m_out << prefix << "func " << name << '(';
        const std::span<const Ref> params =
            valid_root ? viewFunctionParams(m_chunk, root)
                       : std::span<const Ref>{};
        for (std::size_t index = 0; index < params.size(); ++index) {
            if (index != 0) {
                m_out << ", ";
            }
            m_out << m_syntax.parameter(params[index]);
        }
        m_out << ") -> "
              << (valid_root && hasFunctionHeader(m_chunk, root)
                      ? m_syntax.type(view.ret_type)
                      : "<invalid>")
              << " {\n";

        if (isOp(m_chunk, view.body, Op::Block)) {
            m_emitted[view.body] = 1;
            m_active[view.body] = 1;
            renderBlockMembers(view.body, 1);
            m_active[view.body] = 0;
        } else {
            writeIndent(m_out, 1);
            m_out << "; invalid body block " << refName(view.body) << '\n';
        }
        printUnplaced(1);
        m_out << "}\n";
        if (root < m_active.size()) {
            m_active[root] = 0;
        }
    }

    /**
     * @brief Prints every reachable instruction without a function header.
     */
    void printLooseInstructions(std::size_t indent) {
        for (Ref ref = 0; ref < m_chunk.op.size(); ++ref) {
            if (validInstruction(m_chunk, ref) && isElidedOp(m_chunk.op[ref])) {
                continue;
            }
            emitInstruction(ref, indent);
        }
    }

   private:
    /**
     * @brief Prints the un-emitted instructions left after function emission.
     */
    void printUnplaced(std::size_t indent) {
        bool wrote_header = false;
        for (Ref ref = 0; ref < m_chunk.op.size(); ++ref) {
            if (m_emitted[ref] != 0 || m_active[ref] != 0) {
                continue;
            }
            if (validInstruction(m_chunk, ref) && isElidedOp(m_chunk.op[ref])) {
                continue;
            }
            if (!wrote_header) {
                writeIndent(m_out, indent);
                m_out << "; unplaced instructions\n";
                wrote_header = true;
            }
            emitInstruction(ref, indent);
        }
    }

    /**
     * @brief Collects direct value operands of `ref` for dependency ordering.
     */
    void directValueOperands(Ref ref, std::vector<Ref>& out) const {
        if (!validInstruction(m_chunk, ref)) {
            return;
        }
        const InstData& data = m_chunk.data[ref];
        const auto add = [&out](Ref operand) {
            if (operand != VOID_REF) {
                out.push_back(operand);
            }
        };
        switch (m_chunk.op[ref]) {
            case Op::BoolLiteral:
                add(data.a);
                break;
            case Op::Load:
            case Op::Not:
            case Op::Neg:
            case Op::BitNot:
            case Op::AddrOf:
            case Op::AddrOfMut:
            case Op::IncDec:
            case Op::Typed:
            case Op::Ret:
            case Op::RunDefer:
            case Op::Br:
            case Op::FieldAccess:
                add(data.a);
                break;
            case Op::Store:
            case Op::Index:
            case Op::Add:
            case Op::Sub:
            case Op::Mul:
            case Op::Div:
            case Op::Mod:
            case Op::And:
            case Op::Or:
            case Op::Xor:
            case Op::Shl:
            case Op::Shr:
            case Op::Eq:
            case Op::Ne:
            case Op::Lt:
            case Op::Le:
            case Op::Gt:
            case Op::Ge:
            case Op::BoolAnd:
            case Op::BoolOr:
                add(data.a);
                add(data.b);
                break;
            case Op::Call: {
                const CallView view = viewCall(m_chunk, ref);
                add(view.callee);
                for (const Ref arg : view.args) {
                    add(arg);
                }
                break;
            }
            case Op::IntrinsicCall:
                for (const Ref arg : viewRefList(m_chunk, data.b)) {
                    add(arg);
                }
                break;
            case Op::Slice: {
                add(data.a);
                const std::size_t position = data.b;
                if (position < m_chunk.extra.size() &&
                    m_chunk.extra.size() - position >= 2) {
                    add(m_chunk.extra[position]);
                    add(m_chunk.extra[position + 1]);
                }
                break;
            }
            case Op::StructInit: {
                const StructInitView view = viewStructInit(m_chunk, ref);
                for (std::size_t at = 0; at + 1 < view.fields.size(); at += 2) {
                    add(view.fields[at + 1]);
                }
                break;
            }
            case Op::TupleInit:
                for (const Ref value : viewRefList(m_chunk, data.b)) {
                    add(value);
                }
                break;
            case Op::Invalid:
            case Op::IntLiteral:
            case Op::FloatLiteral:
            case Op::StringLiteral:
            case Op::NullLiteral:
            case Op::Alloca:
            case Op::Block:
            case Op::Loop:
            case Op::CondBr:
            case Op::Comptime:
            case Op::ForIn:
            case Op::TypeName:
            case Op::PtrType:
            case Op::ConstPtrType:
            case Op::RefType:
            case Op::RefMutType:
            case Op::ArrayType:
            case Op::FnType:
            case Op::StructType:
            case Op::Function:
            case Op::Param:
            case Op::DeclRef:
            case Op::Break:
            case Op::Continue:
            case Op::Unsupported:
            case Op::CharLiteral:
            case Op::Count:
                break;
        }
    }

    /**
     * @brief Recursively gathers un-emitted value dependencies of `ref`.
     */
    void collectDependencies(Ref ref, std::vector<Ref>& gathered,
                             std::vector<std::uint8_t>& seen,
                             std::vector<std::uint8_t>& visiting) const {
        if (!validInstruction(m_chunk, ref)) {
            return;
        }
        if (m_emitted[ref] != 0 || m_active[ref] != 0) {
            return;
        }
        const Op op = m_chunk.op[ref];
        if (isElidedOp(op) || op == Op::Function) {
            return;
        }
        if (seen[ref] != 0 || visiting[ref] != 0) {
            return;
        }
        visiting[ref] = 1;
        if (!isStructuralOp(op)) {
            std::vector<Ref> operands;
            directValueOperands(ref, operands);
            for (const Ref operand : operands) {
                collectDependencies(operand, gathered, seen, visiting);
            }
        }
        visiting[ref] = 0;
        if (m_emitted[ref] == 0 && m_active[ref] == 0) {
            seen[ref] = 1;
            gathered.push_back(ref);
        }
    }

    /**
     * @brief Emits needed value dependencies in ascending CIR reference order.
     */
    void ensureValues(std::span<const Ref> roots, std::size_t indent) {
        if (roots.empty() || m_chunk.op.empty()) {
            return;
        }
        std::vector<Ref> gathered;
        std::vector<std::uint8_t> seen(m_chunk.op.size(), 0);
        std::vector<std::uint8_t> visiting(m_chunk.op.size(), 0);
        for (const Ref root : roots) {
            collectDependencies(root, gathered, seen, visiting);
        }
        std::sort(gathered.begin(), gathered.end());
        gathered.erase(std::unique(gathered.begin(), gathered.end()),
                       gathered.end());
        for (const Ref dep : gathered) {
            if (m_emitted[dep] == 0 && m_active[dep] == 0) {
                emitInstruction(dep, indent);
            }
        }
    }

    /**
     * @brief Renders the members of a block without surrounding braces.
     */
    void renderBlockMembers(Ref block_ref, std::size_t indent) {
        if (!isOp(m_chunk, block_ref, Op::Block)) {
            writeIndent(m_out, indent);
            m_out << "; invalid block " << refName(block_ref) << '\n';
            return;
        }
        for (const Ref member : viewBlock(m_chunk, block_ref)) {
            if (validInstruction(m_chunk, member) &&
                isStructuralOp(m_chunk.op[member])) {
                if (m_active[member] != 0) {
                    writeIndent(m_out, indent);
                    m_out << "; cyclic " << structuralLabel(m_chunk.op[member])
                          << ' ' << refName(member) << '\n';
                    continue;
                }
                if (m_emitted[member] != 0) {
                    writeIndent(m_out, indent);
                    m_out << "; " << structuralLabel(m_chunk.op[member]) << ' '
                          << refName(member) << " already shown\n";
                    continue;
                }
            }
            emitInstruction(member, indent);
        }
    }

    /**
     * @brief Renders a branch or body block nested at `indent`.
     */
    void renderNestedBlock(Ref block_ref, std::size_t indent,
                           std::string_view label) {
        if (!isOp(m_chunk, block_ref, Op::Block)) {
            writeIndent(m_out, indent);
            m_out << "; invalid " << label << " block " << refName(block_ref)
                  << '\n';
            return;
        }
        if (m_active[block_ref] != 0 || m_emitted[block_ref] != 0) {
            writeIndent(m_out, indent);
            m_out << "; " << label << " block " << refName(block_ref)
                  << " already shown\n";
            return;
        }
        m_active[block_ref] = 1;
        m_emitted[block_ref] = 1;
        renderBlockMembers(block_ref, indent);
        m_active[block_ref] = 0;
    }

    /**
     * @brief Renders an individual instruction and any needed dependencies.
     */
    void emitInstruction(Ref ref, std::size_t indent) {
        if (!validInstruction(m_chunk, ref)) {
            writeIndent(m_out, indent);
            m_out << "; invalid instruction " << refName(ref) << '\n';
            return;
        }
        if (m_emitted[ref] != 0 || m_active[ref] != 0) {
            return;
        }
        const Op op = m_chunk.op[ref];
        if (isElidedOp(op)) {
            return;
        }
        m_active[ref] = 1;
        switch (op) {
            case Op::Block:
                emitBlock(ref, indent);
                break;
            case Op::Loop:
                emitLoop(ref, indent);
                break;
            case Op::CondBr:
                emitCondBr(ref, indent);
                break;
            case Op::ForIn:
                emitForIn(ref, indent);
                break;
            case Op::Comptime:
                emitComptime(ref, indent);
                break;
            default: {
                std::vector<Ref> operands;
                directValueOperands(ref, operands);
                ensureValues(operands, indent);
                m_emitted[ref] = 1;
                writeIndent(m_out, indent);
                m_out << m_syntax.instruction(ref) << '\n';
                break;
            }
        }
        m_active[ref] = 0;
    }

    /**
     * @brief Renders a `Block` as a nested instruction expression.
     */
    void emitBlock(Ref ref, std::size_t indent) {
        writeIndent(m_out, indent);
        m_out << '%' << ref << " = block {\n";
        m_emitted[ref] = 1;
        renderBlockMembers(ref, indent + 1);
        writeIndent(m_out, indent);
        m_out << "}\n";
    }

    /**
     * @brief Renders a `Loop` with block operands expanded as braces.
     */
    void emitLoop(Ref ref, std::size_t indent) {
        const std::span<const Ref> members = viewLoop(m_chunk, ref);
        std::vector<Ref> args;
        std::vector<Ref> blocks;
        for (const Ref member : members) {
            if (isOp(m_chunk, member, Op::Block)) {
                blocks.push_back(member);
            } else {
                args.push_back(member);
            }
        }
        ensureValues(args, indent);
        m_emitted[ref] = 1;
        writeIndent(m_out, indent);
        m_out << '%' << ref << " = loop(" << joinRefs(args, "", "") << ") {\n";
        const bool label_blocks = blocks.size() > 1;
        for (const Ref block : blocks) {
            if (label_blocks) {
                writeIndent(m_out, indent + 1);
                m_out << "; loop block " << refName(block) << '\n';
            }
            renderNestedBlock(block, indent + 1, "loop");
        }
        writeIndent(m_out, indent);
        m_out << "}\n";
    }

    /**
     * @brief Renders a conditional branch with nested then/else blocks.
     */
    void emitCondBr(Ref ref, std::size_t indent) {
        const CondBrView view = viewCondBr(m_chunk, ref);
        const std::array<Ref, 1> condition{view.cond};
        ensureValues(condition, indent);
        m_emitted[ref] = 1;
        writeIndent(m_out, indent);
        m_out << '%' << ref << " = condbr(" << refName(view.cond) << ") {\n";
        renderNestedBlock(view.then_block, indent + 1, "then");
        writeIndent(m_out, indent);
        m_out << "} else {\n";
        renderNestedBlock(view.else_block, indent + 1, "else");
        writeIndent(m_out, indent);
        m_out << "}\n";
    }

    /**
     * @brief Renders a `ForIn` instruction with its body block inline.
     */
    void emitForIn(Ref ref, std::size_t indent) {
        const ForInView view = viewForIn(m_chunk, ref);
        const std::array<Ref, 2> control{view.iterable, view.binding};
        ensureValues(control, indent);
        m_emitted[ref] = 1;
        writeIndent(m_out, indent);
        m_out << '%' << ref << " = for_in(" << refName(view.iterable);
        if (view.binding != VOID_REF) {
            m_out << ", binding=" << refName(view.binding);
        }
        m_out << ") {\n";
        renderNestedBlock(view.body, indent + 1, "body");
        writeIndent(m_out, indent);
        m_out << "}\n";
    }

    /**
     * @brief Renders a `Comptime` instruction, expanding its statement block.
     */
    void emitComptime(Ref ref, std::size_t indent) {
        const InstData& data = m_chunk.data[ref];
        const bool block_form = isOp(m_chunk, data.a, Op::Block) &&
                                m_emitted[data.a] == 0 && m_active[data.a] == 0;
        if (!block_form) {
            const std::array<Ref, 2> operands{data.a, data.b};
            ensureValues(operands, indent);
            m_emitted[ref] = 1;
            writeIndent(m_out, indent);
            m_out << m_syntax.instruction(ref) << '\n';
            return;
        }
        const std::array<Ref, 1> value{data.b};
        ensureValues(value, indent);
        m_emitted[ref] = 1;
        writeIndent(m_out, indent);
        m_out << '%' << ref << " = comptime(";
        if (data.b != VOID_REF) {
            m_out << "value=" << refName(data.b);
        }
        m_out << ") {\n";
        renderNestedBlock(data.a, indent + 1, "comptime");
        writeIndent(m_out, indent);
        m_out << "}\n";
    }

    const Chunk& m_chunk;
    std::ostream& m_out;
    Syntax m_syntax;
    std::vector<std::uint8_t> m_emitted;
    std::vector<std::uint8_t> m_active;
};

/**
 * @brief Renders a whole module with top-level items separated by blank lines.
 */
class ModuleRenderer {
   public:
    ModuleRenderer(const Module& module, std::ostream& out)
        : m_module(module), m_out(out) {}

    void print() {
        bool wrote_item = false;
        for (const Import& import : m_module.imports) {
            m_out << "import " << quoteText(import.name) << '\n';
            wrote_item = true;
        }
        const auto beginItem = [&]() {
            if (wrote_item) {
                m_out << '\n';
            }
            wrote_item = true;
        };

        std::vector<std::uint8_t> chunk_used(m_module.chunks.size(), 0);
        for (const Decl& decl : m_module.decls) {
            beginItem();
            const bool has_chunk = decl.chunk_index != NO_DECL &&
                                   static_cast<std::size_t>(decl.chunk_index) <
                                       m_module.chunks.size();
            if (!has_chunk) {
                std::string note;
                if (decl.chunk_index != NO_DECL) {
                    note = "invalid chunk " + std::to_string(decl.chunk_index);
                }
                printDeclOnly(decl, m_out, note);
                continue;
            }
            const std::size_t index =
                static_cast<std::size_t>(decl.chunk_index);
            if (chunk_used[index] != 0) {
                printDeclOnly(
                    decl, m_out,
                    "chunk " + std::to_string(index) + " already printed");
                continue;
            }
            chunk_used[index] = 1;
            const Chunk& chunk = m_module.chunks[index];
            const std::optional<Ref> root = findFunctionRoot(chunk);
            if (root.has_value()) {
                ChunkRenderer(chunk, m_out).printFunction(*root, &decl);
                continue;
            }
            printDeclOnly(
                decl, m_out,
                "chunk " + std::to_string(index) + " has no function");
            if (!chunk.op.empty()) {
                m_out << "{\n";
                ChunkRenderer(chunk, m_out).printLooseInstructions(1);
                m_out << "}\n";
            }
        }

        for (std::size_t index = 0; index < m_module.chunks.size(); ++index) {
            if (chunk_used[index] != 0) {
                continue;
            }
            beginItem();
            const Chunk& chunk = m_module.chunks[index];
            m_out << "; orphan chunk [" << index << "]\n";
            const std::optional<Ref> root = findFunctionRoot(chunk);
            if (root.has_value()) {
                ChunkRenderer(chunk, m_out).printFunction(*root, nullptr);
            } else {
                m_out << "{\n";
                ChunkRenderer(chunk, m_out).printLooseInstructions(1);
                m_out << "}\n";
            }
        }
    }

   private:
    const Module& m_module;
    std::ostream& m_out;
};

}  // namespace

std::string Printer::instruction(const Chunk& chunk, Ref ref) {
    return Syntax(chunk).instruction(ref);
}

void Printer::print(const Module& module, std::ostream& out) {
    ModuleRenderer(module, out).print();
}

}  // namespace cora::cir
