/**
 * @file InternPool.cpp
 * @brief Implements canonical interning, type parsing/description, comptime
 *        value construction, and the file dependency graph.
 *
 * Every public operation locks the pool; helpers assume the lock is already
 * held. Container growth is safe because entries live in deques, so IDs are
 * stable even when new interned values are appended.
 */

#include <Cora/Support/InternPool.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstring>
#include <functional>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace cora::support {
namespace {
/**
 * @brief Mixes `value` into `seed` using a 64-bit golden-ratio step.
 *
 * @param[in] seed Accumulator.
 * @param[in] value Value to mix in.
 * @return Combined hash.
 */
[[nodiscard]] std::size_t hash_combine(std::size_t seed,
                                       std::size_t value) noexcept {
    return seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
}

/**
 * @brief Removes leading and trailing ASCII whitespace.
 *
 * @param[in] text Text to trim.
 * @return Trimmed view into the same buffer.
 */
[[nodiscard]] std::string_view trim(std::string_view text) noexcept {
    while (!text.empty() &&
           std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return text;
}

/**
 * @brief Returns true when `text` begins with `prefix`.
 *
 * @param[in] text Text to inspect.
 * @param[in] prefix Prefix to match.
 * @return True on a prefix match.
 */
[[nodiscard]] bool starts_with(std::string_view text,
                               std::string_view prefix) noexcept {
    return text.size() >= prefix.size() &&
           text.substr(0, prefix.size()) == prefix;
}

/**
 * @brief Parses a non-negative decimal integer with overflow checking.
 *
 * @param[in] text Digits only.
 * @param[out] value Parsed value on success.
 * @return True when `text` is non-empty, all digits, and fits in 64 bits.
 */
[[nodiscard]] bool parse_unsigned(std::string_view text,
                                  std::uint64_t& value) noexcept {
    if (text.empty()) {
        return false;
    }
    std::uint64_t result = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
        if (result > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    value = result;
    return true;
}

/**
 * @brief Returns the lowercase spelling of a type tag.
 *
 * @param[in] tag Type tag.
 * @return Static name such as `"pointer"` or `"unknown"`.
 */
[[nodiscard]] const char* tag_name(TypeTag tag) noexcept {
    switch (tag) {
        case TypeTag::Invalid:
            return "invalid";
        case TypeTag::Error:
            return "error";
        case TypeTag::Void:
            return "void";
        case TypeTag::Bool:
            return "bool";
        case TypeTag::Char:
            return "char";
        case TypeTag::Int:
            return "int";
        case TypeTag::UInt:
            return "uint";
        case TypeTag::Float:
            return "float";
        case TypeTag::String:
            return "str";
        case TypeTag::Null:
            return "null";
        case TypeTag::Pointer:
            return "pointer";
        case TypeTag::Array:
            return "array";
        case TypeTag::Slice:
            return "slice";
        case TypeTag::Function:
            return "function";
        case TypeTag::Struct:
            return "struct";
        case TypeTag::Enum:
            return "enum";
        case TypeTag::Generic:
            return "generic";
        case TypeTag::Unknown:
            return "unknown";
        case TypeTag::Reference:
            return "reference";
        case TypeTag::ComptimeInt:
            return "comptime_int";
        case TypeTag::ComptimeFloat:
            return "comptime_float";
    }
    return "?";
}
}  // namespace

std::size_t TypeKeyHash::operator()(const TypeKey& key) const noexcept {
    std::size_t hash =
        std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(key.tag));
    hash = hash_combine(hash, std::hash<TypeId>{}(key.element));
    hash = hash_combine(hash, std::hash<TypeId>{}(key.return_type));
    hash = hash_combine(hash, std::hash<std::uint64_t>{}(key.length));
    hash = hash_combine(hash, std::hash<std::uint16_t>{}(key.bit_width));
    hash = hash_combine(hash, std::hash<bool>{}(key.is_signed));
    hash = hash_combine(hash, std::hash<bool>{}(key.is_mutable));
    hash = hash_combine(hash, std::hash<StringId>{}(key.name));
    for (TypeId param : key.params) {
        hash = hash_combine(hash, std::hash<TypeId>{}(param));
    }
    return hash;
}

std::size_t ValueKeyHash::operator()(const ValueKey& key) const noexcept {
    std::size_t hash =
        std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(key.tag));
    hash = hash_combine(hash, std::hash<TypeId>{}(key.type));
    hash = hash_combine(hash, std::hash<std::uint64_t>{}(key.bits));
    hash = hash_combine(hash, std::hash<StringId>{}(key.string));
    for (ValueId element : key.elements) {
        hash = hash_combine(hash, std::hash<ValueId>{}(element));
    }
    return hash;
}

