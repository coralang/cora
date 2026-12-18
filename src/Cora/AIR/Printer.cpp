/**
 * @file Printer.cpp
 * @brief Implements the human-readable AIR renderer.
 */
#include <Cora/AIR/Printer.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <ostream>
#include <sstream>
#include <string>

namespace cora::air {

using support::InternPool;
using support::TypeTag;
using support::ValueTag;

namespace {

/// @brief Returns `text` quoted, with control bytes and quotes escaped.
[[nodiscard]] std::string quoted(std::string_view text) {
    static constexpr char c_hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (const char ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        if (ch == '"' || ch == '\\') {
            result += '\\';
            result += ch;
        } else if (ch == '\n') {
            result += "\\n";
        } else if (ch == '\t') {
            result += "\\t";
        } else if (byte < 0x20 || byte == 0x7F) {
            result += "\\x";
            result += c_hex[byte >> 4U];
            result += c_hex[byte & 0xFU];
        } else {
            result += ch;
        }
    }
    result += '"';
    return result;
}

/// @brief Returns the mnemonic of a binary operator.
[[nodiscard]] const char* binaryName(BinaryOp op) noexcept {
    static constexpr std::array<const char*, 16> c_names = {
        "add", "sub", "mul", "div", "rem", "and", "or", "xor",
        "shl", "shr", "eq",  "ne",  "lt",  "le",  "gt", "ge"};
    const auto index = static_cast<std::size_t>(op);
    return index < c_names.size() ? c_names[index] : "?";
}

/// @brief Returns the reason printed for an assertion.
[[nodiscard]] const char* assertName(std::uint32_t kind) noexcept {
    switch (static_cast<AssertKind>(kind)) {
        case AssertKind::Bounds:
            return "bounds";
        case AssertKind::DivisionByZero:
            return "divide by zero";
        case AssertKind::User:
            return "assert";
    }
    return "?";
}

/**
 * @brief Renders one function body.
 */
class BodyPrinter {
   public:
    BodyPrinter(const Module& module, const InternPool& pool, const Body& body,
                std::ostream& out)
        : m_module(module), m_pool(pool), m_body(body), m_out(out) {}

    void print() {
        for (std::size_t index = 0; index < m_body.locals.size(); ++index) {
            const Local& local = m_body.locals[index];
            m_out << "    let " << (local.is_mutable ? "mut " : "") << '_'
                  << index << ": " << m_pool.describe(local.type) << ';';
            if (local.name != 0) {
                m_out << "  // " << m_pool.symbol_name(local.name);
            } else if (local.kind == LocalKind::Result) {
                m_out << "  // result";
            }
            m_out << '\n';
        }
        for (std::size_t block = 0; block < m_body.blocks.size(); ++block) {
            m_out << "    bb" << block << ": {\n";
            const Range range = m_body.blocks[block].statements;
            for (std::uint32_t index = 0; index < range.count; ++index) {
                m_out << "        ";
                statement(m_body.statements[range.start + index]);
                m_out << ";\n";
            }
            m_out << "        ";
            terminator(m_body.blocks[block].terminator);
            m_out << ";\n    }\n";
        }
    }

   private:
    [[nodiscard]] std::string place(PlaceId id) const {
        const Place& target = m_body.places[id];
        std::string text = "_" + std::to_string(target.local);
        TypeId current = m_body.locals[target.local].type;
        for (std::uint32_t index = 0; index < target.path.count; ++index) {
            const Projection& step =
                m_body.projections[target.path.start + index];
            switch (step.kind) {
                case ProjectionKind::Deref:
                    text = "(*" + text + ")";
                    break;
                case ProjectionKind::Field: {
                    const auto& fields = m_pool.fields(current);
                    text += '.';
                    text +=
                        step.arg < fields.size()
                            ? std::string(m_pool.string(fields[step.arg].name))
                            : std::to_string(step.arg);
                    break;
                }
                case ProjectionKind::Index:
                    text += "[_" + std::to_string(step.arg) + "]";
                    break;
            }
            current = step.type;
        }
        return text;
    }

