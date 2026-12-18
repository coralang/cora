/**
 * @file Verifier.cpp
 * @brief Implements the AIR consistency checker.
 */
#include <Cora/AIR/Verifier.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace cora::air {

using support::InternPool;
using support::TypeKey;
using support::TypeTag;

namespace {

/**
 * @brief Checks one function body, collecting problems.
 */
class BodyVerifier {
   public:
    BodyVerifier(const Module& module, const InternPool& pool,
                 const Function& function, std::vector<std::string>& problems)
        : m_module(module),
          m_pool(pool),
          m_function(function),
          m_body(function.body),
          m_problems(problems) {}

    void verify() {
        const TypeKey& signature = key(m_function.type);
        check(signature.tag == TypeTag::Function, "function type expected");
        check(m_body.arg_count == signature.params.size(),
              "parameter count differs from the signature");
        if (!check(m_body.locals.size() > m_body.arg_count, "missing locals") ||
            !check(!m_body.blocks.empty(), "no entry block")) {
            return;
        }
        check(m_body.locals[0].type == signature.return_type,
              "result local has the wrong type");
        for (std::size_t index = 0;
             index < signature.params.size() && index < m_body.arg_count;
             ++index) {
            check(m_body.locals[index + 1].type == signature.params[index],
                  "parameter local has the wrong type");
        }
        for (const Local& local : m_body.locals) {
            const TypeTag tag = key(local.type).tag;
            check(tag != TypeTag::ComptimeInt &&
                      tag != TypeTag::ComptimeFloat &&
                      tag != TypeTag::Invalid && tag != TypeTag::Error,
                  "local without a runtime type");
        }
        check(m_body.statement_src.size() == m_body.statements.size(),
              "statement sources out of step");
        check(m_body.terminator_src.size() == m_body.blocks.size(),
              "terminator sources out of step");
        check(m_body.local_src.size() == m_body.locals.size(),
              "local sources out of step");

        for (PlaceId id = 0; id < m_body.places.size(); ++id) {
            place(id);
        }
        if (!m_places_ok) {
            return;
        }
        for (const Statement& step : m_body.statements) {
            statement(step);
        }
        for (const BasicBlock& block : m_body.blocks) {
            check(static_cast<std::size_t>(block.statements.start) +
                          block.statements.count <=
                      m_body.statements.size(),
                  "statement range out of bounds");
            terminator(block.terminator);
        }
    }

   private:
    bool check(bool condition, const char* message) {
        if (!condition) {
            m_problems.push_back(m_function.name + ": " + message);
        }
        return condition;
    }

    [[nodiscard]] const TypeKey& key(TypeId type) const {
        return m_pool.type(type).key;
    }

    [[nodiscard]] bool isInteger(TypeId type) const {
        const TypeTag tag = key(type).tag;
        return tag == TypeTag::Int || tag == TypeTag::UInt;
    }

    [[nodiscard]] bool isUsize(TypeId type) const {
        return key(type).tag == TypeTag::UInt &&
               m_pool.describe(type) == "usize";
    }

    void place(PlaceId id) {
        const Place& target = m_body.places[id];
        const auto fail = [this](bool condition, const char* message) {
            m_places_ok = check(condition, message) && m_places_ok;
            return condition;
        };
        if (!fail(target.local < m_body.locals.size(), "place of no local") ||
            !fail(static_cast<std::size_t>(target.path.start) +
                          target.path.count <=
                      m_body.projections.size(),
                  "place path out of bounds")) {
            return;
        }
        TypeId current = m_body.locals[target.local].type;
        for (std::uint32_t index = 0; index < target.path.count; ++index) {
            const Projection& step =
                m_body.projections[target.path.start + index];
            TypeId next = 0;
            switch (step.kind) {
                case ProjectionKind::Deref:
                    fail(key(current).tag == TypeTag::Reference ||
                             key(current).tag == TypeTag::Pointer,
                         "dereference of a non-pointer");
                    next = key(current).element;
                    break;
                case ProjectionKind::Field: {
                    const auto& fields = m_pool.fields(current);
                    if (!fail(step.arg < fields.size(), "no such field")) {
                        return;
                    }
                    next = fields[step.arg].type;
                    break;
                }
                case ProjectionKind::Index:
                    fail(key(current).tag == TypeTag::Array ||
                             key(current).tag == TypeTag::Slice,
                         "index into a non-array");
                    fail(step.arg < m_body.locals.size() &&
                             isUsize(m_body.locals[step.arg].type),
                         "index local is not a usize");
                    next = key(current).element;
                    break;
            }
            if (!fail(next == step.type, "projection has the wrong type")) {
                return;
            }
            current = next;
        }
        fail(current == target.type, "place has the wrong type");
    }

