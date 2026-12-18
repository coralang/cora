/**
 * @file DiagnosticCodes.h
 * @brief Defines every stable diagnostic ID, its metadata table, warning-name
 *        lookup, and the cold-path message formatter.
 *
 * IDs are append-only: adding a diagnostic extends `DiagID` and appends one
 * matching entry to `DiagTable`. Warning names form a separate alphabetically
 * sorted table for `-Wname` lookup. Formatting substitutes `%0`..`%9` in one
 * pass so argument text containing percent signs is never re-expanded.
 */
#ifndef CORA_DIAGNOSTIC_CODES_H
#define CORA_DIAGNOSTIC_CODES_H

#include <Cora/Core/Diagnostic.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

/** @brief Diagnostic construction, classification, and reporting. */
namespace cora::diag {

/// Compiler stage that owns a diagnostic.
enum class DiagPhase : std::uint8_t {
    Lexer,    ///< Tokenization and literal decoding.
    Parser,   ///< Syntax analysis and AST construction.
    Sema,     ///< Name/type resolution and semantic checks.
    Codegen,  ///< MIR/AIR/borrow analysis and lowering.
    Engine,   ///< Diagnostic engine configuration and limits.
};

/// Default policy for a diagnostic before command-line overrides are applied.
enum class DiagDefault : std::uint8_t {
    Error,         ///< Enabled as an error by default.
    Warning,       ///< Enabled by default.
    WarningAll,    ///< Enabled by -Wall.
    WarningExtra,  ///< Enabled by -Wextra.
    Pedantic,      ///< Enabled by -Wpedantic.
    Off,           ///< Only enabled explicitly with -Wname.
};

/**
 * @brief Every diagnostic in the compiler. IDs are stable across builds.
 *
 * Values are grouped by owning phase and must stay in table order; `num_diags`
 * terminates the list and is not a real diagnostic.
 */
enum class DiagID : std::uint16_t {
    // ── Lexer ─────────────────────────────────────────────
    err_unterminated_string,  ///< String literal reaches end of line or file.
    err_unterminated_char,    ///< Character literal is not closed.
    err_invalid_char,         ///< Byte cannot begin any token.
    err_invalid_utf8,         ///< Malformed UTF-8 sequence.

    warn_unknown_escape,     ///< Unrecognized escape sequence.
    warn_trigraph_ignored,   ///< Trigraph is recognized but ignored.
    warn_multiline_comment,  ///< Multi-line comment style diagnostic.
    warn_digit_separator,    ///< Misplaced numeric digit separator.

    // ── Parser ────────────────────────────────────────────
    err_expected_token,      ///< Required token is missing.
    err_unexpected_eof,      ///< Input ends inside a construct.
    err_unclosed_delimiter,  ///< Opening delimiter never closes.
    err_extra_semicolon,     ///< Redundant semicolon.
    warn_missing_semicolon,  ///< Expression is not terminated.
    warn_empty_statement,    ///< Statement has no effect.
    warn_gnu_extension,      ///< Construct is a GNU extension.

    // ── AST validation ────────────────────────────────────
    warn_unused_label,           ///< Label is declared but never used.
    warn_unreachable_statement,  ///< Statement follows an unconditional jump.

    // ── Sema ──────────────────────────────────────────────
    err_undeclared_identifier,  ///< Name has no visible declaration.
    err_type_mismatch,          ///< Operand/result types disagree.
    err_redefinition,           ///< Name is declared twice in one scope.
    err_no_such_member,         ///< Field or method does not exist.
    err_wrong_arity,            ///< Call argument count is wrong.
    warn_unused_variable,       ///< Local binding is never read.
    warn_unused_parameter,      ///< Parameter is never read.
    warn_unused_function,       ///< Function is never referenced.
    warn_shadow,                ///< Declaration shadows an outer binding.
    warn_implicit_conversion,   ///< Value is converted implicitly.
    warn_unreachable_code,      ///< Code cannot be reached.
    warn_dead_code,             ///< Declaration is never used.

    // ── MIR dataflow ──────────────────────────────────────
    err_borrow_conflict,         ///< Mutable borrow overlaps another borrow.
    err_use_after_move,          ///< Moved value is used again.
    err_maybe_uninitialized,     ///< Variable may be read before assignment.
    warn_redundant_clone,        ///< Clone of a value that is not reused.
    warn_unreachable_mir_block,  ///< MIR block has no predecessors.

