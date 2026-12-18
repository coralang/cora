/**
 * @file pipeline.test.cpp
 * @brief End-to-end front-end regression tests: parser, AstGen, Sema, and AIR.
 */

#include <Cora/AIR/Printer.h>
#include <Cora/AIR/Verifier.h>
#include <Cora/AST/AST.h>
#include <Cora/AstGen/AstGen.h>
#include <Cora/CIR/CIR.h>
#include <Cora/CIR/Views.h>
#include <Cora/Parser/Parser.h>
#include <Cora/Sema/Sema.h>
#include <Cora/Support/InternPool.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

/// @brief Source exercising two functions, parameters, a call, a missing
///        semicolon, an `if`, comparisons, and returns.
constexpr std::string_view c_pipeline_source = R"(
func add(a: u32, b: u32) -> u32 {
    return a + b;
}

func main() -> u32 {
    result := add(5, 3)

    if (result != 8) {
        return 1;
    }

    return 0;
}
)";

}  // namespace

TEST_CASE("source.cora pipeline produces verified AIR", "[pipeline][sema]") {
    cora::parser::Parser parser(c_pipeline_source);
    const cora::ast::AST& ast = parser.parse();
    REQUIRE_FALSE(ast.hasErrors());

    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    REQUIRE(module.decls.size() == 2);
    REQUIRE(module.chunks.size() == 2);

    // `:=` declarations are mutable; parameters are immutable; all Alloca
    // records carry their explicit flag word.
    const cora::cir::Chunk& main_chunk = module.chunks[1];
    bool found_result = false;
    for (std::size_t index = 0; index < main_chunk.op.size(); ++index) {
        if (main_chunk.op[index] != cora::cir::Op::Alloca) {
            continue;
        }
        const cora::cir::AllocaView view =
            cora::cir::viewAlloca(main_chunk, static_cast<cora::cir::Ref>(index));
        if (main_chunk.strings.at(view.name) == "result") {
            found_result = true;
            REQUIRE((view.flags & cora::cir::ALLOCA_MUTABLE) != 0);
            REQUIRE(view.type == cora::cir::VOID_REF);
        }
    }
    REQUIRE(found_result);

    cora::support::InternPool pool;
    const std::array<cora::sema::SourceModule, 1> modules{
        cora::sema::SourceModule{"source", &module, "source.cora"}};
    const cora::sema::Result analysis = cora::sema::analyze(modules, pool);

    for (const cora::sema::Diagnostic& diagnostic : analysis.diagnostics) {
        INFO(diagnostic.line << ':' << diagnostic.column << ' '
                             << diagnostic.message);
        REQUIRE(diagnostic.severity != cora::sema::Severity::Error);
    }
    REQUIRE(analysis.ok());
    REQUIRE(analysis.errorCount() == 0);
    REQUIRE(analysis.module.functions.size() == 2);
    REQUIRE(analysis.module.functions[0].name == "add");
    REQUIRE(analysis.module.functions[1].name == "main");

    const std::vector<std::string> problems =
        cora::air::Verifier::verify(analysis.module, pool);
    REQUIRE(problems.empty());

    std::ostringstream out;
    cora::air::Printer::print(analysis.module, pool, out);
    const std::string text = out.str();
    REQUIRE(text.find("func add") != std::string::npos);
    REQUIRE(text.find("func main") != std::string::npos);
    REQUIRE(text.find("add(copy _") != std::string::npos);
    REQUIRE(text.find("@add(const 5_u32, const 3_u32)") != std::string::npos);
    REQUIRE(text.find("ne(copy _") != std::string::npos);
    REQUIRE(text.find("const 8_u32") != std::string::npos);
    REQUIRE(text.find("const 1_u32") != std::string::npos);
    REQUIRE(text.find("const 0_u32") != std::string::npos);
}
