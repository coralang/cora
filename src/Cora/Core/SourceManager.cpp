/**
 * @file SourceManager.cpp
 * @brief Implements file registration, path normalization, lazy line tables,
 *        content updates, and thread-safe lookups.
 *
 * All public mutators take the manager mutex and delegate to `_unlocked`
 * helpers. Reads also lock because `get_file` returns a borrowed pointer whose
 * content may be replaced concurrently.
 */

#include <Cora/Core/SourceManager.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace cora::core {
namespace {
/**
 * @brief Reads a whole binary file.
 *
 * @param[in] path Filesystem path.
 * @return File contents, or an empty string when opening or reading
 *         fails.
 */
[[nodiscard]] std::string read_file_impl(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::string content{std::istreambuf_iterator<char>(input),
                        std::istreambuf_iterator<char>()};
    if (input.bad()) {
        return {};
    }
    return content;
}
}  // namespace

// =======================================================================
// SourceFile
// =======================================================================
SourceFile::SourceFile(FileID id, std::string path, SourceBuffer content,
                       bool virtual_file)
    : id_(id),
      path_(std::move(path)),
      content_(std::move(content)),
      virtual_(virtual_file) {
    rebuild_line_table();
}

void SourceFile::rebuild_line_table() {
    line_starts_.clear();
    line_starts_.push_back(0);
    const std::string_view text = content_.view();
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '\n' && index + 1 < text.size()) {
            line_starts_.push_back(static_cast<std::uint32_t>(index + 1));
        }
    }
}

std::uint32_t SourceFile::line_of(std::uint32_t offset) const {
    if (line_starts_.empty()) {
        return 1;
    }
    const auto found =
        std::upper_bound(line_starts_.begin(), line_starts_.end(), offset);
    return static_cast<std::uint32_t>(
        std::max<std::ptrdiff_t>(1, found - line_starts_.begin()));
}

std::uint32_t SourceFile::column_of(std::uint32_t offset) const {
    const std::uint32_t line = line_of(offset);
    const std::uint32_t start = line_start(line);
    return offset >= start ? offset - start + 1 : 1;
}

std::uint32_t SourceFile::line_start(std::uint32_t line) const {
    if (line_starts_.empty() || line == 0) {
        return 0;
    }
    const std::size_t index = line - 1;
    if (index >= line_starts_.size()) {
        return static_cast<std::uint32_t>(content_.size());
    }
    return line_starts_[index];
}

std::string_view SourceFile::line_text(std::uint32_t line) const {
    if (line_starts_.empty() || line == 0) {
        return {};
    }
    const std::size_t index = line - 1;
    if (index >= line_starts_.size()) {
        return {};
    }
    const std::string_view text = content_.view();
    const std::size_t start = line_starts_[index];
    std::size_t end =
        index + 1 < line_starts_.size() ? line_starts_[index + 1] : text.size();
    while (end > start && (text[end - 1] == '\n' || text[end - 1] == '\r')) {
        --end;
    }
    return text.substr(start, end - start);
}

SourceSpan SourceFile::span(std::uint32_t start,
                            std::uint32_t end) const noexcept {
    const std::uint32_t limit = static_cast<std::uint32_t>(content_.size());
    return SourceSpan{id_, std::min(start, limit), std::min(end, limit)};
}

void SourceFile::update(SourceBuffer content) {
    content_ = std::move(content);
    ++revision_;
    rebuild_line_table();
}

// =======================================================================
// SourceManager
// =======================================================================
SourceManager::SourceManager(SourceBufferOptions options)
    : buffer_options_(options) {}

SourceBufferOptions SourceManager::buffer_options() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return buffer_options_;
}

void SourceManager::set_buffer_options(SourceBufferOptions options) {
    std::lock_guard<std::mutex> lock(mutex_);
    buffer_options_ = options;
}

SourceLoadError SourceManager::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

std::string SourceManager::normalize_path(std::string_view path) {
    return normalize_path_unlocked(path);
}

std::string SourceManager::normalize_path_unlocked(std::string_view path) {
    if (path.empty()) {
        return {};
    }
    std::string text(path);
    std::replace(text.begin(), text.end(), '\\', '/');
    try {
        return std::filesystem::path(text).lexically_normal().generic_string();
    } catch (...) {
        return text;
    }
}

