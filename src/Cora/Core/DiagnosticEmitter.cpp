/**
 * @file DiagnosticEmitter.cpp
 * @brief Implements the terminal, JSON, and LSP emitters.
 *
 * Terminals render aligned snippets and optional carets; JSON emits a single
 * array framed by `[`/`]`; LSP groups diagnostics by file and emits one
 * `publishDiagnostics` notification per file. All emitters guard their mutable
 * state with a mutex because the engine may call them from any worker.
 */

#include <Cora/Core/DiagnosticEmitter.h>

#include <algorithm>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace cora::diag {
namespace {
/**
 * @brief Returns the ANSI color escape for a severity.
 *
 * @param[in] severity Diagnostic severity.
 * @return Escape sequence, or an empty string when uncolored.
 */
[[nodiscard]] const char* severity_color(Severity severity) noexcept {
    switch (severity) {
        case Severity::Error:
        case Severity::Fatal:
            return "\033[1;31m";
        case Severity::Warning:
            return "\033[1;33m";
        case Severity::Remark:
        case Severity::Note:
            return "\033[1;36m";
        case Severity::Help:
            return "\033[1;32m";
        case Severity::Ignored:
            break;
    }
    return "";
}

/**
 * @brief Returns the ` [code]` suffix for a diagnostic.
 *
 * @param[in] diagnostic Diagnostic to inspect.
 * @return Suffix, or an empty string when no code is set.
 */
[[nodiscard]] std::string code_suffix(const Diagnostic& diagnostic) {
    if (!diagnostic.has_code()) {
        return {};
    }
    return " [" + diagnostic.code() + "]";
}

/**
 * @brief Resolves the display path for a file.
 *
 * @param[in] source_manager Source lookup.
 * @param[in] file_id File to name.
 * @param[in] absolute True to convert to an absolute filesystem path.
 * @return Display path; absolute conversion failures keep the relative
 *         path.
 */
[[nodiscard]] std::string make_path(const SourceManager& source_manager,
                                    cora::core::FileID file_id, bool absolute) {
    std::string path(source_manager.get_path(file_id));
    if (absolute && !path.empty()) {
        try {
            path = std::filesystem::absolute(path).string();
        } catch (...) {
        }
    }
    return path;
}
}  // namespace

// =======================================================================
// TextEmitter
// =======================================================================
TextEmitter::TextEmitter(const SourceManager& source_manager, std::ostream& out,
                         bool use_color, bool show_carets, bool show_column,
                         bool show_source_ranges, bool show_fixits,
                         bool show_summary, bool show_option,
                         bool absolute_paths)
    : source_manager_(source_manager),
      out_(out),
      color_(use_color),
      show_carets_(show_carets),
      show_column_(show_column),
      show_source_ranges_(show_source_ranges),
      show_fixits_(show_fixits),
      show_summary_(show_summary),
      show_option_(show_option),
      absolute_paths_(absolute_paths) {}

void TextEmitter::emit(const Diagnostic& diagnostic) {
    std::lock_guard<std::mutex> lock(mutex_);
    emit_locked(diagnostic);
}

void TextEmitter::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    out_.flush();
}

void TextEmitter::finish() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (summary_written_ || !show_summary_) {
        return;
    }
    summary_written_ = true;
    if (errors_ == 0 && warnings_ == 0) {
        return;
    }
    out_ << '\n';
    if (errors_ != 0) {
        out_ << errors_ << (errors_ == 1 ? " error" : " errors");
        if (warnings_ != 0) {
            out_ << " and ";
        }
    }
    if (warnings_ != 0) {
        out_ << warnings_ << (warnings_ == 1 ? " warning" : " warnings");
    }
    out_ << " generated.\n";
    out_.flush();
}