InternPool::InternPool() {
    strings_.emplace_back();
    symbols_.emplace_back();

    InternedType invalid;
    invalid.key.tag = TypeTag::Invalid;
    invalid.display = "invalid";
    types_.push_back(std::move(invalid));

    InternedValue invalid_value;
    invalid_value.key.tag = ValueTag::Invalid;
    values_.push_back(std::move(invalid_value));

    // Seed the common primitive types so their IDs are deterministic.
    (void)error_type();
    (void)void_type();
    (void)bool_type();
    (void)char_type();
    (void)string_type();
    (void)null_type();
    (void)unknown_type();
}

// =======================================================================
// Strings and symbols
// =======================================================================
StringId InternPool::intern_string(std::string_view text) {
    if (text.empty()) {
        return INVALID_STRING_ID;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = string_ids_.find(std::string(text));
    if (found != string_ids_.end()) {
        ++string_hits_;
        return found->second;
    }

    const StringId id = static_cast<StringId>(strings_.size());
    strings_.emplace_back(text);
    string_ids_.emplace(std::string(text), id);
    return id;
}

std::string_view InternPool::string(StringId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= strings_.size()) {
        return {};
    }
    return strings_[id];
}

std::string_view InternPool::string_or_empty(StringId id) const {
    return string(id);
}

SymbolId InternPool::intern_symbol(std::string_view text) {
    if (text.empty()) {
        return INVALID_SYMBOL_ID;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = symbol_ids_.find(std::string(text));
    if (found != symbol_ids_.end()) {
        return found->second;
    }

    const SymbolId id = static_cast<SymbolId>(symbols_.size());
    symbols_.emplace_back(text);
    symbol_ids_.emplace(std::string(text), id);
    return id;
}

std::string_view InternPool::symbol_name(SymbolId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= symbols_.size()) {
        return {};
    }
    return symbols_[id];
}

// =======================================================================
// Types
// =======================================================================
TypeId InternPool::intern_type(const TypeKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = type_ids_.find(key);
    if (found != type_ids_.end()) {
        ++type_hits_;
        return found->second;
    }

    InternedType type;
    type.key = key;
    std::ostringstream display;
    switch (key.tag) {
        case TypeTag::Int:
        case TypeTag::UInt:
            // `usize` and `isize` carry a name; other integers do not.
            if (key.name != INVALID_STRING_ID && key.name < strings_.size()) {
                display << strings_[key.name];
            } else {
                display << (key.tag == TypeTag::Int ? 'i' : 'u')
                        << key.bit_width;
            }
            break;
        case TypeTag::Float:
            display << 'f' << key.bit_width;
            break;
        case TypeTag::Pointer:
        case TypeTag::Reference:
            if (key.tag == TypeTag::Pointer) {
                display << (key.is_mutable ? "*" : "*const ");
            } else {
                display << (key.is_mutable ? "&mut " : "&");
            }
            if (key.element < types_.size()) {
                display << types_[key.element].display;
            } else {
                display << "<invalid>";
            }
            break;
        case TypeTag::Array:
            display << '[';
            if (key.element < types_.size()) {
                display << types_[key.element].display;
            }
            display << "; " << key.length << ']';
            break;
        case TypeTag::Slice:
            display << "[]";
            if (key.element < types_.size()) {
                display << types_[key.element].display;
            }
            break;
        case TypeTag::Function:
            display << "func(";
            for (std::size_t index = 0; index < key.params.size(); ++index) {
                if (index != 0) {
                    display << ", ";
                }
                if (key.params[index] < types_.size()) {
                    display << types_[key.params[index]].display;
                }
            }
            display << ')';
            if (key.return_type != INVALID_TYPE_ID &&
                key.return_type < types_.size()) {
                display << " -> " << types_[key.return_type].display;
            }
            break;
        case TypeTag::Struct:
        case TypeTag::Enum:
        case TypeTag::Generic:
            if (key.name < strings_.size()) {
                display << strings_[key.name];
            } else {
                display << tag_name(key.tag);
            }
            break;
        default:
            display << tag_name(key.tag);
            break;
    }

    type.display = display.str();
    const TypeId id = static_cast<TypeId>(types_.size());
    types_.push_back(std::move(type));
    type_ids_.emplace(key, id);
    return id;
}

