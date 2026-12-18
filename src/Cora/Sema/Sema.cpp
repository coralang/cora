/**
 * @file Sema.cpp
 * @brief Implements declaration collection, name lookup, type resolution,
 *        and the whole-program driver of semantic analysis.
 */
#include "Internal.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace cora::sema {

using diag::DiagID;

std::size_t Result::errorCount() const noexcept {
    return static_cast<std::size_t>(std::ranges::count_if(
        diagnostics,
        [](const Diagnostic& d) { return d.severity == Severity::Error; }));
}

namespace {

/// @brief Returns the part of `path` after its last `::`.
[[nodiscard]] std::string_view lastComponent(std::string_view path) {
    const std::size_t split = path.rfind("::");
    return split == std::string_view::npos ? path : path.substr(split + 2);
}

/// @brief Splits `text` at commas.
[[nodiscard]] std::vector<std::string> splitList(std::string_view text) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find(',', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        if (end > start) {
            parts.emplace_back(text.substr(start, end - start));
        }
        start = end + 1;
    }
    return parts;
}

}  // namespace

Analyzer::Analyzer(std::span<const SourceModule> input, InternPool& pool_ref,
                   const Options& opts)
    : pool(pool_ref), options(opts), modules(input) {}

// -----------------------------------------------------------------------
// Diagnostics
// -----------------------------------------------------------------------
void Analyzer::report(DiagID id, const Pos& pos, std::string message) {
    Diagnostic entry;
    entry.id = id;
    entry.severity =
        diag::diag_info(id).default_level == diag::DiagDefault::Error
            ? Severity::Error
            : Severity::Warning;
    entry.module = pos.module;
    entry.message = std::move(message);
    if (pos.module < modules.size() && modules[pos.module].cir != nullptr &&
        pos.chunk != cir::NO_DECL &&
        pos.chunk < modules[pos.module].cir->chunks.size()) {
        const cir::Module& source = *modules[pos.module].cir;
        const cir::Chunk& chunk = source.chunks[pos.chunk];
        const std::uint32_t offset =
            cir::isInstruction(pos.ref) && pos.ref < chunk.src.size()
                ? chunk.src[pos.ref]
                : 0;
        std::uint32_t line = 0;
        std::uint32_t column = 0;
        source.locate(chunk.decl_src_start, offset, line, column);
        entry.offset = chunk.decl_src_start + offset;
        entry.line = line + 1;
        entry.column = column + 1;
    }
    const bool duplicate =
        std::ranges::any_of(diagnostics, [&](const Diagnostic& other) {
            return other.id == entry.id && other.module == entry.module &&
                   other.offset == entry.offset &&
                   other.message == entry.message;
        });
    if (!duplicate) {
        diagnostics.push_back(std::move(entry));
    }
}

std::size_t Analyzer::errorCount() const {
    return static_cast<std::size_t>(std::ranges::count_if(
        diagnostics,
        [](const Diagnostic& d) { return d.severity == Severity::Error; }));
}

void Analyzer::unsupported(const Pos& pos, std::string_view what) {
    error(DiagID::err_sema_unsupported, pos, std::string(what));
}

// -----------------------------------------------------------------------
// Small helpers
// -----------------------------------------------------------------------
std::optional<IntType> Analyzer::intType(TypeId type) const {
    const TypeKey& key = pool.type(type).key;
    if (key.tag != TypeTag::Int && key.tag != TypeTag::UInt) {
        return std::nullopt;
    }
    return IntType{key.bit_width, key.tag == TypeTag::Int};
}

cir::Ref Analyzer::functionInst(const cir::Chunk& chunk) {
    return !chunk.op.empty() && chunk.op.back() == cir::Op::Function
               ? static_cast<cir::Ref>(chunk.op.size() - 1)
               : cir::VOID_REF;
}

std::string_view Analyzer::text(const cir::Chunk& chunk, cir::StringRef ref,
                                std::uint32_t length) {
    const std::string_view whole = chunk.strings.at(ref);
    return length < whole.size() ? whole.substr(0, length) : whole;
}

Ctx Analyzer::contextOf(const DeclInfo& info) const {
    const cir::Module& source = *modules[info.module].cir;
    const cir::Decl& decl = source.decls[info.index];
    Ctx ctx;
    ctx.module = info.module;
    ctx.chunk_index = decl.chunk_index;
    ctx.chunk = &source.chunks[decl.chunk_index];
    return ctx;
}