    /// @brief Returns the type of an operand, or 0 when it is malformed.
    TypeId operand(std::uint32_t bits) {
        const Operand value{bits};
        if (value.kind() == OperandKind::Const) {
            if (!check(value.id() < m_body.constants.size(),
                       "no such constant")) {
                return 0;
            }
            check(m_body.constants[value.id()].value != 0,
                  "constant without a value");
            return m_body.constants[value.id()].type;
        }
        if (!check(value.id() < m_body.places.size(), "no such place")) {
            return 0;
        }
        return m_body.places[value.id()].type;
    }

    [[nodiscard]] bool castAllowed(TypeId from, TypeId to) const {
        const TypeKey& source = key(from);
        const TypeKey& target = key(to);
        if (source.tag == TypeTag::UInt || source.tag == TypeTag::Int) {
            // Widening conversions and the conversion of an index to `usize`.
            return target.tag == TypeTag::Int || target.tag == TypeTag::UInt;
        }
        if (source.tag == TypeTag::Float) {
            return target.tag == TypeTag::Float &&
                   target.bit_width >= source.bit_width;
        }
        if (source.tag == TypeTag::String) {
            return target.tag == TypeTag::Pointer && !target.is_mutable;
        }
        if (source.tag != TypeTag::Reference &&
            source.tag != TypeTag::Pointer) {
            return false;
        }
        // Mutability can be dropped but never gained, and only references
        // can turn into pointers.
        if (target.is_mutable && !source.is_mutable) {
            return false;
        }
        if (target.tag == TypeTag::Reference &&
            source.tag != TypeTag::Reference) {
            return false;
        }
        if (target.tag != TypeTag::Reference &&
            target.tag != TypeTag::Pointer) {
            return false;
        }
        if (source.element == target.element) {
            return true;
        }
        return key(source.element).tag == TypeTag::Array &&
               key(target.element).tag == TypeTag::Slice &&
               key(source.element).element == key(target.element).element;
    }

    void rvalue(const Rvalue& value, TypeId result) {
        const auto borrow = static_cast<BorrowKind>(value.op);
        switch (value.kind) {
            case RvalueKind::Use:
                check(operand(value.a) == result, "use changes the type");
                break;
            case RvalueKind::Ref:
            case RvalueKind::RawRef: {
                if (!check(value.a < m_body.places.size(), "no such place")) {
                    return;
                }
                const TypeTag tag = value.kind == RvalueKind::Ref
                                        ? TypeTag::Reference
                                        : TypeTag::Pointer;
                check(key(result).tag == tag &&
                          key(result).element == m_body.places[value.a].type &&
                          key(result).is_mutable ==
                              (borrow != BorrowKind::Shared),
                      "borrow has the wrong type");
                break;
            }
            case RvalueKind::Unary: {
                check(operand(value.a) == result, "unary changes the type");
                const TypeTag tag = key(result).tag;
                switch (static_cast<UnaryOp>(value.op)) {
                    case UnaryOp::Neg:
                        check(tag == TypeTag::Int || tag == TypeTag::Float,
                              "negation of an unsigned or non-number");
                        break;
                    case UnaryOp::Not:
                        check(tag == TypeTag::Bool, "not of a non-bool");
                        break;
                    case UnaryOp::BitNot:
                        check(isInteger(result), "bitnot of a non-integer");
                        break;
                }
                break;
            }
            case RvalueKind::Binary: {
                const TypeId left = operand(value.a);
                const TypeId right = operand(value.b);
                const auto op = static_cast<BinaryOp>(value.op);
                if (op >= BinaryOp::Eq) {
                    check(left == right, "comparison of different types");
                    check(key(result).tag == TypeTag::Bool,
                          "comparison does not yield bool");
                } else if (op == BinaryOp::Shl || op == BinaryOp::Shr) {
                    check(
                        left == result && isInteger(result) && isInteger(right),
                        "shift has the wrong types");
                } else {
                    check(left == result && right == result,
                          "operands differ from the result type");
                }
                break;
            }
            case RvalueKind::Cast:
                check(value.b == result, "cast target differs from result");
                check(castAllowed(operand(value.a), result),
                      "cast is not allowed");
                break;
            case RvalueKind::Len: {
                if (!check(value.a < m_body.places.size(), "no such place")) {
                    return;
                }
                const TypeTag tag = key(m_body.places[value.a].type).tag;
                check(tag == TypeTag::Array || tag == TypeTag::Slice ||
                          tag == TypeTag::String,
                      "length of a value without one");
                check(isUsize(result), "length is not a usize");
                break;
            }
            case RvalueKind::Aggregate: {
                check(value.b == result, "aggregate type differs from result");
                if (!check(static_cast<std::size_t>(value.a) + value.c <=
                               m_body.operands.size(),
                           "aggregate out of bounds")) {
                    return;
                }
                const TypeKey& type = key(result);
                const auto& fields = m_pool.fields(result);
                const std::uint64_t expected =
                    type.tag == TypeTag::Array ? type.length : fields.size();
                if (!check(value.c == expected, "aggregate arity")) {
                    return;
                }
                for (std::uint32_t index = 0; index < value.c; ++index) {
                    const TypeId element = type.tag == TypeTag::Array
                                               ? type.element
                                               : fields[index].type;
                    check(operand(m_body.operands[value.a + index].bits) ==
                              element,
                          "aggregate element has the wrong type");
                }
                break;
            }
            case RvalueKind::Slice: {
                if (!check(value.a < m_body.places.size(), "no such place")) {
                    return;
                }
                const TypeKey& base = key(m_body.places[value.a].type);
                const TypeKey& slice = key(key(result).element);
                check(key(result).tag == TypeTag::Reference &&
                          slice.tag == TypeTag::Slice &&
                          slice.element == base.element &&
                          key(result).is_mutable ==
                              (borrow != BorrowKind::Shared),
                      "slice has the wrong type");
                check(isUsize(operand(value.b)) && isUsize(operand(value.c)),
                      "slice bound is not a usize");
                break;
            }
        }
    }

