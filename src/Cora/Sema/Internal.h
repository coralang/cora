/**
 * @file Internal.h
 * @brief Declares the analyzer shared by the Sema translation units.
 *
 * This header is private to the library: the public interface is
 * `Cora/Sema/Sema.h`.
 */
#ifndef CORA_SEMA_INTERNAL_H
#define CORA_SEMA_INTERNAL_H

#include <Cora/CIR/Views.h>
#include <Cora/Sema/Sema.h>

#include "Arith.h"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cora::sema {

using support::InternPool;
using support::TypeId;
using support::TypeKey;
using support::TypeTag;
using support::ValueId;
using support::ValueTag;

class BodyBuilder;

/// @brief Where a diagnostic points: an instruction of one chunk.
struct Pos {
    std::uint32_t module = 0;            ///< Source module.
    std::uint32_t chunk = cir::NO_DECL;  ///< Chunk index, or `NO_DECL`.
    cir::Ref ref = cir::VOID_REF;        ///< Instruction, or `VOID_REF`.
};

/// @brief A chunk being analyzed.
struct Ctx {
    std::uint32_t module = 0;           ///< Source module.
    std::uint32_t chunk_index = 0;      ///< Index in the module's chunks.
    const cir::Chunk* chunk = nullptr;  ///< The chunk.

    /// @brief Returns a position for `ref`.
    [[nodiscard]] Pos at(cir::Ref ref) const noexcept {
        return Pos{module, chunk_index, ref};
    }
};

/// @brief Progress of resolving one declaration.
enum class State : std::uint8_t {
    Unresolved,  ///< Not looked at yet.
    Resolving,   ///< In progress; meeting it again means a loop.
    Done,        ///< Finished successfully.
    Failed,      ///< Finished with errors.
};

/// @brief What the analyzer knows about one top-level declaration.
struct DeclInfo {
    std::uint32_t module = 0;  ///< Source module.
    std::uint32_t index = 0;   ///< Index in that module's `decls`.
    std::string key;           ///< `Owner::name` or `name`.
    std::string qualified;     ///< Name used in AIR and messages.
    bool ignored = false;      ///< A forward declaration with a definition.
    State sig = State::Unresolved;       ///< Type, signature, or value.
    State body = State::Unresolved;      ///< Function body.
    State defaults = State::Unresolved;  ///< Struct field defaults.
    TypeId type = 0;                   ///< Type, function type, or value type.
    std::uint32_t air = air::c_no_id;  ///< Function or global index.
    ValueId value = 0;                 ///< Initial value of a global.
    bool is_mutable = false;           ///< Mutable global.
    std::vector<ValueId> field_defaults;  ///< Per field; 0 when absent.
};

/// @brief Result of looking a name up.
struct Entity {
    enum class Kind : std::uint8_t {
        None,     ///< Not found.
        Decl,     ///< A declaration; see `decl`.
        Module,   ///< A module; see `module`.
        Builtin,  ///< A built-in function such as `assert`.
    };
    Kind kind = Kind::None;    ///< What was found.
    std::uint32_t decl = 0;    ///< Index into `Analyzer::decls`.
    std::uint32_t module = 0;  ///< Module index.
    bool is_private = false;   ///< Found, but not visible.
};

/// @brief A compile-time value and its type.
struct ConstResult {
    bool ok = false;    ///< False after an error was reported.
    TypeId type = 0;    ///< Type; `ComptimeInt`/`ComptimeFloat` allowed.
    ValueId value = 0;  ///< Value; 0 for `void`.
};

/// @brief Failure of the interpreter.
struct CtError {
    std::string message;                    ///< Text.
    std::uint32_t function = air::c_no_id;  ///< Function being run, if any.
    cir::Ref src = cir::VOID_REF;           ///< Instruction of that function.
};

/// @brief Result of interpreting a body.
struct CtOutcome {
    bool ok = false;    ///< True when `value` is valid.
    ValueId value = 0;  ///< Value of local 0 (0 for void).
    CtError error;      ///< Failure details.
};

/**
 * @brief The whole-program analysis state.
 */
class Analyzer {
   public:
    Analyzer(std::span<const SourceModule> modules, InternPool& pool,
             const Options& options);

    /// @brief Analyzes everything and returns the result.
    [[nodiscard]] Result run();

    // ---- diagnostics ---------------------------------------------------
    /// @brief Returns the number of errors reported so far.
    [[nodiscard]] std::size_t errorCount() const;
    /// @brief Records a diagnostic with a formatted message.
    void report(diag::DiagID id, const Pos& pos, std::string message);
    /// @brief Formats and records a diagnostic.
    template <typename... Args>
    void error(diag::DiagID id, const Pos& pos, Args&&... args) {
        report(id, pos, diag::format_diag(id, std::forward<Args>(args)...));
    }
    /// @brief Reports a construct that is not supported yet.
    void unsupported(const Pos& pos, std::string_view what);