TypeId Analyzer::builtinType(std::string_view name) const {
    // The pool methods intern on first use, so they are not const.
    auto& mutable_pool = const_cast<InternPool&>(pool);
    if (name == "void") {
        return mutable_pool.void_type();
    }
    if (name == "bool") {
        return mutable_pool.bool_type();
    }
    if (name == "char") {
        return mutable_pool.char_type();
    }
    if (name == "str") {
        return mutable_pool.string_type();
    }
    if (name == "usize") {
        return mutable_pool.size_type(false);
    }
    if (name == "isize") {
        return mutable_pool.size_type(true);
    }
    if (name == "f32") {
        return mutable_pool.float_type(32);
    }
    if (name == "f64") {
        return mutable_pool.float_type(64);
    }
    if (name.size() >= 2 && (name[0] == 'i' || name[0] == 'u')) {
        const std::string_view digits = name.substr(1);
        if (digits == "8" || digits == "16" || digits == "32" ||
            digits == "64") {
            return mutable_pool.int_type(
                static_cast<unsigned>(std::stoul(std::string(digits))),
                name[0] == 'i');
        }
    }
    return 0;
}

// -----------------------------------------------------------------------
// Collecting declarations
// -----------------------------------------------------------------------
std::string Analyzer::receiverOwner(const cir::Chunk& chunk) const {
    const cir::Ref fn = functionInst(chunk);
    if (fn == cir::VOID_REF) {
        return {};
    }
    const auto params = cir::viewFunctionParams(chunk, fn);
    if (params.empty() || !cir::isInstruction(params[0]) ||
        params[0] >= chunk.op.size()) {
        return {};
    }
    cir::Ref type = chunk.data[params[0]].b;
    for (int depth = 0;
         depth < 8 && cir::isInstruction(type) && type < chunk.op.size();
         ++depth) {
        switch (chunk.op[type]) {
            case cir::Op::PtrType:
            case cir::Op::ConstPtrType:
            case cir::Op::RefType:
            case cir::Op::RefMutType:
                type = chunk.data[type].a;
                break;
            case cir::Op::TypeName:
                return std::string(chunk.strings.at(chunk.data[type].a));
            default:
                return {};
        }
    }
    return {};
}

void Analyzer::registerDecls(std::uint32_t module) {
    const cir::Module& source = *modules[module].cir;
    const bool multi = modules.size() > 1;
    for (std::uint32_t index = 0; index < source.decls.size(); ++index) {
        const cir::Decl& decl = source.decls[index];
        DeclInfo info;
        info.module = module;
        info.index = index;
        if (decl.chunk_index >= source.chunks.size()) {
            info.sig = info.body = State::Failed;
            info.ignored = true;
            decls.push_back(std::move(info));
            continue;
        }
        std::string owner = decl.owner;
        if (owner.empty() && decl.has_receiver &&
            decl.kind == cir::DeclKind::Function) {
            owner = receiverOwner(source.chunks[decl.chunk_index]);
        }
        info.key = owner.empty() ? decl.name : owner + "::" + decl.name;
        info.qualified =
            multi ? modules[module].name + "::" + info.key : info.key;
        decls.push_back(std::move(info));
    }
}

std::uint32_t Analyzer::findKey(std::uint32_t module,
                                std::string_view key) const {
    if (module >= m_by_key.size()) {
        return air::c_no_id;
    }
    const auto found = m_by_key[module].find(std::string(key));
    return found == m_by_key[module].end() ? air::c_no_id : found->second;
}

