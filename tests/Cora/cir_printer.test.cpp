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
#include <initializer_list>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace {

using cora::cir::Chunk;
using cora::cir::Op;
using cora::cir::Ref;
using cora::cir::StringRef;

/// @brief Returns the single-line diagnostic rendering of an instruction.
[[nodiscard]] std::string body(const Chunk& chunk, Ref ref) {
    return cora::cir::Printer::instruction(chunk, ref);
}

/// @brief Appends a length-prefixed reference list to `chunk.extra`.
[[nodiscard]] std::uint32_t appendRefs(Chunk& chunk,
                                       std::initializer_list<Ref> refs) {
    const auto offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.push_back(static_cast<std::uint32_t>(refs.size()));
    chunk.extra.insert(chunk.extra.end(), refs.begin(), refs.end());
    return offset;
}

}  // namespace

TEST_CASE("CIR printer renders structured aggregate and type instructions",
          "[cir][printer]") {
    Chunk chunk;
    const StringRef x_name = chunk.strings.intern("x");
    const StringRef y_name = chunk.strings.intern("y");
    const StringRef u32_name = chunk.strings.intern("u32");
    const StringRef i32_name = chunk.strings.intern("i32");

    const Ref u32_type = chunk.emit(Op::TypeName, u32_name, 3, 4);
    const Ref i32_type = chunk.emit(Op::TypeName, i32_name, 3, 5);

    const auto field_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(),
                       {6U, x_name, u32_type, cora::cir::VOID_REF, y_name,
                        i32_type, cora::cir::ONE_REF});
    const Ref struct_type = chunk.emit(Op::StructType, field_offset, 0, 10);
    const Ref value = chunk.emit(Op::IntLiteral, 7, 0, 11);

    const auto init_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {4U, x_name, value, y_name, value});
    const Ref init = chunk.emit(Op::StructInit, struct_type, init_offset, 12);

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

    REQUIRE(body(chunk, u32_type) == "%0 = type(u32)");
    REQUIRE(body(chunk, struct_type) ==
            "%2 = type(struct {x: u32, y: i32 = 1})");
    REQUIRE(body(chunk, init) ==
            "%4 = struct_init(struct {x: u32, y: i32 = 1}, "
            "{x: %3, y: %3})");
    REQUIRE(body(chunk, tuple) ==
            "%5 = tuple_init(struct {x: u32, y: i32 = 1}, {%3, %3})");
    REQUIRE(body(chunk, ptr) == "%6 = type(*struct {x: u32, y: i32 = 1})");
    REQUIRE(body(chunk, const_ptr) ==
            "%7 = type(*const struct {x: u32, y: i32 = 1})");
    REQUIRE(body(chunk, ref_type) == "%8 = type(&struct {x: u32, y: i32 = 1})");
    REQUIRE(body(chunk, ref_mut) ==
            "%9 = type(&mut struct {x: u32, y: i32 = 1})");
    REQUIRE(body(chunk, array) == "%10 = type([u32; 7])");
    REQUIRE(body(chunk, fn_type) ==
            "%11 = type(fn(u32, struct {x: u32, y: i32 = 1}) -> u32)");
}

