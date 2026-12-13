/**
 * @file Views.h
 * @brief Typed, bounds-checked accessors for chunked CIR instructions.
 */
#ifndef CORA_CIR_VIEWS_H
#define CORA_CIR_VIEWS_H

#include <Cora/CIR/CIR.h>

#include <cassert>
#include <cstdint>
#include <span>

namespace cora::cir {

/**
 * @brief Typed view of a `Call` instruction.
 */
struct CallView {
    Ref callee = VOID_REF;        ///< Callee reference.
    std::span<const Ref> args{};  ///< Argument references.
};

/**
 * @brief Typed view of a `Function` instruction.
 */
struct FunctionView {
    StringRef name = 0;       ///< Function name.
    Ref ret_type = VOID_REF;  ///< Return type reference.
    Ref body = VOID_REF;      ///< Body block reference.
};

/**
 * @brief Typed view of a `CondBr` instruction.
 */
struct CondBrView {
    Ref cond = VOID_REF;        ///< Condition reference.
    Ref then_block = VOID_REF;  ///< True branch.
    Ref else_block = VOID_REF;  ///< False branch.
};

/**
 * @brief Typed view of an `Alloca` instruction.
 */
struct AllocaView {
    Ref type = VOID_REF;  ///< Allocated type reference.
    StringRef name = 0;   ///< Local name.
};

/**
 * @brief Typed view of a `DeclRef` instruction.
 */
struct DeclRefView {
    StringRef name = 0;                    ///< Referenced declaration name.
    std::uint32_t import_idx = NO_IMPORT;  ///< Import index, or `NO_IMPORT`.
};

/**
 * @brief Returns the members of a `Block` instruction.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] block_ref Block instruction reference.
 * @return Member references, or an empty span when `block_ref` is invalid.
 */
[[nodiscard]] std::span<const Ref> viewBlock(const Chunk& chunk, Ref block_ref);

/**
 * @brief Returns the members of a `Loop` instruction.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] loop_ref Loop instruction reference.
 * @return Member references, or an empty span when `loop_ref` is invalid.
 */
[[nodiscard]] std::span<const Ref> viewLoop(const Chunk& chunk, Ref loop_ref);

/**
 * @brief Builds a call view.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] call_ref Call instruction reference.
 * @return Typed view.
 */
[[nodiscard]] CallView viewCall(const Chunk& chunk, Ref call_ref);

/**
 * @brief Builds a function view.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] fn_ref Function instruction reference.
 * @return Typed view.
 */
[[nodiscard]] FunctionView viewFunction(const Chunk& chunk, Ref fn_ref);

/**
 * @brief Returns the parameter references of a `Function` instruction.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] fn_ref Function instruction reference.
 * @return Parameter references, or an empty span.
 */
[[nodiscard]] std::span<const Ref> viewFunctionParams(const Chunk& chunk,
                                                      Ref fn_ref);

/**
 * @brief Builds a conditional-branch view.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] br_ref `CondBr` instruction reference.
 * @return Typed view.
 */
[[nodiscard]] CondBrView viewCondBr(const Chunk& chunk, Ref br_ref);

/**
 * @brief Builds an alloca view.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] alloc_ref `Alloca` instruction reference.
 * @return Typed view.
 */
[[nodiscard]] AllocaView viewAlloca(const Chunk& chunk, Ref alloc_ref);

/**
 * @brief Builds a declaration-reference view.
 *
 * @param[in] chunk Chunk owning the instruction.
 * @param[in] ref `DeclRef` instruction reference.
 * @return Typed view.
 */
[[nodiscard]] DeclRefView viewDeclRef(const Chunk& chunk, Ref ref);

}  // namespace cora::cir

#endif  // CORA_CIR_VIEWS_H
