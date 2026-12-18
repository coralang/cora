/**
 * @file SourceBuffer.h
 * @brief Defines the owning, NUL-terminated source buffer and the strict
 *        upfront UTF-8 validation that runs before lexing.
 *
 * The lexer contract is intentionally narrow: every buffer produced here is
 * strictly valid UTF-8 and keeps a terminating NUL at `data()[size()]`, so a
 * byte-level lexer may index the sentinel and skip non-ASCII sequences without
 * decoding them. Validation happens exactly once, while the file is loaded or
 * replaced, so malformed input never reaches the tokenizer.
 *
 * Errors are reported by value through `Result` and carry the byte offset of
 * the first offending sequence. No loader path throws.
 */
#ifndef CORA_SUPPORT_SOURCEBUFFER_H
#define CORA_SUPPORT_SOURCEBUFFER_H

#include <cassert>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

/** @brief File identities, source locations, and source ranges. */
namespace cora::core {

/**
 * @brief Why a source buffer could not be loaded or validated.
 */
enum class SourceLoadErrorKind : std::uint8_t {
    None,          ///< No error.
    FileNotFound,  ///< The file could not be opened.
    ReadError,     ///< The file was opened but could not be read fully.
    FileTooLarge,  ///< The content exceeds `SourceBuffer::MAX_SIZE` bytes.
    Utf16Bom,      ///< A UTF-16 byte order mark was found.
    Utf32Bom,      ///< A UTF-32 byte order mark was found.
    InvalidUtf8,   ///< The content is not strict UTF-8.
    EmbeddedNul,   ///< A NUL byte was found while the policy rejects it.
};

/**
 * @brief Returns the stable lowercase name of `kind`.
 *
 * @param[in] kind Error classification.
 * @return Name such as `"invalid-utf8"` or `"none"`.
 */
[[nodiscard]] const char* source_load_error_name(
    SourceLoadErrorKind kind) noexcept;

/**
 * @brief A loader/validator failure with its precise byte offset.
 *
 * `byte_offset` is relative to the returned logical content view. When a
 * UTF-8 BOM was present, add `SourceBuffer::bom_size()` to obtain the
 * physical file offset.
 */
struct SourceLoadError {
    SourceLoadErrorKind kind = SourceLoadErrorKind::None;  ///< Classification.
    std::uint32_t byte_offset = 0;  ///< First invalid byte, when applicable.

    /// @brief Returns true when the operation succeeded.
    [[nodiscard]] constexpr bool ok() const noexcept {
        return kind == SourceLoadErrorKind::None;
    }

    /// @brief Returns true when the operation failed.
    [[nodiscard]] constexpr explicit operator bool() const noexcept {
        return !ok();
    }
};

/**
 * @brief Formats a loader failure for a diagnostic message.
 *
 * @param[in] error Failure to describe.
 * @param[in] path Optional source path prepended to the message.
 * @return Human-readable, allocation-owning message.
 */
[[nodiscard]] std::string describe_source_load_error(
    const SourceLoadError& error, std::string_view path = {});

/**
 * @brief Minimal no-exception result carrying a value or an error.
 *
 * @tparam T Success value type.
 * @tparam E Error value type.
 */
template <typename T, typename E>
class Result {
   public:
    Result() = delete;
    Result(const Result&) = default;
    Result(Result&&) noexcept = default;
    Result& operator=(const Result&) = default;
    Result& operator=(Result&&) noexcept = default;

    /**
     * @brief Creates a successful result.
     *
     * @param[in] value Produced value.
     * @return Result holding `value`.
     */
    [[nodiscard]] static Result success(T value) {
        return Result(std::optional<T>(std::move(value)), E{});
    }

    /**
     * @brief Creates a failed result.
     *
     * @param[in] error Failure description.
     * @return Result holding `error`.
     */
    [[nodiscard]] static Result failure(E error) {
        return Result(std::nullopt, std::move(error));
    }

    /// @brief Returns true when a value is present.
    [[nodiscard]] bool has_value() const noexcept { return value_.has_value(); }

    /// @brief Returns true when a value is present.
    [[nodiscard]] explicit operator bool() const noexcept {
        return has_value();
    }

    /// @brief Returns the success value; the result must hold one.
    [[nodiscard]] T& value() & {
        assert(value_.has_value());
        return *value_;
    }
    /// @brief Returns the success value; the result must hold one.
    [[nodiscard]] const T& value() const& {
        assert(value_.has_value());
        return *value_;
    }
    /// @brief Returns and moves the success value; the result must hold one.
    [[nodiscard]] T&& value() && {
        assert(value_.has_value());
        return std::move(*value_);
    }

    /// @brief Returns the failure value; the result must hold one.
    [[nodiscard]] E& error() & {
        assert(!value_.has_value());
        return error_;
    }
    /// @brief Returns the failure value; the result must hold one.
    [[nodiscard]] const E& error() const& {
        assert(!value_.has_value());
        return error_;
    }

   private:
    Result(std::optional<T> value, E error)
        : value_(std::move(value)), error_(std::move(error)) {}

