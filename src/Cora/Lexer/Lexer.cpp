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
 * @brief Returns true when `c` is an ASCII decimal digit.
 *
 * @param[in] c Candidate character.
 * @return True for `0` through `9`.
 */
[[nodiscard]] bool isDecimalDigit(char c) noexcept {
    return c >= '0' && c <= '9';
}

/**
 * @brief Returns true when `c` is a digit in `base`.
 *
 * @param[in] c Candidate character.
 * @param[in] base Numeric base (2, 8, 10, or 16).
 * @return True when the character is valid for the base.
 */
[[nodiscard]] bool isDigit(char c, unsigned base = 10) noexcept {
    if (isDecimalDigit(c)) {
        return static_cast<unsigned>(c - '0') < base;
    }
    if (base == 16 && c >= 'a' && c <= 'f') {
        return true;
    }
    return base == 16 && c >= 'A' && c <= 'F';
}

/**
 * @brief Returns true when `c` is a hexadecimal digit.
 *
 * @param[in] c Candidate character.
 * @return True for `0-9`, `a-f`, and `A-F`.
 */
[[nodiscard]] bool isHexDigit(char c) noexcept { return isDigit(c, 16); }

/**
 * @brief Returns the numeric value of a hexadecimal digit.
 *
 * @param[in] c Valid hexadecimal digit.
 * @return Value in the range 0 through 15.
 */
[[nodiscard]] std::uint32_t hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<std::uint32_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<std::uint32_t>(c - 'a' + 10);
    }
    return static_cast<std::uint32_t>(c - 'A' + 10);
}

/**
 * @brief Returns true when `value` is a valid Unicode scalar value.
 *
 * @param[in] value Decoded code point.
 * @return True when not a surrogate and not above `U+10FFFF`.
 */
[[nodiscard]] bool isValidScalar(std::uint32_t value) noexcept {
    return value <= 0x10FFFF && !(value >= 0xD800 && value <= 0xDFFF);
}

/**
 * @brief Consumes an identifier-shaped suffix starting at `pos`.
 *
 * The suffix must begin with a valid identifier-start scalar and continues
 * through valid identifier characters, validating UTF-8 along the way.
 *
 * @param[in] source Source bytes.
 * @param[in,out] pos Offset advanced when a suffix is present.
 * @return True when at least one identifier character was consumed.
 */
[[nodiscard]] bool consumeIdentifierSuffix(std::string_view source,
                                           std::size_t& pos) noexcept {
    if (pos >= source.size()) {
        return false;
    }
    const std::size_t start = pos;
    const unsigned char first = static_cast<unsigned char>(source[pos]);
    if (first < 0x80) {
        if (!isIdentifierStart(first)) {
            return false;
        }
        ++pos;
    } else {
        const Utf8 decoded = decodeUtf8(source, pos);
        if (!decoded.valid || isUnicodeSpace(decoded.code_point)) {
            return false;
        }
        pos += decoded.length;
    }

    while (pos < source.size()) {
        const unsigned char c = static_cast<unsigned char>(source[pos]);
        if (c < 0x80) {
            if (!isIdentifierContinue(c)) {
                break;
            }
            ++pos;
            continue;
        }
        const Utf8 decoded = decodeUtf8(source, pos);
        if (!decoded.valid || isUnicodeSpace(decoded.code_point)) {
            break;
        }
        pos += decoded.length;
    }
    return pos != start;
}

/**
 * @brief Validates and consumes one backslash escape sequence.
 *
 * `pos` must point at the character immediately after the backslash. On
 * success it advances past the complete escape. On failure it advances over
 * the bytes that belong to the malformed escape when possible and stores the
 * most specific error tag in `error`.
 *
 * @param[in] source Source bytes.
 * @param[in,out] pos Cursor after the backslash.
 * @param[out] error Error classification on failure.
 * @return True when the escape is valid.
 */
