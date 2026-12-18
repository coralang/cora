/**
 * @file InternPool.h
 * @brief Defines the compilation-wide canonical store for strings, symbols,
 *        types, comptime values, and the file-level dependency graph.
 *
 * Interning is deduplicated and stable for the lifetime of the pool: IDs index
 * deques, so earlier entries never move and can be referenced freely by CIR and
 * semantic data. The pool is mutex-protected, allowing parallel lowering jobs
 * to share one instance. `clear()` invalidates every previously issued ID.
 */
#ifndef CORA_SUPPORT_INTERNPOOL_H
#define CORA_SUPPORT_INTERNPOOL_H

#include <Cora/Core/SourceLocation.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

/** @brief Canonical interning and source-oriented support utilities. */
namespace cora::support {

using StringId = std::uint32_t;  ///< Interned string reference.
inline constexpr StringId INVALID_STRING_ID = 0;  ///< Sentinel for "no string".

using SymbolId = std::uint32_t;  ///< Interned symbol reference.
inline constexpr SymbolId INVALID_SYMBOL_ID = 0;  ///< Sentinel for "no symbol".

using TypeId = std::uint32_t;  ///< Interned canonical type reference.
inline constexpr TypeId INVALID_TYPE_ID = 0;  ///< Sentinel for "no type".

using ValueId = std::uint32_t;  ///< Interned comptime value reference.
inline constexpr ValueId INVALID_VALUE_ID = 0;  ///< Sentinel for "no value".

// -----------------------------------------------------------------------
// Canonical types
// -----------------------------------------------------------------------
/**
 * @brief Structural classification of an interned type.
 */
enum class TypeTag : std::uint8_t {
    Invalid,        ///< No type / default-constructed key.
    Error,          ///< Poison type produced after a semantic error.
    Void,           ///< Unit type with no value.
    Bool,           ///< Boolean.
    Char,           ///< Unicode scalar character.
    Int,            ///< Signed integer with `bit_width`.
    UInt,           ///< Unsigned integer with `bit_width`.
    Float,          ///< Floating-point with `bit_width`.
    String,         ///< String value/slice.
    Null,           ///< Null literal type.
    Pointer,        ///< Pointer to `element`.
    Array,          ///< Fixed array of `element` with `length`.
    Slice,          ///< Slice of `element`.
    Function,       ///< Function with `params` and `return_type`.
    Struct,         ///< Named struct with `fields`.
    Enum,           ///< Named enum type.
    Generic,        ///< Unresolved generic parameter.
    Unknown,        ///< Not yet inferred.
    Reference,      ///< Borrowed `&T` or `&mut T` to `element`.
    ComptimeInt,    ///< Integer that exists only at compile time.
    ComptimeFloat,  ///< Float that exists only at compile time.
};

/**
 * @brief Structural key identifying one canonical type.
 *
 * Two keys compare equal only when every field matches; `params` is
 * compared element-wise. Unused fields retain their sentinel values.
 */
struct TypeKey {
    TypeTag tag = TypeTag::Invalid;        ///< Structural classification.
    TypeId element = INVALID_TYPE_ID;      ///< Pointee/element type.
    TypeId return_type = INVALID_TYPE_ID;  ///< Function result type.
    std::uint64_t length = 0;              ///< Array length.
    std::uint16_t bit_width = 0;           ///< Integer/float width in bits.
    bool is_signed = false;                ///< Signedness for integer types.
    bool is_mutable = false;               ///< True for `*T` and `&mut T`.
    StringId name = INVALID_STRING_ID;     ///< Nominal name for structs/enums.
    std::vector<TypeId> params;            ///< Function parameter types.

