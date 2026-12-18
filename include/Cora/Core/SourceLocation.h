/**
 * @file SourceLocation.h
 * @brief Defines compact file identities, absolute and declaration-relative
 *        source locations, and the span types shared by diagnostics and CIR.
 *
 * CIR keeps locations declaration-relative so copying a top-level declaration
 * never rewrites every instruction. `resolve_lazy_src` materializes an absolute
 * `SrcLoc` when a diagnostic is actually rendered. Byte-based variants resolve
 * exactly; token/node variants fall back to the declaration base because CIR
 * does not own the AST tables needed to decode them.
 */
#ifndef CORA_SUPPORT_SOURCELOCATION_H
#define CORA_SUPPORT_SOURCELOCATION_H

#include <cstdint>

/** @brief File identities, source locations, and source ranges. */
namespace cora::core {

using FileID = std::uint32_t;  ///< Stable index of a registered source file.
inline constexpr FileID INVALID_FILE_ID =
    0;  ///< Sentinel for "no source file".

/// A fully-resolved byte location inside one source file.
///
/// `SrcLoc` is the cheap, copyable result of resolving a `LazySrcLoc`
/// against a declaration context. It intentionally stores only a file ID
/// and a byte offset; line/column information is recovered on demand from
/// the owning `SourceManager`, which keeps locations compact inside CIR.
struct SrcLoc {
    FileID file_id = INVALID_FILE_ID;  ///< Source file, or `INVALID_FILE_ID`.
    std::uint32_t byte_offset = 0;  ///< Zero-based byte offset into the file.

    /// Returns true when this location names a real source file.
    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return file_id != INVALID_FILE_ID;
    }

    /// Returns true when both locations refer to the same file and offset.
    [[nodiscard]] constexpr bool operator==(
        const SrcLoc& other) const noexcept {
        return file_id == other.file_id && byte_offset == other.byte_offset;
    }

    /// Returns true when the locations differ.
    [[nodiscard]] constexpr bool operator!=(
        const SrcLoc& other) const noexcept {
        return !(*this == other);
    }
};

/// Declaration-relative context used to resolve a `LazySrcLoc`.
///
/// CIR instructions store small, declaration-relative locations so that
/// copying a declaration into another AST (incremental reparsing) does not
/// require rewriting the location of every instruction. `Decl` supplies
/// the absolute base needed to materialize a `SrcLoc`.
struct Decl {
    FileID file_id = INVALID_FILE_ID;  ///< File that owns the declaration.
    std::uint32_t byte_offset =
        0;  ///< Absolute byte offset of the declaration.
    std::uint32_t node_offset = 0;  ///< Base AST node index of the declaration.
};

/// A dense, lazily resolved source location.
///
/// The tag determines how `payload` is interpreted. `ByteAbs` is the only
/// variant emitted by the current lowering pipeline; the declaration
/// relative variants exist for SSA-style and incremental lowering that
/// needs to re-base instructions when a declaration is copied.
struct LazySrcLoc {
    /// How the payload is resolved into an absolute byte offset.
    enum class Tag : std::uint8_t {
        Unneeded,          ///< No source location is attached.
        EntireFile,        ///< The whole owning declaration/file.
        ByteAbs,           ///< Absolute byte offset.
        TokenAbs,          ///< Absolute token index (requires AST context).
        NodeAbs,           ///< Absolute AST node index (requires AST context).
        ByteOffset,        ///< Byte offset relative to the owning declaration.
        TokenOffset,       ///< Token index relative to the declaration.
        NodeOffset,        ///< AST node index relative to the declaration.
        NodeOffsetBinLhs,  ///< Node-relative location of a binary left operand.
        NodeOffsetBinRhs,  ///< Node-relative location of a binary right
                           ///< operand.
    };

    Tag tag = Tag::Unneeded;  ///< Interpretation of the payload.

    union {
        std::uint32_t abs = 0;     ///< Absolute byte/token/node index.
        std::uint32_t offset;      ///< Declaration-relative byte/token offset.
        std::int32_t node_offset;  ///< Declaration-relative node offset.
    };

    /// Returns a location that carries no source information.
    /// @return Default-constructed, `Unneeded` location.
    static constexpr LazySrcLoc unneeded() noexcept { return LazySrcLoc{}; }

    /// Returns a location that points at the whole owning file/declaration.
    /// @return Location tagged `EntireFile`.
    static constexpr LazySrcLoc entire_file() noexcept {
        LazySrcLoc location;
        location.tag = Tag::EntireFile;
        return location;
    }

    /**
     * @brief Creates an absolute byte-offset location.
     *
     * @param[in] byte Zero-based byte offset.
     * @return Location tagged `ByteAbs`.
     */
    static constexpr LazySrcLoc byte_abs(std::uint32_t byte) noexcept {
        LazySrcLoc location;
        location.tag = Tag::ByteAbs;
        location.abs = byte;
        return location;
    }

    /**
     * @brief Creates an absolute token-index location.
     *
     * @param[in] token Token index.
     * @return Location tagged `TokenAbs`.
     */
    static constexpr LazySrcLoc token_abs(std::uint32_t token) noexcept {
        LazySrcLoc location;
        location.tag = Tag::TokenAbs;
        location.abs = token;
        return location;
    }

