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
    switch (text.size()) {
        case 2:
            if (text == "fn")
                return Tag::T_FN;
            if (text == "if")
                return Tag::T_IF;
            if (text == "in")
                return Tag::T_IN;
            break;
        case 3:
            if (text == "let")
                return Tag::T_LET;
            if (text == "var" || text == "mut")
                return Tag::T_VAR;
            if (text == "pub")
                return Tag::T_EXPORT;
            if (text == "for")
                return Tag::T_FOR;
            break;
        case 4:
            if (text == "func")
                return Tag::T_FN;
            if (text == "type" || text == "using")
                return Tag::T_TYPE;
            if (text == "enum")
                return Tag::T_ENUM;
            if (text == "else")
                return Tag::T_ELSE;
            if (text == "true")
                return Tag::T_TRUE;
            if (text == "null")
                return Tag::T_NULLLIT;
            if (text == "bool")
                return Tag::T_TBOOL;
            break;
        case 5:
            if (text == "const")
                return Tag::T_CONST;
            if (text == "while")
                return Tag::T_WHILE;
            if (text == "match")
                return Tag::T_MATCH;
            if (text == "defer")
                return Tag::T_DEFER;
            if (text == "break")
                return Tag::T_BREAK;
            if (text == "false")
                return Tag::T_FALSE;
            break;
        case 6:
            if (text == "import")
                return Tag::T_IMPORT;
            if (text == "struct")
                return Tag::T_STRUCT;
            if (text == "export")
                return Tag::T_EXPORT;
            if (text == "extern")
                return Tag::T_EXTERN;
            if (text == "return")
                return Tag::T_RETURN;
            break;
        case 8:
            if (text == "continue")
                return Tag::T_CONTINUE;
            break;
        default:
            break;
    }
    return Tag::T_IDENT;
}

}  // namespace cora
