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
    // The X-macro list is the single source of truth for keyword spellings
    // and their strict/weak/reserved ordering, so lookup cannot drift from the
    // generated token tags.
#define F(e, n)                        \
    if (text == std::string_view(n)) { \
        return Tag::e;                 \
    }
    TOKENS_KEYWORDS
#undef F
    return Tag::T_IDENT;
}

}  // namespace cora
