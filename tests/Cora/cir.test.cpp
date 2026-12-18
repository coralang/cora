/**
 * @file cir.test.cpp
 * @brief Front-end smoke tests: AST shape, AstGen output, CIR printer, and
 *        serialization roundtrips.
 */

#include <Cora/AST/AST.h>
#include <Cora/AST/Printer.h>
#include <Cora/AstGen/AstGen.h>
#include <Cora/CIR/CIR.h>
#include <Cora/CIR/Printer.h>
#include <Cora/CIR/Reader.h>
#include <Cora/CIR/Views.h>
#include <Cora/CIR/Writer.h>
#include <Cora/Parser/Parser.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

/// @brief Small source exercising functions, locals, calls, and a return.
constexpr std::string_view c_source = R"(
func add(a: i32, b: i32) -> i32 {
    return a + b;
}

func main() {
    x : i32 = 1;
    return;
}
)";

/**
 * @brief Parses `c_source` into an owning tree.
 *
 * @return Parsed tree.
 */
[[nodiscard]] cora::ast::AST parseSample() {
    cora::parser::Parser parser(c_source);
    (void)parser.parse();
    return parser.ast();
}

}  // namespace

TEST_CASE("parser produces a root and top-level declarations", "[ast]") {
    const cora::ast::AST ast = parseSample();

    REQUIRE_FALSE(ast.hasErrors());
    REQUIRE(ast.root != cora::ast::Node::Null);
    REQUIRE(ast.decls.size() == 2);
    REQUIRE(ast.tag(ast.root) == cora::ast::Node::Tag::Root);
    REQUIRE(ast.nodeCount() > 0);
    REQUIRE(ast.tokenCount() > 0);
    REQUIRE(ast.tokenText(0) == "func");
}

TEST_CASE("AST printer renders node tags and names", "[ast][printer]") {
    const cora::ast::AST ast = parseSample();
    std::ostringstream out;
    ast.dump(out);

    const std::string text = out.str();
    REQUIRE(text.find("Root") != std::string::npos);
    REQUIRE(text.find("FnDecl") != std::string::npos);
    REQUIRE(text.find("add") != std::string::npos);
}

TEST_CASE("AstGen lowers one chunk per function body", "[cir]") {
    const cora::ast::AST ast = parseSample();
    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    REQUIRE(module.decls.size() == 2);
    REQUIRE(module.chunks.size() == 2);
    REQUIRE(module.decls[0].name == "add");
    REQUIRE(module.decls[0].chunk_index == 0);
    REQUIRE(module.decls[1].chunk_index == 1);

    for (const cora::cir::Chunk& chunk : module.chunks) {
        REQUIRE(chunk.op.size() == chunk.data.size());
        REQUIRE(chunk.op.size() == chunk.src.size());
        REQUIRE_FALSE(chunk.op.empty());
        REQUIRE(chunk.op.back() == cora::cir::Op::Function);
    }

    const cora::cir::Chunk& add = module.chunks[0];
    const cora::cir::FunctionView fn =
        cora::cir::viewFunction(add, add.op.size() - 1);
    REQUIRE(fn.name != 0);
    REQUIRE(add.strings.at(fn.name) == "add");
}

TEST_CASE("CIR printer renders declarations and instructions",
          "[cir][printer]") {
    const cora::ast::AST ast = parseSample();
    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    std::ostringstream out;
    cora::cir::Printer::print(module, out);
    const std::string text = out.str();

    REQUIRE(text.find("func add(a: i32, b: i32) -> i32") != std::string::npos);
    REQUIRE(text.find(" = add(") != std::string::npos);
    REQUIRE(text.find("func main() -> void") != std::string::npos);
}

TEST_CASE("CIR images roundtrip through Writer and Reader",
          "[cir][serialize]") {
    const cora::ast::AST ast = parseSample();
    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    std::vector<std::byte> image;
    cora::cir::Writer::write(module, image);
    REQUIRE(image.size() > 52);

    cora::cir::Module loaded;
    cora::cir::Reader::read(loaded, image);
    REQUIRE(loaded.decls.size() == module.decls.size());
    REQUIRE(loaded.chunks.size() == module.chunks.size());
    REQUIRE(loaded.decls[0].name == "add");
    REQUIRE(loaded.chunks[0].op.size() == module.chunks[0].op.size());
    REQUIRE(loaded.chunks[0].strings.at(0) == module.chunks[0].strings.at(0));

    std::vector<std::byte> reloaded;
    cora::cir::Writer::write(loaded, reloaded);
    REQUIRE(reloaded == image);
}