    [[nodiscard]] std::string operand(std::uint32_t bits) const {
        const Operand value{bits};
        switch (value.kind()) {
            case OperandKind::Copy:
                return "copy " + place(value.id());
            case OperandKind::Move:
                return "move " + place(value.id());
            case OperandKind::Const:
                return "const " +
                       Printer::value(m_module, m_pool,
                                      m_body.constants[value.id()].value);
        }
        return "?";
    }

    [[nodiscard]] std::string operands(std::uint32_t start,
                                       std::uint32_t count) const {
        std::string text;
        for (std::uint32_t index = 0; index < count; ++index) {
            text += index != 0 ? ", " : "";
            text += operand(m_body.operands[start + index].bits);
        }
        return text;
    }

    [[nodiscard]] std::string rvalue(const Rvalue& value) const {
        const auto borrow = static_cast<BorrowKind>(value.op);
        switch (value.kind) {
            case RvalueKind::Use:
                return operand(value.a);
            case RvalueKind::Ref:
                return std::string(borrow == BorrowKind::Shared ? "&"
                                   : borrow == BorrowKind::Mut  ? "&mut "
                                                                : "&mut2 ") +
                       place(value.a);
            case RvalueKind::RawRef:
                return std::string(borrow == BorrowKind::Shared ? "&raw const "
                                                                : "&raw mut ") +
                       place(value.a);
            case RvalueKind::Unary:
                return std::string(
                           static_cast<UnaryOp>(value.op) == UnaryOp::Neg
                               ? "neg"
                           : static_cast<UnaryOp>(value.op) == UnaryOp::Not
                               ? "not"
                               : "bitnot") +
                       "(" + operand(value.a) + ")";
            case RvalueKind::Binary:
                return std::string(
                           binaryName(static_cast<BinaryOp>(value.op))) +
                       "(" + operand(value.a) + ", " + operand(value.b) + ")";
            case RvalueKind::Cast:
                return operand(value.a) + " as " + m_pool.describe(value.b);
            case RvalueKind::Len:
                return "len(" + place(value.a) + ")";
            case RvalueKind::Aggregate:
                return m_pool.describe(value.b) + " {" +
                       operands(value.a, value.c) + "}";
            case RvalueKind::Slice:
                return std::string(borrow == BorrowKind::Shared ? "&"
                                                                : "&mut ") +
                       place(value.a) + "[" + operand(value.b) + " .. " +
                       operand(value.c) + "]";
        }
        return "?";
    }

    void statement(const Statement& step) {
        switch (step.kind) {
            case StatementKind::Assign:
                m_out << place(step.a) << " = "
                      << rvalue(m_body.rvalues[step.b]);
                break;
            case StatementKind::StorageLive:
                m_out << "StorageLive(_" << step.a << ')';
                break;
            case StatementKind::StorageDead:
                m_out << "StorageDead(_" << step.a << ')';
                break;
        }
    }

    void terminator(const Terminator& exit) {
        switch (exit.kind) {
            case TerminatorKind::Goto:
                m_out << "goto -> bb" << exit.a;
                break;
            case TerminatorKind::Switch:
                m_out << "switch(" << operand(exit.a) << ") -> [";
                for (std::uint32_t index = 0; index < exit.c; ++index) {
                    const SwitchCase& arm = m_body.cases[exit.b + index];
                    m_out << arm.value << ": bb" << arm.target << ", ";
                }
                m_out << "otherwise: bb" << exit.d << ']';
                break;
            case TerminatorKind::Call: {
                const Call& call = m_body.calls[exit.a];
                m_out << place(call.result) << " = ";
                if (call.kind == CalleeKind::Direct) {
                    m_out << '@' << m_module.functions[call.callee].name;
                } else {
                    m_out << '(' << operand(call.callee) << ')';
                }
                m_out << '(' << operands(call.args.start, call.args.count)
                      << ") -> bb" << call.next;
                break;
            }
            case TerminatorKind::Assert:
                m_out << "assert(" << operand(exit.a) << ", \""
                      << assertName(exit.c) << "\") -> bb" << exit.b;
                break;
            case TerminatorKind::Return:
                m_out << "return";
                break;
            case TerminatorKind::Unreachable:
                m_out << "unreachable";
                break;
        }
    }

