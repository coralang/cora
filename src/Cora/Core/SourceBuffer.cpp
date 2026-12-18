/**
 * @file SourceBuffer.cpp
 * @brief Implements file loading, BOM handling, and strict UTF-8 validation.
 *
 * The validator uses an eight-byte SWAR ASCII fast path and falls back to
 * exact code-point checks for non-ASCII input. Defining `CORA_USE_SIMDUTF`
 * replaces that scan with `simdutf::validate_utf8_with_errors`; all BOM and
 * embedded-NUL policy stays in this file either way.
 */

#include <Cora/Core/SourceBuffer.h>

#include <cstring>
#include <fstream>
#include <limits>
#include <string>

#ifdef CORA_USE_SIMDUTF
#include <simdutf.h>
#endif

namespace cora::core {
namespace {
constexpr std::uint64_t ASCII_MASK = 0x8080808080808080ULL;

/**
 * @brief Returns true when `byte` is a UTF-8 continuation byte.
 *
 * @param[in] byte Byte to classify.
 * @return True for `0x80..0xBF`.
 */
[[nodiscard]] constexpr bool is_continuation(unsigned char byte) noexcept {
    return (byte & 0xC0U) == 0x80U;
}

/**
 * @brief Returns the offset of the first embedded NUL, if any.
 *
 * @param[in] bytes Bytes to scan.
 * @return Byte offset, or `std::nullopt`.
 */
[[nodiscard]] std::optional<std::uint32_t> find_embedded_nul(
    std::string_view bytes) noexcept {
    if (bytes.empty()) {
        return std::nullopt;
    }
    const void* found = std::memchr(bytes.data(), '\0', bytes.size());
    if (found == nullptr) {
        return std::nullopt;
    }
    const auto* at = static_cast<const char*>(found);
    return static_cast<std::uint32_t>(at - bytes.data());
}

/**
 * @brief Checks whether `bytes` starts with a byte sequence.
 *
 * @param[in] bytes Buffer to inspect.
 * @param[in] prefix Expected prefix.
 * @return True when the prefix is present.
 */
[[nodiscard]] bool starts_with(
    std::string_view bytes,
    std::initializer_list<unsigned char> prefix) noexcept {
    if (bytes.size() < prefix.size()) {
        return false;
    }
    std::size_t index = 0;
    for (const unsigned char expected : prefix) {
        if (static_cast<unsigned char>(bytes[index]) != expected) {
            return false;
        }
        ++index;
    }
    return true;
}
}  // namespace

const char* source_load_error_name(SourceLoadErrorKind kind) noexcept {
    switch (kind) {
        case SourceLoadErrorKind::None:
            return "none";
        case SourceLoadErrorKind::FileNotFound:
            return "file-not-found";
        case SourceLoadErrorKind::ReadError:
            return "read-error";
        case SourceLoadErrorKind::FileTooLarge:
            return "file-too-large";
        case SourceLoadErrorKind::Utf16Bom:
            return "utf16-bom";
        case SourceLoadErrorKind::Utf32Bom:
            return "utf32-bom";
        case SourceLoadErrorKind::InvalidUtf8:
            return "invalid-utf8";
        case SourceLoadErrorKind::EmbeddedNul:
            return "embedded-nul";
    }
    return "unknown";
}

std::string describe_source_load_error(const SourceLoadError& error,
                                       std::string_view path) {
    std::string message;
    if (!path.empty()) {
        message += '\'';
        message += path;
        message += "': ";
    }

    switch (error.kind) {
        case SourceLoadErrorKind::None:
            message += "no source error";
            break;
        case SourceLoadErrorKind::FileNotFound:
            message += "cannot open source file";
            break;
        case SourceLoadErrorKind::ReadError:
            message += "cannot read source file";
            break;
        case SourceLoadErrorKind::FileTooLarge:
            message += "source file exceeds the maximum size of ";
            message += std::to_string(SourceBuffer::MAX_SIZE);
            message += " bytes";
            break;
        case SourceLoadErrorKind::Utf16Bom:
            message +=
                "UTF-16 byte order mark is not supported; "
                "source files must be UTF-8";
            break;
        case SourceLoadErrorKind::Utf32Bom:
            message +=
                "UTF-32 byte order mark is not supported; "
                "source files must be UTF-8";
            break;
        case SourceLoadErrorKind::InvalidUtf8:
            message += "invalid UTF-8 sequence at byte ";
            message += std::to_string(error.byte_offset);
            break;
        case SourceLoadErrorKind::EmbeddedNul:
            message += "embedded NUL byte at offset ";
            message += std::to_string(error.byte_offset);
            break;
    }
    return message;
}

bool validate_utf8(std::string_view bytes,
                   std::uint32_t& error_offset) noexcept {
    error_offset = 0;
    const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
    const std::size_t size = bytes.size();

#ifdef CORA_USE_SIMDUTF
    const simdutf::result result = simdutf::validate_utf8_with_errors(
        reinterpret_cast<const char*>(data), size);
    if (result.error != simdutf::error_code::SUCCESS) {
        error_offset = static_cast<std::uint32_t>(result.count);
        return false;
    }
    return true;
#else
    const auto fail = [&error_offset](std::size_t offset) noexcept {
        error_offset = static_cast<std::uint32_t>(offset);
        return false;
    };

    std::size_t index = 0;
    while (index < size) {
        // Fast path: eight ASCII bytes at a time. A set high bit means the
        // word contains a non-ASCII byte, so fall through to exact checks
        // for one code point at a time until the next ASCII word.
        if (index + sizeof(std::uint64_t) <= size) {
            std::uint64_t word = 0;
            std::memcpy(&word, data + index, sizeof(word));
            if ((word & ASCII_MASK) == 0) {
                index += sizeof(word);
                continue;
            }
        }

        const unsigned char lead = data[index];
        if (lead < 0x80U) {
            ++index;
            continue;
        }

        // 0x80..0xBF are stray continuation bytes and 0xC0/0xC1 are always
        // overlong two-byte leads.
        if (lead < 0xC2U) {
            return fail(index);
        }

        if (lead <= 0xDFU) {
            if (index + 1 >= size) {
                return fail(index);
            }
            if (!is_continuation(data[index + 1])) {
                return fail(index + 1);
            }
            index += 2;
            continue;
        }

        if (lead <= 0xEFU) {
            if (index + 2 >= size) {
                return fail(index);
            }
            const unsigned char second = data[index + 1];
            const unsigned char third = data[index + 2];
            if (!is_continuation(second)) {
                return fail(index + 1);
            }
            if (!is_continuation(third)) {
                return fail(index + 2);
            }
            // E0 80..9F is overlong; ED A0..BF encodes a surrogate.
            if ((lead == 0xE0U && second < 0xA0U) ||
                (lead == 0xEDU && second >= 0xA0U)) {
                return fail(index);
            }
            index += 3;
            continue;
        }

        if (lead <= 0xF4U) {
            if (index + 3 >= size) {
                return fail(index);
            }
            const unsigned char second = data[index + 1];
            const unsigned char third = data[index + 2];
            const unsigned char fourth = data[index + 3];
            if (!is_continuation(second)) {
                return fail(index + 1);
            }
            if (!is_continuation(third)) {
                return fail(index + 2);
            }
            if (!is_continuation(fourth)) {
                return fail(index + 3);
            }
            // F0 80..8F is overlong; F4 90..BF exceeds U+10FFFF.
            if ((lead == 0xF0U && second < 0x90U) ||
                (lead == 0xF4U && second >= 0x90U)) {
                return fail(index);
            }
            index += 4;
            continue;
        }

        // 0xF5..0xFF can never appear in UTF-8.
        return fail(index);
    }
    return true;
#endif
}

Result<SourceBuffer, SourceLoadError> SourceBuffer::from_bytes(
    std::string bytes, SourceBufferOptions options) {
    if (bytes.size() > MAX_SIZE) {
        return SourceBufferResult::failure(
            SourceLoadError{SourceLoadErrorKind::FileTooLarge, 0});
    }

    // UTF-32 BOMs must be recognized before their UTF-16 prefixes.
    const std::string_view raw(bytes);
    if (starts_with(raw, {0x00, 0x00, 0xFE, 0xFF}) ||
        starts_with(raw, {0xFF, 0xFE, 0x00, 0x00})) {
        return SourceBufferResult::failure(
            SourceLoadError{SourceLoadErrorKind::Utf32Bom, 0});
    }
    if (starts_with(raw, {0xFF, 0xFE}) || starts_with(raw, {0xFE, 0xFF})) {
        return SourceBufferResult::failure(
            SourceLoadError{SourceLoadErrorKind::Utf16Bom, 0});
    }

    std::uint32_t bom_size = 0;
    if (starts_with(raw, {0xEF, 0xBB, 0xBF})) {
        bom_size = 3;
        bytes.erase(0, 3);
    }

    if (!options.allow_embedded_nul) {
        if (const auto nul = find_embedded_nul(bytes); nul.has_value()) {
            return SourceBufferResult::failure(
                SourceLoadError{SourceLoadErrorKind::EmbeddedNul, *nul});
        }
    }

    std::uint32_t error_offset = 0;
    if (!validate_utf8(bytes, error_offset)) {
        return SourceBufferResult::failure(
            SourceLoadError{SourceLoadErrorKind::InvalidUtf8, error_offset});
    }

    SourceBuffer buffer;
    buffer.storage_ = std::move(bytes);
    buffer.bom_size_ = bom_size;
    return SourceBufferResult::success(std::move(buffer));
}

Result<SourceBuffer, SourceLoadError> SourceBuffer::load(
    const std::string& path, SourceBufferOptions options) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.is_open()) {
        return SourceBufferResult::failure(
            SourceLoadError{SourceLoadErrorKind::FileNotFound, 0});
    }

    const std::streampos end = input.tellg();
    if (end == std::streampos(std::streamoff(-1))) {
        return SourceBufferResult::failure(
            SourceLoadError{SourceLoadErrorKind::ReadError, 0});
    }
    const auto length =
        static_cast<std::uint64_t>(static_cast<std::streamoff>(end));
    if (length > MAX_SIZE) {
        return SourceBufferResult::failure(
            SourceLoadError{SourceLoadErrorKind::FileTooLarge, 0});
    }

    std::string bytes(static_cast<std::size_t>(length), '\0');
    input.seekg(0, std::ios::beg);
    if (!bytes.empty()) {
        input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!input) {
            return SourceBufferResult::failure(
                SourceLoadError{SourceLoadErrorKind::ReadError, 0});
        }
    }
    return from_bytes(std::move(bytes), options);
}

}  // namespace cora::core