[[nodiscard]] bool scanEscapeSequence(std::string_view source, std::size_t& pos,
                                      Token::Tag& error) noexcept {
    if (pos >= source.size()) {
        error = Token::Tag::T_ERR_INVALID_ESCAPE_SEQUENCE;
        return false;
    }
    const char escape = source[pos++];
    switch (escape) {
        case 'n':
        case 'r':
        case 't':
        case '\\':
        case '\'':
        case '"':
            return true;
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7': {
            for (unsigned count = 1; count < 3 && pos < source.size();
                 ++count) {
                if (source[pos] < '0' || source[pos] > '7') {
                    break;
                }
                ++pos;
            }
            return true;
        }
        case 'x': {
            for (unsigned digit = 0; digit < 2; ++digit) {
                if (pos >= source.size() || !isHexDigit(source[pos])) {
                    error = Token::Tag::T_ERR_INVALID_HEX_ESCAPE;
                    return false;
                }
                ++pos;
            }
            return true;
        }
        case 'u':
        case 'U': {
            if (escape == 'u' && pos < source.size() && source[pos] == '{') {
                ++pos;
                std::uint32_t value = 0;
                std::size_t digits = 0;
                bool too_many = false;
                while (pos < source.size() && source[pos] != '}') {
                    if (!isHexDigit(source[pos])) {
                        error = Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE;
                        return false;
                    }
                    if (digits >= 8) {
                        too_many = true;
                    } else {
                        value = (value << 4) | hexValue(source[pos]);
                    }
                    ++digits;
                    ++pos;
                }
                if (pos >= source.size() || source[pos] != '}' || digits == 0 ||
                    too_many || !isValidScalar(value)) {
                    error = Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE;
                    return false;
                }
                ++pos;
                return true;
            }
            const std::size_t required = escape == 'u' ? 4 : 8;
            std::uint32_t value = 0;
            for (std::size_t digit = 0; digit < required; ++digit) {
                if (pos >= source.size() || !isHexDigit(source[pos])) {
                    error = Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE;
                    return false;
                }
                value = (value << 4) | hexValue(source[pos]);
                ++pos;
            }
            if (!isValidScalar(value)) {
                error = Token::Tag::T_ERR_INVALID_UNICODE_ESCAPE;
                return false;
            }
            return true;
        }
        default:
            error = Token::Tag::T_ERR_INVALID_ESCAPE_SEQUENCE;
            return false;
    }
}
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
                m_pos + 2 < m_source.size() && m_source[m_pos + 2] == '!';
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
            m_pos + 2 < m_source.size() && m_source[m_pos + 2] == '!';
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
    if (c == '"') {
        return scanNormalString(start);
    }
    if (c == '\'') {
        return scanCharacter(start, false);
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

    if (match(':', ':')) {
        return take(Token::Tag::T_COLONCOLON, 2);
    }
    if (match(':', '=')) {
        return take(Token::Tag::T_COLONEQ, 2);
    }
    if (match('.', '.')) {
        return take(Token::Tag::T_DOTDOT, 2);
    }
    if (match('.', '=') && m_pos + 2 < m_source.size() &&
        m_source[m_pos + 2] == '=') {
        return take(Token::Tag::T_DOTEQ, 3);
    }
    if (match('.', '!') && m_pos + 2 < m_source.size() &&
        m_source[m_pos + 2] == '=') {
        return take(Token::Tag::T_DOTNEQ, 3);
    }
    if (match('.', '=')) {
        return take(Token::Tag::T_DOTASSIGN, 2);
    }
    if (match('+', '+')) {
        return take(Token::Tag::T_INC, 2);
    }
    if (match('-', '-')) {
        return take(Token::Tag::T_DEC, 2);
    }
    if (match('-', '>')) {
        return take(Token::Tag::T_ARROW, 2);
    }
    if (match('=', '=')) {
        return take(Token::Tag::T_EQ, 2);
    }
    if (match('=', '>')) {
        return take(Token::Tag::T_FATARROW, 2);
    }
    if (match('!', '=')) {
        return take(Token::Tag::T_NEQ, 2);
    }
    if (match('<', '=')) {
        return take(Token::Tag::T_LTEQ, 2);
    }
    if (match('>', '=')) {
        return take(Token::Tag::T_GTEQ, 2);
    }
    if (match('<', '<')) {
        if (m_pos + 2 < m_source.size() && m_source[m_pos + 2] == '=') {
            return take(Token::Tag::T_SHLEQ, 3);
        }
        return take(Token::Tag::T_SHL, 2);
    }
    if (match('>', '>')) {
        if (m_pos + 2 < m_source.size() && m_source[m_pos + 2] == '=') {
            return take(Token::Tag::T_SHREQ, 3);
        }
        return take(Token::Tag::T_SHR, 2);
    }
    if (match('&', '&')) {
        return take(Token::Tag::T_ANDAND, 2);
    }
    if (match('|', '|')) {
        return take(Token::Tag::T_OROR, 2);
    }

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
    if (m_pos >= m_source.size()) {
        return makeToken(Token::getKeyword(text), start);
    }
    const char quote = m_source[m_pos];
    if (quote != '"' && quote != '\'') {
        return makeToken(Token::getKeyword(text), start);
    }

    const bool is_width = text == "u7" || text == "u8" || text == "u16" ||
                          text == "u21" || text == "u32";
    const bool is_raw_width = text == "u7R" || text == "u8R" ||
                              text == "u16R" || text == "u21R" ||
                              text == "u32R";
    const bool is_raw_marker = text == "r" || text == "R";

    if (quote == '\'') {
        if (is_raw_marker) {
            return scanCharacter(start, true);
        }
        if (is_width) {
            return scanCharacter(start, false);
        }
    } else {
        if (is_width) {
            return scanNormalString(start);
        }
        if (is_raw_marker || is_raw_width) {
            return scanRawString(start);
        }
    }

    const bool looks_raw = [](std::string_view id) noexcept {
        if (id.size() < 2) {
            return false;
        }
        const char last = id.back();
        if (last != 'R' && last != 'r') {
            return false;
        }
        if (id.front() == 'r' || id.front() == 'R') {
            return true;
        }
        return id.front() == 'u' && id.size() >= 3 && id[1] >= '0' &&
               id[1] <= '9';
    }(text);
    const Token::Tag tag = looks_raw
                               ? Token::Tag::T_ERR_INVALID_RAW_STRING_PREFIX
                               : Token::Tag::T_ERR_UNKNOWN_LITERAL_PREFIX;
    return scanLiteralPrefixError(tag, start);
}

