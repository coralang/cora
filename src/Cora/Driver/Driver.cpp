/**
 * @file Driver.cpp
 * @brief Implements option parsing, the text/JSON error printer, the
 *        single-buffer pipeline, and the sequential multi-file run.
 *
 * Each input is parsed, lowered to CIR, analyzed, and verified independently.
 * Output ordering follows the input list; there is no parallel scheduler in
 * this front-end driver.
 */

#include <Cora/AIR/Printer.h>
#include <Cora/AIR/Verifier.h>
#include <Cora/AST/AST.h>
#include <Cora/AstGen/AstGen.h>
#include <Cora/CIR/CIR.h>
#include <Cora/CIR/Printer.h>
#include <Cora/Driver/Driver.h>
#include <Cora/Parser/Parser.h>
#include <Cora/Sema/Sema.h>
#include <Cora/Support/InternPool.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cora::driver {
namespace {
/**
 * @brief Outcome of matching one command-line option.
 */
enum class MatchResult : std::uint8_t {
    NoMatch,       ///< The argument names a different option.
    Matched,       ///< The option matched and `value` was filled.
    MissingValue,  ///< The option matched but its value is absent.
};

/**
 * @brief Returns true when `text` begins with `prefix`.
 *
 * @param[in] text Text to inspect.
 * @param[in] prefix Prefix to match.
 * @return True on a prefix match.
 */
[[nodiscard]] bool starts_with(std::string_view text,
                               std::string_view prefix) noexcept {
    return text.size() >= prefix.size() &&
           text.substr(0, prefix.size()) == prefix;
}

/**
 * @brief Matches `name` / `short_name` with a following or inline value.
 *
 * Supports `--name value`, `--name=value`, `-n value`, and `-nVALUE`.
 *
 * @param[in] argc Argument count.
 * @param[in] argv Argument vector.
 * @param[in,out] index Index of the current argument.
 * @param[in] arg Current argument text.
 * @param[in] name Long option spelling including `--`.
 * @param[in] short_name Short spelling including `-`, or empty.
 * @param[out] value Option value on `Matched`.
 * @return Match outcome.
 */
[[nodiscard]] MatchResult match_option(int argc, char** argv, int& index,
                                       std::string_view arg,
                                       std::string_view name,
                                       std::string_view short_name,
                                       std::string_view& value) {
    if (!short_name.empty() && arg.size() > short_name.size() &&
        starts_with(arg, short_name) && arg[short_name.size()] != '-') {
        value = arg.substr(short_name.size());
        return MatchResult::Matched;
    }
    if (arg.size() > name.size() && starts_with(arg, name) &&
        arg[name.size()] == '=') {
        value = arg.substr(name.size() + 1);
        return MatchResult::Matched;
    }
    if (arg == name || (!short_name.empty() && arg == short_name)) {
        if (index + 1 >= argc || argv[index + 1] == nullptr) {
            return MatchResult::MissingValue;
        }
        value = argv[++index];
        return MatchResult::Matched;
    }
    return MatchResult::NoMatch;
}

/**
 * @brief Parses a small non-negative job count.
 *
 * @param[in] text Decimal digits.
 * @param[out] value Parsed value on success.
 * @return False for empty input, non-digits, or overflow above 4096.
 */
[[nodiscard]] bool parse_size(std::string_view text,
                              std::size_t& value) noexcept {
    if (text.empty()) {
        return false;
    }
    std::size_t result = 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        result = result * 10 + static_cast<std::size_t>(ch - '0');
        if (result > 4096) {
            return false;
        }
    }
    value = result;
    return true;
}

/**
 * @brief Escapes `"`, `\`, and control characters for JSON output.
 *
 * @param[in] text Raw text.
 * @return Escaped text without surrounding quotes.
 */
[[nodiscard]] std::string json_escape(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size() + 8);
    for (const char ch : text) {
        switch (ch) {
            case '"':
                escaped += "\\\"";
                break;
            case '\\':
                escaped += "\\\\";
                break;
            case '\n':
                escaped += "\\n";
                break;
            case '\r':
                escaped += "\\r";
                break;
            case '\t':
                escaped += "\\t";
                break;
            default:
                escaped += ch;
                break;
        }
    }
    return escaped;
}

/**
 * @brief Writes one error in the selected diagnostic format.
 *
 * @param[in,out] err Error stream.
 * @param[in] options Formatting options.
 * @param[in] file Source path; omitted from text output when empty.
 * @param[in] message Error text.
 */
