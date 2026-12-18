/**
 * @file AstGen.h
 * @brief Declares the AST-to-CIR lowering pass.
 */
#ifndef CORA_ASTGEN_ASTGEN_H
#define CORA_ASTGEN_ASTGEN_H

#include <Cora/AST/AST.h>
#include <Cora/CIR/CIR.h>

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cora {

/**
 * @brief Lowers one parsed source file into a chunked CIR `Module`.
 *
 * AstGen resolves lexical names to `Alloca` references and emits `DeclRef`
 * for everything else, leaving cross-module binding to Sema. Every top-level
 * declaration with a body owns exactly one chunk. Parse errors are simply
 * skipped; malformed nodes lower to `Op::Invalid`.
 */
class AstGen final {
   public:
    /**
     * @brief Creates a lowering pass over `ast`.
     *
     * @param[in] ast Parsed syntax tree; must outlive the pass.
     * @param[out] module Destination module; replaced by `generate()`.
     */
    AstGen(const ast::AST& ast, cir::Module& module);

    /**
     * @brief Lowers the whole tree into the destination module.
     *
     * The module is cleared first. Imports and declarations keep source
     * order, and chunks are appended in declaration order.
     */
    void generate();

   private:
    /**
     * @brief Lexical scope with local bindings and deferred blocks.
     */
    struct Scope {
        std::unordered_map<std::string_view, cir::Ref> locals;  ///< Name map.
        std::vector<cir::Ref> defers;  ///< Deferred blocks, in order.
        bool is_loop = false;          ///< True for a loop-body scope.
    };

    /**
     * @brief Starts a fresh chunk for a top-level declaration.
     *
     * @param[in] decl Declaration node.
     */
    void beginChunk(ast::NodeIndex decl);

    /**
     * @brief Appends a declaration record.
     *
     * @param[in] name Source-level declaration name.
     * @param[in] node Declaration node.
     * @param[in] kind Declaration kind.
     * @param[in] chunk_index Body chunk, or `cir::NO_DECL`.
     */
    void addDecl(std::string_view name, ast::NodeIndex node, cir::DeclKind kind,
                 std::uint32_t chunk_index);

    /**
     * @brief Returns the exported visibility of a declaration.
     *
     * @param[in] node Declaration node.
     * @return True when the declaration starts with `pub`/`export`.
     */
    [[nodiscard]] bool isExported(ast::NodeIndex node) const;

    /**
     * @brief Lowers a top-level declaration.
     *
     * @param[in] node Declaration node.
     */
    void lowerTopLevel(ast::NodeIndex node);

    /**
     * @brief Lowers a function declaration into its own chunk.
     *
     * @param[in] node `FnDecl` node.
     */
    void lowerFunction(ast::NodeIndex node);

    /**
     * @brief Lowers a top-level variable or constant into its own chunk.
     *
     * @param[in] node `LetDecl` or `ConstDecl` node.
     */
    void lowerGlobal(ast::NodeIndex node);

    /**
     * @brief Lowers a type expression.
     *
     * @param[in] node Type node, or `Null`.
     * @return Type reference, or `VOID_REF` when the type is absent.
     */
    [[nodiscard]] cir::Ref lowerType(ast::NodeIndex node);

    /**
     * @brief Lowers an expression.
     *
     * @param[in] node Expression node, or `Null`.
     * @return Value reference, or `VOID_REF` for an empty expression.
     */
    [[nodiscard]] cir::Ref lowerExpr(ast::NodeIndex node);

    /**
     * @brief Lowers `&&` or `||` with a short-circuit guard.
     *
     * A boolean temporary receives the left operand; a `CondBr` selects
     * between evaluating the right operand and leaving the temporary
     * unchanged, then the temporary is loaded as the expression value.
     *
     * @param[in] node Binary logical-expression node.
     * @param[in] is_and True for `&&`, false for `||`.
     * @return Reference to the loaded result.
     */
    [[nodiscard]] cir::Ref lowerShortCircuit(ast::NodeIndex node, bool is_and);

    /**
     * @brief Lowers an lvalue expression to a storable reference.
     *
     * @param[in] node Assignment target.
     * @return `Alloca` reference for locals, otherwise a computed reference.
     */
    [[nodiscard]] cir::Ref lowerLValue(ast::NodeIndex node);

    /**
     * @brief Lowers one statement by appending members to `out`.
     *
     * @param[in] node Statement node.
     * @param[in,out] out Block members.
     */
    void lowerStmt(ast::NodeIndex node, std::vector<cir::Ref>& out);

    /**
     * @brief Lowers `if`, `while`, and `for` statements.
     *
     * @param[in] node Control-flow node.
     * @param[in,out] out Block members.
     */
    void lowerControlFlow(ast::NodeIndex node, std::vector<cir::Ref>& out);

    /**
     * @brief Lowers a block or a single-statement body.
     *
     * @param[in] node `Block` node, another statement, or `Null`.
     * @param[in] function_body True when a missing tail must become `Ret`.
     * @param[in] loop_body True when this body is a loop boundary.
     * @return Reference to the emitted `Block`.
     */
    [[nodiscard]] cir::Ref lowerBody(ast::NodeIndex node,
                                     bool function_body = false,
                                     bool loop_body = false);

    /**
     * @brief Lowers a `Block` node.
     *
     * @param[in] node `Block` node.
     * @param[in] function_body True for the outermost function body.
     * @param[in] loop_body True when this block is a loop boundary.
     * @return Reference to the emitted `Block`.
     */
    [[nodiscard]] cir::Ref lowerBlock(ast::NodeIndex node,
                                      bool function_body = false,
                                      bool loop_body = false);

    /**
     * @brief Emits `RunDefer` for every active scope.
     *
     * @param[in,out] out Block members receiving the instructions.
     */
    void runAllDefers(std::vector<cir::Ref>& out);

    /**
     * @brief Emits `RunDefer` up to and including the nearest loop scope.
     *
     * Used by `break` and `continue`, which must not run defers belonging to
     * scopes outside the loop.
     *
     * @param[in,out] out Block members receiving the instructions.
     */
    void runLoopDefers(std::vector<cir::Ref>& out);

    /**
     * @brief Returns true when the last member is a block terminator.
     *
     * @param[in] members Block members.
     * @return True for a final `Ret`, `Break`, `Continue`, or `Br`.
     */
    [[nodiscard]] bool endsWithTerminator(const std::vector<cir::Ref>& members);

    /// @brief Maximum recursive lowering depth before emitting `Invalid`.
    static constexpr std::size_t c_max_depth = 512;

    /**
     * @brief Adds one word to the current chunk's extra data.
     *
     * @param[in] value Word to append.
     * @return Offset of the word.
     */
    std::uint32_t addExtraWord(std::uint32_t value);

    /**
     * @brief Adds a length-prefixed reference list to extra data.
     *
     * @param[in] items References to store.
     * @return Offset of the stored count.
     */
    std::uint32_t addRefList(const std::vector<cir::Ref>& items);

    /**
     * @brief Interns `text` in the current chunk.
     *
     * @param[in] text String to intern.
     * @return Chunk-relative string offset.
     */
    cir::StringRef intern(std::string_view text);

    /**
     * @brief Emits one instruction in the current chunk.
     *
     * @param[in] op Opcode.
     * @param[in] a First payload word.
     * @param[in] b Second payload word.
     * @param[in] src Source node used for the location.
     * @return Reference to the new instruction.
     */
    cir::Ref emit(cir::Op op, std::uint32_t a, std::uint32_t b,
                  ast::NodeIndex src);

    /**
     * @brief Emits a `Block` over `members`.
     *
     * @param[in] members Member references.
     * @param[in] src Source node.
     * @return Reference to the `Block` instruction.
     */
    cir::Ref emitBlock(const std::vector<cir::Ref>& members,
                       ast::NodeIndex src);

    /**
     * @brief Emits a `Loop` over `members`.
     *
     * @param[in] members Member references.
     * @param[in] src Source node.
     * @return Reference to the `Loop` instruction.
     */
    cir::Ref emitLoop(const std::vector<cir::Ref>& members, ast::NodeIndex src);

    /**
     * @brief Returns the current chunk.
     *
     * @return Mutable chunk reference.
     */
    [[nodiscard]] cir::Chunk& chunk() noexcept {
        return m_module.chunks[m_chunk_index];
    }

    /**
     * @brief Returns the source offset of a node within the declaration.
     *
     * @param[in] node Source node, or `Null`.
     * @return Byte offset relative to `decl_src_start`.
     */
    [[nodiscard]] std::uint32_t srcOffset(ast::NodeIndex node) const;

    /**
     * @brief Returns the source text of a token.
     *
     * @param[in] token Token index, or `TNull`.
     * @return Borrowed spelling, possibly empty.
     */
    [[nodiscard]] std::string_view text(ast::TokenIndex token) const;

    /**
     * @brief Looks up a local binding.
     *
     * @param[in] name Local name.
     * @return `Alloca` reference, or `VOID_REF` when unbound.
     */
    [[nodiscard]] cir::Ref lookupLocal(std::string_view name) const;

    /**
     * @brief Declares an alloca in the current scope.
     *
     * @param[in] name Local name.
     * @param[in] type Type reference.
     * @param[in] src Source node.
     * @param[in] flags `ALLOCA_CONST`/`ALLOCA_MUTABLE` flags.
     * @return `Alloca` reference.
     */
    cir::Ref declareLocal(std::string_view name, cir::Ref type,
                          ast::NodeIndex src, std::uint32_t flags = 0);

    const ast::AST& m_ast;           ///< Source tree being lowered.
    cir::Module& m_module;           ///< Destination module.
    std::size_t m_chunk_index = 0;   ///< Current chunk index.
    std::uint32_t m_decl_start = 0;  ///< Current declaration byte offset.
    std::size_t m_depth = 0;         ///< Active lowering recursion depth.
    std::vector<Scope> m_scopes;     ///< Active lexical scopes.
};

}  // namespace cora

#endif  // CORA_ASTGEN_ASTGEN_H