Token Lexer::scanLiteralPrefixError(Token::Tag tag,
                                    std::size_t start) noexcept {
    const char quote = m_source[m_pos];
    const bool raw_like = tag == Token::Tag::T_ERR_INVALID_RAW_STRING_PREFIX;
    ++m_pos;  // Opening quote.

    if (raw_like && quote == '"') {
        if (m_pos < m_source.size() && m_source[m_pos] == '{') {
            while (m_pos < m_source.size()) {
                if (m_source[m_pos] == '}' && m_pos + 1 < m_source.size() &&
                    m_source[m_pos + 1] == '"') {
                    m_pos += 2;
                    break;
                }
                ++m_pos;
            }
        } else {
            std::size_t probe = m_pos;
            const std::size_t delimiter_start = probe;
            if (consumeIdentifierSuffix(m_source, probe) &&
                probe < m_source.size() && m_source[probe] == '(') {
                const std::string_view delimiter =
                    m_source.substr(delimiter_start, probe - delimiter_start);
                m_pos = probe + 1;
                while (m_pos < m_source.size()) {
                    if (m_source[m_pos] == ')') {
                        const std::size_t after = m_pos + 1;
                        if (after + delimiter.size() < m_source.size() &&
                            m_source.substr(after, delimiter.size()) ==
                                delimiter &&
                            m_source[after + delimiter.size()] == '"') {
                            m_pos = after + delimiter.size() + 1;
                            break;
                        }
                    }
                    ++m_pos;
                }
            } else {
                while (m_pos < m_source.size()) {
                    const char c = m_source[m_pos++];
                    if (c == '"') {
                        break;
                    }
                }
            }
        }
    } else {
        while (m_pos < m_source.size()) {
            const char c = m_source[m_pos];
            if (c == quote) {
                ++m_pos;
                break;
            }
            if ((c == '\n' || c == '\r') && !raw_like) {
                break;
            }
            if (c == '\\' && !raw_like && m_pos + 1 < m_source.size()) {
                m_pos += 2;
                continue;
            }
            ++m_pos;
        }
    }
    (void)consumeIdentifierSuffix(m_source, m_pos);
    return makeToken(tag, start);
}

