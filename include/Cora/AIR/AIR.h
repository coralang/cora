/**
 * @file AIR.h
 * @brief Declares the typed, analyzed intermediate representation.
 *
 * AIR is a control-flow graph over typed locals. Every value has a concrete
 * type, every read says whether it copies or moves, every borrow is an
 * explicit rvalue, and the end of every local's storage is written out. There
 * is no `if`, `loop`, `defer`, `&&`, or `||`: only basic blocks and
 * terminators. That is what a borrow checker, an interpreter, or a code
 * generator needs.
 *
 * Sema produces AIR and does not check ownership or borrows.
 */
#ifndef CORA_AIR_AIR_H
#define CORA_AIR_AIR_H

#include <Cora/CIR/Inst.h>
#include <Cora/Support/InternPool.h>

#include <cstdint>
#include <string>
#include <vector>

namespace cora::air {

using support::SymbolId;  ///< Interned name.
using support::TypeId;    ///< Canonical type.
using support::ValueId;   ///< Canonical compile-time value.

using LocalId = std::uint32_t;   ///< Index into `Body::locals`.
using BlockId = std::uint32_t;   ///< Index into `Body::blocks`; 0 is entry.
using PlaceId = std::uint32_t;   ///< Index into `Body::places`.
using RvalueId = std::uint32_t;  ///< Index into `Body::rvalues`.

/// @brief Sentinel for "no local, block, or place".
inline constexpr std::uint32_t c_no_id = 0xFFFFFFFFU;

/**
 * @brief A contiguous run in one of a body's side arrays.
 */
struct Range {
    std::uint32_t start = 0;  ///< First element.
    std::uint32_t count = 0;  ///< Number of elements.
};

// -----------------------------------------------------------------------
// Locals, places, operands
// -----------------------------------------------------------------------
/**
 * @brief Role of a local.
 */
enum class LocalKind : std::uint8_t {
    Result,  ///< Local 0, the return slot.
    Arg,     ///< Parameter; locals `1..arg_count`.
    User,    ///< Binding written in the source.
    Temp,    ///< Compiler temporary.
};

/**
 * @brief One typed storage slot.
 */
struct Local {
    TypeId type = 0;                   ///< Concrete type.
    SymbolId name = 0;                 ///< Source name; 0 for temporaries.
    LocalKind kind = LocalKind::Temp;  ///< Role.
    bool is_mutable = false;  ///< May be assigned after initialization.
};

/**
 * @brief One step of a place path.
 */
enum class ProjectionKind : std::uint8_t {
    Deref,  ///< Follow a reference or pointer.
    Field,  ///< `arg` is the field number.
    Index,  ///< `arg` is the `usize` local holding the index.
};

/**
 * @brief One projection and the type it yields.
 */
struct Projection {
    ProjectionKind kind = ProjectionKind::Deref;  ///< Step kind.
    std::uint32_t arg = 0;  ///< Field number or index local.
    TypeId type = 0;        ///< Type after this step.
};

/**
 * @brief A memory location: a local followed by a path, as in
 *        `(*self).items[i]`.
 */
struct Place {
    LocalId local = 0;  ///< Base local.
    Range path;         ///< Run in `Body::projections`.
    TypeId type = 0;    ///< Type of the whole place.
};

/**
 * @brief How an operand reads its source.
 */
enum class OperandKind : std::uint32_t {
    Copy,   ///< Duplicate the value in a place.
    Move,   ///< Take the value out of a place.
    Const,  ///< Use a constant.
};

/**
 * @brief Packed operand: a 2-bit kind and a 30-bit place or constant index.
 */
struct Operand {
    std::uint32_t bits = 0;  ///< Packed representation.

