/**
 * @file lexer.test.cpp
 * @brief Unit tests for keyword classification, literal scanning, trivia,
 *        documentation comments, and longest-match punctuation.
 */

#include <Cora/Lexer/Lexer.h>
#include <Cora/Lexer/Token.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace {

using cora::Token;

/**
 * @brief Lexes `source` and returns the complete tag sequence including EOF.
 *
 * @param[in] source Source bytes.
 * @return Token tags in source order.
 */
[[nodiscard]] std::vector<Token::Tag> tagsOf(std::string_view source) {
    const cora::TokenStream stream = cora::lexer::lex(source);
    REQUIRE_FALSE(stream.tags.empty());
    REQUIRE(stream.tags.back() == Token::Tag::T_EOF);
    REQUIRE(stream.starts.size() == stream.tags.size());
    return stream.tags;
}

/**
 * @brief Scans the first token from `source`.
 *
 * @param[in] source Source bytes.
 * @return First token.
 */
[[nodiscard]] Token firstToken(std::string_view source) {
    cora::lexer::Lexer scanner(source);
    return scanner.next();
}

/**
 * @brief Checks that `source` scans to one token of `tag` and then EOF.
 *
 * @param[in] source Source bytes.
 * @param[in] tag Expected token tag.
 */
void requireSingleToken(std::string_view source, Token::Tag tag) {
    const Token token = firstToken(source);
    CHECK(token.tag == tag);
    CHECK(token.loc.start == 0);
    CHECK(token.loc.end == source.size());
    const std::vector<Token::Tag> tags = tagsOf(source);
    REQUIRE(tags.size() == 2);
    CHECK(tags[0] == tag);
}

/**
 * @brief Checks that `source` produces exactly the supplied tags plus EOF.
 *
 * @param[in] source Source bytes.
 * @param[in] expected Tags before EOF.
 */
void requireTags(std::string_view source,
                 std::initializer_list<Token::Tag> expected) {
    std::vector<Token::Tag> want(expected);
    want.push_back(Token::Tag::T_EOF);
    CHECK(tagsOf(source) == want);
}

}  // namespace

TEST_CASE("keyword classification matches grammar", "[lexer][keywords]") {
    struct Case {
        std::string_view word;
        Token::Tag tag;
    };
    const Case strict[] = {
        {"if", Token::Tag::T_IF},         {"pub", Token::Tag::T_PUB},
        {"for", Token::Tag::T_FOR},       {"func", Token::Tag::T_FUNC},
        {"else", Token::Tag::T_ELSE},     {"enum", Token::Tag::T_ENUM},
        {"goto", Token::Tag::T_GOTO},     {"const", Token::Tag::T_CONST},
        {"union", Token::Tag::T_UNION},   {"while", Token::Tag::T_WHILE},
        {"switch", Token::Tag::T_SWITCH}, {"break", Token::Tag::T_BREAK},
        {"using", Token::Tag::T_USING},   {"struct", Token::Tag::T_STRUCT},
        {"return", Token::Tag::T_RETURN}, {"unsafe", Token::Tag::T_UNSAFE},
        {"import", Token::Tag::T_IMPORT}, {"static", Token::Tag::T_STATIC},
        {"extern", Token::Tag::T_EXTERN}, {"continue", Token::Tag::T_CONTINUE},
    };
    const Case weak[] = {
        {"in", Token::Tag::T_IN},      {"or", Token::Tag::T_KW_OR},
        {"xor", Token::Tag::T_KW_XOR}, {"and", Token::Tag::T_KW_AND},
        {"not", Token::Tag::T_KW_NOT},
    };
    const Case reserved[] = {
        {"do", Token::Tag::T_DO},
        {"asm", Token::Tag::T_ASM},
        {"let", Token::Tag::T_LET},
        {"mod", Token::Tag::T_MOD_KW},
        {"try", Token::Tag::T_TRY},
        {"dyn", Token::Tag::T_DYN},
        {"self", Token::Tag::T_SELF},
        {"auto", Token::Tag::T_AUTO},
        {"case", Token::Tag::T_CASE},
        {"type", Token::Tag::T_TYPE},
        {"test", Token::Tag::T_TEST},
        {"defer", Token::Tag::T_DEFER},
        {"macro", Token::Tag::T_MACRO},
        {"async", Token::Tag::T_ASYNC},
        {"await", Token::Tag::T_AWAIT},
        {"yield", Token::Tag::T_YIELD},
        {"final", Token::Tag::T_FINAL},
        {"catch", Token::Tag::T_CATCH},
        {"match", Token::Tag::T_MATCH},
        {"delete", Token::Tag::T_DELETE},
        {"export", Token::Tag::T_EXPORT},
        {"inline", Token::Tag::T_INLINE},
        {"default", Token::Tag::T_DEFAULT},
        {"comptime", Token::Tag::T_COMPTIME},
        {"threadlocal", Token::Tag::T_THREADLOCAL},
    };

    for (const Case& item : strict) {
        CHECK(Token::getKeyword(item.word) == item.tag);
        requireTags(item.word, {item.tag});
    }
    for (const Case& item : weak) {
        CHECK(Token::getKeyword(item.word) == item.tag);
        requireTags(item.word, {item.tag});
    }
    for (const Case& item : reserved) {
        CHECK(Token::getKeyword(item.word) == item.tag);
        requireTags(item.word, {item.tag});
    }

    const std::string_view primitives[] = {
        "bool", "void",  "u7",    "u8",      "i8",   "u16",    "i16",
        "u21",  "u32",   "i32",   "u64",     "i64",  "f32",    "f64",
        "f80",  "f128",  "isize", "usize",   "char", "string", "str",
        "true", "false", "null",  "nullptr",
    };
    for (std::string_view word : primitives) {
        CHECK(Token::getKeyword(word) == Token::Tag::T_IDENT);
        requireTags(word, {Token::Tag::T_IDENT});
    }
}