Token Lexer::scanNumber(std::size_t start) noexcept {
    bool is_float = false;

    const auto consumeDigits =
        [this](unsigned base, bool requireLeadingDigit) noexcept -> bool {
        if (requireLeadingDigit &&
            (m_pos >= m_source.size() || !isDigit(m_source[m_pos], base))) {
            return false;
        }
        bool saw_digit = false;
        while (m_pos < m_source.size()) {
            const char c = m_source[m_pos];
            if (isDigit(c, base)) {
                saw_digit = true;
                ++m_pos;
            } else if (c == '_') {
                ++m_pos;
            } else {
                break;
            }
        }
        return saw_digit;
    };
    const auto scanExponent = [this]() noexcept -> bool {
        ++m_pos;
        if (m_pos < m_source.size() &&
            (m_source[m_pos] == '+' || m_source[m_pos] == '-')) {
            ++m_pos;
        }
        if (m_pos >= m_source.size() || !isDecimalDigit(m_source[m_pos])) {
            while (
                m_pos < m_source.size() &&
                (isDecimalDigit(m_source[m_pos]) || m_source[m_pos] == '_')) {
                ++m_pos;
            }
            return false;
        }
        ++m_pos;
        while (m_pos < m_source.size() &&
               (isDecimalDigit(m_source[m_pos]) || m_source[m_pos] == '_')) {
            ++m_pos;
        }
        return true;
    };
    const auto consumeNumericRemainder = [this]() noexcept {
        while (m_pos < m_source.size() &&
               (isDecimalDigit(m_source[m_pos]) || m_source[m_pos] == '_')) {
            ++m_pos;
        }
        (void)consumeIdentifierSuffix(m_source, m_pos);
    };
    const auto consumeSuffix = [this, &is_float]() noexcept {
        const std::size_t suffix_start = m_pos;
        if (!consumeIdentifierSuffix(m_source, m_pos)) {
            return;
        }
        const std::string_view suffix =
            m_source.substr(suffix_start, m_pos - suffix_start);
        const char first = suffix.front();
        const bool float_suffix =
            first == 'f' || first == 'F' ||
            (suffix.size() > 1 && (first == 'b' || first == 'B') &&
             (suffix[1] == 'f' || suffix[1] == 'F'));
        if (float_suffix) {
            is_float = true;
        }
    };

    if (m_source[m_pos] == '.') {
        is_float = true;
        ++m_pos;
        (void)consumeDigits(10, false);
        if (m_pos < m_source.size() &&
            (m_source[m_pos] == 'e' || m_source[m_pos] == 'E')) {
            if (!scanExponent()) {
                return makeToken(Token::Tag::T_ERR_EMPTY_EXPONENT, start);
            }
        }
        consumeSuffix();
        return makeToken(Token::Tag::T_FLTLIT, start);
    }

    unsigned base = 10;
    bool hex = false;
    bool binary = false;
    if (m_source[m_pos] == '0' && m_pos + 1 < m_source.size()) {
        const char prefix = m_source[m_pos + 1];
        if (prefix == 'x' || prefix == 'X') {
            base = 16;
            hex = true;
            m_pos += 2;
        } else if (prefix == 'b' || prefix == 'B') {
            base = 2;
            binary = true;
            m_pos += 2;
        } else if (prefix == 'o' || prefix == 'O') {
            base = 8;
            m_pos += 2;
        } else if (prefix >= '0' && prefix <= '7') {
            // A leading zero followed by an octal digit selects octal, but a
            // fractional part or decimal exponent still makes the literal a
            // decimal float. Look ahead through the digits to avoid splitting
            // forms such as `07.5` or `07e2`.
            std::size_t probe = m_pos + 1;
            while (
                probe < m_source.size() &&
                (isDecimalDigit(m_source[probe]) || m_source[probe] == '_')) {
                ++probe;
            }
            const bool decimal_float =
                probe < m_source.size() &&
                ((m_source[probe] == '.' && !(probe + 1 < m_source.size() &&
                                              m_source[probe + 1] == '.')) ||
                 m_source[probe] == 'e' || m_source[probe] == 'E');
            if (!decimal_float) {
                base = 8;
            }
        }
    }

    const bool has_digits = consumeDigits(base, true);
    if (base != 10 && m_pos < m_source.size() &&
        isDecimalDigit(m_source[m_pos])) {
        consumeNumericRemainder();
        return makeToken(Token::Tag::T_ERR_INVALID_DIGIT_FOR_BASE, start);
    }
    if (!has_digits) {
        consumeNumericRemainder();
        return makeToken(Token::Tag::T_ERR_EMPTY_NUMERIC_DIGITS, start);
    }

    if (hex) {
        bool had_dot = false;
        if (m_pos < m_source.size() && m_source[m_pos] == '.' &&
            !(m_pos + 1 < m_source.size() && m_source[m_pos + 1] == '.')) {
            had_dot = true;
            ++m_pos;
            (void)consumeDigits(16, false);
        }
        bool has_exponent = false;
        if (m_pos < m_source.size() &&
            (m_source[m_pos] == 'p' || m_source[m_pos] == 'P')) {
            has_exponent = true;
            if (!scanExponent()) {
                return makeToken(Token::Tag::T_ERR_EMPTY_EXPONENT, start);
            }
        }
        consumeSuffix();
        if (!had_dot && !has_exponent) {
            return makeToken(
                is_float ? Token::Tag::T_FLTLIT : Token::Tag::T_INTLIT, start);
        }
        if (had_dot && !has_exponent) {
            return makeToken(Token::Tag::T_ERR_HEX_FLOAT_MISSING_EXPONENT,
                             start);
        }
        return makeToken(Token::Tag::T_FLTLIT, start);
    }

    if (binary) {
        bool had_dot = false;
        if (m_pos < m_source.size() && m_source[m_pos] == '.' &&
            !(m_pos + 1 < m_source.size() && m_source[m_pos + 1] == '.')) {
            had_dot = true;
            ++m_pos;
            (void)consumeDigits(2, false);
            if (m_pos < m_source.size() && isDecimalDigit(m_source[m_pos])) {
                consumeNumericRemainder();
                return makeToken(Token::Tag::T_ERR_INVALID_DIGIT_FOR_BASE,
                                 start);
            }
        }
        if (!had_dot) {
            consumeSuffix();
            return makeToken(
                is_float ? Token::Tag::T_FLTLIT : Token::Tag::T_INTLIT, start);
        }
        if (m_pos < m_source.size() &&
            (m_source[m_pos] == 'p' || m_source[m_pos] == 'P')) {
            if (!scanExponent()) {
                return makeToken(Token::Tag::T_ERR_EMPTY_EXPONENT, start);
            }
            consumeSuffix();
            return makeToken(Token::Tag::T_FLTLIT, start);
        }
        consumeSuffix();
        return makeToken(Token::Tag::T_ERR_HEX_FLOAT_MISSING_EXPONENT, start);
    }

    if (base == 10) {
        if (m_pos < m_source.size() && m_source[m_pos] == '.' &&
            !(m_pos + 1 < m_source.size() && m_source[m_pos + 1] == '.')) {
            is_float = true;
            ++m_pos;
            (void)consumeDigits(10, false);
        }
        if (m_pos < m_source.size() &&
            (m_source[m_pos] == 'e' || m_source[m_pos] == 'E')) {
            is_float = true;
            if (!scanExponent()) {
                return makeToken(Token::Tag::T_ERR_EMPTY_EXPONENT, start);
            }
        }
    }
    consumeSuffix();
    return makeToken(is_float ? Token::Tag::T_FLTLIT : Token::Tag::T_INTLIT,
                     start);
}