    /**
     * @brief Compares every structural field.
     *
     * @param[in] other Key to compare with.
     * @return True when all fields are equal.
     */
    [[nodiscard]] bool operator==(const TypeKey& other) const noexcept {
        return tag == other.tag && element == other.element &&
               return_type == other.return_type && length == other.length &&
               bit_width == other.bit_width && is_signed == other.is_signed &&
               is_mutable == other.is_mutable && name == other.name &&
               params == other.params;
    }
};

/**
 * @brief Hashes a `TypeKey` for the intern table.
 */
struct TypeKeyHash {
    /**
     * @brief Returns a hash consistent with `TypeKey::operator==`.
     *
     * @param[in] key Key to hash.
     * @return Hash value.
     */
    [[nodiscard]] std::size_t operator()(const TypeKey& key) const noexcept;
};

/**
 * @brief One field of a struct type.
 */
struct StructField {
    StringId name = INVALID_STRING_ID;  ///< Interned field name.
    TypeId type = INVALID_TYPE_ID;      ///< Field type.
    std::uint32_t offset = 0;           ///< Byte offset within the struct.
};

/**
 * @brief Stored payload of an interned type.
 */
struct InternedType {
    TypeKey key;                      ///< Structural identity.
    std::string display;              ///< Cached human-readable spelling.
    std::vector<StructField> fields;  ///< Struct fields; empty otherwise.
};

// -----------------------------------------------------------------------
// Canonical comptime values
// -----------------------------------------------------------------------
/**
 * @brief Structural classification of an interned comptime value.
 */
enum class ValueTag : std::uint8_t {
    Invalid,    ///< No value / default-constructed key.
    Int,        ///< Signed integer stored in `bits`.
    UInt,       ///< Unsigned integer stored in `bits`.
    Float,      ///< Floating-point stored in `bits`.
    String,     ///< Interned string value.
    Bool,       ///< Boolean stored in `bits`.
    Char,       ///< Character stored in `bits`.
    Null,       ///< Null value.
    Aggregate,  ///< Aggregate of `elements`.
    Function,   ///< Function; `bits` is its index in the program.
    Global,     ///< Address of a global; `bits` is its index in the program.
};

/**
 * @brief Structural key identifying one canonical comptime value.
 */
struct ValueKey {
    ValueTag tag = ValueTag::Invalid;  ///< Value classification.
    TypeId type = INVALID_TYPE_ID;     ///< Value type, when known.
    std::uint64_t bits = 0;  ///< Scalar payload (integer, float, bool, char).
    StringId string = INVALID_STRING_ID;  ///< String payload.
    std::vector<ValueId> elements;        ///< Aggregate element values.

    /**
     * @brief Compares every value field.
     *
     * @param[in] other Key to compare with.
     * @return True when all fields are equal.
     */
    [[nodiscard]] bool operator==(const ValueKey& other) const noexcept {
        return tag == other.tag && type == other.type && bits == other.bits &&
               string == other.string && elements == other.elements;
    }
};

/**
 * @brief Hashes a `ValueKey` for the intern table.
 */
struct ValueKeyHash {
    /**
     * @brief Returns a hash consistent with `ValueKey::operator==`.
     *
     * @param[in] key Key to hash.
     * @return Hash value.
     */
    [[nodiscard]] std::size_t operator()(const ValueKey& key) const noexcept;
};

/**
 * @brief Stored payload of an interned comptime value.
 */
struct InternedValue {
    ValueKey key;  ///< Structural identity.
};

// -----------------------------------------------------------------------
// Dependency graph (file/module level)
// -----------------------------------------------------------------------
/**
 * @brief Reason one file depends on another.
 */
enum class DependencyKind : std::uint8_t {
    Import,  ///< Source-level import.
    Type,    ///< Referenced type declaration.
    Value,   ///< Referenced value declaration.
    Decl,    ///< Referenced declaration in general.
    Member,  ///< Referenced member of a declaration.
};

/**
 * @brief One directed edge in the file-level dependency graph.
 */
struct DependencyEdge {
    core::FileID from = core::INVALID_FILE_ID;     ///< Dependent file.
    core::FileID to = core::INVALID_FILE_ID;       ///< Dependency target.
    DependencyKind kind = DependencyKind::Import;  ///< Dependency reason.
    StringId label = INVALID_STRING_ID;  ///< Optional referenced name.

    /**
     * @brief Compares every edge field.
     *
     * @param[in] other Edge to compare with.
     * @return True when all fields are equal.
     */
    [[nodiscard]] bool operator==(const DependencyEdge& other) const noexcept {
        return from == other.from && to == other.to && kind == other.kind &&
               label == other.label;
    }
};

/**
 * @brief Snapshot of interning counters.
 */
struct InternStats {
    std::size_t strings = 0;       ///< Unique strings stored.
    std::size_t string_bytes = 0;  ///< Total bytes owned by the string store.
    std::size_t string_hits = 0;   ///< Successful string dedup lookups.
    std::size_t symbols = 0;       ///< Unique symbols stored.
    std::size_t types = 0;         ///< Unique types stored.
    std::size_t type_hits = 0;     ///< Successful type dedup lookups.
    std::size_t values = 0;        ///< Unique comptime values stored.
    std::size_t value_hits = 0;    ///< Successful value dedup lookups.
    std::size_t dependency_edges = 0;  ///< Edges in the dependency graph.
};

// -----------------------------------------------------------------------
// InternPool
//
// Canonical storage shared by all files in a compilation unit. String,
// symbol, type, and comptime-value interning are deduplicated and stable
// for the lifetime of the pool. The pool is thread-safe so parallel
// lowering jobs can share one instance.
// -----------------------------------------------------------------------
/**
 * @brief Canonical, thread-safe interning store and dependency graph.
 *
 * IDs are dense indices starting at 1; every `INVALID_*` sentinel is 0.
 * Stored values never move, so references remain valid until `clear()`.
 */
class InternPool {
   public:
    /// @brief Creates an empty pool with an interned empty string at ID 0.
    InternPool();
    InternPool(const InternPool&) =
        delete;  ///< Owns stable deques; not copyable.
    InternPool& operator=(const InternPool&) =
        delete;                         ///< Owns stable deques; not copyable.
    InternPool(InternPool&&) = delete;  ///< Owns stable deques; not movable.
    InternPool& operator=(InternPool&&) =
        delete;  ///< Owns stable deques; not movable.
    /// @brief Releases all interned storage.
    ~InternPool() = default;