TEST_CASE("CIR printer decodes alloca flags and inc/dec forms",
          "[cir][printer]") {
    Chunk chunk;
    const StringRef counter = chunk.strings.intern("counter");
    const auto const_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {counter, cora::cir::ALLOCA_CONST});
    const Ref const_alloca =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, const_offset, 0);

    const auto mut_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {counter, cora::cir::ALLOCA_MUTABLE});
    const Ref mut_alloca =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, mut_offset, 1);

    const auto unknown_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(),
                       {counter, cora::cir::ALLOCA_CONST | 0x10U});
    const Ref unknown_alloca =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, unknown_offset, 2);

    const Ref prefix_inc = chunk.emit(Op::IncDec, mut_alloca, 0, 3);
    const Ref postfix_inc =
        chunk.emit(Op::IncDec, mut_alloca, cora::cir::INCDEC_POSTFIX, 4);
    const Ref prefix_dec =
        chunk.emit(Op::IncDec, mut_alloca, cora::cir::INCDEC_DECREMENT, 5);
    const Ref postfix_dec =
        chunk.emit(Op::IncDec, mut_alloca,
                   cora::cir::INCDEC_POSTFIX | cora::cir::INCDEC_DECREMENT, 6);
    const Ref unknown_inc = chunk.emit(Op::IncDec, mut_alloca,
                                       cora::cir::INCDEC_POSTFIX | 0x10U, 7);

    REQUIRE(body(chunk, const_alloca) ==
            "%0 = alloca(\"counter\", void, const)");
    REQUIRE(body(chunk, mut_alloca) == "%1 = alloca(\"counter\", void, mut)");
    REQUIRE(body(chunk, unknown_alloca) ==
            "%2 = alloca(\"counter\", void, const, flags=16)");
    REQUIRE(body(chunk, prefix_inc) == "%3 = inc(%1)");
    REQUIRE(body(chunk, postfix_inc) == "%4 = post_inc(%1)");
    REQUIRE(body(chunk, prefix_dec) == "%5 = dec(%1)");
    REQUIRE(body(chunk, postfix_dec) == "%6 = post_dec(%1)");
    REQUIRE(body(chunk, unknown_inc) == "%7 = post_inc(%1, flags=16)");
}

TEST_CASE("CIR printer renders slicing, loops, and misc instructions",
          "[cir][printer]") {
    Chunk chunk;
    const StringRef unsupported_text = chunk.strings.intern("not supported");
    const StringRef field = chunk.strings.intern("field");
    const StringRef buffer = chunk.strings.intern("buffer");

    const auto base_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {buffer, cora::cir::ALLOCA_MUTABLE});
    const Ref base =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, base_offset, 0);
    const Ref low = chunk.emit(Op::IntLiteral, 1, 0, 1);
    const Ref high = chunk.emit(Op::IntLiteral, 4, 0, 2);

    const auto slice_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {low, high});
    const Ref slice = chunk.emit(Op::Slice, base, slice_offset, 3);

    const Ref unsupported =
        chunk.emit(Op::Unsupported, unsupported_text, 13, 4);
    const Ref typed = chunk.emit(Op::Typed, low, base, 5);
    const Ref comptime = chunk.emit(Op::Comptime, base, high, 6);
    const Ref field_access = chunk.emit(Op::FieldAccess, base, field, 7);

    const auto args_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {2U, low, high});
    const Ref intrinsic = chunk.emit(Op::IntrinsicCall, 42, args_offset, 8);
    const Ref cond = chunk.emit(Op::CondBr, low, slice_offset, 9);

    const auto forin_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.insert(chunk.extra.end(), {3U, low, high, base});
    const Ref forin = chunk.emit(Op::ForIn, forin_offset, 0, 10);

    REQUIRE(body(chunk, base) == "%0 = alloca(\"buffer\", void, mut)");
    REQUIRE(body(chunk, slice) == "%3 = slice(%0, %1, %2)");
    REQUIRE(body(chunk, unsupported) == "%4 = unsupported(\"not supported\")");
    REQUIRE(body(chunk, typed) == "%5 = as(%1, %0)");
    REQUIRE(body(chunk, comptime) == "%6 = comptime(stmts=%0, value=%2)");
    REQUIRE(body(chunk, field_access) == "%7 = field_access(%0, \"field\")");
    REQUIRE(body(chunk, intrinsic) == "%8 = intrinsic_call(#42, %1, %2)");
    REQUIRE(body(chunk, cond) == "%9 = condbr(%1, %1, %2)");
    REQUIRE(body(chunk, forin) == "%10 = for_in(%1, binding=%2, body=%0)");
}