TEST_CASE("numeric literals classify and tokenize", "[lexer][numbers]") {
    SECTION("valid integers") {
        const std::string_view cases[] = {
            "42",     "0",   "0b101010",  "0B11", "0o52",   "0O77",  "0x2A",
            "0Xdead", "052", "1_000_000", "7u32", "10_u16", "0x1u8",
        };
        for (std::string_view source : cases) {
            requireSingleToken(source, Token::Tag::T_INTLIT);
        }
    }

    SECTION("valid floats") {
        const std::string_view cases[] = {
            "3.14",    "3.14f",   "3.14f32", "3.14f64", "3.14f128", "2.0km",
            "1.23e4",  "1.0e-3",  "1e+2",    ".5",      ".5e2",     "3.",
            "0x1.9p0", "0x1.8p1", "0X1p-2",  "0b1.1p2", "1.0L",     "7f",
            "7f32",    "7bf16",   "07.5",    "07e2",    "07.e2",    "08.5",
        };
        for (std::string_view source : cases) {
            requireSingleToken(source, Token::Tag::T_FLTLIT);
        }
    }

    SECTION("numeric errors") {
        requireSingleToken("0x", Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS);
        requireSingleToken("0b", Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS);
        requireSingleToken("0o", Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS);
        requireSingleToken("0b102", Token::Tag::T_ERR_INVALID_DIGIT_FOR_BASE);
        requireSingleToken("0o78", Token::Tag::T_ERR_INVALID_DIGIT_FOR_BASE);
        requireSingleToken("0b2", Token::Tag::T_ERR_INVALID_DIGIT_FOR_BASE);
        requireSingleToken("0528", Token::Tag::T_ERR_INVALID_DIGIT_FOR_BASE);
        requireSingleToken("1.0e", Token::Tag::T_ERR_EMPTY_EXPONENT);
        requireSingleToken("1e+", Token::Tag::T_ERR_EMPTY_EXPONENT);
        requireSingleToken("0x1p", Token::Tag::T_ERR_EMPTY_EXPONENT);
        requireSingleToken("0x1.8",
                           Token::Tag::T_ERR_HEX_FLOAT_MISSING_EXPONENT);
        requireSingleToken("0b1.1",
                           Token::Tag::T_ERR_HEX_FLOAT_MISSING_EXPONENT);
        requireSingleToken("0x_1", Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS);
        requireSingleToken("0b_1", Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS);
        requireSingleToken("1e_2", Token::Tag::T_ERR_EMPTY_EXPONENT);
        requireTags("0x;", {Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS,
                            Token::Tag::T_SEMI});
    }

    SECTION("range tokens do not swallow dots") {
        requireTags("1..2", {Token::Tag::T_INTLIT, Token::Tag::T_DOTDOT,
                             Token::Tag::T_INTLIT});
        requireTags("07..2", {Token::Tag::T_INTLIT, Token::Tag::T_DOTDOT,
                              Token::Tag::T_INTLIT});
    }
}

