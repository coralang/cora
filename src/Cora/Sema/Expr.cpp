/**
 * @file Expr.cpp
 * @brief Implements expression analysis: literals, operators, places, calls,
 *        aggregates, and implicit conversions.
 */
#include "Body.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace cora::sema {

using air::BinaryOp;
using air::Rvalue;
using air::RvalueKind;
using cir::Op;
using diag::DiagID;

namespace {

/// @brief Maps a CIR binary opcode to its AIR operator.
[[nodiscard]] std::optional<BinaryOp> binaryOf(Op op) noexcept {
    switch (op) {
        case Op::Add:
            return BinaryOp::Add;
        case Op::Sub:
            return BinaryOp::Sub;
        case Op::Mul:
            return BinaryOp::Mul;
        case Op::Div:
            return BinaryOp::Div;
        case Op::Mod:
            return BinaryOp::Rem;
        case Op::And:
            return BinaryOp::And;
        case Op::Or:
            return BinaryOp::Or;
        case Op::Xor:
            return BinaryOp::Xor;
        case Op::Shl:
            return BinaryOp::Shl;
        case Op::Shr:
            return BinaryOp::Shr;
        case Op::Eq:
            return BinaryOp::Eq;
        case Op::Ne:
            return BinaryOp::Ne;
        case Op::Lt:
            return BinaryOp::Lt;
        case Op::Le:
            return BinaryOp::Le;
        case Op::Gt:
            return BinaryOp::Gt;
        case Op::Ge:
            return BinaryOp::Ge;
        default:
            return std::nullopt;
    }
}

[[nodiscard]] bool isComparison(BinaryOp op) noexcept {
    return op >= BinaryOp::Eq;
}

[[nodiscard]] double toDouble(const CInt& value) noexcept {
    const auto magnitude = static_cast<double>(value.magnitude);
    return value.negative ? -magnitude : magnitude;
}

constexpr std::size_t c_max_eval_depth = 300;

}  // namespace

// -----------------------------------------------------------------------
// Values
// -----------------------------------------------------------------------
ValueId BodyBuilder::cintValue(const CInt& value) {
    const TypeId type = m_pool.comptime_int_type();
    return value.negative && value.magnitude != 0
               ? m_pool.intern_int(value.asSigned(), type)
               : m_pool.intern_uint(value.magnitude, type);
}

std::optional<CInt> BodyBuilder::cintOf(ValueId value) const {
    const support::ValueKey& stored = m_pool.value(value).key;
    if (stored.tag == ValueTag::Int) {
        return CInt::fromSigned(static_cast<std::int64_t>(stored.bits));
    }
    if (stored.tag == ValueTag::UInt) {
        return CInt::fromUnsigned(stored.bits);
    }
    return std::nullopt;
}

ValueId BodyBuilder::intValue(TypeId type, std::uint64_t bits) {
    const std::optional<IntType> int_type = m_a.intType(type);
    return int_type && int_type->is_signed
               ? m_pool.intern_int(static_cast<std::int64_t>(bits), type)
               : m_pool.intern_uint(bits, type);
}

std::uint64_t BodyBuilder::bitsOf(ValueId value) const {
    return m_pool.value(value).key.bits;
}

double BodyBuilder::floatOf(ValueId value) const {
    const std::uint64_t bits = bitsOf(value);
    double result = 0.0;
    std::memcpy(&result, &bits, sizeof(result));
    return result;
}

Val BodyBuilder::intVal(const CInt& value) {
    Val result;
    result.kind = VK::Int;
    result.type = m_pool.comptime_int_type();
    result.cint = value;
    return result;
}

Val BodyBuilder::floatVal(double value) {
    Val result;
    result.kind = VK::Float;
    result.type = m_pool.comptime_float_type();
    result.cfloat = value;
    return result;
}

Val BodyBuilder::boolVal(bool value) {
    return constVal(m_pool.bool_type(), m_pool.intern_bool(value));
}

Val BodyBuilder::fromConst(const ConstResult& result) {
    if (!result.ok) {
        return bad();
    }
    const TypeTag type_tag = tag(result.type);
    if (type_tag == TypeTag::ComptimeInt) {
        const std::optional<CInt> value = cintOf(result.value);
        return value ? intVal(*value) : bad();
    }
    if (type_tag == TypeTag::ComptimeFloat) {
        return floatVal(floatOf(result.value));
    }
    if (type_tag == TypeTag::Void) {
        return Val{VK::Void};
    }
    return constVal(result.type, result.value);
}

Val BodyBuilder::importVal(const Val& value) {
    if (value.kind == VK::Value && value.known != 0) {
        return constVal(value.type, value.known);
    }
    return value;
}

bool BodyBuilder::widens(TypeId from, TypeId to) const {
    const TypeKey& source = key(from);
    const TypeKey& target = key(to);
    if (source.tag == TypeTag::Float && target.tag == TypeTag::Float) {
        return target.bit_width > source.bit_width;
    }
    const bool source_int =
        source.tag == TypeTag::Int || source.tag == TypeTag::UInt;
    const bool target_int =
        target.tag == TypeTag::Int || target.tag == TypeTag::UInt;
    if (!source_int || !target_int) {
        return false;
    }
    const bool source_size = source.name != support::INVALID_STRING_ID;
    const bool target_size = target.name != support::INVALID_STRING_ID;
    if (target_size) {
        if (source_size) {
            return false;
        }
        // `usize` takes every smaller unsigned type; `isize` takes the
        // smaller signed types and the unsigned ones that fit.
        return target.tag == TypeTag::UInt
                   ? source.tag == TypeTag::UInt && source.bit_width <= 32
                   : (source.tag == TypeTag::Int && source.bit_width <= 32) ||
                         (source.tag == TypeTag::UInt &&
                          source.bit_width <= 16);
    }
    if (source_size) {
        return false;
    }
    if (source.tag == target.tag) {
        return target.bit_width > source.bit_width;
    }
    return source.tag == TypeTag::UInt && target.tag == TypeTag::Int &&
           target.bit_width > source.bit_width;
}

Val BodyBuilder::cast(const Val& value, TypeId target, cir::Ref src) {
    Rvalue rvalue;
    rvalue.kind = RvalueKind::Cast;
    rvalue.a = value.operand.bits;
    rvalue.b = target;
    return emitRvalue(target, rvalue, src);
}

Val BodyBuilder::convert(const Val& value, TypeId target, cir::Ref src,
                         bool reborrow) {
    const TypeKey& from = key(value.type);
    const TypeKey& to = key(target);

    if (widens(value.type, target)) {
        if (value.known != 0) {
            if (to.tag == TypeTag::Float) {
                return constVal(
                    target, m_pool.intern_float(floatOf(value.known), target));
            }
            return constVal(target, intValue(target, bitsOf(value.known)));
        }
        return cast(value, target, src);
    }

    const bool from_ref = from.tag == TypeTag::Reference;
    const bool from_ptr = from.tag == TypeTag::Pointer;
    const bool to_ref = to.tag == TypeTag::Reference;
    const bool to_ptr = to.tag == TypeTag::Pointer;
    if ((from_ref || from_ptr) && (to_ref || to_ptr) &&
        !(to.is_mutable && !from.is_mutable) && !(to_ref && !from_ref)) {
        if (from.element == to.element) {
            if (from_ref && to_ref && !to.is_mutable && from.is_mutable) {
                // `&mut T` to `&T` borrows again, leaving the original usable.
                const PlaceId place = operandPlace(value, src);
                const PlaceId target_place =
                    project(place, air::Projection{air::ProjectionKind::Deref,
                                                   0, from.element});
                Rvalue borrow;
                borrow.kind = RvalueKind::Ref;
                borrow.op = static_cast<std::uint8_t>(air::BorrowKind::Shared);
                borrow.a = target_place;
                return emitRvalue(target, borrow, src);
            }
            return cast(value, target, src);
        }
        if (from_ref && to_ref && tag(from.element) == TypeTag::Array &&
            tag(to.element) == TypeTag::Slice &&
            key(from.element).element == key(to.element).element) {
            return cast(value, target, src);
        }
    }
    if (from.tag == TypeTag::String && to_ptr && !to.is_mutable &&
        tag(to.element) == TypeTag::UInt && key(to.element).bit_width == 8) {
        return cast(value, target, src);
    }
    (void)reborrow;
    mismatch(src, target, value.type);
    return bad();
}