TEST_CASE("CIR printer escapes text and tolerates invalid operands",
          "[cir][printer]") {
    Chunk chunk;
    constexpr std::string_view raw = "quote\"slash\\line\n\ttab\x01";
    const StringRef text = chunk.strings.intern(raw);
    const Ref string_lit = chunk.emit(
        Op::StringLiteral, text, static_cast<std::uint32_t>(raw.size()), 0);
    const Ref empty_lit =
        chunk.emit(Op::StringLiteral, cora::cir::NO_STRING, 0, 1);
    const Ref bad_lit = chunk.emit(Op::StringLiteral, text, 3, 2);
    const Ref decl_ref =
        chunk.emit(Op::DeclRef, 0xFFFFU, cora::cir::NO_IMPORT, 3);

    const Ref newline = chunk.emit(Op::CharLiteral, '\n', 0, 4);
    const Ref quote = chunk.emit(Op::CharLiteral, '\'', 0, 5);
    const Ref backslash = chunk.emit(Op::CharLiteral, '\\', 0, 6);
    const Ref control = chunk.emit(Op::CharLiteral, 0x1F, 0, 7);
    const Ref unicode = chunk.emit(Op::CharLiteral, 0x1F600, 0, 8);
    const Ref letter = chunk.emit(Op::CharLiteral, 'a', 0, 9);

    REQUIRE(body(chunk, string_lit) ==
            "%0 = str(\"quote\\\"slash\\\\line\\n\\ttab\\x01\")");
    REQUIRE(body(chunk, empty_lit) == "%1 = str(\"\")");
    REQUIRE(body(chunk, bad_lit) == "%2 = str(\"<invalid>\")");
    REQUIRE(body(chunk, decl_ref) == "%3 = decl_ref(\"<invalid>\")");
    REQUIRE(body(chunk, newline) == "%4 = char('\\n')");
    REQUIRE(body(chunk, quote) == "%5 = char('\\'')");
    REQUIRE(body(chunk, backslash) == "%6 = char('\\\\')");
    REQUIRE(body(chunk, control) == "%7 = char('\\x1f')");
    REQUIRE(body(chunk, unicode) == "%8 = char('\\u{1f600}')");
    REQUIRE(body(chunk, letter) == "%9 = char('a')");
    REQUIRE(cora::cir::Printer::instruction(chunk, 9999) == "%9999 = Invalid");

    // Out-of-range extras and continuation offsets render safely.
    const Ref bad_alloca =
        chunk.emit(Op::Alloca, cora::cir::VOID_REF, 9999, 10);
    const Ref bad_struct =
        chunk.emit(Op::StructInit, cora::cir::VOID_REF, 9999, 11);
    const Ref bad_struct_type = chunk.emit(Op::StructType, 9999, 0, 12);
    const Ref bad_slice = chunk.emit(Op::Slice, cora::cir::VOID_REF, 9999, 13);
    const Ref bad_block = chunk.emit(Op::Block, 9999, 0, 14);
    const Ref bad_call = chunk.emit(Op::Call, cora::cir::VOID_REF, 9999, 15);
    const Ref bad_forin = chunk.emit(Op::ForIn, 9999, 0, 16);
    const Ref bad_fn = chunk.emit(Op::FnType, cora::cir::VOID_REF, 9999, 17);

    REQUIRE(body(chunk, bad_alloca) == "%10 = alloca(\"<invalid>\", void)");
    REQUIRE(body(chunk, bad_struct) == "%11 = struct_init(void, <invalid>)");
    REQUIRE(body(chunk, bad_struct_type) == "%12 = type(struct <invalid>)");
    REQUIRE(body(chunk, bad_slice) == "%13 = slice(void, <invalid>)");
    REQUIRE(body(chunk, bad_block) == "%14 = block()");
    REQUIRE(body(chunk, bad_call) == "%15 = call void(<invalid>)");
    REQUIRE(body(chunk, bad_forin) == "%16 = for_in(void, body=void)");
    REQUIRE(body(chunk, bad_fn) == "%17 = type(fn(<invalid>) -> void)");

    cora::cir::Module module;
    module.chunks.push_back(std::move(chunk));
    std::ostringstream out;
    REQUIRE_NOTHROW(cora::cir::Printer::print(module, out));
    REQUIRE(out.str().find("; orphan chunk [0]") != std::string::npos);
    REQUIRE(out.str().find("<invalid>") != std::string::npos);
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
            "%12 = func(\"add\", params=[a: u32, b: u32], ret=u32, "
            "body=%11)");
    REQUIRE(body(main_chunk, 1) == "%1 = alloca(\"result\", void, mut)");
    REQUIRE(body(main_chunk, 5) == "%5 = call %2(%3, %4)");
    REQUIRE(body(main_chunk, 14) == "%14 = condbr(%9, %12, %13)");
    REQUIRE(body(main_chunk, 18) ==
            "%18 = func(\"main\", params=[], ret=u32, body=%17)");

    std::ostringstream out;
    cora::cir::Printer::print(module, out);
    const std::string printed = out.str();
    constexpr std::string_view expected = R"(func add(a: u32, b: u32) -> u32 {
    %3 = alloca("a", u32)
    %6 = alloca("b", u32)
    %7 = load(%3)
    %8 = load(%6)
    %9 = add(%7, %8)
    %10 = ret(%9)
}

