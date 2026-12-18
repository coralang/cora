#pragma once

#include <Cora/Cache/Hash.h>

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace cora::cache {
/**
 * @brief Two-tier content-hash cache backed by per-file hint entries in `h/`.
 *
 * An in-memory table short-circuits repeated lookups within a process. On a
 * memory miss, hints store `(mtime_sec, mtime_nsec, inode, size, hash)` and
 * are committed atomically via `t/` + durable rename. Timestamps never
 * enter cache keys.
 */
class HashCache {
   public:
    explicit HashCache(std::filesystem::path cache_root);

    /**
     * @brief Returns the BLAKE3 content hash for `path`, consulting and
     *        updating the hint cache.
     * @throws support::CacheError if `path` cannot be read.
     */
    [[nodiscard]] Hash content_hash(const std::filesystem::path& path);

    /**
     * @brief Non-throwing variant returning `std::nullopt` if `path` fails.
     */
    [[nodiscard]] std::optional<Hash> try_content_hash(
        const std::filesystem::path& path);

    /// @brief Returns the hint file path under `h/` for `path`.
    [[nodiscard]] std::filesystem::path hint_path_for(
        const std::filesystem::path& path) const;

    /// @brief Drops all in-memory entries; on-disk hints are retained.
    void clear_memory_cache();

   private:
    struct MemoryEntry {
        std::int64_t mtime_sec = 0;
        std::int32_t mtime_nsec = 0;
        std::uint64_t inode = 0;
        std::uint64_t size = 0;
        Hash hash;
    };

    std::filesystem::path cache_root_;
    std::mutex mutex_;
    std::unordered_map<std::string, MemoryEntry> memory_;
};
}  // namespace cora::cache
