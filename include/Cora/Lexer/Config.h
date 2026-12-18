/**
 * @file Config.h
 * @brief Declares lexer configuration.
 */
#ifndef CORA_LEXER_CONFIG_H
#define CORA_LEXER_CONFIG_H

namespace cora::lexer {
/**
 * @brief Lexer policy supplied at construction.
 */
struct Config {
    /// Recognize and skip `//` and `/* ... */` comments.
    bool enableComments = true;  ///< True to treat comments as trivia.
};

}  // namespace cora::lexer

#endif  // CORA_LEXER_CONFIG_H
