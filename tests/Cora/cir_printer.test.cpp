/**
 * @file cir_printer.test.cpp
 * @brief Tests for the human-readable CIR instruction renderer.
 */

#include <Cora/AST/AST.h>
#include <Cora/AstGen/AstGen.h>
#include <Cora/CIR/CIR.h>
#include <Cora/CIR/Printer.h>
#include <Cora/Parser/Parser.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using cora::cir::Chunk;
using cora::cir::InstData;
using cora::cir::Op;
using cora::cir::Ref;

/// @brief Returns the rendered instruction without the trailing source suffix.
[[nodiscard]] std::string body(const Chunk& chunk, Ref ref) {
    std::string text = cora::cir::Printer::instruction(chunk, ref);
    const std::size_t suffix = text.find("  ; src+");
    if (suffix != std::string::npos) {
        text.erase(suffix);
    }
    return text;
}

}  // namespace

TEST_CASE("CIR printer renders structured aggregate and type instructions",
          "[cir][printer]") {
    Chunk chunk;
    const cora::cir::StringRef x_name = chunk.strings.intern("x");
    const cora::cir::StringRef y_name = chunk.strings.intern("y");
    const cora::cir::StringRef u32_name = chunk.strings.intern("u32");
    const cora::cir::StringRef i32_name = chunk.strings.intern("i32");

    const Ref u32_type = chunk.emit(Op::TypeName, u32_name, 3, 4);
    const Ref i32_type = chunk.emit(Op::TypeName, i32_name, 3, 5);

    const auto field_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(),
                       {6U, x_name, u32_type, cora::cir::VOID_REF, y_name,
                        i32_type, cora::cir::ONE_REF});
    const Ref struct_type = chunk.emit(Op::StructType, field_offset, 0, 10);
    const Ref value = chunk.emit(Op::IntLiteral, 7, 0, 11);

    const auto init_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(),
                       {4U, x_name, value, y_name, value});
    const Ref init =
        chunk.emit(Op::StructInit, struct_type, init_offset, 12);

    const auto tuple_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {2U, value, value});
    const Ref tuple = chunk.emit(Op::TupleInit, struct_type, tuple_offset, 13);

    const Ref ptr = chunk.emit(Op::PtrType, struct_type, 0, 14);
    const Ref const_ptr = chunk.emit(Op::ConstPtrType, struct_type, 0, 15);
    const Ref ref_type = chunk.emit(Op::RefType, struct_type, 0, 16);
    const Ref ref_mut = chunk.emit(Op::RefMutType, struct_type, 0, 17);
    const Ref array = chunk.emit(Op::ArrayType, u32_type, value, 18);

    const auto fn_params = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {2U, u32_type, struct_type});
    const Ref fn_type = chunk.emit(Op::FnType, u32_type, fn_params, 19);

    REQUIRE(body(chunk, u32_type) == "%0 = TypeName \"u32\"");
    REQUIRE(body(chunk, struct_type) ==
            "%2 = StructType {\"x\": %0, \"y\": %1 = 1}");
    REQUIRE(body(chunk, init) ==
            "%4 = StructInit type=%2 {\"x\": %3, \"y\": %3}");
    REQUIRE(body(chunk, tuple) ==
            "%5 = TupleInit type=%2 values=[%3, %3]");
    REQUIRE(body(chunk, ptr) == "%6 = PtrType of %2");
    REQUIRE(body(chunk, const_ptr) == "%7 = ConstPtrType of %2");
    REQUIRE(body(chunk, ref_type) == "%8 = RefType of %2");
    REQUIRE(body(chunk, ref_mut) == "%9 = RefMutType of %2");
    REQUIRE(body(chunk, array) == "%10 = ArrayType [%0; %3]");
    REQUIRE(body(chunk, fn_type) ==
            "%11 = FnType ret=%0 params=[%0, %2]");
}

