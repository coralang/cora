/**
 * @file Printer.h
 * @brief Declares the human-readable AST renderer.
 */
#ifndef CORA_AST_PRINTER_H
#define CORA_AST_PRINTER_H

#include <Cora/AST/AST.h>

#include <ostream>

namespace cora::ast {

/**
 * @brief Renders an AST as an indented tree with node tags and token text.
 *
 * The printer is stateless and read-only; it does not resolve names or types.
 */
class Printer {
   public:
    /**
     * @brief Writes a textual dump of `ast` to `os`.
     *
     * @param[in] ast Tree to render.
     * @param[in,out] os Destination stream.
     */
    static void print(const AST& ast, std::ostream& os);
};

}  // namespace cora::ast

#endif  // CORA_AST_PRINTER_H
