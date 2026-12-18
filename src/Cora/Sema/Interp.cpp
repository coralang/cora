/**
 * @file Interp.cpp
 * @brief Runs typed AIR at compile time.
 *
 * The interpreter executes the same blocks, places, and rvalues that a code
 * generator would see. Every local is an allocation; pointers and slices
 * name an allocation, a generation (so a pointer to a local whose storage
 * ended is detected), and a path into it. Calls use an explicit frame stack,
 * so deep recursion in the program cannot overflow the compiler's stack.
 */
#include "Internal.h"
#include <cstring>
#include <limits>
#include <new>

namespace cora::sema {

using air::BinaryOp;
using air::Operand;
using air::OperandKind;
using air::RvalueKind;
using air::TerminatorKind;
using diag::DiagID;

namespace {

/// @brief Thrown inside the interpreter to unwind to `Machine::run`.
struct Failure {
    std::string message;  ///< Empty when the error was already reported.
};

/// @brief One projection step of a path into an allocation.
struct Step {
    bool is_index = false;  ///< Index (true) or field (false).
    std::uint64_t n = 0;    ///< Index or field number.

    [[nodiscard]] bool operator==(const Step& other) const noexcept {
        return is_index == other.is_index && n == other.n;
    }
};

/// @brief A run-time value.
struct CtVal {
    enum class Kind : std::uint8_t {
        Uninit,  ///< Not written yet.
        Scalar,  ///< Integer, float, bool, or char bits.
        Str,     ///< An interned string.
        Agg,     ///< Struct or array.
        Ptr,     ///< Pointer or reference to one location.
        Slice,   ///< Reference to a window of an array.
        Func,    ///< A function; `bits` is its index.
        Null,    ///< A null pointer.
    };
    Kind kind = Kind::Uninit;  ///< What it is.
    std::uint64_t bits = 0;    ///< Scalar or function.
    support::StringId str = support::INVALID_STRING_ID;  ///< String.
    std::vector<CtVal> items;  ///< Aggregate elements.
    std::uint32_t alloc = 0;   ///< Pointer target.
    std::uint32_t gen = 0;     ///< Target generation.
    std::vector<Step> path;    ///< Path in the target.
    std::uint64_t start = 0;   ///< Slice window start.
    std::uint64_t len = 0;     ///< Slice window length.
};

/// @brief Storage of one local of one frame.
struct Alloc {
    CtVal value;            ///< Current contents.
    TypeId type = 0;        ///< Declared type of the local.
    std::uint32_t gen = 0;  ///< Changes whenever the storage dies or restarts.
    bool live = false;      ///< Storage exists.
};

/// @brief A resolved place.
struct Loc {
    std::uint32_t alloc = 0;  ///< Allocation.
    std::uint32_t gen = 0;    ///< Generation it must still have.
    std::vector<Step> path;   ///< Path into the allocation.
    bool window = false;      ///< A slice window rather than one value.
    std::uint64_t start = 0;  ///< Window start.
    std::uint64_t len = 0;    ///< Window length.
    TypeId type = 0;          ///< Type of the place.
};

/// @brief One active call.
struct Frame {
    const air::Body* body = nullptr;  ///< Code being run.
    std::uint32_t function =
        air::c_no_id;                   ///< Function index; none for the root.
    std::vector<std::uint32_t> locals;  ///< Allocation of each local.
    air::BlockId block = 0;             ///< Current block.
    air::PlaceId result_place = 0;      ///< Caller place for the result.
    air::BlockId return_block = 0;      ///< Caller block to resume.
};

constexpr std::uint64_t c_max_aggregate = std::uint64_t{1} << 22U;

[[nodiscard]] double bitsToDouble(std::uint64_t bits) noexcept {
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

[[nodiscard]] std::uint64_t doubleToBits(double value) noexcept {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

[[nodiscard]] CtVal scalar(std::uint64_t bits) {
    CtVal value;
    value.kind = CtVal::Kind::Scalar;
    value.bits = bits;
    return value;
}

class Machine {
   public:
    Machine(Analyzer& analyzer, const air::Body& body, TypeId result_type,
            const Pos& at)
        : m_a(analyzer),
          m_pool(analyzer.pool),
          m_root(&body),
          m_result_type(result_type),
          m_at(at) {}

    CtOutcome run() {
        CtOutcome outcome;
        try {
            pushFrame(*m_root, air::c_no_id);
            outcome.value = loop();
            outcome.ok = true;
        } catch (const Failure& failure) {
            outcome.error = CtError{failure.message, m_function, m_src};
        } catch (const std::bad_alloc&) {
            outcome.error = CtError{"compile-time evaluation ran out of memory",
                                    m_function, m_src};
        }
        return outcome;
    }

   private:
    [[noreturn]] static void fail(std::string message) {
        throw Failure{std::move(message)};
    }

    [[nodiscard]] const TypeKey& key(TypeId type) const {
        return m_pool.type(type).key;
    }
    [[nodiscard]] TypeTag tag(TypeId type) const { return key(type).tag; }

    // ---- memory ------------------------------------------------------------
    std::uint32_t newAlloc(TypeId type) {
        std::uint32_t id = 0;
        if (!m_free.empty()) {
            id = m_free.back();
            m_free.pop_back();
        } else {
            id = static_cast<std::uint32_t>(m_allocs.size());
            m_allocs.emplace_back();
        }
        Alloc& alloc = m_allocs[id];
        alloc.value = CtVal{};
        alloc.type = type;
        ++alloc.gen;
        alloc.live = true;
        return id;
    }

    void freeAlloc(std::uint32_t id) {
        Alloc& alloc = m_allocs[id];
        alloc.value = CtVal{};
        ++alloc.gen;
        alloc.live = false;
        m_free.push_back(id);
    }

    void pushFrame(const air::Body& body, std::uint32_t function) {
        if (m_frames.size() >= m_a.options.comptime_call_depth) {
            fail("the call depth limit of " +
                 std::to_string(m_a.options.comptime_call_depth) +
                 " was exceeded (infinite recursion?)");
        }
        Frame frame;
        frame.body = &body;
        frame.function = function;
        frame.locals.reserve(body.locals.size());
        for (const air::Local& local : body.locals) {
            frame.locals.push_back(newAlloc(local.type));
        }
        m_frames.push_back(std::move(frame));
    }

    void popFrame() {
        for (const std::uint32_t id : m_frames.back().locals) {
            freeAlloc(id);
        }
        m_frames.pop_back();
    }

    void materialize(CtVal& value, TypeId type) {
        const TypeKey& type_key = key(type);
        std::uint64_t count = 0;
        if (type_key.tag == TypeTag::Struct) {
            count = m_pool.fields(type).size();
        } else if (type_key.tag == TypeTag::Array) {
            count = type_key.length;
        } else {
            fail("malformed place");
        }
        if (count > c_max_aggregate) {
            fail("array of " + std::to_string(count) +
                 " elements is too large for compile-time evaluation");
        }
        value.kind = CtVal::Kind::Agg;
        value.items.assign(static_cast<std::size_t>(count), CtVal{});
    }

    CtVal* slot(const Loc& loc, bool for_write) {
        Alloc& alloc = m_allocs[loc.alloc];
        if (!alloc.live || alloc.gen != loc.gen) {
            fail("use of a variable whose storage has ended");
        }
        CtVal* value = &alloc.value;
        TypeId type = alloc.type;
        for (const Step& step : loc.path) {
            if (value->kind == CtVal::Kind::Uninit) {
                if (!for_write) {
                    fail("use of an uninitialized value");
                }
                materialize(*value, type);
            }
            if (value->kind != CtVal::Kind::Agg) {
                fail("malformed place");
            }
            if (step.n >= value->items.size()) {
                fail("index out of bounds");
            }
            value = &value->items[static_cast<std::size_t>(step.n)];
            if (step.is_index) {
                type = key(type).element;
            } else {
                type =
                    m_pool.fields(type)[static_cast<std::size_t>(step.n)].type;
            }
        }
        return value;
    }

    Loc resolve(const Frame& frame, air::PlaceId id) {
        const air::Body& body = *frame.body;
        const air::Place& place = body.places[id];
        Loc loc;
        loc.alloc = frame.locals[place.local];
        loc.gen = m_allocs[loc.alloc].gen;
        loc.type = body.locals[place.local].type;
        for (std::uint32_t at = 0; at < place.path.count; ++at) {
            const air::Projection& step =
                body.projections[place.path.start + at];
            switch (step.kind) {
                case air::ProjectionKind::Deref: {
                    if (loc.window) {
                        fail("malformed place");
                    }
                    const CtVal* pointer = slot(loc, false);
                    switch (pointer->kind) {
                        case CtVal::Kind::Ptr:
                            loc.alloc = pointer->alloc;
                            loc.gen = pointer->gen;
                            loc.path = pointer->path;
                            break;
                        case CtVal::Kind::Slice:
                            loc.alloc = pointer->alloc;
                            loc.gen = pointer->gen;
                            loc.path = pointer->path;
                            loc.window = true;
                            loc.start = pointer->start;
                            loc.len = pointer->len;
                            break;
                        case CtVal::Kind::Null:
                            fail("null pointer dereference");
                        default:
                            fail(
                                "dereference of a value that is not a pointer");
                    }
                    break;
                }
                case air::ProjectionKind::Field:
                    if (loc.window) {
                        fail("malformed place");
                    }
                    loc.path.push_back(Step{false, step.arg});
                    break;
                case air::ProjectionKind::Index: {
                    const CtVal& index = m_allocs[frame.locals[step.arg]].value;
                    if (index.kind != CtVal::Kind::Scalar) {
                        fail("use of an uninitialized index");
                    }
                    if (loc.window) {
                        if (index.bits >= loc.len) {
                            fail("index out of bounds");
                        }
                        loc.path.push_back(Step{true, loc.start + index.bits});
                        loc.window = false;
                    } else {
                        loc.path.push_back(Step{true, index.bits});
                    }
                    break;
                }
            }
            loc.type = step.type;
        }
        loc.type = place.type;
        return loc;
    }

    // ---- values ------------------------------------------------------------
    CtVal fromValue(ValueId id) {
        const support::ValueKey& stored = m_pool.value(id).key;
        CtVal value;
        switch (stored.tag) {
            case ValueTag::Int:
            case ValueTag::UInt:
            case ValueTag::Float:
            case ValueTag::Bool:
            case ValueTag::Char:
                return scalar(stored.bits);
            case ValueTag::String:
                value.kind = CtVal::Kind::Str;
                value.str = stored.string;
                return value;
            case ValueTag::Null:
                value.kind = CtVal::Kind::Null;
                return value;
            case ValueTag::Aggregate:
                value.kind = CtVal::Kind::Agg;
                value.items.reserve(stored.elements.size());
                for (const ValueId element : stored.elements) {
                    value.items.push_back(fromValue(element));
                }
                return value;
            case ValueTag::Function:
                value.kind = CtVal::Kind::Func;
                value.bits = stored.bits;
                return value;
            case ValueTag::Global:
                fail(
                    "a mutable global variable cannot be used at compile time");
            default:
                fail("malformed constant");
        }
    }

    ValueId toValue(const CtVal& value, TypeId type) {
        const TypeKey& type_key = key(type);
        const auto need = [&](CtVal::Kind kind) {
            if (value.kind == CtVal::Kind::Uninit) {
                fail("the result is not fully initialized");
            }
            if (value.kind != kind) {
                fail("the result does not have the expected shape");
            }
        };
        switch (type_key.tag) {
            case TypeTag::Void:
                return 0;
            case TypeTag::Int:
                need(CtVal::Kind::Scalar);
                return m_pool.intern_int(static_cast<std::int64_t>(value.bits),
                                         type);
            case TypeTag::UInt:
                need(CtVal::Kind::Scalar);
                return m_pool.intern_uint(value.bits, type);
            case TypeTag::Bool:
                need(CtVal::Kind::Scalar);
                return m_pool.intern_bool(value.bits != 0);
            case TypeTag::Char:
                need(CtVal::Kind::Scalar);
                return m_pool.intern_char(static_cast<char32_t>(value.bits),
                                          type);
            case TypeTag::Float:
                need(CtVal::Kind::Scalar);
                return m_pool.intern_float(bitsToDouble(value.bits), type);
            case TypeTag::String: {
                need(CtVal::Kind::Str);
                support::ValueKey text;
                text.tag = ValueTag::String;
                text.type = type;
                text.string = value.str;
                return m_pool.intern_value(text);
            }
            case TypeTag::Function: {
                need(CtVal::Kind::Func);
                support::ValueKey function;
                function.tag = ValueTag::Function;
                function.type = type;
                function.bits = value.bits;
                return m_pool.intern_value(function);
            }
            case TypeTag::Struct: {
                need(CtVal::Kind::Agg);
                const auto& fields = m_pool.fields(type);
                if (fields.size() != value.items.size()) {
                    fail("malformed struct value");
                }
                std::vector<ValueId> elements;
                elements.reserve(fields.size());
                for (std::size_t at = 0; at < fields.size(); ++at) {
                    elements.push_back(
                        toValue(value.items[at], fields[at].type));
                }
                return m_pool.intern_aggregate(std::move(elements), type);
            }
            case TypeTag::Array: {
                need(CtVal::Kind::Agg);
                std::vector<ValueId> elements;
                elements.reserve(value.items.size());
                for (const CtVal& item : value.items) {
                    elements.push_back(toValue(item, type_key.element));
                }
                return m_pool.intern_aggregate(std::move(elements), type);
            }
            case TypeTag::Pointer:
            case TypeTag::Reference:
                if (value.kind == CtVal::Kind::Null) {
                    return m_pool.intern_null(type);
                }
                fail(
                    "a pointer or reference cannot be kept as a compile-time "
                    "value");
            default:
                fail("'" + m_a.name(type) +
                     "' cannot be kept as a compile-time value");
        }
    }

    [[nodiscard]] TypeId operandType(const Frame& frame,
                                     Operand operand) const {
        const air::Body& body = *frame.body;
        return operand.kind() == OperandKind::Const
                   ? body.constants[operand.id()].type
                   : body.places[operand.id()].type;
    }

    void charge(const CtVal& value) {
        if (value.kind == CtVal::Kind::Agg) {
            m_steps += value.items.size() / 32;
        }
    }

    CtVal operand(const Frame& frame, Operand op) {
        if (op.kind() == OperandKind::Const) {
            return fromValue(frame.body->constants[op.id()].value);
        }
        const Loc loc = resolve(frame, op.id());
        if (loc.window) {
            fail("a slice cannot be copied by value");
        }
        const CtVal* value = slot(loc, false);
        if (value->kind == CtVal::Kind::Uninit) {
            fail("use of an uninitialized value");
        }
        charge(*value);
        return *value;
    }

    [[nodiscard]] std::uint64_t scalarOf(const CtVal& value) {
        if (value.kind != CtVal::Kind::Scalar) {
            fail("use of an uninitialized value");
        }
        return value.bits;
    }

    [[nodiscard]] static bool samePointer(const CtVal& lhs, const CtVal& rhs) {
        if (lhs.kind != rhs.kind) {
            return false;
        }
        if (lhs.kind == CtVal::Kind::Null) {
            return true;
        }
        return lhs.alloc == rhs.alloc && lhs.gen == rhs.gen &&
               lhs.path == rhs.path && lhs.start == rhs.start &&
               lhs.len == rhs.len;
    }

    // ---- rvalues
    // --------------------------------------------------------------
    CtVal binary(const Frame& frame, const air::Rvalue& rvalue) {
        const auto op = static_cast<BinaryOp>(rvalue.op);
        const TypeId type = operandType(frame, Operand{rvalue.a});
        const TypeKey& type_key = key(type);
        const CtVal lhs = operand(frame, Operand{rvalue.a});
        const CtVal rhs = operand(frame, Operand{rvalue.b});
        const bool compare = op >= BinaryOp::Eq;
        const bool equality = op == BinaryOp::Eq || op == BinaryOp::Ne;
        const auto truth = [&](bool value) { return scalar(value ? 1 : 0); };

        switch (type_key.tag) {
            case TypeTag::Int:
            case TypeTag::UInt: {
                const IntType int_type{type_key.bit_width,
                                       type_key.tag == TypeTag::Int};
                const std::uint64_t a = scalarOf(lhs);
                const std::uint64_t b = scalarOf(rhs);
                if (compare) {
                    return truth(intCompare(op, int_type, a, b));
                }
                std::uint64_t bits = 0;
                switch (intBinary(op, int_type, a, b, bits)) {
                    case ArithStatus::Ok:
                        return scalar(bits);
                    case ArithStatus::DivZero:
                        fail("division by zero");
                    case ArithStatus::Overflow:
                        if (op == BinaryOp::Shl || op == BinaryOp::Shr) {
                            fail("shift amount is too large");
                        }
                        fail("arithmetic overflow");
                    default:
                        fail("malformed arithmetic");
                }
            }
            case TypeTag::Float: {
                const double a = bitsToDouble(scalarOf(lhs));
                const double b = bitsToDouble(scalarOf(rhs));
                if (compare) {
                    return truth(floatCompare(op, a, b));
                }
                double result = 0.0;
                if (floatBinary(op, type_key.bit_width, a, b, result) !=
                    ArithStatus::Ok) {
                    fail("malformed arithmetic");
                }
                return scalar(doubleToBits(result));
            }
            case TypeTag::Bool: {
                const std::uint64_t a = scalarOf(lhs) != 0 ? 1 : 0;
                const std::uint64_t b = scalarOf(rhs) != 0 ? 1 : 0;
                switch (op) {
                    case BinaryOp::And:
                        return scalar(a & b);
                    case BinaryOp::Or:
                        return scalar(a | b);
                    case BinaryOp::Xor:
                        return scalar(a ^ b);
                    case BinaryOp::Eq:
                        return truth(a == b);
                    case BinaryOp::Ne:
                        return truth(a != b);
                    default:
                        fail("malformed arithmetic");
                }
            }
            case TypeTag::Char:
                if (!compare) {
                    fail("malformed arithmetic");
                }
                return truth(intCompare(op, IntType{32, false}, scalarOf(lhs),
                                        scalarOf(rhs)));
            case TypeTag::String:
                if (!equality || lhs.kind != CtVal::Kind::Str ||
                    rhs.kind != CtVal::Kind::Str) {
                    fail("malformed arithmetic");
                }
                return truth((lhs.str == rhs.str) == (op == BinaryOp::Eq));
            case TypeTag::Pointer:
            case TypeTag::Reference:
                if (!equality) {
                    fail("malformed arithmetic");
                }
                return truth(samePointer(lhs, rhs) == (op == BinaryOp::Eq));
            default:
                fail("malformed arithmetic");
        }
    }

    CtVal unary(const Frame& frame, const air::Rvalue& rvalue) {
        const auto op = static_cast<air::UnaryOp>(rvalue.op);
        const TypeId type = operandType(frame, Operand{rvalue.a});
        const TypeKey& type_key = key(type);
        const CtVal value = operand(frame, Operand{rvalue.a});
        const std::uint64_t bits = scalarOf(value);
        switch (type_key.tag) {
            case TypeTag::Bool:
                if (op != air::UnaryOp::Not) {
                    break;
                }
                return scalar(bits == 0 ? 1 : 0);
            case TypeTag::Float:
                if (op != air::UnaryOp::Neg) {
                    break;
                }
                return scalar(doubleToBits(-bitsToDouble(bits)));
            case TypeTag::Int:
            case TypeTag::UInt: {
                std::uint64_t result = 0;
                const IntType int_type{type_key.bit_width,
                                       type_key.tag == TypeTag::Int};
                if (intUnary(op, int_type, bits, result) != ArithStatus::Ok) {
                    fail("arithmetic overflow");
                }
                return scalar(result);
            }
            default:
                break;
        }
        fail("malformed arithmetic");
    }

    CtVal cast(const Frame& frame, const air::Rvalue& rvalue) {
        const TypeId from = operandType(frame, Operand{rvalue.a});
        const TypeId to = rvalue.b;
        const TypeKey& from_key = key(from);
        const TypeKey& to_key = key(to);
        CtVal value = operand(frame, Operand{rvalue.a});

        const auto is_int = [](const TypeKey& k) {
            return k.tag == TypeTag::Int || k.tag == TypeTag::UInt;
        };
        if (is_int(from_key) && is_int(to_key)) {
            return scalar(
                intWrap(IntType{to_key.bit_width, to_key.tag == TypeTag::Int},
                        scalarOf(value)));
        }
        if (from_key.tag == TypeTag::Float && to_key.tag == TypeTag::Float) {
            return scalar(doubleToBits(
                floatRound(to_key.bit_width, bitsToDouble(scalarOf(value)))));
        }
        if (is_int(from_key) && to_key.tag == TypeTag::Float) {
            const double number =
                from_key.tag == TypeTag::Int
                    ? static_cast<double>(static_cast<std::int64_t>(value.bits))
                    : static_cast<double>(value.bits);
            return scalar(doubleToBits(floatRound(to_key.bit_width, number)));
        }
        const bool from_pointer = from_key.tag == TypeTag::Pointer ||
                                  from_key.tag == TypeTag::Reference;
        const bool to_pointer =
            to_key.tag == TypeTag::Pointer || to_key.tag == TypeTag::Reference;
        if (from_pointer && to_pointer) {
            if (value.kind == CtVal::Kind::Ptr &&
                tag(from_key.element) == TypeTag::Array &&
                tag(to_key.element) == TypeTag::Slice) {
                value.kind = CtVal::Kind::Slice;
                value.start = 0;
                value.len = key(from_key.element).length;
            }
            return value;
        }
        if (from_key.tag == TypeTag::String && to_pointer) {
            fail("the address of a string cannot be used at compile time");
        }
        fail("this conversion cannot be done at compile time");
    }

    CtVal evalRvalue(const Frame& frame, const air::Rvalue& rvalue) {
        const air::Body& body = *frame.body;
        switch (rvalue.kind) {
            case RvalueKind::Use:
                return operand(frame, Operand{rvalue.a});
            case RvalueKind::Ref:
            case RvalueKind::RawRef: {
                const Loc loc = resolve(frame, rvalue.a);
                CtVal value;
                value.kind = loc.window ? CtVal::Kind::Slice : CtVal::Kind::Ptr;
                value.alloc = loc.alloc;
                value.gen = loc.gen;
                value.path = loc.path;
                value.start = loc.start;
                value.len = loc.len;
                return value;
            }
            case RvalueKind::Unary:
                return unary(frame, rvalue);
            case RvalueKind::Binary:
                return binary(frame, rvalue);
            case RvalueKind::Cast:
                return cast(frame, rvalue);
            case RvalueKind::Len: {
                const Loc loc = resolve(frame, rvalue.a);
                if (loc.window) {
                    return scalar(loc.len);
                }
                if (tag(loc.type) == TypeTag::Array) {
                    return scalar(key(loc.type).length);
                }
                if (tag(loc.type) == TypeTag::String) {
                    const CtVal* text = slot(loc, false);
                    if (text->kind != CtVal::Kind::Str) {
                        fail("use of an uninitialized value");
                    }
                    return scalar(m_pool.string(text->str).size());
                }
                fail("malformed length");
            }
            case RvalueKind::Aggregate: {
                CtVal value;
                value.kind = CtVal::Kind::Agg;
                value.items.reserve(rvalue.c);
                for (std::uint32_t at = 0; at < rvalue.c; ++at) {
                    value.items.push_back(
                        operand(frame, body.operands[rvalue.a + at]));
                }
                return value;
            }
            case RvalueKind::Slice: {
                const Loc loc = resolve(frame, rvalue.a);
                std::uint64_t base_start = 0;
                std::uint64_t base_len = 0;
                if (loc.window) {
                    base_start = loc.start;
                    base_len = loc.len;
                } else if (tag(loc.type) == TypeTag::Array) {
                    base_len = key(loc.type).length;
                } else {
                    fail("malformed slice");
                }
                const std::uint64_t low =
                    scalarOf(operand(frame, Operand{rvalue.b}));
                const std::uint64_t high =
                    scalarOf(operand(frame, Operand{rvalue.c}));
                if (low > high || high > base_len) {
                    fail("slice bounds " + std::to_string(low) + ".." +
                         std::to_string(high) + " are out of range for a " +
                         "length of " + std::to_string(base_len));
                }
                CtVal value;
                value.kind = CtVal::Kind::Slice;
                value.alloc = loc.alloc;
                value.gen = loc.gen;
                value.path = loc.path;
                value.start = base_start + low;
                value.len = high - low;
                return value;
            }
        }
        fail("malformed code");
    }

    // ---- control
    // -----------------------------------------------------------------
    void tick(const Frame& frame, cir::Ref src) {
        m_function = frame.function;
        m_src = src;
        if (++m_steps > m_a.options.comptime_step_limit) {
            fail("evaluation exceeded the limit of " +
                 std::to_string(m_a.options.comptime_step_limit) +
                 " steps (infinite loop?)");
        }
    }

    void execute(Frame& frame, const air::Statement& statement) {
        switch (statement.kind) {
            case air::StatementKind::Assign: {
                CtVal value =
                    evalRvalue(frame, frame.body->rvalues[statement.b]);
                const Loc loc = resolve(frame, statement.a);
                if (loc.window) {
                    fail("a slice cannot be assigned");
                }
                *slot(loc, true) = std::move(value);
                break;
            }
            case air::StatementKind::StorageLive: {
                Alloc& alloc = m_allocs[frame.locals[statement.a]];
                alloc.value = CtVal{};
                ++alloc.gen;
                alloc.live = true;
                break;
            }
            case air::StatementKind::StorageDead: {
                Alloc& alloc = m_allocs[frame.locals[statement.a]];
                alloc.value = CtVal{};
                ++alloc.gen;
                alloc.live = false;
                break;
            }
        }
    }

    void call(Frame& frame, const air::Call& call) {
        std::uint32_t callee = call.callee;
        if (call.kind == air::CalleeKind::Indirect) {
            const CtVal target = operand(frame, Operand{call.callee});
            if (target.kind == CtVal::Kind::Null) {
                fail("call through a null function pointer");
            }
            if (target.kind != CtVal::Kind::Func) {
                fail("call through a value that is not a function");
            }
            callee = static_cast<std::uint32_t>(target.bits);
        }
        if (callee >= m_a.out.functions.size()) {
            fail("malformed call");
        }
        const air::Function& function = m_a.out.functions[callee];
        if (function.is_extern) {
            fail("cannot call the extern function '" + function.name +
                 "' at compile time");
        }
        Pos from = m_at;
        if (frame.function != air::c_no_id) {
            const DeclInfo& info = m_a.decls[m_a.function_decl[frame.function]];
            from =
                Pos{info.module,
                    m_a.modules[info.module].cir->decls[info.index].chunk_index,
                    m_src};
        }
        const air::Body* body = m_a.functionBody(callee, from);
        if (body == nullptr) {
            throw Failure{};
        }
        if (body->arg_count != call.args.count) {
            fail("malformed call");
        }
        std::vector<CtVal> arguments;
        arguments.reserve(call.args.count);
        for (std::uint32_t at = 0; at < call.args.count; ++at) {
            arguments.push_back(
                operand(frame, frame.body->operands[call.args.start + at]));
        }
        const air::PlaceId result_place = call.result;
        const air::BlockId return_block = call.next;
        pushFrame(*body, callee);
        Frame& next = m_frames.back();
        next.result_place = result_place;
        next.return_block = return_block;
        for (std::size_t at = 0; at < arguments.size(); ++at) {
            m_allocs[next.locals[at + 1]].value = std::move(arguments[at]);
        }
    }

    ValueId loop() {
        for (;;) {
            Frame& frame = m_frames.back();
            const air::Body& body = *frame.body;
            const air::BasicBlock& block = body.blocks[frame.block];
            for (std::uint32_t at = 0; at < block.statements.count; ++at) {
                const std::uint32_t index = block.statements.start + at;
                tick(frame, index < body.statement_src.size()
                                ? body.statement_src[index]
                                : cir::VOID_REF);
                execute(frame, body.statements[index]);
            }
            tick(frame, frame.block < body.terminator_src.size()
                            ? body.terminator_src[frame.block]
                            : cir::VOID_REF);
            const air::Terminator& end = block.terminator;
            switch (end.kind) {
                case TerminatorKind::Goto:
                    frame.block = end.a;
                    break;
                case TerminatorKind::Switch: {
                    const std::uint64_t value =
                        scalarOf(operand(frame, Operand{end.a}));
                    air::BlockId target = end.d;
                    for (std::uint32_t at = 0; at < end.c; ++at) {
                        if (body.cases[end.b + at].value == value) {
                            target = body.cases[end.b + at].target;
                            break;
                        }
                    }
                    frame.block = target;
                    break;
                }
                case TerminatorKind::Assert: {
                    const std::uint64_t condition =
                        scalarOf(operand(frame, Operand{end.a}));
                    if (condition == 0) {
                        switch (static_cast<air::AssertKind>(end.c)) {
                            case air::AssertKind::Bounds:
                                fail("index or slice bound out of range");
                            case air::AssertKind::DivisionByZero:
                                fail("division by zero");
                            case air::AssertKind::User:
                                fail("assertion failed");
                        }
                        fail("assertion failed");
                    }
                    frame.block = end.b;
                    break;
                }
                case TerminatorKind::Call:
                    call(frame, body.calls[end.a]);
                    break;
                case TerminatorKind::Unreachable:
                    fail("reached code that must never run");
                case TerminatorKind::Return: {
                    const TypeId result_type = body.locals[0].type;
                    Loc result_loc;
                    result_loc.alloc = frame.locals[0];
                    result_loc.gen = m_allocs[result_loc.alloc].gen;
                    CtVal result = std::move(m_allocs[result_loc.alloc].value);
                    if (tag(result_type) != TypeTag::Void &&
                        result.kind == CtVal::Kind::Uninit) {
                        fail("the function returned without a value");
                    }
                    const air::PlaceId result_place = frame.result_place;
                    const air::BlockId return_block = frame.return_block;
                    if (m_frames.size() == 1) {
                        const ValueId value = toValue(result, m_result_type);
                        popFrame();
                        return value;
                    }
                    popFrame();
                    Frame& caller = m_frames.back();
                    const Loc dest = resolve(caller, result_place);
                    *slot(dest, true) = std::move(result);
                    caller.block = return_block;
                    break;
                }
            }
        }
    }

    Analyzer& m_a;
    InternPool& m_pool;
    const air::Body* m_root;
    TypeId m_result_type;
    Pos m_at;
    std::vector<Alloc> m_allocs;
    std::vector<std::uint32_t> m_free;
    std::vector<Frame> m_frames;
    std::uint64_t m_steps = 0;
    std::uint32_t m_function = air::c_no_id;
    cir::Ref m_src = cir::VOID_REF;
};

}  // namespace

CtOutcome Analyzer::interpret(const air::Body& body, TypeId result_type,
                              const Pos& at) {
    Machine machine(*this, body, result_type, at);
    return machine.run();
}

void Analyzer::reportCtError(const CtError& failure, const Pos& fallback) {
    if (failure.message.empty()) {
        return;
    }
    Pos pos = fallback;
    std::string where;
    if (failure.function != air::c_no_id &&
        failure.function < function_decl.size()) {
        const DeclInfo& info = decls[function_decl[failure.function]];
        const cir::Decl& decl = modules[info.module].cir->decls[info.index];
        pos = Pos{info.module, decl.chunk_index, failure.src};
        where = " (in '" + info.qualified + "', run at compile time)";
    } else if (failure.src != cir::VOID_REF) {
        pos.ref = failure.src;
    }
    error(DiagID::err_comptime_eval, pos, failure.message + where);
}

}  // namespace cora::sema
