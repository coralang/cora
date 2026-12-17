/**
 * @file CIR.h
 * @brief Defines the chunked Cora intermediate representation.
 *
 * One `Module` is produced per source file. Every top-level declaration with
 * a body owns one `Chunk`; chunks never reference another chunk by raw
 * `Ref`, instead using `DeclRef` names that Sema resolves.
 */
#ifndef CORA_CIR_CIR_H
#define CORA_CIR_CIR_H

#include <Cora/CIR/Inst.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cora::cir {

/**
 * @brief Chunk-local interned string pool.
 *
 * Strings are stored as concatenated bytes plus a parallel length table.
 * `StringRef` is a byte offset into `bytes()`, so adding a name to one chunk
 * never shifts offsets in another chunk. Offsets are reconstructed on load.
 */
class StringPool final {
   public:
    /**
     * @brief Interns `text` and returns its byte offset.
     *
     * Repeated spellings return the same offset.
     *
     * @param[in] text String to intern.
     * @return Offset into `bytes()`.
     */
    [[nodiscard]] StringRef intern(std::string_view text);
    /**
     * @brief Returns the string starting at `offset`.
     *
     * @param[in] offset Byte offset previously returned by `intern`.
     * @return Borrowed view, or an empty view when `offset` is invalid.
     */
    [[nodiscard]] std::string_view at(StringRef offset) const noexcept;
    /**
     * @brief Returns true when `[offset, offset + length)` is a stored string.
     *
     * @param[in] offset Byte offset.
     * @param[in] length String length.
     * @return True when the range names an interned string.
     */
    [[nodiscard]] bool contains(StringRef offset,
                                std::uint32_t length) const noexcept;
    /**
     * @brief Returns true when `[offset, offset + length)` is in bounds.
     *
     * @param[in] offset Byte offset.
     * @param[in] length Byte length.
     * @return True when the byte range is valid.
     */
    [[nodiscard]] bool inBounds(StringRef offset,
                                std::uint32_t length) const noexcept;

    /// @brief Returns the packed string bytes.
    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept {
        return bytes_;
    }
    /// @brief Returns one length per stored string.
    [[nodiscard]] const std::vector<std::uint32_t>& lengths() const noexcept {
        return lengths_;
    }
    /// @brief Returns one byte offset per stored string.
    [[nodiscard]] const std::vector<std::uint32_t>& offsets() const noexcept {
        return offsets_;
    }

    /**
     * @brief Replaces the pool with serialized bytes and lengths.
     *
     * @param[in] bytes Packed string bytes.
     * @param[in] lengths One length per string.
     * @throws std::runtime_error When the lengths do not sum to the byte size.
     */
    void loadFrom(const std::vector<std::uint8_t>& bytes,
                  const std::vector<std::uint32_t>& lengths);

    /// @brief Removes every stored string.
    void clear() noexcept;
    /// @brief Returns the number of stored strings.
    [[nodiscard]] std::size_t size() const noexcept { return lengths_.size(); }
    /// @brief Returns true when no strings are stored.
    [[nodiscard]] bool empty() const noexcept { return lengths_.empty(); }

   private:
    std::vector<std::uint8_t> bytes_;     ///< Concatenated string bytes.
    std::vector<std::uint32_t> lengths_;  ///< Length of each string.
    std::vector<std::uint32_t> offsets_;  ///< Byte offset of each string.
};

/**
 * @brief One top-level declaration body.
 */
struct Chunk final {
    std::uint32_t decl_src_start = 0;  ///< Absolute byte offset of the decl.
    std::vector<Op> op;                ///< One opcode per instruction.
    std::vector<InstData> data;        ///< One payload per instruction.
    std::vector<std::uint32_t> src;    ///< Offset within the declaration.
    std::vector<std::uint32_t> extra;  ///< Argument and block slices.
    StringPool strings;                ///< Chunk-local string pool.

    /**
     * @brief Appends one instruction.
     *
     * @param[in] opcode Opcode.
     * @param[in] a First payload word.
     * @param[in] b Second payload word.
     * @param[in] src_offset Offset within the declaration.
     * @return Reference to the appended instruction.
     */
    [[nodiscard]] Ref emit(Op opcode, std::uint32_t a = 0, std::uint32_t b = 0,
                           std::uint32_t src_offset = 0);
};

/// @brief Sentinel for a declaration without a chunk.
inline constexpr std::uint32_t NO_DECL = 0xFFFFFFFFu;
/// @brief Sentinel for a name not linked to an import.
inline constexpr std::uint32_t NO_IMPORT = 0xFFFFFFFFu;

/**
 * @brief Kind of a top-level declaration.
 */
enum class DeclKind : std::uint8_t {
    Function,  ///< Function declaration.
    Type,      ///< Type, struct, or enum declaration.
    Global,    ///< Global variable or constant.
    Test,      ///< Test function.
    Comptime,  ///< Top-level compile-time block.
};

/**
 * @brief One top-level declaration interface record.
 */
struct Decl final {
    std::string name;                          ///< Source-level name.
    std::string owner;                         ///< Owning type for methods.
    DeclKind kind = DeclKind::Function;        ///< Declaration kind.
    bool is_export = false;                    ///< Exported visibility.
    bool has_receiver = false;                 ///< First parameter is a receiver.
    bool is_extern = false;                    ///< Extern declaration without a body.
    std::array<std::uint8_t, 32> sig_hash{};   ///< Sema signature hash.
    std::array<std::uint8_t, 32> body_hash{};  ///< Sema body hash.
    std::uint32_t chunk_index = NO_DECL;       ///< Body chunk, or `NO_DECL`.
};

/**
 * @brief One imported module name.
 */
struct Import final {
    std::string name;  ///< Module path recorded by AstGen.
};

/**
 * @brief One source file's chunked CIR.
 */
struct Module final {
    std::vector<std::uint32_t> line_starts;  ///< Absolute line-start offsets.
    std::vector<Import> imports;             ///< Recorded imports.
    std::vector<Decl> decls;                 ///< Top-level declarations.
    std::vector<Chunk> chunks;               ///< Bodies, in declaration order.

    /**
     * @brief Resolves a chunk-relative source offset to a line/column pair.
     *
     * @param[in] decl_src_start Absolute offset of the declaration.
     * @param[in] src_off Offset within the declaration.
     * @param[out] line Zero-based line index.
     * @param[out] col Zero-based byte column.
     */
    void locate(std::uint32_t decl_src_start, std::uint32_t src_off,
                std::uint32_t& line, std::uint32_t& col) const noexcept;

    /// @brief Removes every declaration, chunk, import, and line start.
    void clear() noexcept;
};

/**
 * @brief Returns the human-readable name of `kind`.
 *
 * @param[in] kind Declaration kind.
 * @return Static name.
 */
[[nodiscard]] std::string_view declKindName(DeclKind kind) noexcept;

}  // namespace cora::cir

#endif  // CORA_CIR_CIR_H