void TextEmitter::emit_locked(const Diagnostic& diagnostic) {
    const SourceSpan span = diagnostic.primary_span();
    if (is_error_severity(diagnostic.severity())) {
        ++errors_;
    } else if (diagnostic.is_warning()) {
        ++warnings_;
    }

    write_header(diagnostic, span);

    if (show_carets_ && span.is_valid()) {
        const cora::core::SourceFile* file =
            source_manager_.get_file(span.file_id);
        if (file != nullptr) {
            const std::uint32_t line = file->line_of(span.start_offset);
            const std::uint32_t column = file->column_of(span.start_offset);
            const std::string_view text = file->line_text(line);
            if (!text.empty()) {
                out_ << "  " << text << '\n';
                std::uint32_t width = span.end_offset > span.start_offset
                                          ? span.end_offset - span.start_offset
                                          : 1;
                if (width == 0) {
                    width = 1;
                }
                out_ << "  " << std::string(column > 0 ? column - 1 : 0, ' ');
                out_ << (diagnostic.severity() == Severity::Warning ? '~'
                                                                    : '^');
                for (std::uint32_t index = 1; index < width; ++index) {
                    out_ << (diagnostic.severity() == Severity::Warning ? '~'
                                                                        : '^');
                }
                for (const Label& label : diagnostic.labels()) {
                    if (label.span.file_id == span.file_id &&
                        label.span.start_offset == span.start_offset &&
                        !label.message.empty()) {
                        out_ << ' ' << label.message;
                        break;
                    }
                }
                out_ << '\n';
            }
        }
    }

    for (const Label& label : diagnostic.labels()) {
        if (show_source_ranges_ && label.style == LabelStyle::Secondary &&
            label.span.is_valid()) {
            write_snippet(label, diagnostic.severity());
        }
    }
    for (const std::string& hint : diagnostic.hints()) {
        out_ << hint << '\n';
    }
    for (const Suggestion& suggestion : diagnostic.suggestions()) {
        if (!show_fixits_) {
            break;
        }
        out_ << "note: suggested replacement ";
        detail::write_json_string(out_, suggestion.replacement);
        if (!suggestion.message.empty()) {
            out_ << ": " << suggestion.message;
        }
        out_ << '\n';
    }
    out_ << '\n';
}

void TextEmitter::write_header(const Diagnostic& diagnostic, SourceSpan span) {
    if (span.is_valid()) {
        const cora::core::SourceFile* file =
            source_manager_.get_file(span.file_id);
        if (file != nullptr) {
            out_ << make_path(source_manager_, span.file_id, absolute_paths_)
                 << ':' << file->line_of(span.start_offset);
            if (show_column_) {
                out_ << ':' << file->column_of(span.start_offset);
            }
            out_ << ": ";
        }
    }

    if (color_) {
        out_ << severity_color(diagnostic.severity());
    }
    out_ << severity_name(diagnostic.severity()) << ':';
    if (color_) {
        out_ << "\033[0m";
    }
    out_ << ' ' << diagnostic.message();
    if (show_option_) {
        out_ << code_suffix(diagnostic);
    }
    out_ << '\n';
}

void TextEmitter::write_snippet(const Label& label, Severity severity) {
    (void)label;
    (void)severity;
}

// =======================================================================
// JsonEmitter
// =======================================================================
void JsonEmitter::emit(const Diagnostic& diagnostic) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (finished_) {
        return;
    }
    if (!started_) {
        out_ << '[';
        started_ = true;
    } else {
        out_ << ',';
    }
    if (pretty_) {
        out_ << '\n';
    }
    write_diagnostic(diagnostic);
    out_.flush();
}

void JsonEmitter::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    out_.flush();
}

void JsonEmitter::finish() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (finished_) {
        return;
    }
    finished_ = true;
    if (!started_) {
        out_ << '[';
        started_ = true;
    }
    out_ << ']';
    if (pretty_) {
        out_ << '\n';
    }
    out_.flush();
}

void JsonEmitter::write_diagnostic(const Diagnostic& diagnostic) {
    out_ << "{\"severity\":";
    detail::write_json_string(out_, severity_name(diagnostic.severity()));
    out_ << ",\"code\":";
    detail::write_json_string(out_, diagnostic.code());
    out_ << ",\"message\":";
    detail::write_json_string(out_, diagnostic.message());
    const SourceSpan span = diagnostic.primary_span();
    if (span.is_valid()) {
        out_ << ",\"location\":";
        write_location(span);
    }
    out_ << ",\"labels\":[";
    for (std::size_t index = 0; index < diagnostic.labels().size(); ++index) {
        if (index != 0) {
            out_ << ',';
        }
        const Label& label = diagnostic.labels()[index];
        out_ << "{\"style\":";
        detail::write_json_string(out_, label_style_name(label.style));
        out_ << ",\"message\":";
        detail::write_json_string(out_, label.message);
        if (label.span.is_valid()) {
            out_ << ",\"location\":";
            write_location(label.span);
        }
        out_ << '}';
    }
    out_ << "],\"hints\":[";
    for (std::size_t index = 0; index < diagnostic.hints().size(); ++index) {
        if (index != 0) {
            out_ << ',';
        }
        detail::write_json_string(out_, diagnostic.hints()[index]);
    }
    out_ << "],\"suggestions\":[";
    for (std::size_t index = 0; index < diagnostic.suggestions().size();
         ++index) {
        if (index != 0) {
            out_ << ',';
        }
        const Suggestion& suggestion = diagnostic.suggestions()[index];
        out_ << "{\"replacement\":";
        detail::write_json_string(out_, suggestion.replacement);
        out_ << ",\"message\":";
        detail::write_json_string(out_, suggestion.message);
        out_ << ",\"applicability\":";
        detail::write_json_string(out_,
                                  applicability_name(suggestion.applicability));
        out_ << '}';
    }
    out_ << "]}";
}