func main() -> u32 {
    %1 = alloca("result", void, mut)
    %2 = decl_ref("add")
    %3 = int(5)
    %4 = int(3)
    %5 = call %2(%3, %4)
    %6 = store(%1, %5)
    %7 = load(%1)
    %8 = int(8)
    %9 = ne(%7, %8)
    %14 = condbr(%9) {
        %10 = int(1)
        %11 = ret(%10)
    } else {
    }
    %15 = int(0)
    %16 = ret(%15)
}
)";
    REQUIRE(printed == expected);
    REQUIRE(printed.find("; src+") == std::string::npos);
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
    REQUIRE(printed == "pub extern func Widget::draw;\n\ncomptime limit;\n");
}

TEST_CASE("CIR printer renders test metadata on a function header",
          "[cir][printer]") {
    Chunk chunk;
    const StringRef run_name = chunk.strings.intern("run");
    const Ref body = chunk.emit(Op::Block, appendRefs(chunk, {}), 0, 0);
    const auto fn_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.push_back(run_name);
    chunk.extra.push_back(cora::cir::VOID_REF);
    chunk.extra.push_back(0U);
    chunk.extra.push_back(body);
    (void)chunk.emit(Op::Function, fn_offset, 0, 1);

    cora::cir::Module module;
    cora::cir::Decl decl;
    decl.name = "run";
    decl.owner = "Widget";
    decl.kind = cora::cir::DeclKind::Test;
    decl.is_export = true;
    decl.chunk_index = 0;
    module.decls.push_back(decl);
    module.chunks.push_back(std::move(chunk));

    std::ostringstream out;
    cora::cir::Printer::print(module, out);
    REQUIRE(out.str() == "pub test func Widget::run() -> void {\n}\n");
}

TEST_CASE("CIR printer renders loop, for-in, comptime, and shared blocks",
          "[cir][printer]") {
    Chunk chunk;
    const StringRef u32_name = chunk.strings.intern("u32");
    const StringRef main_name = chunk.strings.intern("main");

    const Ref u32_type = chunk.emit(Op::TypeName, u32_name, 3, 0);
    const Ref five = chunk.emit(Op::IntLiteral, 5, 0, 1);
    const Ref brk = chunk.emit(Op::Break, 0, 0, 2);
    const Ref for_body = chunk.emit(Op::Block, appendRefs(chunk, {brk}), 0, 3);
    const Ref for_in = chunk.emit(
        Op::ForIn, appendRefs(chunk, {five, cora::cir::VOID_REF, for_body}), 0,
        4);

    const Ref three = chunk.emit(Op::IntLiteral, 3, 0, 5);
    const Ref comptime_body =
        chunk.emit(Op::Block, appendRefs(chunk, {three}), 0, 6);
    const Ref nine = chunk.emit(Op::IntLiteral, 9, 0, 7);
    const Ref comptime = chunk.emit(Op::Comptime, comptime_body, nine, 8);

    const Ref loop =
        chunk.emit(Op::Loop, appendRefs(chunk, {five, for_body}), 0, 9);
    const Ref body = chunk.emit(
        Op::Block, appendRefs(chunk, {for_in, loop, comptime}), 0, 10);

    const auto fn_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.push_back(main_name);
    chunk.extra.push_back(u32_type);
    chunk.extra.push_back(0U);
    chunk.extra.push_back(body);
    (void)chunk.emit(Op::Function, fn_offset, 0, 11);

    cora::cir::Module module;
    module.imports.push_back(cora::cir::Import{"std"});
    cora::cir::Decl decl;
    decl.name = "main";
    decl.kind = cora::cir::DeclKind::Function;
    decl.chunk_index = 0;
    module.decls.push_back(decl);
    module.chunks.push_back(std::move(chunk));

    std::ostringstream out;
    cora::cir::Printer::print(module, out);
    constexpr std::string_view expected = R"(import "std"

func main() -> u32 {
    %1 = int(5)
    %4 = for_in(%1) {
        %2 = break
    }
    %9 = loop(%1) {
        ; loop block %3 already shown
    }
    %7 = int(9)
    %8 = comptime(value=%7) {
        %5 = int(3)
    }
}
)";
    REQUIRE(out.str() == expected);
}