    /**
     * @brief Creates an absolute AST-node location.
     *
     * @param[in] node AST node index.
     * @return Location tagged `NodeAbs`.
     */
    static constexpr LazySrcLoc node_abs(std::uint32_t node) noexcept {
        LazySrcLoc location;
        location.tag = Tag::NodeAbs;
        location.abs = node;
        return location;
    }

    /**
     * @brief Creates a declaration-relative byte-offset location.
     *
     * @param[in] offset Offset from the declaration base.
     * @return Location tagged `ByteOffset`.
     */
    static constexpr LazySrcLoc byte_offset(std::uint32_t offset) noexcept {
        LazySrcLoc location;
        location.tag = Tag::ByteOffset;
        location.offset = offset;
        return location;
    }

    /**
     * @brief Creates a declaration-relative token-index location.
     *
     * @param[in] offset Token offset from the declaration base.
     * @return Location tagged `TokenOffset`.
     */
    static constexpr LazySrcLoc token_offset(std::uint32_t offset) noexcept {
        LazySrcLoc location;
        location.tag = Tag::TokenOffset;
        location.offset = offset;
        return location;
    }

    /**
     * @brief Creates a declaration-relative node location.
     *
     * @param[in] offset Node offset from the declaration base.
     * @return Location tagged `NodeOffset`.
     */
    static constexpr LazySrcLoc node_relative(std::int32_t offset) noexcept {
        LazySrcLoc location;
        location.tag = Tag::NodeOffset;
        location.node_offset = offset;
        return location;
    }

    /// Returns true when no source location should be rendered.
    [[nodiscard]] constexpr bool is_unneeded() const noexcept {
        return tag == Tag::Unneeded;
    }
};

/// Resolves a lazy location against an owning declaration.
///
/// Absolute token/node and token-relative variants require AST tables that
/// CIR does not own, so they fall back to the declaration base and diagnostics
/// still point at a useful line. Byte-based variants resolve exactly, and
/// node-relative variants add their offset to the declaration's byte offset.
///
/// @param[in] lazy Location to resolve.
/// @param[in] decl Declaration context that supplies the absolute base.
/// @return The resolved absolute byte location.
[[nodiscard]] constexpr SrcLoc resolve_lazy_src(LazySrcLoc lazy,
                                                const Decl& decl) noexcept {
    switch (lazy.tag) {
        case LazySrcLoc::Tag::Unneeded:
        case LazySrcLoc::Tag::EntireFile:
            return SrcLoc{decl.file_id, decl.byte_offset};
        case LazySrcLoc::Tag::ByteAbs:
            return SrcLoc{decl.file_id, lazy.abs};
        case LazySrcLoc::Tag::TokenAbs:
        case LazySrcLoc::Tag::NodeAbs:
        case LazySrcLoc::Tag::TokenOffset:
            return SrcLoc{decl.file_id, decl.byte_offset};
        case LazySrcLoc::Tag::ByteOffset:
            return SrcLoc{decl.file_id, decl.byte_offset + lazy.offset};
        case LazySrcLoc::Tag::NodeOffset:
        case LazySrcLoc::Tag::NodeOffsetBinLhs:
        case LazySrcLoc::Tag::NodeOffsetBinRhs:
            return SrcLoc{decl.file_id,
                          decl.byte_offset +
                              static_cast<std::uint32_t>(lazy.node_offset)};
    }
    return SrcLoc{decl.file_id, decl.byte_offset};
}

/// File-identified half-open source range.
///
/// `main` is the file that owns the primary spelling of the span. For
/// macro-expanded or imported locations it can differ from the file that
/// contains `start`. This mirrors Zig's `SrcSpan` shape and remains useful
/// once the compiler grows include and macro provenance.
struct SrcSpan {
    std::uint32_t start = 0;  ///< Zero-based start byte offset.
    std::uint32_t end = 0;    ///< Zero-based end byte offset (exclusive).
    std::uint32_t main = 0;   ///< FileID of the primary spelling.

    /// Returns true when the span names a real source file.
    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return main != INVALID_FILE_ID;
    }

    /// Returns the file that owns the primary spelling.
    [[nodiscard]] constexpr FileID file_id() const noexcept {
        return static_cast<FileID>(main);
    }

    /// Returns the number of bytes covered by the span.
    [[nodiscard]] constexpr std::uint32_t length() const noexcept {
        return end > start ? end - start : 0;
    }
};

/// File-identified source range used by parse errors and diagnostics.
struct SourceSpan {
    FileID file_id = INVALID_FILE_ID;  ///< Owning source file.
    std::uint32_t start_offset = 0;    ///< Zero-based start byte offset.
    std::uint32_t end_offset = 0;  ///< Zero-based end byte offset (exclusive).

    /// Returns true when the span references a registered file.
    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return file_id != INVALID_FILE_ID;
    }

    /// Converts to the compact `SrcSpan` representation.
    /// @return Equivalent `SrcSpan`.
    [[nodiscard]] constexpr SrcSpan to_span() const noexcept {
        return SrcSpan{start_offset, end_offset,
                       static_cast<std::uint32_t>(file_id)};
    }
};

}  // namespace cora::core

#endif  // CORA_SUPPORT_SOURCELOCATION_H