Token Lexer::scanCharacter(std::size_t start, bool raw) noexcept {
    ++m_pos;  // Opening single quote.

    bool invalid_utf8 = false;
    bool unescaped_control = false;
    bool has_escape_error = false;
    Token::Tag escape_error = Token::Tag::T_EOF;
    std::size_t character_count = 0;
    bool closed = false;

    while (m_pos < m_source.size()) {
        const unsigned char c = static_cast<unsigned char>(m_source[m_pos]);
        if (c == '\'') {
            ++m_pos;
            closed = true;
            break;
        }
        if (c == '\n' || c == '\r') {
            ++m_pos;
            break;
        }
        if (c < 0x20) {
            unescaped_control = true;
            ++m_pos;
            continue;
        }
        if (!raw && c == '\\') {
            ++m_pos;
            if (m_pos >= m_source.size()) {
                break;
            }
            if (m_source[m_pos] == '\n' || m_source[m_pos] == '\r') {
                break;
            }
            Token::Tag error = Token::Tag::T_EOF;
            if (!scanEscapeSequence(m_source, m_pos, error)) {
                if (!has_escape_error) {
                    has_escape_error = true;
                    escape_error = error;
                }
            } else {
                ++character_count;
            }
            continue;
        }
        if (c >= 0x80) {
            const Utf8 decoded = decodeUtf8(m_source, m_pos);
            if (!decoded.valid) {
                invalid_utf8 = true;
                ++m_pos;
                continue;
            }
            m_pos += decoded.length;
            ++character_count;
            continue;
        }
        ++m_pos;
        ++character_count;
    }

    if (!closed) {
        return makeToken(Token::Tag::T_ERR_UNTERMINATED_CHAR, start);
    }
    (void)consumeIdentifierSuffix(m_source, m_pos);
    if (invalid_utf8) {
        return makeToken(Token::Tag::T_ERR_INVALID_UTF8, start);
    }
    if (has_escape_error) {
        return makeToken(escape_error, start);
    }
    if (unescaped_control) {
        return makeToken(Token::Tag::T_ERR_UNESCAPED_CONTROL_CHAR, start);
    }
    if (character_count == 0) {
        return makeToken(Token::Tag::T_ERR_EMPTY_CHAR_LITERAL, start);
    }
    if (character_count > 1) {
        return makeToken(Token::Tag::T_ERR_MULTI_CHAR_IN_CHAR_LITERAL, start);
    }
    return makeToken(Token::Tag::T_CHARLIT, start);
}

