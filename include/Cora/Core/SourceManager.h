/**
 * @file SourceManager.h
 * @brief Defines the session-wide source store: stable file IDs, normalized
 *        paths, lazily built line tables, and thread-safe file mutation.
 *
 * Every file is validated as strict UTF-8 and stored in an owning,
 * NUL-terminated `SourceBuffer` before it becomes visible to the front end.
 * `SourceFile` objects are owned by `SourceManager` and address-stable even as
 * more files are added, so callers can borrow a buffer for the lifetime of the
 * manager. All mutating operations take the manager mutex; read-only lookups
 * are also serialized so parallel workers can request files safely.
 */
#ifndef CORA_SUPPORT_SOURCEMANAGER_H
#define CORA_SUPPORT_SOURCEMANAGER_H

#include <Cora/Core/SourceBuffer.h>
#include <Cora/Core/SourceLocation.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

/** @brief File identities, source locations, and source ranges. */
namespace cora::core {

// -----------------------------------------------------------------------
// SourceFile
//
// Immutable-ish source buffer plus a lazily maintained line table. A
// SourceFile is owned by the SourceManager and remains address-stable even
// when other files are added, which lets units and diagnostics borrow it.
// -----------------------------------------------------------------------
/**
 * @brief One registered source buffer and its lazily built line index.
 *
 * The content is already strict UTF-8 with a stripped UTF-8 BOM. The
 * buffer may be replaced with `update`, which bumps the revision and
 * rebuilds the line table on the next line/column query. A `SourceFile` is
 * never copied by the manager; pointers stay valid until removal or
 * manager destruction.
 */
class SourceFile {
   public:
    /**
     * @brief Creates a source file.
     *
     * @param[in] id Stable file identity.
     * @param[in] path Normalized display path.
     * @param[in] content Validated, NUL-terminated source buffer.
     * @param[in] virtual_file True for synthesized rather than on-disk files.
     */
    SourceFile(FileID id, std::string path, SourceBuffer content,
               bool virtual_file = false);

    /// @brief Returns the stable file identity.
    [[nodiscard]] FileID id() const noexcept { return id_; }
    /// @brief Returns the normalized path.
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    /// @brief Returns the normalized path as a view.
    [[nodiscard]] std::string_view path_view() const noexcept { return path_; }
    /// @brief Returns the source text.
    [[nodiscard]] const std::string& content() const noexcept {
        return content_.text();
    }
    /// @brief Returns the source text as a view.
    [[nodiscard]] std::string_view content_view() const noexcept {
        return content_.view();
    }
    /// @brief Returns the owning validated source buffer.
    [[nodiscard]] const SourceBuffer& buffer() const noexcept {
        return content_;
    }
    /// @brief Returns the first content byte; `data()[size()] == '\0'`.
    [[nodiscard]] const char* data() const noexcept { return content_.data(); }
    /// @brief Returns the number of stripped UTF-8 BOM bytes.
    [[nodiscard]] std::uint32_t bom_size() const noexcept {
        return content_.bom_size();
    }
    // Compatibility with the original SourceManager API.
    /// @brief Returns the source text (legacy accessor name).
    [[nodiscard]] const std::string& GetContent() const noexcept {
        return content_.text();
    }
    /// @brief Returns true for synthesized files.
    [[nodiscard]] bool is_virtual() const noexcept { return virtual_; }
    /// @brief Returns the content revision, incremented by `update`.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    /// @brief Returns the content size in bytes, truncated to 32 bits.
    [[nodiscard]] std::uint32_t size() const noexcept {
        return static_cast<std::uint32_t>(content_.size());
    }

    /**
     * @brief Returns the 1-based line containing `offset`.
     *
     * @param[in] offset Byte offset; values past the end clamp to the last
     *        line.
     * @return 1-based line number.
     */
    [[nodiscard]] std::uint32_t line_of(std::uint32_t offset) const;
    /**
     * @brief Returns the 1-based column of `offset` within its line.
     *
     * @param[in] offset Byte offset.
     * @return 1-based byte column.
     */
    [[nodiscard]] std::uint32_t column_of(std::uint32_t offset) const;
    /**
     * @brief Returns the byte offset where `line` begins.
     *
     * @param[in] line 1-based line number.
     * @return Byte offset of the line start.
     */
    [[nodiscard]] std::uint32_t line_start(std::uint32_t line) const;
    /**
     * @brief Returns the text of `line` without its terminator.
     *
     * @param[in] line 1-based line number.
     * @return Borrowed view into the content buffer.
     */
    [[nodiscard]] std::string_view line_text(std::uint32_t line) const;
    /**
     * @brief Builds a span in this file.
     *
     * @param[in] start Start byte offset.
     * @param[in] end End byte offset (exclusive).
     * @return File-identified span.
     */
    [[nodiscard]] SourceSpan span(std::uint32_t start,
                                  std::uint32_t end) const noexcept;

