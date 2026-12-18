/**
 * @file DiagnosticFlagParser.h
 * @brief Declares the cold-path parser for clang-style diagnostic flags.
 */
#ifndef CORA_DIAGNOSTIC_FLAGPARSER_H
#define CORA_DIAGNOSTIC_FLAGPARSER_H

#include <Cora/Core/DiagnosticEngine.h>

#include <string_view>

/** @brief Diagnostic construction, classification, and reporting. */
namespace cora::diag {

/// Cold-path parser for clang-style diagnostic flags.
///
/// Supported examples:
///   -Wall -Wextra -Wpedantic -Werror -Wno-error
///   -Wunused-variable -Wno-unused-variable
///   -Werror=unused-variable -Wno-error=unused-variable
///   -w -fix -ferror-limit=20 -fdiagnostics-format=json
///   -fdiagnostics-color=never -fdiagnostics-show-caret
///
/// The parser mutates the engine's configuration only; it does not report
/// diagnostics itself except for unknown-option warnings.
class FlagParser {
   public:
    /**
     * @brief Creates a parser bound to `engine`.
     *
     * @param[in,out] engine Engine whose configuration is updated.
     */
    explicit FlagParser(DiagnosticEngine& engine) : engine_(engine) {}

    /**
     * @brief Parses one command-line token.
     *
     * @param[in] argument Token to parse.
     * @return True when the token was recognized as a diagnostic flag.
     */
    bool parse(std::string_view argument);

    /**
     * @brief Parses the text after `-W`.
     *
     * @param[in] flag Warning-option suffix.
     */
    void parse_warning(std::string_view flag);

    /**
     * @brief Parses a `-fdiagnostics-*` or `-fno-diagnostics-*` option.
     *
     * @param[in] flag Option text after the leading `-`.
     */
    void parse_fdiagnostic(std::string_view flag);

   private:
    /**
     * @brief Reports an unknown warning name.
     *
     * @param[in] name Unknown name.
     */
    void warn_unknown(std::string_view name);
    /**
     * @brief Reports an unknown `-fdiagnostics-*` option.
     *
     * @param[in] flag Unknown option.
     */
    void warn_unknown_diagnostic(std::string_view flag);

    DiagnosticEngine&
        engine_;  ///< Borrowed engine whose configuration is updated.
};

}  // namespace cora::diag

#endif  // CORA_DIAGNOSTIC_FLAGPARSER_H
