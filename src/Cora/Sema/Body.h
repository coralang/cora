/**
 * @file Body.h
 * @brief Declares the builder that turns one CIR chunk into an AIR body.
 *
 * Evaluation is demand driven: block members are walked in order, and an
 * operand is analyzed the first time something uses it. That keeps the
 * order of side effects the order of the source, and makes short-circuit
 * operators and deferred blocks (which are analyzed once per exit) natural.
 */
#ifndef CORA_SEMA_BODY_H
#define CORA_SEMA_BODY_H

#include "Internal.h"
#include <span>

namespace cora::sema {

using air::BlockId;
using air::LocalId;
using air::Operand;
using air::PlaceId;

/// @brief Kind of an analyzed expression.
enum class VK : std::uint8_t {
    Poison,   ///< An error was reported; stay quiet from here on.
    Void,     ///< No value.
    Value,    ///< A typed operand.
    Int,      ///< Integer known at compile time with no type yet.
    Float,    ///< Float known at compile time with no type yet.
    Null,     ///< The `null` literal.
    Type,     ///< A type.
    Func,     ///< A function (`index` is its AIR index).
    Module,   ///< A module (`index` is its module index).
    Global,   ///< A global variable (`index` is its declaration).
    Builtin,  ///< `assert`.
};

/// @brief An analyzed expression.
struct Val {
    VK kind = VK::Poison;     ///< What it is.
    TypeId type = 0;          ///< Type; for `Type` the type it names.
    Operand operand{};        ///< For `Value`.
    ValueId known = 0;        ///< Compile-time value of a `Value`, when known.
    CInt cint{};              ///< For `Int`.
    double cfloat = 0.0;      ///< For `Float`.
    std::uint32_t index = 0;  ///< Function, module, or declaration.
};

/// @brief A memory location reached through a path of projections.
struct PlaceVal {
    bool ok = false;            ///< False when none could be formed.
    PlaceId id = air::c_no_id;  ///< The place.
    TypeId type = 0;            ///< Its type.
    bool is_mutable = false;    ///< May be written or borrowed mutably.
    std::string desc;           ///< How to call it in messages.
};

class BodyBuilder {
   public:
    /// @brief What the body is for.
    enum class Mode : std::uint8_t {
        Function,  ///< A function of the program.
        Comptime,  ///< A throw-away body run by the interpreter.
    };

    BodyBuilder(Analyzer& analyzer, const Ctx& ctx, Mode mode,
                BodyBuilder* parent);

    /// @brief Builds the body of function declaration `decl`.
    bool buildFunction(std::uint32_t decl);
    /// @brief Evaluates `expr` at compile time.
    ConstResult evalExpression(cir::Ref expr, TypeId expected);
    /// @brief Evaluates a `Comptime` instruction.
    ConstResult evalComptimeInst(cir::Ref inst);

   private:
    struct BB {
        std::vector<air::Statement> statements;
        std::vector<cir::Ref> sources;
        air::Terminator terminator;
        cir::Ref terminator_src = cir::VOID_REF;
        bool terminated = false;
        bool reachable = false;
    };
    struct Scope {
        std::vector<LocalId> live;
    };
    struct LoopInfo {
        BlockId exit = 0;
        BlockId next = 0;
        std::size_t scopes = 0;
    };
    struct AllocaInfo {
        LocalId local = air::c_no_id;  ///< `c_no_id` for compile-time bindings.
        TypeId type = 0;
        bool is_mutable = false;
        bool poisoned = false;
        bool has_value = false;  ///< `value` is the binding's constant value.
        Val value;
        std::string name;
    };
    struct Mark {
        std::size_t memo = 0;
        std::size_t places = 0;
    };

    // ---- diagnostics ------------------------------------------------------
    template <typename... Args>
    void err(diag::DiagID id, cir::Ref at, Args&&... args) {
        m_a.error(id, m_ctx.at(at), std::forward<Args>(args)...);
    }
    void unsupported(cir::Ref at, std::string_view what) {
        m_a.unsupported(m_ctx.at(at), what);
    }
    void invalid(cir::Ref at, const std::string& message) {
        err(diag::DiagID::err_invalid_operation, at, message);
    }
    void mismatch(cir::Ref at, TypeId expected, TypeId found) {
        err(diag::DiagID::err_type_mismatch, at, m_a.name(expected),
            m_a.name(found));
    }
    /// @brief Returns a poison value and remembers that the body is bad.
    Val bad() {
        m_poisoned = true;
        return Val{};
    }
    [[nodiscard]] std::string_view str(cir::StringRef ref) const {
        return m_chunk.strings.at(ref);
    }
    [[nodiscard]] bool valid(cir::Ref ref) const {
        return cir::isInstruction(ref) && ref < m_chunk.op.size();
    }
    [[nodiscard]] const TypeKey& key(TypeId type) const {
        return m_pool.type(type).key;
    }
    [[nodiscard]] TypeTag tag(TypeId type) const { return key(type).tag; }