    // ---- strings / symbols -------------------------------------------
    /**
     * @brief Interns a string, returning an existing ID on a hit.
     *
     * Empty text maps to `INVALID_STRING_ID`.
     *
     * @param[in] text Text to intern.
     * @return Stable string ID.
     */
    StringId intern_string(std::string_view text);
    /**
     * @brief Returns the text for `id`.
     *
     * @param[in] id String ID.
     * @return Borrowed text; empty for an invalid ID.
     */
    [[nodiscard]] std::string_view string(StringId id) const;
    /**
     * @brief Returns the text for `id`, or an empty view when invalid.
     *
     * @param[in] id String ID.
     * @return Borrowed text.
     */
    [[nodiscard]] std::string_view string_or_empty(StringId id) const;

    /**
     * @brief Interns a symbol name.
     *
     * Empty text maps to `INVALID_SYMBOL_ID`.
     *
     * @param[in] text Symbol spelling.
     * @return Stable symbol ID.
     */
    SymbolId intern_symbol(std::string_view text);
    /**
     * @brief Returns the name for `id`.
     *
     * @param[in] id Symbol ID.
     * @return Borrowed name; empty for an invalid ID.
     */
    [[nodiscard]] std::string_view symbol_name(SymbolId id) const;

    // ---- types --------------------------------------------------------
    /**
     * @brief Interns a structural type key.
     *
     * @param[in] key Type key.
     * @return Stable type ID.
     */
    TypeId intern_type(const TypeKey& key);
    /**
     * @brief Returns the stored type for `id`.
     *
     * @param[in] id Type ID.
     * @return Stored type; the invalid type when `id` is out of range.
     */
    [[nodiscard]] const InternedType& type(TypeId id) const;
    /// @brief Returns true when `id` is not `INVALID_TYPE_ID`.
    [[nodiscard]] bool is_valid(TypeId id) const noexcept {
        return id != INVALID_TYPE_ID;
    }