Val BodyBuilder::coerce(Val value, TypeId target, cir::Ref src, bool reborrow) {
    if (target == 0 || value.kind == VK::Poison) {
        return value;
    }
    if (target == m_pool.error_type()) {
        return bad();
    }
    const TypeKey& to = key(target);
    switch (value.kind) {
        case VK::Void:
            mismatch(src, target, m_pool.void_type());
            return bad();
        case VK::Int: {
            if (const std::optional<IntType> int_type = m_a.intType(target)) {
                if (!intFits(*int_type, value.cint)) {
                    err(DiagID::err_out_of_range, src, value.cint.str(),
                        m_a.name(target));
                    return bad();
                }
                return constVal(
                    target, intValue(target, intEncode(*int_type, value.cint)));
            }
            if (to.tag == TypeTag::Float) {
                return constVal(
                    target, m_pool.intern_float(
                                floatRound(to.bit_width, toDouble(value.cint)),
                                target));
            }
            if (to.tag == TypeTag::ComptimeInt) {
                return value;
            }
            if (to.tag == TypeTag::ComptimeFloat) {
                return floatVal(toDouble(value.cint));
            }
            mismatch(src, target, value.type);
            return bad();
        }
        case VK::Float: {
            if (to.tag == TypeTag::Float) {
                const double rounded = floatRound(to.bit_width, value.cfloat);
                if (std::isfinite(value.cfloat) && !std::isfinite(rounded)) {
                    err(DiagID::err_out_of_range, src, "float constant",
                        m_a.name(target));
                    return bad();
                }
                return constVal(target, m_pool.intern_float(rounded, target));
            }
            if (to.tag == TypeTag::ComptimeFloat) {
                return value;
            }
            mismatch(src, target, value.type);
            return bad();
        }
        case VK::Null:
            if (to.tag == TypeTag::Pointer) {
                return constVal(target, m_pool.intern_null(target));
            }
            mismatch(src, target, m_pool.null_type());
            return bad();
        case VK::Func:
            if (value.type == target) {
                support::ValueKey function;
                function.tag = ValueTag::Function;
                function.type = value.type;
                function.bits = value.index;
                return constVal(target, m_pool.intern_value(function));
            }
            mismatch(src, target, value.type);
            return bad();
        case VK::Value:
            break;
        default:
            invalid(src, "expected a value");
            return bad();
    }

    if (value.type == target) {
        if (reborrow && to.tag == TypeTag::Reference && to.is_mutable &&
            value.operand.kind() == air::OperandKind::Move) {
            // Passing a `&mut` on keeps the original usable afterwards.
            const PlaceId place = value.operand.id();
            const PlaceId inner = project(
                place,
                air::Projection{air::ProjectionKind::Deref, 0, to.element});
            Rvalue borrow;
            borrow.kind = RvalueKind::Ref;
            borrow.op = static_cast<std::uint8_t>(air::BorrowKind::Mut);
            borrow.a = inner;
            return emitRvalue(target, borrow, src);
        }
        return value;
    }
    return convert(value, target, src, reborrow);
}

Val BodyBuilder::defaulted(Val value, cir::Ref src) {
    if (value.kind == VK::Int) {
        return coerce(value, m_pool.int_type(32, true), src);
    }
    if (value.kind == VK::Float) {
        return coerce(value, m_pool.float_type(64), src);
    }
    if (value.kind == VK::Null) {
        invalid(src, "cannot infer a type from 'null'; write the type");
        return bad();
    }
    return value;
}

std::optional<Operand> BodyBuilder::usizeIndex(const Val& value, cir::Ref src,
                                               bool& known, std::uint64_t& at) {
    const TypeId usize = m_pool.size_type(false);
    known = false;
    at = 0;
    if (value.kind == VK::Int) {
        if (value.cint.negative && !value.cint.isZero()) {
            err(DiagID::err_out_of_range, src, value.cint.str(), "usize");
            return std::nullopt;
        }
        known = true;
        at = value.cint.magnitude;
        return constOperand(usize, m_pool.intern_uint(at, usize));
    }
    if (value.kind != VK::Value || !m_a.intType(value.type)) {
        if (value.kind != VK::Poison) {
            invalid(src, "an index must be an integer");
        }
        return std::nullopt;
    }
    const std::optional<IntType> int_type = m_a.intType(value.type);
    if (value.known != 0) {
        const CInt number = intDecode(*int_type, bitsOf(value.known));
        if (number.negative && !number.isZero()) {
            err(DiagID::err_out_of_range, src, number.str(), "usize");
            return std::nullopt;
        }
        known = true;
        at = number.magnitude;
        return constOperand(usize, m_pool.intern_uint(at, usize));
    }
    if (value.type == usize) {
        return value.operand;
    }
    return cast(value, usize, src).operand;
}

// -----------------------------------------------------------------------
// Places
// -----------------------------------------------------------------------
std::string BodyBuilder::describe(cir::Ref ref) const {
    if (!valid(ref)) {
        return "the value";
    }
    const cir::InstData data = m_chunk.data[ref];
    switch (m_chunk.op[ref]) {
        case Op::Alloca:
            return "'" + std::string(str(cir::viewAlloca(m_chunk, ref).name)) +
                   "'";
        case Op::Load:
            return valid(data.a) && m_chunk.op[data.a] == Op::Alloca
                       ? describe(data.a)
                       : "the dereferenced value";
        case Op::FieldAccess:
            return describe(data.a) + "." + std::string(str(data.b));
        case Op::DeclRef:
            return "'" + std::string(str(data.a)) + "'";
        default:
            return "the value";
    }
}

bool BodyBuilder::requireMutable(const PlaceVal& place, cir::Ref src,
                                 const std::string& action) {
    if (place.is_mutable) {
        return true;
    }
    err(DiagID::err_not_mutable, src, action, place.desc);
    m_poisoned = true;
    return false;
}

PlaceVal BodyBuilder::derefPlace(const PlaceVal& place, cir::Ref src) {
    PlaceVal result;
    const TypeKey& pointer = key(place.type);
    if (pointer.tag != TypeTag::Pointer && pointer.tag != TypeTag::Reference) {
        invalid(src, "cannot dereference a value of type '" +
                         m_a.name(place.type) + "'");
        m_poisoned = true;
        return result;
    }
    if (tag(pointer.element) == TypeTag::Void) {
        invalid(src, "cannot dereference '" + m_a.name(place.type) + "'");
        m_poisoned = true;
        return result;
    }
    result.ok = true;
    result.type = pointer.element;
    result.is_mutable = pointer.is_mutable;
    result.desc = "*" + place.desc;
    result.id = project(place.id, air::Projection{air::ProjectionKind::Deref, 0,
                                                  pointer.element});
    return result;
}

PlaceVal BodyBuilder::autoDeref(PlaceVal place, cir::Ref src) {
    for (int depth = 0; place.ok && depth < 8; ++depth) {
        const TypeTag type_tag = tag(place.type);
        if (type_tag != TypeTag::Pointer && type_tag != TypeTag::Reference) {
            break;
        }
        place = derefPlace(place, src);
    }
    return place;
}

PlaceVal BodyBuilder::placeFromValue(const Val& value, cir::Ref src,
                                     bool borrowed) {
    const Val concrete = defaulted(value, src);
    if (concrete.kind != VK::Value) {
        if (concrete.kind != VK::Poison) {
            invalid(src, "expected a value");
        }
        m_poisoned = true;
        return PlaceVal{};
    }
    const LocalId local =
        borrowed ? borrowedTemp(concrete.type, src) : temp(concrete.type, src);
    Rvalue use;
    use.kind = RvalueKind::Use;
    use.a = concrete.operand.bits;
    const PlaceId place = localPlace(local);
    assign(place, use, src);
    PlaceVal result;
    result.ok = true;
    result.id = place;
    result.type = concrete.type;
    result.is_mutable = true;
    result.desc = "the value";
    return result;
}

PlaceVal BodyBuilder::placeOrTemp(cir::Ref ref, bool borrowed) {
    PlaceVal place;
    if (placeOf(ref, place)) {
        return place;
    }
    return placeFromValue(eval(ref), ref, borrowed);
}

PlaceVal BodyBuilder::fieldPlace(const PlaceVal& base, std::string_view name,
                                 cir::Ref src) {
    PlaceVal result;
    if (tag(base.type) != TypeTag::Struct) {
        invalid(src, "type '" + m_a.name(base.type) + "' has no fields");
        m_poisoned = true;
        return result;
    }
    const auto& fields = m_pool.fields(base.type);
    for (std::size_t index = 0; index < fields.size(); ++index) {
        if (m_pool.string(fields[index].name) == name) {
            result.ok = true;
            result.type = fields[index].type;
            result.is_mutable = base.is_mutable;
            result.desc = base.desc + "." + std::string(name);
            result.id = project(
                base.id, air::Projection{air::ProjectionKind::Field,
                                         static_cast<std::uint32_t>(index),
                                         fields[index].type});
            return result;
        }
    }
    err(DiagID::err_no_such_member, src, std::string(name));
    m_poisoned = true;
    return result;
}

Operand BodyBuilder::lenOf(const PlaceVal& place, cir::Ref src) {
    const TypeId usize = m_pool.size_type(false);
    if (tag(place.type) == TypeTag::Array) {
        return constOperand(usize,
                            m_pool.intern_uint(key(place.type).length, usize));
    }
    Rvalue length;
    length.kind = RvalueKind::Len;
    length.a = place.id;
    return emitRvalue(usize, length, src).operand;
}

PlaceVal BodyBuilder::indexPlace(const PlaceVal& base_place, cir::Ref index_ref,
                                 cir::Ref src) {
    PlaceVal result;
    const TypeId usize = m_pool.size_type(false);
    const PlaceVal base = autoDeref(base_place, src);
    if (!base.ok) {
        (void)eval(index_ref, usize);
        return result;
    }
    const TypeTag base_tag = tag(base.type);
    if (base_tag != TypeTag::Array && base_tag != TypeTag::Slice) {
        invalid(src, "cannot index into a value of type '" +
                         m_a.name(base.type) + "'");
        m_poisoned = true;
        (void)eval(index_ref, usize);
        return result;
    }
    const Val index = eval(index_ref, usize);
    if (index.kind == VK::Poison) {
        return result;
    }
    bool known = false;
    std::uint64_t at = 0;
    const std::optional<Operand> operand =
        usizeIndex(index, index_ref, known, at);
    if (!operand) {
        m_poisoned = true;
        return result;
    }
    const LocalId slot = temp(usize, index_ref);
    Rvalue use;
    use.kind = RvalueKind::Use;
    use.a = operand->bits;
    assign(localPlace(slot), use, index_ref);

    if (base_tag == TypeTag::Array && known) {
        if (at >= key(base.type).length) {
            invalid(index_ref, "index " + std::to_string(at) +
                                   " is out of range for '" +
                                   m_a.name(base.type) + "'");
            m_poisoned = true;
            return result;
        }
    } else {
        const Operand length = lenOf(base, src);
        Rvalue inside;
        inside.kind = RvalueKind::Binary;
        inside.op = static_cast<std::uint8_t>(BinaryOp::Lt);
        inside.a = Operand::make(air::OperandKind::Copy, localPlace(slot)).bits;
        inside.b = length.bits;
        const Val condition = emitRvalue(m_pool.bool_type(), inside, src);
        assertThat(condition.operand, air::AssertKind::Bounds, src);
    }
    const TypeId element = key(base.type).element;
    result.ok = true;
    result.type = element;
    result.is_mutable = base.is_mutable;
    result.desc = base.desc + "[..]";
    result.id = project(
        base.id, air::Projection{air::ProjectionKind::Index, slot, element});
    return result;
}

