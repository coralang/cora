#include <Cora/Cache/ManifestFormat.h>

#include <cstring>
#include <string_view>

namespace cora::cache {
namespace {
constexpr std::uint8_t kMagic[4] = {'C', 'R', 'M', '1'};
constexpr std::string_view kExpectedVersion = "cora-manifest-v1";
constexpr std::uint32_t kMaxVectorLen = 10'000'000U;

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xffU));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffU));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xffU));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xffU));
}

void append_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xffU));
    }
}

void append_str(std::vector<std::uint8_t>& out, std::string_view s) {
    append_u32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

void append_hash(std::vector<std::uint8_t>& out, const Hash& h) {
    out.insert(out.end(), h.bytes.begin(), h.bytes.end());
}

class Reader {
   public:
    explicit Reader(std::span<const std::uint8_t> data) : data_(data) {}

    [[nodiscard]] bool read_bytes(void* dst, std::size_t n) noexcept {
        if (n > data_.size() - pos_) {
            return false;
        }
        if (n != 0) {
            std::memcpy(dst, data_.data() + pos_, n);
            pos_ += n;
        }
        return true;
    }

    [[nodiscard]] bool read_u32(std::uint32_t& out) noexcept {
        std::uint8_t b[4];
        if (!read_bytes(b, sizeof(b))) {
            return false;
        }
        out = static_cast<std::uint32_t>(b[0]) |
              (static_cast<std::uint32_t>(b[1]) << 8) |
              (static_cast<std::uint32_t>(b[2]) << 16) |
              (static_cast<std::uint32_t>(b[3]) << 24);
        return true;
    }

    [[nodiscard]] bool read_u64(std::uint64_t& out) noexcept {
        std::uint8_t b[8];
        if (!read_bytes(b, sizeof(b))) {
            return false;
        }
        out = 0;
        for (int i = 0; i < 8; ++i) {
            out |= static_cast<std::uint64_t>(b[i]) << (i * 8);
        }
        return true;
    }

    [[nodiscard]] bool read_str(std::string& out) {
        std::uint32_t len = 0;
        if (!read_u32(len) || len > data_.size() - pos_) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(data_.data() + pos_), len);
        pos_ += len;
        return true;
    }

    [[nodiscard]] bool read_hash(Hash& out) noexcept {
        return read_bytes(out.bytes.data(), Hash::SIZE);
    }

    [[nodiscard]] bool at_end() const noexcept { return pos_ == data_.size(); }

   private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
};
}  // namespace

std::vector<std::uint8_t> serialize_manifest(const Manifest& manifest) {
    std::vector<std::uint8_t> out;
    out.reserve(256);

    out.insert(out.end(), std::begin(kMagic), std::end(kMagic));
    append_str(out, manifest.format_version);
    append_str(out, manifest.kind);
    append_hash(out, manifest.key);

    append_u32(out, static_cast<std::uint32_t>(manifest.source_paths.size()));
    for (const std::string& path : manifest.source_paths) {
        append_str(out, path);
    }

    append_u32(out, static_cast<std::uint32_t>(manifest.source_hashes.size()));
    for (const Hash& h : manifest.source_hashes) {
        append_hash(out, h);
    }

    append_hash(out, manifest.iface_hash);
    append_hash(out, manifest.impl_hash);
    append_hash(out, manifest.cir_hash);

    append_hash(out, manifest.syntactic_config_hash);
    append_hash(out, manifest.frontend_version_hash);
    append_str(out, manifest.target);

    append_u32(out, static_cast<std::uint32_t>(manifest.deps.size()));
    for (const auto& [name, hash] : manifest.deps) {
        append_str(out, name);
        append_hash(out, hash);
    }

    append_u64(out, manifest.created_unix);
    return out;
}

std::optional<Manifest> deserialize_manifest(
    std::span<const std::uint8_t> bytes) {
    Reader r(bytes);
    std::uint8_t magic[4]{};
    if (!r.read_bytes(magic, sizeof(magic)) ||
        std::memcmp(magic, kMagic, sizeof(kMagic)) != 0) {
        return std::nullopt;
    }

    Manifest m;
    if (!r.read_str(m.format_version) || m.format_version != kExpectedVersion) {
        return std::nullopt;
    }
    if (!r.read_str(m.kind) || !r.read_hash(m.key)) {
        return std::nullopt;
    }

    std::uint32_t path_count = 0;
    if (!r.read_u32(path_count) || path_count > kMaxVectorLen) {
        return std::nullopt;
    }
    m.source_paths.resize(path_count);
    for (std::uint32_t i = 0; i < path_count; ++i) {
        if (!r.read_str(m.source_paths[i])) {
            return std::nullopt;
        }
    }

    std::uint32_t hash_count = 0;
    if (!r.read_u32(hash_count) || hash_count != path_count) {
        return std::nullopt;
    }
    m.source_hashes.resize(hash_count);
    for (std::uint32_t i = 0; i < hash_count; ++i) {
        if (!r.read_hash(m.source_hashes[i])) {
            return std::nullopt;
        }
    }

    if (!r.read_hash(m.iface_hash) || !r.read_hash(m.impl_hash) ||
        !r.read_hash(m.cir_hash) || !r.read_hash(m.syntactic_config_hash) ||
        !r.read_hash(m.frontend_version_hash) || !r.read_str(m.target)) {
        return std::nullopt;
    }

    std::uint32_t dep_count = 0;
    if (!r.read_u32(dep_count) || dep_count > kMaxVectorLen) {
        return std::nullopt;
    }
    m.deps.resize(dep_count);
    for (std::uint32_t i = 0; i < dep_count; ++i) {
        if (!r.read_str(m.deps[i].first) || !r.read_hash(m.deps[i].second)) {
            return std::nullopt;
        }
    }

    if (!r.read_u64(m.created_unix) || !r.at_end()) {
        return std::nullopt;
    }

    return m;
}
}  // namespace cora::cache