const InternedType& InternPool::type(TypeId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= types_.size()) {
        return types_[0];
    }
    return types_[id];
}

TypeId InternPool::error_type() {
    TypeKey key;
    key.tag = TypeTag::Error;
    return intern_type(key);
}

TypeId InternPool::void_type() {
    TypeKey key;
    key.tag = TypeTag::Void;
    return intern_type(key);
}

TypeId InternPool::bool_type() {
    TypeKey key;
    key.tag = TypeTag::Bool;
    return intern_type(key);
}

TypeId InternPool::char_type() {
    TypeKey key;
    key.tag = TypeTag::Char;
    key.bit_width = 32;
    return intern_type(key);
}

TypeId InternPool::int_type(unsigned bit_width, bool is_signed) {
    TypeKey key;
    key.tag = is_signed ? TypeTag::Int : TypeTag::UInt;
    key.bit_width = static_cast<std::uint16_t>(bit_width);
    key.is_signed = is_signed;
    return intern_type(key);
}

TypeId InternPool::size_type(bool is_signed) {
    TypeKey key;
    key.tag = is_signed ? TypeTag::Int : TypeTag::UInt;
    key.bit_width = 64;
    key.is_signed = is_signed;
    key.name = intern_string(is_signed ? "isize" : "usize");
    return intern_type(key);
}

TypeId InternPool::float_type(unsigned bit_width) {
    TypeKey key;
    key.tag = TypeTag::Float;
    key.bit_width = static_cast<std::uint16_t>(bit_width);
    return intern_type(key);
}

TypeId InternPool::string_type() {
    TypeKey key;
    key.tag = TypeTag::String;
    return intern_type(key);
}

TypeId InternPool::null_type() {
    TypeKey key;
    key.tag = TypeTag::Null;
    return intern_type(key);
}

TypeId InternPool::unknown_type() {
    TypeKey key;
    key.tag = TypeTag::Unknown;
    return intern_type(key);
}

TypeId InternPool::pointer(TypeId pointee, bool is_mutable) {
    TypeKey key;
    key.tag = TypeTag::Pointer;
    key.element = pointee;
    key.is_mutable = is_mutable;
    return intern_type(key);
}

TypeId InternPool::reference(TypeId pointee, bool is_mutable) {
    TypeKey key;
    key.tag = TypeTag::Reference;
    key.element = pointee;
    key.is_mutable = is_mutable;
    return intern_type(key);
}

TypeId InternPool::comptime_int_type() {
    TypeKey key;
    key.tag = TypeTag::ComptimeInt;
    return intern_type(key);
}

TypeId InternPool::comptime_float_type() {
    TypeKey key;
    key.tag = TypeTag::ComptimeFloat;
    return intern_type(key);
}

TypeId InternPool::array(TypeId element_type, std::uint64_t length) {
    TypeKey key;
    key.tag = TypeTag::Array;
    key.element = element_type;
    key.length = length;
    return intern_type(key);
}

TypeId InternPool::slice(TypeId element_type) {
    TypeKey key;
    key.tag = TypeTag::Slice;
    key.element = element_type;
    return intern_type(key);
}

TypeId InternPool::function(std::vector<TypeId> params, TypeId result) {
    TypeKey key;
    key.tag = TypeTag::Function;
    key.return_type = result;
    key.params = std::move(params);
    return intern_type(key);
}

TypeId InternPool::struct_type(std::string_view name) {
    TypeKey key;
    key.tag = TypeTag::Struct;
    key.name = intern_string(name);
    return intern_type(key);
}

TypeId InternPool::enum_type(std::string_view name) {
    TypeKey key;
    key.tag = TypeTag::Enum;
    key.name = intern_string(name);
    return intern_type(key);
}

TypeId InternPool::define_struct(std::string_view name,
                                 std::vector<StructField> fields) {
    const TypeId id = struct_type(name);
    std::lock_guard<std::mutex> lock(mutex_);
    if (id < types_.size()) {
        std::uint32_t offset = 0;
        for (StructField& field : fields) {
            field.offset = offset++;
        }
        types_[id].fields = std::move(fields);
    }
    return id;
}

const std::vector<StructField>& InternPool::fields(TypeId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    static const std::vector<StructField> empty;
    if (id >= types_.size()) {
        return empty;
    }
    return types_[id].fields;
}