void Analyzer::collect() {
    m_by_key.assign(modules.size(), {});
    m_imports.assign(modules.size(), {});
    std::vector<std::uint32_t> first_decl(modules.size() + 1, 0);
    for (std::uint32_t module = 0; module < modules.size(); ++module) {
        first_decl[module] = static_cast<std::uint32_t>(decls.size());
        registerDecls(module);
    }
    first_decl[modules.size()] = static_cast<std::uint32_t>(decls.size());

    const auto is_forward = [this](const DeclInfo& info) {
        const cir::Module& source = *modules[info.module].cir;
        const cir::Decl& decl = source.decls[info.index];
        if (decl.kind != cir::DeclKind::Function || decl.is_extern) {
            return false;
        }
        const cir::Chunk& chunk = source.chunks[decl.chunk_index];
        const cir::Ref fn = functionInst(chunk);
        return fn != cir::VOID_REF &&
               cir::viewFunction(chunk, fn).body == cir::VOID_REF;
    };

    // Imports.
    for (std::uint32_t module = 0; module < modules.size(); ++module) {
        for (const cir::Import& import : modules[module].cir->imports) {
            ImportInfo info;
            std::string path = import.name;
            const std::size_t selection = path.find("::{");
            if (selection != std::string::npos) {
                std::string list = path.substr(selection + 3);
                if (!list.empty() && list.back() == '}') {
                    list.pop_back();
                }
                info.symbols = splitList(list);
                path.erase(selection);
            }
            if (path.starts_with("::")) {
                path.erase(0, 2);
            }
            info.name = path;
            for (std::uint32_t other = 0; other < modules.size(); ++other) {
                if (modules[other].name == path ||
                    modules[other].name == lastComponent(path)) {
                    info.target = other;
                    info.resolved = true;
                    break;
                }
            }
            if (!info.resolved) {
                error(DiagID::err_unresolved_import, Pos{module, cir::NO_DECL},
                      import.name);
            }
            m_imports[module].push_back(std::move(info));
        }
    }

    // Names, forward declarations, and duplicates.
    for (std::uint32_t index = 0; index < decls.size(); ++index) {
        DeclInfo& info = decls[index];
        if (info.ignored) {
            continue;
        }
        const cir::Decl& decl = modules[info.module].cir->decls[info.index];
        if (decl.kind == cir::DeclKind::Comptime ||
            decl.kind == cir::DeclKind::Test || info.key.empty()) {
            continue;
        }
        auto& names = m_by_key[info.module];
        const auto found = names.find(info.key);
        if (found == names.end()) {
            names.emplace(info.key, index);
            continue;
        }
        DeclInfo& previous = decls[found->second];
        const bool previous_forward = is_forward(previous);
        const bool current_forward = is_forward(info);
        const Pos where{
            info.module, decl.chunk_index,
            static_cast<cir::Ref>(
                modules[info.module].cir->chunks[decl.chunk_index].op.size() -
                1)};
        if (current_forward) {
            info.ignored = true;
        } else if (previous_forward) {
            previous.ignored = true;
            found->second = index;
        } else {
            error(DiagID::err_redefinition, where, info.key);
            info.sig = info.body = State::Failed;
            info.ignored = true;
        }
    }

    // AIR entities. Their indices stay fixed from here on.
    for (std::uint32_t index = 0; index < decls.size(); ++index) {
        DeclInfo& info = decls[index];
        if (info.ignored) {
            continue;
        }
        const cir::Decl& decl = modules[info.module].cir->decls[info.index];
        if (decl.kind == cir::DeclKind::Function) {
            air::Function function;
            function.name = info.qualified;
            function.is_extern = decl.is_extern;
            function.is_export = decl.is_export;
            function.module = info.module;
            function.decl = info.index;
            info.air = static_cast<std::uint32_t>(out.functions.size());
            function_decl.push_back(index);
            out.functions.push_back(std::move(function));
        } else if (decl.kind == cir::DeclKind::Global) {
            air::Global global;
            global.name = info.qualified;
            global.is_export = decl.is_export;
            global.module = info.module;
            global.decl = info.index;
            info.air = static_cast<std::uint32_t>(out.globals.size());
            out.globals.push_back(std::move(global));
        }
    }
}

// -----------------------------------------------------------------------
// Names
// -----------------------------------------------------------------------
Entity Analyzer::lookupIn(std::uint32_t from, std::uint32_t module,
                          std::string_view name) const {
    Entity entity;
    const std::uint32_t found = findKey(module, name);
    if (found == air::c_no_id) {
        return entity;
    }
    entity.kind = Entity::Kind::Decl;
    entity.decl = found;
    entity.module = module;
    const cir::Decl& decl =
        modules[decls[found].module].cir->decls[decls[found].index];
    entity.is_private = module != from && !decl.is_export;
    return entity;
}

Entity Analyzer::lookup(std::uint32_t module, std::string_view path) const {
    if (const Entity local = lookupIn(module, module, path);
        local.kind != Entity::Kind::None) {
        return local;
    }
    if (path.find("::") == std::string_view::npos) {
        for (const ImportInfo& import : m_imports[module]) {
            if (import.resolved &&
                std::ranges::find(import.symbols, std::string(path)) !=
                    import.symbols.end()) {
                if (const Entity found = lookupIn(module, import.target, path);
                    found.kind != Entity::Kind::None) {
                    return found;
                }
            }
        }
    }
    const std::size_t split = path.find("::");
    const std::string_view head =
        split == std::string_view::npos ? path : path.substr(0, split);
    const std::string_view rest = split == std::string_view::npos
                                      ? std::string_view{}
                                      : path.substr(split + 2);
    for (const ImportInfo& import : m_imports[module]) {
        if (!import.resolved ||
            (import.name != head && lastComponent(import.name) != head)) {
            continue;
        }
        Entity found;
        if (rest.empty()) {
            found.kind = Entity::Kind::Module;
            found.module = import.target;
            return found;
        }
        found = lookupIn(module, import.target, rest);
        if (found.kind != Entity::Kind::None) {
            return found;
        }
    }
    if (path == "assert") {
        Entity builtin;
        builtin.kind = Entity::Kind::Builtin;
        return builtin;
    }
    return {};
}