void JsonEmitter::write_location(SourceSpan span) {
    std::string path;
    std::uint32_t line = 1;
    std::uint32_t column = 1;
    if (source_manager_ != nullptr) {
        path = make_path(*source_manager_, span.file_id, false);
        if (const cora::core::SourceFile* file =
                source_manager_->get_file(span.file_id)) {
            line = file->line_of(span.start_offset);
            column = file->column_of(span.start_offset);
        }
    }
    out_ << "{\"file\":";
    detail::write_json_string(out_, path);
    out_ << ",\"uri\":";
    detail::write_json_string(out_, detail::file_uri(path));
    out_ << ",\"line\":" << line << ",\"column\":" << column
         << ",\"start\":" << span.start_offset << ",\"end\":" << span.end_offset
         << '}';
}

// =======================================================================
// LspEmitter
// =======================================================================
void LspEmitter::emit(const Diagnostic& diagnostic) {
    std::lock_guard<std::mutex> lock(mutex_);
    const SourceSpan span = diagnostic.primary_span();
    const cora::core::FileID file_id =
        span.is_valid() ? span.file_id : cora::core::INVALID_FILE_ID;
    pending_[file_id].push_back(diagnostic);
    dirty_ = true;
}

void LspEmitter::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    write_pending_locked();
    out_.flush();
}

void LspEmitter::finish() {
    std::lock_guard<std::mutex> lock(mutex_);
    write_pending_locked();
    out_.flush();
}

void LspEmitter::write_pending_locked() {
    if (!dirty_) {
        return;
    }
    dirty_ = false;
    for (const auto& [file_id, diagnostics] : pending_) {
        write_notification(file_id, diagnostics);
    }
    pending_.clear();
}

void LspEmitter::write_notification(
    cora::core::FileID file_id, const std::vector<Diagnostic>& diagnostics) {
    const std::string path = make_path(source_manager_, file_id, false);
    std::ostringstream body;
    body << "{\"jsonrpc\":\"2.0\",\"method\":"
         << "\"textDocument/publishDiagnostics\",\"params\":{"
         << "\"uri\":";
    detail::write_json_string(body, detail::file_uri(path));
    body << ",\"diagnostics\":[";
    for (std::size_t index = 0; index < diagnostics.size(); ++index) {
        if (index != 0) {
            body << ',';
        }
        const Diagnostic& diagnostic = diagnostics[index];
        const SourceSpan span = diagnostic.primary_span();
        std::uint32_t line = 0;
        std::uint32_t column = 0;
        std::uint32_t end_line = line;
        std::uint32_t end_column = column;
        if (const cora::core::SourceFile* file =
                source_manager_.get_file(file_id)) {
            if (span.is_valid()) {
                line = file->line_of(span.start_offset) - 1;
                column = file->column_of(span.start_offset) - 1;
                end_line = file->line_of(span.end_offset) - 1;
                end_column = file->column_of(span.end_offset) - 1;
            }
        }
        body << "{\"range\":{\"start\":{\"line\":" << line
             << ",\"character\":" << column
             << "},\"end\":{\"line\":" << end_line
             << ",\"character\":" << end_column << "}},\"severity\":"
             << detail::lsp_severity(diagnostic.severity()) << ",\"code\":";
        detail::write_json_string(body, diagnostic.code());
        body << ",\"source\":\"cora\",\"message\":";
        detail::write_json_string(body, diagnostic.message());
        body << '}';
    }
    body << "]}}";
    const std::string payload = body.str();
    out_ << "Content-Length: " << payload.size() << "\r\n\r\n" << payload;
}

}  // namespace cora::diag
