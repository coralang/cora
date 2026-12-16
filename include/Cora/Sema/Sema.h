/**
 * @file Sema.h
 * @brief Declares semantic analysis: typed AIR from untyped CIR, running
 *        compile-time code on the way.
 *
 * Sema resolves names across modules, gives every declaration and every
 * expression a concrete type, evaluates `const` initializers and `comptime`
 * code by interpreting the AIR it has just built, and lowers each function
 * to a control-flow graph. It does not check ownership or borrows; it only
 * records them (`Ref`, `Move`, `StorageDead`) for the pass that does.
 */
#ifndef CORA_SEMA_SEMA_H
#define CORA_SEMA_SEMA_H

#include <Cora/AIR/AIR.h>
#include <Cora/CIR/CIR.h>
#include <Cora/Core/DiagnosticCodes.h>
#include <Cora/Support/InternPool.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cora::sema {

/**
 * @brief One source file handed to Sema.
 */
struct SourceModule {
    std::string name;                  ///< Name other files import it by.
    const cir::Module* cir = nullptr;  ///< Lowered declarations; not owned.
    std::string path;                  ///< Path used in diagnostics.
};

/// @brief Severity of a diagnostic.
enum class Severity : std::uint8_t {
    Error,    ///< The program is rejected.
    Warning,  ///< The program is accepted.
};

/**
 * @brief One problem found in the program.
 */
struct Diagnostic {
    Severity severity = Severity::Error;        ///< Error or warning.
    diag::DiagID id = diag::DiagID::anonymous;  ///< Table entry.
    std::uint32_t module = 0;                   ///< Index of the source module.
    std::uint32_t offset = 0;  ///< Absolute byte offset in that file.
    std::uint32_t line = 1;    ///< One-based line.
    std::uint32_t column = 1;  ///< One-based byte column.
    std::string message;       ///< Formatted text.
};

/**
 * @brief Limits on compile-time execution.
 */
struct Options {
    std::uint64_t comptime_step_limit = 20'000'000;  ///< AIR steps per site.
    std::uint32_t comptime_call_depth = 200;         ///< Nested calls.
    std::uint32_t comptime_nesting = 8;  ///< `comptime` inside `comptime`.
};

/**
 * @brief Outcome of analysis.
 */
struct Result {
    air::Module module;                   ///< Analyzed program.
    std::vector<Diagnostic> diagnostics;  ///< Sorted by file and offset.

    /// @brief Returns the number of errors.
    [[nodiscard]] std::size_t errorCount() const noexcept;
    /// @brief Returns true when no error was reported.
    [[nodiscard]] bool ok() const noexcept { return errorCount() == 0; }
};

/**
 * @brief Analyzes a whole program.
 *
 * Every module is analyzed whether or not it is reachable from an entry
 * point. Types and compile-time values go into `pool`, which must outlive
 * the result.
 *
 * @param[in] modules Source files; their CIR must outlive the call.
 * @param[in,out] pool Pool receiving types, values, and names.
 * @param[in] options Compile-time execution limits.
 * @return AIR and diagnostics. The AIR of a program with errors is
 *         incomplete and must not be used.
 */
[[nodiscard]] Result analyze(std::span<const SourceModule> modules,
                             support::InternPool& pool,
                             const Options& options = {});

}  // namespace cora::sema

#endif  // CORA_SEMA_SEMA_H