TEST_CASE("CIR printer decodes alloca flags and inc/dec forms",
          "[cir][printer]") {
    Chunk chunk;
    const cora::cir::StringRef counter = chunk.strings.intern("counter");
    const auto const_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(),
                       {counter, cora::cir::ALLOCA_CONST});
    const Ref const_alloca =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, const_offset, 0);

    const auto mut_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(),
                       {counter, cora::cir::ALLOCA_MUTABLE});
    const Ref mut_alloca =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, mut_offset, 1);

    const auto unknown_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(),
                       {counter, cora::cir::ALLOCA_CONST | 0x10U});
    const Ref unknown_alloca =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, unknown_offset, 2);

    const Ref prefix_inc = chunk.emit(Op::IncDec, mut_alloca, 0, 3);
    const Ref postfix_inc = chunk.emit(
        Op::IncDec, mut_alloca, cora::cir::INCDEC_POSTFIX, 4);
    const Ref prefix_dec = chunk.emit(
        Op::IncDec, mut_alloca, cora::cir::INCDEC_DECREMENT, 5);
    const Ref postfix_dec = chunk.emit(
        Op::IncDec, mut_alloca,
        cora::cir::INCDEC_POSTFIX | cora::cir::INCDEC_DECREMENT, 6);
    const Ref unknown_inc = chunk.emit(
        Op::IncDec, mut_alloca,
        cora::cir::INCDEC_POSTFIX | 0x10U, 7);

    REQUIRE(body(chunk, const_alloca) ==
            "%0 = Alloca type=void name=\"counter\" flags=const");
    REQUIRE(body(chunk, mut_alloca) ==
            "%1 = Alloca type=void name=\"counter\" flags=mut");
    REQUIRE(body(chunk, unknown_alloca) ==
            "%2 = Alloca type=void name=\"counter\" flags=const|16");
    REQUIRE(body(chunk, prefix_inc) == "%3 = IncDec ++%1");
    REQUIRE(body(chunk, postfix_inc) == "%4 = IncDec %1++");
    REQUIRE(body(chunk, prefix_dec) == "%5 = IncDec --%1");
    REQUIRE(body(chunk, postfix_dec) == "%6 = IncDec %1--");
    REQUIRE(body(chunk, unknown_inc) == "%7 = IncDec %1++ (flags=16)");
}

TEST_CASE("CIR printer renders slicing, loops, and misc instructions",
          "[cir][printer]") {
    Chunk chunk;
    const cora::cir::StringRef unsupported_text =
        chunk.strings.intern("not supported");
    const cora::cir::StringRef field = chunk.strings.intern("field");
    const Ref base = chunk.emit(Op::Alloca, cora::cir::VOID_REF, 0, 0);
    const Ref low = chunk.emit(Op::IntLiteral, 1, 0, 1);
    const Ref high = chunk.emit(Op::IntLiteral, 4, 0, 2);

    const auto slice_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {low, high});
    const Ref slice = chunk.emit(Op::Slice, base, slice_offset, 3);

    const Ref unsupported = chunk.emit(
        Op::Unsupported, unsupported_text, 13, 4);
    const Ref typed = chunk.emit(Op::Typed, low, base, 5);
    const Ref comptime = chunk.emit(Op::Comptime, base, high, 6);
    const Ref field_access = chunk.emit(Op::FieldAccess, base, field, 7);
    const Ref intrinsic = chunk.emit(Op::IntrinsicCall, 42, slice_offset, 8);
    const Ref cond = chunk.emit(Op::CondBr, low, slice_offset, 9);
    const Ref forin = chunk.emit(Op::ForIn, slice_offset, 0, 10);

    REQUIRE(body(chunk, slice) == "%3 = Slice %0[%1..%2]");
    REQUIRE(body(chunk, unsupported) ==
            "%4 = Unsupported \"not supported\"");
    REQUIRE(body(chunk, typed) == "%5 = Typed %1 : %0");
    REQUIRE(body(chunk, comptime) == "%6 = Comptime stmts=%0 value=%2");
    REQUIRE(body(chunk, field_access) == "%7 = FieldAccess %0.\"field\"");
    REQUIRE(body(chunk, intrinsic) == "%8 = IntrinsicCall #42(%1, %2)");
    REQUIRE(body(chunk, cond) == "%9 = CondBr %1 ? %1 : %2");
    REQUIRE(body(chunk, forin) ==
            "%10 = ForIn iterable=%1 binding=%2 body=0");
}