    /// @brief Returns the canonical error/poison type.
    TypeId error_type();
    /// @brief Returns the canonical void type.
    TypeId void_type();
    /// @brief Returns the canonical boolean type.
    TypeId bool_type();
    /// @brief Returns the canonical character type.
    TypeId char_type();
    /**
     * @brief Returns an integer type with the requested width/signedness.
     *
     * @param[in] bit_width Width in bits.
     * @param[in] is_signed True for a signed type.
     * @return Canonical integer type.
     */
    TypeId int_type(unsigned bit_width, bool is_signed = true);
    /**
     * @brief Returns `usize` or `isize`, which are distinct from `u64`/`i64`.
     *
     * @param[in] is_signed True for `isize`.
     * @return Canonical pointer-sized integer type.
     */
    TypeId size_type(bool is_signed);
    /**
     * @brief Returns a floating-point type.
     *
     * @param[in] bit_width Width in bits.
     * @return Canonical float type.
     */
    TypeId float_type(unsigned bit_width = 64);
    /// @brief Returns the canonical string type.
    TypeId string_type();
    /// @brief Returns the canonical null type.
    TypeId null_type();
    /// @brief Returns the canonical unknown type.
    TypeId unknown_type();
    /**
     * @brief Returns a pointer type to `pointee`.
     *
     * @param[in] pointee Pointee type.
     * @param[in] is_mutable False for `*const T`.
     * @return Canonical pointer type.
     */
    TypeId pointer(TypeId pointee, bool is_mutable = true);
    /**
     * @brief Returns a reference type to `pointee`.
     *
     * @param[in] pointee Referenced type.
     * @param[in] is_mutable True for `&mut T`.
     * @return Canonical reference type.
     */
    TypeId reference(TypeId pointee, bool is_mutable);
    /// @brief Returns the type of an integer that is only known at compile
    /// time.
    TypeId comptime_int_type();
    /// @brief Returns the type of a float that is only known at compile time.
    TypeId comptime_float_type();
    /**
     * @brief Returns a fixed array type.
     *
     * @param[in] element Element type.
     * @param[in] length Number of elements.
     * @return Canonical array type.
     */
    TypeId array(TypeId element, std::uint64_t length);
    /**
     * @brief Returns a slice type.
     *
     * @param[in] element Element type.
     * @return Canonical slice type.
     */
    TypeId slice(TypeId element);
    /**
     * @brief Returns a function type.
     *
     * @param[in] params Parameter types.
     * @param[in] result Return type.
     * @return Canonical function type.
     */
    TypeId function(std::vector<TypeId> params, TypeId result);
    /**
     * @brief Returns a named struct type without fields.
     *
     * @param[in] name Struct name.
     * @return Canonical nominal struct type.
     */
    TypeId struct_type(std::string_view name);
    /**
     * @brief Returns a named enum type.
     *
     * @param[in] name Enum name.
     * @return Canonical nominal enum type.
     */
    TypeId enum_type(std::string_view name);
    /**
     * @brief Defines or replaces a struct's field list.
     *
     * The struct type is interned by name; the field vector is stored as
     * part of that canonical type.
     *
     * @param[in] name Struct name.
     * @param[in] fields Field descriptions.
     * @return Struct type ID.
     */
    TypeId define_struct(std::string_view name,
                         std::vector<StructField> fields);
    /**
     * @brief Returns the fields of a struct type.
     *
     * @param[in] id Type ID.
     * @return Borrowed field list; empty when not a struct.
     */
    [[nodiscard]] const std::vector<StructField>& fields(TypeId id) const;
    /**
     * @brief Finds a field by name.
     *
     * @param[in] id Struct type ID.
     * @param[in] name Field name.
     * @return Borrowed field, or null when absent.
     */
    [[nodiscard]] const StructField* find_field(TypeId id,
                                                std::string_view name) const;
    /**
     * @brief Returns the pointee of a pointer type.
     *
     * @param[in] id Type ID.
     * @return Pointee type, or `INVALID_TYPE_ID` when not a pointer.
     */
    [[nodiscard]] TypeId pointee(TypeId id) const;
    /**
     * @brief Returns the element type of an array or slice.
     *
     * @param[in] id Type ID.
     * @return Element type, or `INVALID_TYPE_ID` for other kinds.
     */
    [[nodiscard]] TypeId element(TypeId id) const;

    /**
     * @brief Parses a source type spelling into a canonical type.
     *
     * Handles forms such as `i32`, `*Point`, `[u8; 16]`, and
     * `fn(i32, i32) -> i32`. Unknown names become nominal structs.
     *
     * @param[in] text Type spelling.
     * @return Canonical type; unknown names become nominal structs.
     */
    TypeId parse_type(std::string_view text);

    /**
     * @brief Returns a human-readable spelling for `id`.
     *
     * @param[in] id Type ID.
     * @return Display string such as `i32` or `*Point`.
     */
    [[nodiscard]] std::string describe(TypeId id) const;

