/**
 * @file Lexer.cpp
 * @brief Implements UTF-8 validation, trivia skipping, and token scanning for
 *        the Cora lexer.
 *
 * The scanning helpers classify ASCII and Unicode code points without
 * allocating. Error tokens carry a `LexerError` classification in their tag so
 * the parser and diagnostics can report malformed source precisely.
 */

#include <Cora/Lexer/Lexer.h>

#include <cctype>
#include <cstdint>

namespace cora::lexer {
namespace {
/**
 * @brief Result of decoding one UTF-8 scalar.
 */
struct Utf8 {
    std::uint32_t code_point = 0;  ///< Decoded Unicode scalar value.
    std::size_t length = 1;        ///< Encoded byte length.
    bool valid = false;            ///< True when decoding succeeded.
};

/**
 * @brief Decodes one UTF-8 scalar at `offset`.
 *
 * Rejects overlong encodings, surrogate code points, values above
 * `U+10FFFF`, truncated sequences, and invalid continuation bytes.
 *
 * @param[in] source Source bytes.
 * @param[in] offset Byte offset of the first sequence byte.
 * @return Decoded scalar; `valid` is false on failure.
 */
[[nodiscard]] Utf8 decodeUtf8(std::string_view source,
                              std::size_t offset) noexcept {
    const unsigned char first = static_cast<unsigned char>(source[offset]);
    if (first < 0x80) {
        return {first, 1, true};
    }

    std::size_t length = 0;
    std::uint32_t code_point = 0;
    if ((first & 0xE0) == 0xC0) {
        length = 2;
        code_point = first & 0x1F;
    } else if ((first & 0xF0) == 0xE0) {
        length = 3;
        code_point = first & 0x0F;
    } else if ((first & 0xF8) == 0xF0) {
        length = 4;
        code_point = first & 0x07;
    } else {
        return {};
    }

    if (offset + length > source.size()) {
        return {};
    }
    for (std::size_t index = 1; index < length; ++index) {
        const unsigned char byte =
            static_cast<unsigned char>(source[offset + index]);
        if ((byte & 0xC0) != 0x80) {
            return {};
        }
        code_point = (code_point << 6) | (byte & 0x3F);
    }

    if ((length == 2 && code_point < 0x80) ||
        (length == 3 && code_point < 0x800) ||
        (length == 4 && code_point < 0x10000) || code_point > 0x10FFFF ||
        (code_point >= 0xD800 && code_point <= 0xDFFF)) {
        return {};
    }
    return {code_point, length, true};
}

/**
 * @brief Returns true when `code_point` is Unicode whitespace.
 *
 * @param[in] code_point Unicode scalar value.
 * @return True for the supported whitespace set.
 */
[[nodiscard]] bool isUnicodeSpace(std::uint32_t code_point) noexcept {
    return code_point == 0x0085 || code_point == 0x00A0 ||
           code_point == 0x1680 ||
           (code_point >= 0x2000 && code_point <= 0x200A) ||
           code_point == 0x2028 || code_point == 0x2029 ||
           code_point == 0x202F || code_point == 0x205F ||
           code_point == 0x3000 || code_point == 0xFEFF;
}

/**
 * @brief Returns true when a byte may start an identifier.
 *
 * Bytes at or above `0x80` are accepted here and validated during
 * UTF-8 decoding.
 *
 * @param[in] c Candidate byte.
 * @return True for ASCII letters, `_`, and non-ASCII bytes.
 */
[[nodiscard]] bool isIdentifierStart(unsigned char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           c >= 0x80;
}

/**
 * @brief Returns true when a byte may continue an identifier.
 *
 * @param[in] c Candidate byte.
 * @return True for identifier-start bytes and ASCII digits.
 */
[[nodiscard]] bool isIdentifierContinue(unsigned char c) noexcept {
    return isIdentifierStart(c) || (c >= '0' && c <= '9');
}

/**
 * @brief Returns true when `c` is a digit in `base`.
 *
 * @param[in] c Candidate character.
 * @param[in] base Numeric base (2, 8, 10, or 16).
 * @return True when the character is valid for the base.
 */
[[nodiscard]] bool isDigit(char c, unsigned base = 10) noexcept {
    if (c >= '0' && c <= '9')
        return static_cast<unsigned>(c - '0') < base;
    if (base == 16 && c >= 'a' && c <= 'f')
        return true;
    return base == 16 && c >= 'A' && c <= 'F';
}

/**
 * @brief Returns true when `c` is a hexadecimal digit.
 *
 * @param[in] c Candidate character.
 * @return True for `0-9`, `a-f`, and `A-F`.
 */
[[nodiscard]] bool isHexDigit(char c) noexcept { return isDigit(c, 16); }
}  // namespace

Token Lexer::makeToken(Token::Tag tag, std::size_t start) const noexcept {
    Token token{};
    token.tag = tag;
    token.loc = Token::Loc{static_cast<std::uint32_t>(start),
                           static_cast<std::uint32_t>(m_pos)};
    return token;
}

TokenStream lex(std::string_view source, Config config) {
    TokenStream stream;
    Lexer scanner(source, config);
    for (;;) {
        const Token token = scanner.next();
        stream.tags.push_back(token.tag);
        stream.starts.push_back(token.loc.start);
        if (token.tag == Token::Tag::T_EOF) {
            return stream;
        }
    }
}

Token Lexer::next() noexcept {
    Token trivia{};
    if (skipTrivia(trivia)) {
        return trivia;
    }
    return scanToken();
}

bool Lexer::skipTrivia(Token& documentation) noexcept {
    while (m_pos < m_source.size()) {
        const unsigned char c = static_cast<unsigned char>(m_source[m_pos]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
            c == '\v') {
            ++m_pos;
            continue;
        }
        if (c >= 0x80) {
            const Utf8 decoded = decodeUtf8(m_source, m_pos);
            if (decoded.valid && isUnicodeSpace(decoded.code_point)) {
                m_pos += decoded.length;
                continue;
            }
        }

        if (!m_config.enableComments || c != '/' ||
            m_pos + 1 >= m_source.size()) {
            return false;
        }

        const std::size_t start = m_pos;
        if (m_source[m_pos + 1] == '/') {
            const bool is_doc =
                m_pos + 2 < m_source.size() &&
                (m_source[m_pos + 2] == '/' || m_source[m_pos + 2] == '!');
            m_pos += 2;
            while (m_pos < m_source.size() && m_source[m_pos] != '\n' &&
                   m_source[m_pos] != '\r') {
                ++m_pos;
            }
            if (is_doc) {
                documentation = makeToken(Token::Tag::T_DOC_COMMENT, start);
                return true;
            }
            continue;
        }

        if (m_source[m_pos + 1] != '*') {
            return false;
        }

        const bool is_doc =
            m_pos + 2 < m_source.size() &&
            (m_source[m_pos + 2] == '*' || m_source[m_pos + 2] == '!');
        m_pos += 2;
        std::size_t depth = 1;
        while (m_pos < m_source.size() && depth != 0) {
            if (m_pos + 1 < m_source.size() && m_source[m_pos] == '/' &&
                m_source[m_pos + 1] == '*') {
                ++depth;
                m_pos += 2;
            } else if (m_pos + 1 < m_source.size() && m_source[m_pos] == '*' &&
                       m_source[m_pos + 1] == '/') {
                --depth;
                m_pos += 2;
            } else {
                ++m_pos;
            }
        }

        if (depth != 0) {
            documentation =
                makeToken(Token::Tag::T_ERR_UNTERMINATED_COMMENT, start);
            return true;
        }
        if (is_doc) {
            documentation = makeToken(Token::Tag::T_DOC_COMMENT, start);
            return true;
        }
    }
    return false;
}

Token Lexer::scanToken() noexcept {
    if (m_pos >= m_source.size()) {
        return makeToken(Token::Tag::T_EOF, m_source.size());
    }

    const std::size_t start = m_pos;
    const unsigned char c = static_cast<unsigned char>(m_source[m_pos]);
    if (c == 0) {
        ++m_pos;
        return makeToken(Token::Tag::T_ERR_NULL_CHAR, start);
    }
    if (isIdentifierStart(c)) {
        if (c >= 0x80 && !decodeUtf8(m_source, m_pos).valid) {
            ++m_pos;
            return makeToken(Token::Tag::T_ERR_INVALID_UTF8, start);
        }
        return scanIdentifier(start);
    }
    if (c >= '0' && c <= '9') {
        return scanNumber(start);
    }
    if (c == '"' || c == '\'') {
        return scanString(static_cast<char>(c), start);
    }
    if (c == '.' && m_pos + 1 < m_source.size() && m_source[m_pos + 1] >= '0' &&
        m_source[m_pos + 1] <= '9') {
        return scanNumber(start);
    }

    const auto match = [this](char first, char second) noexcept {
        return m_pos + 1 < m_source.size() && m_source[m_pos] == first &&
               m_source[m_pos + 1] == second;
    };
    const auto take = [this, start](Token::Tag tag,
                                    std::size_t length) noexcept {
        m_pos += length;
        return makeToken(tag, start);
    };

    if (match(':', ':'))
        return take(Token::Tag::T_COLONCOLON, 2);
    if (match(':', '='))
        return take(Token::Tag::T_COLONEQ, 2);
    if (match('.', '.'))
        return take(Token::Tag::T_DOTDOT, 2);
    if (match('.', '=') && m_pos + 2 < m_source.size() &&
        m_source[m_pos + 2] == '=')
        return take(Token::Tag::T_DOTEQ, 3);
    if (match('.', '!') && m_pos + 2 < m_source.size() &&
        m_source[m_pos + 2] == '=')
        return take(Token::Tag::T_DOTNEQ, 3);
    if (match('.', '='))
        return take(Token::Tag::T_DOTASSIGN, 2);
    if (match('+', '+'))
        return take(Token::Tag::T_INC, 2);
    if (match('-', '-'))
        return take(Token::Tag::T_DEC, 2);
    if (match('-', '>'))
        return take(Token::Tag::T_ARROW, 2);
    if (match('=', '='))
        return take(Token::Tag::T_EQ, 2);
    if (match('=', '>'))
        return take(Token::Tag::T_FATARROW, 2);
    if (match('!', '='))
        return take(Token::Tag::T_NEQ, 2);
    if (match('<', '='))
        return take(Token::Tag::T_LTEQ, 2);
    if (match('>', '='))
        return take(Token::Tag::T_GTEQ, 2);
    if (match('<', '<')) {
        if (m_pos + 2 < m_source.size() && m_source[m_pos + 2] == '=')
            return take(Token::Tag::T_SHLEQ, 3);
        return take(Token::Tag::T_SHL, 2);
    }
    if (match('>', '>')) {
        if (m_pos + 2 < m_source.size() && m_source[m_pos + 2] == '=')
            return take(Token::Tag::T_SHREQ, 3);
        return take(Token::Tag::T_SHR, 2);
    }
    if (match('&', '&'))
        return take(Token::Tag::T_ANDAND, 2);
    if (match('|', '|'))
        return take(Token::Tag::T_OROR, 2);

    if (m_pos + 1 < m_source.size() && m_source[m_pos + 1] == '=') {
        switch (c) {
            case '+':
                return take(Token::Tag::T_PLUSEQ, 2);
            case '-':
                return take(Token::Tag::T_MINUSEQ, 2);
            case '*':
                return take(Token::Tag::T_MULEQ, 2);
            case '/':
                return take(Token::Tag::T_DIVEQ, 2);
            case '%':
                return take(Token::Tag::T_MODEQ, 2);
            case '&':
                return take(Token::Tag::T_ANDEQ, 2);
            case '|':
                return take(Token::Tag::T_OREQ, 2);
            case '^':
                return take(Token::Tag::T_XOREQ, 2);
            default:
                break;
        }
    }

    ++m_pos;
    switch (c) {
        case '(':
            return makeToken(Token::Tag::T_LPAREN, start);
        case ')':
            return makeToken(Token::Tag::T_RPAREN, start);
        case '[':
            return makeToken(Token::Tag::T_LBRACKET, start);
        case ']':
            return makeToken(Token::Tag::T_RBRACKET, start);
        case '{':
            return makeToken(Token::Tag::T_LCURLY, start);
        case '}':
            return makeToken(Token::Tag::T_RCURLY, start);
        case ',':
            return makeToken(Token::Tag::T_COMMA, start);
        case ';':
            return makeToken(Token::Tag::T_SEMI, start);
        case ':':
            return makeToken(Token::Tag::T_COLON, start);
        case '?':
            return makeToken(Token::Tag::T_QUESTION, start);
        case '.':
            return makeToken(Token::Tag::T_DOT, start);
        case '+':
            return makeToken(Token::Tag::T_PLUS, start);
        case '-':
            return makeToken(Token::Tag::T_MINUS, start);
        case '*':
            return makeToken(Token::Tag::T_MUL, start);
        case '/':
            return makeToken(Token::Tag::T_DIV, start);
        case '%':
            return makeToken(Token::Tag::T_MOD, start);
        case '=':
            return makeToken(Token::Tag::T_ASSIGN, start);
        case '!':
            return makeToken(Token::Tag::T_NOT, start);
        case '~':
            return makeToken(Token::Tag::T_BITNOT, start);
        case '&':
            return makeToken(Token::Tag::T_BITAND, start);
        case '|':
            return makeToken(Token::Tag::T_BITOR, start);
        case '^':
            return makeToken(Token::Tag::T_XOR, start);
        case '<':
            return makeToken(Token::Tag::T_LT, start);
        case '>':
            return makeToken(Token::Tag::T_GT, start);
        default:
            return makeToken(Token::Tag::T_ERR_UNKNOWN_CHAR, start);
    }
}

Token Lexer::scanIdentifier(std::size_t start) noexcept {
    const Utf8 first = decodeUtf8(m_source, m_pos);
    m_pos += first.length;
    while (m_pos < m_source.size()) {
        const unsigned char next = static_cast<unsigned char>(m_source[m_pos]);
        if (next < 0x80) {
            if (!isIdentifierContinue(next)) {
                break;
            }
            ++m_pos;
            continue;
        }
        const Utf8 decoded = decodeUtf8(m_source, m_pos);
        if (!decoded.valid || isUnicodeSpace(decoded.code_point)) {
            break;
        }
        m_pos += decoded.length;
    }
    const std::string_view text = m_source.substr(start, m_pos - start);
    return makeToken(Token::getKeyword(text), start);
}

Token Lexer::scanNumber(std::size_t start) noexcept {
    unsigned base = 10;
    bool is_float = m_source[m_pos] == '.';
    if (is_float) {
        ++m_pos;
    } else if (m_pos + 1 < m_source.size() && m_source[m_pos] == '0') {
        const char prefix = m_source[m_pos + 1];
        if (prefix == 'x' || prefix == 'X')
            base = 16;
        else if (prefix == 'b' || prefix == 'B')
            base = 2;
        else if (prefix == 'o' || prefix == 'O')
            base = 8;
        if (base != 10)
            m_pos += 2;
    }

    const std::size_t digit_start = m_pos;
    while (m_pos < m_source.size() &&
           (isDigit(m_source[m_pos], base) || m_source[m_pos] == '_'))
        ++m_pos;
    if (m_pos == digit_start)
        return makeToken(Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS, start);
    if (base != 10 && m_pos < m_source.size() && m_source[m_pos] >= '0' &&
        m_source[m_pos] <= '9') {
        while (m_pos < m_source.size() && m_source[m_pos] >= '0' &&
               m_source[m_pos] <= '9')
            ++m_pos;
        return makeToken(Token::Tag::T_ERR_INVALID_DIGIT_FOR_BASE, start);
    }

    if (!is_float && base == 10 && m_pos + 1 < m_source.size() &&
        m_source[m_pos] == '.' && m_source[m_pos + 1] != '.') {
        is_float = true;
        ++m_pos;
        while (m_pos < m_source.size() &&
               (isDigit(m_source[m_pos]) || m_source[m_pos] == '_'))
            ++m_pos;
    }
    if (base == 10 && m_pos < m_source.size() &&
        (m_source[m_pos] == 'e' || m_source[m_pos] == 'E')) {
        is_float = true;
        ++m_pos;
        if (m_pos < m_source.size() &&
            (m_source[m_pos] == '+' || m_source[m_pos] == '-'))
            ++m_pos;
        const std::size_t exponent_start = m_pos;
        while (m_pos < m_source.size() &&
               (isDigit(m_source[m_pos]) || m_source[m_pos] == '_'))
            ++m_pos;
        if (m_pos == exponent_start)
            return makeToken(Token::Tag::T_ERR_EMPTY_EXPONENT, start);
    }
    if (m_pos < m_source.size() &&
        isIdentifierStart(static_cast<unsigned char>(m_source[m_pos]))) {
        // Suffixes name type aliases, so the spelling is open-ended: the
        // parser resolves whether it names a built-in or user alias. The
        // lexer only classifies obviously floating suffixes (`f`, `f128`,
        // `bf16`, ...) so `7f` and `7f128` are float literals.
        const std::size_t suffix_start = m_pos;
        while (
            m_pos < m_source.size() &&
            isIdentifierContinue(static_cast<unsigned char>(m_source[m_pos])))
            ++m_pos;
        const std::string_view suffix =
            m_source.substr(suffix_start, m_pos - suffix_start);
        const char first = suffix.front();
        const bool float_suffix =
            first == 'f' || first == 'F' ||
            (suffix.size() > 1 && (first == 'b' || first == 'B') &&
             (suffix[1] == 'f' || suffix[1] == 'F'));
        is_float = is_float || float_suffix;
    }
    return makeToken(is_float ? Token::Tag::T_FLTLIT : Token::Tag::T_INTLIT,
                     start);
}

Token Lexer::scanString(char quote, std::size_t start) noexcept {
    ++m_pos;
    bool invalid_escape = false;
    bool unescaped_control = false;
    std::size_t character_count = 0;
    while (m_pos < m_source.size()) {
        const char c = m_source[m_pos++];
        if (c == quote) {
            if (invalid_escape)
                return makeToken(Token::Tag::T_ERR_INVALID_ESCAPE_SEQUENCE,
                                 start);
            if (unescaped_control)
                return makeToken(Token::Tag::T_ERR_UNESCAPED_CONTROL_CHAR,
                                 start);
            if (quote == '\'' && character_count == 0)
                return makeToken(Token::Tag::T_ERR_EMPTY_CHAR_LITERAL, start);
            if (quote == '\'' && character_count > 1)
                return makeToken(Token::Tag::T_ERR_MULTI_CHAR_IN_CHAR_LITERAL,
                                 start);
            if (quote == '\'') {
                // Character literals may carry a primitive type suffix such
                // as `'A'u8`. The suffix stays in the token spelling; the
                // parser and AST decoder interpret the scalar value.
                while (m_pos < m_source.size() &&
                       isIdentifierContinue(
                           static_cast<unsigned char>(m_source[m_pos]))) {
                    ++m_pos;
                }
                return makeToken(Token::Tag::T_CHARLIT, start);
            }
            return makeToken(Token::Tag::T_STRLIT, start);
        }
        if (c == '\n' || c == '\r') {
            return makeToken(quote == '"'
                                 ? Token::Tag::T_ERR_UNTERMINATED_STRING
                                 : Token::Tag::T_ERR_UNTERMINATED_CHAR,
                             start);
        }
        if (static_cast<unsigned char>(c) < 0x20) {
            unescaped_control = true;
            continue;
        }
        if (c == '\\') {
            if (m_pos >= m_source.size())
                break;
            const char escape = m_source[m_pos++];
            if (quote == '\'' || (quote == '"' && escape != '\0'))
                ++character_count;
            if (escape == 'x') {
                for (int digit = 0; digit < 2; ++digit) {
                    if (m_pos >= m_source.size() ||
                        !isHexDigit(m_source[m_pos])) {
                        invalid_escape = true;
                        break;
                    }
                    ++m_pos;
                }
            } else if (escape == 'u' || escape == 'U') {
                if (escape == 'u' && m_pos < m_source.size() &&
                    m_source[m_pos] == '{') {
                    ++m_pos;
                    std::size_t digits = 0;
                    while (m_pos < m_source.size() &&
                           isHexDigit(m_source[m_pos])) {
                        ++digits;
                        ++m_pos;
                    }
                    if (digits == 0 || m_pos >= m_source.size() ||
                        m_source[m_pos] != '}')
                        invalid_escape = true;
                    else
                        ++m_pos;
                } else {
                    const std::size_t required_digits = escape == 'u' ? 4 : 8;
                    for (std::size_t digit = 0; digit < required_digits;
                         ++digit) {
                        if (m_pos >= m_source.size() ||
                            !isHexDigit(m_source[m_pos])) {
                            invalid_escape = true;
                            break;
                        }
                        ++m_pos;
                    }
                }
            } else if (escape != '\\' && escape != '\'' && escape != '"' &&
                       escape != 'n' && escape != 'r' && escape != 't' &&
                       escape != '0') {
                invalid_escape = true;
            }
        } else if (quote == '\'' &&
                   (static_cast<unsigned char>(c) & 0xC0) != 0x80) {
            ++character_count;
        }
    }
    return makeToken(quote == '"' ? Token::Tag::T_ERR_UNTERMINATED_STRING
                                  : Token::Tag::T_ERR_UNTERMINATED_CHAR,
                     start);
}

}  // namespace cora::lexer
