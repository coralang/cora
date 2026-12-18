/**
 * @file Views.h
 * @brief Typed, tag-checked accessors for the compact AST payload union.
 *
 * Every tool decodes nodes through these views instead of switching on tags
 * and reading union members by hand.
 */
#ifndef CORA_AST_VIEWS_H
#define CORA_AST_VIEWS_H

#include <Cora/AST/AST.h>

#include <cassert>
#include <cstdint>
#include <span>

namespace cora::ast {

/**
 * @brief Typed view of a function declaration.
 *
 * The parser stores the parameter list and return type in extra data and
 * the body node directly on the declaration, so the declaration itself acts
 * as its own prototype root.
 */
struct FnDeclView {
    NodeIndex proto = Node::Null;  ///< Prototype/declaration node.
    NodeIndex body = Node::Null;   ///< Body node, or `Null`.

    /// @brief Returns true when the function has a body.
    [[nodiscard]] bool has_body() const noexcept { return body != Node::Null; }
};

/**
 * @brief Typed view of a function prototype.
 */
struct FnProtoView {
    TokenIndex name_token = Node::TNull;  ///< Name token.
    NodeIndex return_type = Node::Null;   ///< Return-type node.
    std::span<const NodeIndex> params{};  ///< Parameter nodes.
};

/**
 * @brief Typed view of a call expression.
 */
struct CallView {
    NodeIndex callee = Node::Null;      ///< Callee expression.
    std::span<const NodeIndex> args{};  ///< Argument nodes.
};

/**
 * @brief Typed view of an if/else statement.
 */
struct IfElseView {
    NodeIndex cond = Node::Null;        ///< Condition.
    NodeIndex then_block = Node::Null;  ///< Then body.
    NodeIndex else_node = Node::Null;   ///< Else body, or `Null`.
};

/**
 * @brief Typed view of a binary expression.
 */
struct BinaryOpView {
    NodeIndex lhs = Node::Null;         ///< Left operand.
    NodeIndex rhs = Node::Null;         ///< Right operand.
    TokenIndex op_token = Node::TNull;  ///< Operator token.
};

/**
 * @brief Typed view of a block.
 */
struct BlockView {
    std::span<const NodeIndex> statements{};  ///< Statement nodes.
};

/**
 * @brief Typed view of a C-style `for` loop.
 */
struct ForCView {
    NodeIndex init = Node::Null;  ///< Initializer, or `Null`.
    NodeIndex cond = Node::Null;  ///< Condition, or `Null`.
    NodeIndex step = Node::Null;  ///< Step expression, or `Null`.
    NodeIndex body = Node::Null;  ///< Body node.
};

/**
 * @brief Typed view of a range-based `for` loop.
 */
struct ForRangeView {
    NodeIndex binding = Node::Null;   ///< Loop binding, or `Null`.
    NodeIndex iterable = Node::Null;  ///< Iterated expression.
    NodeIndex body = Node::Null;      ///< Body node.
};

/**
 * @brief Builds a function-declaration view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node Function-declaration node.
 * @return Typed view.
 */
[[nodiscard]] FnDeclView viewFnDecl(const AST& ast, NodeIndex node);

/**
 * @brief Builds a function-prototype view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node Function-declaration node used as its own prototype.
 * @return Typed view.
 */
[[nodiscard]] FnProtoView viewFnProto(const AST& ast, NodeIndex node);

/**
 * @brief Builds a call-expression view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node Call node.
 * @return Typed view.
 */
[[nodiscard]] CallView viewCall(const AST& ast, NodeIndex node);

/**
 * @brief Builds an if/else view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node `IfSimple` or `IfFull` node.
 * @return Typed view.
 */
[[nodiscard]] IfElseView viewIfElse(const AST& ast, NodeIndex node);

/**
 * @brief Builds a binary-expression view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node Binary node.
 * @return Typed view.
 */
[[nodiscard]] BinaryOpView viewBinaryOp(const AST& ast, NodeIndex node);

/**
 * @brief Builds a block view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node Block node.
 * @return Typed view.
 */
[[nodiscard]] BlockView viewBlock(const AST& ast, NodeIndex node);

/**
 * @brief Builds a C-style `for` view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node `ForC` node.
 * @return Typed view.
 */
[[nodiscard]] ForCView viewForC(const AST& ast, NodeIndex node);

/**
 * @brief Builds a range-based `for` view.
 *
 * @param[in] ast Tree owning the node.
 * @param[in] node `ForRange` node.
 * @return Typed view.
 */
[[nodiscard]] ForRangeView viewForRange(const AST& ast, NodeIndex node);

}  // namespace cora::ast

#endif  // CORA_AST_VIEWS_H