Token Lexer::scanNormalString(std::size_t start) noexcept {
    ++m_pos;  // Opening double quote.

    bool invalid_utf8 = false;
    bool unescaped_control = false;
    bool has_escape_error = false;
    Token::Tag escape_error = Token::Tag::T_EOF;
    bool closed = false;

    while (m_pos < m_source.size()) {
        const unsigned char c = static_cast<unsigned char>(m_source[m_pos]);
        if (c == '"') {
            ++m_pos;
            closed = true;
            break;
        }
        if (c == '\n' || c == '\r') {
            ++m_pos;
            break;
        }
        if (c < 0x20) {
            unescaped_control = true;
            ++m_pos;
            continue;
        }
        if (c == '\\') {
            ++m_pos;
            if (m_pos >= m_source.size()) {
                break;
            }
            const char next = m_source[m_pos];
            if (next == '\n') {
                ++m_pos;
                continue;
            }
            if (next == '\r') {
                ++m_pos;
                if (m_pos < m_source.size() && m_source[m_pos] == '\n') {
                    ++m_pos;
                }
                continue;
            }
            Token::Tag error = Token::Tag::T_EOF;
            if (!scanEscapeSequence(m_source, m_pos, error) &&
                !has_escape_error) {
                has_escape_error = true;
                escape_error = error;
            }
            continue;
        }
        if (c >= 0x80) {
            const Utf8 decoded = decodeUtf8(m_source, m_pos);
            if (!decoded.valid) {
                invalid_utf8 = true;
                ++m_pos;
                continue;
            }
            m_pos += decoded.length;
            continue;
        }
        ++m_pos;
    }

    if (!closed) {
        return makeToken(Token::Tag::T_ERR_UNTERMINATED_STRING, start);
    }
    (void)consumeIdentifierSuffix(m_source, m_pos);
    if (invalid_utf8) {
        return makeToken(Token::Tag::T_ERR_INVALID_UTF8, start);
    }
    if (has_escape_error) {
        return makeToken(escape_error, start);
    }
    if (unescaped_control) {
        return makeToken(Token::Tag::T_ERR_UNESCAPED_CONTROL_CHAR, start);
    }
    return makeToken(Token::Tag::T_STRLIT, start);
}

