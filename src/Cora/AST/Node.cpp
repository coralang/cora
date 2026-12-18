#include <Cora/AST/Node.h>

namespace cora::ast {

std::ostream& operator<<(std::ostream& out, Node::Tag tag) noexcept {
    switch (tag) {
#define CORA_AST_TAG_CASE(name) \
    case Node::Tag::name:       \
        return out << #name;
        CORA_AST_NODE_TAGS(CORA_AST_TAG_CASE)
#undef CORA_AST_TAG_CASE
        default:
            return out << "Unknown";
    }
}

std::ostream& operator<<(std::ostream& out, const Node& node) noexcept {
    out << "Node(" << node.tag << ")";
    return out;
}

}  // namespace cora::ast