    // ---- blocks, scopes, statements ---------------------------------------
    BlockId newBlock();
    BB& cur();
    [[nodiscard]] bool live() const {
        return m_cur != air::c_no_id && m_reachable;
    }
    void enter(BlockId block);
    void markReachable(BlockId block);
    void finish(const air::Terminator& terminator, cir::Ref src);
    void jump(BlockId target, cir::Ref src);
    BlockId splitAt(cir::Ref src);
    void emit(const air::Statement& statement, cir::Ref src);
    void pushScope() { m_scopes.emplace_back(); }
    void popScope(cir::Ref src);
    void killScopes(std::size_t down_to, cir::Ref src);
    LocalId newLocal(TypeId type, air::SymbolId name, air::LocalKind kind,
                     bool is_mutable, cir::Ref src);
    LocalId temp(TypeId type, cir::Ref src);
    LocalId borrowedTemp(TypeId type, cir::Ref src);
    LocalId declare(TypeId type, std::string_view name, bool is_mutable,
                    cir::Ref src);
    PlaceId addPlace(LocalId local, std::span<const air::Projection> path,
                     TypeId type);
    PlaceId localPlace(LocalId local);
    PlaceId project(PlaceId base, const air::Projection& step);
    air::RvalueId addRvalue(const air::Rvalue& rvalue);
    void assign(PlaceId place, const air::Rvalue& rvalue, cir::Ref src);
    Operand constOperand(TypeId type, ValueId value);
    Operand placeOperand(PlaceId place);
    [[nodiscard]] bool isCopy(TypeId type, int depth = 0) const;
    Val valueOf(TypeId type, Operand operand, ValueId known = 0);
    Val constVal(TypeId type, ValueId value);
    Val emitRvalue(TypeId type, const air::Rvalue& rvalue, cir::Ref src);
    Val freeze(const Val& value, cir::Ref src);
    Mark mark() const { return Mark{m_memo_log.size(), m_places_log.size()}; }
    void rollback(const Mark& to);

    // ---- values ---------------------------------------------------------
    [[nodiscard]] ValueId cintValue(const CInt& value);
    [[nodiscard]] std::optional<CInt> cintOf(ValueId value) const;
    [[nodiscard]] ValueId intValue(TypeId type, std::uint64_t bits);
    [[nodiscard]] std::uint64_t bitsOf(ValueId value) const;
    [[nodiscard]] double floatOf(ValueId value) const;
    Val intVal(const CInt& value);
    Val floatVal(double value);
    Val boolVal(bool value);
    Val fromConst(const ConstResult& result);
    Val coerce(Val value, TypeId target, cir::Ref src, bool reborrow = false);
    Val defaulted(Val value, cir::Ref src);
    Val cast(const Val& value, TypeId target, cir::Ref src);
    std::optional<Operand> usizeIndex(const Val& value, cir::Ref src,
                                      bool& known, std::uint64_t& at);

    // ---- places -----------------------------------------------------------
    bool placeOf(cir::Ref ref, PlaceVal& out);
    PlaceVal placeOrTemp(cir::Ref ref, bool borrowed);
    PlaceVal placeFromValue(const Val& value, cir::Ref src, bool borrowed);
    PlaceVal derefPlace(const PlaceVal& place, cir::Ref src);
    PlaceVal autoDeref(PlaceVal place, cir::Ref src);
    PlaceVal fieldPlace(const PlaceVal& base, std::string_view name,
                        cir::Ref src);
    PlaceVal indexPlace(const PlaceVal& base, cir::Ref index_ref, cir::Ref src);
    PlaceVal globalPlace(std::uint32_t decl, cir::Ref src);
    Val loadPlace(const PlaceVal& place);
    [[nodiscard]] std::string describe(cir::Ref ref) const;
    bool requireMutable(const PlaceVal& place, cir::Ref src,
                        const std::string& action);
    PlaceId operandPlace(const Val& value, cir::Ref src);
    void assertThat(const Operand& condition, air::AssertKind kind,
                    cir::Ref src);
    Operand lenOf(const PlaceVal& place, cir::Ref src);
    Val convert(const Val& value, TypeId target, cir::Ref src, bool reborrow);
    [[nodiscard]] bool widens(TypeId from, TypeId to) const;