TEST_CASE("character literals support prefixes escapes suffixes",
          "[lexer][char]") {
    const std::string_view valid[] = {
        "'A'",       "u8'\\x41'",       "r'A'",        "R'B'",
        "'A'u8",     "'\\u{1F600}'u32", "u32'😀'_tag", "u7'\\n'",
        "'😻'",      "u8'A'",           "r'\\'",       "'\\012'",
        "'\\u0041'", "'\\U00000041'",
    };
    for (std::string_view source : valid) {
        requireSingleToken(source, Token::Tag::T_CHARLIT);
    }

    requireSingleToken("''", Token::Tag::T_ERR_EMPTY_CHAR_LITERAL);
    requireSingleToken("''u8", Token::Tag::T_ERR_EMPTY_CHAR_LITERAL);
    requireSingleToken("'ab'", Token::Tag::T_ERR_MULTI_CHAR_IN_CHAR_LITERAL);
    requireSingleToken("'😀😀'", Token::Tag::T_ERR_MULTI_CHAR_IN_CHAR_LITERAL);
    requireSingleToken("'a", Token::Tag::T_ERR_UNTERMINATED_CHAR);
    requireSingleToken("'a\n", Token::Tag::T_ERR_UNTERMINATED_CHAR);
    requireSingleToken("'\\x4'", Token::Tag::T_ERR_INVALID_HEX_ESCAPE);
    requireSingleToken("'\\xGG'", Token::Tag::T_ERR_INVALID_HEX_ESCAPE);
    requireSingleToken("'\\u{110000}'",
                       Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE);
    requireSingleToken("'\\uD800'", Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE);
    requireSingleToken("'\\U00110000'",
                       Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE);
    requireSingleToken("'\\q'", Token::Tag::T_ERR_INVALID_ESCAPE_SEQUENCE);
    requireSingleToken("'\t'", Token::Tag::T_ERR_UNESCAPED_CONTROL_CHAR);

    std::string bad_utf8 = "'";
    bad_utf8.push_back(static_cast<char>(0xFF));
    bad_utf8.push_back('\'');
    requireSingleToken(bad_utf8, Token::Tag::T_ERR_INVALID_UTF8);
}

TEST_CASE("string literals support prefixes raw forms and escapes",
          "[lexer][strings]") {
    SECTION("ordinary strings") {
        const std::string_view valid[] = {
            "\"hello\"",       "u8\"hello\"",        "u7\"3, 4, 5\"csv",
            "u7\"hello\"sv",   "u32\"hello\"",       "\"a\\nb\"",
            "\"\\x41\"",       "\"\\u{1F600}\"",     "\"\\u0041\"",
            "\"\\U0001F600\"", "\"\\0\\\\\\'\\\"\"", "\"Line 1 \\\n Line 2\"",
            "\"\\012\\377\"",
        };
        for (std::string_view source : valid) {
            requireSingleToken(source, Token::Tag::T_STRLIT);
        }
    }

    SECTION("raw strings") {
        const std::string_view valid[] = {
            "r\"C:\\temp\\file\"",
            "R\"C:\\temp\\file\"",
            "r\"delim(he said \"hi\")delim\"",
            "r\"{ \"key\": 42 }\"",
            "u8R\"{\"name\": \"value\"}\"json",
            "u32R\"Line 1: 😀\nLine 2: 🚀\"",
        };
        for (std::string_view source : valid) {
            requireSingleToken(source, Token::Tag::T_STRLIT);
        }
    }

    SECTION("string errors") {
        requireSingleToken("\"abc", Token::Tag::T_ERR_UNTERMINATED_STRING);
        CHECK(firstToken("\"abc\ndef\"").tag ==
              Token::Tag::T_ERR_UNTERMINATED_STRING);
        requireSingleToken("\"\\q\"",
                           Token::Tag::T_ERR_INVALID_ESCAPE_SEQUENCE);
        requireSingleToken("\"\\x4\"", Token::Tag::T_ERR_INVALID_HEX_ESCAPE);
        requireSingleToken("\"\\xGG\"", Token::Tag::T_ERR_INVALID_HEX_ESCAPE);
        requireSingleToken("\"\\u{110000}\"",
                           Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE);
        requireSingleToken("\"\\uD800\"",
                           Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE);
        requireSingleToken("\"\\U00110000\"",
                           Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE);
        requireSingleToken("\"a\tb\"",
                           Token::Tag::T_ERR_UNESCAPED_CONTROL_CHAR);
        requireSingleToken("r\"abc", Token::Tag::T_ERR_UNTERMINATED_STRING);
        requireSingleToken("r\"{ abc", Token::Tag::T_ERR_UNTERMINATED_STRING);
        requireSingleToken("r\"delim(abc",
                           Token::Tag::T_ERR_UNTERMINATED_STRING);

        std::string bad_utf8 = "\"";
        bad_utf8.push_back(static_cast<char>(0xFF));
        bad_utf8.push_back('"');
        requireSingleToken(bad_utf8, Token::Tag::T_ERR_INVALID_UTF8);
    }

    SECTION("unknown literal prefixes") {
        requireSingleToken("foo\"bar\"",
                           Token::Tag::T_ERR_UNKNOWN_LITERAL_PREFIX);
        requireSingleToken("u99\"x\"",
                           Token::Tag::T_ERR_UNKNOWN_LITERAL_PREFIX);
        requireSingleToken("foo'bar'",
                           Token::Tag::T_ERR_UNKNOWN_LITERAL_PREFIX);
        requireSingleToken("u99R\"x\"",
                           Token::Tag::T_ERR_INVALID_RAW_STRING_PREFIX);
        requireSingleToken("u8RR\"x\"",
                           Token::Tag::T_ERR_INVALID_RAW_STRING_PREFIX);
        requireSingleToken("u99R\"delim(he said \"hi\")delim\"json",
                           Token::Tag::T_ERR_INVALID_RAW_STRING_PREFIX);
        requireSingleToken("u99R\"{\"name\": \"value\"}\"json",
                           Token::Tag::T_ERR_INVALID_RAW_STRING_PREFIX);
    }
}

