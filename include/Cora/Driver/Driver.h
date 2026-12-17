/**
 * @file Driver.h
 * @brief Declares the command-line driver: option parsing, source-to-CIR
 *        lowering, and the top-level `run` entry point.
 *
 * The driver is the user-facing shell around the front end. It parses argv,
 * loads each input, parses and lowers it, and prints either CIR or
 * diagnostics. `lower_source` is the reusable single-buffer pipeline used by
 * tests and embedders.
 */
#ifndef CORA_DRIVER_DRIVER_H
#define CORA_DRIVER_DRIVER_H

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace cora::ast {
struct AST;  ///< Parsed syntax tree.
}

namespace cora::cir {
struct Module;  ///< Lowered chunked representation.
}

/** @brief Command-line driver. */
namespace cora::driver {
/**
 * @brief When ANSI color is used in terminal output.
 */
enum class ColorMode : std::uint8_t {
    Auto,    ///< Color only when the destination is a terminal.
    Always,  ///< Always emit ANSI escapes.
    Never,   ///< Never emit ANSI escapes.
};

/**
 * @brief Diagnostic output format selected on the command line.
 */
enum class DiagnosticFormat : std::uint8_t {
    Text,  ///< Human-readable terminal output.
    Json,  ///< Machine-readable JSON.
};

/**
 * @brief Parsed command-line configuration.
 */
struct DriverOptions {
    std::vector<std::string> inputs;    ///< Input source paths.
    std::string output;                 ///< Output path; empty means stdout.
    std::size_t jobs = 0;               ///< Accepted for compatibility.
    bool emit_cir = true;               ///< Print lowered CIR.
    bool emit_air = false;              ///< Print analyzed AIR.
    bool check = false;                 ///< Parse/lower without emitting.
    bool warnings_as_errors = false;    ///< Promote warnings to errors.
    ColorMode color = ColorMode::Auto;  ///< Color policy.
    DiagnosticFormat diagnostic_format =
        DiagnosticFormat::Text;  ///< Diagnostic format.
    bool show_help = false;      ///< Print usage and exit.
    bool show_version = false;   ///< Print version and exit.
};

/**
 * @brief Parses command-line arguments.
 *
 * @param[in] argc Argument count.
 * @param[in] argv Argument vector; must contain `argc` entries.
 * @param[out] options Parsed configuration.
 * @param[out] error Failure text when parsing fails.
 * @return True when every argument was accepted.
 */
[[nodiscard]] bool parse_driver_options(int argc, char** argv,
                                        DriverOptions& options,
                                        std::string& error);

/// @brief Returns the usage text printed by `--help`.
[[nodiscard]] std::string driver_usage();
/// @brief Returns the version line printed by `--version`.
[[nodiscard]] std::string driver_version();

/**
 * @brief Top-level compiler driver.
 */
class Driver {
   public:
    /**
     * @brief Parses and lowers one in-memory source buffer.
     *
     * Lexes and parses `source` into `ast`, converts parse errors into
     * text in `error`, then lowers the tree into `module`.
     *
     * @param[in] source Source text.
     * @param[in,out] ast Tree that receives the parse result.
     * @param[in,out] module Representation that receives the lowered file.
     * @param[out] error First failure summary, or empty on success.
     * @param[in] source_name Display name for diagnostics; empty means
     *        a synthetic name.
     * @return True when parsing and lowering both succeeded.
     */
    [[nodiscard]] static bool lower_source(std::string_view source,
                                           ast::AST& ast, cir::Module& module,
                                           std::string& error,
                                           std::string_view source_name = {});

    /**
     * @brief Runs the command-line compiler.
     *
     * @param[in] argc Argument count.
     * @param[in] argv Argument vector.
     * @param[in,out] out Normal-output stream.
     * @param[in,out] err Diagnostic/error stream.
     * @return Process exit code: 0 on success, nonzero on failure.
     */
    int run(int argc, char** argv, std::ostream& out, std::ostream& err) const;
};

}  // namespace cora::driver

#endif  // CORA_DRIVER_DRIVER_H