Entity Analyzer::lookupMember(TypeId type, std::string_view name) const {
    const std::uint32_t owner = structDecl(type);
    if (owner == air::c_no_id) {
        return {};
    }
    const std::string key = decls[owner].key + "::" + std::string(name);
    return lookupIn(decls[owner].module, decls[owner].module, key);
}

std::uint32_t Analyzer::structDecl(TypeId type) const {
    const auto found = m_struct_decl.find(type);
    return found == m_struct_decl.end() ? air::c_no_id : found->second;
}

// -----------------------------------------------------------------------
// Types
// -----------------------------------------------------------------------
TypeId Analyzer::resolveType(const Ctx& ctx, cir::Ref ref, bool allow_unsized) {
    const TypeId failure = pool.error_type();
    if (ref == cir::VOID_REF) {
        return pool.void_type();
    }
    const cir::Chunk& chunk = *ctx.chunk;
    if (!cir::isInstruction(ref) || ref >= chunk.op.size()) {
        return failure;
    }
    const cir::InstData data = chunk.data[ref];
    const Pos here = ctx.at(ref);
    switch (chunk.op[ref]) {
        case cir::Op::TypeName: {
            const std::string_view name = chunk.strings.at(data.a);
            if (const TypeId builtin = builtinType(name); builtin != 0) {
                return builtin;
            }
            if (name == "f80" || name == "f128" ||
                (name.size() > 1 && (name[0] == 'i' || name[0] == 'u') &&
                 std::ranges::all_of(name.substr(1), [](char ch) {
                     return ch >= '0' && ch <= '9';
                 }))) {
                unsupported(here, "the type '" + std::string(name) +
                                      "' is not supported");
                return failure;
            }
            const Entity entity = lookup(ctx.module, name);
            if (entity.kind != Entity::Kind::Decl) {
                error(DiagID::err_undeclared_identifier, here,
                      std::string(name));
                return failure;
            }
            if (entity.is_private) {
                error(DiagID::err_invalid_operation, here,
                      "'" + std::string(name) + "' is not public");
                return failure;
            }
            const DeclInfo& target = decls[entity.decl];
            if (modules[target.module].cir->decls[target.index].kind !=
                cir::DeclKind::Type) {
                error(DiagID::err_invalid_operation, here,
                      "'" + std::string(name) + "' is not a type");
                return failure;
            }
            return resolve(entity.decl, here) ? decls[entity.decl].type
                                              : failure;
        }
        case cir::Op::PtrType:
        case cir::Op::ConstPtrType:
        case cir::Op::RefType:
        case cir::Op::RefMutType: {
            const TypeId pointee = resolveType(ctx, data.a, true);
            if (pointee == failure) {
                return failure;
            }
            switch (chunk.op[ref]) {
                case cir::Op::PtrType:
                    return pool.pointer(pointee, true);
                case cir::Op::ConstPtrType:
                    return pool.pointer(pointee, false);
                case cir::Op::RefType:
                    return pool.reference(pointee, false);
                default:
                    return pool.reference(pointee, true);
            }
        }
        case cir::Op::ArrayType: {
            const TypeId element = resolveType(ctx, data.a, false);
            if (element == failure) {
                return failure;
            }
            if (pool.type(element).key.tag == TypeTag::Void ||
                pool.type(element).key.tag == TypeTag::Slice) {
                error(DiagID::err_invalid_operation, here,
                      "an array cannot hold elements of type '" +
                          name(element) + "'");
                return failure;
            }
            if (data.b == cir::ZERO_REF) {
                if (!allow_unsized) {
                    error(DiagID::err_invalid_operation, here,
                          "a slice must be behind a reference or pointer");
                    return failure;
                }
                return pool.slice(element);
            }
            const ConstResult length =
                evalExpr(ctx, data.b, pool.size_type(false));
            if (!length.ok) {
                return failure;
            }
            const std::uint64_t count = pool.value(length.value).key.bits;
            if (count > (std::uint64_t{1} << 31U)) {
                error(DiagID::err_out_of_range, here, std::to_string(count),
                      "array length");
                return failure;
            }
            return pool.array(element, count);
        }
        case cir::Op::FnType: {
            std::vector<TypeId> params;
            for (const cir::Ref param : cir::viewRefList(chunk, data.b)) {
                const TypeId type = resolveType(ctx, param, false);
                if (type == failure) {
                    return failure;
                }
                params.push_back(type);
            }
            const TypeId result = resolveType(ctx, data.a, false);
            return result == failure ? failure
                                     : pool.function(std::move(params), result);
        }
        case cir::Op::Unsupported:
            unsupported(here, text(chunk, data.a, data.b));
            return failure;
        default:
            error(DiagID::err_invalid_operation, here, "expected a type");
            return failure;
    }
}

