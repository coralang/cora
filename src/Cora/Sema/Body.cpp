/**
 * @file Body.cpp
 * @brief Implements the AIR scaffolding of the body builder: blocks, scopes,
 *        locals, places, statements, and the entry points that build whole
 *        function bodies and compile-time expressions.
 */
#include "Body.h"

#include <algorithm>
#include <cstring>

namespace cora::sema {

using air::BinaryOp;
using air::Rvalue;
using air::RvalueKind;
using cir::Op;
using diag::DiagID;

// -----------------------------------------------------------------------
// Construction
// -----------------------------------------------------------------------
BodyBuilder::BodyBuilder(Analyzer& analyzer, const Ctx& ctx, Mode mode,
                         BodyBuilder* parent)
    : m_a(analyzer),
      m_pool(analyzer.pool),
      m_ctx(ctx),
      m_chunk(*ctx.chunk),
      m_mode(mode),
      m_parent(parent),
      m_active(ctx.chunk->op.size(), 0) {}

// -----------------------------------------------------------------------
// Blocks
// -----------------------------------------------------------------------
BlockId BodyBuilder::newBlock() {
    m_blocks.emplace_back();
    return static_cast<BlockId>(m_blocks.size() - 1);
}

BodyBuilder::BB& BodyBuilder::cur() {
    if (m_cur == air::c_no_id) {
        m_cur = newBlock();  // Code after a terminator lands in a dead block.
        m_reachable = false;
    }
    return m_blocks[m_cur];
}

void BodyBuilder::enter(BlockId block) {
    m_cur = block;
    m_reachable = m_blocks[block].reachable;
}

void BodyBuilder::markReachable(BlockId block) {
    if (live()) {
        m_blocks[block].reachable = true;
    }
}

void BodyBuilder::finish(const air::Terminator& terminator, cir::Ref src) {
    BB& block = cur();
    block.terminator = terminator;
    block.terminator_src = src;
    block.terminated = true;
    m_cur = air::c_no_id;
}

void BodyBuilder::jump(BlockId target, cir::Ref src) {
    markReachable(target);
    air::Terminator terminator;
    terminator.kind = air::TerminatorKind::Goto;
    terminator.a = target;
    finish(terminator, src);
}

BlockId BodyBuilder::splitAt(cir::Ref /*src*/) {
    const BlockId next = newBlock();
    markReachable(next);
    return next;
}

void BodyBuilder::emit(const air::Statement& statement, cir::Ref src) {
    BB& block = cur();
    block.statements.push_back(statement);
    block.sources.push_back(src);
}

// -----------------------------------------------------------------------
// Scopes and locals
// -----------------------------------------------------------------------
void BodyBuilder::killScopes(std::size_t down_to, cir::Ref src) {
    if (!live()) {
        return;
    }
    for (std::size_t scope = m_scopes.size(); scope > down_to; --scope) {
        const auto& locals = m_scopes[scope - 1].live;
        for (auto local = locals.rbegin(); local != locals.rend(); ++local) {
            air::Statement statement;
            statement.kind = air::StatementKind::StorageDead;
            statement.a = *local;
            emit(statement, src);
        }
    }
}

void BodyBuilder::popScope(cir::Ref src) {
    killScopes(m_scopes.size() - 1, src);
    m_scopes.pop_back();
}

LocalId BodyBuilder::newLocal(TypeId type, air::SymbolId name,
                              air::LocalKind kind, bool is_mutable,
                              cir::Ref src) {
    air::Local local;
    local.type = type;
    local.name = name;
    local.kind = kind;
    local.is_mutable = is_mutable;
    m_body.locals.push_back(local);
    m_body.local_src.push_back(src);
    return static_cast<LocalId>(m_body.locals.size() - 1);
}

LocalId BodyBuilder::temp(TypeId type, cir::Ref src) {
    return newLocal(type, 0, air::LocalKind::Temp, true, src);
}

LocalId BodyBuilder::borrowedTemp(TypeId type, cir::Ref src) {
    const LocalId local = temp(type, src);
    air::Statement statement;
    statement.kind = air::StatementKind::StorageLive;
    statement.a = local;
    emit(statement, src);
    m_scopes.back().live.push_back(local);
    return local;
}

LocalId BodyBuilder::declare(TypeId type, std::string_view name,
                             bool is_mutable, cir::Ref src) {
    const LocalId local = newLocal(type, m_pool.intern_symbol(name),
                                   air::LocalKind::User, is_mutable, src);
    air::Statement statement;
    statement.kind = air::StatementKind::StorageLive;
    statement.a = local;
    emit(statement, src);
    m_scopes.back().live.push_back(local);
    return local;
}

// -----------------------------------------------------------------------
// Places, rvalues, operands
// -----------------------------------------------------------------------
PlaceId BodyBuilder::addPlace(LocalId local,
                              std::span<const air::Projection> path,
                              TypeId type) {
    air::Place place;
    place.local = local;
    place.path.start = static_cast<std::uint32_t>(m_body.projections.size());
    place.path.count = static_cast<std::uint32_t>(path.size());
    m_body.projections.insert(m_body.projections.end(), path.begin(),
                              path.end());
    place.type = type;
    m_body.places.push_back(place);
    return static_cast<PlaceId>(m_body.places.size() - 1);
}

PlaceId BodyBuilder::localPlace(LocalId local) {
    return addPlace(local, {}, m_body.locals[local].type);
}

PlaceId BodyBuilder::project(PlaceId base, const air::Projection& step) {
    const air::Place from = m_body.places[base];
    std::vector<air::Projection> path(
        m_body.projections.begin() + from.path.start,
        m_body.projections.begin() + from.path.start + from.path.count);
    path.push_back(step);
    return addPlace(from.local, path, step.type);
}

air::RvalueId BodyBuilder::addRvalue(const Rvalue& rvalue) {
    m_body.rvalues.push_back(rvalue);
    return static_cast<air::RvalueId>(m_body.rvalues.size() - 1);
}

void BodyBuilder::assign(PlaceId place, const Rvalue& rvalue, cir::Ref src) {
    air::Statement statement;
    statement.kind = air::StatementKind::Assign;
    statement.a = place;
    statement.b = addRvalue(rvalue);
    emit(statement, src);
}

Operand BodyBuilder::constOperand(TypeId type, ValueId value) {
    m_body.constants.push_back(air::Constant{type, value});
    return Operand::make(
        air::OperandKind::Const,
        static_cast<std::uint32_t>(m_body.constants.size() - 1));
}

Operand BodyBuilder::placeOperand(PlaceId place) {
    return Operand::make(isCopy(m_body.places[place].type)
                             ? air::OperandKind::Copy
                             : air::OperandKind::Move,
                         place);
}

bool BodyBuilder::isCopy(TypeId type, int depth) const {
    if (depth > 32) {
        return false;
    }
    const TypeKey& type_key = key(type);
    switch (type_key.tag) {
        case TypeTag::Reference:
            return !type_key.is_mutable;
        case TypeTag::Array:
            return isCopy(type_key.element, depth + 1);
        case TypeTag::Struct:
            return std::ranges::all_of(m_pool.fields(type), [&](const auto& f) {
                return isCopy(f.type, depth + 1);
            });
        case TypeTag::Slice:
            return false;
        default:
            return true;
    }
}

Val BodyBuilder::valueOf(TypeId type, Operand operand, ValueId known) {
    Val value;
    value.kind = VK::Value;
    value.type = type;
    value.operand = operand;
    value.known = known;
    return value;
}

Val BodyBuilder::constVal(TypeId type, ValueId value) {
    return valueOf(type, constOperand(type, value), value);
}

Val BodyBuilder::emitRvalue(TypeId type, const Rvalue& rvalue, cir::Ref src) {
    const LocalId local = temp(type, src);
    const PlaceId place = localPlace(local);
    assign(place, rvalue, src);
    return valueOf(type, placeOperand(place));
}

Val BodyBuilder::freeze(const Val& value, cir::Ref src) {
    if (value.kind != VK::Value ||
        value.operand.kind() == air::OperandKind::Const) {
        return value;
    }
    Rvalue use;
    use.kind = RvalueKind::Use;
    use.a = value.operand.bits;
    return emitRvalue(value.type, use, src);
}

void BodyBuilder::rollback(const Mark& to) {
    while (m_memo_log.size() > to.memo) {
        m_memo.erase(m_memo_log.back());
        m_memo_log.pop_back();
    }
    while (m_places_log.size() > to.places) {
        m_places.erase(m_places_log.back());
        m_places_log.pop_back();
    }
}

PlaceId BodyBuilder::operandPlace(const Val& value, cir::Ref src) {
    if (value.operand.kind() != air::OperandKind::Const) {
        return value.operand.id();
    }
    const LocalId local = borrowedTemp(value.type, src);
    Rvalue use;
    use.kind = RvalueKind::Use;
    use.a = value.operand.bits;
    const PlaceId place = localPlace(local);
    assign(place, use, src);
    return place;
}

void BodyBuilder::assertThat(const Operand& condition, air::AssertKind kind,
                             cir::Ref src) {
    const BlockId next = splitAt(src);
    air::Terminator terminator;
    terminator.kind = air::TerminatorKind::Assert;
    terminator.a = condition.bits;
    terminator.b = next;
    terminator.c = static_cast<std::uint32_t>(kind);
    finish(terminator, src);
    enter(next);
}

// -----------------------------------------------------------------------
// Statements
// -----------------------------------------------------------------------
void BodyBuilder::evalBlock(cir::Ref ref) {
    pushScope();
    evalMembers(cir::viewBlock(m_chunk, ref));
    popScope(ref);
}

void BodyBuilder::evalMembers(std::span<const cir::Ref> members) {
    // A value that a later `return` reads must be taken before deferred
    // blocks run, so remember which members `return` uses.
    std::vector<cir::Ref> returned;
    for (const cir::Ref member : members) {
        if (valid(member) && m_chunk.op[member] == Op::Ret &&
            valid(m_chunk.data[member].a)) {
            returned.push_back(m_chunk.data[member].a);
        }
    }
    for (std::size_t index = 0; index < members.size(); ++index) {
        evalMember(members, index, returned);
    }
}

void BodyBuilder::evalMember(std::span<const cir::Ref> members,
                             std::size_t& index,
                             const std::vector<cir::Ref>& returned) {
    const cir::Ref member = members[index];
    if (!valid(member)) {
        return;
    }
    const Op op = m_chunk.op[member];
    const bool implicit_return = op == Op::Ret && m_chunk.data[member].b == 1 &&
                                 m_chunk.data[member].a == cir::VOID_REF;
    if (!live() && !m_warned_dead && op != Op::RunDefer && !implicit_return) {
        m_warned_dead = true;
        m_a.report(DiagID::warn_unreachable_code, m_ctx.at(member),
                   diag::format_diag(DiagID::warn_unreachable_code));
    }
    if (op == Op::Alloca) {
        cir::Ref init = cir::VOID_REF;
        cir::Ref store = member;
        if (index + 1 < members.size() && valid(members[index + 1]) &&
            m_chunk.op[members[index + 1]] == Op::Store &&
            m_chunk.data[members[index + 1]].a == member) {
            ++index;
            store = members[index];
            init = m_chunk.data[store].b;
        }
        declareLocal(member, init, store);
        return;
    }
    const Val value = eval(member);
    if (value.kind == VK::Value &&
        std::ranges::find(returned, member) != returned.end()) {
        m_memo[member] = freeze(value, member);
    }
}

TypeId BodyBuilder::declaredType(cir::Ref type_ref, bool has_init,
                                 bool& infer_length) {
    infer_length = false;
    if (type_ref == cir::VOID_REF) {
        return 0;
    }
    if (valid(type_ref) && m_chunk.op[type_ref] == Op::ArrayType &&
        m_chunk.data[type_ref].b == cir::ZERO_REF && has_init) {
        infer_length = true;
        const TypeId element =
            m_a.resolveType(m_ctx, m_chunk.data[type_ref].a, false);
        return element == m_pool.error_type() ? element : m_pool.slice(element);
    }
    return m_a.resolveType(m_ctx, type_ref, false);
}

TypeId BodyBuilder::defaultType(const Val& value, cir::Ref src) {
    switch (value.kind) {
        case VK::Value:
        case VK::Func:
            return value.type;
        case VK::Int:
            return m_pool.int_type(32, true);
        case VK::Float:
            return m_pool.float_type(64);
        case VK::Null:
            invalid(src, "cannot infer a type from 'null'; write the type");
            break;
        case VK::Void:
            invalid(src, "a variable cannot have type 'void'");
            break;
        case VK::Poison:
            break;
        default:
            invalid(src, "expected a value");
            break;
    }
    return m_pool.error_type();
}

void BodyBuilder::declareLocal(cir::Ref alloca, cir::Ref init, cir::Ref src) {
    const cir::AllocaView view = cir::viewAlloca(m_chunk, alloca);
    AllocaInfo info;
    info.name = std::string(str(view.name));
    const bool is_const = (view.flags & cir::ALLOCA_CONST) != 0;
    info.is_mutable = (view.flags & cir::ALLOCA_MUTABLE) != 0 && !is_const;
    const TypeId failure = m_pool.error_type();

    const auto poisoned = [&]() {
        info.poisoned = true;
        info.type = failure;
        m_poisoned = true;
        m_allocas[alloca] = info;
    };
    const auto check_type = [&](TypeId type) {
        const TypeTag type_tag = tag(type);
        if (type_tag == TypeTag::Void || type_tag == TypeTag::Null ||
            type_tag == TypeTag::Slice) {
            invalid(src, "variable '" + info.name + "' cannot have type '" +
                             m_a.name(type) + "'");
            return false;
        }
        return true;
    };

    bool infer_length = false;
    const TypeId declared =
        declaredType(view.type, init != cir::VOID_REF, infer_length);
    if (declared == failure) {
        if (init != cir::VOID_REF) {
            (void)eval(init);
        }
        poisoned();
        return;
    }
    if (init == cir::VOID_REF) {
        if (declared == 0) {
            invalid(src, "cannot infer the type of '" + info.name + "'");
            poisoned();
            return;
        }
        if (is_const) {
            invalid(src, "constant '" + info.name + "' needs a value");
            poisoned();
            return;
        }
        if (!check_type(declared)) {
            poisoned();
            return;
        }
        info.type = declared;
        info.local = declare(declared, info.name, info.is_mutable, src);
        m_allocas[alloca] = info;
        return;
    }

    Val value = eval(init, declared);
    if (value.kind == VK::Poison) {
        poisoned();
        return;
    }
    TypeId type = declared;
    if (infer_length) {
        value = defaulted(value, init);
        if (value.kind != VK::Value || tag(value.type) != TypeTag::Array ||
            key(value.type).element != key(declared).element) {
            const TypeId found =
                value.kind == VK::Value ? value.type : m_pool.void_type();
            mismatch(init, declared, found);
            poisoned();
            return;
        }
        type = value.type;
    } else if (declared == 0) {
        type = defaultType(value, init);
        if (type == failure) {
            poisoned();
            return;
        }
    }

    if (is_const && declared == 0 &&
        (value.kind == VK::Int || value.kind == VK::Float)) {
        // An unannotated constant stays a compile-time number.
        info.type = value.kind == VK::Int ? m_pool.comptime_int_type()
                                          : m_pool.comptime_float_type();
        info.has_value = true;
        info.value = value;
        m_allocas[alloca] = info;
        return;
    }
    if (!infer_length) {
        value = coerce(value, type, init, true);
    }
    if (value.kind != VK::Value && value.kind != VK::Func) {
        poisoned();
        return;
    }
    if (value.kind == VK::Func) {
        value = coerce(value, type, init);
    }
    if (value.kind != VK::Value || !check_type(type)) {
        poisoned();
        return;
    }
    info.type = type;
    info.local = declare(type, info.name, info.is_mutable, src);
    Rvalue use;
    use.kind = RvalueKind::Use;
    use.a = value.operand.bits;
    assign(localPlace(info.local), use, src);
    if (is_const && value.known != 0) {
        info.has_value = true;
        info.value = constVal(type, value.known);
    }
    m_allocas[alloca] = info;
}

BodyBuilder::AllocaInfo* BodyBuilder::findAlloca(cir::Ref alloca) {
    const auto found = m_allocas.find(alloca);
    if (found != m_allocas.end()) {
        return &found->second;
    }
    return m_parent != nullptr ? m_parent->findAlloca(alloca) : nullptr;
}

Val BodyBuilder::evalStore(cir::Ref ref) {
    const cir::Ref target = m_chunk.data[ref].a;
    const cir::Ref value_ref = m_chunk.data[ref].b;
    if (!valid(target)) {
        return bad();
    }
    const auto discard = [&]() {
        (void)eval(value_ref);
        return Val{VK::Void};
    };

    if (m_chunk.op[target] == Op::Alloca) {
        AllocaInfo* info = findAlloca(target);
        const std::string name(str(cir::viewAlloca(m_chunk, target).name));
        if (info == nullptr || m_allocas.find(target) == m_allocas.end()) {
            invalid(ref,
                    "cannot assign to '" + name + "' from compile-time code");
            (void)discard();
            return bad();
        }
        if (info->poisoned) {
            return discard();
        }
        if (info->local == air::c_no_id || !info->is_mutable) {
            err(DiagID::err_not_mutable, ref, "assign to '" + name + "'",
                "'" + name + "'");
            return discard();
        }
        Val value = eval(value_ref, info->type);
        value = coerce(value, info->type, value_ref, true);
        if (value.kind == VK::Value) {
            Rvalue use;
            use.kind = RvalueKind::Use;
            use.a = value.operand.bits;
            assign(localPlace(info->local), use, ref);
        }
        return Val{VK::Void};
    }

    if (m_chunk.op[target] == Op::DeclRef) {
        const std::optional<Val> global = tryStatic(target);
        if (global && global->kind == VK::Global &&
            !m_a.decls[global->index].is_mutable &&
            m_a.resolve(global->index, m_ctx.at(target))) {
            err(DiagID::err_not_mutable, ref,
                "assign to '" + m_a.decls[global->index].key + "'",
                "'" + m_a.decls[global->index].key + "'");
            return discard();
        }
    }
    PlaceVal place;
    if (!placeOf(target, place)) {
        invalid(target, "cannot assign to this expression");
        (void)discard();
        return bad();
    }
    if (!place.ok) {
        return discard();
    }
    if (!requireMutable(place, ref, "assign to " + place.desc)) {
        return discard();
    }
    Val value = eval(value_ref, place.type);
    value = coerce(value, place.type, value_ref, true);
    if (value.kind == VK::Value) {
        Rvalue use;
        use.kind = RvalueKind::Use;
        use.a = value.operand.bits;
        assign(place.id, use, ref);
    }
    return Val{VK::Void};
}

Val BodyBuilder::evalCondBr(cir::Ref ref) {
    const cir::CondBrView view = cir::viewCondBr(m_chunk, ref);
    Val condition = eval(view.cond, m_pool.bool_type());
    condition = coerce(condition, m_pool.bool_type(), view.cond);
    const BlockId then_block = newBlock();
    const BlockId else_block = newBlock();
    const BlockId join = newBlock();

    if (condition.kind == VK::Value) {
        condition = freeze(condition, view.cond);
        markReachable(then_block);
        markReachable(else_block);
        air::Terminator terminator;
        terminator.kind = air::TerminatorKind::Switch;
        terminator.a = condition.operand.bits;
        terminator.b = static_cast<std::uint32_t>(m_body.cases.size());
        terminator.c = 1;
        terminator.d = then_block;
        m_body.cases.push_back(air::SwitchCase{0, else_block});
        finish(terminator, ref);
    } else {
        jump(then_block, ref);  // Keep analyzing both arms after an error.
    }

    enter(then_block);
    (void)eval(view.then_block);
    if (live()) {
        jump(join, ref);
    }
    enter(else_block);
    (void)eval(view.else_block);
    if (live()) {
        jump(join, ref);
    }
    enter(join);
    return Val{VK::Void};
}

Val BodyBuilder::evalLoop(cir::Ref ref) {
    const std::span<const cir::Ref> members = cir::viewLoop(m_chunk, ref);
    if (members.size() < 2) {
        invalid(ref, "malformed loop");
        return bad();
    }
    const cir::Ref cond = members[0];
    const cir::Ref body = members[1];
    const cir::Ref step = members.size() > 2 ? members[2] : cir::VOID_REF;

    const BlockId header = newBlock();
    const BlockId body_block = newBlock();
    const BlockId exit_block = newBlock();
    const BlockId step_block = step != cir::VOID_REF ? newBlock() : header;

    jump(header, ref);
    enter(header);
    if (cond == cir::TRUE_REF) {
        jump(body_block, ref);
    } else {
        pushScope();
        const Mark region = mark();
        Val condition = eval(cond, m_pool.bool_type());
        condition = coerce(condition, m_pool.bool_type(), cond);
        if (condition.kind == VK::Value) {
            condition = freeze(condition, cond);
        }
        popScope(cond);
        rollback(region);
        if (condition.kind == VK::Value && condition.known != 0 &&
            bitsOf(condition.known) != 0) {
            // `while (true)`: the loop only ends through `break`.
            jump(body_block, ref);
        } else if (condition.kind == VK::Value) {
            markReachable(body_block);
            markReachable(exit_block);
            air::Terminator terminator;
            terminator.kind = air::TerminatorKind::Switch;
            terminator.a = condition.operand.bits;
            terminator.b = static_cast<std::uint32_t>(m_body.cases.size());
            terminator.c = 1;
            terminator.d = body_block;
            m_body.cases.push_back(air::SwitchCase{0, exit_block});
            finish(terminator, cond);
        } else {
            jump(body_block, ref);
        }
    }

    m_loops.push_back(LoopInfo{exit_block, step_block, m_scopes.size()});
    enter(body_block);
    (void)eval(body);
    if (live()) {
        jump(step_block, ref);
    }
    if (step != cir::VOID_REF) {
        enter(step_block);
        pushScope();
        (void)eval(step);
        popScope(step);
        if (live()) {
            jump(header, ref);
        }
    }
    m_loops.pop_back();
    enter(exit_block);
    return Val{VK::Void};
}

Val BodyBuilder::evalForIn(cir::Ref ref) {
    const cir::ForInView view = cir::viewForIn(m_chunk, ref);
    const TypeId usize = m_pool.size_type(false);
    PlaceVal sequence = placeOrTemp(view.iterable, true);
    if (sequence.ok) {
        sequence = autoDeref(sequence, view.iterable);
    }
    const bool iterable =
        sequence.ok && (tag(sequence.type) == TypeTag::Array ||
                        tag(sequence.type) == TypeTag::Slice);
    if (sequence.ok && !iterable) {
        invalid(view.iterable, "cannot iterate over a value of type '" +
                                   m_a.name(sequence.type) + "'");
    }
    if (!iterable) {
        m_poisoned = true;
        if (valid(view.binding) && m_chunk.op[view.binding] == Op::Alloca) {
            AllocaInfo dead;
            dead.poisoned = true;
            dead.type = m_pool.error_type();
            m_allocas[view.binding] = dead;
        }
        (void)eval(view.body);
        return Val{VK::Void};
    }

    const TypeId element = key(sequence.type).element;
    const LocalId length = temp(usize, ref);
    Rvalue length_value;
    length_value.kind = RvalueKind::Len;
    length_value.a = sequence.id;
    assign(localPlace(length), length_value, ref);
    const LocalId index = temp(usize, ref);
    Rvalue zero;
    zero.kind = RvalueKind::Use;
    zero.a = constOperand(usize, m_pool.intern_uint(0, usize)).bits;
    assign(localPlace(index), zero, ref);

    const BlockId header = newBlock();
    const BlockId body_block = newBlock();
    const BlockId step_block = newBlock();
    const BlockId exit_block = newBlock();
    jump(header, ref);
    enter(header);
    const LocalId more = temp(m_pool.bool_type(), ref);
    Rvalue less;
    less.kind = RvalueKind::Binary;
    less.op = static_cast<std::uint8_t>(BinaryOp::Lt);
    less.a = Operand::make(air::OperandKind::Copy, localPlace(index)).bits;
    less.b = Operand::make(air::OperandKind::Copy, localPlace(length)).bits;
    assign(localPlace(more), less, ref);
    markReachable(body_block);
    markReachable(exit_block);
    air::Terminator terminator;
    terminator.kind = air::TerminatorKind::Switch;
    terminator.a = Operand::make(air::OperandKind::Copy, localPlace(more)).bits;
    terminator.b = static_cast<std::uint32_t>(m_body.cases.size());
    terminator.c = 1;
    terminator.d = body_block;
    m_body.cases.push_back(air::SwitchCase{0, exit_block});
    finish(terminator, ref);

    m_loops.push_back(LoopInfo{exit_block, step_block, m_scopes.size()});
    enter(body_block);
    pushScope();
    AllocaInfo info;
    info.type = element;
    if (valid(view.binding) && m_chunk.op[view.binding] == Op::Alloca) {
        const cir::AllocaView binding = cir::viewAlloca(m_chunk, view.binding);
        info.name = std::string(str(binding.name));
        if (binding.type != cir::VOID_REF) {
            const TypeId written = m_a.resolveType(m_ctx, binding.type, false);
            if (written != m_pool.error_type() && written != element) {
                mismatch(binding.type, element, written);
                m_poisoned = true;
            }
        }
        info.local = declare(element, info.name, false, view.binding);
        const air::Projection step{air::ProjectionKind::Index, index, element};
        Rvalue use;
        use.kind = RvalueKind::Use;
        use.a = placeOperand(project(sequence.id, step)).bits;
        assign(localPlace(info.local), use, view.binding);
        m_allocas[view.binding] = info;
    }
    (void)eval(view.body);
    popScope(ref);
    if (live()) {
        jump(step_block, ref);
    }
    enter(step_block);
    Rvalue next;
    next.kind = RvalueKind::Binary;
    next.op = static_cast<std::uint8_t>(BinaryOp::Add);
    next.a = Operand::make(air::OperandKind::Copy, localPlace(index)).bits;
    next.b = constOperand(usize, m_pool.intern_uint(1, usize)).bits;
    assign(localPlace(index), next, ref);
    jump(header, ref);
    m_loops.pop_back();
    enter(exit_block);
    return Val{VK::Void};
}

Val BodyBuilder::evalRet(cir::Ref ref) {
    const cir::Ref value_ref = m_chunk.data[ref].a;
    const bool implicit = m_chunk.data[ref].b == 1;
    if (m_mode == Mode::Comptime) {
        invalid(ref, "cannot return from compile-time code");
        return bad();
    }
    if (m_defer_depth > 0) {
        invalid(ref, "cannot return from a deferred block");
        return bad();
    }
    const TypeId void_type = m_pool.void_type();
    const auto leave = [&]() {
        killScopes(0, ref);
        air::Terminator terminator;
        terminator.kind = air::TerminatorKind::Return;
        finish(terminator, ref);
    };

    if (value_ref == cir::VOID_REF) {
        if (implicit && !live()) {
            return Val{VK::Void};
        }
        if (m_ret != void_type) {
            if (implicit) {
                err(DiagID::err_missing_return, ref, m_a.name(m_ret));
            } else {
                mismatch(ref, m_ret, void_type);
            }
            m_poisoned = true;
        }
        leave();
        return Val{VK::Void};
    }

    Val value = eval(value_ref, m_ret == void_type ? 0 : m_ret);
    if (m_ret == void_type) {
        if (!implicit && value.kind != VK::Void && value.kind != VK::Poison) {
            const TypeId found =
                value.kind == VK::Value || value.kind == VK::Func
                    ? value.type
                    : defaultType(value, value_ref);
            mismatch(value_ref, void_type, found);
            m_poisoned = true;
        }
    } else {
        value = coerce(value, m_ret, value_ref, true);
        if (value.kind == VK::Value) {
            Rvalue use;
            use.kind = RvalueKind::Use;
            use.a = value.operand.bits;
            assign(localPlace(0), use, ref);
        }
    }
    leave();
    return Val{VK::Void};
}

Val BodyBuilder::evalJump(cir::Ref ref, bool is_break) {
    if (m_loops.size() <= m_defer_loop_floor) {
        invalid(ref, std::string("`") + (is_break ? "break" : "continue") +
                         "` is only allowed inside a loop");
        return bad();
    }
    const LoopInfo loop = m_loops.back();
    killScopes(loop.scopes, ref);
    jump(is_break ? loop.exit : loop.next, ref);
    return Val{VK::Void};
}

Val BodyBuilder::evalDefer(cir::Ref ref) {
    const cir::Ref block = m_chunk.data[ref].a;
    ++m_defer_depth;
    const std::size_t floor = m_defer_loop_floor;
    m_defer_loop_floor = m_loops.size();
    const Mark region = mark();
    (void)eval(block);
    rollback(region);
    m_defer_loop_floor = floor;
    --m_defer_depth;
    return Val{VK::Void};
}

// -----------------------------------------------------------------------
// Completion
// -----------------------------------------------------------------------
void BodyBuilder::assemble(air::Body& out) {
    // Keep only the blocks reachable from the entry.
    std::vector<char> reached(m_blocks.size(), 0);
    std::vector<BlockId> pending{0};
    reached[0] = 1;
    const auto visit = [&](BlockId target) {
        if (target < reached.size() && reached[target] == 0) {
            reached[target] = 1;
            pending.push_back(target);
        }
    };
    while (!pending.empty()) {
        const BlockId id = pending.back();
        pending.pop_back();
        const BB& block = m_blocks[id];
        if (!block.terminated) {
            continue;
        }
        const air::Terminator& t = block.terminator;
        switch (t.kind) {
            case air::TerminatorKind::Goto:
                visit(t.a);
                break;
            case air::TerminatorKind::Switch:
                for (std::uint32_t i = 0; i < t.c; ++i) {
                    visit(m_body.cases[t.b + i].target);
                }
                visit(t.d);
                break;
            case air::TerminatorKind::Call:
                visit(m_body.calls[t.a].next);
                break;
            case air::TerminatorKind::Assert:
                visit(t.b);
                break;
            default:
                break;
        }
    }
    std::vector<BlockId> renumber(m_blocks.size(), air::c_no_id);
    BlockId count = 0;
    for (BlockId id = 0; id < m_blocks.size(); ++id) {
        if (reached[id] != 0) {
            renumber[id] = count++;
        }
    }
    const auto remap = [&](std::uint32_t& target) {
        target = renumber[target];
    };

    for (BlockId id = 0; id < m_blocks.size(); ++id) {
        if (reached[id] == 0) {
            continue;
        }
        BB& block = m_blocks[id];
        air::BasicBlock result;
        result.statements.start =
            static_cast<std::uint32_t>(m_body.statements.size());
        result.statements.count =
            static_cast<std::uint32_t>(block.statements.size());
        m_body.statements.insert(m_body.statements.end(),
                                 block.statements.begin(),
                                 block.statements.end());
        m_body.statement_src.insert(m_body.statement_src.end(),
                                    block.sources.begin(), block.sources.end());
        air::Terminator t = block.terminator;
        if (!block.terminated) {
            t = air::Terminator{};
            t.kind = air::TerminatorKind::Unreachable;
        }
        switch (t.kind) {
            case air::TerminatorKind::Goto:
                remap(t.a);
                break;
            case air::TerminatorKind::Switch:
                for (std::uint32_t i = 0; i < t.c; ++i) {
                    remap(m_body.cases[t.b + i].target);
                }
                remap(t.d);
                break;
            case air::TerminatorKind::Call:
                remap(m_body.calls[t.a].next);
                break;
            case air::TerminatorKind::Assert:
                remap(t.b);
                break;
            default:
                break;
        }
        result.terminator = t;
        m_body.blocks.push_back(result);
        m_body.terminator_src.push_back(block.terminator_src);
    }
    out = std::move(m_body);
}

void BodyBuilder::prepareComptime() {
    m_ret = m_pool.void_type();
    (void)newLocal(m_ret, 0, air::LocalKind::Result, true, cir::VOID_REF);
    pushScope();
    const BlockId entry = newBlock();
    m_blocks[entry].reachable = true;
    enter(entry);
}

ConstResult BodyBuilder::finishConst(Val value, TypeId expected, cir::Ref src,
                                     bool force_run) {
    ConstResult result;
    if (value.kind == VK::Poison) {
        return result;
    }
    // An unsized array hint takes its length from the value.
    if (expected != 0 && tag(expected) == TypeTag::Slice &&
        value.kind == VK::Value && tag(value.type) == TypeTag::Array &&
        key(value.type).element == key(expected).element) {
        expected = value.type;
    }
    if (expected != 0 && tag(expected) != TypeTag::ComptimeInt &&
        tag(expected) != TypeTag::ComptimeFloat &&
        tag(expected) != TypeTag::Void) {
        value = coerce(value, expected, src);
        if (value.kind == VK::Poison) {
            return result;
        }
    }

    TypeId run_type = m_pool.void_type();
    bool need_run = force_run;
    switch (value.kind) {
        case VK::Void:
            result = ConstResult{true, m_pool.void_type(), 0};
            break;
        case VK::Int:
            result = ConstResult{true, m_pool.comptime_int_type(),
                                 cintValue(value.cint)};
            break;
        case VK::Float:
            result =
                ConstResult{true, m_pool.comptime_float_type(),
                            m_pool.intern_float(value.cfloat,
                                                m_pool.comptime_float_type())};
            break;
        case VK::Null:
            invalid(src, "cannot infer a type from 'null'");
            return {};
        case VK::Func: {
            support::ValueKey function;
            function.tag = ValueTag::Function;
            function.type = value.type;
            function.bits = value.index;
            result =
                ConstResult{true, value.type, m_pool.intern_value(function)};
            break;
        }
        case VK::Value:
            if (value.known != 0) {
                result = ConstResult{true, value.type, value.known};
            } else {
                run_type = value.type;
                need_run = true;
            }
            break;
        default:
            invalid(src, "expected a value");
            return {};
    }
    if (!need_run) {
        return result;
    }

    if (!live()) {
        invalid(src, "compile-time code does not finish");
        return {};
    }
    m_body.locals[0].type = run_type;
    if (value.kind == VK::Value && value.known == 0) {
        Rvalue use;
        use.kind = RvalueKind::Use;
        use.a = value.operand.bits;
        assign(localPlace(0), use, src);
    }
    killScopes(0, src);
    air::Terminator terminator;
    terminator.kind = air::TerminatorKind::Return;
    finish(terminator, src);
    if (m_poisoned) {
        return {};
    }
    air::Body body;
    assemble(body);
    const CtOutcome outcome = m_a.interpret(body, run_type, m_ctx.at(src));
    if (!outcome.ok) {
        m_a.reportCtError(outcome.error, m_ctx.at(src));
        return {};
    }
    if (value.kind == VK::Value && value.known == 0) {
        result = ConstResult{true, run_type, outcome.value};
    }
    return result;
}

ConstResult BodyBuilder::evalExpression(cir::Ref expr, TypeId expected) {
    prepareComptime();
    const std::size_t errors = m_a.errorCount();
    const Val value = eval(expr, expected);
    ConstResult result = finishConst(value, expected, expr, false);
    if (m_a.errorCount() != errors) {
        result.ok = false;
    }
    return result;
}

ConstResult BodyBuilder::evalComptimeInst(cir::Ref inst) {
    prepareComptime();
    const std::size_t errors = m_a.errorCount();
    const cir::InstData data = m_chunk.data[inst];
    if (data.a != cir::VOID_REF) {
        (void)eval(data.a);
    }
    const Val value = data.b != cir::VOID_REF ? eval(data.b) : Val{VK::Void};
    const bool has_statements =
        !m_blocks.empty() &&
        (m_blocks.size() > 1 || !m_blocks[0].statements.empty());
    ConstResult result = finishConst(value, 0, inst, has_statements);
    if (m_a.errorCount() != errors) {
        result.ok = false;
    }
    return result;
}

bool BodyBuilder::buildFunction(std::uint32_t decl_index) {
    DeclInfo& info = m_a.decls[decl_index];
    const std::size_t errors = m_a.errorCount();
    const cir::Ref fn = Analyzer::functionInst(m_chunk);
    if (fn == cir::VOID_REF || info.type == 0) {
        return false;
    }
    const cir::FunctionView view = cir::viewFunction(m_chunk, fn);
    const TypeKey& signature = key(info.type);
    m_ret = signature.return_type;

    (void)newLocal(m_ret, 0, air::LocalKind::Result, true, fn);
    const auto params = cir::viewFunctionParams(m_chunk, fn);
    for (std::size_t index = 0; index < params.size(); ++index) {
        const cir::Ref param = params[index];
        if (!valid(param) || index >= signature.params.size()) {
            continue;
        }
        const cir::Ref alloca = param + 1;
        const bool has_alloca =
            valid(alloca) && m_chunk.op[alloca] == Op::Alloca;
        const std::string name(str(m_chunk.data[param].a));
        const bool is_mutable =
            has_alloca &&
            (cir::viewAlloca(m_chunk, alloca).flags & cir::ALLOCA_MUTABLE) != 0;
        const LocalId local =
            newLocal(signature.params[index], m_pool.intern_symbol(name),
                     air::LocalKind::Arg, is_mutable, param);
        if (has_alloca) {
            AllocaInfo binding;
            binding.local = local;
            binding.type = signature.params[index];
            binding.is_mutable = is_mutable;
            binding.name = name;
            m_allocas[alloca] = binding;
        }
    }
    m_body.arg_count = static_cast<std::uint32_t>(params.size());

    pushScope();
    const BlockId entry = newBlock();
    m_blocks[entry].reachable = true;
    enter(entry);
    (void)eval(view.body);
    if (live()) {
        // The lowering always ends a body with `Ret`; this is a safety net.
        if (m_ret != m_pool.void_type()) {
            err(DiagID::err_missing_return, fn, m_a.name(m_ret));
            m_poisoned = true;
        }
        killScopes(0, fn);
        air::Terminator terminator;
        terminator.kind = air::TerminatorKind::Return;
        finish(terminator, fn);
    }
    const bool ok = !m_poisoned && m_a.errorCount() == errors;
    assemble(m_a.out.functions[info.air].body);
    return ok;
}

// -----------------------------------------------------------------------
// Analyzer entry points
// -----------------------------------------------------------------------
bool Analyzer::buildFunction(std::uint32_t decl) {
    const Ctx ctx = contextOf(decls[decl]);
    BodyBuilder builder(*this, ctx, BodyBuilder::Mode::Function, nullptr);
    return builder.buildFunction(decl);
}

ConstResult Analyzer::evalExpr(const Ctx& ctx, cir::Ref expr, TypeId expected,
                               BodyBuilder* parent) {
    if (comptime_depth >= options.comptime_nesting) {
        error(DiagID::err_comptime_eval, ctx.at(expr),
              "compile-time evaluation is nested too deeply");
        return {};
    }
    ++comptime_depth;
    BodyBuilder builder(*this, ctx, BodyBuilder::Mode::Comptime, parent);
    const ConstResult result = builder.evalExpression(expr, expected);
    --comptime_depth;
    return result;
}

ConstResult Analyzer::evalComptime(const Ctx& ctx, cir::Ref inst,
                                   BodyBuilder* parent) {
    if (comptime_depth >= options.comptime_nesting) {
        error(DiagID::err_comptime_eval, ctx.at(inst),
              "compile-time evaluation is nested too deeply");
        return {};
    }
    ++comptime_depth;
    BodyBuilder builder(*this, ctx, BodyBuilder::Mode::Comptime, parent);
    const ConstResult result = builder.evalComptimeInst(inst);
    --comptime_depth;
    return result;
}

}  // namespace cora::sema
