/**
 * @file Printer.cpp
 * @brief Implements the human-readable AST renderer.
 */

#include <Cora/AST/Printer.h>
#include <Cora/AST/Views.h>

#include <cstddef>
#include <ostream>
#include <string_view>

namespace cora::ast {
namespace {
/**
 * @brief Renders one node and its children.
 *
 * @param[in] ast Tree being rendered.
 * @param[in] node Node index.
 * @param[in] depth Current indentation depth.
 * @param[in,out] out Destination stream.
 */
void printNode(const AST& ast, NodeIndex node, std::size_t depth,
               std::ostream& out) {
    if (node >= ast.nodeCount()) {
        return;
    }
    for (std::size_t index = 0; index < depth; ++index) {
        out << "  ";
    }
    out << '[' << node << "] " << ast.tag(node);
    const TokenIndex main_token = ast.mainToken(node);
    if (main_token != Node::TNull) {
        const std::string_view text = ast.tokenText(main_token);
        if (!text.empty()) {
            out << " '" << text << '\'';
        }
    }
    out << '\n';

    const auto child = [&ast, depth, &out](NodeIndex index) {
        printNode(ast, index, depth + 1, out);
    };

    switch (ast.tag(node)) {
        case Node::Tag::Root:
        case Node::Tag::Block:
        case Node::Tag::StructDecl:
        case Node::Tag::UnionDecl:
        case Node::Tag::EnumDecl:
        case Node::Tag::ArrayInit:
        case Node::Tag::Tuple:
        case Node::Tag::TypeTuple:
        case Node::Tag::GenericParams:
        case Node::Tag::CaptureClause:
        case Node::Tag::SliceExpr:
        case Node::Tag::SwitchCase: {
            const IndexList list = ast.extraList(ast.data(node).list.start);
            for (const NodeIndex item : list) {
                child(item);
            }
            break;
        }
        case Node::Tag::FnDecl: {
            const FnProtoView proto = viewFnProto(ast, node);
            for (const NodeIndex param : proto.params) {
                child(param);
            }
            child(proto.return_type);
            const FnDeclView decl = viewFnDecl(ast, node);
            child(decl.body);
            break;
        }
        case Node::Tag::Closure: {
            const IndexList parts = ast.extraList(ast.data(node).pair.a);
            for (std::size_t index = 0; index < parts.count; ++index) {
                child(parts[index]);
            }
            child(ast.data(node).pair.b);
            break;
        }
        case Node::Tag::GenericArgs:
        case Node::Tag::CompoundArrayInit:
        case Node::Tag::SwitchStmt: {
            const Node::Data& data = ast.data(node);
            child(data.call.callee);
            const IndexList items = ast.extraList(data.call.extra);
            for (const NodeIndex item : items) {
                child(item);
            }
            break;
        }
        case Node::Tag::EnumVariant:
        case Node::Tag::GenericParam:
        case Node::Tag::TupleItem: {
            child(ast.data(node).pair.a);
            child(ast.data(node).pair.b);
            break;
        }
        case Node::Tag::Call: {
            const CallView call = viewCall(ast, node);
            child(call.callee);
            for (const NodeIndex arg : call.args) {
                child(arg);
            }
            break;
        }
        case Node::Tag::StructInit: {
            const Node::Data& data = ast.data(node);
            child(data.call.callee);
            const IndexList fields = ast.extraList(data.call.extra);
            for (std::size_t index = 1; index < fields.count; index += 2) {
                child(fields[index]);
            }
            break;
        }
        case Node::Tag::IfSimple:
        case Node::Tag::While: {
            child(ast.data(node).conditional.cond);
            child(ast.data(node).conditional.then_blk);
            break;
        }
        case Node::Tag::IfFull: {
            const IfElseView view = viewIfElse(ast, node);
            child(view.cond);
            child(view.then_block);
            child(view.else_node);
            break;
        }
        case Node::Tag::ForC: {
            const ForCView view = viewForC(ast, node);
            child(view.init);
            child(view.cond);
            child(view.step);
            child(view.body);
            break;
        }
        case Node::Tag::ForRange: {
            const ForRangeView view = viewForRange(ast, node);
            child(view.binding);
            child(view.iterable);
            child(view.body);
            break;
        }
        case Node::Tag::Binary:
        case Node::Tag::Assign:
        case Node::Tag::IndexExpr:
        case Node::Tag::TypeArray: {
            child(ast.data(node).binary.lhs);
            child(ast.data(node).binary.rhs);
            break;
        }
        case Node::Tag::LetDecl:
        case Node::Tag::ConstDecl:
        case Node::Tag::FieldDecl:
        case Node::Tag::Param: {
            child(ast.data(node).pair.a);
            child(ast.data(node).pair.b);
            break;
        }
        case Node::Tag::FieldAccess:
            child(ast.data(node).pair.a);
            break;
        case Node::Tag::ImportDecl: {
            const IndexList path = ast.extraList(ast.data(node).list.start);
            for (std::size_t index = 0; index < path.count; ++index) {
                for (std::size_t indent = 0; indent <= depth; ++indent) {
                    out << "  ";
                }
                out << "token " << ast.tokenText(path[index]) << '\n';
            }
            break;
        }
        case Node::Tag::Return:
        case Node::Tag::ExprStmt:
        case Node::Tag::Paren:
        case Node::Tag::Unary:
        case Node::Tag::Defer:
        case Node::Tag::GotoStmt:
        case Node::Tag::LabelStmt:
        case Node::Tag::Unsafe:
        case Node::Tag::TypePointer:
        case Node::Tag::TypeSlice:
        case Node::Tag::TypeOptional:
        case Node::Tag::TypeConst:
        case Node::Tag::TypeDecl:
        case Node::Tag::TypeFn:
            child(ast.data(node).pair.a);
            break;
        case Node::Tag::Break:
        case Node::Tag::Continue:
        case Node::Tag::EmptyStmt:
        case Node::Tag::Capture:
        case Node::Tag::StructRest:
        case Node::Tag::Identifier:
        case Node::Tag::IntLit:
        case Node::Tag::FloatLit:
        case Node::Tag::StringLit:
        case Node::Tag::CharLit:
        case Node::Tag::BoolLit:
        case Node::Tag::NullLit:
        case Node::Tag::TypeName:
        case Node::Tag::Malformed:
        case Node::Tag::Count:
            break;
    }
}
}  // namespace

void Printer::print(const AST& ast, std::ostream& os) {
    os << "AST source=" << ast.source.size() << " tokens=" << ast.tokenCount()
       << " nodes=" << ast.nodeCount() << " extras=" << ast.extra_data.size()
       << " decls=" << ast.decls.size() << " errors=" << ast.errors.size()
       << '\n';
    if (ast.root != Node::Null) {
        printNode(ast, ast.root, 0, os);
    }
    for (const ParseError& error : ast.errors) {
        os << "error [" << error.span.start_offset << ','
           << error.span.end_offset << "): " << error.message << '\n';
    }
}

}  // namespace cora::ast