void emit_error(std::ostream& err, const DriverOptions& options,
                std::string_view file, std::string_view message) {
    if (options.diagnostic_format == DiagnosticFormat::Json) {
        err << "{\"file\":\"" << json_escape(file)
            << "\",\"severity\":\"error\",\"message\":\""
            << json_escape(message) << "\"}\n";
        return;
    }
    if (options.color == ColorMode::Always) {
        err << "\x1b[1;31merror:\x1b[0m ";
    }
    if (!file.empty()) {
        err << file << ": ";
    }
    err << message;
    if (message.empty() || message.back() != '\n') {
        err << '\n';
    }
}

/**
 * @brief Reads an entire file into memory.
 *
 * @param[in] path Source path.
 * @param[out] source Receives the file contents.
 * @return True on success.
 */
[[nodiscard]] bool read_file(const std::string& path, std::string& source) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    source.assign(std::istreambuf_iterator<char>(input),
                  std::istreambuf_iterator<char>());
    return !input.bad();
}

/**
 * @brief Parses and lowers one file, appending diagnostics on failure.
 *
 * @param[in] path Source path.
 * @param[in,out] out Stream receiving the CIR/AIR dump.
 * @param[in,out] err Stream receiving read/parse/sema/verifier errors.
 * @param[in] check_only True to print only an `ok` line.
 * @param[in] options Formatting options.
 * @return Process exit code for this file.
 */
int run_file(const std::string& path, std::ostream& out, std::ostream& err,
             bool check_only, const DriverOptions& options) {
    std::string source;
    if (!read_file(path, source)) {
        emit_error(err, options, path, "cannot read source file");
        return 1;
    }

    ast::AST ast;
    cir::Module module;
    std::string error;
    if (!Driver::lower_source(source, ast, module, error, path)) {
        emit_error(err, options, path, error);
        return 1;
    }

    support::InternPool pool;
    const std::size_t slash = path.find_last_of("/\\");
    const std::size_t start = slash == std::string::npos ? 0 : slash + 1;
    const std::size_t dot = path.find_last_of('.');
    const std::string module_name =
        path.substr(start, dot != std::string::npos && dot > start
                                ? dot - start
                                : std::string::npos);
    const sema::SourceModule input{module_name, &module, path};
    const std::array<sema::SourceModule, 1> modules{input};
    const sema::Result analysis = sema::analyze(modules, pool);
    bool failed = false;
    for (const sema::Diagnostic& diagnostic : analysis.diagnostics) {
        const bool is_error =
            diagnostic.severity == sema::Severity::Error ||
            options.warnings_as_errors;
        if (!is_error) {
            continue;
        }
        failed = true;
        std::ostringstream message;
        message << diagnostic.line << ':' << diagnostic.column << ": "
                << diagnostic.message;
        emit_error(err, options, path, message.str());
    }
    if (failed) {
        return 1;
    }

    const std::vector<std::string> problems =
        air::Verifier::verify(analysis.module, pool);
    for (const std::string& problem : problems) {
        emit_error(err, options, path,
                   "AIR verifier: " + problem);
    }
    if (!problems.empty()) {
        return 1;
    }

    if (check_only) {
        out << path << ": ok\n";
        return 0;
    }

    if (options.emit_air) {
        out << "; Analyzed " << path << " to " << analysis.module.functions.size()
            << " AIR functions and " << analysis.module.globals.size()
            << " globals.\n";
        air::Printer::print(analysis.module, pool, out);
        return 0;
    }

    std::size_t instructions = 0;
    for (const cir::Chunk& chunk : module.chunks) {
        instructions += chunk.op.size();
    }
    out << "; Lowered " << path << " to " << instructions
        << " CIR instructions in " << module.chunks.size() << " chunks.\n";
    cir::Printer::print(module, out);
    return 0;
}

}  // namespace

