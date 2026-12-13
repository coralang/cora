/**
 * @file Views.cpp
 * @brief Implements the typed AST accessors.
 */

#include <Cora/AST/Views.h>

#include <cstddef>

namespace cora::ast {

FnDeclView viewFnDecl(const AST& ast, NodeIndex node) {
    FnDeclView view;
    if (node >= ast.nodeCount() || ast.tag(node) != Node::Tag::FnDecl) {
        return view;
    }
    const Node::Data& data = ast.data(node);
    view.proto = node;
    view.body = data.pair.b;
    return view;
}

FnProtoView viewFnProto(const AST& ast, NodeIndex node) {
    FnProtoView view;
    if (node >= ast.nodeCount() || ast.tag(node) != Node::Tag::FnDecl) {
        return view;
    }
    view.name_token = ast.mainToken(node);
    view.return_type = ast.returnType(node);
    const IndexList params = ast.parameters(node);
    view.params = std::span<const NodeIndex>(params.items, params.count);
    return view;
}

CallView viewCall(const AST& ast, NodeIndex node) {
    CallView view;
    if (node >= ast.nodeCount() || ast.tag(node) != Node::Tag::Call) {
        return view;
    }
    const Node::Data& data = ast.data(node);
    view.callee = data.call.callee;
    const IndexList args = ast.extraList(data.call.extra);
    view.args = std::span<const NodeIndex>(args.items, args.count);
    return view;
}

IfElseView viewIfElse(const AST& ast, NodeIndex node) {
    IfElseView view;
    if (node >= ast.nodeCount()) {
        return view;
    }
    const Node::Tag tag = ast.tag(node);
    const Node::Data& data = ast.data(node);
    if (tag == Node::Tag::IfSimple) {
        view.cond = data.conditional.cond;
        view.then_block = data.conditional.then_blk;
        return view;
    }
    if (tag != Node::Tag::IfFull) {
        return view;
    }
    const IndexList parts = ast.extraList(data.list.start);
    if (parts.count >= 3) {
        view.cond = parts[0];
        view.then_block = parts[1];
        view.else_node = parts[2];
    }
    return view;
}

BinaryOpView viewBinaryOp(const AST& ast, NodeIndex node) {
    BinaryOpView view;
    if (node >= ast.nodeCount()) {
        return view;
    }
    const Node::Tag tag = ast.tag(node);
    if (tag != Node::Tag::Binary && tag != Node::Tag::Assign &&
        tag != Node::Tag::IndexExpr) {
        return view;
    }
    const Node::Data& data = ast.data(node);
    view.lhs = data.binary.lhs;
    view.rhs = data.binary.rhs;
    view.op_token = ast.mainToken(node);
    return view;
}

BlockView viewBlock(const AST& ast, NodeIndex node) {
    BlockView view;
    if (node >= ast.nodeCount() || ast.tag(node) != Node::Tag::Block) {
        return view;
    }
    const IndexList statements = ast.extraList(ast.data(node).list.start);
    view.statements =
        std::span<const NodeIndex>(statements.items, statements.count);
    return view;
}

ForCView viewForC(const AST& ast, NodeIndex node) {
    ForCView view;
    if (node >= ast.nodeCount() || ast.tag(node) != Node::Tag::ForC) {
        return view;
    }
    const IndexList parts = ast.extraList(ast.data(node).list.start);
    if (parts.count >= 4) {
        view.init = parts[0];
        view.cond = parts[1];
        view.step = parts[2];
        view.body = parts[3];
    }
    return view;
}

ForRangeView viewForRange(const AST& ast, NodeIndex node) {
    ForRangeView view;
    if (node >= ast.nodeCount() || ast.tag(node) != Node::Tag::ForRange) {
        return view;
    }
    const IndexList parts = ast.extraList(ast.data(node).list.start);
    if (parts.count >= 3) {
        view.binding = parts[0];
        view.iterable = parts[1];
        view.body = parts[2];
    }
    return view;
}

}  // namespace cora::ast