const StructField* InternPool::find_field(TypeId id,
                                          std::string_view name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= types_.size()) {
        return nullptr;
    }
    const StringId wanted = [&]() -> StringId {
        const auto found = string_ids_.find(std::string(name));
        return found == string_ids_.end() ? INVALID_STRING_ID : found->second;
    }();
    if (wanted == INVALID_STRING_ID) {
        return nullptr;
    }
    for (const StructField& field : types_[id].fields) {
        if (field.name == wanted) {
            return &field;
        }
    }
    return nullptr;
}

TypeId InternPool::pointee(TypeId id) const {
    const InternedType& type_ref = type(id);
    return type_ref.key.tag == TypeTag::Pointer ? type_ref.key.element
                                                : INVALID_TYPE_ID;
}

TypeId InternPool::element(TypeId id) const {
    const InternedType& type_ref = type(id);
    switch (type_ref.key.tag) {
        case TypeTag::Pointer:
        case TypeTag::Array:
        case TypeTag::Slice:
            return type_ref.key.element;
        default:
            return INVALID_TYPE_ID;
    }
}

TypeId InternPool::parse_type(std::string_view text) {
    text = trim(text);
    while (starts_with(text, "const ") || starts_with(text, "var ") ||
           starts_with(text, "mut ")) {
        text.remove_prefix(text.find(' ') + 1);
        text = trim(text);
    }
    if (text.empty()) {
        return unknown_type();
    }
    if (text == "void") {
        return void_type();
    }
    if (text == "bool") {
        return bool_type();
    }
    if (text == "char") {
        return char_type();
    }
    if (text == "string" || text == "str") {
        return string_type();
    }
    if (text == "null") {
        return null_type();
    }
    if (text == "any" || text == "unknown" || text == "_") {
        return unknown_type();
    }

    if (text.front() == '*' || text.front() == '&') {
        const bool is_pointer = text.front() == '*';
        std::string_view rest = trim(text.substr(1));
        // Pointers are mutable unless `const`; references only with `mut`.
        const bool qualified =
            starts_with(rest, is_pointer ? "const " : "mut ");
        if (qualified) {
            rest = trim(rest.substr(rest.find(' ') + 1));
        }
        return is_pointer ? pointer(parse_type(rest), !qualified)
                          : reference(parse_type(rest), qualified);
    }

    if (text.front() == '[' && text.back() == ']') {
        const std::string_view inner = text.substr(1, text.size() - 2);
        const std::size_t semicolon = inner.find(';');
        if (semicolon == std::string_view::npos) {
            return slice(parse_type(inner));
        }
        const std::string_view element_text = trim(inner.substr(0, semicolon));
        const std::string_view length_text = trim(inner.substr(semicolon + 1));
        std::uint64_t length = 0;
        if (!parse_unsigned(length_text, length)) {
            return array(parse_type(element_text), 0);
        }
        return array(parse_type(element_text), length);
    }

    if (starts_with(text, "fn(") || starts_with(text, "func(")) {
        const std::size_t open = text.find('(');
        const std::size_t close = text.rfind(')');
        if (close == std::string_view::npos || close < open) {
            return unknown_type();
        }
        std::vector<TypeId> params;
        const std::string_view param_text =
            text.substr(open + 1, close - open - 1);
        std::size_t start = 0;
        int depth = 0;
        for (std::size_t index = 0; index <= param_text.size(); ++index) {
            const bool at_end = index == param_text.size();
            const char ch = at_end ? ',' : param_text[index];
            if (ch == '(' || ch == '[' || ch == '{') {
                ++depth;
            } else if (ch == ')' || ch == ']' || ch == '}') {
                --depth;
            }
            if (ch == ',' && depth == 0) {
                const std::string_view part =
                    trim(param_text.substr(start, index - start));
                if (!part.empty()) {
                    params.push_back(parse_type(part));
                }
                start = index + 1;
            }
        }
        TypeId result = void_type();
        const std::string_view tail = trim(text.substr(close + 1));
        if (starts_with(tail, "->")) {
            result = parse_type(trim(tail.substr(2)));
        }
        return function(std::move(params), result);
    }

    if ((text.front() == 'i' || text.front() == 'u') && text.size() > 1) {
        const std::string_view digits = text.substr(1);
        std::uint64_t width = 0;
        if (parse_unsigned(digits, width) && width > 0 && width <= 4096) {
            return int_type(static_cast<unsigned>(width), text.front() == 'i');
        }
    }
    if (text == "isize") {
        return int_type(64, true);
    }
    if (text == "usize") {
        return int_type(64, false);
    }
    if (text.front() == 'f' && text.size() > 1) {
        std::uint64_t width = 0;
        if (parse_unsigned(text.substr(1), width) && width > 0 &&
            width <= 4096) {
            return float_type(static_cast<unsigned>(width));
        }
    }

    if (text.back() == '?') {
        return parse_type(trim(text.substr(0, text.size() - 1)));
    }

    return struct_type(text);
}