// -----------------------------------------------------------------------
// Declarations
// -----------------------------------------------------------------------
bool Analyzer::resolve(std::uint32_t index, const Pos& from) {
    DeclInfo& info = decls[index];
    if (info.sig == State::Done) {
        return true;
    }
    if (info.sig == State::Failed) {
        return false;
    }
    const cir::Module& source = *modules[info.module].cir;
    const cir::Decl& decl = source.decls[info.index];
    const cir::Chunk& chunk = source.chunks[decl.chunk_index];
    const bool is_struct =
        !chunk.op.empty() && chunk.op.back() == cir::Op::StructType;
    if (info.sig == State::Resolving) {
        if (is_struct) {
            return true;  // Pointers may name a struct that is being defined.
        }
        error(DiagID::err_dependency_loop, from, info.key);
        return false;
    }

    info.sig = State::Resolving;
    bool ok = false;
    const cir::Ref last = chunk.op.empty()
                              ? cir::VOID_REF
                              : static_cast<cir::Ref>(chunk.op.size() - 1);
    if (!chunk.op.empty() && chunk.op.back() == cir::Op::Unsupported) {
        unsupported(Pos{info.module, decl.chunk_index, last},
                    text(chunk, chunk.data[last].a, chunk.data[last].b));
    } else if (decl.kind == cir::DeclKind::Type) {
        ok = is_struct ? resolveStruct(index) : resolveAlias(index);
    } else if (decl.kind == cir::DeclKind::Function) {
        ok = resolveFunction(index);
    } else if (decl.kind == cir::DeclKind::Global) {
        ok = resolveGlobal(index);
    }
    decls[index].sig = ok ? State::Done : State::Failed;
    return ok;
}

bool Analyzer::containsByValue(TypeId type, TypeId target, int depth) const {
    if (depth > 64) {
        return true;
    }
    const TypeKey& key = pool.type(type).key;
    if (key.tag == TypeTag::Array) {
        return containsByValue(key.element, target, depth + 1);
    }
    if (key.tag != TypeTag::Struct) {
        return false;
    }
    if (type == target && depth > 0) {
        return true;
    }
    return std::ranges::any_of(pool.fields(type), [&](const auto& field) {
        return containsByValue(field.type, target, depth + 1);
    });
}

bool Analyzer::resolveStruct(std::uint32_t index) {
    DeclInfo& info = decls[index];
    const Ctx ctx = contextOf(info);
    const cir::Chunk& chunk = *ctx.chunk;
    const auto inst = static_cast<cir::Ref>(chunk.op.size() - 1);
    const cir::StructTypeView view = cir::viewStructType(chunk, inst);

    const TypeId type = pool.struct_type(info.qualified);
    info.type = type;
    m_struct_decl[type] = index;

    std::vector<support::StructField> fields;
    bool ok = true;
    for (std::size_t at = 0; at + 2 < view.fields.size(); at += 3) {
        const std::string_view field_name = chunk.strings.at(view.fields[at]);
        const TypeId field_type = resolveType(ctx, view.fields[at + 1], false);
        if (field_type == pool.error_type()) {
            ok = false;
            continue;
        }
        if (pool.type(field_type).key.tag == TypeTag::Void) {
            error(DiagID::err_invalid_operation, ctx.at(view.fields[at + 1]),
                  "field '" + std::string(field_name) + "' cannot be void");
            ok = false;
            continue;
        }
        const support::StringId id = pool.intern_string(field_name);
        if (std::ranges::any_of(fields, [&](const support::StructField& other) {
                return other.name == id;
            })) {
            error(DiagID::err_redefinition, ctx.at(view.fields[at + 1]),
                  std::string(field_name));
            ok = false;
            continue;
        }
        support::StructField field;
        field.name = id;
        field.type = field_type;
        fields.push_back(field);
    }
    pool.define_struct(info.qualified, std::move(fields));
    if (ok && containsByValue(type, type, 0)) {
        error(DiagID::err_invalid_operation, ctx.at(inst),
              "struct '" + info.key + "' contains itself and has no size");
        ok = false;
    }
    return ok;
}