PlaceVal BodyBuilder::globalPlace(std::uint32_t decl, cir::Ref src) {
    PlaceVal result;
    const DeclInfo& global = m_a.decls[decl];
    const TypeId pointer = m_pool.pointer(global.type, true);
    support::ValueKey address;
    address.tag = ValueTag::Global;
    address.type = pointer;
    address.bits = global.air;
    const LocalId local = temp(pointer, src);
    Rvalue use;
    use.kind = RvalueKind::Use;
    use.a = constOperand(pointer, m_pool.intern_value(address)).bits;
    assign(localPlace(local), use, src);
    result.ok = true;
    result.type = global.type;
    result.is_mutable = true;
    result.desc = "'" + global.key + "'";
    result.id =
        project(localPlace(local),
                air::Projection{air::ProjectionKind::Deref, 0, global.type});
    return result;
}

Val BodyBuilder::loadPlace(const PlaceVal& place) {
    if (!place.ok) {
        return bad();
    }
    return valueOf(place.type, placeOperand(place.id));
}

bool BodyBuilder::placeOf(cir::Ref ref, PlaceVal& out) {
    if (!valid(ref)) {
        return false;
    }
    if (const auto found = m_places.find(ref); found != m_places.end()) {
        out = found->second;
        return true;
    }
    const Op op = m_chunk.op[ref];
    const cir::InstData data = m_chunk.data[ref];
    PlaceVal result;

    const auto local_place = [&](cir::Ref alloca) -> bool {
        AllocaInfo* info = findAlloca(alloca);
        if (info == nullptr || m_allocas.find(alloca) == m_allocas.end() ||
            info->local == air::c_no_id) {
            return false;
        }
        result.ok = !info->poisoned;
        result.id = localPlace(info->local);
        result.type = info->type;
        result.is_mutable = info->is_mutable;
        result.desc = "'" + info->name + "'";
        return true;
    };

    switch (op) {
        case Op::Alloca:
            if (!local_place(ref)) {
                return false;
            }
            break;
        case Op::Load:
            if (!valid(data.a)) {
                return false;
            }
            if (m_chunk.op[data.a] == Op::Alloca) {
                if (!local_place(data.a)) {
                    return false;
                }
            } else {
                const PlaceVal inner = placeOrTemp(data.a, true);
                result = inner.ok ? derefPlace(inner, ref) : PlaceVal{};
            }
            break;
        case Op::FieldAccess: {
            if (tryStatic(ref)) {
                return false;
            }
            const std::string_view name = str(data.b);
            PlaceVal base = placeOrTemp(data.a, true);
            if (!base.ok) {
                break;
            }
            base = autoDeref(base, ref);
            if (!base.ok) {
                break;
            }
            const TypeTag base_tag = tag(base.type);
            if (name == "len" &&
                (base_tag == TypeTag::Array || base_tag == TypeTag::Slice ||
                 base_tag == TypeTag::String)) {
                return false;
            }
            result = fieldPlace(base, name, ref);
            break;
        }
        case Op::Index: {
            const PlaceVal base = placeOrTemp(data.a, true);
            result = base.ok ? indexPlace(base, data.b, ref) : PlaceVal{};
            if (!base.ok) {
                (void)eval(data.b, m_pool.size_type(false));
            }
            break;
        }
        case Op::DeclRef: {
            const std::optional<Val> entity = tryStatic(ref);
            if (!entity || entity->kind != VK::Global ||
                !m_a.decls[entity->index].is_mutable) {
                return false;
            }
            if (m_mode == Mode::Comptime) {
                err(DiagID::err_not_comptime, ref,
                    "'" + m_a.decls[entity->index].key + "'");
                m_poisoned = true;
                break;
            }
            result = globalPlace(entity->index, ref);
            break;
        }
        default:
            return false;
    }
    if (!result.ok) {
        m_poisoned = true;
    }
    m_places[ref] = result;
    m_places_log.push_back(ref);
    out = result;
    return true;
}

// -----------------------------------------------------------------------
// Names
// -----------------------------------------------------------------------
Val BodyBuilder::entityVal(const Entity& entity, std::string_view name,
                           cir::Ref ref) {
    switch (entity.kind) {
        case Entity::Kind::None:
            err(DiagID::err_undeclared_identifier, ref, std::string(name));
            return bad();
        case Entity::Kind::Builtin:
            return Val{VK::Builtin};
        case Entity::Kind::Module: {
            Val result;
            result.kind = VK::Module;
            result.index = entity.module;
            return result;
        }
        case Entity::Kind::Decl:
            break;
    }
    if (entity.is_private) {
        invalid(ref, "'" + std::string(name) + "' is not public");
        return bad();
    }
    if (!m_a.resolve(entity.decl, m_ctx.at(ref))) {
        return bad();
    }
    const DeclInfo& info = m_a.decls[entity.decl];
    Val result;
    result.type = info.type;
    switch (m_a.modules[info.module].cir->decls[info.index].kind) {
        case cir::DeclKind::Function:
            result.kind = VK::Func;
            result.index = info.air;
            return result;
        case cir::DeclKind::Type:
            result.kind = VK::Type;
            return result;
        case cir::DeclKind::Global:
            result.kind = VK::Global;
            result.index = entity.decl;
            return result;
        default:
            invalid(ref, "'" + std::string(name) + "' cannot be used here");
            return bad();
    }
}

std::optional<Val> BodyBuilder::tryStatic(cir::Ref ref) {
    if (!valid(ref)) {
        return std::nullopt;
    }
    const Op op = m_chunk.op[ref];
    const cir::InstData data = m_chunk.data[ref];
    if (op == Op::DeclRef) {
        const std::string_view name = str(data.a);
        return entityVal(m_a.lookup(m_ctx.module, name), name, ref);
    }
    if (op != Op::FieldAccess || !valid(data.a) ||
        (m_chunk.op[data.a] != Op::DeclRef &&
         m_chunk.op[data.a] != Op::FieldAccess)) {
        return std::nullopt;
    }
    const std::optional<Val> base = tryStatic(data.a);
    if (!base) {
        return std::nullopt;
    }
    const std::string_view member = str(data.b);
    if (base->kind == VK::Poison) {
        return bad();
    }
    if (base->kind == VK::Module) {
        return entityVal(m_a.lookupIn(m_ctx.module, base->index, member),
                         member, ref);
    }
    if (base->kind == VK::Type) {
        const Entity entity = m_a.lookupMember(base->type, member);
        if (entity.kind == Entity::Kind::None) {
            err(DiagID::err_no_such_member, ref, std::string(member));
            return bad();
        }
        return entityVal(entity, member, ref);
    }
    return std::nullopt;
}

Val BodyBuilder::readGlobal(std::uint32_t decl, cir::Ref ref) {
    if (!m_a.resolve(decl, m_ctx.at(ref))) {
        return bad();
    }
    const DeclInfo& global = m_a.decls[decl];
    if (global.is_mutable) {
        if (m_mode == Mode::Comptime) {
            err(DiagID::err_not_comptime, ref, "'" + global.key + "'");
            return bad();
        }
        return loadPlace(globalPlace(decl, ref));
    }
    return fromConst(ConstResult{true, global.type, global.value});
}

Val BodyBuilder::staticVal(const Val& value, cir::Ref ref) {
    if (value.kind == VK::Global) {
        return readGlobal(value.index, ref);
    }
    return value;
}

// -----------------------------------------------------------------------
// Dispatch
// -----------------------------------------------------------------------
Val BodyBuilder::eval(cir::Ref ref, TypeId expected) {
    switch (ref) {
        case cir::VOID_REF:
            return Val{VK::Void};
        case cir::TRUE_REF:
            return boolVal(true);
        case cir::FALSE_REF:
            return boolVal(false);
        case cir::ZERO_REF:
            return intVal(CInt{});
        case cir::ONE_REF:
            return intVal(CInt::fromUnsigned(1));
        default:
            break;
    }
    if (!valid(ref)) {
        invalid(ref, "malformed code");
        return bad();
    }
    if (const auto found = m_memo.find(ref); found != m_memo.end()) {
        return found->second;
    }
    if (m_active[ref] != 0) {
        invalid(ref, "malformed code: an instruction uses itself");
        return bad();
    }
    if (m_depth >= c_max_eval_depth) {
        invalid(ref, "expression nests too deeply");
        return bad();
    }
    m_active[ref] = 1;
    ++m_depth;
    const Val value = evalInst(ref, expected);
    --m_depth;
    m_active[ref] = 0;
    m_memo[ref] = value;
    m_memo_log.push_back(ref);
    return value;
}