std::string InternPool::describe(TypeId id) const { return type(id).display; }

// =======================================================================
// Values
// =======================================================================
ValueId InternPool::intern_value(const ValueKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = value_ids_.find(key);
    if (found != value_ids_.end()) {
        ++value_hits_;
        return found->second;
    }
    const ValueId id = static_cast<ValueId>(values_.size());
    InternedValue value;
    value.key = key;
    values_.push_back(std::move(value));
    value_ids_.emplace(key, id);
    return id;
}

ValueId InternPool::intern_int(std::int64_t value, TypeId type) {
    ValueKey key;
    key.tag = ValueTag::Int;
    key.type = type;
    key.bits = static_cast<std::uint64_t>(value);
    return intern_value(key);
}

ValueId InternPool::intern_uint(std::uint64_t value, TypeId type) {
    ValueKey key;
    key.tag = ValueTag::UInt;
    key.type = type;
    key.bits = value;
    return intern_value(key);
}

ValueId InternPool::intern_float(double value, TypeId type) {
    ValueKey key;
    key.tag = ValueTag::Float;
    key.type = type;
    static_assert(sizeof(key.bits) == sizeof(value));
    std::memcpy(&key.bits, &value, sizeof(key.bits));
    return intern_value(key);
}

ValueId InternPool::intern_bool(bool value) {
    ValueKey key;
    key.tag = ValueTag::Bool;
    key.type = bool_type();
    key.bits = value ? 1 : 0;
    return intern_value(key);
}

ValueId InternPool::intern_char(char32_t value, TypeId type) {
    ValueKey key;
    key.tag = ValueTag::Char;
    key.type = type == INVALID_TYPE_ID ? char_type() : type;
    key.bits = value;
    return intern_value(key);
}

ValueId InternPool::intern_string_value(std::string_view value, TypeId type) {
    ValueKey key;
    key.tag = ValueTag::String;
    key.type = type == INVALID_TYPE_ID ? string_type() : type;
    key.string = intern_string(value);
    return intern_value(key);
}

ValueId InternPool::intern_null(TypeId type) {
    ValueKey key;
    key.tag = ValueTag::Null;
    key.type = type == INVALID_TYPE_ID ? null_type() : type;
    return intern_value(key);
}

ValueId InternPool::intern_aggregate(std::vector<ValueId> elements,
                                     TypeId type) {
    ValueKey key;
    key.tag = ValueTag::Aggregate;
    key.type = type;
    key.elements = std::move(elements);
    return intern_value(key);
}

const InternedValue& InternPool::value(ValueId id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= values_.size()) {
        return values_[0];
    }
    return values_[id];
}

// =======================================================================
// Dependency graph
// =======================================================================
void InternPool::add_dependency(core::FileID from, core::FileID to,
                                DependencyKind kind, StringId label) {
    if (from == core::INVALID_FILE_ID || to == core::INVALID_FILE_ID) {
        return;
    }
    const DependencyEdge edge{from, to, kind, label};
    std::lock_guard<std::mutex> lock(mutex_);
    if (std::find(edges_.begin(), edges_.end(), edge) == edges_.end()) {
        edges_.push_back(edge);
    }
}

std::vector<DependencyEdge> InternPool::dependencies_of(
    core::FileID file) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DependencyEdge> result;
    for (const DependencyEdge& edge : edges_) {
        if (edge.from == file) {
            result.push_back(edge);
        }
    }
    return result;
}

std::vector<DependencyEdge> InternPool::dependents_of(core::FileID file) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DependencyEdge> result;
    for (const DependencyEdge& edge : edges_) {
        if (edge.to == file) {
            result.push_back(edge);
        }
    }
    return result;
}

