/**
 * @file Printer.cpp
 * @brief Implements the human-readable CIR renderer.
 */

#include <Cora/CIR/Printer.h>
#include <Cora/CIR/Views.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ostream>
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
 * @brief Renders a string-pool slice as a quoted literal.
 *
 * @param[in] chunk Chunk owning the pool.
 * @param[in] offset String offset.
 * @param[in] length String length.
 * @return Quoted spelling, or `"<invalid>"`.
 */
[[nodiscard]] std::string quoted(const Chunk& chunk, StringRef offset,
                                 std::uint32_t length) {
    if (!chunk.strings.inBounds(offset, length)) {
        return "\"<invalid>\"";
    }
    const std::string_view text = chunk.strings.at(offset);
    if (text.size() != length) {
        return "\"<invalid>\"";
    }
    return '"' + std::string(text) + '"';
}

/**
 * @brief Renders an interned string by its pool offset.
 *
 * @param[in] chunk Chunk owning the pool.
 * @param[in] offset String offset.
 * @return Quoted spelling, or `"<invalid>"`.
 */
[[nodiscard]] std::string quotedRef(const Chunk& chunk, StringRef offset) {
    const std::string_view text = chunk.strings.at(offset);
    if (offset != NO_STRING && text.empty()) {
        return "\"<invalid>\"";
    }
    return '"' + std::string(text) + '"';
}

/**
 * @brief Renders a length-prefixed `extra` slice as a reference list.
 *
 * @param[in] chunk Chunk owning the words.
 * @param[in] offset Offset of the length prefix.
 * @return Bracket-delimited list such as `[%1, %2]`.
 */
[[nodiscard]] std::string refList(const Chunk& chunk, std::uint32_t offset) {
    if (offset >= chunk.extra.size()) {
        return "[]";
    }
    const std::size_t available = chunk.extra.size() - offset - 1;
    const std::size_t count =
        std::min<std::size_t>(chunk.extra[offset], available);
    std::string out = "[";
    for (std::size_t index = 0; index < count; ++index) {
        const std::size_t position =
            static_cast<std::size_t>(offset) + 1 + index;
        if (index != 0) {
            out += ", ";
        }
        out += refName(chunk.extra[position]);
    }
    out += ']';
    return out;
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
 * @brief Renders one instruction.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] ref Instruction reference.
 * @param[in,out] out Destination stream.
 */
void printInstruction(const Chunk& chunk, Ref ref, std::ostream& out) {
    const Op op = chunk.op[ref];
    const InstData& data = chunk.data[ref];
    out << "  %" << ref << " = " << opName(op);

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
                out << " flags=" << view.flags;
            }
            break;
        }
        case Op::Load:
        case Op::Not:
        case Op::Neg:
        case Op::BitNot:
        case Op::AddrOf:
        case Op::AddrOfMut:
        case Op::Ret:
        case Op::RunDefer:
            out << ' ' << refName(data.a);
            break;
        case Op::CharLiteral:
            out << " '" << static_cast<char>(data.a & 0xFFU) << "'";
            break;
        case Op::Typed:
            out << ' ' << refName(data.a) << " : " << refName(data.b);
            break;
        case Op::IncDec:
            out << ' ' << refName(data.a) << " flags=" << data.b;
            break;
        case Op::Store:
            out << ' ' << refName(data.a) << " <- " << refName(data.b);
            break;
        case Op::Call: {
            const CallView view = viewCall(chunk, ref);
            out << ' ' << refName(view.callee) << '(';
            for (std::size_t index = 0; index < view.args.size(); ++index) {
                if (index != 0) {
                    out << ", ";
                }
                out << refName(view.args[index]);
            }
            out << ')';
            break;
        }
        case Op::IntrinsicCall:
            out << " #" << data.a << '(';
            if (data.b < chunk.extra.size()) {
                out << refList(chunk, data.b);
            }
            out << ')';
            break;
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
        case Op::StructInit:
            out << " type=" << refName(data.a)
                << " extra=" << data.b;
            break;
        case Op::StructType:
            out << " extra=" << data.a;
            break;
        case Op::ForIn: {
            const ForInView view = viewForIn(chunk, ref);
            out << " iterable=" << refName(view.iterable)
                << " binding=" << refName(view.binding)
                << " body=" << refName(view.body);
            break;
        }
        case Op::FieldAccess:
            out << ' ' << refName(data.a) << " . " << quotedRef(chunk, data.b);
            break;
        case Op::Index:
            out << ' ' << refName(data.a) << '[' << refName(data.b) << ']';
            break;
        case Op::Slice: {
            out << ' ' << refName(data.a) << '[';
            if (static_cast<std::size_t>(data.b) + 1 < chunk.extra.size()) {
                out << refName(chunk.extra[data.b]) << ".."
                    << refName(chunk.extra[data.b + 1]);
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
            out << " type=" << refName(data.a) << " values=" << data.b;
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
                << " ret=" << refName(view.ret_type) << " params=";
            const std::span<const Ref> params = viewFunctionParams(chunk, ref);
            out << '[';
            for (std::size_t index = 0; index < params.size(); ++index) {
                if (index != 0) {
                    out << ", ";
                }
                out << refName(params[index]);
            }
            out << "] body=" << refName(view.body);
            break;
        }
        case Op::Param:
            out << ' ' << quotedRef(chunk, data.a) << " : " << refName(data.b);
            break;
        case Op::DeclRef: {
            const DeclRefView view = viewDeclRef(chunk, ref);
            out << ' ' << quotedRef(chunk, view.name);
            if (view.import_idx != NO_IMPORT) {
                out << " import=" << view.import_idx;
            }
            break;
        }
        case Op::Invalid:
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
        case Op::Count:
            break;
    }
    out << "  ; src+" << chunk.src[ref] << '\n';
}

}  // namespace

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
            << (decl.is_export ? "pub " : "") << decl.name;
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
            printInstruction(chunk, ref, out);
        }
    }
}

}  // namespace cora::cir
