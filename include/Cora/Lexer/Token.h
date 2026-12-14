/**
 * @file Token.h
 * @brief Defines the lexical token tags, source ranges, error codes, and
 *        spelling tables used by the Cora front end.
 *
 * Token tags are generated from X-macro lists so the lexer, parser, and
 * diagnostics share one canonical ordering. Tags carry no payload beyond a
 * byte, and source ranges are kept in a separate `Loc` value.
 */
#ifndef CORA_LEXER_TOKEN_H
#define CORA_LEXER_TOKEN_H

#include <cstdint>
#include <string_view>
#include <vector>

/** @brief Miscellaneous token tags: EOF, identifiers, literals, and doc
 * comments. */
#define TOKENS_MISC               \
    F(T_EOF, "end of file")       \
    F(T_IDENT, "identifier")      \
    F(T_INTLIT, "int literal")    \
    F(T_FLTLIT, "float literal")  \
    F(T_STRLIT, "string literal") \
    F(T_CHARLIT, "char literal")  \
    F(T_DOC_COMMENT, "documentation comment")

/** @brief Punctuation and operator token tags with their display spellings. */
#define TOKENS_PUNCT      \
    F(T_LPAREN, "(")      \
    F(T_RPAREN, ")")      \
    F(T_LBRACKET, "[")    \
    F(T_RBRACKET, "]")    \
    F(T_LCURLY, "{")      \
    F(T_RCURLY, "}")      \
    F(T_COMMA, ",")       \
    F(T_SEMI, ";")        \
    F(T_COLON, ":")       \
    F(T_COLONEQ, ":=")    \
    F(T_QUESTION, "?")    \
    F(T_COLONCOLON, "::") \
    F(T_DOT, ".")         \
    F(T_DOTDOT, "..")     \
    F(T_DOTASSIGN, ".=")  \
    F(T_DOTEQ, ".==")     \
    F(T_DOTNEQ, ".!=")    \
    F(T_PLUS, "+")        \
    F(T_MINUS, "-")       \
    F(T_MUL, "*")         \
    F(T_DIV, "/")         \
    F(T_MOD, "%")         \
    F(T_PLUSEQ, "+=")     \
    F(T_MINUSEQ, "-=")    \
    F(T_MULEQ, "*=")      \
    F(T_DIVEQ, "/=")      \
    F(T_MODEQ, "%=")      \
    F(T_ANDEQ, "&=")      \
    F(T_OREQ, "|=")       \
    F(T_XOREQ, "^=")      \
    F(T_INC, "++")        \
    F(T_DEC, "--")        \
    F(T_ASSIGN, "=")      \
    F(T_EQ, "==")         \
    F(T_NEQ, "!=")        \
    F(T_LT, "<")          \
    F(T_GT, ">")          \
    F(T_LTEQ, "<=")       \
    F(T_GTEQ, ">=")       \
    F(T_SHL, "<<")        \
    F(T_SHR, ">>")        \
    F(T_SHLEQ, "<<=")     \
    F(T_SHREQ, ">>=")     \
    F(T_NOT, "!")         \
    F(T_BITNOT, "~")      \
    F(T_BITAND, "&")      \
    F(T_BITOR, "|")       \
    F(T_XOR, "^")         \
    F(T_ANDAND, "&&")     \
    F(T_OROR, "||")       \
    F(T_ARROW, "->")      \
    F(T_FATARROW, "=>")

/**
 * @brief Keyword token tags with their source spellings.
 *
 * The set mirrors the strict, weak, and reserved keyword lists in
 * `keywords.md`. Primitive names such as `bool`, `true`, `false`, and `null`
 * are deliberately absent: they are ordinary identifiers (notable
 * non-keywords) resolved later by the type and value layers.
 */
#define TOKENS_KEYWORDS       \
    /* Strict keywords. */    \
    F(T_IF, "if")             \
    F(T_PUB, "pub")           \
    F(T_FOR, "for")           \
    F(T_FUNC, "func")         \
    F(T_ELSE, "else")         \
    F(T_ENUM, "enum")         \
    F(T_GOTO, "goto")         \
    F(T_CONST, "const")       \
    F(T_UNION, "union")       \
    F(T_MATCH, "match")       \
    F(T_WHILE, "while")       \
    F(T_BREAK, "break")       \
    F(T_USING, "using")       \
    F(T_STRUCT, "struct")     \
    F(T_RETURN, "return")     \
    F(T_UNSAFE, "unsafe")     \
    F(T_IMPORT, "import")     \
    F(T_STATIC, "static")     \
    F(T_EXTERN, "extern")     \
    F(T_CONTINUE, "continue") \
    /* Weak keywords. */      \
    F(T_IN, "in")             \
    F(T_KW_OR, "or")          \
    F(T_KW_XOR, "xor")        \
    F(T_KW_AND, "and")        \
    F(T_KW_NOT, "not")        \
    /* Reserved keywords. */  \
    F(T_DO, "do")             \
    F(T_ASM, "asm")           \
    F(T_LET, "let")           \
    F(T_MOD_KW, "mod")        \
    F(T_TRY, "try")           \
    F(T_DYN, "dyn")           \
    F(T_SELF, "self")         \
    F(T_AUTO, "auto")         \
    F(T_CASE, "case")         \
    F(T_TYPE, "type")         \
    F(T_TEST, "test")         \
    F(T_DEFER, "defer")       \
    F(T_MACRO, "macro")       \
    F(T_ASYNC, "async")       \
    F(T_AWAIT, "await")       \
    F(T_YIELD, "yield")       \
    F(T_FINAL, "final")       \
    F(T_CATCH, "catch")       \
    F(T_SWITCH, "switch")     \
    F(T_DELETE, "delete")     \
    F(T_EXPORT, "export")     \
    F(T_INLINE, "inline")     \
    F(T_DEFAULT, "default")   \
    F(T_COMPTIME, "comptime") \
    F(T_THREADLOCAL, "threadlocal")

