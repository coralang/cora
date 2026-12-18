/**
 * @file DiagnosticEmitter.h
 * @brief Defines the pluggable diagnostic output interface and the built-in
 *        terminal, JSON, LSP, collecting, and callback emitters.
 *
 * Emitters receive fully materialized diagnostics. The engine serializes calls
 * per emitter, but each implementation still guards mutable state so it can be
 * used directly from multiple threads. Source excerpts are resolved through a
 * borrowed `SourceManager`, which must outlive the emitter.
 */
#ifndef CORA_DIAGNOSTIC_EMITTER_H
#define CORA_DIAGNOSTIC_EMITTER_H

#include <Cora/Core/Diagnostic.h>
#include <Cora/Core/SourceManager.h>

#include <cstddef>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/** @brief Diagnostic construction, classification, and reporting. */
namespace cora::diag {

using SourceSpan =
    cora::core::SourceSpan;  ///< Source range attached to labels.
using SourceManager =
    cora::core::SourceManager;  ///< Source-text lookup used for excerpts.

/// Pluggable diagnostic output.
///
/// Implement this interface to add a new format or sink. The engine serializes
/// calls, but implementations may still guard their own state for direct use.
class DiagnosticEmitter {
   public:
    /// @brief Releases the emitter.
    virtual ~DiagnosticEmitter() = default;
    /**
     * @brief Consumes one diagnostic.
     *
     * @param[in] diagnostic Diagnostic to render or store.
     */
    virtual void emit(const Diagnostic& diagnostic) = 0;
    /// @brief Flushes buffered output without closing the sink.
    virtual void flush() {}
    /// @brief Finalizes output; called once at engine shutdown.
    virtual void finish() {}
};

/** @brief Shared rendering helpers used by the built-in emitters. */
namespace detail {

/**
 * @brief Writes `value` as a quoted, escaped JSON string.
 *
 * Control characters below `0x20` are emitted as `\u00XX`; the standard
 * short escapes are used where available.
 *
 * @param[in,out] out Destination stream.
 * @param[in] value Text to encode.
 */
inline void write_json_string(std::ostream& out, std::string_view value) {
    constexpr const char* hex = "0123456789abcdef";
    out.put('"');
    for (unsigned char character : value) {
        switch (character) {
            case '"':
                out << "\\\"";
                break;
            case '\\':
                out << "\\\\";
                break;
            case '\b':
                out << "\\b";
                break;
            case '\f':
                out << "\\f";
                break;
            case '\n':
                out << "\\n";
                break;
            case '\r':
                out << "\\r";
                break;
            case '\t':
                out << "\\t";
                break;
            default:
                if (character < 0x20) {
                    out << "\\u00" << hex[(character >> 4) & 0x0f]
                        << hex[character & 0x0f];
                } else {
                    out.put(static_cast<char>(character));
                }
                break;
        }
    }
    out.put('"');
}

/**
 * @brief Encodes `value` as an owning JSON string.
 *
 * @param[in] value Text to encode.
 * @return Quoted JSON string including surrounding quotes.
 */
[[nodiscard]] inline std::string json_string(std::string_view value) {
    std::ostringstream stream;
    write_json_string(stream, value);
    return stream.str();
}

/**
 * @brief Converts a filesystem path to a `file://` URI.
 *
 * Windows drive letters gain a leading slash, backslashes become forward
 * slashes, and space, percent, hash, and question mark are percent-encoded.
 *
 * @param[in] path Source path.
 * @return Percent-encoded file URI.
 */
[[nodiscard]] inline std::string file_uri(std::string_view path) {
    std::string uri = "file://";
    if (path.size() >= 2 && path[1] == ':') {
        uri.push_back('/');
    }
    for (char character : path) {
        switch (character) {
            case '\\':
                uri.push_back('/');
                break;
            case ' ':
                uri.append("%20");
                break;
            case '%':
                uri.append("%25");
                break;
            case '#':
                uri.append("%23");
                break;
            case '?':
                uri.append("%3F");
                break;
            default:
                uri.push_back(character);
                break;
        }
    }
    return uri;
}

/**
 * @brief Maps an internal severity to the LSP numeric severity.
 *
 * @param[in] severity Internal severity.
 * @return 1 = error, 2 = warning, 3 = note, 4 = hint.
 */
[[nodiscard]] inline int lsp_severity(Severity severity) noexcept {
    switch (severity) {
        case Severity::Error:
        case Severity::Fatal:
            return 1;
        case Severity::Warning:
            return 2;
        case Severity::Remark:
        case Severity::Note:
            return 3;
        case Severity::Help:
            return 4;
        case Severity::Ignored:
            return 4;
    }
    return 1;
}

/**
 * @brief Returns true when a code needs a `-W` prefix in terminal output.
 *
 * @param[in] code Stable diagnostic code.
 * @return True for non-empty codes not already starting with `E` or `W`.
 */
[[nodiscard]] inline bool needs_warning_prefix(
    const std::string& code) noexcept {
    return !code.empty() && code.front() != 'E' && code.front() != 'W';
}

}  // namespace detail

/// Human-readable clang-like terminal renderer with source snippets.
class TextEmitter final : public DiagnosticEmitter {
   public:
    /**
     * @brief Creates a terminal emitter.
     *
     * @param[in] source_manager Source lookup; must outlive the emitter.
     * @param[in,out] out Destination stream; must outlive the emitter.
     * @param[in] use_color Enable ANSI colors.
     * @param[in] show_carets Render `^^^` markers.
     * @param[in] show_column Include column numbers.
     * @param[in] show_source_ranges Render whole ranges.
     * @param[in] show_fixits Render replacement suggestions.
     * @param[in] show_summary Print final counts.
     * @param[in] show_option Include the triggering `-W` option.
     * @param[in] absolute_paths Print absolute source paths.
     */
    explicit TextEmitter(const SourceManager& source_manager,
                         std::ostream& out = std::cerr, bool use_color = true,
                         bool show_carets = true, bool show_column = true,
                         bool show_source_ranges = false,
                         bool show_fixits = true, bool show_summary = true,
                         bool show_option = true, bool absolute_paths = false);

