/**
 * @file Arith.cpp
 * @brief Implements checked compile-time arithmetic.
 */
#include "Arith.h"

#include <cstdint>
#include <limits>

namespace cora::sema {
namespace {

using air::BinaryOp;
using air::UnaryOp;

constexpr std::uint64_t c_two63 = std::uint64_t{1} << 63U;

/// @brief Returns the largest unsigned value of `width` bits.
[[nodiscard]] std::uint64_t maxUnsigned(unsigned width) noexcept {
    return width >= 64 ? std::numeric_limits<std::uint64_t>::max()
                       : (std::uint64_t{1} << width) - 1U;
}

/// @brief Returns true when `value` fits a signed type of `width` bits.
[[nodiscard]] bool fitsSignedWidth(unsigned width,
                                   std::int64_t value) noexcept {
    if (width >= 64) {
        return true;
    }
    const std::int64_t limit = std::int64_t{1} << (width - 1U);
    return value >= -limit && value < limit;
}

[[nodiscard]] bool addOverflows(std::int64_t a, std::int64_t b) noexcept {
    return (b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) ||
           (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b);
}

[[nodiscard]] bool subOverflows(std::int64_t a, std::int64_t b) noexcept {
    return (b < 0 && a > std::numeric_limits<std::int64_t>::max() + b) ||
           (b > 0 && a < std::numeric_limits<std::int64_t>::min() + b);
}

[[nodiscard]] bool mulOverflows(std::int64_t a, std::int64_t b) noexcept {
    constexpr std::int64_t c_max = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t c_min = std::numeric_limits<std::int64_t>::min();
    if (a == 0 || b == 0) {
        return false;
    }
    if ((a == -1 && b == c_min) || (b == -1 && a == c_min)) {
        return true;
    }
    if (a > 0) {
        return b > 0 ? a > c_max / b : b < c_min / a;
    }
    return b > 0 ? a < c_min / b : b < c_max / a;
}

}  // namespace

int CInt::compare(const CInt& other) const noexcept {
    if (isZero() && other.isZero()) {
        return 0;
    }
    if (negative != other.negative) {
        return negative ? -1 : 1;
    }
    if (magnitude == other.magnitude) {
        return 0;
    }
    const bool less = magnitude < other.magnitude;
    return (less != negative) ? -1 : 1;
}

std::string CInt::str() const {
    return (negative && magnitude != 0 ? "-" : "") + std::to_string(magnitude);
}

namespace {

/// @brief Normalizes the sign of zero and checks the supported range.
[[nodiscard]] ArithStatus finish(CInt value, CInt& out) noexcept {
    if (value.magnitude == 0) {
        value.negative = false;
    }
    if (value.negative && value.magnitude > c_two63) {
        return ArithStatus::Overflow;
    }
    out = value;
    return ArithStatus::Ok;
}

/// @brief Adds two signed magnitudes.
[[nodiscard]] ArithStatus cintAdd(const CInt& a, const CInt& b, CInt& out) {
    if (a.negative == b.negative) {
        const std::uint64_t sum = a.magnitude + b.magnitude;
        if (sum < a.magnitude) {
            return ArithStatus::Overflow;
        }
        return finish(CInt{a.negative, sum}, out);
    }
    if (a.magnitude >= b.magnitude) {
        return finish(CInt{a.negative, a.magnitude - b.magnitude}, out);
    }
    return finish(CInt{b.negative, b.magnitude - a.magnitude}, out);
}

}  // namespace

ArithStatus cintBinary(BinaryOp op, const CInt& lhs, const CInt& rhs,
                       CInt& out) {
    switch (op) {
        case BinaryOp::Add:
            return cintAdd(lhs, rhs, out);
        case BinaryOp::Sub:
            return cintAdd(lhs, CInt{!rhs.negative, rhs.magnitude}, out);
        case BinaryOp::Mul: {
            if (lhs.isZero() || rhs.isZero()) {
                out = CInt{};
                return ArithStatus::Ok;
            }
            if (lhs.magnitude >
                std::numeric_limits<std::uint64_t>::max() / rhs.magnitude) {
                return ArithStatus::Overflow;
            }
            return finish(CInt{lhs.negative != rhs.negative,
                               lhs.magnitude * rhs.magnitude},
                          out);
        }
        case BinaryOp::Div:
        case BinaryOp::Rem: {
            if (rhs.isZero()) {
                return ArithStatus::DivZero;
            }
            if (op == BinaryOp::Div) {
                return finish(CInt{lhs.negative != rhs.negative,
                                   lhs.magnitude / rhs.magnitude},
                              out);
            }
            return finish(CInt{lhs.negative, lhs.magnitude % rhs.magnitude},
                          out);
        }
        case BinaryOp::Shl:
        case BinaryOp::Shr: {
            if (rhs.negative && !rhs.isZero()) {
                return ArithStatus::Invalid;
            }
            if (rhs.magnitude >= 64) {
                if (op == BinaryOp::Shl && !lhs.isZero()) {
                    return ArithStatus::Overflow;
                }
                if (op == BinaryOp::Shr) {
                    out =
                        lhs.negative && !lhs.isZero() ? CInt{true, 1} : CInt{};
                    return ArithStatus::Ok;
                }
                out = CInt{};
                return ArithStatus::Ok;
            }
            const auto shift = static_cast<unsigned>(rhs.magnitude);
            if (op == BinaryOp::Shl) {
                if (lhs.magnitude >
                    (std::numeric_limits<std::uint64_t>::max() >> shift)) {
                    return ArithStatus::Overflow;
                }
                return finish(CInt{lhs.negative, lhs.magnitude << shift}, out);
            }
            if (lhs.negative) {
                // Arithmetic shift rounds toward negative infinity.
                const std::uint64_t quotient = lhs.magnitude >> shift;
                const bool lost = (quotient << shift) != lhs.magnitude;
                return finish(CInt{true, quotient + (lost ? 1U : 0U)}, out);
            }
            return finish(CInt{false, lhs.magnitude >> shift}, out);
        }
        case BinaryOp::And:
        case BinaryOp::Or:
        case BinaryOp::Xor: {
            std::uint64_t a = 0;
            std::uint64_t b = 0;
            bool signed_result = false;
            if (lhs.fitsSigned() && rhs.fitsSigned() &&
                (lhs.negative || rhs.negative)) {
                a = static_cast<std::uint64_t>(lhs.asSigned());
                b = static_cast<std::uint64_t>(rhs.asSigned());
                signed_result = true;
            } else if (!lhs.negative && !rhs.negative) {
                a = lhs.magnitude;
                b = rhs.magnitude;
            } else {
                return ArithStatus::Invalid;
            }
            const std::uint64_t bits = op == BinaryOp::And  ? (a & b)
                                       : op == BinaryOp::Or ? (a | b)
                                                            : (a ^ b);
            out = signed_result
                      ? CInt::fromSigned(static_cast<std::int64_t>(bits))
                      : CInt::fromUnsigned(bits);
            return ArithStatus::Ok;
        }
        default:
            return ArithStatus::Invalid;
    }
}

ArithStatus cintUnary(UnaryOp op, const CInt& value, CInt& out) {
    switch (op) {
        case UnaryOp::Neg:
            return finish(CInt{!value.negative, value.magnitude}, out);
        case UnaryOp::BitNot:
            // ~x == -x - 1
            return cintAdd(CInt{!value.negative, value.magnitude},
                           CInt{true, 1}, out);
        case UnaryOp::Not:
            return ArithStatus::Invalid;
    }
    return ArithStatus::Invalid;
}

bool intFits(IntType type, const CInt& value) noexcept {
    if (type.is_signed) {
        return value.fitsSigned() &&
               fitsSignedWidth(type.width, value.asSigned());
    }
    return !(value.negative && !value.isZero()) &&
           value.magnitude <= maxUnsigned(type.width);
}

std::uint64_t intEncode(IntType type, const CInt& value) noexcept {
    return type.is_signed ? static_cast<std::uint64_t>(value.asSigned())
                          : value.magnitude;
}

CInt intDecode(IntType type, std::uint64_t bits) noexcept {
    return type.is_signed ? CInt::fromSigned(static_cast<std::int64_t>(bits))
                          : CInt::fromUnsigned(bits);
}

std::uint64_t intWrap(IntType type, std::uint64_t bits) noexcept {
    if (type.width >= 64) {
        return bits;
    }
    const std::uint64_t masked = bits & maxUnsigned(type.width);
    if (type.is_signed && (masked >> (type.width - 1U)) != 0) {
        return masked | ~maxUnsigned(type.width);
    }
    return masked;
}

ArithStatus intBinary(BinaryOp op, IntType type, std::uint64_t lhs,
                      std::uint64_t rhs, std::uint64_t& out) {
    if (op == BinaryOp::And || op == BinaryOp::Or || op == BinaryOp::Xor) {
        out = op == BinaryOp::And  ? (lhs & rhs)
              : op == BinaryOp::Or ? (lhs | rhs)
                                   : (lhs ^ rhs);
        return ArithStatus::Ok;
    }
    if (op == BinaryOp::Shl || op == BinaryOp::Shr) {
        const bool negative_amount =
            type.is_signed && static_cast<std::int64_t>(rhs) < 0;
        if (negative_amount || rhs >= type.width) {
            return ArithStatus::Overflow;
        }
        if (op == BinaryOp::Shl) {
            out = intWrap(type, lhs << rhs);
        } else if (type.is_signed) {
            out = static_cast<std::uint64_t>(static_cast<std::int64_t>(lhs) >>
                                             rhs);
        } else {
            out = lhs >> rhs;
        }
        return ArithStatus::Ok;
    }

    if (type.is_signed) {
        const auto a = static_cast<std::int64_t>(lhs);
        const auto b = static_cast<std::int64_t>(rhs);
        std::int64_t result = 0;
        switch (op) {
            case BinaryOp::Add:
                if (addOverflows(a, b)) {
                    return ArithStatus::Overflow;
                }
                result = a + b;
                break;
            case BinaryOp::Sub:
                if (subOverflows(a, b)) {
                    return ArithStatus::Overflow;
                }
                result = a - b;
                break;
            case BinaryOp::Mul:
                if (mulOverflows(a, b)) {
                    return ArithStatus::Overflow;
                }
                result = a * b;
                break;
            case BinaryOp::Div:
            case BinaryOp::Rem:
                if (b == 0) {
                    return ArithStatus::DivZero;
                }
                if (a == std::numeric_limits<std::int64_t>::min() && b == -1) {
                    return ArithStatus::Overflow;
                }
                result = op == BinaryOp::Div ? a / b : a % b;
                break;
            default:
                return ArithStatus::Invalid;
        }
        if (!fitsSignedWidth(type.width, result)) {
            return ArithStatus::Overflow;
        }
        out = static_cast<std::uint64_t>(result);
        return ArithStatus::Ok;
    }

    std::uint64_t result = 0;
    switch (op) {
        case BinaryOp::Add:
            if (lhs > std::numeric_limits<std::uint64_t>::max() - rhs) {
                return ArithStatus::Overflow;
            }
            result = lhs + rhs;
            break;
        case BinaryOp::Sub:
            if (lhs < rhs) {
                return ArithStatus::Overflow;
            }
            result = lhs - rhs;
            break;
        case BinaryOp::Mul:
            if (rhs != 0 &&
                lhs > std::numeric_limits<std::uint64_t>::max() / rhs) {
                return ArithStatus::Overflow;
            }
            result = lhs * rhs;
            break;
        case BinaryOp::Div:
        case BinaryOp::Rem:
            if (rhs == 0) {
                return ArithStatus::DivZero;
            }
            result = op == BinaryOp::Div ? lhs / rhs : lhs % rhs;
            break;
        default:
            return ArithStatus::Invalid;
    }
    if (result > maxUnsigned(type.width)) {
        return ArithStatus::Overflow;
    }
    out = result;
    return ArithStatus::Ok;
}

ArithStatus intUnary(UnaryOp op, IntType type, std::uint64_t value,
                     std::uint64_t& out) {
    switch (op) {
        case UnaryOp::Neg: {
            if (!type.is_signed) {
                return ArithStatus::Invalid;
            }
            const auto signed_value = static_cast<std::int64_t>(value);
            if (signed_value == std::numeric_limits<std::int64_t>::min() ||
                !fitsSignedWidth(type.width, -signed_value)) {
                return ArithStatus::Overflow;
            }
            out = static_cast<std::uint64_t>(-signed_value);
            return ArithStatus::Ok;
        }
        case UnaryOp::BitNot:
            out = intWrap(type, ~value);
            return ArithStatus::Ok;
        case UnaryOp::Not:
            return ArithStatus::Invalid;
    }
    return ArithStatus::Invalid;
}

bool intCompare(BinaryOp op, IntType type, std::uint64_t lhs,
                std::uint64_t rhs) noexcept {
    int order = 0;
    if (type.is_signed) {
        const auto a = static_cast<std::int64_t>(lhs);
        const auto b = static_cast<std::int64_t>(rhs);
        order = a < b ? -1 : (a > b ? 1 : 0);
    } else {
        order = lhs < rhs ? -1 : (lhs > rhs ? 1 : 0);
    }
    switch (op) {
        case BinaryOp::Eq:
            return order == 0;
        case BinaryOp::Ne:
            return order != 0;
        case BinaryOp::Lt:
            return order < 0;
        case BinaryOp::Le:
            return order <= 0;
        case BinaryOp::Gt:
            return order > 0;
        case BinaryOp::Ge:
            return order >= 0;
        default:
            return false;
    }
}

double floatRound(unsigned width, double value) noexcept {
    return width == 32 ? static_cast<double>(static_cast<float>(value)) : value;
}

ArithStatus floatBinary(BinaryOp op, unsigned width, double lhs, double rhs,
                        double& out) {
    switch (op) {
        case BinaryOp::Add:
            out = lhs + rhs;
            break;
        case BinaryOp::Sub:
            out = lhs - rhs;
            break;
        case BinaryOp::Mul:
            out = lhs * rhs;
            break;
        case BinaryOp::Div:
            out = lhs / rhs;
            break;
        default:
            return ArithStatus::Invalid;
    }
    out = floatRound(width, out);
    return ArithStatus::Ok;
}

bool floatCompare(BinaryOp op, double lhs, double rhs) noexcept {
    switch (op) {
        case BinaryOp::Eq:
            return lhs == rhs;
        case BinaryOp::Ne:
            return lhs != rhs;
        case BinaryOp::Lt:
            return lhs < rhs;
        case BinaryOp::Le:
            return lhs <= rhs;
        case BinaryOp::Gt:
            return lhs > rhs;
        case BinaryOp::Ge:
            return lhs >= rhs;
        default:
            return false;
    }
}

}  // namespace cora::sema