Val BodyBuilder::evalInst(cir::Ref ref, TypeId expected) {
    const Op op = m_chunk.op[ref];
    const cir::InstData data = m_chunk.data[ref];
    switch (op) {
        case Op::IntLiteral:
        case Op::FloatLiteral:
        case Op::StringLiteral:
        case Op::BoolLiteral:
        case Op::NullLiteral:
        case Op::CharLiteral:
            return evalLiteral(ref);
        case Op::Typed:
            return evalTyped(ref);
        case Op::Load:
            return evalLoad(ref);
        case Op::Store:
            return evalStore(ref);
        case Op::Add:
        case Op::Sub:
        case Op::Mul:
        case Op::Div:
        case Op::Mod:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Shl:
        case Op::Shr:
        case Op::Eq:
        case Op::Ne:
        case Op::Lt:
        case Op::Le:
        case Op::Gt:
        case Op::Ge:
            return evalBinary(ref);
        case Op::Not:
        case Op::Neg:
        case Op::BitNot:
            return evalUnary(ref);
        case Op::BoolAnd:
        case Op::BoolOr:
            return evalShortCircuit(ref);
        case Op::Block:
            evalBlock(ref);
            return Val{VK::Void};
        case Op::Loop:
            return evalLoop(ref);
        case Op::CondBr:
            return evalCondBr(ref);
        case Op::ForIn:
            return evalForIn(ref);
        case Op::Ret:
            return evalRet(ref);
        case Op::Break:
            return evalJump(ref, true);
        case Op::Continue:
            return evalJump(ref, false);
        case Op::RunDefer:
            return evalDefer(ref);
        case Op::Call:
            return evalCall(ref);
        case Op::AddrOf:
        case Op::AddrOfMut:
            return evalAddr(ref, expected);
        case Op::FieldAccess:
            return evalFieldAccess(ref);
        case Op::Index:
            return evalIndex(ref);
        case Op::Slice:
            return evalSlice(ref, expected);
        case Op::StructInit:
            return evalStructInit(ref, expected);
        case Op::TupleInit:
            return evalArrayInit(ref, expected);
        case Op::IncDec:
            return evalIncDec(ref);
        case Op::Comptime:
            return evalComptime(ref);
        case Op::DeclRef: {
            const std::optional<Val> entity = tryStatic(ref);
            return entity ? staticVal(*entity, ref) : bad();
        }
        case Op::TypeName:
        case Op::PtrType:
        case Op::ConstPtrType:
        case Op::RefType:
        case Op::RefMutType:
        case Op::ArrayType:
        case Op::FnType: {
            Val result;
            result.type = m_a.resolveType(m_ctx, ref, false);
            result.kind =
                result.type == m_pool.error_type() ? VK::Poison : VK::Type;
            if (result.kind == VK::Poison) {
                m_poisoned = true;
            }
            return result;
        }
        case Op::Unsupported:
            unsupported(ref, Analyzer::text(m_chunk, data.a, data.b));
            return bad();
        case Op::Alloca:
            invalid(ref, "a declaration is not allowed here");
            return bad();
        default:
            invalid(ref, "malformed code");
            return bad();
    }
}

// -----------------------------------------------------------------------
// Literals and simple operators
// -----------------------------------------------------------------------
Val BodyBuilder::evalLiteral(cir::Ref ref) {
    const cir::InstData data = m_chunk.data[ref];
    switch (m_chunk.op[ref]) {
        case Op::IntLiteral:
            return intVal(CInt::fromUnsigned(
                static_cast<std::uint64_t>(data.a) |
                (static_cast<std::uint64_t>(data.b) << 32U)));
        case Op::FloatLiteral: {
            std::string digits(Analyzer::text(m_chunk, data.a, data.b));
            std::erase(digits, '_');
            const double number = std::strtod(digits.c_str(), nullptr);
            if (!std::isfinite(number)) {
                err(DiagID::err_out_of_range, ref, digits, "f64");
                return bad();
            }
            return floatVal(number);
        }
        case Op::StringLiteral: {
            const TypeId type = m_pool.string_type();
            return constVal(type,
                            m_pool.intern_string_value(
                                Analyzer::text(m_chunk, data.a, data.b), type));
        }
        case Op::BoolLiteral:
            return boolVal(data.a == cir::TRUE_REF);
        case Op::NullLiteral: {
            Val result;
            result.kind = VK::Null;
            result.type = m_pool.null_type();
            return result;
        }
        default:  // CharLiteral
            return constVal(m_pool.char_type(),
                            m_pool.intern_char(static_cast<char32_t>(data.a),
                                               m_pool.char_type()));
    }
}

Val BodyBuilder::evalTyped(cir::Ref ref) {
    const cir::InstData data = m_chunk.data[ref];
    const TypeId type = m_a.resolveType(m_ctx, data.b, false);
    if (type == m_pool.error_type()) {
        m_poisoned = true;
        return bad();
    }
    const TypeTag type_tag = tag(type);
    if (type_tag != TypeTag::Int && type_tag != TypeTag::UInt &&
        type_tag != TypeTag::Float) {
        invalid(ref, "'" + m_a.name(type) + "' is not a valid literal suffix");
        return bad();
    }
    Val value;
    if (valid(data.a) && m_chunk.op[data.a] == Op::CharLiteral &&
        type_tag != TypeTag::Float) {
        value = intVal(CInt::fromUnsigned(m_chunk.data[data.a].a));
    } else {
        value = eval(data.a, type);
    }
    if (value.kind != VK::Int && value.kind != VK::Float) {
        if (value.kind != VK::Poison) {
            invalid(ref, "a suffix applies only to number literals");
        }
        return bad();
    }
    return coerce(value, type, ref);
}

Val BodyBuilder::evalLoad(cir::Ref ref) {
    const cir::Ref target = m_chunk.data[ref].a;
    if (!valid(target)) {
        return bad();
    }
    if (m_chunk.op[target] == Op::Alloca) {
        AllocaInfo* info = findAlloca(target);
        if (info == nullptr) {
            invalid(ref, "variable used before its declaration");
            return bad();
        }
        if (info->poisoned) {
            return bad();
        }
        if (m_allocas.find(target) == m_allocas.end()) {
            if (info->has_value) {
                return importVal(info->value);
            }
            err(DiagID::err_not_comptime, ref, "'" + info->name + "'");
            return bad();
        }
        if (info->has_value) {
            return info->value;
        }
        PlaceVal place;
        place.ok = true;
        place.id = localPlace(info->local);
        place.type = info->type;
        return loadPlace(place);
    }
    PlaceVal place;
    if (!placeOf(ref, place) || !place.ok) {
        return bad();
    }
    return loadPlace(place);
}

Val BodyBuilder::evalUnary(cir::Ref ref) {
    const Op op = m_chunk.op[ref];
    Val value = eval(m_chunk.data[ref].a);
    if (value.kind == VK::Poison) {
        return value;
    }
    const air::UnaryOp unary = op == Op::Neg   ? air::UnaryOp::Neg
                               : op == Op::Not ? air::UnaryOp::Not
                                               : air::UnaryOp::BitNot;
    const auto reject = [&]() {
        const TypeId found = value.kind == VK::Value || value.kind == VK::Int ||
                                     value.kind == VK::Float
                                 ? value.type
                                 : m_pool.void_type();
        invalid(ref, std::string("the operator '") +
                         (op == Op::Neg ? "-" : (op == Op::Not ? "!" : "~")) +
                         "' cannot be applied to '" + m_a.name(found) + "'");
        return bad();
    };

    if (value.kind == VK::Int && unary != air::UnaryOp::Not) {
        CInt result;
        if (cintUnary(unary, value.cint, result) != ArithStatus::Ok) {
            err(DiagID::err_out_of_range, ref, "constant", "integer");
            return bad();
        }
        return intVal(result);
    }
    if (value.kind == VK::Float && unary == air::UnaryOp::Neg) {
        return floatVal(-value.cfloat);
    }
    if (value.kind != VK::Value) {
        return reject();
    }
    const TypeKey& type = key(value.type);
    const bool is_signed = type.tag == TypeTag::Int;
    const bool is_int = is_signed || type.tag == TypeTag::UInt;
    const bool allowed =
        unary == air::UnaryOp::Neg
            ? (is_signed || type.tag == TypeTag::Float)
            : (unary == air::UnaryOp::Not ? type.tag == TypeTag::Bool : is_int);
    if (!allowed) {
        return reject();
    }
    if (value.known != 0) {
        if (type.tag == TypeTag::Bool) {
            return boolVal(bitsOf(value.known) == 0);
        }
        if (type.tag == TypeTag::Float) {
            return constVal(value.type, m_pool.intern_float(
                                            -floatOf(value.known), value.type));
        }
        std::uint64_t bits = 0;
        const IntType int_type{type.bit_width, is_signed};
        if (intUnary(unary, int_type, bitsOf(value.known), bits) !=
            ArithStatus::Ok) {
            err(DiagID::err_comptime_eval, ref, "arithmetic overflow");
            return bad();
        }
        return constVal(value.type, intValue(value.type, bits));
    }
    Rvalue rvalue;
    rvalue.kind = RvalueKind::Unary;
    rvalue.op = static_cast<std::uint8_t>(unary);
    rvalue.a = value.operand.bits;
    return emitRvalue(value.type, rvalue, ref);
}

