#include <Cora/Cache/CasStore.h>
#include <Cora/Cache/ManifestFormat.h>
#include <Cora/Support/Fsync.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace cora::cache {
namespace {
std::atomic<std::uint64_t> g_stage_seq{0};

[[nodiscard]] std::string_view blob_ext(BlobKind kind) noexcept {
    return kind == BlobKind::Cir ? ".cir" : ".iface";
}

[[nodiscard]] bool file_exists(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    return std::filesystem::exists(p, ec) &&
           std::filesystem::is_regular_file(p, ec);
}

[[nodiscard]] bool try_hardlink(const std::filesystem::path& existing_file,
                                const std::filesystem::path& new_link) {
    std::error_code ec;
    if (!new_link.parent_path().empty()) {
        std::filesystem::create_directories(new_link.parent_path(), ec);
        if (ec) {
            return false;
        }
    }
#ifdef _WIN32
    return CreateHardLinkW(new_link.wstring().c_str(),
                           existing_file.wstring().c_str(), nullptr) != 0;
#else
    return ::link(existing_file.c_str(), new_link.c_str()) == 0;
#endif
}

[[nodiscard]] std::optional<std::chrono::seconds> file_age(
    const std::filesystem::path& p) {
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(p, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto now = std::filesystem::file_time_type::clock::now();
    if (now <= mtime) {
        return std::chrono::seconds(0);
    }
    return std::chrono::duration_cast<std::chrono::seconds>(now - mtime);
}

void collect_root_stats(const std::filesystem::path& root,
                        CacheRootStats& stats) {
    std::error_code ec;
    if (root.empty() || !std::filesystem::exists(root, ec)) {
        return;
    }

    auto scan_dir = [&](const std::filesystem::path& dir, auto&& fn) {
        if (!std::filesystem::exists(dir, ec)) {
            return;
        }
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) {
                continue;
            }
            const auto sz = entry.file_size(ec);
            if (!ec) {
                stats.total_bytes += sz;
            }
            fn(entry.path());
        }
    };

    scan_dir(root / "m", [&](const std::filesystem::path& p) {
        if (p.extension() == ".bin") {
            ++stats.manifests;
        }
    });
    scan_dir(root / "c", [&](const std::filesystem::path& p) {
        const auto ext = p.extension();
        if (ext == ".cir") {
            ++stats.cir_blobs;
        } else if (ext == ".iface") {
            ++stats.iface_blobs;
        }
    });
    scan_dir(root / "h", [&](const std::filesystem::path& p) {
        if (p.extension() == ".hint") {
            ++stats.hints;
        }
    });
    scan_dir(root / "t",
             [&](const std::filesystem::path&) { ++stats.temp_files; });
}
}  // namespace

std::filesystem::path default_global_cache_path() {
#ifdef _WIN32
    if (const char* local_app_data = std::getenv("LOCALAPPDATA");
        local_app_data != nullptr && local_app_data[0] != '\0') {
        return std::filesystem::path(local_app_data) / "cora" / "cache";
    }
    if (const char* user_profile = std::getenv("USERPROFILE");
        user_profile != nullptr && user_profile[0] != '\0') {
        return std::filesystem::path(user_profile) / ".cora-cache";
    }
    return std::filesystem::temp_directory_path() / "cora-cache";
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME");
        home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / "Library" / "Caches" / "cora";
    }
    return std::filesystem::temp_directory_path() / "cora-cache";
#else
    if (const char* xdg = std::getenv("XDG_CACHE_HOME");
        xdg != nullptr && xdg[0] != '\0') {
        return std::filesystem::path(xdg) / "cora";
    }
    if (const char* home = std::getenv("HOME");
        home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".cache" / "cora";
    }
    return std::filesystem::temp_directory_path() / "cora-cache";
#endif
}

CasStore::CasStore(std::filesystem::path local_root,
                   std::filesystem::path global_root, CasStoreOptions opts)
    : local_(std::move(local_root)),
      global_(std::move(global_root)),
      opts_(opts) {}