    /**
     * @brief Replaces the source text and invalidates the line table.
     *
     * @param[in] content Validated, NUL-terminated source buffer.
     * @post `revision()` is incremented.
     */
    void update(SourceBuffer content);

   private:
    /// @brief Recomputes `line_starts_` from the current content.
    void rebuild_line_table();

    FileID id_ = INVALID_FILE_ID;  ///< Stable file identity.
    std::string path_;             ///< Normalized display path.
    SourceBuffer content_;         ///< Validated source bytes.
    bool virtual_ = false;         ///< True for synthesized files.
    std::uint64_t revision_ = 1;   ///< Content revision, bumped by `update`.
    std::vector<std::uint32_t> line_starts_;  ///< Lazy line-start offsets.
};

// -----------------------------------------------------------------------
// SourceManager
//
// Owns every source buffer in a compilation session. File IDs are stable
// for the lifetime of the manager, paths are normalized, and all mutating
// operations are serialized so parallel jobs can safely request files.
// -----------------------------------------------------------------------
/**
 * @brief Owns every source buffer in one compilation session.
 *
 * IDs start at 1 and are never reused; `INVALID_FILE_ID` (0) is always
 * invalid. Paths are normalized on insertion and used as the lookup key.
 * All lookups and mutations take the manager mutex, but returned file
 * pointers and string views are borrowed: they become unsafe if another
 * thread replaces or removes that file concurrently.
 */
class SourceManager {
   public:
    /**
     * @brief Creates an empty manager.
     *
     * @param[in] options Loader policy used for every subsequent file.
     */
    explicit SourceManager(SourceBufferOptions options = {});
    SourceManager(const SourceManager&) =
        delete;  ///< Owns files; not copyable.
    SourceManager& operator=(const SourceManager&) =
        delete;  ///< Owns files; not copyable.

    /// @brief Returns the loader policy applied to new content.
    [[nodiscard]] SourceBufferOptions buffer_options() const;
    /**
     * @brief Replaces the loader policy for future loads and updates.
     *
     * The policy does not retroactively validate already registered files.
     *
     * @param[in] options New loader policy.
     */
    void set_buffer_options(SourceBufferOptions options);

    /**
     * @brief Returns the most recent load/validation failure.
     *
     * Successful mutations clear the error. The value is copied under the
     * manager mutex, so it is safe to call from worker threads.
     */
    [[nodiscard]] SourceLoadError last_error() const;

    /**
     * @brief Registers an in-memory source buffer.
     *
     * The content is validated as strict UTF-8 and adopted only on
     * success. Existing paths return the current file unless `replace` is
     * true. Replacing a file validates the new content before touching the
     * old buffer, so a failed update leaves the previous text intact.
     *
     * @param[in] path Display path; normalized before lookup.
     * @param[in] content Source text.
     * @param[in] replace True to replace the content of an existing file.
     * @return Existing or newly assigned file ID, or `INVALID_FILE_ID`
     *         when validation fails.
     */
    FileID add_virtual_file(std::string path, std::string content,
                            bool replace = false);

    /**
     * @brief Loads and registers a file from disk.
     *
     * The file is read into a NUL-terminated buffer and validated as
     * strict UTF-8 before registration. UTF-8 BOMs are stripped; UTF-16
     * and UTF-32 BOMs are rejected.
     *
     * @param[in] path Filesystem path.
     * @param[in] replace True to replace the content of an existing file.
     * @return File ID, or `INVALID_FILE_ID` when reading or validation
     *         fails. `last_error()` describes the failure.
     */
    FileID add_file(std::string path, bool replace = false);

    /**
     * @brief Reads a whole file without registering it.
     *
     * @param[in] path Filesystem path.
     * @return File contents, or `std::nullopt` when reading fails.
     */
    [[nodiscard]] static std::optional<std::string> read_file(
        const std::string& path);

