#include <Cora/Cache/Hash.h>
#include <Cora/Support/Fsync.h>

#include <blake3.h>
#include <cstring>

namespace cora::cache {
namespace {
static_assert(sizeof(blake3_hasher) <= 2048,
              "blake3_hasher exceeds inline state buffer");
static_assert(alignof(blake3_hasher) <= 16,
              "blake3_hasher alignment exceeds inline state alignment");

[[nodiscard]] blake3_hasher* as_hasher(void* buf) noexcept {
    return static_cast<blake3_hasher*>(buf);
}

[[nodiscard]] const blake3_hasher* as_hasher(const void* buf) noexcept {
    return static_cast<const blake3_hasher*>(buf);
}

[[nodiscard]] int hex_digit(char ch) noexcept {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}
}  // namespace

bool Hash::is_zero() const noexcept {
    for (const std::uint8_t b : bytes) {
        if (b != 0) {
            return false;
        }
    }
    return true;
}

std::string Hash::to_hex() const {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(SIZE * 2);
    for (std::size_t i = 0; i < SIZE; ++i) {
        out[2 * i] = kHex[(bytes[i] >> 4) & 0x0fU];
        out[2 * i + 1] = kHex[bytes[i] & 0x0fU];
    }
    return out;
}

std::optional<Hash> Hash::from_hex(std::string_view hex) noexcept {
    if (hex.size() != SIZE * 2) {
        return std::nullopt;
    }
    Hash result;
    for (std::size_t i = 0; i < SIZE; ++i) {
        const int hi = hex_digit(hex[2 * i]);
        const int lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return std::nullopt;
        }
        result.bytes[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return result;
}

Hasher::Hasher(ImplTag) {}

Hasher::Hasher() { blake3_hasher_init(as_hasher(state_.data())); }

Hasher Hasher::derive(std::string_view context) {
    Hasher h(ImplTag{});
    blake3_hasher_init_derive_key_raw(as_hasher(h.state_.data()),
                                      context.data(), context.size());
    return h;
}

void Hasher::reset() { blake3_hasher_reset(as_hasher(state_.data())); }

void Hasher::update(std::span<const std::uint8_t> data) {
    if (!data.empty()) {
        blake3_hasher_update(as_hasher(state_.data()), data.data(),
                             data.size());
    }
}

void Hasher::update(std::span<const std::byte> data) {
    if (!data.empty()) {
        blake3_hasher_update(as_hasher(state_.data()), data.data(),
                             data.size());
    }
}

void Hasher::update(const void* data, std::size_t size) {
    if (size != 0) {
        blake3_hasher_update(as_hasher(state_.data()), data, size);
    }
}

void Hasher::update(std::string_view text) {
    if (!text.empty()) {
        blake3_hasher_update(as_hasher(state_.data()), text.data(),
                             text.size());
    }
}

void Hasher::update_u8(std::uint8_t value) {
    blake3_hasher_update(as_hasher(state_.data()), &value, 1);
}

void Hasher::update_u16(std::uint16_t value) {
    const std::uint8_t le[2] = {
        static_cast<std::uint8_t>(value & 0xffU),
        static_cast<std::uint8_t>((value >> 8) & 0xffU),
    };
    blake3_hasher_update(as_hasher(state_.data()), le, sizeof(le));
}

void Hasher::update_u32(std::uint32_t value) {
    const std::uint8_t le[4] = {
        static_cast<std::uint8_t>(value & 0xffU),
        static_cast<std::uint8_t>((value >> 8) & 0xffU),
        static_cast<std::uint8_t>((value >> 16) & 0xffU),
        static_cast<std::uint8_t>((value >> 24) & 0xffU),
    };
    blake3_hasher_update(as_hasher(state_.data()), le, sizeof(le));
}

void Hasher::update_u64(std::uint64_t value) {
    std::uint8_t le[8];
    for (int i = 0; i < 8; ++i) {
        le[i] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xffU);
    }
    blake3_hasher_update(as_hasher(state_.data()), le, sizeof(le));
}

void Hasher::update_str(std::string_view text) {
    update_u32(static_cast<std::uint32_t>(text.size()));
    update(text);
}

void Hasher::update_hash(const Hash& hash) { update(hash.bytes); }

Hash Hasher::finalize() const {
    Hash out;
    blake3_hasher_finalize(as_hasher(state_.data()), out.bytes.data(),
                           out.bytes.size());
    return out;
}

Hash hash_bytes(std::span<const std::uint8_t> data) {
    Hasher h;
    h.update(data);
    return h.finalize();
}

Hash hash_bytes(std::string_view text) {
    Hasher h;
    h.update(text);
    return h.finalize();
}

std::optional<Hash> hash_file(const std::filesystem::path& path) {
    try {
        Hasher hasher;
        support::read_file_chunks(
            path, [&hasher](std::span<const std::uint8_t> chunk) {
                hasher.update(chunk);
            });
        return hasher.finalize();
    } catch (const support::CacheError&) {
        return std::nullopt;
    }
}

Hash derive_key(std::string_view context, std::span<const std::uint8_t> data) {
    Hasher h = Hasher::derive(context);
    h.update(data);
    return h.finalize();
}

Hash derive_key(std::string_view context, std::string_view text) {
    Hasher h = Hasher::derive(context);
    h.update(text);
    return h.finalize();
}
}  // namespace cora::cache

std::size_t std::hash<cora::cache::Hash>::operator()(
    const cora::cache::Hash& h) const noexcept {
    std::size_t result = 0;
    static_assert(sizeof(std::size_t) <= cora::cache::Hash::SIZE);
    std::memcpy(&result, h.bytes.data(), sizeof(result));
    return result;
}