bool CasStore::read_local() const noexcept {
    return !local_.empty() && opts_.mode != CasStoreOptions::Mode::GlobalOnly;
}

bool CasStore::read_global() const noexcept {
    return !global_.empty() && opts_.mode != CasStoreOptions::Mode::LocalOnly;
}

bool CasStore::write_local() const noexcept {
    return !local_.empty() && opts_.mode != CasStoreOptions::Mode::GlobalOnly;
}

bool CasStore::write_global() const noexcept {
    return !global_.empty() &&
           (opts_.mode == CasStoreOptions::Mode::WriteThrough ||
            opts_.mode == CasStoreOptions::Mode::GlobalOnly);
}

std::filesystem::path CasStore::blob_path(const std::filesystem::path& root,
                                          const Hash& hash,
                                          BlobKind kind) const {
    return root / "c" / (hash.to_hex() + std::string(blob_ext(kind)));
}

std::filesystem::path CasStore::manifest_path(const std::filesystem::path& root,
                                              const Hash& key) const {
    return root / "m" / (key.to_hex() + ".bin");
}

std::filesystem::path CasStore::stage_file(
    const std::filesystem::path& root) const {
    const std::uint64_t seq =
        g_stage_seq.fetch_add(1, std::memory_order_relaxed);
    const std::size_t tid =
        std::hash<std::thread::id>{}(std::this_thread::get_id());
#ifdef _WIN32
    const std::uint64_t pid = static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    const std::uint64_t pid = static_cast<std::uint64_t>(::getpid());
#endif
    return root / "t" /
           ("stg_" + std::to_string(pid) + "_" + std::to_string(tid) + "_" +
            std::to_string(seq) + ".tmp");
}

void CasStore::commit(const std::filesystem::path& staged,
                      const std::filesystem::path& final_path) const {
    support::durable_rename(staged, final_path);
}

std::optional<std::vector<uint8_t>> CasStore::load_blob(const Hash& hash,
                                                        BlobKind kind) const {
    if (read_local()) {
        const std::filesystem::path lp = blob_path(local_, hash, kind);
        if (file_exists(lp)) {
            try {
                return support::read_file_bytes(lp);
            } catch (const support::CacheError&) {
            }
        }
    }

    if (read_global()) {
        const std::filesystem::path gp = blob_path(global_, hash, kind);
        if (file_exists(gp)) {
            try {
                std::vector<uint8_t> data = support::read_file_bytes(gp);
                if (opts_.mode == CasStoreOptions::Mode::Shared &&
                    opts_.promote_on_hit && !local_.empty()) {
                    promote_blob(hash, kind);
                }
                return data;
            } catch (const support::CacheError&) {
            }
        }
    }

    return std::nullopt;
}

std::optional<std::vector<uint8_t>> CasStore::load_blob(
    const Hash& hash) const {
    if (auto cir = load_blob(hash, BlobKind::Cir)) {
        return cir;
    }
    return load_blob(hash, BlobKind::Iface);
}

bool CasStore::has_blob(const Hash& hash, BlobKind kind) const {
    if (read_local() && file_exists(blob_path(local_, hash, kind))) {
        return true;
    }
    if (read_global() && file_exists(blob_path(global_, hash, kind))) {
        return true;
    }
    return false;
}

bool CasStore::has_blob(const Hash& hash) const {
    return has_blob(hash, BlobKind::Cir) || has_blob(hash, BlobKind::Iface);
}

void CasStore::store_blob_to(const std::filesystem::path& root,
                             const Hash& hash, std::span<const uint8_t> data,
                             BlobKind kind) const {
    const std::filesystem::path dst = blob_path(root, hash, kind);
    if (file_exists(dst)) {
        return;
    }
    const std::filesystem::path staged = stage_file(root);
    support::write_file_durable(staged, data);
    commit(staged, dst);
}

void CasStore::store_blob(const Hash& hash, std::span<const uint8_t> data,
                          BlobKind kind) {
    if (write_local()) {
        store_blob_to(local_, hash, data, kind);
    }
    if (write_global()) {
        store_blob_to(global_, hash, data, kind);
    }
}

