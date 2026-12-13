/**
 * @file Lexer.h
 * @brief Declares the allocation-free Cora token scanner.
 *
 * The lexer is a single-pass cursor over an immutable source view. Every call
 * to `next()` advances that cursor past exactly one emitted token, including
 * documentation and error tokens. No scan allocates; only `lex()` allocates
 * when it builds the owning `TokenList`.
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
     * @brief Scans a string or character literal.
     *
     * @param[in] quote Opening quote character.
     * @param[in] start Byte offset of the opening quote.
     * @return Literal or error token.
     */
    [[nodiscard]] Token scanString(char quote, std::size_t start) noexcept;

    /**
     * @brief Scans a numeric literal.
     *
     * @param[in] start Byte offset of the first digit.
     * @return Numeric literal or error token.
     */
    [[nodiscard]] Token scanNumber(std::size_t start) noexcept;

    /**
     * @brief Scans an identifier or keyword.
     *
     * @param[in] start Byte offset of the first identifier character.
     * @return Identifier, keyword, or error token.
     */
    [[nodiscard]] Token scanIdentifier(std::size_t start) noexcept;

   private:
    std::string_view m_source;  ///< Borrowed source buffer.
    Config m_config;            ///< Lexer policy.
    std::size_t m_pos;          ///< Current byte offset.
};

}  // namespace cora::lexer

#endif  // CORA_LEXER_LEXER_H