std::optional<Val> BodyBuilder::fold(BinaryOp op, const Val& lhs,
                                     const Val& rhs, cir::Ref ref) {
    if (lhs.known == 0 || rhs.known == 0) {
        return std::nullopt;
    }
    const TypeKey& type = key(lhs.type);
    const std::uint64_t a = bitsOf(lhs.known);
    const std::uint64_t b = bitsOf(rhs.known);
    switch (type.tag) {
        case TypeTag::Int:
        case TypeTag::UInt: {
            const IntType int_type{type.bit_width, type.tag == TypeTag::Int};
            if (isComparison(op)) {
                return boolVal(intCompare(op, int_type, a, b));
            }
            std::uint64_t bits = 0;
            switch (intBinary(op, int_type, a, b, bits)) {
                case ArithStatus::Ok:
                    return constVal(lhs.type, intValue(lhs.type, bits));
                case ArithStatus::DivZero:
                    err(DiagID::err_comptime_eval, ref, "division by zero");
                    return bad();
                default:
                    err(DiagID::err_comptime_eval, ref,
                        "arithmetic overflow in a constant expression");
                    return bad();
            }
        }
        case TypeTag::Float: {
            const double x = floatOf(lhs.known);
            const double y = floatOf(rhs.known);
            if (isComparison(op)) {
                return boolVal(floatCompare(op, x, y));
            }
            double result = 0.0;
            if (floatBinary(op, type.bit_width, x, y, result) !=
                ArithStatus::Ok) {
                return std::nullopt;
            }
            return constVal(lhs.type, m_pool.intern_float(result, lhs.type));
        }
        case TypeTag::Bool:
            switch (op) {
                case BinaryOp::Eq:
                    return boolVal(a == b);
                case BinaryOp::Ne:
                    return boolVal(a != b);
                case BinaryOp::And:
                    return boolVal((a & b) != 0);
                case BinaryOp::Or:
                    return boolVal((a | b) != 0);
                case BinaryOp::Xor:
                    return boolVal((a ^ b) != 0);
                default:
                    return std::nullopt;
            }
        case TypeTag::Char:
            if (isComparison(op)) {
                return boolVal(intCompare(op, IntType{32, false}, a, b));
            }
            return std::nullopt;
        case TypeTag::String:
            if (op == BinaryOp::Eq || op == BinaryOp::Ne) {
                const bool same = m_pool.value(lhs.known).key.string ==
                                  m_pool.value(rhs.known).key.string;
                return boolVal(op == BinaryOp::Eq ? same : !same);
            }
            return std::nullopt;
        default:
            return std::nullopt;
    }
}

Val BodyBuilder::arith(BinaryOp op, Val lhs, Val rhs, cir::Ref ref,
                       cir::Ref rhs_ref) {
    if (lhs.kind == VK::Poison || rhs.kind == VK::Poison) {
        return bad();
    }
    const bool compare = isComparison(op);
    const auto number = [](const Val& v) {
        return v.kind == VK::Int || v.kind == VK::Float;
    };

    // Both sides are compile-time numbers: fold.
    if (number(lhs) && number(rhs)) {
        if (lhs.kind == VK::Int && rhs.kind == VK::Int) {
            if (compare) {
                const int order = lhs.cint.compare(rhs.cint);
                return boolVal(op == BinaryOp::Eq   ? order == 0
                               : op == BinaryOp::Ne ? order != 0
                               : op == BinaryOp::Lt ? order < 0
                               : op == BinaryOp::Le ? order <= 0
                               : op == BinaryOp::Gt ? order > 0
                                                    : order >= 0);
            }
            CInt result;
            switch (cintBinary(op, lhs.cint, rhs.cint, result)) {
                case ArithStatus::Ok:
                    return intVal(result);
                case ArithStatus::DivZero:
                    err(DiagID::err_comptime_eval, ref, "division by zero");
                    return bad();
                default:
                    err(DiagID::err_out_of_range, ref, "constant", "integer");
                    return bad();
            }
        }
        const double x = lhs.kind == VK::Int ? toDouble(lhs.cint) : lhs.cfloat;
        const double y = rhs.kind == VK::Int ? toDouble(rhs.cint) : rhs.cfloat;
        if (compare) {
            return boolVal(floatCompare(op, x, y));
        }
        double result = 0.0;
        if (floatBinary(op, 64, x, y, result) != ArithStatus::Ok) {
            invalid(ref,
                    "this operator is not valid for floating-point values");
            return bad();
        }
        return floatVal(result);
    }

    const bool shift = op == BinaryOp::Shl || op == BinaryOp::Shr;
    const auto literal = [](const Val& v) {
        return v.kind == VK::Int || v.kind == VK::Float || v.kind == VK::Null;
    };
    if (literal(lhs) && lhs.kind == VK::Null && rhs.kind == VK::Null) {
        if (op == BinaryOp::Eq || op == BinaryOp::Ne) {
            return boolVal(op == BinaryOp::Eq);
        }
    }
    if (literal(lhs) && rhs.kind == VK::Value) {
        lhs = shift ? defaulted(lhs, ref) : coerce(lhs, rhs.type, ref);
    } else if (literal(rhs) && lhs.kind == VK::Value) {
        rhs = coerce(rhs, lhs.type, rhs_ref);
    }
    if (lhs.kind == VK::Poison || rhs.kind == VK::Poison) {
        return bad();
    }
    if (lhs.kind != VK::Value || rhs.kind != VK::Value) {
        invalid(ref, "the operator needs two values");
        return bad();
    }

    if (shift) {
        if (!m_a.intType(lhs.type) || !m_a.intType(rhs.type)) {
            invalid(ref, "a shift needs integers");
            return bad();
        }
        if (lhs.type != rhs.type && rhs.known != 0) {
            rhs = constVal(lhs.type, intValue(lhs.type, bitsOf(rhs.known)));
        } else if (lhs.type != rhs.type) {
            rhs = coerce(rhs, lhs.type, rhs_ref);
        }
    } else if (lhs.type != rhs.type) {
        if (widens(lhs.type, rhs.type)) {
            lhs = convert(lhs, rhs.type, ref, false);
        } else if (widens(rhs.type, lhs.type)) {
            rhs = convert(rhs, lhs.type, rhs_ref, false);
        } else {
            mismatch(rhs_ref, lhs.type, rhs.type);
            return bad();
        }
        if (lhs.kind == VK::Poison || rhs.kind == VK::Poison) {
            return bad();
        }
    }

    const TypeId type = lhs.type;
    const TypeKey& type_key = key(type);
    bool allowed = false;
    switch (type_key.tag) {
        case TypeTag::Int:
        case TypeTag::UInt:
            allowed = true;
            break;
        case TypeTag::Float:
            allowed = compare ||
                      (op != BinaryOp::Rem && op != BinaryOp::And &&
                       op != BinaryOp::Or && op != BinaryOp::Xor && !shift);
            break;
        case TypeTag::Bool:
            allowed = op == BinaryOp::And || op == BinaryOp::Or ||
                      op == BinaryOp::Xor || op == BinaryOp::Eq ||
                      op == BinaryOp::Ne;
            break;
        case TypeTag::Char:
            allowed = compare;
            break;
        case TypeTag::String:
        case TypeTag::Pointer:
            allowed = op == BinaryOp::Eq || op == BinaryOp::Ne;
            break;
        default:
            break;
    }
    if (!allowed) {
        invalid(ref,
                "this operator cannot be applied to '" + m_a.name(type) + "'");
        return bad();
    }

    if (shift && rhs.known != 0 &&
        bitsOf(rhs.known) >= static_cast<std::uint64_t>(type_key.bit_width)) {
        err(DiagID::err_comptime_eval, ref, "shift amount is too large");
        return bad();
    }
    if (const std::optional<Val> folded = fold(op, lhs, rhs, ref)) {
        return *folded;
    }
    const bool integer =
        type_key.tag == TypeTag::Int || type_key.tag == TypeTag::UInt;
    if ((op == BinaryOp::Div || op == BinaryOp::Rem) && integer) {
        if (rhs.known != 0) {
            if (bitsOf(rhs.known) == 0) {
                err(DiagID::err_comptime_eval, ref, "division by zero");
                return bad();
            }
        } else {
            Rvalue nonzero;
            nonzero.kind = RvalueKind::Binary;
            nonzero.op = static_cast<std::uint8_t>(BinaryOp::Ne);
            nonzero.a = rhs.operand.bits;
            nonzero.b = constOperand(type, intValue(type, 0)).bits;
            const Val condition = emitRvalue(m_pool.bool_type(), nonzero, ref);
            assertThat(condition.operand, air::AssertKind::DivisionByZero, ref);
        }
    }
    Rvalue rvalue;
    rvalue.kind = RvalueKind::Binary;
    rvalue.op = static_cast<std::uint8_t>(op);
    rvalue.a = lhs.operand.bits;
    rvalue.b = rhs.operand.bits;
    return emitRvalue(compare ? m_pool.bool_type() : type, rvalue, ref);
}

