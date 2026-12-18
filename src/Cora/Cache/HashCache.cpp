#include <Cora/Cache/HashCache.h>
#include <Cora/Support/Fsync.h>

#include <array>
#include <atomic>
#include <cstring>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cora::cache {
namespace {
struct FileMeta {
    std::int64_t mtime_sec = 0;
    std::int32_t mtime_nsec = 0;
    std::uint64_t inode = 0;
    std::uint64_t size = 0;
};

// Layout: magic(4) + version(4) + mtime_sec(8) + mtime_nsec(4) +
//         inode(8) + size(8) + hash(32) = 68 bytes.
constexpr std::size_t kHintSize = 68;
constexpr std::uint32_t kHintVersion = 1;
constexpr std::uint8_t kHintMagic[4] = {'C', 'H', 'N', 'T'};

std::atomic<std::uint64_t> g_temp_seq{0};

void write_u32_le(std::uint8_t* dst, std::uint32_t v) noexcept {
    dst[0] = static_cast<std::uint8_t>(v & 0xffU);
    dst[1] = static_cast<std::uint8_t>((v >> 8) & 0xffU);
    dst[2] = static_cast<std::uint8_t>((v >> 16) & 0xffU);
    dst[3] = static_cast<std::uint8_t>((v >> 24) & 0xffU);
}

void write_u64_le(std::uint8_t* dst, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xffU);
    }
}

[[nodiscard]] std::uint32_t read_u32_le(const std::uint8_t* src) noexcept {
    return static_cast<std::uint32_t>(src[0]) |
           (static_cast<std::uint32_t>(src[1]) << 8) |
           (static_cast<std::uint32_t>(src[2]) << 16) |
           (static_cast<std::uint32_t>(src[3]) << 24);
}

[[nodiscard]] std::uint64_t read_u64_le(const std::uint8_t* src) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(src[i]) << (i * 8);
    }
    return v;
}

[[nodiscard]] std::optional<FileMeta> query_file_meta(
    const std::filesystem::path& path) {
#ifdef _WIN32
    const std::wstring wpath = path.wstring();
    HANDLE handle = CreateFileW(
        wpath.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(handle, &info);
    CloseHandle(handle);
    if (!ok) {
        return std::nullopt;
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return std::nullopt;
    }

    const std::uint64_t ft =
        (static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime)
         << 32) |
        info.ftLastWriteTime.dwLowDateTime;
    constexpr std::uint64_t kEpochDiff100Ns = 116444736000000000ULL;
    FileMeta meta;
    if (ft >= kEpochDiff100Ns) {
        const std::uint64_t unix_100ns = ft - kEpochDiff100Ns;
        meta.mtime_sec = static_cast<std::int64_t>(unix_100ns / 10000000ULL);
        meta.mtime_nsec =
            static_cast<std::int32_t>((unix_100ns % 10000000ULL) * 100ULL);
    }
    meta.inode = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) |
                 info.nFileIndexLow;
    meta.size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) |
                info.nFileSizeLow;
    return meta;
#else
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return std::nullopt;
    }
    if (!S_ISREG(st.st_mode)) {
        return std::nullopt;
    }
    FileMeta meta;
#if defined(__APPLE__)
    meta.mtime_sec = static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
    meta.mtime_nsec = static_cast<std::int32_t>(st.st_mtimespec.tv_nsec);
#else
    meta.mtime_sec = static_cast<std::int64_t>(st.st_mtim.tv_sec);
    meta.mtime_nsec = static_cast<std::int32_t>(st.st_mtim.tv_nsec);
#endif
    meta.inode = static_cast<std::uint64_t>(st.st_ino);
    meta.size = static_cast<std::uint64_t>(st.st_size);
    return meta;
#endif
}

[[nodiscard]] std::optional<Hash> read_hint_if_matching(
    const std::filesystem::path& hint_path, const FileMeta& expected) {
    try {
        const std::vector<std::uint8_t> bytes =
            support::read_file_bytes(hint_path);
        if (bytes.size() != kHintSize) {
            return std::nullopt;
        }
        if (std::memcmp(bytes.data(), kHintMagic, 4) != 0) {
            return std::nullopt;
        }
        if (read_u32_le(bytes.data() + 4) != kHintVersion) {
            return std::nullopt;
        }
        const auto mtime_sec =
            static_cast<std::int64_t>(read_u64_le(bytes.data() + 8));
        const auto mtime_nsec =
            static_cast<std::int32_t>(read_u32_le(bytes.data() + 16));
        const std::uint64_t inode = read_u64_le(bytes.data() + 20);
        const std::uint64_t size = read_u64_le(bytes.data() + 28);

        if (mtime_sec != expected.mtime_sec ||
            mtime_nsec != expected.mtime_nsec || inode != expected.inode ||
            size != expected.size) {
            return std::nullopt;
        }

        Hash h;
        std::memcpy(h.bytes.data(), bytes.data() + 36, Hash::SIZE);
        return h;
    } catch (const support::CacheError&) {
        return std::nullopt;
    }
}