    // ---- comptime values ---------------------------------------------
    /**
     * @brief Interns a structural value key.
     *
     * @param[in] key Value key.
     * @return Stable value ID.
     */
    ValueId intern_value(const ValueKey& key);
    /**
     * @brief Interns a signed integer value.
     *
     * @param[in] value Integer value.
     * @param[in] type Optional value type.
     * @return Stable value ID.
     */
    ValueId intern_int(std::int64_t value, TypeId type = INVALID_TYPE_ID);
    /**
     * @brief Interns an unsigned integer value.
     *
     * @param[in] value Integer value.
     * @param[in] type Optional value type.
     * @return Stable value ID.
     */
    ValueId intern_uint(std::uint64_t value, TypeId type = INVALID_TYPE_ID);
    /**
     * @brief Interns a floating-point value.
     *
     * @param[in] value Floating-point value.
     * @param[in] type Optional value type.
     * @return Stable value ID.
     */
    ValueId intern_float(double value, TypeId type = INVALID_TYPE_ID);
    /**
     * @brief Interns a boolean value.
     *
     * @param[in] value Boolean value.
     * @return Stable value ID.
     */
    ValueId intern_bool(bool value);
    /**
     * @brief Interns a character value.
     *
     * @param[in] value Unicode scalar value.
     * @param[in] type Optional value type.
     * @return Stable value ID.
     */
    ValueId intern_char(char32_t value, TypeId type = INVALID_TYPE_ID);
    /**
     * @brief Interns a string value.
     *
     * @param[in] value String text.
     * @param[in] type Optional value type.
     * @return Stable value ID.
     */
    ValueId intern_string_value(std::string_view value,
                                TypeId type = INVALID_TYPE_ID);
    /**
     * @brief Interns a null value.
     *
     * @param[in] type Optional value type.
     * @return Stable value ID.
     */
    ValueId intern_null(TypeId type = INVALID_TYPE_ID);
    /**
     * @brief Interns an aggregate value.
     *
     * @param[in] elements Element values.
     * @param[in] type Optional aggregate type.
     * @return Stable value ID.
     */
    ValueId intern_aggregate(std::vector<ValueId> elements,
                             TypeId type = INVALID_TYPE_ID);
    /**
     * @brief Returns the stored value for `id`.
     *
     * @param[in] id Value ID.
     * @return Stored value; the invalid value when `id` is out of range.
     */
    [[nodiscard]] const InternedValue& value(ValueId id) const;

    // ---- dependency graph --------------------------------------------
    /**
     * @brief Adds a directed dependency edge.
     *
     * Duplicate edges are stored once.
     *
     * @param[in] from Dependent file.
     * @param[in] to Dependency target.
     * @param[in] kind Dependency reason.
     * @param[in] label Optional referenced name.
     */
    void add_dependency(core::FileID from, core::FileID to, DependencyKind kind,
                        StringId label = INVALID_STRING_ID);
    /**
     * @brief Returns outgoing edges of `file`.
     *
     * @param[in] file Source file.
     * @return Edges in insertion order.
     */
    [[nodiscard]] std::vector<DependencyEdge> dependencies_of(
        core::FileID file) const;
    /**
     * @brief Returns incoming edges of `file`.
     *
     * @param[in] file Target file.
     * @return Edges in insertion order.
     */
    [[nodiscard]] std::vector<DependencyEdge> dependents_of(
        core::FileID file) const;
    /**
     * @brief Computes a traversal order following outgoing edges.
     *
     * When `roots` is non-empty, traversal begins at those files and
     * follows each edge to its dependency target, so dependents appear
     * before their dependencies. Without roots, traversal begins at files
     * with no incoming edges. Unreached files are appended. Cycles do not
     * produce an empty result; call `has_cycle` to reject them.
     *
     * @param[in] roots Optional traversal roots.
     * @return Files in traversal order, with each dependent before its
     *         dependencies.
     */
    [[nodiscard]] std::vector<core::FileID> topological_order(
        const std::vector<core::FileID>& roots = {}) const;
    /**
     * @brief Detects a dependency cycle.
     *
     * @param[out] cycle Optional first cycle in traversal order.
     * @return True when a cycle exists.
     */
    [[nodiscard]] bool has_cycle(
        std::vector<core::FileID>* cycle = nullptr) const;

    // ---- diagnostics / housekeeping ----------------------------------
    /// @brief Returns a snapshot of the interning counters.
    [[nodiscard]] InternStats stats() const;
    /// @brief Removes every interned value and dependency edge.
    void clear();

   private:
    mutable std::mutex mutex_;  ///< Guards every field below.

    std::deque<std::string> strings_;  ///< Stable string storage.
    std::unordered_map<std::string, StringId> string_ids_;  ///< Dedup index.

    std::deque<std::string> symbols_;  ///< Stable symbol storage.
    std::unordered_map<std::string, SymbolId>
        symbol_ids_;  ///< Symbol dedup index.

    std::deque<InternedType> types_;  ///< Stable type storage.
    std::unordered_map<TypeKey, TypeId, TypeKeyHash>
        type_ids_;  ///< Type dedup index.

    std::deque<InternedValue> values_;  ///< Stable value storage.
    std::unordered_map<ValueKey, ValueId, ValueKeyHash>
        value_ids_;  ///< Value dedup index.

    std::vector<DependencyEdge> edges_;  ///< File-level dependency edges.

    std::size_t string_hits_ = 0;  ///< Successful string dedup lookups.
    std::size_t type_hits_ = 0;    ///< Successful type dedup lookups.
    std::size_t value_hits_ = 0;   ///< Successful value dedup lookups.
};

}  // namespace cora::support

#endif  // CORA_SUPPORT_INTERNPOOL_H