FileID SourceManager::add_virtual_file(std::string path, std::string content,
                                       bool replace) {
    const std::string normalized = normalize_path(path);

    // Avoid validating content that will not be stored. The replace check
    // is advisory; insert_file re-checks under the lock.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = paths_.find(normalized);
        if (found != paths_.end() && !replace) {
            last_error_ = {};
            return found->second;
        }
    }

    SourceBufferOptions options;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        options = buffer_options_;
    }

    SourceBufferResult loaded =
        SourceBuffer::from_bytes(std::move(content), options);
    if (!loaded.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = loaded.error();
        return INVALID_FILE_ID;
    }

    return insert_file(std::move(normalized), std::move(loaded).value(),
                       replace, true);
}

FileID SourceManager::add_file(std::string path, bool replace) {
    const std::string normalized = normalize_path(path);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = paths_.find(normalized);
        if (found != paths_.end() && !replace) {
            last_error_ = {};
            return found->second;
        }
    }

    SourceBufferOptions options;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        options = buffer_options_;
    }

    SourceBufferResult loaded = SourceBuffer::load(normalized, options);
    if (!loaded.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = loaded.error();
        return INVALID_FILE_ID;
    }

    return insert_file(std::move(normalized), std::move(loaded).value(),
                       replace, false);
}

FileID SourceManager::insert_file(std::string normalized, SourceBuffer content,
                                  bool replace, bool virtual_file) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = paths_.find(normalized);
    if (found != paths_.end()) {
        SourceFile* existing = get_file_unlocked(found->second);
        if (existing != nullptr && replace) {
            existing->update(std::move(content));
        }
        last_error_ = {};
        return found->second;
    }

    const FileID id = next_id_++;
    auto file = std::make_unique<SourceFile>(id, std::move(normalized),
                                             std::move(content), virtual_file);
    files_.push_back(std::move(file));
    paths_.emplace(files_.back()->path(), id);
    last_error_ = {};
    return id;
}

std::optional<std::string> SourceManager::read_file(const std::string& path) {
    std::string content = read_file_impl(path);
    if (content.empty()) {
        std::ifstream check(path, std::ios::binary);
        if (!check) {
            return std::nullopt;
        }
    }
    return content;
}

std::optional<FileID> SourceManager::get_file_id(std::string_view path) const {
    const std::string normalized = normalize_path(path);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = paths_.find(normalized);
    if (found == paths_.end()) {
        return std::nullopt;
    }
    return found->second;
}

SourceFile* SourceManager::get_file_unlocked(FileID id) const {
    if (id == INVALID_FILE_ID || id > files_.size()) {
        return nullptr;
    }
    return files_[id - 1].get();
}

const SourceFile* SourceManager::get_file(FileID id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return get_file_unlocked(id);
}

const std::string* SourceManager::get_source(FileID id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const SourceFile* file = get_file_unlocked(id);
    return file == nullptr ? nullptr : &file->content();
}

const SourceBuffer* SourceManager::get_buffer(FileID id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const SourceFile* file = get_file_unlocked(id);
    return file == nullptr ? nullptr : &file->buffer();
}

std::string_view SourceManager::get_source_view(FileID id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const SourceFile* file = get_file_unlocked(id);
    return file == nullptr ? std::string_view{} : file->content_view();
}

std::string_view SourceManager::get_path(FileID id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const SourceFile* file = get_file_unlocked(id);
    return file == nullptr ? std::string_view{} : file->path_view();
}

std::optional<SourceSpan> SourceManager::get_span(FileID id,
                                                  std::uint32_t start,
                                                  std::uint32_t end) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const SourceFile* file = get_file_unlocked(id);
    if (file == nullptr) {
        return std::nullopt;
    }
    return file->span(start, end);
}

std::vector<FileID> SourceManager::files() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<FileID> result;
    result.reserve(files_.size());
    for (const auto& file : files_) {
        if (file != nullptr) {
            result.push_back(file->id());
        }
    }
    return result;
}

std::size_t SourceManager::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return files_.size();
}

bool SourceManager::update_file(FileID id, std::string content) {
    SourceBufferOptions options;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        options = buffer_options_;
    }

    SourceBufferResult loaded =
        SourceBuffer::from_bytes(std::move(content), options);
    if (!loaded.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = loaded.error();
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    SourceFile* file = get_file_unlocked(id);
    if (file == nullptr) {
        return false;
    }
    file->update(std::move(loaded).value());
    last_error_ = {};
    return true;
}

bool SourceManager::remove_file(FileID id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id == INVALID_FILE_ID || id > files_.size()) {
        return false;
    }
    auto& slot = files_[id - 1];
    if (slot == nullptr) {
        return false;
    }
    paths_.erase(slot->path());
    slot.reset();
    return true;
}

void SourceManager::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    files_.clear();
    paths_.clear();
    last_error_ = {};
    next_id_ = 1;
}

}  // namespace cora::core