    void statement(const Statement& step) {
        if (step.kind != StatementKind::Assign) {
            check(step.a < m_body.locals.size(), "storage of no local");
            return;
        }
        if (check(
                step.a < m_body.places.size() && step.b < m_body.rvalues.size(),
                "assignment out of bounds")) {
            rvalue(m_body.rvalues[step.b], m_body.places[step.a].type);
        }
    }

    void target(BlockId block) {
        check(block < m_body.blocks.size(), "jump to no block");
    }

    void terminator(const Terminator& exit) {
        switch (exit.kind) {
            case TerminatorKind::Goto:
                target(exit.a);
                break;
            case TerminatorKind::Switch: {
                const TypeTag tag = key(operand(exit.a)).tag;
                check(tag == TypeTag::Bool || tag == TypeTag::Int ||
                          tag == TypeTag::UInt || tag == TypeTag::Char,
                      "switch on a non-scalar");
                if (check(static_cast<std::size_t>(exit.b) + exit.c <=
                              m_body.cases.size(),
                          "switch cases out of bounds")) {
                    for (std::uint32_t index = 0; index < exit.c; ++index) {
                        target(m_body.cases[exit.b + index].target);
                    }
                }
                target(exit.d);
                break;
            }
            case TerminatorKind::Call:
                if (check(exit.a < m_body.calls.size(), "no such call")) {
                    call(m_body.calls[exit.a]);
                }
                break;
            case TerminatorKind::Assert:
                check(key(operand(exit.a)).tag == TypeTag::Bool,
                      "assertion of a non-bool");
                target(exit.b);
                break;
            case TerminatorKind::Return:
            case TerminatorKind::Unreachable:
                break;
        }
    }

    void call(const Call& data) {
        TypeId callee = 0;
        if (data.kind == CalleeKind::Direct) {
            if (!check(data.callee < m_module.functions.size(),
                       "call of no function")) {
                return;
            }
            callee = m_module.functions[data.callee].type;
        } else {
            callee = operand(data.callee);
        }
        const TypeKey& signature = key(callee);
        if (!check(signature.tag == TypeTag::Function,
                   "call of a non-function") ||
            !check(data.args.count == signature.params.size() &&
                       static_cast<std::size_t>(data.args.start) +
                               data.args.count <=
                           m_body.operands.size(),
                   "wrong number of arguments")) {
            return;
        }
        for (std::uint32_t index = 0; index < data.args.count; ++index) {
            check(operand(m_body.operands[data.args.start + index].bits) ==
                      signature.params[index],
                  "argument has the wrong type");
        }
        check(data.result < m_body.places.size() &&
                  m_body.places[data.result].type == signature.return_type,
              "call result has the wrong type");
        target(data.next);
    }

    const Module& m_module;
    const InternPool& m_pool;
    const Function& m_function;
    const Body& m_body;
    std::vector<std::string>& m_problems;
    bool m_places_ok = true;
};

}  // namespace

std::vector<std::string> Verifier::verify(const Module& module,
                                          const InternPool& pool) {
    std::vector<std::string> problems;
    for (const Function& function : module.functions) {
        if (!function.is_extern) {
            BodyVerifier(module, pool, function, problems).verify();
        }
    }
    return problems;
}

}  // namespace cora::air