    // ── Engine-internal ───────────────────────────────────
    err_too_many_errors,             ///< Error cap reached; reporting stops.
    warn_unknown_warning_option,     ///< `-W` option is not recognized.
    warn_unknown_diagnostic_option,  ///< Diagnostic option is not recognized.
    anonymous,                       ///< Placeholder with no table identity.
    err_invalid_token,               ///< Lexer produced an unusable token.
    err_unterminated_comment,        ///< Block comment reaches end of file.

    // ── Sema (extended) ───────────────────────────────────
    err_comptime_eval,        ///< Compile-time evaluation failed.
    err_invalid_operation,    ///< Operation is not valid for its operands.
    err_out_of_range,         ///< Value does not fit its target type.
    err_dependency_loop,      ///< Declaration depends on itself.
    err_not_mutable,          ///< Assignment to an immutable place.
    err_not_comptime,         ///< Runtime value used in a comptime context.
    err_missing_return,       ///< Function body can fall off without a value.
    err_sema_unsupported,     ///< Construct is not supported by Sema yet.
    err_unresolved_import,    ///< Import names no known module.

    num_diags,  ///< Number of real diagnostics; table size marker.
};

/// Number of real diagnostic IDs.
inline constexpr std::size_t NumDiags =
    static_cast<std::size_t>(DiagID::num_diags);

/**
 * @brief Static metadata for one diagnostic.
 */
struct DiagInfo {
    const char* name;  ///< Warning name for -W lookups, or "" for errors.
    const char* code;  ///< Stable display code (E#### for errors, warning name
                       ///< for warnings).
    const char* format;  ///< Message format using "%0"-style placeholders.
    DiagDefault default_level;  ///< Initial enablement policy.
    DiagPhase phase;            ///< Compiler stage that owns the diagnostic.
    bool has_fixit;             ///< True when a machine-applicable fix exists.
};

/// Table of every diagnostic. Kept in .rodata. MUST be kept in sync with
/// DiagID.
inline constexpr std::array<DiagInfo, NumDiags> DiagTable = {{
    // Lexer
    {"", "E1001", "unterminated string literal", DiagDefault::Error,
     DiagPhase::Lexer, false},
    {"", "E1002", "unterminated character literal", DiagDefault::Error,
     DiagPhase::Lexer, false},
    {"", "E1003", "invalid character '%0'", DiagDefault::Error,
     DiagPhase::Lexer, false},
    {"", "E1004", "invalid UTF-8 sequence", DiagDefault::Error,
     DiagPhase::Lexer, false},
    {"unknown-escape", "unknown-escape", "unknown escape sequence '\\%0'",
     DiagDefault::Warning, DiagPhase::Lexer, true},
    {"trigraph", "trigraph", "trigraph ignored", DiagDefault::Warning,
     DiagPhase::Lexer, false},
    {"comment", "comment", "multi-line comment", DiagDefault::Warning,
     DiagPhase::Lexer, false},
    {"digit-separator", "digit-separator", "digit separator not allowed here",
     DiagDefault::Warning, DiagPhase::Lexer, false},

    // Parser
    {"", "E2001", "expected '%0', found '%1'", DiagDefault::Error,
     DiagPhase::Parser, false},
    {"", "E2002", "unexpected end of file", DiagDefault::Error,
     DiagPhase::Parser, false},
    {"", "E2003", "unclosed delimiter '%0'", DiagDefault::Error,
     DiagPhase::Parser, true},
    {"", "E2004", "extra ';'", DiagDefault::Error, DiagPhase::Parser, true},
    {"missing-semicolon", "missing-semicolon", "expected ';' after expression",
     DiagDefault::WarningAll, DiagPhase::Parser, true},
    {"empty-statement", "empty-statement", "empty statement",
     DiagDefault::WarningExtra, DiagPhase::Parser, false},
    {"gnu-extension", "gnu-extension", "GNU extension '%0'",
     DiagDefault::Pedantic, DiagPhase::Parser, false},

    // AST
    {"unused-label", "unused-label", "unused label '%0'", DiagDefault::Warning,
     DiagPhase::Parser, false},
    {"unreachable", "unreachable", "unreachable statement",
     DiagDefault::Warning, DiagPhase::Parser, false},

    // Sema
    {"", "E3001", "use of undeclared identifier '%0'", DiagDefault::Error,
     DiagPhase::Sema, false},
    {"", "E3002", "type mismatch: expected '%0', found '%1'",
     DiagDefault::Error, DiagPhase::Sema, false},
    {"", "E3003", "redefinition of '%0'", DiagDefault::Error, DiagPhase::Sema,
     false},
    {"", "E3004", "no member named '%0'", DiagDefault::Error, DiagPhase::Sema,
     false},
    {"", "E3005", "wrong number of arguments: expected %0, got %1",
     DiagDefault::Error, DiagPhase::Sema, false},
    {"unused-variable", "unused-variable", "unused variable '%0'",
     DiagDefault::Warning, DiagPhase::Sema, false},
    {"unused-parameter", "unused-parameter", "unused parameter '%0'",
     DiagDefault::WarningExtra, DiagPhase::Sema, false},
    {"unused-function", "unused-function", "unused function '%0'",
     DiagDefault::Warning, DiagPhase::Sema, false},
    {"shadow", "shadow", "declaration shadows a previous declaration",
     DiagDefault::Off, DiagPhase::Sema, false},
    {"implicit-conversion", "implicit-conversion",
     "implicit conversion from '%0' to '%1'", DiagDefault::WarningExtra,
     DiagPhase::Sema, false},
    {"unreachable-code", "unreachable-code", "unreachable code",
     DiagDefault::Warning, DiagPhase::Sema, false},
    {"dead-code", "dead-code", "'%0' is never used", DiagDefault::WarningAll,
     DiagPhase::Sema, false},

    // MIR
    {"", "E4001",
     "cannot borrow '%0' as mutable because it is also borrowed as immutable",
     DiagDefault::Error, DiagPhase::Codegen, false},
    {"", "E4002", "use of moved value '%0'", DiagDefault::Error,
     DiagPhase::Codegen, false},
    {"", "E4003", "use of possibly uninitialized variable '%0'",
     DiagDefault::Error, DiagPhase::Codegen, false},
    {"redundant-clone", "redundant-clone", "redundant clone of '%0'",
     DiagDefault::Off, DiagPhase::Codegen, false},
    {"unreachable-mir", "unreachable-mir", "unreachable MIR block",
     DiagDefault::Off, DiagPhase::Codegen, false},

    // Engine
    {"", "E0001", "too many errors emitted, stopping now", DiagDefault::Error,
     DiagPhase::Engine, false},
    {"unknown-warning-option", "unknown-warning-option",
     "unknown warning option '-W%0'", DiagDefault::Warning, DiagPhase::Engine,
     false},
    {"unknown-diagnostic-option", "unknown-diagnostic-option",
     "unknown diagnostic option '%0'", DiagDefault::Warning, DiagPhase::Engine,
     false},
    {"", "", "", DiagDefault::Error, DiagPhase::Engine, false},
    {"", "E1005", "invalid token: %0", DiagDefault::Error, DiagPhase::Lexer,
     false},
    {"", "E1006", "unterminated block comment", DiagDefault::Error,
     DiagPhase::Lexer, false},

    // Sema (extended)
    {"", "E3006", "compile-time evaluation error: %0", DiagDefault::Error,
     DiagPhase::Sema, false},
    {"", "E3007", "%0", DiagDefault::Error, DiagPhase::Sema, false},
    {"", "E3008", "value %0 is out of range for '%1'", DiagDefault::Error,
     DiagPhase::Sema, false},
    {"", "E3009", "dependency loop involving '%0'", DiagDefault::Error,
     DiagPhase::Sema, false},
    {"", "E3010", "cannot %0", DiagDefault::Error, DiagPhase::Sema, false},
    {"", "E3011", "'%0' is not available at compile time",
     DiagDefault::Error, DiagPhase::Sema, false},
    {"", "E3012", "missing return of type '%0'", DiagDefault::Error,
     DiagPhase::Sema, false},
    {"", "E3013", "unsupported: %0", DiagDefault::Error, DiagPhase::Sema,
     false},
    {"", "E3014", "unresolved import '%0'", DiagDefault::Error,
     DiagPhase::Sema, false},
}};

static_assert(DiagTable.size() == NumDiags);

/**
 * @brief One warning-name-to-ID mapping for `-W` lookup.
 */
struct NamedDiag {
    const char* name;  ///< Warning name without the `-W` prefix.
    DiagID id;         ///< Diagnostic selected by the name.
};

/// Sorted name table for -W flag lookup. Keep sorted alphabetically.
inline constexpr NamedDiag NamedDiags[] = {
    {"comment", DiagID::warn_multiline_comment},
    {"dead-code", DiagID::warn_dead_code},
    {"digit-separator", DiagID::warn_digit_separator},
    {"empty-statement", DiagID::warn_empty_statement},
    {"gnu-extension", DiagID::warn_gnu_extension},
    {"implicit-conversion", DiagID::warn_implicit_conversion},
    {"missing-semicolon", DiagID::warn_missing_semicolon},
    {"redundant-clone", DiagID::warn_redundant_clone},
    {"shadow", DiagID::warn_shadow},
    {"trigraph", DiagID::warn_trigraph_ignored},
    {"unknown-diagnostic-option", DiagID::warn_unknown_diagnostic_option},
    {"unknown-escape", DiagID::warn_unknown_escape},
    {"unknown-warning-option", DiagID::warn_unknown_warning_option},
    {"unreachable", DiagID::warn_unreachable_statement},
    {"unreachable-code", DiagID::warn_unreachable_code},
    {"unreachable-mir", DiagID::warn_unreachable_mir_block},
    {"unused-function", DiagID::warn_unused_function},
    {"unused-label", DiagID::warn_unused_label},
    {"unused-parameter", DiagID::warn_unused_parameter},
    {"unused-variable", DiagID::warn_unused_variable},
};

/**
 * @brief Returns true when `NamedDiags` is strictly alphabetically sorted.
 *
 * @return True when every adjacent pair is ordered and distinct.
 */
constexpr bool named_diags_are_sorted() noexcept {
    for (std::size_t i = 1; i < std::size(NamedDiags); ++i) {
        if (std::string_view(NamedDiags[i - 1].name) >=
            std::string_view(NamedDiags[i].name)) {
            return false;
        }
    }
    return true;
}

static_assert(named_diags_are_sorted(), "NamedDiags must stay sorted");

/**
 * @brief Returns true when `id` names a real table entry.
 *
 * @param[in] id Diagnostic ID.
 * @return True for any ID except `anonymous` that is below `num_diags`.
 */
[[nodiscard]] inline constexpr bool is_valid_diag_id(DiagID id) noexcept {
    return id != DiagID::anonymous && static_cast<std::size_t>(id) < NumDiags;
}

/**
 * @brief Returns the metadata for `id`.
 *
 * @param[in] id Diagnostic ID; must be a valid table index.
 * @return Const reference into `DiagTable`.
 */
[[nodiscard]] inline constexpr const DiagInfo& diag_info(DiagID id) noexcept {
    return DiagTable[static_cast<std::size_t>(id)];
}

/**
 * @brief Looks up a warning name in the sorted `-W` table.
 *
 * @param[in] name Warning name without the `-W` prefix.
 * @return Matching ID, or `std::nullopt` when the name is unknown.
 */
[[nodiscard]] inline std::optional<DiagID> lookup_warning(
    std::string_view name) noexcept {
    auto lo = std::begin(NamedDiags);
    auto hi = std::end(NamedDiags);
    auto it = std::lower_bound(
        lo, hi, name, [](const NamedDiag& named, std::string_view value) {
            return std::string_view(named.name) < value;
        });
    if (it != hi && std::string_view(it->name) == name) {
        return it->id;
    }
    return std::nullopt;
}

/** @brief Formatting helpers used only by `format_diag`. */
namespace detail {

/**
 * @brief Appends a string view, ignoring empty null-backed views.
 *
 * @param[in,out] out Destination string.
 * @param[in] value Text to append.
 */
inline void append_diag_arg(std::string& out, std::string_view value) {
    if (!value.empty()) {
        out.append(value.data(), value.size());
    }
}

/**
 * @brief Appends an owning string.
 *
 * @param[in,out] out Destination string.
 * @param[in] value Text to append.
 */
inline void append_diag_arg(std::string& out, const std::string& value) {
    out.append(value);
}

/**
 * @brief Appends a C string, treating null as empty.
 *
 * @param[in,out] out Destination string.
 * @param[in] value Text to append; may be null.
 */
inline void append_diag_arg(std::string& out, const char* value) {
    if (value != nullptr) {
        out.append(value);
    }
}

/**
 * @brief Appends one character.
 *
 * @param[in,out] out Destination string.
 * @param[in] value Character to append.
 */
inline void append_diag_arg(std::string& out, char value) {
    out.push_back(value);
}

/**
 * @brief Appends `"true"` or `"false"`.
 *
 * @param[in,out] out Destination string.
 * @param[in] value Boolean to append.
 */
inline void append_diag_arg(std::string& out, bool value) {
    out.append(value ? "true" : "false");
}

/**
 * @brief Appends an integral value in decimal.
 *
 * @tparam T Integral type other than `bool`.
 * @param[in,out] out Destination string.
 * @param[in] value Value to append.
 */
template <typename T,
          std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>,
                           int> = 0>
inline void append_diag_arg(std::string& out, T value) {
    out.append(std::to_string(value));
}

/**
 * @brief Appends a floating-point value using the default stream format.
 *
 * @tparam T Floating-point type.
 * @param[in,out] out Destination string.
 * @param[in] value Value to append.
 */
template <typename T, std::enable_if_t<std::is_floating_point_v<T>, int> = 0>
inline void append_diag_arg(std::string& out, T value) {
    std::ostringstream stream;
    stream << value;
    out.append(stream.str());
}

/**
 * @brief Appends any other streamable value.
 *
 * @tparam T Non-arithmetic type with `operator<<`.
 * @param[in,out] out Destination string.
 * @param[in] value Value to append.
 */
template <typename T, std::enable_if_t<!std::is_arithmetic_v<T>, int> = 0>
inline void append_diag_arg(std::string& out, const T& value) {
    std::ostringstream stream;
    stream << value;
    out.append(stream.str());
}

}  // namespace detail

/**
 * @brief Formats a diagnostic message using its table format.
 *
 * Substitutes `%0`..`%9` with the supplied arguments. Substitution happens in
 * a single pass, so placeholder-like text inside an argument is copied
 * literally. This function is only called on the cold path, after a diagnostic
 * has been determined to be enabled.
 *
 * @tparam Args Argument types; each must be streamable or a string-like value.
 * @param[in] id Diagnostic whose format string is used.
 * @param[in] args Values substituted for `%0`, `%1`, and so on.
 * @return Formatted message, or an empty string when `id` is out of range.
 */
template <typename... Args>
[[nodiscard]] std::string format_diag(DiagID id, Args&&... args) {
    const auto index = static_cast<std::size_t>(id);
    if (index >= NumDiags) {
        return {};
    }

    const std::string_view format = DiagTable[index].format;
    if constexpr (sizeof...(Args) == 0) {
        return std::string(format);
    } else {
        std::array<std::string, sizeof...(Args)> arguments;
        std::size_t argument_index = 0;
        auto append = [&](auto&& argument) {
            std::string& text = arguments[argument_index++];
            using Arg = std::decay_t<decltype(argument)>;
            if constexpr (std::is_same_v<Arg, std::string>) {
                text = argument;
            } else if constexpr (std::is_same_v<Arg, std::string_view>) {
                if (!argument.empty()) {
                    text.assign(argument.data(), argument.size());
                }
            } else {
                detail::append_diag_arg(
                    text, std::forward<decltype(argument)>(argument));
            }
        };
        (append(std::forward<Args>(args)), ...);

        // Substitute in one pass so placeholders inside argument text are
        // never expanded a second time.
        std::string result;
        result.reserve(format.size());
        for (std::size_t position = 0; position < format.size();) {
            if (format[position] == '%' && position + 1 < format.size() &&
                format[position + 1] >= '0' && format[position + 1] <= '9') {
                const std::size_t argument =
                    static_cast<std::size_t>(format[position + 1] - '0');
                if (argument < arguments.size()) {
                    result.append(arguments[argument]);
                    position += 2;
                    continue;
                }
            }
            result.push_back(format[position]);
            ++position;
        }
        return result;
    }
}

}  // namespace cora::diag

#endif  // CORA_DIAGNOSTIC_CODES_H
