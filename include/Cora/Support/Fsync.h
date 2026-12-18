#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace cora::support {
/**
 * @brief Exception thrown on cache I/O, durability, or filesystem errors.
 */
class CacheError : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

/**
 * @brief Instrumentation snapshot for testing durability and rename behavior.
 */
struct FsyncHookStats {
    std::uint64_t file_sync_calls = 0;
    std::uint64_t rename_calls = 0;
    std::uint64_t fsync_dir_calls = 0;
    std::uint32_t last_windows_move_flags = 0;
    std::vector<std::string> events;
};

/**
 * @brief Enables or disables event-log recording in `FsyncHookStats`.
 */
void set_fsync_hook_recording(bool enabled);

/**
 * @brief Resets all `FsyncHookStats` counters and recorded events.
 */
void reset_fsync_hook_stats();

/**
 * @brief Returns a copy of the current `FsyncHookStats`.
 */
[[nodiscard]] FsyncHookStats get_fsync_hook_stats();

/**
 * @brief Fsyncs a directory so prior renames within it are durable.
 *
 * On POSIX, opens `dir` with `O_RDONLY | O_DIRECTORY` and calls `fsync()`.
 * On Windows, durability is guaranteed at the `MoveFileExW` call site with
 * `MOVEFILE_WRITE_THROUGH`, so this only updates the test hook.
 */
void fsync_dir(const std::filesystem::path& dir);

/**
 * @brief Writes `data` to `path`, flushes file buffers to disk, and closes.
 */
void write_file_durable(const std::filesystem::path& path,
                        std::span<const std::uint8_t> data);

/**
 * @brief Flushes an existing regular file to durable storage.
 *
 * On POSIX this opens the file read-only and calls `fsync()`. On Windows
 * this opens the file for writing and calls `FlushFileBuffers()`.
 *
 * @throws CacheError if the file cannot be opened or flushed.
 */
void fsync_file(const std::filesystem::path& path);

/**
 * @brief Atomically and durably renames `staged` to `final_path`.
 *
 * Creates `final_path.parent_path()` if missing, performs an atomic rename
 * (`MoveFileExW` with `MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH` on
 * Windows; `::rename` on POSIX), and calls
 * `fsync_dir(final_path.parent_path())`.
 */
void durable_rename(const std::filesystem::path& staged,
                    const std::filesystem::path& final_path);

/**
 * @brief Reads all bytes of a file (sharing reads/writes/deletes on Windows).
 */
[[nodiscard]] std::vector<std::uint8_t> read_file_bytes(
    const std::filesystem::path& path);

/**
 * @brief Streams a regular file in bounded chunks.
 *
 * The callback receives a view into a reusable internal buffer; the view is
 * valid only for the duration of the callback. This keeps memory use
 * independent of the file size.
 *
 * @throws CacheError if the file cannot be opened or read, or if `path`
 *         names something other than a regular file.
 */
using FileChunkConsumer =
    std::function<void(std::span<const std::uint8_t> chunk)>;

void read_file_chunks(const std::filesystem::path& path,
                      const FileChunkConsumer& consumer);

/// @brief Compatibility aliases using the specification's spelling.
inline void fsyncDir(const std::filesystem::path& dir) { fsync_dir(dir); }

inline void fsyncFile(const std::filesystem::path& path) { fsync_file(path); }
}  // namespace cora::support
