/**
 * @file main.cpp
 * @brief Sample program: lower the example sources to CIR, save each module,
 *        load it back, verify byte-identical re-serialization, and print it.
 *
 * Run without arguments to process `examples/calc.cora` and
 * `examples/main.cora`; pass source paths to process other files instead.
 */

#include <Cora/AST/AST.h>
#include <Cora/AstGen/AstGen.h>
#include <Cora/CIR/CIR.h>
#include <Cora/CIR/Printer.h>
#include <Cora/CIR/Reader.h>
#include <Cora/CIR/Writer.h>
#include <Cora/Parser/Parser.h>

#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

/**
 * @brief Reads an entire text file.
 *
 * @param[in] path Source path.
 * @param[out] text Receives the file contents.
 * @return True on success.
 */
[[nodiscard]] bool readText(const std::filesystem::path& path,
                            std::string& text) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(input),
                std::istreambuf_iterator<char>());
    return !input.bad();
}

/**
 * @brief Lowers one source file and writes its CIR to `output`.
 *
 * @param[in] source_path Source file.
 * @param[in] output_path Destination CIR image.
 * @return True when the file was lowered and the roundtrip succeeded.
 */
[[nodiscard]] bool process(const std::filesystem::path& source_path,
                           const std::filesystem::path& output_path) {
    std::string source;
    if (!readText(source_path, source)) {
        std::cerr << "cannot read " << source_path << '\n';
        return false;
    }

    cora::parser::Parser parser(source);
    const cora::ast::AST& ast = parser.parse();
    if (ast.hasErrors()) {
        std::cerr << source_path << ": " << ast.errors.size()
                  << " parse error(s)\n";
        for (const cora::ast::ParseError& error : ast.errors) {
            std::cerr << "  byte " << error.span.start_offset << ": "
                      << error.message << '\n';
        }
        return false;
    }

    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    std::vector<std::byte> image;
    cora::cir::Writer::write(module, image);
    {
        std::ofstream output(output_path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(image.data()),
                     static_cast<std::streamsize>(image.size()));
        if (!output) {
            std::cerr << "cannot write " << output_path << '\n';
            return false;
        }
    }

    cora::cir::Module loaded;
    {
        std::ifstream input(output_path, std::ios::binary);
        if (!input) {
            std::cerr << "cannot reopen " << output_path << '\n';
            return false;
        }
        cora::cir::Reader::read(loaded, input);
    }

    std::vector<std::byte> reloaded;
    cora::cir::Writer::write(loaded, reloaded);
    if (reloaded != image) {
        std::cerr << output_path << ": roundtrip bytes changed\n";
        return false;
    }

    std::cout << "; " << source_path.filename().string() << " -> "
              << output_path << " (" << image.size() << " bytes, "
              << module.chunks.size() << " chunks, roundtrip ok)\n";
    cora::cir::Printer::print(loaded, std::cout);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::vector<std::filesystem::path> inputs;
        if (argc > 1) {
            for (int index = 1; index < argc; ++index) {
                inputs.emplace_back(argv[index]);
            }
        } else {
            inputs.emplace_back(std::filesystem::path(CORA_EXAMPLES_DIR) /
                                "calc.cora");
            inputs.emplace_back(std::filesystem::path(CORA_EXAMPLES_DIR) /
                                "main.cora");
        }

        const std::filesystem::path output_dir(CORA_CIR_OUTPUT_DIR);
        std::error_code error_code;
        std::filesystem::create_directories(output_dir, error_code);
        if (error_code) {
            std::cerr << "cannot create " << output_dir << ": "
                      << error_code.message() << '\n';
            return 1;
        }

        bool ok = true;
        for (const std::filesystem::path& input : inputs) {
            std::filesystem::path output = output_dir / input.filename();
            output.replace_extension(".cir");
            try {
                ok = process(input, output) && ok;
            } catch (const std::exception& error) {
                std::cerr << input << ": " << error.what() << '\n';
                ok = false;
            }
        }
        return ok ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "fatal: " << error.what() << '\n';
        return 1;
    }
}