TEST_CASE("CIR Reader rejects a corrupted payload", "[cir][serialize]") {
    const cora::ast::AST ast = parseSample();
    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    std::vector<std::byte> image;
    cora::cir::Writer::write(module, image);
    REQUIRE(image.size() > 60);
    image.back() =
        static_cast<std::byte>(static_cast<unsigned>(image.back()) ^ 0x5Au);

    cora::cir::Module loaded;
    REQUIRE_THROWS_AS(cora::cir::Reader::read(loaded, image),
                      std::runtime_error);
}

TEST_CASE("Reader preserves Invalid placeholder instructions",
          "[cir][serialize]") {
    cora::cir::Module module;
    module.line_starts.push_back(0);
    cora::cir::Chunk chunk;
    (void)chunk.emit(cora::cir::Op::Invalid, 0, 0, 0);
    module.chunks.push_back(std::move(chunk));

    std::vector<std::byte> image;
    cora::cir::Writer::write(module, image);

    cora::cir::Module loaded;
    cora::cir::Reader::read(loaded, image);
    REQUIRE(loaded.chunks.size() == 1);
    REQUIRE(loaded.chunks[0].op.size() == 1);
    REQUIRE(loaded.chunks[0].op[0] == cora::cir::Op::Invalid);
}

TEST_CASE("Empty strings roundtrip through the implicit empty reference",
          "[cir][serialize]") {
    constexpr std::string_view source = R"(
func main() {
    value := "";
    return;
}
)";
    cora::parser::Parser parser(source);
    const cora::ast::AST& ast = parser.parse();
    REQUIRE_FALSE(ast.hasErrors());

    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    const cora::cir::Chunk& chunk = module.chunks.front();
    bool found_empty = false;
    for (std::size_t index = 0; index < chunk.op.size(); ++index) {
        if (chunk.op[index] == cora::cir::Op::StringLiteral) {
            REQUIRE(chunk.data[index].a == cora::cir::NO_STRING);
            REQUIRE(chunk.data[index].b == 0);
            found_empty = true;
        }
    }
    REQUIRE(found_empty);

    std::vector<std::byte> image;
    cora::cir::Writer::write(module, image);

    cora::cir::Module loaded;
    cora::cir::Reader::read(loaded, image);
    const cora::cir::Chunk& reloaded = loaded.chunks.front();
    for (std::size_t index = 0; index < reloaded.op.size(); ++index) {
        if (reloaded.op[index] == cora::cir::Op::StringLiteral) {
            REQUIRE(reloaded.data[index].a == cora::cir::NO_STRING);
            REQUIRE(reloaded.strings.at(reloaded.data[index].a).empty());
        }
    }
}

TEST_CASE("Logical operators lower to a short-circuit guard", "[astgen]") {
    constexpr std::string_view source = R"(
func main() {
    value := true && false;
    return;
}
)";
    cora::parser::Parser parser(source);
    const cora::ast::AST& ast = parser.parse();
    REQUIRE_FALSE(ast.hasErrors());

    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    const cora::cir::Chunk& chunk = module.chunks.front();
    std::size_t cond_br = 0;
    std::size_t plain_and = 0;
    for (const cora::cir::Op op : chunk.op) {
        cond_br += op == cora::cir::Op::CondBr ? 1 : 0;
        plain_and += op == cora::cir::Op::And ? 1 : 0;
    }
    REQUIRE(cond_br == 1);
    REQUIRE(plain_and == 0);
}

TEST_CASE("break runs active defers before leaving the loop", "[astgen]") {
    constexpr std::string_view source = R"(
func main() {
    while (true) {
        defer helper();
        break;
    }
}
)";
    cora::parser::Parser parser(source);
    const cora::ast::AST& ast = parser.parse();
    REQUIRE_FALSE(ast.hasErrors());

    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    const cora::cir::Chunk& chunk = module.chunks.front();
    std::size_t break_index = 0;
    bool found_break = false;
    for (std::size_t index = 0; index < chunk.op.size(); ++index) {
        if (chunk.op[index] == cora::cir::Op::Break) {
            break_index = index;
            found_break = true;
            break;
        }
    }
    REQUIRE(found_break);
    REQUIRE(break_index > 0);
    REQUIRE(chunk.op[break_index - 1] == cora::cir::Op::RunDefer);
}