void CasStore::promote_blob(const Hash& hash, BlobKind kind) const {
    if (local_.empty() || global_.empty()) {
        return;
    }
    const std::filesystem::path local_dst = blob_path(local_, hash, kind);
    if (file_exists(local_dst)) {
        return;
    }
    const std::filesystem::path global_src = blob_path(global_, hash, kind);
    if (!file_exists(global_src)) {
        return;
    }

    const std::filesystem::path staged = stage_file(local_);
    try {
        bool linked = false;
        if (!opts_.force_copy_promote) {
            linked = try_hardlink(global_src, staged);
        }
        if (!linked) {
            const std::vector<uint8_t> data =
                support::read_file_bytes(global_src);
            support::write_file_durable(staged, data);
        }
        commit(staged, local_dst);
    } catch (const support::CacheError&) {
        std::error_code ec;
        std::filesystem::remove(staged, ec);
    }
}

void CasStore::promote_manifest(const Manifest& manifest) const {
    if (local_.empty() || global_.empty()) {
        return;
    }
    // Ordering invariant (§6.4): blobs must exist locally before manifest.
    promote_blob(manifest.cir_hash, BlobKind::Cir);
    promote_blob(manifest.iface_hash, BlobKind::Iface);

    const std::filesystem::path local_dst = manifest_path(local_, manifest.key);
    if (file_exists(local_dst)) {
        return;
    }
    const std::filesystem::path global_src =
        manifest_path(global_, manifest.key);
    if (!file_exists(global_src)) {
        return;
    }
    const std::filesystem::path staged = stage_file(local_);
    try {
        const std::vector<uint8_t> bytes = support::read_file_bytes(global_src);
        support::write_file_durable(staged, bytes);
        commit(staged, local_dst);
    } catch (const support::CacheError&) {
        std::error_code ec;
        std::filesystem::remove(staged, ec);
    }
}

std::optional<Manifest> CasStore::load_manifest(const Hash& key) const {
    if (read_local()) {
        const std::filesystem::path lp = manifest_path(local_, key);
        if (file_exists(lp)) {
            try {
                const auto bytes = support::read_file_bytes(lp);
                if (auto m = deserialize_manifest(bytes)) {
                    return m;
                }
            } catch (const support::CacheError&) {
            }
        }
    }

    if (read_global()) {
        const std::filesystem::path gp = manifest_path(global_, key);
        if (file_exists(gp)) {
            try {
                const auto bytes = support::read_file_bytes(gp);
                if (auto m = deserialize_manifest(bytes)) {
                    if (opts_.mode == CasStoreOptions::Mode::Shared &&
                        opts_.promote_on_hit && !local_.empty()) {
                        promote_manifest(*m);
                    }
                    return m;
                }
            } catch (const support::CacheError&) {
            }
        }
    }

    return std::nullopt;
}

void CasStore::store_manifest_to(const std::filesystem::path& root,
                                 const Manifest& manifest) const {
    const std::filesystem::path dst = manifest_path(root, manifest.key);
    if (file_exists(dst)) {
        return;
    }
    const std::vector<uint8_t> bytes = serialize_manifest(manifest);
    const std::filesystem::path staged = stage_file(root);
    support::write_file_durable(staged, bytes);
    commit(staged, dst);
}

void CasStore::store_manifest(const Manifest& manifest) {
    if (write_local()) {
        store_manifest_to(local_, manifest);
    }
    if (write_global()) {
        store_manifest_to(global_, manifest);
    }
}

void CasStore::touch_manifest(const Hash& key) const {
    std::error_code ec;
    const auto now = std::filesystem::file_time_type::clock::now();
    if (read_local()) {
        const std::filesystem::path lp = manifest_path(local_, key);
        if (file_exists(lp)) {
            std::filesystem::last_write_time(lp, now, ec);
        }
    }
    if (write_global()) {
        const std::filesystem::path gp = manifest_path(global_, key);
        if (file_exists(gp)) {
            std::filesystem::last_write_time(gp, now, ec);
        }
    }
}

