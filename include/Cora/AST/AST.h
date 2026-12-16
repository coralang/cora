/**
 * @file AST.h
 * @brief Defines the owning Cora syntax tree: compact nodes, tokens, extra
 *        payloads, source text, per-node spans, and parse diagnostics.
 *
 * `AST` owns all storage for one source file. Node, extra-data, and token
 * indices are stable for the lifetime of the tree. The three hot node
 * columns are kept in structure-of-arrays form so tools can scan tags
 * without touching payloads.
 */
#ifndef CORA_AST_AST_H
#define CORA_AST_AST_H

#include <Cora/AST/Node.h>
#include <Cora/Core/DiagnosticCodes.h>
#include <Cora/Core/SourceLocation.h>
#include <Cora/Lexer/Token.h>

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cora::ast {

/// @brief Index of "no node" or "no token".
inline constexpr std::uint32_t c_none = 0xFFFFFFFFu;
using NodeIndex = std::uint32_t;   ///< Node index type.
using TokenIndex = std::uint32_t;  ///< Token index type.

// -----------------------------------------------------------------------
// Parse diagnostics
// -----------------------------------------------------------------------
/**
 * @brief One lexer/parser diagnostic attached to an AST.
 */
struct ParseError {
    diag::Severity severity = diag::Severity::Error;  ///< Diagnostic severity.
    diag::DiagID id =
        diag::DiagID::err_expected_token;  ///< Stable diagnostic ID.
    core::SourceSpan span{};  ///< Source range associated with the error.
    std::string message;      ///< Human-readable description.
};

// -----------------------------------------------------------------------
// Top-level declaration metadata
// -----------------------------------------------------------------------
/**
 * @brief Source range and owned index range of one top-level declaration.
 *
 * The incremental pipeline uses this record to copy one declaration from a
 * previous tree into a fresh one without renumbering other declarations.
 */
struct DeclInfo {
    NodeIndex node = Node::Null;             ///< Declaration root node.
    NodeIndex node_begin = Node::Null;       ///< First node owned.
    NodeIndex node_end = Node::Null;         ///< One past the last node.
    Node::EIndex extra_begin = Node::ENull;  ///< First extra word.
    Node::EIndex extra_end = Node::ENull;    ///< One past the last extra word.
    TokenIndex first_token = Node::TNull;  ///< First token in the declaration.
    TokenIndex last_token = Node::TNull;   ///< Last token in the declaration.
    std::uint32_t start_offset = 0;        ///< Byte offset of the first token.
    std::uint32_t end_offset = 0;          ///< One past the declaration.
};

/**
 * @brief Non-owning view of a length-prefixed `extra_data` list.
 *
 * The view remains valid while the owning `AST` is alive and its
 * `extra_data` vector is not resized past the referenced range.
 */
struct IndexList {
    const NodeIndex* items = nullptr;  ///< First element, or null when empty.
    std::size_t count = 0;             ///< Number of elements.

    /// @brief Returns true when the list contains no elements.
    [[nodiscard]] bool empty() const noexcept { return count == 0; }
    /// @brief Returns the number of elements.
    [[nodiscard]] std::size_t size() const noexcept { return count; }
    /// @brief Returns an iterator to the first element.
    [[nodiscard]] const NodeIndex* begin() const noexcept { return items; }
    /// @brief Returns an iterator one past the last element.
    [[nodiscard]] const NodeIndex* end() const noexcept {
        return items == nullptr ? nullptr : items + count;
    }
    /**
     * @brief Returns element `index` without bounds checking.
     *
     * @param[in] index Element index; must be less than `count`.
     * @return Element value.
     */
    [[nodiscard]] NodeIndex operator[](std::size_t index) const noexcept {
        return items[index];
    }
};

// -----------------------------------------------------------------------
// AST
// -----------------------------------------------------------------------
/**
 * @brief Owning syntax tree for one source file.
 *
 * The tree stores compact nodes, the lossless token stream, extra-data
 * words, and the original source text. `root` names the translation-unit
 * root node; `Null` means parsing never produced a root.
 */
struct AST {
   public:
    using ByteOffset = std::uint32_t;
    using TokenIndex = cora::ast::TokenIndex;  ///< Token index type.
    using NodeIndex = cora::ast::NodeIndex;    ///< Node index type.
    using ExtraIndex = Node::EIndex;           ///< Extra-data index type.

    using Tag = Node::Tag;   ///< Node tag type.
    using Node = ast::Node;  ///< Node value type.

    AST();                                     ///< Creates an empty tree.
    AST(const AST&) = default;                 ///< Deep-copies every section.
    AST(AST&&) noexcept = default;             ///< Transfers storage.
    AST& operator=(const AST&) = default;      ///< Deep-copies every section.
    AST& operator=(AST&&) noexcept = default;  ///< Transfers storage.
    ~AST() = default;                          ///< Releases all storage.

    /// @brief Removes every node, extra word, token, and diagnostic.
    void clear();
    /**
     * @brief Reserves storage for nodes, extra words, and tokens.
     *
     * @param[in] node_capacity Number of nodes to reserve.
     * @param[in] extra_capacity Number of extra-data words to reserve.
     * @param[in] token_capacity Number of tokens to reserve.
     */
    void reserve(std::size_t node_capacity, std::size_t extra_capacity = 0,
                 std::size_t token_capacity = 0);

    // -------- Node construction -----------------------------------------
    /**
     * @brief Appends a node without an explicit payload.
     *
     * @param[in] tag Node kind.
     * @param[in] main_token Primary token, or `TNull`.
     * @return Index of the appended node.
     */
    NodeIndex addNode(Tag tag, TokenIndex main_token = Node::TNull);
    /**
     * @brief Appends a node with an explicit payload.
     *
     * @param[in] tag Node kind.
     * @param[in] main_token Primary token, or `TNull`.
     * @param[in] data Tag-specific payload.
     * @return Index of the appended node.
     */
    NodeIndex addNode(Tag tag, TokenIndex main_token, const Node::Data& data);
    /**
     * @brief Appends a node with a payload and an explicit token range.
     *
     * @param[in] tag Node kind.
     * @param[in] main_token Primary token, or `TNull`.
     * @param[in] data Tag-specific payload.
     * @param[in] first_token First token owned by the node.
     * @param[in] last_token Last token owned by the node.
     * @return Index of the appended node.
     */
    NodeIndex addNode(Tag tag, TokenIndex main_token, const Node::Data& data,
                      TokenIndex first_token, TokenIndex last_token);

    /**
     * @brief Replaces a node's payload.
     *
     * @param[in] index Node index.
     * @param[in] data New payload.
     */
    void setNodeData(NodeIndex index, const Node::Data& data);
    /**
     * @brief Replaces a node's cached token range.
     *
     * @param[in] index Node index.
     * @param[in] first_token First token owned by the node.
     * @param[in] last_token Last token owned by the node.
     */
    void setNodeRange(NodeIndex index, TokenIndex first_token,
                      TokenIndex last_token);

    /// @brief Returns the number of nodes.
    [[nodiscard]] std::size_t nodeCount() const noexcept { return tags.size(); }
    /**
     * @brief Returns the tag of node `index`.
     *
     * @param[in] index Node index.
     * @return Node tag.
     */
    [[nodiscard]] Tag tag(NodeIndex index) const noexcept {
        return tags[index];
    }
    /**
     * @brief Returns the main token of node `index`.
     *
     * @param[in] index Node index.
     * @return Token index.
     */
    [[nodiscard]] TokenIndex mainToken(NodeIndex index) const noexcept {
        return main_token[index];
    }
    /**
     * @brief Returns the payload of node `index`.
     *
     * @param[in] index Node index.
     * @return Const reference to the payload.
     */
    [[nodiscard]] const Node::Data& data(NodeIndex index) const noexcept {
        return data_column[index];
    }
    /**
     * @brief Materializes node `index`.
     *
     * @param[in] index Node index.
     * @return Node value.
     */
    [[nodiscard]] Node node(NodeIndex index) const noexcept {
        return Node{tags[index], main_token[index], data_column[index]};
    }
    /**
     * @brief Returns the first token owned by a node.
     *
     * @param[in] index Node index.
     * @return First token, or `TNull` when unknown.
     */
    [[nodiscard]] TokenIndex firstToken(NodeIndex index) const noexcept;
    /**
     * @brief Returns the last token owned by a node.
     *
     * @param[in] index Node index.
     * @return Last token, or `TNull` when unknown.
     */
    [[nodiscard]] TokenIndex lastToken(NodeIndex index) const noexcept;

    // -------- Extra data -------------------------------------------------
    /**
     * @brief Appends a range of node indices to `extra_data`.
     *
     * @param[in] items First element; may be null when `count` is zero.
     * @param[in] count Number of elements.
     * @return Offset of the first appended element.
     */
    ExtraIndex addExtra(const NodeIndex* items, std::size_t count);
    /**
     * @brief Appends a vector of node indices to `extra_data`.
     *
     * @param[in] items Elements to append.
     * @return Offset of the first appended element.
     */
    ExtraIndex addExtra(const std::vector<NodeIndex>& items);
    /**
     * @brief Returns a view of `count` elements starting at `at`.
     *
     * Lists written by the parser are length-prefixed: `extra_data[at]`
     * stores the element count and elements begin at `at + 1`.
     *
     * @param[in] at First extra-data index.
     * @param[in] count Number of elements to expose.
     * @return Non-owning list view, clamped to the available data.
     */
    [[nodiscard]] IndexList extra(ExtraIndex at, std::uint32_t count) const;
    /**
     * @brief Returns a length-prefixed list starting at `at`.
     *
     * @param[in] at Offset of the stored element count.
     * @return Non-owning list view, clamped to the available data.
     */
    [[nodiscard]] IndexList extraList(ExtraIndex at) const;

    /**
     * @brief Returns the type annotation of a parameter.
     *
     * @param[in] param Parameter node.
     * @return Type node, or `Null`.
     */
    [[nodiscard]] NodeIndex paramType(NodeIndex param) const noexcept;
    /**
     * @brief Returns the default value of a parameter.
     *
     * @param[in] param Parameter node.
     * @return Default-value node, or `Null`.
     */
    [[nodiscard]] NodeIndex paramDefault(NodeIndex param) const noexcept;

    /**
     * @brief Returns the parameter nodes of a function or closure.
     *
     * @param[in] fn Function or closure node.
     * @return Parameter list; does not include the return-type entry.
     */
    [[nodiscard]] IndexList parameters(NodeIndex fn) const noexcept;
    /**
     * @brief Returns the return-type node of a function or closure.
     *
     * @param[in] fn Function or closure node.
     * @return Return-type node, or `Null` when omitted.
     */
    [[nodiscard]] NodeIndex returnType(NodeIndex fn) const noexcept;
    /**
     * @brief Returns the generic-parameter node attached to a declaration.
     *
     * @param[in] node Function, closure, aggregate, or alias node.
     * @return `GenericParams` node, or `Null` when absent.
     */
    [[nodiscard]] NodeIndex genericParams(NodeIndex node) const noexcept;
    /**
     * @brief Returns the capture clause of a closure.
     *
     * @param[in] closure Closure node.
     * @return `CaptureClause` node, or `Null` when absent.
     */
    [[nodiscard]] NodeIndex captureClause(NodeIndex closure) const noexcept;
    /**
     * @brief Returns the generic parameters of an aggregate declaration.
     *
     * @param[in] decl Struct, union, or enum node.
     * @return `GenericParams` node, or `Null` when absent.
     */
    [[nodiscard]] NodeIndex aggregateGenerics(NodeIndex decl) const noexcept;
    /**
     * @brief Returns the explicit backing type of an enum declaration.
     *
     * @param[in] decl Enum node.
     * @return Type node, or `Null` when omitted.
     */
    [[nodiscard]] NodeIndex enumBackingType(NodeIndex decl) const noexcept;
    /**
     * @brief Returns the target type or aggregate of an alias declaration.
     *
     * @param[in] decl `TypeDecl` node.
     * @return Target node, or `Null` when absent.
     */
    [[nodiscard]] NodeIndex typeAliasTarget(NodeIndex decl) const noexcept;
    /**
     * @brief Returns the generic parameters of a type alias.
     *
     * @param[in] decl `TypeDecl` node.
     * @return `GenericParams` node, or `Null` when absent.
     */
    [[nodiscard]] NodeIndex typeAliasGenerics(NodeIndex decl) const noexcept;
    /**
     * @brief Returns the `extern` ABI literal token of a function type.
     *
     * @param[in] type `TypeFn` node.
     * @return String-literal token, or `TNull` when absent.
     */
    [[nodiscard]] TokenIndex typeFnExternToken(NodeIndex type) const noexcept;

    // -------- Tokens / source -------------------------------------------
    /**
     * @brief Replaces the token stream with a copy of `stream`.
     *
     * @param[in] stream Tokens to copy.
     */
    void copyTokens(const TokenStream& stream);
    /// @brief Returns the number of tokens, including `T_EOF`.
    [[nodiscard]] std::size_t tokenCount() const noexcept {
        return tokens.tags.size();
    }
    /// @brief Returns the number of non-sentinel tokens.
    [[nodiscard]] std::size_t contentTokenCount() const noexcept;
    /**
     * @brief Returns token `index`.
     *
     * @param[in] index Token index.
     * @return Token value, or a default token when out of range.
     */
    [[nodiscard]] Token token(TokenIndex index) const;
    /**
     * @brief Returns the source spelling of token `index`.
     *
     * @param[in] index Token index.
     * @return Source slice, or an empty view for a null token.
     */
    [[nodiscard]] std::string_view tokenText(TokenIndex index) const;
    /**
     * @brief Returns the source span of token `index`.
     *
     * @param[in] index Token index.
     * @return Span; invalid when the token has no source range.
     */
    [[nodiscard]] core::SourceSpan tokenSpan(TokenIndex index) const;
    /**
     * @brief Returns the 32-bit source location of token `index`.
     *
     * @param[in] index Token index.
     * @return Token location; `{0, 0}` for a null or out-of-range token.
     */
    [[nodiscard]] Token::Loc tokenLoc(TokenIndex index) const noexcept;
    /**
     * @brief Returns the source spelling of token `index`.
     *
     * @param[in] index Token index.
     * @return Source slice, or an empty view for a null token.
     */
    [[nodiscard]] std::string_view tokenVal(TokenIndex index) const noexcept;
    /**
     * @brief Returns the source span covered by a node.
     *
     * @param[in] index Node index.
     * @return Span from the node's first through last token.
     */
    [[nodiscard]] core::SourceSpan span(NodeIndex index) const;

    /// @brief Returns the tag of token `index`.
    [[nodiscard]] Token::Tag tokenTag(std::size_t index) const noexcept {
        return index < tokens.tags.size() ? tokens.tags[index]
                                          : Token::Tag::T_EOF;
    }

    /// @brief Returns the start byte offset of token `index`.
    [[nodiscard]] std::uint32_t tokenStart(TokenIndex index) const noexcept {
        return index < tokens.starts.size() ? tokens.starts[index] : 0;
    }
    /// @brief Returns the end byte offset of token `index`.
    [[nodiscard]] std::uint32_t tokenEnd(TokenIndex index) const noexcept {
        return tokenLoc(index).end;
    }

    // -------- Incremental support ---------------------------------------
    /**
     * @brief Copies one top-level declaration from another tree.
     *
     * @param[in] src Source tree; must outlive the call.
     * @param[in] decl Declaration range in `src`.
     * @param[in] token_delta Offset added to copied token indices.
     * @param[in] byte_delta Offset added to copied source byte ranges.
     * @return Description of the copied range in this tree.
     */
    DeclInfo appendDeclaration(const AST& src, const DeclInfo& decl,
                               std::int64_t token_delta,
                               std::int64_t byte_delta);

    /**
     * @brief Appends a parse diagnostic.
     *
     * @param[in] error Diagnostic to append.
     */
    void appendError(const ParseError& error) { errors.push_back(error); }

    // -------- Queries / debugging ---------------------------------------
    /// @brief Returns true when at least one parse error was recorded.
    [[nodiscard]] bool hasErrors() const noexcept { return !errors.empty(); }
    /// @brief Returns the number of recorded parse errors.
    [[nodiscard]] std::size_t errorCount() const noexcept {
        return errors.size();
    }
    /**
     * @brief Writes a textual dump of the tree to `out`.
     *
     * @param[in,out] out Destination stream.
     */
    void dump(std::ostream& out) const;
    /**
     * @brief Validates node, extra-data, token, and span invariants.
     *
     * @param[out] error Optional first-failure message.
     * @return True when every reference is in range and spans agree.
     */
    [[nodiscard]] bool validate(std::string* error = nullptr) const;

   public:
    std::string source;           ///< Original source text, including trivia.
    TokenStream tokens;           ///< Lossless token stream for the source.
    std::vector<Node::Tag> tags;  ///< Node tags, parallel to nodes.
    std::vector<TokenIndex> main_token;     ///< Per-node main token.
    std::vector<Node::Data> data_column;    ///< Per-node payloads.
    std::vector<std::uint32_t> extra_data;  ///< Length-prefixed list pool.
    std::vector<ParseError> errors;  ///< Diagnostics produced while parsing.
    std::vector<DeclInfo> decls;  ///< Top-level declarations in source order.

    NodeIndex root = Node::Null;  ///< Translation-unit root.
    core::FileID file_id{};       ///< Logical source identity.

    // Side tables for O(1) source spans; parallel to the node columns.
    std::vector<TokenIndex> node_first_token;  ///< Per-node first token.
    std::vector<TokenIndex> node_last_token;   ///< Per-node last token.
};

}  // namespace cora::ast

#endif  // CORA_AST_AST_H