[[nodiscard]] std::filesystem::path normalize_path(
    const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path norm = std::filesystem::absolute(path, ec);
    if (ec) {
        norm = path;
    }
    return norm.lexically_normal();
}

std::filesystem::path unique_stage_path(const std::filesystem::path& root) {
    const std::uint64_t seq =
        g_temp_seq.fetch_add(1, std::memory_order_relaxed);
    const auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
#ifdef _WIN32
    const std::uint64_t pid = static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    const std::uint64_t pid = static_cast<std::uint64_t>(::getpid());
#endif
    return root / "t" /
           ("hint_" + std::to_string(pid) + "_" + std::to_string(tid) + "_" +
            std::to_string(seq) + ".tmp");
}

void write_hint_record(const std::filesystem::path& cache_root,
                       const std::filesystem::path& hint_path,
                       const FileMeta& meta, const Hash& digest) {
    std::array<std::uint8_t, kHintSize> record{};
    std::memcpy(record.data(), kHintMagic, 4);
    write_u32_le(record.data() + 4, kHintVersion);
    write_u64_le(record.data() + 8, static_cast<std::uint64_t>(meta.mtime_sec));
    write_u32_le(record.data() + 16,
                 static_cast<std::uint32_t>(meta.mtime_nsec));
    write_u64_le(record.data() + 20, meta.inode);
    write_u64_le(record.data() + 28, meta.size);
    std::memcpy(record.data() + 36, digest.bytes.data(), Hash::SIZE);

    const std::filesystem::path staged = unique_stage_path(cache_root);
    try {
        support::write_file_durable(staged, record);
        support::durable_rename(staged, hint_path);
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(staged, ec);
        throw;
    }
}
}  // namespace

HashCache::HashCache(std::filesystem::path cache_root)
    : cache_root_(std::move(cache_root)) {}

std::filesystem::path HashCache::hint_path_for(
    const std::filesystem::path& path) const {
    const std::filesystem::path norm = normalize_path(path);
    const Hash path_hash = hash_bytes(norm.generic_string());
    return cache_root_ / "h" / (path_hash.to_hex() + ".hint");
}

void HashCache::clear_memory_cache() {
    std::lock_guard<std::mutex> lock(mutex_);
    memory_.clear();
}

std::optional<Hash> HashCache::try_content_hash(
    const std::filesystem::path& path) {
    try {
        return content_hash(path);
    } catch (const support::CacheError&) {
        return std::nullopt;
    }
}

Hash HashCache::content_hash(const std::filesystem::path& path) {
    const std::filesystem::path normalized = normalize_path(path);
    const std::string key = normalized.generic_string();
    const std::filesystem::path hint_path = hint_path_for(path);

    const std::optional<FileMeta> before = query_file_meta(path);
    if (before.has_value()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = memory_.find(key);
            if (it != memory_.end()) {
                const MemoryEntry& entry = it->second;
                const bool matches = entry.mtime_sec == before->mtime_sec &&
                                     entry.mtime_nsec == before->mtime_nsec &&
                                     entry.inode == before->inode &&
                                     entry.size == before->size;
                if (matches) {
                    return entry.hash;
                }
                memory_.erase(it);
            }
        }

        if (const std::optional<Hash> cached =
                read_hint_if_matching(hint_path, *before)) {
            std::lock_guard<std::mutex> lock(mutex_);
            memory_[key] = MemoryEntry{before->mtime_sec, before->mtime_nsec,
                                       before->inode, before->size, *cached};
            return *cached;
        }
    }

    const std::optional<Hash> digest = hash_file(path);
    if (!digest.has_value()) {
        throw support::CacheError("cannot read file '" + path.string() + "'");
    }

    const std::optional<FileMeta> after = query_file_meta(path);
    if (after.has_value()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            memory_[key] = MemoryEntry{after->mtime_sec, after->mtime_nsec,
                                       after->inode, after->size, *digest};
        }
        try {
            write_hint_record(cache_root_, hint_path, *after, *digest);
        } catch (const support::CacheError&) {
            // Hint updates are best-effort; never fail content hashing.
        }
    }

    return *digest;
}
}  // namespace cora::cache
