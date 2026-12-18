/**
 * @file Arith.h
 * @brief Declares checked arithmetic for compile-time integers and floats.
 *
 * Integer values are kept as 64-bit patterns that are canonical for their
 * type: signed values are sign-extended and unsigned values zero-extended.
 * Nothing here uses 128-bit integers, so it builds with every supported
 * compiler.
 */
#ifndef CORA_SEMA_ARITH_H
#define CORA_SEMA_ARITH_H

#include <Cora/AIR/AIR.h>

#include <cstdint>
#include <string>

namespace cora::sema {

/**
 * @brief An integer that exists only at compile time: a sign and a
 *        magnitude, in the range `[-2^63, 2^64)`.
 */
struct CInt {
    bool negative = false;        ///< True for values below zero.
    std::uint64_t magnitude = 0;  ///< Absolute value.

    /// @brief Builds a value from an unsigned number.
    [[nodiscard]] static CInt fromUnsigned(std::uint64_t value) noexcept {
        return CInt{false, value};
    }
    /// @brief Builds a value from a signed number.
    [[nodiscard]] static CInt fromSigned(std::int64_t value) noexcept {
        return value < 0 ? CInt{true, 0 - static_cast<std::uint64_t>(value)}
                         : CInt{false, static_cast<std::uint64_t>(value)};
    }
    /// @brief Returns true when the value fits in `int64_t`.
    [[nodiscard]] bool fitsSigned() const noexcept {
        return negative ? magnitude <= (std::uint64_t{1} << 63U)
                        : magnitude <= (std::uint64_t{1} << 63U) - 1U;
    }
    /// @brief Returns the value as `int64_t`; valid when `fitsSigned()`.
    [[nodiscard]] std::int64_t asSigned() const noexcept {
        return negative ? static_cast<std::int64_t>(0 - magnitude)
                        : static_cast<std::int64_t>(magnitude);
    }
    /// @brief Returns true for zero.
    [[nodiscard]] bool isZero() const noexcept { return magnitude == 0; }
    /// @brief Compares with `other`: -1, 0, or 1.
    [[nodiscard]] int compare(const CInt& other) const noexcept;
    /// @brief Returns the decimal spelling.
    [[nodiscard]] std::string str() const;
};

/// @brief Outcome of a checked operation.
enum class ArithStatus : std::uint8_t {
    Ok,        ///< The result is valid.
    Overflow,  ///< The result does not fit.
    DivZero,   ///< Division or remainder by zero.
    Invalid,   ///< The operands are not valid for the operator.
};

/// @brief Width and signedness of a machine integer type.
struct IntType {
    unsigned width = 32;    ///< Bits, at most 64.
    bool is_signed = true;  ///< True for signed types.
};

/**
 * @brief Applies an arithmetic, bitwise, or shift operator to two
 *        compile-time integers.
 *
 * @param[in] op Operator other than a comparison.
 * @param[in] lhs Left operand.
 * @param[in] rhs Right operand.
 * @param[out] out Result on `Ok`.
 * @return Status.
 */
[[nodiscard]] ArithStatus cintBinary(air::BinaryOp op, const CInt& lhs,
                                     const CInt& rhs, CInt& out);

/**
 * @brief Applies a unary operator to a compile-time integer.
 *
 * @param[in] op Operator.
 * @param[in] value Operand.
 * @param[out] out Result on `Ok`.
 * @return Status.
 */
[[nodiscard]] ArithStatus cintUnary(air::UnaryOp op, const CInt& value,
                                    CInt& out);

/// @brief Returns true when `value` is representable in `type`.
[[nodiscard]] bool intFits(IntType type, const CInt& value) noexcept;

/// @brief Returns the canonical 64-bit pattern of an in-range value.
[[nodiscard]] std::uint64_t intEncode(IntType type, const CInt& value) noexcept;

/// @brief Decodes a canonical pattern into a compile-time integer.
[[nodiscard]] CInt intDecode(IntType type, std::uint64_t bits) noexcept;

/// @brief Wraps any pattern into the range of `type` (as a cast would).
[[nodiscard]] std::uint64_t intWrap(IntType type, std::uint64_t bits) noexcept;

/**
 * @brief Applies a binary operator to two canonical integers of one type.
 *
 * Comparisons are not handled here; see `intCompare`.
 *
 * @param[in] op Operator.
 * @param[in] type Operand type.
 * @param[in] lhs Left operand.
 * @param[in] rhs Right operand.
 * @param[out] out Result on `Ok`.
 * @return Status; `Overflow` when the result does not fit.
 */
[[nodiscard]] ArithStatus intBinary(air::BinaryOp op, IntType type,
                                    std::uint64_t lhs, std::uint64_t rhs,
                                    std::uint64_t& out);

/// @brief Applies a unary operator to a canonical integer.
[[nodiscard]] ArithStatus intUnary(air::UnaryOp op, IntType type,
                                   std::uint64_t value, std::uint64_t& out);

/// @brief Evaluates a comparison of two canonical integers.
[[nodiscard]] bool intCompare(air::BinaryOp op, IntType type, std::uint64_t lhs,
                              std::uint64_t rhs) noexcept;

/// @brief Evaluates a floating-point operator; `f32` results are rounded.
[[nodiscard]] ArithStatus floatBinary(air::BinaryOp op, unsigned width,
                                      double lhs, double rhs, double& out);

/// @brief Evaluates a floating-point comparison.
[[nodiscard]] bool floatCompare(air::BinaryOp op, double lhs,
                                double rhs) noexcept;

/// @brief Rounds `value` to the precision of a float of `width` bits.
[[nodiscard]] double floatRound(unsigned width, double value) noexcept;

}  // namespace cora::sema

#endif  // CORA_SEMA_ARITH_H