    std::optional<T> value_;  ///< Present on success.
    E error_{};               ///< Meaningful on failure.
};

/**
 * @brief Policy used while loading and validating a source buffer.
 */
struct SourceBufferOptions {
    /**
     * @brief Whether embedded NUL bytes are accepted.
     *
     * Cora rejects NUL by default because it has no in-source use and a
     * stray NUL usually means a binary or wrongly decoded file. Languages
     * that permit NUL in comments or strings can opt in.
     */
    bool allow_embedded_nul = false;
};

/**
 * @brief Validates a byte range as strict UTF-8.
 *
 * Rejects overlong encodings, UTF-16 surrogate halves (U+D800..U+DFFF),
 * code points above U+10FFFF, truncated sequences, and stray continuation
 * bytes. ASCII runs are skipped eight bytes at a time with a SWAR fast
 * path. Define `CORA_USE_SIMDUTF` to delegate to
 * `simdutf::validate_utf8_with_errors` instead; the NUL policy remains
 * local to the loader.
 *
 * @param[in] bytes Bytes to validate; may contain no terminator.
 * @param[out] error_offset Start of the first invalid sequence, or 0 when
 *        the range is valid.
 * @return True when `bytes` is strict UTF-8.
 */
[[nodiscard]] bool validate_utf8(std::string_view bytes,
                                 std::uint32_t& error_offset) noexcept;

/**
 * @brief Owns one NUL-terminated, strictly UTF-8 source buffer.
 *
 * The logical content never contains a UTF-8 BOM: a leading BOM is
 * detected and stripped, and its length is retained in `bom_size()` so
 * file-relative offsets can still be reconstructed. UTF-16 and UTF-32
 * BOMs are rejected during loading.
 *
 * `data()[size()]` is always `'\0'`, including for empty buffers.
 */
class SourceBuffer {
   public:
    /**
     * @brief Maximum accepted content size: `UINT32_MAX - 1` bytes.
     *
     * Keeping one byte below `UINT32_MAX` leaves room for the sentinel and
     * guarantees that a 32-bit byte offset can address every byte plus the
     * terminator without overflowing.
     */
    static constexpr std::size_t MAX_SIZE =
        static_cast<std::size_t>(UINT32_MAX) - 1;

    /// @brief Creates an empty, valid buffer.
    SourceBuffer() = default;
    SourceBuffer(const SourceBuffer&) = default;
    SourceBuffer(SourceBuffer&&) noexcept = default;
    SourceBuffer& operator=(const SourceBuffer&) = default;
    SourceBuffer& operator=(SourceBuffer&&) noexcept = default;
    ~SourceBuffer() = default;

    /// @brief Returns the first logical byte.
    [[nodiscard]] const char* data() const noexcept { return storage_.data(); }
    /// @brief Returns the logical content size, excluding the sentinel.
    [[nodiscard]] std::size_t size() const noexcept { return storage_.size(); }
    /// @brief Returns true when the logical content is empty.
    [[nodiscard]] bool empty() const noexcept { return storage_.empty(); }
    /// @brief Returns the logical content as a view.
    [[nodiscard]] std::string_view view() const noexcept { return storage_; }
    /// @brief Returns the owned logical content.
    [[nodiscard]] const std::string& text() const noexcept { return storage_; }
    /// @brief Returns one logical byte.
    [[nodiscard]] char operator[](std::size_t index) const noexcept {
        return storage_[index];
    }
    /// @brief Returns true when a UTF-8 BOM was stripped during loading.
    [[nodiscard]] bool had_utf8_bom() const noexcept { return bom_size_ != 0; }
    /// @brief Returns the number of stripped UTF-8 BOM bytes (0 or 3).
    [[nodiscard]] std::uint32_t bom_size() const noexcept { return bom_size_; }
    /**
     * @brief Maps a logical content offset to the physical file offset.
     *
     * @param[in] logical_offset Offset relative to `view()`.
     * @return Offset relative to the original file buffer.
     */
    [[nodiscard]] std::uint32_t file_offset(
        std::uint32_t logical_offset) const noexcept {
        return logical_offset + bom_size_;
    }

    /**
     * @brief Validates and adopts `bytes`.
     *
     * @param[in] bytes Raw file content, which may start with a BOM.
     * @param[in] options Loader policy.
     * @return Owning buffer or the first load/validation error.
     */
    [[nodiscard]] static Result<SourceBuffer, SourceLoadError> from_bytes(
        std::string bytes, SourceBufferOptions options = {});

    /**
     * @brief Reads, validates, and adopts a file from disk.
     *
     * @param[in] path Filesystem path.
     * @param[in] options Loader policy.
     * @return Owning buffer or a load/validation error.
     */
    [[nodiscard]] static Result<SourceBuffer, SourceLoadError> load(
        const std::string& path, SourceBufferOptions options = {});

   private:
    std::string
        storage_;  ///< Logical content; `c_str()` supplies the sentinel.
    std::uint32_t bom_size_ = 0;  ///< Number of stripped UTF-8 BOM bytes.
};

/// @brief Result type returned by the source loader and validator.
using SourceBufferResult = Result<SourceBuffer, SourceLoadError>;

}  // namespace cora::core

#endif  // CORA_SUPPORT_SOURCEBUFFER_H