bool parse_driver_options(int argc, char** argv, DriverOptions& options,
                          std::string& error) {
    options = DriverOptions{};
    error.clear();
    if (argc <= 1) {
        return true;
    }
    if (argv == nullptr) {
        error = "invalid argument vector";
        return false;
    }

    bool end_of_options = false;
    for (int index = 1; index < argc; ++index) {
        if (argv[index] == nullptr) {
            error = "invalid argument vector";
            return false;
        }
        const std::string_view arg = argv[index];
        if (end_of_options || arg.empty() || arg == "-" || arg.front() != '-') {
            options.inputs.emplace_back(arg);
            continue;
        }
        if (arg == "--") {
            end_of_options = true;
            continue;
        }
        if (arg == "-h" || arg == "--help") {
            options.show_help = true;
            continue;
        }
        if (arg == "--version") {
            options.show_version = true;
            continue;
        }
        if (arg == "--emit-cir") {
            options.emit_cir = true;
            options.emit_air = false;
            continue;
        }
        if (arg == "--emit-air") {
            options.emit_air = true;
            options.emit_cir = false;
            continue;
        }
        if (arg == "--check") {
            options.check = true;
            options.emit_cir = false;
            options.emit_air = false;
            continue;
        }
        if (arg == "--Werror" || arg == "-Werror") {
            options.warnings_as_errors = true;
            continue;
        }
        if (arg == "--color") {
            options.color = ColorMode::Always;
            continue;
        }
        if (starts_with(arg, "--color=")) {
            const std::string_view value = arg.substr(8);
            if (value == "always") {
                options.color = ColorMode::Always;
            } else if (value == "never") {
                options.color = ColorMode::Never;
            } else if (value == "auto") {
                options.color = ColorMode::Auto;
            } else {
                error = "invalid color mode '" + std::string(value) + "'";
                return false;
            }
            continue;
        }

        std::string_view value;
        const MatchResult jobs =
            match_option(argc, argv, index, arg, "--jobs", "-j", value);
        if (jobs == MatchResult::MissingValue) {
            error = "missing value for --jobs";
            return false;
        }
        if (jobs == MatchResult::Matched) {
            if (!parse_size(value, options.jobs)) {
                error = "invalid job count '" + std::string(value) + "'";
                return false;
            }
            continue;
        }

        const MatchResult output =
            match_option(argc, argv, index, arg, "--output", "-o", value);
        if (output == MatchResult::MissingValue) {
            error = "missing value for --output";
            return false;
        }
        if (output == MatchResult::Matched) {
            if (value.empty()) {
                error = "empty output path";
                return false;
            }
            options.output = std::string(value);
            continue;
        }

        const MatchResult format = match_option(
            argc, argv, index, arg, "--diagnostic-format", "", value);
        if (format == MatchResult::MissingValue) {
            error = "missing value for --diagnostic-format";
            return false;
        }
        if (format == MatchResult::Matched) {
            if (value == "text") {
                options.diagnostic_format = DiagnosticFormat::Text;
            } else if (value == "json") {
                options.diagnostic_format = DiagnosticFormat::Json;
            } else {
                error =
                    "invalid diagnostic format '" + std::string(value) + "'";
                return false;
            }
            continue;
        }

        error = "unknown option '" + std::string(arg) + "'";
        return false;
    }
    return true;
}

std::string driver_usage() {
    return "usage: cora [options] <source.cora>...\n"
           "\n"
           "options:\n"
           "  -h, --help                     show this help message\n"
           "      --version                  print the compiler version\n"
           "  -j, --jobs <n>                 job count (accepted; runs "
           "sequentially)\n"
           "      --emit-cir                 print lowered CIR (default)\n"
           "      --emit-air                 analyze and print AIR\n"
           "      --check                    parse and analyze without printing "
           "output\n"
           "  -o, --output <file>            write output to <file> "
           "('-' = stdout)\n"
           "      --Werror                   treat warnings as errors\n"
           "      --color[=auto|always|never]\n"
           "      --diagnostic-format <text|json>\n";
}

std::string driver_version() { return "cora 0.1.0"; }

bool Driver::lower_source(std::string_view source, ast::AST& ast,
                          cir::Module& module, std::string& error,
                          std::string_view source_name) {
    error.clear();
    ast.clear();

    parser::Parser parser(source);
    (void)parser.parse();
    ast = std::move(parser.ast());

    if (ast.hasErrors()) {
        std::ostringstream message;
        if (!source_name.empty()) {
            message << source_name << ": ";
        }
        message << ast.errors.size() << " parse error(s)\n";
        for (const ast::ParseError& parse_error : ast.errors) {
            message << "byte " << parse_error.span.start_offset << ": "
                    << parse_error.message << '\n';
        }
        error = message.str();
        return false;
    }

    AstGen generator(ast, module);
    generator.generate();
    return true;
}

int Driver::run(int argc, char** argv, std::ostream& out,
                std::ostream& err) const {
    DriverOptions options;
    std::string error;
    if (!parse_driver_options(argc, argv, options, error)) {
        emit_error(err, options, {}, error);
        err << driver_usage();
        return 2;
    }
    if (options.show_help) {
        out << driver_usage();
        return 0;
    }
    if (options.show_version) {
        out << driver_version() << '\n';
        return 0;
    }
    if (options.inputs.empty()) {
        emit_error(err, options, {}, "no input files");
        err << driver_usage();
        return 2;
    }

    std::ostringstream output;
    int status = 0;
    for (const std::string& path : options.inputs) {
        if (run_file(path, output, err, options.check, options) != 0) {
            status = 1;
        }
    }

    if (!options.output.empty() && options.output != "-") {
        std::ofstream file(options.output, std::ios::binary);
        if (!file) {
            emit_error(err, options, options.output, "cannot open output file");
            return 1;
        }
        file << output.str();
        if (!file) {
            emit_error(err, options, options.output,
                       "failed to write output file");
            return 1;
        }
    } else {
        out << output.str();
    }
    return status;
}

}  // namespace cora::driver
