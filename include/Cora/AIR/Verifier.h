/**
 * @file Verifier.h
 * @brief Declares the AIR consistency checker.
 */
#ifndef CORA_AIR_VERIFIER_H
#define CORA_AIR_VERIFIER_H

#include <Cora/AIR/AIR.h>

#include <string>
#include <vector>

namespace cora::air {

/**
 * @brief Checks that AIR is well formed: every index is in range and every
 *        statement and terminator is consistently typed.
 *
 * A problem found here is a compiler bug, not an error in the user's program.
 */
class Verifier {
   public:
    /**
     * @brief Checks every function of `module`.
     *
     * @param[in] module Analyzed program.
     * @param[in] pool Pool holding its types and values.
     * @return One line per problem; empty when the module is well formed.
     */
    [[nodiscard]] static std::vector<std::string> verify(
        const Module& module, const support::InternPool& pool);
};

}  // namespace cora::air

#endif  // CORA_AIR_VERIFIER_H