TEST_CASE("trivia comments and documentation comments", "[lexer][trivia]") {
    requireTags("  // comment\nx", {Token::Tag::T_IDENT});
    requireTags("/// ordinary\nx", {Token::Tag::T_IDENT});
    requireTags("//! doc\nx", {Token::Tag::T_DOC_COMMENT, Token::Tag::T_IDENT});
    requireTags("/** ordinary */x", {Token::Tag::T_IDENT});
    requireTags("/*! doc */x",
                {Token::Tag::T_DOC_COMMENT, Token::Tag::T_IDENT});
    requireTags("/* outer /* inner */ still */x", {Token::Tag::T_IDENT});
    requireTags("/*! outer /* inner */ still */x",
                {Token::Tag::T_DOC_COMMENT, Token::Tag::T_IDENT});
    requireTags("//! one\n//! two\nx",
                {Token::Tag::T_DOC_COMMENT, Token::Tag::T_DOC_COMMENT,
                 Token::Tag::T_IDENT});
    requireTags("/* unterminated /* nested */",
                {Token::Tag::T_ERR_UNTERMINATED_COMMENT});
    requireTags("/*! unterminated doc",
                {Token::Tag::T_ERR_UNTERMINATED_COMMENT});

    const cora::TokenStream doc_stream = cora::lexer::lex("//! doc\nx");
    REQUIRE(doc_stream.tags.size() == 3);
    CHECK(doc_stream.starts[0] == 0);
    CHECK(doc_stream.starts[1] == 8);

    std::string spaced = "\xC2\xA0x";
    const cora::TokenStream unicode_stream = cora::lexer::lex(spaced);
    REQUIRE(unicode_stream.tags.size() == 2);
    CHECK(unicode_stream.tags[0] == Token::Tag::T_IDENT);
    CHECK(unicode_stream.starts[0] == 2);

    std::string nul_source(1, '\0');
    requireTags(nul_source, {Token::Tag::T_ERR_NULL_CHAR});

    std::string invalid_utf8(1, static_cast<char>(0xFF));
    requireTags(invalid_utf8, {Token::Tag::T_ERR_INVALID_UTF8});
}

TEST_CASE("operators and dotted punctuation use longest match",
          "[lexer][punct]") {
    requireTags(".==", {Token::Tag::T_DOTEQ});
    requireTags(".!", {Token::Tag::T_DOT, Token::Tag::T_NOT});
    requireTags(".!=", {Token::Tag::T_DOTNEQ});
    requireTags(".=", {Token::Tag::T_DOTASSIGN});
    requireTags("..", {Token::Tag::T_DOTDOT});
    requireTags("...", {Token::Tag::T_DOTDOT, Token::Tag::T_DOT});
    requireTags("::", {Token::Tag::T_COLONCOLON});
    requireTags(":=", {Token::Tag::T_COLONEQ});
    requireTags("=>", {Token::Tag::T_FATARROW});
    requireTags("->", {Token::Tag::T_ARROW});
    requireTags("<<=", {Token::Tag::T_SHLEQ});
    requireTags("<<", {Token::Tag::T_SHL});
    requireTags(">>=", {Token::Tag::T_SHREQ});
    requireTags(">>", {Token::Tag::T_SHR});
    requireTags(".", {Token::Tag::T_DOT});
}
