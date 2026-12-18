#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace cora::cache {
/**
 * @brief Fixed 32-byte BLAKE3 cryptographic digest.
 */
struct Hash {
    static constexpr std::size_t SIZE = 32;
    std::array<std::uint8_t, SIZE> bytes{};

    /// @brief Returns the all-zero digest.
    [[nodiscard]] static constexpr Hash zero() noexcept { return Hash{}; }

    [[nodiscard]] bool is_zero() const noexcept;

    /// @brief Alias for `is_zero` using the specification's spelling.
    [[nodiscard]] bool isZero() const noexcept { return is_zero(); }

    [[nodiscard]] std::string to_hex() const;

    /// @brief Alias for `to_hex` using the specification's spelling.
    [[nodiscard]] std::string toHex() const { return to_hex(); }

    [[nodiscard]] static std::optional<Hash> from_hex(
        std::string_view hex) noexcept;

    /// @brief Alias for `from_hex` using the specification's spelling.
    [[nodiscard]] static std::optional<Hash> fromHex(
        std::string_view hex) noexcept {
        return from_hex(hex);
    }

    /// @brief Returns the raw digest bytes.
    [[nodiscard]] const std::uint8_t* data() const noexcept {
        return bytes.data();
    }

    [[nodiscard]] std::uint8_t* data() noexcept { return bytes.data(); }

    /// @brief Returns the number of raw digest bytes (32).
    [[nodiscard]] static constexpr std::size_t size() noexcept { return SIZE; }

    auto operator<=>(const Hash&) const = default;
};

/**
 * @brief Streaming BLAKE3 hasher supporting unkeyed and derived-key modes.
 */
class Hasher {
   public:
    /// @brief Constructs an unkeyed BLAKE3 hasher.
    Hasher();

    /// @brief Constructs a domain-separated BLAKE3 key-derivation hasher.
    [[nodiscard]] static Hasher derive(std::string_view context);

    void reset();
    void update(std::span<const std::uint8_t> data);
    void update(std::span<const std::byte> data);
    void update(const void* data, std::size_t size);
    void update(std::string_view text);
    void update_u8(std::uint8_t value);
    void update_u16(std::uint16_t value);
    void update_u32(std::uint32_t value);
    void update_u64(std::uint64_t value);
    /// @brief Feeds `u32(text.size())` followed by raw bytes.
    void update_str(std::string_view text);
    void update_hash(const Hash& hash);

    /// @brief Compatibility aliases using the specification's spelling.
    void updateU8(std::uint8_t value) { update_u8(value); }

    void updateU16(std::uint16_t value) { update_u16(value); }

    void updateU32(std::uint32_t value) { update_u32(value); }

    void updateU64(std::uint64_t value) { update_u64(value); }

    void updateStr(std::string_view text) { update_str(text); }

    void updateHash(const Hash& hash) { update_hash(hash); }

    [[nodiscard]] Hash finalize() const;

   private:
    struct ImplTag {};
    explicit Hasher(ImplTag);

    // Generous aligned inline buffer for `blake3_hasher` (verified by
    // static_assert in Hash.cpp).
    alignas(16) std::array<std::uint8_t, 2048> state_{};
};

/// @brief Computes an unkeyed BLAKE3 digest over `data`.
[[nodiscard]] Hash hash_bytes(std::span<const std::uint8_t> data);
/// @brief Computes an unkeyed BLAKE3 digest over `text`.
[[nodiscard]] Hash hash_bytes(std::string_view text);
/// @brief Computes an unkeyed BLAKE3 digest of the file at `path`.
[[nodiscard]] std::optional<Hash> hash_file(const std::filesystem::path& path);

/// @brief Computes a single-shot BLAKE3 derived-key digest.
[[nodiscard]] Hash derive_key(std::string_view context,
                              std::span<const std::uint8_t> data);
/// @brief Computes a single-shot BLAKE3 derived-key digest over `text`.
[[nodiscard]] Hash derive_key(std::string_view context, std::string_view text);
}  // namespace cora::cache

template <>
struct std::hash<cora::cache::Hash> {
    [[nodiscard]] std::size_t operator()(
        const cora::cache::Hash& h) const noexcept;
};