bool Analyzer::resolveAlias(std::uint32_t index) {
    DeclInfo& info = decls[index];
    const Ctx ctx = contextOf(info);
    const auto inst = static_cast<cir::Ref>(ctx.chunk->op.size() - 1);
    const TypeId type = resolveType(ctx, ctx.chunk->data[inst].a, false);
    if (type == pool.error_type()) {
        return false;
    }
    decls[index].type = type;
    return true;
}

bool Analyzer::resolveFunction(std::uint32_t index) {
    DeclInfo& info = decls[index];
    const Ctx ctx = contextOf(info);
    const cir::Chunk& chunk = *ctx.chunk;
    const cir::Ref fn = functionInst(chunk);
    if (fn == cir::VOID_REF) {
        return false;
    }
    const cir::FunctionView view = cir::viewFunction(chunk, fn);
    std::vector<TypeId> params;
    std::vector<std::string_view> names;
    bool ok = true;
    for (const cir::Ref param : cir::viewFunctionParams(chunk, fn)) {
        if (!cir::isInstruction(param) || param >= chunk.op.size()) {
            ok = false;
            continue;
        }
        const std::string_view param_name =
            chunk.strings.at(chunk.data[param].a);
        const cir::Ref type_ref = chunk.data[param].b;
        if (type_ref == cir::VOID_REF) {
            error(DiagID::err_invalid_operation, ctx.at(param),
                  "parameter '" + std::string(param_name) + "' needs a type");
            ok = false;
            continue;
        }
        const TypeId type = resolveType(ctx, type_ref, false);
        if (type == pool.error_type()) {
            ok = false;
            continue;
        }
        if (pool.type(type).key.tag == TypeTag::Void) {
            error(DiagID::err_invalid_operation, ctx.at(param),
                  "parameter '" + std::string(param_name) + "' cannot be void");
            ok = false;
            continue;
        }
        if (!param_name.empty() &&
            std::ranges::find(names, param_name) != names.end()) {
            error(DiagID::err_redefinition, ctx.at(param),
                  std::string(param_name));
            ok = false;
        }
        names.push_back(param_name);
        params.push_back(type);
    }
    const TypeId result = resolveType(ctx, view.ret_type, false);
    if (result == pool.error_type()) {
        ok = false;
    }
    if (!ok) {
        return false;
    }
    const TypeId type = pool.function(std::move(params), result);
    decls[index].type = type;
    out.functions[decls[index].air].type = type;
    return true;
}