bool BodyBuilder::mayWrite(cir::Ref ref, int depth) const {
    if (!valid(ref)) {
        return false;
    }
    if (depth > 48) {
        return true;
    }
    const cir::InstData data = m_chunk.data[ref];
    switch (m_chunk.op[ref]) {
        case Op::Load:
        case Op::Not:
        case Op::Neg:
        case Op::BitNot:
        case Op::AddrOf:
        case Op::AddrOfMut:
        case Op::Typed:
        case Op::FieldAccess:
            return m_chunk.op[data.a] != Op::Alloca &&
                   mayWrite(data.a, depth + 1);
        case Op::Add:
        case Op::Sub:
        case Op::Mul:
        case Op::Div:
        case Op::Mod:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Shl:
        case Op::Shr:
        case Op::Eq:
        case Op::Ne:
        case Op::Lt:
        case Op::Le:
        case Op::Gt:
        case Op::Ge:
        case Op::BoolAnd:
        case Op::BoolOr:
        case Op::Index:
            return mayWrite(data.a, depth + 1) || mayWrite(data.b, depth + 1);
        case Op::Slice: {
            const std::size_t extra = data.b;
            return mayWrite(data.a, depth + 1) ||
                   (extra + 1 < m_chunk.extra.size() &&
                    (mayWrite(m_chunk.extra[extra], depth + 1) ||
                     mayWrite(m_chunk.extra[extra + 1], depth + 1)));
        }
        case Op::StructInit: {
            const cir::StructInitView view = cir::viewStructInit(m_chunk, ref);
            for (std::size_t i = 1; i < view.fields.size(); i += 2) {
                if (mayWrite(view.fields[i], depth + 1)) {
                    return true;
                }
            }
            return false;
        }
        case Op::TupleInit:
            return std::ranges::any_of(
                cir::viewRefList(m_chunk, data.b),
                [&](cir::Ref item) { return mayWrite(item, depth + 1); });
        case Op::IntLiteral:
        case Op::FloatLiteral:
        case Op::StringLiteral:
        case Op::BoolLiteral:
        case Op::NullLiteral:
        case Op::CharLiteral:
        case Op::DeclRef:
        case Op::Alloca:
        case Op::TypeName:
        case Op::Comptime:
            return false;
        default:
            return true;
    }
}

Val BodyBuilder::evalBinary(cir::Ref ref) {
    const std::optional<BinaryOp> op = binaryOf(m_chunk.op[ref]);
    const cir::Ref lhs_ref = m_chunk.data[ref].a;
    const cir::Ref rhs_ref = m_chunk.data[ref].b;
    Val lhs = eval(lhs_ref);
    if (lhs.kind == VK::Value && mayWrite(rhs_ref)) {
        lhs = freeze(lhs, lhs_ref);
    }
    const Val rhs = eval(rhs_ref);
    return op ? arith(*op, lhs, rhs, ref, rhs_ref) : bad();
}

Val BodyBuilder::evalShortCircuit(cir::Ref ref) {
    const bool is_and = m_chunk.op[ref] == Op::BoolAnd;
    const cir::Ref lhs_ref = m_chunk.data[ref].a;
    const cir::Ref rhs_ref = m_chunk.data[ref].b;
    const TypeId boolean = m_pool.bool_type();

    Val lhs = coerce(eval(lhs_ref, boolean), boolean, lhs_ref);
    if (lhs.kind != VK::Value) {
        (void)eval(rhs_ref, boolean);
        return bad();
    }
    lhs = freeze(lhs, lhs_ref);
    const LocalId result = temp(boolean, ref);
    const BlockId rhs_block = newBlock();
    const BlockId short_block = newBlock();
    const BlockId join = newBlock();

    markReachable(rhs_block);
    markReachable(short_block);
    air::Terminator terminator;
    terminator.kind = air::TerminatorKind::Switch;
    terminator.a = lhs.operand.bits;
    terminator.b = static_cast<std::uint32_t>(m_body.cases.size());
    terminator.c = 1;
    terminator.d = is_and ? rhs_block : short_block;
    m_body.cases.push_back(
        air::SwitchCase{0, is_and ? short_block : rhs_block});
    finish(terminator, ref);

    enter(short_block);
    Rvalue shortcut;
    shortcut.kind = RvalueKind::Use;
    shortcut.a = constOperand(boolean, m_pool.intern_bool(!is_and)).bits;
    assign(localPlace(result), shortcut, ref);
    jump(join, ref);

    enter(rhs_block);
    pushScope();
    const Mark region = mark();
    const Val rhs = coerce(eval(rhs_ref, boolean), boolean, rhs_ref);
    if (rhs.kind == VK::Value) {
        Rvalue use;
        use.kind = RvalueKind::Use;
        use.a = rhs.operand.bits;
        assign(localPlace(result), use, ref);
    }
    popScope(rhs_ref);
    rollback(region);
    if (live()) {
        jump(join, ref);
    }
    enter(join);
    return valueOf(boolean, placeOperand(localPlace(result)));
}

// -----------------------------------------------------------------------
// Borrows, fields, indexing
// -----------------------------------------------------------------------
Val BodyBuilder::evalAddr(cir::Ref ref, TypeId expected) {
    const bool is_mut = m_chunk.op[ref] == Op::AddrOfMut;
    const cir::Ref target = m_chunk.data[ref].a;
    if (valid(target) && m_chunk.op[target] == Op::Slice) {
        // `&a[lo:hi]` is the slice itself, not a reference to one.
        return sliceValue(target, is_mut);
    }
    PlaceVal place;
    if (!placeOf(target, place)) {
        const Val value = eval(target);
        if (value.kind == VK::Func || value.kind == VK::Type ||
            value.kind == VK::Module) {
            invalid(ref, "cannot take the address of this");
            return bad();
        }
        place = placeFromValue(value, target, true);
    }
    if (!place.ok) {
        return bad();
    }
    const bool raw = expected != 0 && tag(expected) == TypeTag::Pointer &&
                     key(expected).element == place.type;
    const bool mutable_borrow = raw ? key(expected).is_mutable : is_mut;
    if (mutable_borrow &&
        !requireMutable(place, ref, "borrow " + place.desc + " as mutable")) {
        return bad();
    }
    Rvalue rvalue;
    rvalue.a = place.id;
    if (raw) {
        rvalue.kind = RvalueKind::RawRef;
        rvalue.op = static_cast<std::uint8_t>(
            mutable_borrow ? air::BorrowKind::Mut : air::BorrowKind::Shared);
        return emitRvalue(m_pool.pointer(place.type, mutable_borrow), rvalue,
                          ref);
    }
    rvalue.kind = RvalueKind::Ref;
    rvalue.op = static_cast<std::uint8_t>(
        mutable_borrow ? air::BorrowKind::Mut : air::BorrowKind::Shared);
    return emitRvalue(m_pool.reference(place.type, mutable_borrow), rvalue,
                      ref);
}

Val BodyBuilder::evalFieldAccess(cir::Ref ref) {
    const cir::InstData data = m_chunk.data[ref];
    if (const std::optional<Val> entity = tryStatic(ref)) {
        return staticVal(*entity, ref);
    }
    if (str(data.b) == "len") {
        PlaceVal base = placeOrTemp(data.a, true);
        if (!base.ok) {
            return bad();
        }
        base = autoDeref(base, ref);
        if (!base.ok) {
            return bad();
        }
        const TypeTag base_tag = tag(base.type);
        if (base_tag == TypeTag::Array || base_tag == TypeTag::Slice ||
            base_tag == TypeTag::String) {
            const TypeId usize = m_pool.size_type(false);
            if (base_tag == TypeTag::Array) {
                return constVal(
                    usize, m_pool.intern_uint(key(base.type).length, usize));
            }
            Rvalue length;
            length.kind = RvalueKind::Len;
            length.a = base.id;
            return emitRvalue(usize, length, ref);
        }
    }
    PlaceVal place;
    if (!placeOf(ref, place) || !place.ok) {
        return bad();
    }
    return loadPlace(place);
}

Val BodyBuilder::evalIndex(cir::Ref ref) {
    PlaceVal place;
    if (!placeOf(ref, place) || !place.ok) {
        return bad();
    }
    return loadPlace(place);
}

Val BodyBuilder::evalSlice(cir::Ref ref, TypeId expected) {
    return sliceValue(ref, expected != 0 &&
                               tag(expected) == TypeTag::Reference &&
                               key(expected).is_mutable);
}

Val BodyBuilder::sliceValue(cir::Ref ref, bool mutable_slice) {
    const cir::InstData data = m_chunk.data[ref];
    const TypeId usize = m_pool.size_type(false);
    cir::Ref low_ref = cir::VOID_REF;
    cir::Ref high_ref = cir::VOID_REF;
    if (static_cast<std::size_t>(data.b) + 1 < m_chunk.extra.size()) {
        low_ref = m_chunk.extra[data.b];
        high_ref = m_chunk.extra[data.b + 1];
    }
    PlaceVal base = placeOrTemp(data.a, true);
    if (base.ok) {
        base = autoDeref(base, ref);
    }
    if (!base.ok) {
        (void)eval(low_ref, usize);
        (void)eval(high_ref, usize);
        return bad();
    }
    const TypeTag base_tag = tag(base.type);
    if (base_tag != TypeTag::Array && base_tag != TypeTag::Slice) {
        invalid(ref,
                "cannot slice a value of type '" + m_a.name(base.type) + "'");
        return bad();
    }
    if (mutable_slice &&
        !requireMutable(base, ref, "borrow " + base.desc + " as mutable")) {
        return bad();
    }

    const auto bound = [&](cir::Ref bound_ref, bool& known,
                           std::uint64_t& at) -> std::optional<Operand> {
        const Val value = eval(bound_ref, usize);
        if (value.kind == VK::Poison) {
            return std::nullopt;
        }
        const std::optional<Operand> operand =
            usizeIndex(value, bound_ref, known, at);
        if (!operand) {
            m_poisoned = true;
        }
        return operand;
    };

    bool low_known = true;
    bool high_known = false;
    std::uint64_t low = 0;
    std::uint64_t high = 0;
    std::optional<Operand> low_operand =
        constOperand(usize, m_pool.intern_uint(0, usize));
    if (low_ref != cir::VOID_REF) {
        low_operand = bound(low_ref, low_known, low);
    }
    std::optional<Operand> high_operand;
    if (high_ref != cir::VOID_REF) {
        high_operand = bound(high_ref, high_known, high);
    } else {
        high_operand = lenOf(base, ref);
        high_known = base_tag == TypeTag::Array;
        high = high_known ? key(base.type).length : 0;
    }
    if (!low_operand || !high_operand) {
        return bad();
    }

    const bool statically_valid =
        low_known && high_known && low <= high &&
        (base_tag != TypeTag::Array || high <= key(base.type).length);
    if (low_known && high_known && !statically_valid) {
        invalid(ref, "slice bounds " + std::to_string(low) + ".." +
                         std::to_string(high) + " are out of range for '" +
                         m_a.name(base.type) + "'");
        return bad();
    }
    if (!statically_valid) {
        const TypeId boolean = m_pool.bool_type();
        Rvalue ordered;
        ordered.kind = RvalueKind::Binary;
        ordered.op = static_cast<std::uint8_t>(BinaryOp::Le);
        ordered.a = low_operand->bits;
        ordered.b = high_operand->bits;
        const Val first = emitRvalue(boolean, ordered, ref);
        Rvalue inside;
        inside.kind = RvalueKind::Binary;
        inside.op = static_cast<std::uint8_t>(BinaryOp::Le);
        inside.a = high_operand->bits;
        inside.b = lenOf(base, ref).bits;
        const Val second = emitRvalue(boolean, inside, ref);
        Rvalue both;
        both.kind = RvalueKind::Binary;
        both.op = static_cast<std::uint8_t>(BinaryOp::And);
        both.a = first.operand.bits;
        both.b = second.operand.bits;
        const Val ok = emitRvalue(boolean, both, ref);
        assertThat(ok.operand, air::AssertKind::Bounds, ref);
    }

    Rvalue slice;
    slice.kind = RvalueKind::Slice;
    slice.op = static_cast<std::uint8_t>(
        mutable_slice ? air::BorrowKind::Mut : air::BorrowKind::Shared);
    slice.a = base.id;
    slice.b = low_operand->bits;
    slice.c = high_operand->bits;
    return emitRvalue(
        m_pool.reference(m_pool.slice(key(base.type).element), mutable_slice),
        slice, ref);
}

