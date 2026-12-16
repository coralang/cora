/**
 * @file Lexer.h
 * @brief Declares the allocation-free Cora token scanner.
 *
 * The lexer is a single-pass cursor over an immutable source view. Every call
 * to `next()` advances that cursor past exactly one emitted token, including
 * documentation and error tokens. No scan allocates; only `lex()` allocates
 * when it builds the owning `TokenStream`.
 */
#ifndef CORA_LEXER_LEXER_H
#define CORA_LEXER_LEXER_H

#include <Cora/Lexer/Config.h>
#include <Cora/Lexer/Token.h>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace cora::lexer {

/**
 * @brief Scans `source` into a compact structure-of-arrays token stream.
 *
 * The returned stream includes the terminating `T_EOF` token.
 *
 * @param[in] source Source bytes; must outlive any use of the returned views.
 * @param[in] config Lexer policy.
 * @return Lossless token stream for the source.
 */
[[nodiscard]] TokenStream lex(std::string_view source, Config config = {});

/**
 * @brief Single-pass, allocation-free lexer over one source buffer.
 *
 * The scanner owns no source bytes and performs no heap allocation while
 * producing a token. Its only mutable state is the byte cursor, so
 * independent instances may run concurrently.
 *
 * The scanner is a state machine in the dataflow sense: the next token is
 * a pure function of `(source, cursor, config)`. It does not retain
 * partially scanned tokens between calls and it never backtracks.
 *
 * @note Source buffers are limited to 4 GiB because token locations are
 *       32-bit.
 */
class Lexer final {
   public:
    /**
     * @brief Creates a lexer over `source`.
     *
     * @param[in] source Source bytes; must outlive the lexer.
     * @param[in] config Lexer policy.
     */
    explicit Lexer(std::string_view source, Config config = {}) noexcept
        : m_source(source), m_config(config), m_pos(0) {}

    /**
     * @brief Scans and returns the next token.
     *
     * Returns `T_EOF` once the buffer is exhausted; subsequent calls keep
     * returning `T_EOF`. The returned token borrows no memory and remains
     * valid independently of the lexer.
     *
     * @return Next token, including trivia and error tokens.
     */
    [[nodiscard]] Token next() noexcept;

   private:
    /**
     * @brief Dispatches on the current character and scans one token.
     *
     * @return Scanned token.
     */
    [[nodiscard]] Token scanToken() noexcept;

    /**
     * @brief Builds a token from `start` through the current cursor.
     *
     * @param[in] tag Token category.
     * @param[in] start Byte offset where the token began.
     * @return Token with a half-open source range.
     */
    [[nodiscard]] Token makeToken(Token::Tag tag,
                                  std::size_t start) const noexcept;

    /**
     * @brief Skips whitespace and comments.
     *
     * @param[out] documentation Documentation comment collected while
     *        skipping trivia, or `T_EOF` when none was seen.
     * @return True when a documentation comment was collected.
     */
    [[nodiscard]] bool skipTrivia(Token& documentation) noexcept;

    /**
     * @brief Scans a character literal after its opening quote position.
     *
     * The cursor must point at the opening single quote. Any literal prefix
     * is already reflected in `start`.
     *
     * @param[in] start Byte offset of the first literal byte (prefix or quote).
     * @param[in] raw True for raw `r`/`R` character literals.
     * @return Character literal or error token.
     */
    [[nodiscard]] Token scanCharacter(std::size_t start, bool raw) noexcept;

    /**
     * @brief Scans an ordinary string literal.
     *
     * The cursor must point at the opening double quote. Any literal prefix
     * is already reflected in `start`.
     *
     * @param[in] start Byte offset of the first literal byte (prefix or quote).
     * @return String literal or error token.
     */
    [[nodiscard]] Token scanNormalString(std::size_t start) noexcept;

    /**
     * @brief Scans a raw string literal.
     *
     * Supports plain raw strings, brace-delimited raw strings, and custom
     * identifier-delimited raw strings. The cursor must point at the opening
     * double quote; any prefix is reflected in `start`.
     *
     * @param[in] start Byte offset of the first literal byte (prefix or quote).
     * @return String literal or error token.
     */
    [[nodiscard]] Token scanRawString(std::size_t start) noexcept;

    /**
     * @brief Consumes a malformed prefixed literal for error recovery.
     *
     * @param[in] tag Error tag to emit for the malformed prefix.
     * @param[in] start Byte offset of the first prefix byte.
     * @return Prefix error token covering the consumed literal.
     */
    [[nodiscard]] Token scanLiteralPrefixError(Token::Tag tag,
                                               std::size_t start) noexcept;

    /**
     * @brief Scans a numeric literal.
     *
     * @param[in] start Byte offset of the first digit or leading decimal dot.
     * @return Numeric literal or error token.
     */
    [[nodiscard]] Token scanNumber(std::size_t start) noexcept;

    /**
     * @brief Scans an identifier, keyword, or prefixed literal.
     *
     * @param[in] start Byte offset of the first identifier character.
     * @return Identifier, keyword, literal, or error token.
     */
    [[nodiscard]] Token scanIdentifier(std::size_t start) noexcept;

   private:
    std::string_view m_source;  ///< Borrowed source buffer.
    Config m_config;            ///< Lexer policy.
    std::size_t m_pos;          ///< Current byte offset.
};

}  // namespace cora::lexer

#endif  // CORA_LEXER_LEXER_H