    const Module& m_module;
    const InternPool& m_pool;
    const Body& m_body;
    std::ostream& m_out;
};

}  // namespace

std::string Printer::value(const Module& module, const InternPool& pool,
                           ValueId value) {
    const support::ValueKey& key = pool.value(value).key;
    const auto suffix = [&]() -> std::string {
        const TypeTag tag = pool.type(key.type).key.tag;
        if (tag == TypeTag::Int || tag == TypeTag::UInt ||
            tag == TypeTag::Float) {
            return "_" + pool.describe(key.type);
        }
        return {};
    };

    switch (key.tag) {
        case ValueTag::Int:
            return std::to_string(static_cast<std::int64_t>(key.bits)) +
                   suffix();
        case ValueTag::UInt:
            return std::to_string(key.bits) + suffix();
        case ValueTag::Float: {
            double number = 0.0;
            static_assert(sizeof(number) == sizeof(key.bits));
            std::memcpy(&number, &key.bits, sizeof(number));
            std::ostringstream text;
            text.precision(17);
            text << number;
            return text.str() + suffix();
        }
        case ValueTag::String:
            return quoted(pool.string(key.string));
        case ValueTag::Bool:
            return key.bits != 0 ? "true" : "false";
        case ValueTag::Char:
            if (key.bits >= 0x20 && key.bits < 0x7F && key.bits != '\'') {
                return std::string("'") + static_cast<char>(key.bits) + "'";
            }
            return "char(" + std::to_string(key.bits) + ")";
        case ValueTag::Null:
            return "null";
        case ValueTag::Aggregate: {
            const support::InternedType& type = pool.type(key.type);
            const bool is_struct = type.key.tag == TypeTag::Struct;
            std::string text = is_struct ? type.display + " {" : "[";
            for (std::size_t index = 0; index < key.elements.size(); ++index) {
                text += index != 0 ? ", " : "";
                if (is_struct && index < type.fields.size()) {
                    text += pool.string(type.fields[index].name);
                    text += ": ";
                }
                text += Printer::value(module, pool, key.elements[index]);
            }
            text += is_struct ? "}" : "]";
            return text;
        }
        case ValueTag::Function:
            return key.bits < module.functions.size()
                       ? "@" + module.functions[key.bits].name
                       : "@?";
        case ValueTag::Global:
            return key.bits < module.globals.size()
                       ? "&" + module.globals[key.bits].name
                       : "&?";
        case ValueTag::Invalid:
            break;
    }
    return "?";
}

void Printer::print(const Module& module, const InternPool& pool,
                    std::ostream& out) {
    for (const Global& global : module.globals) {
        out << (global.is_export ? "pub " : "")
            << (global.is_mutable ? "global mut " : "const ") << global.name
            << ": " << pool.describe(global.type) << " = "
            << value(module, pool, global.init) << ";\n";
    }
    for (const Function& function : module.functions) {
        const support::TypeKey& type = pool.type(function.type).key;
        out << (function.is_export ? "pub " : "")
            << (function.is_extern ? "extern " : "") << "func " << function.name
            << '(';
        for (std::size_t index = 0; index < type.params.size(); ++index) {
            out << (index != 0 ? ", " : "");
            if (!function.is_extern) {
                out << '_' << index + 1 << ": ";
            }
            out << pool.describe(type.params[index]);
        }
        out << ") -> " << pool.describe(type.return_type);
        if (function.is_extern) {
            out << ";\n";
            continue;
        }
        out << " {\n";
        BodyPrinter(module, pool, function.body, out).print();
        out << "}\n";
    }
}

}  // namespace cora::air
