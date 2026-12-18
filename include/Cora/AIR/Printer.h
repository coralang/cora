/**
 * @file Printer.h
 * @brief Declares the human-readable AIR renderer.
 */
#ifndef CORA_AIR_PRINTER_H
#define CORA_AIR_PRINTER_H

#include <Cora/AIR/AIR.h>

#include <iosfwd>
#include <string>

namespace cora::air {

/**
 * @brief Renders analyzed functions and globals as text.
 *
 * The output is for people and tests, not a stable exchange format.
 */
class Printer {
   public:
    /**
     * @brief Prints every global and function of `module`.
     *
     * @param[in] module Analyzed program.
     * @param[in] pool Pool holding its types and values.
     * @param[in,out] out Destination stream.
     */
    static void print(const Module& module, const support::InternPool& pool,
                      std::ostream& out);

    /**
     * @brief Returns the spelling of a compile-time value.
     *
     * @param[in] module Program naming referenced functions and globals.
     * @param[in] pool Pool holding the value.
     * @param[in] value Value to render.
     */
    [[nodiscard]] static std::string value(const Module& module,
                                           const support::InternPool& pool,
                                           ValueId value);
};

}  // namespace cora::air

#endif  // CORA_AIR_PRINTER_H