    /**
     * @brief Renders one diagnostic and updates the summary counters.
     *
     * @param[in] diagnostic Diagnostic to render.
     */
    void emit(const Diagnostic& diagnostic) override;
    /// @brief Flushes the destination stream.
    void flush() override;
    /// @brief Writes the optional final summary and flushes.
    void finish() override;

   private:
    /**
     * @brief Renders one diagnostic while `mutex_` is held.
     *
     * @param[in] diagnostic Diagnostic to render.
     */
    void emit_locked(const Diagnostic& diagnostic);
    /**
     * @brief Writes the `path:line:column: severity:` header.
     *
     * @param[in] diagnostic Diagnostic owning the message.
     * @param[in] span Span used for the location.
     */
    void write_header(const Diagnostic& diagnostic, SourceSpan span);
    /**
     * @brief Writes one source excerpt with carets or range markers.
     *
     * @param[in] label Label selecting the excerpt.
     * @param[in] severity Severity used for coloring.
     */
    void write_snippet(const Label& label, Severity severity);

    const SourceManager& source_manager_;  ///< Borrowed source lookup.
    std::ostream& out_;                    ///< Borrowed destination stream.
    bool color_;                           ///< Enable ANSI colors.
    bool show_carets_;                     ///< Render caret markers.
    bool show_column_;                     ///< Include column numbers.
    bool show_source_ranges_;              ///< Render complete ranges.
    bool show_fixits_;                     ///< Render replacement suggestions.
    bool show_summary_;                    ///< Print final counts.
    bool show_option_;                     ///< Include the triggering option.
    bool absolute_paths_;                  ///< Print absolute paths.
    mutable std::mutex mutex_;      ///< Guards counters and stream writes.
    std::size_t errors_ = 0;        ///< Errors rendered so far.
    std::size_t warnings_ = 0;      ///< Warnings rendered so far.
    bool summary_written_ = false;  ///< True after the summary is emitted.
};

/// Machine-readable JSON array output.
///
/// Each diagnostic becomes an object containing severity, code, message,
/// location, labels, hints and suggestions.
class JsonEmitter final : public DiagnosticEmitter {
   public:
    /**
     * @brief Creates a JSON emitter with an optional source lookup.
     *
     * @param[in,out] out Destination stream; must outlive the emitter.
     * @param[in] source_manager Optional source lookup; may be null.
     * @param[in] pretty Pretty-print the array.
     */
    explicit JsonEmitter(std::ostream& out,
                         const SourceManager* source_manager = nullptr,
                         bool pretty = false)
        : out_(out), source_manager_(source_manager), pretty_(pretty) {}

    /**
     * @brief Creates a JSON emitter with a required source lookup.
     *
     * @param[in] source_manager Source lookup; must outlive the emitter.
     * @param[in,out] out Destination stream; must outlive the emitter.
     * @param[in] pretty Pretty-print the array.
     */
    JsonEmitter(const SourceManager& source_manager, std::ostream& out,
                bool pretty = false)
        : out_(out), source_manager_(&source_manager), pretty_(pretty) {}

    /**
     * @brief Appends one diagnostic object to the JSON array.
     *
     * @param[in] diagnostic Diagnostic to encode.
     */
    void emit(const Diagnostic& diagnostic) override;
    /// @brief Flushes the destination stream.
    void flush() override;
    /// @brief Closes the JSON array exactly once.
    void finish() override;

