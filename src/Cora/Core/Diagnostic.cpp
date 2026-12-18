/**
 * @file Diagnostic.cpp
 * @brief Implements diagnostic factories, label/suggestion storage, identity
 *        generation, and the fallback-span lookup.
 *
 * The file is deliberately allocation-light on empty operations: labels,
 * hints, and suggestions are only touched when a caller adds one. `identity`
 * builds a deduplication key from the stable code (when present), severity,
 * and message.
 */

#include <Cora/Core/Diagnostic.h>

#include <sstream>
#include <utility>

namespace cora::diag {
Diagnostic::Diagnostic(Severity severity, std::string_view message,
                       std::string_view code)
    : severity_(severity), code_(code), message_(message) {}

Diagnostic Diagnostic::error(std::string_view message, std::string_view code) {
    return Diagnostic(Severity::Error, message, code);
}

Diagnostic Diagnostic::warning(std::string_view message,
                               std::string_view code) {
    return Diagnostic(Severity::Warning, message, code);
}

Diagnostic Diagnostic::remark(std::string_view message, std::string_view code) {
    return Diagnostic(Severity::Remark, message, code);
}

Diagnostic Diagnostic::note(std::string_view message, std::string_view code) {
    return Diagnostic(Severity::Note, message, code);
}

Diagnostic Diagnostic::help(std::string_view message, std::string_view code) {
    return Diagnostic(Severity::Help, message, code);
}

Diagnostic Diagnostic::fatal(std::string_view message, std::string_view code) {
    return Diagnostic(Severity::Fatal, message, code);
}

SourceSpan Diagnostic::primary_span() const noexcept {
    for (const Label& label : labels_) {
        if (label.style == LabelStyle::Primary && label.span.is_valid()) {
            return label.span;
        }
    }
    if (!labels_.empty()) {
        return labels_.front().span;
    }
    return span_;
}

std::string Diagnostic::identity() const {
    const SourceSpan location = primary_span();
    std::ostringstream stream;
    stream << location.file_id << ':' << location.start_offset << ':'
           << location.end_offset << ':' << code_ << ':' << message_;
    return stream.str();
}

void Diagnostic::set_code(std::string_view code) {
    code_.assign(code.data(), code.size());
}

void Diagnostic::set_message(std::string_view message) {
    message_.assign(message.data(), message.size());
}

void Diagnostic::add_label(Label label) { labels_.push_back(std::move(label)); }

void Diagnostic::add_label(SourceSpan span, std::string_view message,
                           LabelStyle style) {
    labels_.emplace_back(span, std::string(message), style);
}

void Diagnostic::add_hint(std::string_view hint) { hints_.emplace_back(hint); }

void Diagnostic::add_suggestion(Suggestion suggestion) {
    suggestions_.push_back(std::move(suggestion));
}

void Diagnostic::add_suggestion(SourceSpan span, std::string_view replacement,
                                std::string_view message,
                                Applicability applicability) {
    suggestions_.emplace_back(span, std::string(replacement),
                              std::string(message), applicability);
}

void Diagnostic::clear() {
    severity_ = Severity::Error;
    severity_resolved_ = false;
    revision_ = 0;
    span_ = SourceSpan{};
    code_.clear();
    message_.clear();
    labels_.clear();
    hints_.clear();
    suggestions_.clear();
}

}  // namespace cora::diag