    /**
     * @brief Looks up a file ID by path.
     *
     * @param[in] path Path to normalize and search for.
     * @return File ID, or `std::nullopt` when unknown.
     */
    [[nodiscard]] std::optional<FileID> get_file_id(
        std::string_view path) const;
    /**
     * @brief Returns the file for `id`.
     *
     * @param[in] id File ID.
     * @return Borrowed file, or null when `id` is unknown.
     */
    [[nodiscard]] const SourceFile* get_file(FileID id) const;
    /**
     * @brief Returns the source text for `id`.
     *
     * @param[in] id File ID.
     * @return Borrowed content, or null when `id` is unknown.
     */
    [[nodiscard]] const std::string* get_source(FileID id) const;
    /**
     * @brief Returns the validated buffer for `id`.
     *
     * @param[in] id File ID.
     * @return Borrowed buffer, or null when `id` is unknown.
     */
    [[nodiscard]] const SourceBuffer* get_buffer(FileID id) const;
    /**
     * @brief Returns the source text for `id` as a view.
     *
     * @param[in] id File ID.
     * @return Borrowed view, or an empty view when `id` is unknown.
     */
    [[nodiscard]] std::string_view get_source_view(FileID id) const;
    /**
     * @brief Returns the path for `id`.
     *
     * @param[in] id File ID.
     * @return Borrowed path, or an empty view when `id` is unknown.
     */
    [[nodiscard]] std::string_view get_path(FileID id) const;

    /**
     * @brief Builds a span when the file exists.
     *
     * @param[in] id File ID.
     * @param[in] start Start byte offset.
     * @param[in] end End byte offset (exclusive).
     * @return Span, or `std::nullopt` when `id` is unknown.
     */
    [[nodiscard]] std::optional<SourceSpan> get_span(FileID id,
                                                     std::uint32_t start,
                                                     std::uint32_t end) const;

    /// @brief Returns every registered file ID in insertion order.
    [[nodiscard]] std::vector<FileID> files() const;
    /// @brief Returns the number of registered files.
    [[nodiscard]] std::size_t size() const;

    /**
     * @brief Replaces a file's content.
     *
     * The new content is validated before the old buffer is replaced. On
     * failure the file keeps its previous text and last_error() reports
     * the precise encoding offset.
     *
     * @param[in] id File to update.
     * @param[in] content New source text.
     * @return True when the file existed and the content was valid.
     */
    bool update_file(FileID id, std::string content);
    /**
     * @brief Unregisters a file.
     *
     * @param[in] id File to remove.
     * @return True when the file existed and was removed.
     */
    bool remove_file(FileID id);
    /// @brief Removes every file and resets ID allocation.
    void clear();

    /**
     * @brief Normalizes a path for storage and lookup.
     *
     * Converts separators, resolves `.`/`..` lexically, and removes
     * redundant separators without touching the filesystem.
     *
     * @param[in] path Path to normalize.
     * @return Normalized path.
     */
    [[nodiscard]] static std::string normalize_path(std::string_view path);

   private:
    /**
     * @brief Normalizes a path while the caller already holds the mutex.
     *
     * @param[in] path Path to normalize.
     * @return Normalized path.
     */
    [[nodiscard]] static std::string normalize_path_unlocked(
        std::string_view path);
    /**
     * @brief Looks up a file while the caller already holds the mutex.
     *
     * @param[in] id File ID.
     * @return Borrowed file, or null when unknown.
     */
    [[nodiscard]] SourceFile* get_file_unlocked(FileID id) const;
    /**
     * @brief Inserts a validated buffer while the caller holds no lock.
     *
     * @param[in] normalized Normalized lookup path.
     * @param[in] content Validated source buffer.
     * @param[in] replace True to replace an existing file's content.
     * @param[in] virtual_file True for synthesized files.
     * @return Assigned or existing file ID.
     */
    FileID insert_file(std::string normalized, SourceBuffer content,
                       bool replace, bool virtual_file);

    mutable std::mutex mutex_;  ///< Guards every field below.
    std::vector<std::unique_ptr<SourceFile>>
        files_;  ///< Address-stable file storage.
    std::unordered_map<std::string, FileID> paths_;  ///< Normalized path to ID.
    SourceBufferOptions buffer_options_;  ///< Loader policy for new content.
    SourceLoadError last_error_;  ///< Most recent load/validation failure.
    FileID next_id_ = 1;          ///< Next ID to assign; never reused.
};

}  // namespace cora::core

#endif  // CORA_SUPPORT_SOURCEMANAGER_H