bool Analyzer::resolveGlobal(std::uint32_t index) {
    DeclInfo& info = decls[index];
    const Ctx ctx = contextOf(info);
    const cir::Chunk& chunk = *ctx.chunk;

    // The declaration is the last `Alloca`, optionally followed by its
    // initializing `Store`.
    cir::Ref alloca = cir::VOID_REF;
    cir::Ref init = cir::VOID_REF;
    if (!chunk.op.empty() && chunk.op.back() == cir::Op::Store) {
        alloca = chunk.data.back().a;
        init = chunk.data.back().b;
    } else if (!chunk.op.empty() && chunk.op.back() == cir::Op::Alloca) {
        alloca = static_cast<cir::Ref>(chunk.op.size() - 1);
    }
    if (!cir::isInstruction(alloca) || alloca >= chunk.op.size() ||
        chunk.op[alloca] != cir::Op::Alloca) {
        error(DiagID::err_invalid_operation, ctx.at(alloca),
              "malformed global declaration");
        return false;
    }
    const cir::AllocaView view = cir::viewAlloca(chunk, alloca);
    const bool is_const = (view.flags & cir::ALLOCA_CONST) != 0;
    const bool is_mutable = (view.flags & cir::ALLOCA_MUTABLE) != 0;

    TypeId declared = 0;
    bool infer_length = false;
    if (view.type != cir::VOID_REF) {
        if (chunk.op[view.type] == cir::Op::ArrayType &&
            chunk.data[view.type].b == cir::ZERO_REF && init != cir::VOID_REF) {
            infer_length = true;
            const TypeId element = resolveType(ctx, chunk.data[view.type].a);
            declared =
                element == pool.error_type() ? element : pool.slice(element);
        } else {
            declared = resolveType(ctx, view.type, false);
        }
        if (declared == pool.error_type()) {
            return false;
        }
    }

    TypeId type = declared;
    ValueId value = 0;
    if (init != cir::VOID_REF) {
        // An unsized array declaration takes its length from the value.
        ConstResult result = evalExpr(ctx, init, declared);
        if (!result.ok) {
            return false;
        }
        if (infer_length) {
            const TypeKey& got = pool.type(result.type).key;
            if (got.tag != TypeTag::Array ||
                got.element != pool.type(declared).key.element) {
                error(DiagID::err_type_mismatch, ctx.at(init), name(declared),
                      name(result.type));
                return false;
            }
        }
        type = infer_length || declared == 0 ? result.type : declared;
        value = result.value;
        const TypeTag tag = pool.type(type).key.tag;
        if ((tag == TypeTag::ComptimeInt || tag == TypeTag::ComptimeFloat) &&
            !is_const) {
            // A variable needs a runtime type.
            type = tag == TypeTag::ComptimeInt ? pool.int_type(32, true)
                                               : pool.float_type(64);
            const ConstResult fixed = evalExpr(ctx, init, type);
            if (!fixed.ok) {
                return false;
            }
            value = fixed.value;
        }
    } else if (is_const) {
        error(DiagID::err_invalid_operation, ctx.at(alloca),
              "constant '" + info.key + "' needs a value");
        return false;
    } else if (declared == 0) {
        error(DiagID::err_invalid_operation, ctx.at(alloca),
              "cannot infer the type of '" + info.key + "'");
        return false;
    } else {
        value = zeroValue(type);
        if (value == 0) {
            error(DiagID::err_invalid_operation, ctx.at(alloca),
                  "'" + info.key + "' of type '" + name(type) +
                      "' needs an initial value");
            return false;
        }
    }

    const TypeTag tag = pool.type(type).key.tag;
    if (tag == TypeTag::Void || tag == TypeTag::Null) {
        error(DiagID::err_invalid_operation, ctx.at(alloca),
              "'" + info.key + "' cannot have type '" + name(type) + "'");
        return false;
    }
    decls[index].type = type;
    decls[index].value = value;
    decls[index].is_mutable = !is_const && is_mutable;
    air::Global& global = out.globals[decls[index].air];
    global.type = type;
    global.init = value;
    global.is_mutable = decls[index].is_mutable;
    return true;
}

ValueId Analyzer::zeroValue(TypeId type) {
    const TypeKey& key = pool.type(type).key;
    switch (key.tag) {
        case TypeTag::Int:
            return pool.intern_int(0, type);
        case TypeTag::UInt:
            return pool.intern_uint(0, type);
        case TypeTag::Float:
            return pool.intern_float(0.0, type);
        case TypeTag::Bool:
            return pool.intern_bool(false);
        case TypeTag::Char:
            return pool.intern_char(0, type);
        case TypeTag::String:
            return pool.intern_string_value("", type);
        case TypeTag::Pointer:
            return pool.intern_null(type);
        case TypeTag::Array: {
            if (key.length > (std::uint64_t{1} << 20U)) {
                return 0;
            }
            const ValueId element = zeroValue(key.element);
            if (element == 0 && key.length != 0) {
                return 0;
            }
            return pool.intern_aggregate(
                std::vector<ValueId>(static_cast<std::size_t>(key.length),
                                     element),
                type);
        }
        case TypeTag::Struct: {
            const auto* defaults = structDefaults(type, Pos{});
            if (defaults == nullptr) {
                return 0;
            }
            std::vector<ValueId> elements;
            const auto& fields = pool.fields(type);
            for (std::size_t index = 0; index < fields.size(); ++index) {
                const ValueId value = (*defaults)[index] != 0
                                          ? (*defaults)[index]
                                          : zeroValue(fields[index].type);
                if (value == 0) {
                    return 0;
                }
                elements.push_back(value);
            }
            return pool.intern_aggregate(std::move(elements), type);
        }
        default:
            return 0;
    }
}

