/**
 * @file Printer.h
 * @brief Declares the human-readable CIR renderer.
 */
#ifndef CORA_CIR_PRINTER_H
#define CORA_CIR_PRINTER_H

#include <Cora/CIR/CIR.h>

#include <iosfwd>
#include <string>

namespace cora::cir {

/**
 * @brief Renders a chunked CIR module as an indented instruction tree.
 *
 * The output is diagnostic rather than a stable exchange format. Functions
 * are printed with readable signatures, resolved types, and nested block
 * regions; instructions use lowercase ZIR-like syntax with `%n` references.
 * Use `Writer` for stable bytes.
 */
class Printer {
   public:
    /**
     * @brief Prints `module` to `out`.
     *
     * @param[in] module Module to render.
     * @param[in,out] out Destination stream.
     */
    static void print(const Module& module, std::ostream& out);

    /**
     * @brief Renders one instruction in single-line diagnostic syntax.
     *
     * @param[in] chunk Chunk owning the instruction.
     * @param[in] ref Instruction reference.
     * @return Human-readable `%n = op(...)` text, or an invalid-instruction
     *         marker when `ref` is out of range.
     */
    [[nodiscard]] static std::string instruction(const Chunk& chunk, Ref ref);
};

}  // namespace cora::cir

#endif  // CORA_CIR_PRINTER_H