GcStats CasStore::collect_garbage_root(const std::filesystem::path& root,
                                       std::chrono::seconds max_age) {
    GcStats stats;
    std::error_code ec;
    if (root.empty() || !std::filesystem::exists(root, ec)) {
        return stats;
    }

    std::unordered_map<Hash, std::size_t> refcounts;
    const std::filesystem::path m_dir = root / "m";
    if (std::filesystem::exists(m_dir, ec)) {
        std::vector<std::filesystem::path> entries;
        for (const auto& entry :
             std::filesystem::directory_iterator(m_dir, ec)) {
            if (entry.is_regular_file(ec) &&
                entry.path().extension() == ".bin") {
                entries.push_back(entry.path());
            }
        }
        for (const std::filesystem::path& p : entries) {
            const auto age = file_age(p);
            if (age.has_value() && *age >= max_age) {
                if (std::filesystem::remove(p, ec)) {
                    ++stats.manifests_removed;
                }
                continue;
            }
            try {
                const auto bytes = support::read_file_bytes(p);
                if (const auto m = deserialize_manifest(bytes)) {
                    ++refcounts[m->cir_hash];
                    ++refcounts[m->iface_hash];
                }
            } catch (const support::CacheError&) {
            }
        }
    }

    const std::filesystem::path c_dir = root / "c";
    if (std::filesystem::exists(c_dir, ec)) {
        std::vector<std::filesystem::path> blobs;
        for (const auto& entry :
             std::filesystem::directory_iterator(c_dir, ec)) {
            if (entry.is_regular_file(ec)) {
                blobs.push_back(entry.path());
            }
        }
        for (const std::filesystem::path& p : blobs) {
            const std::string stem = p.stem().string();
            const auto h = Hash::from_hex(stem);
            const bool referenced = h.has_value() &&
                                    refcounts.find(*h) != refcounts.end() &&
                                    refcounts[*h] > 0;
            if (referenced) {
                continue;
            }
            const auto age = file_age(p);
            if (age.has_value() && *age >= max_age) {
                if (std::filesystem::remove(p, ec)) {
                    ++stats.blobs_removed;
                }
            }
        }
    }

    const std::filesystem::path t_dir = root / "t";
    if (std::filesystem::exists(t_dir, ec)) {
        std::vector<std::filesystem::path> temps;
        for (const auto& entry :
             std::filesystem::directory_iterator(t_dir, ec)) {
            if (entry.is_regular_file(ec)) {
                temps.push_back(entry.path());
            }
        }
        for (const std::filesystem::path& p : temps) {
            const auto age = file_age(p);
            if (age.has_value() && *age >= std::chrono::hours(1)) {
                if (std::filesystem::remove(p, ec)) {
                    ++stats.temp_files_removed;
                }
            }
        }
    }

    return stats;
}

GcStats CasStore::collect_garbage(std::chrono::seconds max_age) {
    GcStats total;
    auto add = [&](const GcStats& s) {
        total.manifests_removed += s.manifests_removed;
        total.blobs_removed += s.blobs_removed;
        total.temp_files_removed += s.temp_files_removed;
    };
    if (opts_.mode != CasStoreOptions::Mode::GlobalOnly && !local_.empty()) {
        add(collect_garbage_root(local_, max_age));
    }
    if ((opts_.mode == CasStoreOptions::Mode::WriteThrough ||
         opts_.mode == CasStoreOptions::Mode::GlobalOnly) &&
        !global_.empty()) {
        add(collect_garbage_root(global_, max_age));
    }
    return total;
}

void CasStore::clean(bool include_global, bool global_only) {
    std::error_code ec;
    if (!global_only && !local_.empty()) {
        std::filesystem::remove_all(local_, ec);
    }
    if ((include_global || global_only) && !global_.empty()) {
        std::filesystem::remove_all(global_, ec);
    }
}

CacheRootStats CasStore::stats(bool global) const {
    CacheRootStats s;
    collect_root_stats(global ? global_ : local_, s);
    return s;
}
}  // namespace cora::cache