Val BodyBuilder::evalIncDec(cir::Ref ref) {
    const cir::Ref target = m_chunk.data[ref].a;
    const std::uint32_t flags = m_chunk.data[ref].b;
    PlaceVal place;
    if (valid(target) && m_chunk.op[target] == Op::Alloca) {
        AllocaInfo* info = findAlloca(target);
        if (info == nullptr || info->poisoned) {
            return bad();
        }
        if (info->local == air::c_no_id ||
            m_allocas.find(target) == m_allocas.end()) {
            err(DiagID::err_not_mutable, ref, "modify '" + info->name + "'",
                "'" + info->name + "'");
            return bad();
        }
        place.ok = true;
        place.id = localPlace(info->local);
        place.type = info->type;
        place.is_mutable = info->is_mutable;
        place.desc = "'" + info->name + "'";
    } else if (!placeOf(target, place)) {
        invalid(ref, "this expression cannot be changed");
        return bad();
    }
    if (!place.ok) {
        return bad();
    }
    if (!m_a.intType(place.type)) {
        invalid(ref, "'++' and '--' need an integer, found '" +
                         m_a.name(place.type) + "'");
        return bad();
    }
    if (!requireMutable(place, ref, "modify " + place.desc)) {
        return bad();
    }
    const bool postfix = (flags & cir::INCDEC_POSTFIX) != 0;
    Val old;
    if (postfix) {
        Rvalue use;
        use.kind = RvalueKind::Use;
        use.a = placeOperand(place.id).bits;
        old = emitRvalue(place.type, use, ref);
    }
    Rvalue step;
    step.kind = RvalueKind::Binary;
    step.op = static_cast<std::uint8_t>(
        (flags & cir::INCDEC_DECREMENT) != 0 ? BinaryOp::Sub : BinaryOp::Add);
    step.a = placeOperand(place.id).bits;
    step.b = constOperand(place.type, intValue(place.type, 1)).bits;
    assign(place.id, step, ref);
    return postfix ? old : loadPlace(place);
}

Val BodyBuilder::evalComptime(cir::Ref ref) {
    return fromConst(m_a.evalComptime(m_ctx, ref, this));
}

// -----------------------------------------------------------------------
// Aggregates
// -----------------------------------------------------------------------
Val BodyBuilder::evalStructInit(cir::Ref ref, TypeId expected) {
    const cir::StructInitView view = cir::viewStructInit(m_chunk, ref);
    TypeId type = 0;
    if (view.type != cir::VOID_REF) {
        type = m_a.resolveType(m_ctx, view.type, false);
    } else if (expected != 0 && tag(expected) == TypeTag::Struct) {
        type = expected;
    } else {
        invalid(ref, "cannot tell which struct this is; write its name");
        return bad();
    }
    if (type == m_pool.error_type()) {
        for (std::size_t i = 1; i < view.fields.size(); i += 2) {
            (void)eval(view.fields[i]);
        }
        return bad();
    }
    if (tag(type) != TypeTag::Struct) {
        invalid(ref, "'" + m_a.name(type) + "' is not a struct");
        return bad();
    }
    const std::vector<support::StructField> fields = m_pool.fields(type);
    const std::vector<ValueId>* defaults =
        m_a.structDefaults(type, m_ctx.at(ref));
    if (defaults == nullptr) {
        return bad();
    }

    std::vector<std::optional<Operand>> given(fields.size());
    std::vector<ValueId> known(fields.size(), 0);
    bool ok = true;
    for (std::size_t pair = 0; pair + 1 < view.fields.size(); pair += 2) {
        const std::string_view name = str(view.fields[pair]);
        const cir::Ref value_ref = view.fields[pair + 1];
        const auto found = std::ranges::find_if(fields, [&](const auto& f) {
            return m_pool.string(f.name) == name;
        });
        if (found == fields.end()) {
            err(DiagID::err_no_such_member, value_ref, std::string(name));
            (void)eval(value_ref);
            ok = false;
            continue;
        }
        const auto index = static_cast<std::size_t>(found - fields.begin());
        if (given[index]) {
            err(DiagID::err_redefinition, value_ref, std::string(name));
            (void)eval(value_ref);
            ok = false;
            continue;
        }
        Val value =
            coerce(eval(value_ref, found->type), found->type, value_ref, true);
        if (value.kind != VK::Value) {
            ok = false;
            continue;
        }
        bool later_writes = false;
        for (std::size_t next = pair + 3; next < view.fields.size();
             next += 2) {
            later_writes = later_writes || mayWrite(view.fields[next]);
        }
        if (later_writes) {
            value = freeze(value, value_ref);
        }
        given[index] = value.operand;
        known[index] = value.known;
    }
    if (!ok) {
        m_poisoned = true;
        return bad();
    }

    std::vector<Operand> operands;
    bool all_known = true;
    for (std::size_t index = 0; index < fields.size(); ++index) {
        if (given[index]) {
            operands.push_back(*given[index]);
            all_known = all_known && known[index] != 0;
        } else if ((*defaults)[index] != 0) {
            known[index] = (*defaults)[index];
            operands.push_back(constOperand(fields[index].type, known[index]));
        } else {
            invalid(ref, "missing field '" +
                             std::string(m_pool.string(fields[index].name)) +
                             "' in the initializer of '" + m_a.name(type) +
                             "'");
            return bad();
        }
    }
    if (all_known) {
        return constVal(type, m_pool.intern_aggregate(known, type));
    }
    Rvalue aggregate;
    aggregate.kind = RvalueKind::Aggregate;
    aggregate.a = static_cast<std::uint32_t>(m_body.operands.size());
    aggregate.b = type;
    aggregate.c = static_cast<std::uint32_t>(operands.size());
    m_body.operands.insert(m_body.operands.end(), operands.begin(),
                           operands.end());
    return emitRvalue(type, aggregate, ref);
}

Val BodyBuilder::evalArrayInit(cir::Ref ref, TypeId expected) {
    const auto items = cir::viewRefList(m_chunk, m_chunk.data[ref].b);
    TypeId element = 0;
    std::optional<std::uint64_t> length;
    if (expected != 0 && tag(expected) == TypeTag::Array) {
        element = key(expected).element;
        length = key(expected).length;
    } else if (expected != 0 && tag(expected) == TypeTag::Slice) {
        element = key(expected).element;
    }
    if (length && *length != items.size()) {
        invalid(ref, "expected " + std::to_string(*length) +
                         " elements, found " + std::to_string(items.size()));
        for (const cir::Ref item : items) {
            (void)eval(item);
        }
        return bad();
    }
    if (items.empty() && element == 0) {
        invalid(ref, "cannot infer the element type of an empty array");
        return bad();
    }

    std::vector<Operand> operands;
    std::vector<ValueId> known;
    bool ok = true;
    bool all_known = true;
    for (std::size_t index = 0; index < items.size(); ++index) {
        Val value = eval(items[index], element);
        if (element == 0 && value.kind != VK::Poison) {
            value = defaulted(value, items[index]);
            if (value.kind == VK::Value) {
                element = value.type;
            }
        }
        value = coerce(value, element, items[index], true);
        if (value.kind != VK::Value) {
            ok = false;
            continue;
        }
        bool later_writes = false;
        for (std::size_t next = index + 1; next < items.size(); ++next) {
            later_writes = later_writes || mayWrite(items[next]);
        }
        if (later_writes) {
            value = freeze(value, items[index]);
        }
        operands.push_back(value.operand);
        known.push_back(value.known);
        all_known = all_known && value.known != 0;
    }
    if (!ok) {
        m_poisoned = true;
        return bad();
    }
    const TypeTag element_tag = tag(element);
    if (element_tag == TypeTag::Void || element_tag == TypeTag::Slice) {
        invalid(ref, "an array cannot hold '" + m_a.name(element) + "'");
        return bad();
    }
    const TypeId type = m_pool.array(element, items.size());
    if (all_known) {
        return constVal(type, m_pool.intern_aggregate(known, type));
    }
    Rvalue aggregate;
    aggregate.kind = RvalueKind::Aggregate;
    aggregate.a = static_cast<std::uint32_t>(m_body.operands.size());
    aggregate.b = type;
    aggregate.c = static_cast<std::uint32_t>(operands.size());
    m_body.operands.insert(m_body.operands.end(), operands.begin(),
                           operands.end());
    return emitRvalue(type, aggregate, ref);
}