   private:
    /**
     * @brief Writes one diagnostic object while `mutex_` is held.
     *
     * @param[in] diagnostic Diagnostic to encode.
     */
    void write_diagnostic(const Diagnostic& diagnostic);
    /**
     * @brief Writes the `location` object for a span.
     *
     * @param[in] span Span to encode.
     */
    void write_location(SourceSpan span);

    std::ostream& out_;                    ///< Borrowed destination stream.
    const SourceManager* source_manager_;  ///< Optional borrowed source lookup.
    bool pretty_;                          ///< Pretty-print the array.
    bool started_ = false;                 ///< True after the opening bracket.
    bool finished_ = false;                ///< True after the closing bracket.
    mutable std::mutex mutex_;  ///< Guards array framing and stream writes.
};

/// LSP `textDocument/publishDiagnostics` notifications grouped by file.
class LspEmitter final : public DiagnosticEmitter {
   public:
    /**
     * @brief Creates an LSP emitter.
     *
     * @param[in] source_manager Source lookup; must outlive the emitter.
     * @param[in,out] out Destination stream; must outlive the emitter.
     */
    explicit LspEmitter(const SourceManager& source_manager, std::ostream& out)
        : source_manager_(source_manager), out_(out) {}

    /**
     * @brief Buffers one diagnostic for its source file.
     *
     * @param[in] diagnostic Diagnostic to queue.
     */
    void emit(const Diagnostic& diagnostic) override;
    /// @brief Publishes pending notifications.
    void flush() override;
    /// @brief Publishes pending notifications and marks the emitter finished.
    void finish() override;

   private:
    /**
     * @brief Writes one `publishDiagnostics` notification.
     *
     * @param[in] file_id File the diagnostics belong to.
     * @param[in] diagnostics Diagnostics to publish.
     */
    void write_notification(cora::core::FileID file_id,
                            const std::vector<Diagnostic>& diagnostics);
    /**
     * @brief Publishes every pending file while `mutex_` is held.
     */
    void write_pending_locked();

    const SourceManager& source_manager_;  ///< Borrowed source lookup.
    std::ostream& out_;                    ///< Borrowed destination stream.
    mutable std::mutex mutex_;  ///< Guards `pending_` and stream writes.
    std::map<cora::core::FileID, std::vector<Diagnostic>>
        pending_;         ///< Diagnostics per file.
    bool dirty_ = false;  ///< True when `pending_` has unpublished entries.
};

/// In-memory emitter for unit tests.
class CollectingEmitter final : public DiagnosticEmitter {
   public:
    /**
     * @brief Stores a copy of `diagnostic`.
     *
     * @param[in] diagnostic Diagnostic to store.
     */
    void emit(const Diagnostic& diagnostic) override {
        std::lock_guard<std::mutex> lock(mutex_);
        diagnostics_.push_back(diagnostic);
    }

    /// @brief Returns a copy of every collected diagnostic.
    [[nodiscard]] std::vector<Diagnostic> diagnostics() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return diagnostics_;
    }

    /// @brief Moves out every collected diagnostic and empties the store.
    [[nodiscard]] std::vector<Diagnostic> take() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<Diagnostic> result;
        result.swap(diagnostics_);
        return result;
    }

    /// @brief Returns the number of collected diagnostics.
    [[nodiscard]] std::size_t count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return diagnostics_.size();
    }

    /// @brief Returns the most recent diagnostic, or `std::nullopt` when empty.
    [[nodiscard]] std::optional<Diagnostic> last() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (diagnostics_.empty()) {
            return std::nullopt;
        }
        return diagnostics_.back();
    }

    /// @brief Removes every stored diagnostic.
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        diagnostics_.clear();
    }

   private:
    mutable std::mutex mutex_;             ///< Guards `diagnostics_`.
    std::vector<Diagnostic> diagnostics_;  ///< Collected diagnostics.
};

using UnitTestEmitter = CollectingEmitter;  ///< Compatibility alias for tests.

/// Adapter for arbitrary callbacks. Useful for embedding and custom sinks.
class CallbackEmitter final : public DiagnosticEmitter {
   public:
    using Callback =
        std::function<void(const Diagnostic&)>;  ///< Sink signature.

    /**
     * @brief Creates a callback emitter.
     *
     * @param[in] callback Function invoked for every diagnostic; may be empty.
     */
    explicit CallbackEmitter(Callback callback)
        : callback_(std::move(callback)) {}

    /**
     * @brief Invokes the callback when one is set.
     *
     * @param[in] diagnostic Diagnostic to forward.
     */
    void emit(const Diagnostic& diagnostic) override {
        if (callback_) {
            callback_(diagnostic);
        }
    }

   private:
    Callback callback_;  ///< Destination callback; may be empty.
};

}  // namespace cora::diag

#endif  // CORA_DIAGNOSTIC_EMITTER_H
