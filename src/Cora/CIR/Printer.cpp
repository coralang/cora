/**
 * @file Printer.cpp
 * @brief Implements the human-readable CIR renderer.
 */

#include <Cora/CIR/Printer.h>
#include <Cora/CIR/Views.h>

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>

namespace cora::cir {
namespace {

/**
 * @brief Renders one instruction reference.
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
 *
 * @param[in] text Raw text.
 * @return Escaped contents without surrounding quotes.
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
 * @brief Renders a string-pool slice as a quoted literal.
 *
 * @param[in] chunk Chunk owning the pool.
 * @param[in] offset String offset.
 * @param[in] length String length.
 * @return Quoted and escaped spelling, or `"<invalid>"`.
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
 *
 * @param[in] chunk Chunk owning the pool.
 * @param[in] offset String offset.
 * @return Quoted and escaped spelling, or `"<invalid>"`.
 */
[[nodiscard]] std::string quotedRef(const Chunk& chunk, StringRef offset) {
    if (offset == NO_STRING) {
        return "\"\"";
    }
    const std::string_view text = chunk.strings.at(offset);
    if (!chunk.strings.contains(offset, static_cast<std::uint32_t>(text.size()))) {
        return "\"<invalid>\"";
    }
    return quoteText(text);
}

/**
 * @brief Renders a character literal with escapes for non-printable bytes.
 *
 * @param[in] code Character code.
 * @return Quoted character literal such as `'a'` or `'\n'`.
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
 * @brief Renders a length-prefixed `extra` slice as a reference list.
 *
 * @param[in] chunk Chunk owning the words.
 * @param[in] offset Offset of the length prefix.
 * @return Bracket-delimited list such as `[%1, %2]`.
 */
[[nodiscard]] std::string refList(const Chunk& chunk, std::uint32_t offset) {
    return joinRefs(viewRefList(chunk, offset), "[", "]");
}

/**
 * @brief Returns the 64-bit immediate of an `IntLiteral`.
 *
 * @param[in] data Instruction payload.
 * @return Combined immediate value.
 */
[[nodiscard]] std::uint64_t literalValue(const InstData& data) noexcept {
    return static_cast<std::uint64_t>(data.a) |
           (static_cast<std::uint64_t>(data.b) << 32U);
}

/**
 * @brief Renders `Alloca` mutability flags.
 *
 * @param[in] flags Raw flag bits.
 * @return Names such as `const` or `mut`, joined by `|`.
 */
[[nodiscard]] std::string allocaFlags(std::uint32_t flags) {
    std::string out;
    const auto append = [&out](std::string_view name) {
        if (!out.empty()) {
            out += '|';
        }
        out += name;
    };
    if ((flags & ALLOCA_CONST) != 0) {
        append("const");
    }
    if ((flags & ALLOCA_MUTABLE) != 0) {
        append("mut");
    }
    constexpr std::uint32_t c_known = ALLOCA_CONST | ALLOCA_MUTABLE;
    const std::uint32_t unknown = flags & ~c_known;
    if (unknown != 0) {
        append(std::to_string(unknown));
    }
    return out;
}

/**
 * @brief Renders an `IncDec` instruction operand and flags.
 */
[[nodiscard]] std::string incDecText(const InstData& data) {
    const bool postfix = (data.b & INCDEC_POSTFIX) != 0;
    const bool decrement = (data.b & INCDEC_DECREMENT) != 0;
    const std::string op = decrement ? "--" : "++";
    const std::string target = refName(data.a);
    std::string out = postfix ? target + op : op + target;
    constexpr std::uint32_t c_known = INCDEC_POSTFIX | INCDEC_DECREMENT;
    const std::uint32_t unknown = data.b & ~c_known;
    if (unknown != 0) {
        out += " (flags=" + std::to_string(unknown) + ')';
    }
    return out;
}

/**
 * @brief Renders a `Param` reference with its decoded name and type.
 */
[[nodiscard]] std::string paramText(const Chunk& chunk, Ref param) {
    if (isInstruction(param) && param < chunk.op.size() &&
        chunk.op[param] == Op::Param) {
        const InstData& data = chunk.data[param];
        return refName(param) + " " + quotedRef(chunk, data.a) + ": " +
               refName(data.b);
    }
    return refName(param);
}

/**
 * @brief Writes a struct type's flat `(name, type, default)` triples.
 */
void writeStructType(const Chunk& chunk, std::span<const Ref> fields,
                     std::ostream& out) {
    out << " {";
    for (std::size_t at = 0; at + 2 < fields.size(); at += 3) {
        if (at != 0) {
            out << ", ";
        }
        out << quotedRef(chunk, fields[at]) << ": "
            << refName(fields[at + 1]);
        if (fields[at + 2] != VOID_REF) {
            out << " = " << refName(fields[at + 2]);
        }
    }
    out << '}';
    if (fields.size() % 3 != 0) {
        out << " <malformed>";
    }
}

/**
 * @brief Writes a struct initializer's flat `(name, value)` pairs.
 */
void writeStructInit(const Chunk& chunk, std::span<const Ref> fields,
                     std::ostream& out) {
    out << " {";
    for (std::size_t at = 0; at + 1 < fields.size(); at += 2) {
        if (at != 0) {
            out << ", ";
        }
        out << quotedRef(chunk, fields[at]) << ": "
            << refName(fields[at + 1]);
    }
    out << '}';
    if (fields.size() % 2 != 0) {
        out << " <malformed>";
    }
}

/**
 * @brief Renders one instruction body and source suffix.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] ref Instruction reference.
 * @param[in,out] out Destination stream.
 */
void renderInstruction(const Chunk& chunk, Ref ref, std::ostream& out) {
    if (!isInstruction(ref) || ref >= chunk.op.size()) {
        out << '%' << ref << " = Invalid";
        return;
    }
    const Op op = chunk.op[ref];
    const InstData& data = chunk.data[ref];
    out << '%' << ref << " = " << opName(op);

    switch (op) {
        case Op::IntLiteral:
            out << ' ' << literalValue(data);
            break;
        case Op::FloatLiteral:
        case Op::StringLiteral:
        case Op::TypeName:
            out << ' ' << quoted(chunk, data.a, data.b);
            break;
        case Op::BoolLiteral:
            out << ' ' << refName(data.a);
            break;
        case Op::NullLiteral:
            break;
        case Op::Alloca: {
            const AllocaView view = viewAlloca(chunk, ref);
            out << " type=" << refName(view.type)
                << " name=" << quotedRef(chunk, view.name);
            if (view.flags != 0) {
                out << " flags=" << allocaFlags(view.flags);
            }
            break;
        }
        case Op::Load:
        case Op::Not:
        case Op::Neg:
        case Op::BitNot:
        case Op::AddrOf:
        case Op::AddrOfMut:
        case Op::RunDefer:
            out << ' ' << refName(data.a);
            break;
        case Op::Ret:
            out << ' ' << refName(data.a);
            if (data.b == 1) {
                out << " implicit";
            }
            break;
        case Op::CharLiteral:
            out << ' ' << charLiteral(data.a);
            break;
        case Op::Typed:
            out << ' ' << refName(data.a) << " : " << refName(data.b);
            break;
        case Op::IncDec:
            out << ' ' << incDecText(data);
            break;
        case Op::Store:
            out << ' ' << refName(data.a) << " <- " << refName(data.b);
            break;
        case Op::Call: {
            const CallView view = viewCall(chunk, ref);
            out << ' ' << refName(view.callee)
                << joinRefs(view.args, "(", ")");
            break;
        }
        case Op::IntrinsicCall: {
            const std::span<const Ref> args = viewRefList(chunk, data.b);
            out << " #" << data.a << joinRefs(args, "(", ")");
            break;
        }
        case Op::Block:
        case Op::Loop:
            out << ' ' << refList(chunk, data.a);
            break;
        case Op::CondBr: {
            const CondBrView view = viewCondBr(chunk, ref);
            out << ' ' << refName(view.cond) << " ? "
                << refName(view.then_block) << " : "
                << refName(view.else_block);
            break;
        }
        case Op::Br:
            out << ' ' << refName(data.a);
            break;
        case Op::Break:
        case Op::Continue:
            break;
        case Op::StructInit: {
            const StructInitView view = viewStructInit(chunk, ref);
            out << " type=" << refName(view.type);
            writeStructInit(chunk, view.fields, out);
            break;
        }
        case Op::StructType: {
            const StructTypeView view = viewStructType(chunk, ref);
            writeStructType(chunk, view.fields, out);
            break;
        }
        case Op::ForIn: {
            const ForInView view = viewForIn(chunk, ref);
            out << " iterable=" << refName(view.iterable)
                << " binding=" << refName(view.binding)
                << " body=" << refName(view.body);
            break;
        }
        case Op::FieldAccess:
            out << ' ' << refName(data.a) << '.' << quotedRef(chunk, data.b);
            break;
        case Op::Index:
            out << ' ' << refName(data.a) << '[' << refName(data.b) << ']';
            break;
        case Op::Slice: {
            out << ' ' << refName(data.a) << '[';
            const std::size_t position = data.b;
            if (position <= chunk.extra.size() &&
                chunk.extra.size() - position >= 2) {
                out << refName(chunk.extra[position]) << ".."
                    << refName(chunk.extra[position + 1]);
            } else {
                out << "..";
            }
            out << ']';
            break;
        }
        case Op::Comptime:
            out << " stmts=" << refName(data.a)
                << " value=" << refName(data.b);
            break;
        case Op::Unsupported:
            out << ' ' << quoted(chunk, data.a, data.b);
            break;
        case Op::TupleInit:
            out << " type=" << refName(data.a)
                << " values=" << refList(chunk, data.b);
            break;
        case Op::PtrType:
        case Op::ConstPtrType:
        case Op::RefType:
        case Op::RefMutType:
            out << " of " << refName(data.a);
            break;
        case Op::ArrayType:
            out << " [" << refName(data.a) << "; " << refName(data.b) << ']';
            break;
        case Op::FnType:
            out << " ret=" << refName(data.a)
                << " params=" << refList(chunk, data.b);
            break;
        case Op::Function: {
            const FunctionView view = viewFunction(chunk, ref);
            out << ' ' << quotedRef(chunk, view.name)
                << " ret=" << refName(view.ret_type) << " params=[";
            const std::span<const Ref> params = viewFunctionParams(chunk, ref);
            for (std::size_t index = 0; index < params.size(); ++index) {
                if (index != 0) {
                    out << ", ";
                }
                out << paramText(chunk, params[index]);
            }
            out << "] body=" << refName(view.body);
            break;
        }
        case Op::Param:
            out << ' ' << quotedRef(chunk, data.a) << " : "
                << refName(data.b);
            break;
        case Op::DeclRef: {
            const DeclRefView view = viewDeclRef(chunk, ref);
            out << ' ' << quotedRef(chunk, view.name);
            if (view.import_idx != NO_IMPORT) {
                out << " import=" << view.import_idx;
            }
            break;
        }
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
            out << ' ' << refName(data.a) << ", " << refName(data.b);
            break;
        case Op::Invalid:
        case Op::Count:
            break;
    }
    const std::uint32_t source =
        ref < chunk.src.size() ? chunk.src[ref] : 0;
    out << "  ; src+" << source;
}

}  // namespace

std::string Printer::instruction(const Chunk& chunk, Ref ref) {
    std::ostringstream out;
    renderInstruction(chunk, ref, out);
    return out.str();
}

void Printer::print(const Module& module, std::ostream& out) {
    out << "CIR line_starts=" << module.line_starts.size()
        << " imports=" << module.imports.size()
        << " decls=" << module.decls.size()
        << " chunks=" << module.chunks.size() << '\n';
    for (const Import& import : module.imports) {
        out << "import " << import.name << '\n';
    }
    for (std::size_t index = 0; index < module.decls.size(); ++index) {
        const Decl& decl = module.decls[index];
        out << "decl [" << index << "] " << declKindName(decl.kind) << ' '
            << (decl.is_export ? "pub " : "")
            << (decl.is_extern ? "extern " : "");
        if (!decl.owner.empty()) {
            out << decl.owner << "::";
        }
        out << decl.name;
        if (decl.chunk_index != NO_DECL) {
            out << " chunk=" << decl.chunk_index;
        }
        out << '\n';
    }
    for (std::size_t index = 0; index < module.chunks.size(); ++index) {
        const Chunk& chunk = module.chunks[index];
        out << "chunk [" << index << "] decl_src_start=" << chunk.decl_src_start
            << " ops=" << chunk.op.size() << " extra=" << chunk.extra.size()
            << " strings=" << chunk.strings.size() << '\n';
        for (Ref ref = 0; ref < chunk.op.size(); ++ref) {
            out << "  ";
            renderInstruction(chunk, ref, out);
            out << '\n';
        }
    }
}

}  // namespace cora::cir