/** @brief Error token tags produced for malformed source text. */
#define ERROR_TOKENS                                                         \
    /* General/Character-level errors  */                                    \
    F(T_ERR_UNKNOWN_CHAR, "unknown character")                               \
    F(T_ERR_INVALID_UTF8, "invalid UTF-8 encoding")                          \
    F(T_ERR_NULL_CHAR, "null character in source")                           \
    F(T_ERR_UNICODE_HOMOGLYPH, "unicode homoglyph in identifier")            \
    F(T_ERR_BIDI_CONTROL_CHAR, "bidirectional control character")            \
    /* Comment errors */                                                     \
    F(T_ERR_UNTERMINATED_COMMENT, "unterminated comment")                    \
    /* Identifier & prefix errors */                                         \
    F(T_ERR_INVALID_IDENTIFIER, "invalid identifier")                        \
    F(T_ERR_UNKNOWN_LITERAL_PREFIX, "unknown literal prefix")                \
    F(T_ERR_UNKNOWN_LIFETIME_PREFIX, "unknown lifetime prefix")              \
    F(T_ERR_INVALID_RAW_STRING_PREFIX, "invalid raw string prefix")          \
    /* String & character literal errors */                                  \
    F(T_ERR_UNTERMINATED_STRING, "unterminated string literal")              \
    F(T_ERR_UNTERMINATED_CHAR, "unterminated char literal")                  \
    F(T_ERR_EMPTY_CHAR_LITERAL, "empty char literal")                        \
    F(T_ERR_MULTI_CHAR_IN_CHAR_LITERAL, "multi-character char literal")      \
    F(T_ERR_INVALID_ESCAPE_SEQUENCE, "invalid escape sequence")              \
    F(T_ERR_INVALID_UNICODE_ESCAPE, "invalid unicode escape")                \
    F(T_ERR_INVALID_HEX_ESCAPE, "invalid hex escape")                        \
    F(T_ERR_UNESCAPED_CONTROL_CHAR, "unescaped control character in string") \
    /* Numeric literal errors */                                             \
    F(T_ERR_EMPTY_NUMERIC_DIGITS, "empty numeric digits")                    \
    F(T_ERR_INVALID_DIGIT_FOR_BASE, "invalid digit for base")                \
    F(T_ERR_EMPTY_EXPONENT, "empty exponent")                                \
    F(T_ERR_HEX_FLOAT_MISSING_EXPONENT, "hex float missing exponent")        \
    F(T_ERR_INVALID_NUMERIC_SUFFIX, "invalid numeric suffix")                \
    F(T_ERR_NUMERIC_OVERFLOW, "numeric overflow")                            \
    /* Other errors */                                                       \
    F(T_ERR_UNKNOWN, "unknown error")

/**
 * @brief Machine-readable lexer failure classification.
 *
 * Error tokens carry one of these values so callers can report a stable
 * diagnostic without re-parsing the token text.
 */
enum class LexerError {
    None = 0,  ///< No error.

    // General / Character-level
    UnknownCharacter,          ///< Unrecognized byte or symbol.
    InvalidUtf8Encoding,       ///< Malformed UTF-8 sequence.
    NullCharacterInSource,     ///< Embedded NUL byte.
    UnicodeHomoglyph,          ///< Confusable UTF-8 character in an identifier.
    BidirectionalControlChar,  ///< Unpaired or dangerous BiDi override.

    // Comments
    UnterminatedBlockComment,  ///< Missing `*/` before end of file.

    // Identifiers & Prefixes
    InvalidIdentifier,       ///< Invalid character or emoji in an identifier.
    UnknownLiteralPrefix,    ///< Unknown prefix such as `foo"bar"`.
    UnknownLifetimePrefix,   ///< Unknown lifetime prefix such as `foo'a`.
    InvalidRawStringPrefix,  ///< Too many `#` or an invalid raw-string
                             ///< delimiter.

    // String & Character Literals
    UnterminatedString,      ///< Missing closing `"` before newline or EOF.
    UnterminatedChar,        ///< Missing closing `'`.
    EmptyCharLiteral,        ///< `''`.
    MultiCharInCharLiteral,  ///< `'ab'` when invalid for the target type.
    InvalidEscapeSequence,   ///< Unknown `\x` escape.
    InvalidUnicodeEscape,    ///< Malformed `\u{...}` or `\uXXXX`.
    InvalidHexEscape,        ///< Incomplete `\xNN` escape.
    UnescapedControlChar,  ///< Raw tab or newline inside a single-line string.

