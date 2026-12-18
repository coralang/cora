/**
 * @file Views.cpp
 * @brief Implements the typed CIR accessors.
 */

#include <Cora/CIR/Views.h>

#include <algorithm>
#include <cstddef>

namespace cora::cir {
namespace {
/**
 * @brief Returns true when `ref` names an instruction in `chunk`.
 *
 * @param[in] chunk Chunk to test.
 * @param[in] ref Reference to test.
 * @return True for an in-range instruction reference.
 */
[[nodiscard]] bool validRef(const Chunk& chunk, Ref ref) noexcept {
    return isInstruction(ref) && ref < chunk.op.size();
}

/**
 * @brief Returns a bounded slice of `extra`.
 *
 * @param[in] chunk Chunk owning the words.
 * @param[in] offset Offset of the length prefix.
 * @return View of the following words.
 */
[[nodiscard]] std::span<const Ref> extraSlice(const Chunk& chunk,
                                              std::uint32_t offset) {
    if (offset >= chunk.extra.size()) {
        return {};
    }
    const std::size_t count = std::min<std::size_t>(
        chunk.extra[offset], chunk.extra.size() - offset - 1);
    return std::span<const Ref>{chunk.extra.data() + offset + 1, count};
}
}  // namespace

std::span<const Ref> viewBlock(const Chunk& chunk, Ref block_ref) {
    assert(validRef(chunk, block_ref));
    if (!validRef(chunk, block_ref) || chunk.op[block_ref] != Op::Block) {
        return {};
    }
    return extraSlice(chunk, chunk.data[block_ref].a);
}

std::span<const Ref> viewLoop(const Chunk& chunk, Ref loop_ref) {
    assert(validRef(chunk, loop_ref));
    if (!validRef(chunk, loop_ref) || chunk.op[loop_ref] != Op::Loop) {
        return {};
    }
    return extraSlice(chunk, chunk.data[loop_ref].a);
}

CallView viewCall(const Chunk& chunk, Ref call_ref) {
    assert(validRef(chunk, call_ref));
    CallView view;
    if (!validRef(chunk, call_ref) || chunk.op[call_ref] != Op::Call) {
        return view;
    }
    const InstData& data = chunk.data[call_ref];
    view.callee = data.a;
    view.args = extraSlice(chunk, data.b);
    return view;
}

FunctionView viewFunction(const Chunk& chunk, Ref fn_ref) {
    assert(validRef(chunk, fn_ref));
    FunctionView view;
    if (!validRef(chunk, fn_ref) || chunk.op[fn_ref] != Op::Function) {
        return view;
    }
    const std::uint32_t offset = chunk.data[fn_ref].a;
    const auto base = static_cast<std::size_t>(offset);
    if (base + 2 >= chunk.extra.size()) {
        return view;
    }
    const std::uint32_t param_count = chunk.extra[base + 2];
    const std::size_t body_index = base + 3 + param_count;
    view.name = chunk.extra[base];
    view.ret_type = chunk.extra[base + 1];
    if (body_index < chunk.extra.size()) {
        view.body = chunk.extra[body_index];
    }
    return view;
}

std::span<const Ref> viewFunctionParams(const Chunk& chunk, Ref fn_ref) {
    assert(validRef(chunk, fn_ref));
    if (!validRef(chunk, fn_ref) || chunk.op[fn_ref] != Op::Function) {
        return {};
    }
    const std::uint32_t offset = chunk.data[fn_ref].a;
    const auto base = static_cast<std::size_t>(offset);
    if (base + 2 >= chunk.extra.size()) {
        return {};
    }
    const std::size_t available = chunk.extra.size() - base - 3;
    const std::size_t count =
        std::min<std::size_t>(chunk.extra[base + 2], available);
    return std::span<const Ref>{chunk.extra.data() + base + 3, count};
}

CondBrView viewCondBr(const Chunk& chunk, Ref br_ref) {
    assert(validRef(chunk, br_ref));
    CondBrView view;
    if (!validRef(chunk, br_ref) || chunk.op[br_ref] != Op::CondBr) {
        return view;
    }
    const InstData& data = chunk.data[br_ref];
    view.cond = data.a;
    if (static_cast<std::size_t>(data.b) + 1 < chunk.extra.size()) {
        view.then_block = chunk.extra[data.b];
        view.else_block = chunk.extra[data.b + 1];
    }
    return view;
}

AllocaView viewAlloca(const Chunk& chunk, Ref alloc_ref) {
    assert(validRef(chunk, alloc_ref));
    AllocaView view;
    if (!validRef(chunk, alloc_ref) || chunk.op[alloc_ref] != Op::Alloca) {
        return view;
    }
    const InstData& data = chunk.data[alloc_ref];
    view.type = data.a;
    if (data.b < chunk.extra.size()) {
        view.name = chunk.extra[data.b];
        if (static_cast<std::size_t>(data.b) + 1 < chunk.extra.size()) {
            view.flags = chunk.extra[data.b + 1];
        }
    }
    return view;
}

DeclRefView viewDeclRef(const Chunk& chunk, Ref ref) {
    assert(validRef(chunk, ref));
    DeclRefView view;
    if (!validRef(chunk, ref) || chunk.op[ref] != Op::DeclRef) {
        return view;
    }
    const InstData& data = chunk.data[ref];
    view.name = data.a;
    view.import_idx = data.b;
    return view;
}

std::span<const Ref> viewRefList(const Chunk& chunk, std::uint32_t offset) {
    return extraSlice(chunk, offset);
}

StructTypeView viewStructType(const Chunk& chunk, Ref ref) {
    assert(validRef(chunk, ref));
    StructTypeView view;
    if (!validRef(chunk, ref) || chunk.op[ref] != Op::StructType) {
        return view;
    }
    view.fields = extraSlice(chunk, chunk.data[ref].a);
    return view;
}

StructInitView viewStructInit(const Chunk& chunk, Ref ref) {
    assert(validRef(chunk, ref));
    StructInitView view;
    if (!validRef(chunk, ref) || chunk.op[ref] != Op::StructInit) {
        return view;
    }
    view.type = chunk.data[ref].a;
    view.fields = extraSlice(chunk, chunk.data[ref].b);
    return view;
}

ForInView viewForIn(const Chunk& chunk, Ref ref) {
    assert(validRef(chunk, ref));
    ForInView view;
    if (!validRef(chunk, ref) || chunk.op[ref] != Op::ForIn) {
        return view;
    }
    const std::span<const Ref> parts = extraSlice(chunk, chunk.data[ref].a);
    if (parts.size() >= 3) {
        view.iterable = parts[0];
        view.binding = parts[1];
        view.body = parts[2];
    }
    return view;
}

}  // namespace cora::cir