    // ---- names ----------------------------------------------------------
    /// @brief Looks up `path` as written in module `module`.
    [[nodiscard]] Entity lookup(std::uint32_t module,
                                std::string_view path) const;
    /// @brief Looks up `name` inside another module (`mod::name`).
    [[nodiscard]] Entity lookupIn(std::uint32_t from, std::uint32_t module,
                                  std::string_view name) const;
    /// @brief Looks up a member of a struct (`Type::name`).
    [[nodiscard]] Entity lookupMember(TypeId type, std::string_view name) const;
    /// @brief Returns the declaration index of a struct type, or `c_no_id`.
    [[nodiscard]] std::uint32_t structDecl(TypeId type) const;

    // ---- declarations ---------------------------------------------------
    /// @brief Resolves a type, signature, or global; false on failure.
    bool resolve(std::uint32_t decl, const Pos& from);
    /// @brief Returns the context of a declaration's chunk.
    [[nodiscard]] Ctx contextOf(const DeclInfo& info) const;
    /// @brief Resolves a type written in `ctx`.
    TypeId resolveType(const Ctx& ctx, cir::Ref ref,
                       bool allow_unsized = false);
    /// @brief Returns the built-in type named `name`, or 0.
    [[nodiscard]] TypeId builtinType(std::string_view name) const;
    /// @brief Returns the field defaults of a struct, evaluating them.
    const std::vector<ValueId>* structDefaults(TypeId type, const Pos& from);
    /// @brief Returns the analyzed body of a function, or null.
    const air::Body* functionBody(std::uint32_t function, const Pos& from);
    /// @brief Returns a zero value of `type`, or 0 when there is none.
    ValueId zeroValue(TypeId type);

    // ---- evaluation (Body.cpp, Interp.cpp) ----------------------------
    /// @brief Evaluates an expression of `ctx` at compile time.
    ConstResult evalExpr(const Ctx& ctx, cir::Ref expr, TypeId expected,
                         BodyBuilder* parent = nullptr);
    /// @brief Evaluates a `Comptime` instruction.
    ConstResult evalComptime(const Ctx& ctx, cir::Ref inst,
                             BodyBuilder* parent);
    /// @brief Builds the body of a function declaration.
    bool buildFunction(std::uint32_t decl);
    /// @brief Runs `body` and returns the value of its result local.
    CtOutcome interpret(const air::Body& body, TypeId result_type,
                        const Pos& at);
    /// @brief Reports an interpreter failure at `fallback`.
    void reportCtError(const CtError& failure, const Pos& fallback);

    // ---- helpers ----------------------------------------------------------
    /// @brief Returns the integer type description of `type`.
    [[nodiscard]] std::optional<IntType> intType(TypeId type) const;
    /// @brief Describes `type` for messages.
    [[nodiscard]] std::string name(TypeId type) const {
        return pool.describe(type);
    }
    /// @brief Returns the `Function` instruction of a chunk, or `VOID_REF`.
    [[nodiscard]] static cir::Ref functionInst(const cir::Chunk& chunk);
    /// @brief Returns the string a chunk-local reference names.
    [[nodiscard]] static std::string_view text(const cir::Chunk& chunk,
                                               cir::StringRef ref,
                                               std::uint32_t length);

    InternPool& pool;                          ///< Types, values, and names.
    const Options& options;                    ///< Compile-time limits.
    std::span<const SourceModule> modules;     ///< Input.
    air::Module out;                           ///< Output program.
    std::vector<DeclInfo> decls;               ///< Every declaration.
    std::vector<std::uint32_t> function_decl;  ///< AIR function -> decl.
    std::vector<Diagnostic> diagnostics;       ///< Collected output.
    std::uint32_t comptime_depth = 0;          ///< Active nested evaluations.

   private:
    struct ImportInfo {
        std::string name;                  ///< As written.
        std::uint32_t target = 0;          ///< Module index.
        bool resolved = false;             ///< True when a module matched.
        std::vector<std::string> symbols;  ///< `::{a, b}` names.
    };

    void collect();
    void registerDecls(std::uint32_t module);
    [[nodiscard]] std::string receiverOwner(const cir::Chunk& chunk) const;
    [[nodiscard]] std::uint32_t findKey(std::uint32_t module,
                                        std::string_view key) const;
    bool resolveStruct(std::uint32_t decl);
    bool resolveAlias(std::uint32_t decl);
    bool resolveFunction(std::uint32_t decl);
    bool resolveGlobal(std::uint32_t decl);
    bool containsByValue(TypeId type, TypeId target, int depth) const;
    void sweep();

    std::vector<std::unordered_map<std::string, std::uint32_t>> m_by_key;
    std::vector<std::vector<ImportInfo>> m_imports;
    std::unordered_map<TypeId, std::uint32_t> m_struct_decl;
};

}  // namespace cora::sema

#endif  // CORA_SEMA_INTERNAL_H