Token Lexer::scanRawString(std::size_t start) noexcept {
    ++m_pos;  // Opening double quote.

    enum class RawMode { Plain, Brace, Delimited };
    RawMode mode = RawMode::Plain;
    std::string_view delimiter;

    if (m_pos < m_source.size() && m_source[m_pos] == '{') {
        mode = RawMode::Brace;
    } else {
        std::size_t probe = m_pos;
        const std::size_t delimiter_start = probe;
        if (consumeIdentifierSuffix(m_source, probe) &&
            probe < m_source.size() && m_source[probe] == '(') {
            delimiter =
                m_source.substr(delimiter_start, probe - delimiter_start);
            mode = RawMode::Delimited;
            m_pos = probe + 1;
        }
    }

    bool invalid_utf8 = false;
    bool has_null = false;
    bool closed = false;

    while (m_pos < m_source.size()) {
        if (mode == RawMode::Plain) {
            if (m_source[m_pos] == '"') {
                ++m_pos;
                closed = true;
                break;
            }
        } else if (mode == RawMode::Brace) {
            if (m_source[m_pos] == '}' && m_pos + 1 < m_source.size() &&
                m_source[m_pos + 1] == '"') {
                m_pos += 2;
                closed = true;
                break;
            }
        } else {
            if (m_source[m_pos] == ')') {
                const std::size_t after = m_pos + 1;
                if (after + delimiter.size() < m_source.size() &&
                    m_source.substr(after, delimiter.size()) == delimiter &&
                    m_source[after + delimiter.size()] == '"') {
                    m_pos = after + delimiter.size() + 1;
                    closed = true;
                    break;
                }
            }
        }

        const unsigned char c = static_cast<unsigned char>(m_source[m_pos]);
        if (c == 0) {
            has_null = true;
            ++m_pos;
            continue;
        }
        if (c >= 0x80) {
            const Utf8 decoded = decodeUtf8(m_source, m_pos);
            if (!decoded.valid) {
                invalid_utf8 = true;
                ++m_pos;
                continue;
            }
            m_pos += decoded.length;
            continue;
        }
        ++m_pos;
    }

    if (!closed) {
        return makeToken(Token::Tag::T_ERR_UNTERMINATED_STRING, start);
    }
    (void)consumeIdentifierSuffix(m_source, m_pos);
    if (invalid_utf8) {
        return makeToken(Token::Tag::T_ERR_INVALID_UTF8, start);
    }
    if (has_null) {
        return makeToken(Token::Tag::T_ERR_NULL_CHAR, start);
    }
    return makeToken(Token::Tag::T_STRLIT, start);
}

}  // namespace cora::lexer