TEST_CASE("CIR printer reports cycles instead of recursing forever",
          "[cir][printer]") {
    Chunk chunk;
    const StringRef main_name = chunk.strings.intern("main");
    const auto cycle_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.push_back(1U);
    chunk.extra.push_back(0U);
    const Ref body = chunk.emit(Op::Block, cycle_offset, 0, 0);

    const auto fn_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.push_back(main_name);
    chunk.extra.push_back(cora::cir::VOID_REF);
    chunk.extra.push_back(0U);
    chunk.extra.push_back(body);
    (void)chunk.emit(Op::Function, fn_offset, 0, 1);

    cora::cir::Module module;
    cora::cir::Decl decl;
    decl.name = "main";
    decl.kind = cora::cir::DeclKind::Function;
    decl.chunk_index = 0;
    module.decls.push_back(decl);
    module.chunks.push_back(std::move(chunk));

    std::ostringstream out;
    REQUIRE_NOTHROW(cora::cir::Printer::print(module, out));
    REQUIRE(out.str() ==
            "func main() -> void {\n"
            "    ; cyclic block %0\n"
            "}\n");
}

TEST_CASE("CIR printer prints unplaced instructions and orphan chunks",
          "[cir][printer]") {
    Chunk chunk;
    const StringRef main_name = chunk.strings.intern("main");
    const StringRef dead_name = chunk.strings.intern("dead");

    const Ref body = chunk.emit(Op::Block, appendRefs(chunk, {}), 0, 0);
    const auto fn_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.push_back(main_name);
    chunk.extra.push_back(cora::cir::VOID_REF);
    chunk.extra.push_back(0U);
    chunk.extra.push_back(body);
    (void)chunk.emit(Op::Function, fn_offset, 0, 1);

    const auto dead_offset = static_cast<std::uint32_t>(chunk.extra.size());
    chunk.extra.push_back(dead_name);
    chunk.extra.push_back(cora::cir::ALLOCA_MUTABLE);
    (void)chunk.emit(Op::Alloca, cora::cir::VOID_REF, dead_offset, 2);
    (void)chunk.emit(Op::IntLiteral, 42, 0, 3);

    Chunk orphan;
    (void)orphan.emit(Op::IntLiteral, 7, 0, 0);

    cora::cir::Module module;
    cora::cir::Decl decl;
    decl.name = "main";
    decl.kind = cora::cir::DeclKind::Function;
    decl.chunk_index = 0;
    module.decls.push_back(decl);
    module.chunks.push_back(std::move(chunk));
    module.chunks.push_back(std::move(orphan));

    std::ostringstream out;
    cora::cir::Printer::print(module, out);
    constexpr std::string_view expected = R"(func main() -> void {
    ; unplaced instructions
    %2 = alloca("dead", void, mut)
    %3 = int(42)
}

; orphan chunk [1]
{
    %0 = int(7)
}
)";
    REQUIRE(out.str() == expected);
}
