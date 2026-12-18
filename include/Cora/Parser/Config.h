/**
 * @file Config.h
 * @brief Declares parser recovery and diagnostic policy.
 */
#ifndef CORA_PARSER_CONFIG_H
#define CORA_PARSER_CONFIG_H

#include <cstddef>

namespace cora::parser {
/**
 * @brief Parser behavior supplied at construction.
 */
struct Config {
    /// Recover from syntax errors and keep parsing instead of stopping at
    /// the first diagnostic.
    bool errorRecovery = true;  ///< True to synchronize and continue.

    /// Accept expression statements and `name := value` at file scope.
    bool allowTopLevelExpressions =
        true;  ///< True to allow script-style inputs.

    /// Stop recording new parser errors after this many. 0 means unlimited.
    std::size_t maxErrors = 100;  ///< Error cap; zero disables the cap.
};

}  // namespace cora::parser

#endif  // CORA_PARSER_CONFIG_H
