/**
 * @file Token.cpp
 * @brief Implements the X-macro-driven token spelling and display tables.
 *
 * Both lookups cover every generated tag group plus the range markers, so
 * diagnostics can name any token without maintaining a second list.
 */

#include <Cora/Lexer/Token.h>

#include <string>

namespace cora {

std::ostream& operator<<(std::ostream& os, Token::Tag tag) noexcept {
    switch (tag) {
#define F(e, n)         \
    case Token::Tag::e: \
        return os << std::string(n);

        TOKENS_MISC
        TOKENS_KEYWORDS
        TOKENS_PUNCT
        ERROR_TOKENS
#undef F

        case Token::Tag::KEYWORD_START:
            return os << std::string("KEYWORD_START");
        case Token::Tag::KEYWORD_END:
            return os << std::string("KEYWORD_END");
        case Token::Tag::PUNCT_START:
            return os << std::string("PUNCT_START");
        case Token::Tag::PUNCT_END:
            return os << std::string("PUNCT_END");
        case Token::Tag::ERROR_START:
            return os << std::string("ERROR_START");
        case Token::Tag::ERROR_END:
            return os << std::string("ERROR_END");
        case Token::Tag::TOKEN_COUNT:
            return os << std::string("TOKEN_COUNT");
    }

    return os << std::string("TOKEN_UNKNOWN");
}

std::ostream& operator<<(std::ostream& os, const Token::Loc& loc) noexcept {
    return os << std::string("[" + std::to_string(loc.start) + ", " +
                             std::to_string(loc.end) + ")");
}

std::ostream& operator<<(std::ostream& os, const Token& token) noexcept {
    return os << token.tag << std::string(" ") << token.loc;
}

Token::Tag Token::getKeyword(std::string_view text) noexcept {
    struct Entry {
        std::string_view spelling;
        Tag tag;
    };

    // Strict keywords first, then weak and reserved. Keeping the whole
    // language vocabulary in one table makes the categories from
    // `keywords.md` easy to audit.
    static constexpr Entry entries[] = {
        // Strict keywords.
        {"if", Tag::T_IF},
        {"pub", Tag::T_PUB},
        {"for", Tag::T_FOR},
        {"func", Tag::T_FUNC},
        {"else", Tag::T_ELSE},
        {"enum", Tag::T_ENUM},
        {"goto", Tag::T_GOTO},
        {"const", Tag::T_CONST},
        {"union", Tag::T_UNION},
        {"match", Tag::T_MATCH},
        {"while", Tag::T_WHILE},
        {"break", Tag::T_BREAK},
        {"using", Tag::T_USING},
        {"struct", Tag::T_STRUCT},
        {"return", Tag::T_RETURN},
        {"unsafe", Tag::T_UNSAFE},
        {"import", Tag::T_IMPORT},
        {"static", Tag::T_STATIC},
        {"extern", Tag::T_EXTERN},
        {"continue", Tag::T_CONTINUE},
        // Weak keywords.
        {"in", Tag::T_IN},
        {"or", Tag::T_KW_OR},
        {"xor", Tag::T_KW_XOR},
        {"and", Tag::T_KW_AND},
        {"not", Tag::T_KW_NOT},
        // Reserved keywords.
        {"do", Tag::T_DO},
        {"asm", Tag::T_ASM},
        {"let", Tag::T_LET},
        {"mod", Tag::T_MOD_KW},
        {"try", Tag::T_TRY},
        {"dyn", Tag::T_DYN},
        {"self", Tag::T_SELF},
        {"auto", Tag::T_AUTO},
        {"case", Tag::T_CASE},
        {"type", Tag::T_TYPE},
        {"test", Tag::T_TEST},
        {"defer", Tag::T_DEFER},
        {"macro", Tag::T_MACRO},
        {"async", Tag::T_ASYNC},
        {"await", Tag::T_AWAIT},
        {"yield", Tag::T_YIELD},
        {"final", Tag::T_FINAL},
        {"catch", Tag::T_CATCH},
        {"switch", Tag::T_SWITCH},
        {"delete", Tag::T_DELETE},
        {"export", Tag::T_EXPORT},
        {"inline", Tag::T_INLINE},
        {"default", Tag::T_DEFAULT},
        {"comptime", Tag::T_COMPTIME},
        {"threadlocal", Tag::T_THREADLOCAL},
    };

    for (const Entry& entry : entries) {
        if (entry.spelling == text) {
            return entry.tag;
        }
    }
    return Tag::T_IDENT;
}

}  // namespace cora