std::vector<core::FileID> InternPool::topological_order(
    const std::vector<core::FileID>& roots) const {
    std::lock_guard<std::mutex> lock(mutex_);

    std::unordered_map<core::FileID, std::vector<core::FileID>> adjacency;
    std::unordered_map<core::FileID, std::size_t> indegree;
    auto touch = [&](core::FileID file) {
        adjacency.try_emplace(file);
        indegree.try_emplace(file, 0);
    };

    for (const DependencyEdge& edge : edges_) {
        touch(edge.from);
        touch(edge.to);
        auto& targets = adjacency[edge.from];
        if (std::find(targets.begin(), targets.end(), edge.to) ==
            targets.end()) {
            targets.push_back(edge.to);
            ++indegree[edge.to];
        }
    }

    std::vector<core::FileID> pending;
    if (roots.empty()) {
        for (const auto& [file, degree] : indegree) {
            if (degree == 0) {
                pending.push_back(file);
            }
        }
    } else {
        for (core::FileID root : roots) {
            touch(root);
            pending.push_back(root);
        }
    }
    std::sort(pending.begin(), pending.end());
    pending.erase(std::unique(pending.begin(), pending.end()), pending.end());

    std::vector<core::FileID> order;
    order.reserve(indegree.size());
    std::size_t cursor = 0;
    while (cursor < pending.size()) {
        const core::FileID file = pending[cursor++];
        order.push_back(file);

        auto found = adjacency.find(file);
        if (found == adjacency.end()) {
            continue;
        }
        auto targets = found->second;
        std::sort(targets.begin(), targets.end());
        for (core::FileID target : targets) {
            auto degree = indegree.find(target);
            if (degree == indegree.end()) {
                continue;
            }
            if (degree->second > 0 && --degree->second == 0) {
                pending.push_back(target);
            }
        }
    }

    // Include isolated roots and any nodes not reachable from them.
    for (const auto& [file, degree] : indegree) {
        (void)degree;
        if (std::find(order.begin(), order.end(), file) == order.end()) {
            order.push_back(file);
        }
    }
    return order;
}

bool InternPool::has_cycle(std::vector<core::FileID>* cycle) const {
    std::lock_guard<std::mutex> lock(mutex_);

    std::unordered_map<core::FileID, std::vector<core::FileID>> adjacency;
    for (const DependencyEdge& edge : edges_) {
        adjacency[edge.from].push_back(edge.to);
    }
    for (auto& [file, targets] : adjacency) {
        (void)file;
        std::sort(targets.begin(), targets.end());
        targets.erase(std::unique(targets.begin(), targets.end()),
                      targets.end());
    }

    enum class Color : std::uint8_t {
        White,
        Gray,
        Black,
    };
    std::unordered_map<core::FileID, Color> colors;
    std::vector<core::FileID> stack;

    std::function<bool(core::FileID)> visit = [&](core::FileID file) -> bool {
        colors[file] = Color::Gray;
        stack.push_back(file);
        auto found = adjacency.find(file);
        if (found != adjacency.end()) {
            for (core::FileID target : found->second) {
                const Color color = colors[target];
                if (color == Color::Gray) {
                    if (cycle != nullptr) {
                        cycle->clear();
                        const auto begin =
                            std::find(stack.begin(), stack.end(), target);
                        cycle->assign(begin, stack.end());
                        cycle->push_back(target);
                    }
                    return true;
                }
                if (color == Color::White && visit(target)) {
                    return true;
                }
            }
        }
        stack.pop_back();
        colors[file] = Color::Black;
        return false;
    };

    for (const auto& [file, targets] : adjacency) {
        (void)targets;
        if (colors[file] == Color::White && visit(file)) {
            return true;
        }
    }
    return false;
}

InternStats InternPool::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    InternStats result;
    result.strings = strings_.size() - 1;
    for (std::size_t index = 1; index < strings_.size(); ++index) {
        result.string_bytes += strings_[index].size();
    }
    result.string_hits = string_hits_;
    result.symbols = symbols_.size() - 1;
    result.types = types_.size() - 1;
    result.type_hits = type_hits_;
    result.values = values_.size() - 1;
    result.value_hits = value_hits_;
    result.dependency_edges = edges_.size();
    return result;
}

void InternPool::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    strings_.clear();
    string_ids_.clear();
    symbols_.clear();
    symbol_ids_.clear();
    types_.clear();
    type_ids_.clear();
    values_.clear();
    value_ids_.clear();
    edges_.clear();
    string_hits_ = 0;
    type_hits_ = 0;
    value_hits_ = 0;

    strings_.emplace_back();
    symbols_.emplace_back();
    InternedType invalid;
    invalid.key.tag = TypeTag::Invalid;
    invalid.display = "invalid";
    types_.push_back(std::move(invalid));
    InternedValue invalid_value;
    invalid_value.key.tag = ValueTag::Invalid;
    values_.push_back(std::move(invalid_value));
}

}  // namespace cora::support
