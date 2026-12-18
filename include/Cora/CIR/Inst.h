/**
 * @file Inst.h
 * @brief Defines the packed CIR instruction operands, opcodes, and reserved
 *        references.
 *
 * A CIR instruction is stored as three parallel columns: a one-byte `Op`,
 * an eight-byte `InstData` payload, and a four-byte source offset. Keeping
 * the columns separate preserves the 13-byte per-instruction budget from the
 * design of record.
 */
#ifndef CORA_CIR_INST_H
#define CORA_CIR_INST_H

#include <cstdint>
#include <string_view>

namespace cora::cir {

using Ref = std::uint32_t;        ///< Chunk-local instruction reference.
using StringRef = std::uint32_t;  ///< Offset into a chunk string pool.

/// @brief String reference for the empty string (stored implicitly).
inline constexpr StringRef NO_STRING = 0xFFFFFFFFu;

inline constexpr Ref VOID_REF = 0xFFFFFFFFu;      ///< No value.
inline constexpr Ref TRUE_REF = 0xFFFFFFFEu;      ///< Boolean true.
inline constexpr Ref FALSE_REF = 0xFFFFFFFDu;     ///< Boolean false.
inline constexpr Ref ZERO_REF = 0xFFFFFFFCu;      ///< Integer zero.
inline constexpr Ref ONE_REF = 0xFFFFFFFBu;       ///< Integer one.
inline constexpr Ref RESERVED_MIN = 0xFFFFFFFBu;  ///< First reserved ref.

/**
 * @brief Returns true when `ref` names a reserved pseudo-value.
 *
 * @param[in] ref Reference to classify.
 * @return True for `VOID_REF`, booleans, zero, and one.
 */
[[nodiscard]] inline constexpr bool isReserved(Ref ref) noexcept {
    return ref >= RESERVED_MIN;
}

/**
 * @brief Returns true when `ref` names an instruction in its chunk.
 *
 * @param[in] ref Reference to classify.
 * @return True for chunk-local instruction references.
 */
[[nodiscard]] inline constexpr bool isInstruction(Ref ref) noexcept {
    return ref < RESERVED_MIN;
}

/**
 * @brief Eight-byte instruction payload.
 *
 * The interpretation is fixed by the instruction's `Op`; see the encoding
 * table in `DESIGN.md` §5.2.
 */
struct InstData {
    std::uint32_t a = 0;  ///< First operand or string offset.
    std::uint32_t b = 0;  ///< Second operand or length.
};

static_assert(sizeof(InstData) == 8, "InstData must be eight bytes");
static_assert(alignof(InstData) == 4, "InstData must be four-byte aligned");

/**
 * @brief CIR opcode.
 *
 * The enum values are part of the serialized format. New opcodes must be
 * appended before `Count`; existing values never change.
 */
enum class Op : std::uint8_t {
    Invalid = 0,
    // literals
    IntLiteral,
    FloatLiteral,
    StringLiteral,
    BoolLiteral,
    NullLiteral,
    // locals
    Alloca,
    Load,
    Store,
    // arithmetic / logic
    Add,
    Sub,
    Mul,
    Div,
    Mod,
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
    Not,
    Neg,
    // control flow
    Block,
    Loop,
    CondBr,
    Br,
    Ret,
    RunDefer,
    // calls
    Call,
    IntrinsicCall,
    // aggregates
    StructInit,
    FieldAccess,
    Index,
    TupleInit,
    // types (symbolic)
    TypeName,
    PtrType,
    RefType,
    ArrayType,
    FnType,
    // declarations
    Function,
    Param,
    DeclRef,
    // Structured loop exits. DESIGN §6.2 lowers `break`/`continue` to these
    // terminators after running deferred frames.
    Break,
    Continue,

    // Extensions used by Sema and the current front end. New opcodes are
    // appended here so existing serialized values remain stable.
    Comptime,
    Unsupported,
    ConstPtrType,
    RefMutType,
    BoolAnd,
    BoolOr,
    CharLiteral,
    Typed,
    ForIn,
    IncDec,
    AddrOf,
    AddrOfMut,
    Slice,
    StructType,
    BitNot,

    Count
};

/// @brief `Alloca` flag: the binding is immutable.
inline constexpr std::uint32_t ALLOCA_CONST = 1U << 0U;
/// @brief `Alloca` flag: the binding may be written.
inline constexpr std::uint32_t ALLOCA_MUTABLE = 1U << 1U;
/// @brief `IncDec` flag: the expression yields the value before the change.
inline constexpr std::uint32_t INCDEC_POSTFIX = 1U << 0U;
/// @brief `IncDec` flag: decrement instead of increment.
inline constexpr std::uint32_t INCDEC_DECREMENT = 1U << 1U;

/**
 * @brief Returns the stable spelling of `op`.
 *
 * @param[in] op Opcode.
 * @return Static opcode name.
 */
[[nodiscard]] std::string_view opName(Op op) noexcept;

/**
 * @brief Returns true when `op` terminates a structured block.
 *
 * @param[in] op Opcode.
 * @return True for `Br`, `Ret`, `Break`, and `Continue`.
 */
[[nodiscard]] bool isTerminator(Op op) noexcept;

}  // namespace cora::cir

#endif  // CORA_CIR_INST_H