TEST_CASE("CIR printer escapes text and tolerates invalid operands",
          "[cir][printer]") {
    Chunk chunk;
    constexpr std::string_view raw = "quote\"slash\\line\n\ttab\x01";
    const cora::cir::StringRef text = chunk.strings.intern(raw);
    const Ref string_lit = chunk.emit(
        Op::StringLiteral, text, static_cast<std::uint32_t>(raw.size()), 0);
    const Ref empty_lit = chunk.emit(Op::StringLiteral, cora::cir::NO_STRING, 0, 1);
    const Ref bad_lit = chunk.emit(Op::StringLiteral, text, 3, 2);
    const Ref decl_ref = chunk.emit(Op::DeclRef, 0xFFFFU, cora::cir::NO_IMPORT, 3);

    const Ref newline = chunk.emit(Op::CharLiteral, '\n', 0, 4);
    const Ref quote = chunk.emit(Op::CharLiteral, '\'', 0, 5);
    const Ref backslash = chunk.emit(Op::CharLiteral, '\\', 0, 6);
    const Ref control = chunk.emit(Op::CharLiteral, 0x1F, 0, 7);
    const Ref unicode = chunk.emit(Op::CharLiteral, 0x1F600, 0, 8);
    const Ref letter = chunk.emit(Op::CharLiteral, 'a', 0, 9);

    REQUIRE(body(chunk, string_lit) ==
            "%0 = StringLiteral \"quote\\\"slash\\\\line\\n\\ttab\\x01\"");
    REQUIRE(body(chunk, empty_lit) == "%1 = StringLiteral \"\"");
    REQUIRE(body(chunk, bad_lit) == "%2 = StringLiteral \"<invalid>\"");
    REQUIRE(body(chunk, decl_ref) == "%3 = DeclRef \"<invalid>\"");
    REQUIRE(body(chunk, newline) == "%4 = CharLiteral '\\n'");
    REQUIRE(body(chunk, quote) == "%5 = CharLiteral '\\''");
    REQUIRE(body(chunk, backslash) == "%6 = CharLiteral '\\\\'");
    REQUIRE(body(chunk, control) == "%7 = CharLiteral '\\x1f'");
    REQUIRE(body(chunk, unicode) == "%8 = CharLiteral '\\u{1f600}'");
    REQUIRE(body(chunk, letter) == "%9 = CharLiteral 'a'");
    REQUIRE(cora::cir::Printer::instruction(chunk, 9999) ==
            "%9999 = Invalid");

    // Out-of-range extras and continuation offsets render safely.
    const Ref bad_alloca = chunk.emit(Op::Alloca, cora::cir::VOID_REF, 9999, 10);
    const Ref bad_struct = chunk.emit(Op::StructInit, cora::cir::VOID_REF, 9999, 11);
    const Ref bad_struct_type = chunk.emit(Op::StructType, 9999, 0, 12);
    const Ref bad_slice = chunk.emit(Op::Slice, cora::cir::VOID_REF, 9999, 13);
    const Ref bad_block = chunk.emit(Op::Block, 9999, 0, 14);
    const Ref bad_call = chunk.emit(Op::Call, cora::cir::VOID_REF, 9999, 15);
    const Ref bad_forin = chunk.emit(Op::ForIn, 9999, 0, 16);
    const Ref bad_fn = chunk.emit(Op::FnType, cora::cir::VOID_REF, 9999, 17);
    for (const Ref ref : {bad_alloca, bad_struct, bad_struct_type, bad_slice,
                          bad_block, bad_call, bad_forin, bad_fn}) {
        REQUIRE_NOTHROW(cora::cir::Printer::instruction(chunk, ref));
    }
}

TEST_CASE("CIR printer renders source.cora instructions readably",
          "[cir][printer]") {
    constexpr std::string_view source = R"(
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
    cora::parser::Parser parser(source);
    const cora::ast::AST& ast = parser.parse();
    REQUIRE_FALSE(ast.hasErrors());

    cora::cir::Module module;
    cora::AstGen generator(ast, module);
    generator.generate();

    const Chunk& add_chunk = module.chunks[0];
    const Chunk& main_chunk = module.chunks[1];

    REQUIRE(body(add_chunk, 12) ==
            "%12 = Function \"add\" ret=%0 params=[%2 \"a\": %1, %5 \"b\": %4] "
            "body=%11");
    REQUIRE(body(main_chunk, 1) ==
            "%1 = Alloca type=void name=\"result\" flags=mut");
    REQUIRE(body(main_chunk, 5) == "%5 = Call %2(%3, %4)");
    REQUIRE(body(main_chunk, 14) == "%14 = CondBr %9 ? %12 : %13");
    REQUIRE(body(main_chunk, 18) ==
            "%18 = Function \"main\" ret=%0 params=[] body=%17");

    std::ostringstream out;
    cora::cir::Printer::print(module, out);
    const std::string printed = out.str();
    REQUIRE(printed.find("decl [0] function add chunk=0") !=
            std::string::npos);
    REQUIRE(printed.find("flags=mut") != std::string::npos);
    REQUIRE(printed.find("flags=2") == std::string::npos);
}

TEST_CASE("CIR printer includes declaration visibility and owner metadata",
          "[cir][printer]") {
    cora::cir::Module module;
    cora::cir::Decl method;
    method.name = "draw";
    method.owner = "Widget";
    method.kind = cora::cir::DeclKind::Function;
    method.is_export = true;
    method.is_extern = true;
    module.decls.push_back(method);

    cora::cir::Decl constant;
    constant.name = "limit";
    constant.kind = cora::cir::DeclKind::Comptime;
    module.decls.push_back(constant);

    std::ostringstream out;
    cora::cir::Printer::print(module, out);
    const std::string printed = out.str();
    REQUIRE(printed.find("decl [0] function pub extern Widget::draw") !=
            std::string::npos);
    REQUIRE(printed.find("decl [1] comptime limit") != std::string::npos);
}