const std::vector<ValueId>* Analyzer::structDefaults(TypeId type,
                                                     const Pos& from) {
    const std::uint32_t index = structDecl(type);
    if (index == air::c_no_id) {
        return nullptr;
    }
    DeclInfo& info = decls[index];
    if (info.defaults == State::Done) {
        return &info.field_defaults;
    }
    if (info.defaults == State::Failed) {
        return nullptr;
    }
    if (info.defaults == State::Resolving) {
        error(DiagID::err_dependency_loop, from,
              "default values of " + info.key);
        return nullptr;
    }
    if (info.sig == State::Failed) {
        return nullptr;
    }
    info.defaults = State::Resolving;
    const Ctx ctx = contextOf(info);
    const auto inst = static_cast<cir::Ref>(ctx.chunk->op.size() - 1);
    const cir::StructTypeView view = cir::viewStructType(*ctx.chunk, inst);
    const auto& fields = pool.fields(type);
    std::vector<ValueId> values(fields.size(), 0);
    bool ok = true;
    for (std::size_t field = 0, at = 0;
         field < fields.size() && at + 2 < view.fields.size();
         ++field, at += 3) {
        const cir::Ref value_ref = view.fields[at + 2];
        if (value_ref == cir::VOID_REF) {
            continue;
        }
        const ConstResult result = evalExpr(ctx, value_ref, fields[field].type);
        if (result.ok) {
            values[field] = result.value;
        } else {
            ok = false;
        }
    }
    decls[index].field_defaults = std::move(values);
    decls[index].defaults = ok ? State::Done : State::Failed;
    return ok ? &decls[index].field_defaults : nullptr;
}

const air::Body* Analyzer::functionBody(std::uint32_t function,
                                        const Pos& from) {
    if (function >= function_decl.size()) {
        return nullptr;
    }
    const std::uint32_t index = function_decl[function];
    DeclInfo& info = decls[index];
    if (info.body == State::Done) {
        return &out.functions[function].body;
    }
    if (info.body == State::Failed) {
        return nullptr;
    }
    if (info.body == State::Resolving) {
        error(DiagID::err_dependency_loop, from, info.qualified);
        return nullptr;
    }
    if (!resolve(index, from)) {
        decls[index].body = State::Failed;
        return nullptr;
    }
    decls[index].body = State::Resolving;
    const bool ok = buildFunction(index);
    decls[index].body = ok ? State::Done : State::Failed;
    return ok ? &out.functions[function].body : nullptr;
}

// -----------------------------------------------------------------------
// The program
// -----------------------------------------------------------------------
void Analyzer::sweep() {
    for (std::uint32_t index = 0; index < decls.size(); ++index) {
        if (decls[index].ignored) {
            continue;
        }
        const cir::Module& source = *modules[decls[index].module].cir;
        const cir::Decl& decl = source.decls[decls[index].index];
        const cir::Chunk& chunk = source.chunks[decl.chunk_index];
        const Pos where{decls[index].module, decl.chunk_index,
                        chunk.op.empty()
                            ? cir::VOID_REF
                            : static_cast<cir::Ref>(chunk.op.size() - 1)};
        switch (decl.kind) {
            case cir::DeclKind::Type:
                if (resolve(index, where) && decls[index].type != 0 &&
                    pool.type(decls[index].type).key.tag == TypeTag::Struct) {
                    (void)structDefaults(decls[index].type, where);
                }
                break;
            case cir::DeclKind::Global:
                (void)resolve(index, where);
                break;
            case cir::DeclKind::Function: {
                if (!resolve(index, where)) {
                    break;
                }
                const cir::Ref fn = functionInst(chunk);
                if (cir::viewFunction(chunk, fn).body == cir::VOID_REF) {
                    if (!decl.is_extern) {
                        error(DiagID::err_invalid_operation, where,
                              "function '" + decls[index].key +
                                  "' is declared but never defined");
                    }
                    break;
                }
                (void)functionBody(decls[index].air, where);
                break;
            }
            case cir::DeclKind::Comptime: {
                if (chunk.op.empty()) {
                    break;
                }
                if (chunk.op.back() == cir::Op::Unsupported) {
                    unsupported(where, text(chunk, chunk.data.back().a,
                                            chunk.data.back().b));
                } else if (chunk.op.back() == cir::Op::Comptime) {
                    Ctx ctx;
                    ctx.module = decls[index].module;
                    ctx.chunk_index = decl.chunk_index;
                    ctx.chunk = &chunk;
                    (void)evalComptime(ctx, where.ref, nullptr);
                }
                break;
            }
            case cir::DeclKind::Test:
                break;
        }
    }
}

Result Analyzer::run() {
    collect();
    sweep();
    std::ranges::stable_sort(diagnostics, [](const Diagnostic& a,
                                             const Diagnostic& b) {
        return a.module != b.module ? a.module < b.module : a.offset < b.offset;
    });
    Result result;
    result.module = std::move(out);
    result.diagnostics = std::move(diagnostics);
    return result;
}

Result analyze(std::span<const SourceModule> modules, InternPool& pool,
               const Options& options) {
    Analyzer analyzer(modules, pool, options);
    return analyzer.run();
}

}  // namespace cora::sema
