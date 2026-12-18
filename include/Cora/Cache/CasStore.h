#pragma once

#include <Cora/Cache/Hash.h>
#include <Cora/Cache/Manifest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace cora::cache {
/**
 * @brief Kind of content-addressed blob stored in `c/`.
 */
enum class BlobKind : std::uint8_t {
    Cir,    ///< `<hash>.cir`
    Iface,  ///< `<hash>.iface`
};

/**
 * @brief Read/write/promotion policy for `CasStore`.
 */
struct CasStoreOptions {
    enum class Mode : std::uint8_t {
        Shared,  ///< Read both; write local; promote global hits to local.
        WriteThrough,  ///< Read both; write both; no promotion needed.
        LocalOnly,     ///< Read/write local only.
        GlobalOnly,    ///< Read/write global only.
    };

    Mode mode = Mode::Shared;
    bool promote_on_hit = true;  ///< Effective only in `Shared` mode.
    bool force_copy_promote =
        false;  ///< Test hook to force copy fallback instead of hardlink.
};

/**
 * @brief Summary statistics for a cache root or GC pass.
 */
struct CacheRootStats {
    std::size_t manifests = 0;
    std::size_t cir_blobs = 0;
    std::size_t iface_blobs = 0;
    std::size_t hints = 0;
    std::size_t temp_files = 0;
    std::uint64_t total_bytes = 0;
};

/**
 * @brief Counts of objects removed during garbage collection.
 */
struct GcStats {
    std::size_t manifests_removed = 0;
    std::size_t blobs_removed = 0;
    std::size_t temp_files_removed = 0;
};

/**
 * @brief Returns the platform-standard global cache directory (§12.1).
 */
[[nodiscard]] std::filesystem::path default_global_cache_path();

/**
 * @brief Content-addressed blob store and key-addressed manifest store.
 */
class CasStore {
   public:
    CasStore(std::filesystem::path local_root,
             std::filesystem::path global_root, CasStoreOptions opts = {});

    // Content-addressed blobs (c/)
    [[nodiscard]] std::optional<std::vector<uint8_t>> load_blob(
        const Hash& hash, BlobKind kind) const;
    [[nodiscard]] std::optional<std::vector<uint8_t>> load_blob(
        const Hash& hash) const;

    [[nodiscard]] bool has_blob(const Hash& hash, BlobKind kind) const;
    [[nodiscard]] bool has_blob(const Hash& hash) const;

    void store_blob(const Hash& hash, std::span<const uint8_t> data,
                    BlobKind kind = BlobKind::Cir);

    // Key-addressed manifests (m/)
    [[nodiscard]] std::optional<Manifest> load_manifest(const Hash& key) const;
    void store_manifest(const Manifest& manifest);
    void touch_manifest(const Hash& key) const;

    // Maintenance & inspection
    GcStats collect_garbage(std::chrono::seconds max_age);
    GcStats collect_garbage_root(const std::filesystem::path& root,
                                 std::chrono::seconds max_age);

    void clean(bool include_global = false, bool global_only = false);
    [[nodiscard]] CacheRootStats stats(bool global = false) const;

    [[nodiscard]] const std::filesystem::path& local_root() const noexcept {
        return local_;
    }
    [[nodiscard]] const std::filesystem::path& global_root() const noexcept {
        return global_;
    }
    [[nodiscard]] const CasStoreOptions& options() const noexcept {
        return opts_;
    }

   private:
    [[nodiscard]] bool read_local() const noexcept;
    [[nodiscard]] bool read_global() const noexcept;
    [[nodiscard]] bool write_local() const noexcept;
    [[nodiscard]] bool write_global() const noexcept;

    [[nodiscard]] std::filesystem::path blob_path(
        const std::filesystem::path& root, const Hash& hash,
        BlobKind kind) const;
    [[nodiscard]] std::filesystem::path manifest_path(
        const std::filesystem::path& root, const Hash& key) const;
    [[nodiscard]] std::filesystem::path stage_file(
        const std::filesystem::path& root) const;

    void commit(const std::filesystem::path& staged,
                const std::filesystem::path& final_path) const;

    void store_blob_to(const std::filesystem::path& root, const Hash& hash,
                       std::span<const uint8_t> data, BlobKind kind) const;
    void store_manifest_to(const std::filesystem::path& root,
                           const Manifest& manifest) const;

    void promote_blob(const Hash& hash, BlobKind kind) const;
    void promote_manifest(const Manifest& manifest) const;

    std::filesystem::path local_;
    std::filesystem::path global_;
    CasStoreOptions opts_;
};
}  // namespace cora::cache