// -----------------------------------------------------------------------
// Calls
// -----------------------------------------------------------------------
bool BodyBuilder::evalArgs(cir::Ref /*ref*/, std::span<const cir::Ref> refs,
                           std::span<const TypeId> expected,
                           std::vector<Operand>& out, std::size_t first) {
    bool ok = true;
    for (std::size_t index = 0; index < refs.size(); ++index) {
        const TypeId want = expected[first + index];
        Val value = coerce(eval(refs[index], want), want, refs[index], true);
        if (value.kind != VK::Value) {
            ok = false;
            continue;
        }
        bool later_writes = false;
        for (std::size_t next = index + 1; next < refs.size(); ++next) {
            later_writes = later_writes || mayWrite(refs[next]);
        }
        if (later_writes) {
            value = freeze(value, refs[index]);
        }
        out.push_back(value.operand);
    }
    return ok;
}

Val BodyBuilder::emitCall(cir::Ref ref, air::CalleeKind kind,
                          std::uint32_t callee, TypeId function_type,
                          const std::vector<Operand>& operands) {
    const TypeId result_type = key(function_type).return_type;
    PlaceId result = 0;
    if (tag(result_type) == TypeTag::Void) {
        if (m_void_temp == air::c_no_id) {
            m_void_temp = temp(result_type, ref);
        }
        result = localPlace(m_void_temp);
    } else {
        result = localPlace(temp(result_type, ref));
    }
    air::Call call;
    call.kind = kind;
    call.callee = callee;
    call.args.start = static_cast<std::uint32_t>(m_body.operands.size());
    call.args.count = static_cast<std::uint32_t>(operands.size());
    m_body.operands.insert(m_body.operands.end(), operands.begin(),
                           operands.end());
    call.result = result;
    call.next = splitAt(ref);
    m_body.calls.push_back(call);
    air::Terminator terminator;
    terminator.kind = air::TerminatorKind::Call;
    terminator.a = static_cast<std::uint32_t>(m_body.calls.size() - 1);
    finish(terminator, ref);
    enter(call.next);
    if (tag(result_type) == TypeTag::Void) {
        return Val{VK::Void};
    }
    return valueOf(result_type, placeOperand(result));
}

bool BodyBuilder::makeReceiver(const PlaceVal& base, TypeId param, cir::Ref at,
                               Operand& out) {
    const PlaceVal object = autoDeref(base, at);
    if (!object.ok) {
        return false;
    }
    const TypeKey& wanted = key(param);
    if (wanted.tag == TypeTag::Reference || wanted.tag == TypeTag::Pointer) {
        if (wanted.element != object.type) {
            mismatch(at, wanted.element, object.type);
            return false;
        }
        if (wanted.is_mutable &&
            !requireMutable(object, at,
                            "borrow " + object.desc + " as mutable")) {
            return false;
        }
        Rvalue borrow;
        borrow.a = object.id;
        if (wanted.tag == TypeTag::Reference) {
            borrow.kind = RvalueKind::Ref;
            borrow.op = static_cast<std::uint8_t>(
                wanted.is_mutable ? air::BorrowKind::MutTwoPhase
                                  : air::BorrowKind::Shared);
        } else {
            borrow.kind = RvalueKind::RawRef;
            borrow.op = static_cast<std::uint8_t>(
                wanted.is_mutable ? air::BorrowKind::Mut
                                  : air::BorrowKind::Shared);
        }
        out = emitRvalue(param, borrow, at).operand;
        return true;
    }
    if (param != object.type) {
        mismatch(at, param, object.type);
        return false;
    }
    out = placeOperand(object.id);
    return true;
}

Val BodyBuilder::callDirect(cir::Ref ref, std::uint32_t function,
                            TypeId function_type, const PlaceVal* receiver,
                            std::span<const cir::Ref> args) {
    const std::vector<TypeId> params = key(function_type).params;
    const std::size_t implicit = receiver != nullptr ? 1 : 0;
    if (args.size() + implicit != params.size()) {
        err(DiagID::err_wrong_arity, ref, params.size() - implicit,
            args.size());
        for (const cir::Ref arg : args) {
            (void)eval(arg);
        }
        return bad();
    }
    std::vector<Operand> operands;
    if (receiver != nullptr) {
        Operand self;
        if (!makeReceiver(*receiver, params[0], ref, self)) {
            return bad();
        }
        operands.push_back(self);
    }
    if (!evalArgs(ref, args, params, operands, implicit)) {
        return bad();
    }
    return emitCall(ref, air::CalleeKind::Direct, function, function_type,
                    operands);
}

Val BodyBuilder::callIndirect(cir::Ref ref, Val callee,
                              std::span<const cir::Ref> args) {
    if (callee.kind == VK::Func) {
        return callDirect(ref, callee.index, callee.type, nullptr, args);
    }
    if (callee.kind == VK::Poison) {
        return bad();
    }
    if (callee.kind != VK::Value || tag(callee.type) != TypeTag::Function) {
        invalid(ref, "this value cannot be called");
        return bad();
    }
    const std::vector<TypeId> params = key(callee.type).params;
    if (args.size() != params.size()) {
        err(DiagID::err_wrong_arity, ref, params.size(), args.size());
        return bad();
    }
    std::vector<Operand> operands;
    if (!evalArgs(ref, args, params, operands, 0)) {
        return bad();
    }
    return emitCall(ref, air::CalleeKind::Indirect, callee.operand.bits,
                    callee.type, operands);
}

Val BodyBuilder::callAssert(cir::Ref ref, std::span<const cir::Ref> args) {
    if (args.size() != 1) {
        err(DiagID::err_wrong_arity, ref, 1, args.size());
        return bad();
    }
    const TypeId boolean = m_pool.bool_type();
    Val condition = coerce(eval(args[0], boolean), boolean, args[0]);
    if (condition.kind != VK::Value) {
        return bad();
    }
    if (condition.known != 0 && bitsOf(condition.known) != 0) {
        return Val{VK::Void};
    }
    assertThat(freeze(condition, args[0]).operand, air::AssertKind::User, ref);
    return Val{VK::Void};
}

Val BodyBuilder::callMethod(cir::Ref ref, cir::Ref callee,
                            std::span<const cir::Ref> args) {
    const cir::InstData data = m_chunk.data[callee];
    const std::string_view name = str(data.b);
    PlaceVal base = placeOrTemp(data.a, true);
    if (!base.ok) {
        for (const cir::Ref arg : args) {
            (void)eval(arg);
        }
        return bad();
    }
    base = autoDeref(base, callee);
    if (!base.ok) {
        return bad();
    }
    if (tag(base.type) != TypeTag::Struct) {
        err(DiagID::err_no_such_member, callee, std::string(name));
        return bad();
    }
    const auto& fields = m_pool.fields(base.type);
    const bool has_field = std::ranges::any_of(
        fields, [&](const auto& f) { return m_pool.string(f.name) == name; });
    if (has_field) {
        const PlaceVal field = fieldPlace(base, name, callee);
        return callIndirect(ref, loadPlace(field), args);
    }
    const Entity entity = m_a.lookupMember(base.type, name);
    if (entity.kind != Entity::Kind::Decl) {
        err(DiagID::err_no_such_member, callee, std::string(name));
        return bad();
    }
    const Val method = entityVal(entity, name, callee);
    if (method.kind != VK::Func) {
        invalid(callee, "'" + std::string(name) + "' is not a method");
        return bad();
    }
    const DeclInfo& info = m_a.decls[entity.decl];
    if (!m_a.modules[info.module].cir->decls[info.index].has_receiver) {
        invalid(callee,
                "'" + std::string(name) + "' takes no receiver; call it as '" +
                    m_a.name(base.type) + "::" + std::string(name) + "'");
        return bad();
    }
    return callDirect(ref, method.index, method.type, &base, args);
}

Val BodyBuilder::evalCall(cir::Ref ref) {
    const cir::CallView view = cir::viewCall(m_chunk, ref);
    const cir::Ref callee = view.callee;
    if (!valid(callee)) {
        invalid(ref, "malformed call");
        return bad();
    }
    const Op callee_op = m_chunk.op[callee];
    if (callee_op == Op::DeclRef || callee_op == Op::FieldAccess) {
        if (const std::optional<Val> entity = tryStatic(callee)) {
            switch (entity->kind) {
                case VK::Func:
                    return callDirect(ref, entity->index, entity->type, nullptr,
                                      view.args);
                case VK::Builtin:
                    return callAssert(ref, view.args);
                case VK::Type:
                    invalid(callee, "'" + m_a.name(entity->type) +
                                        "' is a type; constructor calls are "
                                        "not supported yet");
                    return bad();
                case VK::Module:
                    invalid(callee, "a module cannot be called");
                    return bad();
                case VK::Global:
                    return callIndirect(ref, readGlobal(entity->index, callee),
                                        view.args);
                default:
                    return bad();
            }
        }
        if (callee_op == Op::FieldAccess) {
            return callMethod(ref, callee, view.args);
        }
    }
    return callIndirect(ref, eval(callee), view.args);
}

}  // namespace cora::sema