    // Numeric Literals
    EmptyNumericDigits,       ///< `0x`, `0b`, or `0o` with no digits.
    InvalidDigitForBase,      ///< Digit outside the selected base.
    EmptyExponent,            ///< `1.0e` or `1e+` with no digits.
    HexFloatMissingExponent,  ///< Hex float without a `p`/`P` exponent.
    InvalidNumericSuffix,     ///< Invalid characters trailing a number.
    NumericOverflow,          ///< Literal exceeds the target integer width.
};

namespace cora {

// Token flags. Values are stored in the token pool's flag column rather
// than in the token itself, keeping `Token` a compact (tag, location)
// value as required by the frontend design.
/** @brief Token begins a source line (set in the token flag column). */
#define TOKEN_AT_LINE_START (1u << 0)

/**
 * @brief One lexical token: a tag plus a half-open source byte range.
 *
 * Tokens are value types stored in `lexer::TokenList`. The tag enumerators
 * are generated by the `TOKENS_*` macros; `KEYWORD_START`/`KEYWORD_END`
 * and the other range markers bound the generated groups.
 */
struct Token final {
    using Index = std::uint32_t;  ///< Token index into a token list.
    using Start = std::uint32_t;  ///< Token start byte offset.

   public:
    /**
     * @brief Lexical category of a token.
     *
     * Enumerators are generated from `TOKENS_MISC`, `TOKENS_KEYWORDS`,
     * `TOKENS_PUNCT`, and `ERROR_TOKENS`. The `*_START`/`*_END` markers
     * allow range checks, and `TOKEN_COUNT` is the number of tags.
     */
    enum class Tag : std::uint8_t {
#define F(e, n) e,
        // clang-format off

            TOKENS_MISC

            KEYWORD_START, ///< First keyword tag.
            TOKENS_KEYWORDS
            KEYWORD_END, ///< One past the last keyword tag.

            PUNCT_START, ///< First punctuation tag.
            TOKENS_PUNCT
            PUNCT_END, ///< One past the last punctuation tag.

            ERROR_START, ///< First lexer error tag.
            ERROR_TOKENS
            ERROR_END, ///< One past the last lexer error tag.

            TOKEN_COUNT, ///< Number of token tags.

    // clang-format on
#undef F
    };

    /**
     * @brief Half-open byte range of a token in the source buffer.
     *
     * Offsets are 32-bit so a token remains a 12-byte trivially copyable
     * value. Source buffers are therefore limited to 4 GiB.
     */
    struct Loc final {
        std::uint32_t start = 0;  ///< Byte offset of the first character.
        std::uint32_t end = 0;    ///< Byte offset one past the last character.
    };

    /**
     * @brief Maps an identifier spelling to its keyword tag.
     *
     * The lookup follows the three keyword categories in `keywords.md`:
     * strict, weak, and reserved. Primitive names such as `bool`, `true`,
     * `false`, and `null` are not keywords and return `T_IDENT`. Unknown
     * spellings also return `T_IDENT`.
     *
     * @param[in] text Identifier spelling.
     * @return Keyword tag, or `T_IDENT`.
     */
    [[nodiscard]] static Tag getKeyword(std::string_view text) noexcept;

    Tag tag = Tag::T_EOF;  ///< Lexical category.
    Loc loc{0, 0};         ///< Source byte range.
};

/**
 * @brief Returns the canonical token tag name for diagnostics.
 *
 * The returned string is a stable identifier for the tag, and is not
 * intended to be user-facing. For example, `T_IDENT` is the name of the
 * identifier token tag.
 *
 * @param[in] tag Token tag.
 * @return Tag name string.
 */
std::ostream& operator<<(std::ostream& os, Token::Tag tag) noexcept;

/**
 * @brief Returns a human-readable token tag name for diagnostics.
 *
 * The returned string is intended to be user-facing. For example, the
 * identifier token tag is displayed as `identifier`.
 *
 * @param[in] tag Token tag.
 * @return Tag display string.
 */
std::ostream& operator<<(std::ostream& os, const Token::Loc& loc) noexcept;

/**
 * @brief Returns a human-readable token representation for diagnostics.
 *
 * The returned string is intended to be user-facing. For example, a token
 * with tag `T_IDENT` and location `[0, 5)` is displayed as `identifier [0, 5)`.
 *
 * @param[in] token Token to display.
 * @return Token display string.
 */
std::ostream& operator<<(std::ostream& os, const Token& token) noexcept;

// 5 bytes per token: parallel arrays. No end offset stored.
struct TokenStream {
    std::vector<Token::Tag> tags;      // 1 B
    std::vector<Token::Start> starts;  // 4 B
};

}  // namespace cora

using Token = cora::Token;  ///< Compatibility alias for the token value type.

#endif  // CORA_LEXER_TOKEN_H