    // ---- expressions ------------------------------------------------------
    Val eval(cir::Ref ref, TypeId expected = 0);
    Val evalInst(cir::Ref ref, TypeId expected);
    Val evalLiteral(cir::Ref ref);
    Val evalTyped(cir::Ref ref);
    Val evalLoad(cir::Ref ref);
    Val evalUnary(cir::Ref ref);
    Val evalBinary(cir::Ref ref);
    Val evalShortCircuit(cir::Ref ref);
    Val evalAddr(cir::Ref ref, TypeId expected);
    Val evalFieldAccess(cir::Ref ref);
    Val evalIndex(cir::Ref ref);
    Val evalSlice(cir::Ref ref, TypeId expected);
    Val sliceValue(cir::Ref ref, bool mutable_slice);
    Val evalStructInit(cir::Ref ref, TypeId expected);
    Val evalArrayInit(cir::Ref ref, TypeId expected);
    Val evalCall(cir::Ref ref);
    Val evalIncDec(cir::Ref ref);
    Val evalComptime(cir::Ref ref);
    Val entityVal(const Entity& entity, std::string_view name, cir::Ref ref);
    std::optional<Val> tryStatic(cir::Ref ref);
    Val readGlobal(std::uint32_t decl, cir::Ref ref);
    Val arith(air::BinaryOp op, Val lhs, Val rhs, cir::Ref ref,
              cir::Ref rhs_ref);
    std::optional<Val> fold(air::BinaryOp op, const Val& lhs, const Val& rhs,
                            cir::Ref ref);
    Val callDirect(cir::Ref ref, std::uint32_t function, TypeId function_type,
                   const PlaceVal* receiver, std::span<const cir::Ref> args);
    bool makeReceiver(const PlaceVal& object, TypeId param, cir::Ref at,
                      Operand& out);
    Val callAssert(cir::Ref ref, std::span<const cir::Ref> args);
    Val callIndirect(cir::Ref ref, Val callee, std::span<const cir::Ref> args);
    Val callMethod(cir::Ref ref, cir::Ref callee,
                   std::span<const cir::Ref> args);
    Val importVal(const Val& value);
    Val staticVal(const Val& value, cir::Ref ref);
    Val emitCall(cir::Ref ref, air::CalleeKind kind, std::uint32_t callee,
                 TypeId function_type, const std::vector<Operand>& operands);
    bool evalArgs(cir::Ref ref, std::span<const cir::Ref> refs,
                  std::span<const TypeId> expected, std::vector<Operand>& out,
                  std::size_t first);
    bool mayWrite(cir::Ref ref, int depth = 0) const;

    // ---- statements -----------------------------------------------------
    void evalBlock(cir::Ref ref);
    void evalMembers(std::span<const cir::Ref> members);
    void evalMember(std::span<const cir::Ref> members, std::size_t& index,
                    const std::vector<cir::Ref>& returned);
    void declareLocal(cir::Ref alloca, cir::Ref init, cir::Ref src);
    Val evalStore(cir::Ref ref);
    Val evalCondBr(cir::Ref ref);
    Val evalLoop(cir::Ref ref);
    Val evalForIn(cir::Ref ref);
    Val evalRet(cir::Ref ref);
    Val evalJump(cir::Ref ref, bool is_break);
    Val evalDefer(cir::Ref ref);
    AllocaInfo* findAlloca(cir::Ref alloca);
    TypeId declaredType(cir::Ref type_ref, bool has_init, bool& infer_length);
    [[nodiscard]] TypeId defaultType(const Val& value, cir::Ref src);

    // ---- completion ---------------------------------------------------------
    void assemble(air::Body& out);
    ConstResult finishConst(Val value, TypeId expected, cir::Ref src,
                            bool force_run);
    void prepareComptime();

    Analyzer& m_a;
    InternPool& m_pool;
    Ctx m_ctx;
    const cir::Chunk& m_chunk;
    Mode m_mode;
    BodyBuilder* m_parent;

    air::Body m_body;
    std::vector<BB> m_blocks;
    BlockId m_cur = air::c_no_id;
    bool m_reachable = false;
    std::vector<Scope> m_scopes;
    std::vector<LoopInfo> m_loops;
    std::unordered_map<cir::Ref, AllocaInfo> m_allocas;
    std::unordered_map<cir::Ref, Val> m_memo;
    std::vector<cir::Ref> m_memo_log;
    std::unordered_map<cir::Ref, PlaceVal> m_places;
    std::vector<cir::Ref> m_places_log;
    std::vector<char> m_active;
    TypeId m_ret = 0;
    std::size_t m_depth = 0;
    unsigned m_defer_depth = 0;
    std::size_t m_defer_loop_floor = 0;
    bool m_warned_dead = false;
    bool m_poisoned = false;
    LocalId m_void_temp = air::c_no_id;
};

}  // namespace cora::sema

#endif  // CORA_SEMA_BODY_H
