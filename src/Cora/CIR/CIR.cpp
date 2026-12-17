/**
 * @file CIR.cpp
 * @brief Implements the chunked CIR container and string pool.
 */

#include <Cora/CIR/CIR.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace cora::cir {

StringRef StringPool::intern(std::string_view text) {
    if (text.empty()) {
        return NO_STRING;
    }
    for (std::size_t index = 0; index < offsets_.size(); ++index) {
        if (lengths_[index] != text.size()) {
            continue;
        }
        const std::uint32_t offset = offsets_[index];
        if (std::string_view(
                reinterpret_cast<const char*>(bytes_.data() + offset),
                text.size()) == text) {
            return offset;
        }
    }

    const auto offset = static_cast<std::uint32_t>(bytes_.size());
    bytes_.insert(bytes_.end(), text.begin(), text.end());
    lengths_.push_back(static_cast<std::uint32_t>(text.size()));
    offsets_.push_back(offset);
    return offset;
}

std::string_view StringPool::at(StringRef offset) const noexcept {
    if (offset == NO_STRING) {
        return {};
    }
    const auto it = std::ranges::lower_bound(offsets_, offset);
    if (it == offsets_.end() || *it != offset) {
        return {};
    }
    const std::size_t index = static_cast<std::size_t>(it - offsets_.begin());
    if (lengths_[index] == 0) {
        return {};
    }
    return std::string_view{
        reinterpret_cast<const char*>(bytes_.data() + offset), lengths_[index]};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool StringPool::contains(StringRef offset,
                          std::uint32_t length) const noexcept {
    if (offset == NO_STRING) {
        return length == 0;
    }
    const auto it = std::ranges::lower_bound(offsets_, offset);
    if (it == offsets_.end() || *it != offset) {
        return false;
    }
    const std::size_t index = static_cast<std::size_t>(it - offsets_.begin());
    return lengths_[index] == length;
}

bool StringPool::inBounds(StringRef offset,
                          std::uint32_t length) const noexcept {
    if (offset == NO_STRING) {
        return length == 0;
    }
    return static_cast<std::size_t>(offset) <= bytes_.size() &&
           static_cast<std::size_t>(length) <=
               bytes_.size() - static_cast<std::size_t>(offset);
}

void StringPool::loadFrom(const std::vector<std::uint8_t>& bytes,
                          const std::vector<std::uint32_t>& lengths) {
    std::uint64_t total = 0;
    for (const std::uint32_t length : lengths) {
        total += length;
    }
    if (total != bytes.size()) {
        throw std::runtime_error("CIR string lengths do not match byte pool");
    }

    bytes_ = bytes;
    lengths_ = lengths;
    offsets_.clear();
    offsets_.reserve(lengths_.size());
    std::uint32_t offset = 0;
    for (const std::uint32_t length : lengths_) {
        offsets_.push_back(offset);
        offset += length;
    }
}

void StringPool::clear() noexcept {
    bytes_.clear();
    lengths_.clear();
    offsets_.clear();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Ref Chunk::emit(Op opcode, std::uint32_t a, std::uint32_t b,
                std::uint32_t src_offset) {
    if (op.size() >= static_cast<std::size_t>(UINT32_MAX)) {
        throw std::length_error("CIR chunk has too many instructions");
    }
    const Ref ref = static_cast<Ref>(op.size());
    op.push_back(opcode);
    data.push_back(InstData{.a = a, .b = b});
    src.push_back(src_offset);
    return ref;
}

void Module::locate(std::uint32_t decl_src_start, std::uint32_t src_off,
                    std::uint32_t& line,  // NOLINT
                    std::uint32_t& col) const noexcept {
    const std::uint64_t absolute =
        static_cast<std::uint64_t>(decl_src_start) + src_off;
    if (line_starts.empty()) {
        line = 0;
        col = static_cast<std::uint32_t>(absolute);
        return;
    }
    const auto it = std::ranges::upper_bound(
        line_starts, static_cast<std::uint32_t>(absolute));
    if (it == line_starts.begin()) {
        line = 0;
        col = static_cast<std::uint32_t>(absolute);
        return;
    }
    const std::size_t index =
        static_cast<std::size_t>(it - line_starts.begin() - 1);
    line = static_cast<std::uint32_t>(index);
    col = static_cast<std::uint32_t>(
        absolute - static_cast<std::uint64_t>(line_starts[index]));
}

void Module::clear() noexcept {
    line_starts.clear();
    imports.clear();
    decls.clear();
    chunks.clear();
}

std::string_view declKindName(DeclKind kind) noexcept {
    switch (kind) {
        case DeclKind::Function:
            return "function";
        case DeclKind::Type:
            return "type";
        case DeclKind::Global:
            return "global";
        case DeclKind::Test:
            return "test";
        case DeclKind::Comptime:
            return "comptime";
    }
    return "unknown";
}

std::string_view opName(Op op) noexcept {
    switch (op) {
        case Op::Invalid:
            return "Invalid";
        case Op::IntLiteral:
            return "IntLiteral";
        case Op::FloatLiteral:
            return "FloatLiteral";
        case Op::StringLiteral:
            return "StringLiteral";
        case Op::BoolLiteral:
            return "BoolLiteral";
        case Op::NullLiteral:
            return "NullLiteral";
        case Op::Alloca:
            return "Alloca";
        case Op::Load:
            return "Load";
        case Op::Store:
            return "Store";
        case Op::Add:
            return "Add";
        case Op::Sub:
            return "Sub";
        case Op::Mul:
            return "Mul";
        case Op::Div:
            return "Div";
        case Op::Mod:
            return "Mod";
        case Op::And:
            return "And";
        case Op::Or:
            return "Or";
        case Op::Xor:
            return "Xor";
        case Op::Shl:
            return "Shl";
        case Op::Shr:
            return "Shr";
        case Op::Eq:
            return "Eq";
        case Op::Ne:
            return "Ne";
        case Op::Lt:
            return "Lt";
        case Op::Le:
            return "Le";
        case Op::Gt:
            return "Gt";
        case Op::Ge:
            return "Ge";
        case Op::Not:
            return "Not";
        case Op::Neg:
            return "Neg";
        case Op::Block:
            return "Block";
        case Op::Loop:
            return "Loop";
        case Op::CondBr:
            return "CondBr";
        case Op::Br:
            return "Br";
        case Op::Ret:
            return "Ret";
        case Op::RunDefer:
            return "RunDefer";
        case Op::Call:
            return "Call";
        case Op::IntrinsicCall:
            return "IntrinsicCall";
        case Op::StructInit:
            return "StructInit";
        case Op::FieldAccess:
            return "FieldAccess";
        case Op::Index:
            return "Index";
        case Op::TupleInit:
            return "TupleInit";
        case Op::TypeName:
            return "TypeName";
        case Op::PtrType:
            return "PtrType";
        case Op::RefType:
            return "RefType";
        case Op::ArrayType:
            return "ArrayType";
        case Op::FnType:
            return "FnType";
        case Op::Function:
            return "Function";
        case Op::Param:
            return "Param";
        case Op::DeclRef:
            return "DeclRef";
        case Op::Break:
            return "Break";
        case Op::Continue:
            return "Continue";
        case Op::Comptime:
            return "Comptime";
        case Op::Unsupported:
            return "Unsupported";
        case Op::ConstPtrType:
            return "ConstPtrType";
        case Op::RefMutType:
            return "RefMutType";
        case Op::BoolAnd:
            return "BoolAnd";
        case Op::BoolOr:
            return "BoolOr";
        case Op::CharLiteral:
            return "CharLiteral";
        case Op::Typed:
            return "Typed";
        case Op::ForIn:
            return "ForIn";
        case Op::IncDec:
            return "IncDec";
        case Op::AddrOf:
            return "AddrOf";
        case Op::AddrOfMut:
            return "AddrOfMut";
        case Op::Slice:
            return "Slice";
        case Op::StructType:
            return "StructType";
        case Op::BitNot:
            return "BitNot";
        case Op::Count:
            break;
    }
    return "Unknown";
}

bool isTerminator(Op op) noexcept {
    switch (op) {
        case Op::Br:
        case Op::Ret:
        case Op::Break:
        case Op::Continue:
            return true;
        default:
            return false;
    }
}

}  // namespace cora::cir