    /// @brief Packs a kind and an index.
    [[nodiscard]] static Operand make(OperandKind kind,
                                      std::uint32_t id) noexcept {
        return Operand{(static_cast<std::uint32_t>(kind) << 30U) |
                       (id & 0x3FFFFFFFU)};
    }
    /// @brief Returns the operand kind.
    [[nodiscard]] OperandKind kind() const noexcept {
        return static_cast<OperandKind>(bits >> 30U);
    }
    /// @brief Returns the place or constant index.
    [[nodiscard]] std::uint32_t id() const noexcept {
        return bits & 0x3FFFFFFFU;
    }
};

/**
 * @brief A typed compile-time value used by an operand.
 */
struct Constant {
    TypeId type = 0;    ///< Concrete type.
    ValueId value = 0;  ///< Value in the intern pool.
};

// -----------------------------------------------------------------------
// Rvalues, statements, terminators
// -----------------------------------------------------------------------
/**
 * @brief Strength of a borrow.
 */
enum class BorrowKind : std::uint8_t {
    Shared,       ///< `&place`.
    Mut,          ///< `&mut place`.
    MutTwoPhase,  ///< Method receiver: shared until the call happens.
};

/**
 * @brief Unary operators.
 */
enum class UnaryOp : std::uint8_t {
    Neg,     ///< Arithmetic negation.
    Not,     ///< Boolean negation.
    BitNot,  ///< Bitwise complement.
};

/**
 * @brief Binary operators. Both operands have the same type, except that the
 *        right side of a shift is any integer.
 */
enum class BinaryOp : std::uint8_t {
    Add,
    Sub,
    Mul,
    Div,
    Rem,
    And,
    Or,
    Xor,
    Shl,
    Shr,
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
};

/**
 * @brief Right-hand side of an assignment.
 */
enum class RvalueKind : std::uint8_t {
    Use,        ///< a = operand.
    Ref,        ///< a = place, op = `BorrowKind`: creates a loan.
    RawRef,     ///< a = place; a raw pointer, with no loan.
    Unary,      ///< a = operand, op = `UnaryOp`.
    Binary,     ///< a, b = operands, op = `BinaryOp`.
    Cast,       ///< a = operand, b = target `TypeId`.
    Len,        ///< a = array or slice place.
    Aggregate,  ///< a = first operand, c = count, b = `TypeId`.
    Slice,      ///< a = place, b = start, c = end operand, op = `BorrowKind`.
};

/**
 * @brief Encoded rvalue; see `RvalueKind` for the meaning of each word.
 */
struct Rvalue {
    RvalueKind kind = RvalueKind::Use;  ///< Operation.
    std::uint8_t op = 0;                ///< Operator or borrow kind.
    std::uint32_t a = 0;                ///< First payload word.
    std::uint32_t b = 0;                ///< Second payload word.
    std::uint32_t c = 0;                ///< Third payload word.
};

/**
 * @brief Statement kinds.
 */
enum class StatementKind : std::uint8_t {
    Assign,       ///< a = place, b = rvalue.
    StorageLive,  ///< a = local.
    StorageDead,  ///< a = local; loans of it must have ended.
};

/**
 * @brief One non-branching step.
 */
struct Statement {
    StatementKind kind = StatementKind::Assign;  ///< Statement kind.
    std::uint32_t a = 0;                         ///< Place or local.
    std::uint32_t b = 0;                         ///< Rvalue.
};

/**
 * @brief Terminator kinds.
 */
enum class TerminatorKind : std::uint8_t {
    Goto,    ///< a = target.
    Switch,  ///< a = operand, b = first case, c = count, d = default.
    Call,    ///< a = index into `Body::calls`.
    Assert,  ///< a = condition, b = target, c = `AssertKind`; panics if false.
    Return,  ///< The result is in local 0.
    Unreachable,  ///< Control never gets here.
};

/**
 * @brief Why an `Assert` panics.
 */
enum class AssertKind : std::uint32_t {
    Bounds,          ///< Index or slice bound out of range.
    DivisionByZero,  ///< Integer division or remainder by zero.
    User,            ///< `assert(condition)` in the source.
};

/**
 * @brief The single exit of a basic block.
 */
struct Terminator {
    TerminatorKind kind = TerminatorKind::Unreachable;  ///< Kind.
    std::uint32_t a = 0;  ///< See `TerminatorKind`.
    std::uint32_t b = 0;  ///< See `TerminatorKind`.
    std::uint32_t c = 0;  ///< See `TerminatorKind`.
    std::uint32_t d = 0;  ///< Default target of a `Switch`.
};

/**
 * @brief How a call finds its function.
 */
enum class CalleeKind : std::uint8_t {
    Direct,    ///< `callee` indexes `Module::functions`.
    Indirect,  ///< `callee` is the bits of an `Operand`.
};

/**
 * @brief Arguments and destination of a `Call` terminator.
 */
struct Call {
    CalleeKind kind = CalleeKind::Direct;  ///< Callee form.
    std::uint32_t callee = 0;              ///< Function index or operand.
    Range args;                            ///< Run in `Body::operands`.
    PlaceId result = 0;                    ///< Destination of the return value.
    BlockId next = 0;                      ///< Block to continue in.
};

/**
 * @brief One non-default arm of a `Switch`.
 */
struct SwitchCase {
    std::uint64_t value = 0;  ///< Matched scalar bits.
    BlockId target = 0;       ///< Destination block.
};

/**
 * @brief Straight-line statements followed by one terminator.
 */
struct BasicBlock {
    Range statements;       ///< Run in `Body::statements`.
    Terminator terminator;  ///< Exit.
};

// -----------------------------------------------------------------------
// Bodies and modules
// -----------------------------------------------------------------------
/**
 * @brief The control-flow graph of one function.
 *
 * The `*_src` arrays hold the CIR instruction each entry came from, in the
 * declaration's chunk, so positions are looked up in the current CIR.
 */
struct Body {
    std::uint32_t arg_count = 0;     ///< Locals `1..arg_count` are parameters.
    std::vector<Local> locals;       ///< Local 0 is the result.
    std::vector<BasicBlock> blocks;  ///< Block 0 is the entry.
    std::vector<Statement> statements;     ///< Block statements.
    std::vector<Place> places;             ///< Places.
    std::vector<Projection> projections;   ///< Place paths.
    std::vector<Rvalue> rvalues;           ///< Assignment sources.
    std::vector<Operand> operands;         ///< Call and aggregate inputs.
    std::vector<Constant> constants;       ///< Constant operands.
    std::vector<Call> calls;               ///< Call payloads.
    std::vector<SwitchCase> cases;         ///< Switch arms.
    std::vector<cir::Ref> statement_src;   ///< One per statement.
    std::vector<cir::Ref> terminator_src;  ///< One per block.
    std::vector<cir::Ref> local_src;       ///< One per local.
};

/**
 * @brief One function of the analyzed program.
 */
struct Function {
    std::string name;          ///< Qualified source name.
    TypeId type = 0;           ///< Function type.
    bool is_extern = false;    ///< Declared `extern`; has no body.
    bool is_export = false;    ///< Declared `pub`.
    std::uint32_t module = 0;  ///< Index of the source module.
    std::uint32_t decl = 0;    ///< Declaration index in that module's CIR.
    Body body;                 ///< Empty when `is_extern`.
};

/**
 * @brief One global variable or constant with its initial value.
 */
struct Global {
    std::string name;          ///< Qualified source name.
    TypeId type = 0;           ///< Concrete type.
    ValueId init = 0;          ///< Value computed at compile time.
    bool is_mutable = false;   ///< False for `const` and `let`.
    bool is_export = false;    ///< Declared `pub`.
    std::uint32_t module = 0;  ///< Index of the source module.
    std::uint32_t decl = 0;    ///< Declaration index in that module's CIR.
};

/**
 * @brief A whole analyzed program. Types and values live in the
 *        `InternPool` that was given to Sema.
 */
struct Module {
    std::vector<Function> functions;  ///< `CalleeKind::Direct` indexes this.
    std::vector<Global> globals;      ///< `ValueTag::Global` indexes this.
};

}  // namespace cora::air

#endif  // CORA_AIR_AIR_H
