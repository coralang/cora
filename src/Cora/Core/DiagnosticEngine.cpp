/**
 * @file DiagnosticEngine.cpp
 * @brief Implements policy queries, thread-safe ingestion, error-limit
 *        handling, emitter fan-out, and flush/finish finalization.
 *
 * `report` applies `-w`/`-Werror`, updates atomic counters, injects the
 * one-time limit notice, and buffers accepted diagnostics. Emission is
 * serialized by `flush_mutex_`; the emitter list is snapshotted under its own
 * mutex so emitters can attach concurrently.
 */

#include <Cora/Core/DiagnosticEmitter.h>
#include <Cora/Core/DiagnosticEngine.h>

#include <algorithm>
#include <utility>

namespace cora::diag {
namespace {
/**
 * @brief Orders diagnostics by file, then start offset, then end offset.
 *
 * @param[in] lhs Left diagnostic.
 * @param[in] rhs Right diagnostic.
 * @return True when `lhs` should be emitted before `rhs`.
 */
[[nodiscard]] bool less_diagnostic(const Diagnostic& lhs,
                                   const Diagnostic& rhs) noexcept {
    const SourceSpan left = lhs.primary_span();
    const SourceSpan right = rhs.primary_span();
    if (left.file_id != right.file_id) {
        return left.file_id < right.file_id;
    }
    if (left.start_offset != right.start_offset) {
        return left.start_offset < right.start_offset;
    }
    return left.end_offset < right.end_offset;
}
}  // namespace

DiagnosticEngine::DiagnosticEngine(DiagnosticOptions options)
    : config_(std::move(options)) {}

DiagnosticBuilder DiagnosticEngine::diag(DiagID id) {
    return diag(id, SourceSpan{});
}

DiagnosticBuilder DiagnosticEngine::diag(DiagID id, SourceSpan span) {
    if (!is_valid_diag_id(id) || !is_enabled(id)) {
        return DiagnosticBuilder{};
    }
    return make_builder(id, span, diag_info(id).format);
}

bool DiagnosticEngine::is_enabled(DiagID id) const noexcept {
    return config_.is_enabled(id);
}

bool DiagnosticEngine::is_enabled(Severity severity) const noexcept {
    if (severity == Severity::Warning) {
        return config_.effective_level(Severity::Warning) != Severity::Ignored;
    }
    return severity != Severity::Ignored;
}

void DiagnosticEngine::report(Diagnostic diagnostic) {
    if (diagnostic.severity() == Severity::Ignored) {
        skipped_count_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    if (!diagnostic.severity_resolved()) {
        Severity severity = diagnostic.severity();
        if (severity == Severity::Warning) {
            severity = config_.effective_level(severity);
        }
        diagnostic.set_severity(severity);
        diagnostic.set_severity_resolved(true);
    }

    if (diagnostic.severity() == Severity::Ignored) {
        skipped_count_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    const bool is_error = diagnostic.is_error();
    const std::size_t limit = config_.error_limit();
    if (is_error && limit != 0) {
        const std::size_t current =
            error_count_.load(std::memory_order_relaxed);
        if (current >= limit) {
            limit_hit_.store(true, std::memory_order_relaxed);
            suppressed_error_count_.fetch_add(1, std::memory_order_relaxed);

            if (!limit_notice_added_.exchange(true,
                                              std::memory_order_relaxed)) {
                std::lock_guard<std::mutex> lock(buffer_mutex_);
                buffer_.push_back(make_limit_notice());
            }
            return;
        }
    }

    if (is_error) {
        error_count_.fetch_add(1, std::memory_order_relaxed);
    } else if (diagnostic.is_warning()) {
        warning_count_.fetch_add(1, std::memory_order_relaxed);
    }
    reported_count_.fetch_add(1, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        buffer_.push_back(std::move(diagnostic));
    }

    if (options().error_limit == 1 && is_error) {
        flush();
    }
}

void DiagnosticEngine::add_emitter(std::shared_ptr<DiagnosticEmitter> emitter) {
    if (emitter == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(emitter_mutex_);
    emitters_.push_back(std::move(emitter));
}

void DiagnosticEngine::add_output(
    DiagnosticFormat format, const cora::core::SourceManager& source_manager,
    std::ostream& out) {
    const DiagnosticOptions& current = options();
    switch (format) {
        case DiagnosticFormat::Terminal:
            add_emitter(std::make_shared<TextEmitter>(
                source_manager, out, current.color, current.show_carets,
                current.show_column, current.show_source_ranges,
                current.show_fixits, current.show_summary, current.show_option,
                current.absolute_paths));
            break;
        case DiagnosticFormat::Json:
            add_emitter(
                std::make_shared<JsonEmitter>(out, &source_manager, false));
            break;
        case DiagnosticFormat::Lsp:
            add_emitter(std::make_shared<LspEmitter>(source_manager, out));
            break;
    }
}

std::size_t DiagnosticEngine::emitter_count() const {
    std::lock_guard<std::mutex> lock(emitter_mutex_);
    return emitters_.size();
}

void DiagnosticEngine::clear_emitters() {
    std::lock_guard<std::mutex> lock(emitter_mutex_);
    emitters_.clear();
}

void DiagnosticEngine::flush() { flush_locked(); }

void DiagnosticEngine::finish() {
    if (finished_.exchange(true, std::memory_order_relaxed)) {
        return;
    }
    flush_locked();

    const auto emitters = emitter_snapshot();
    for (const auto& emitter : emitters) {
        emitter->finish();
    }
}

std::size_t DiagnosticEngine::buffered_count() const {
    std::lock_guard<std::mutex> lock(buffer_mutex_);
    return buffer_.size();
}

DiagnosticBuilder DiagnosticEngine::make_generic(Severity severity,
                                                 std::string_view message) {
    const Severity effective = config_.effective_level(severity);
    if (effective == Severity::Ignored) {
        return DiagnosticBuilder{};
    }
    Diagnostic diagnostic(effective, message);
    diagnostic.set_severity_resolved(true);
    return DiagnosticBuilder(this, std::move(diagnostic));
}

DiagnosticBuilder DiagnosticEngine::make_builder(DiagID id, SourceSpan span,
                                                 std::string_view message) {
    if (!is_valid_diag_id(id)) {
        return DiagnosticBuilder{};
    }
    const Severity severity = config_.effective_level(id);
    if (severity == Severity::Ignored) {
        return DiagnosticBuilder{};
    }

    Diagnostic diagnostic(severity, message, diag_info(id).code);
    diagnostic.set_severity_resolved(true);
    if (span.is_valid()) {
        diagnostic.set_span(span);
        diagnostic.add_label(span, {}, LabelStyle::Primary);
    }
    return DiagnosticBuilder(this, std::move(diagnostic));
}

Diagnostic DiagnosticEngine::make_limit_notice() const {
    Diagnostic diagnostic(Severity::Error,
                          diag_info(DiagID::err_too_many_errors).format,
                          diag_info(DiagID::err_too_many_errors).code);
    diagnostic.set_severity_resolved(true);
    return diagnostic;
}

std::vector<std::shared_ptr<DiagnosticEmitter>>
DiagnosticEngine::emitter_snapshot() const {
    std::lock_guard<std::mutex> lock(emitter_mutex_);
    return emitters_;
}

void DiagnosticEngine::flush_locked() {
    std::lock_guard<std::mutex> flush_lock(flush_mutex_);

    std::vector<Diagnostic> pending;
    {
        std::lock_guard<std::mutex> lock(buffer_mutex_);
        pending.swap(buffer_);
    }
    if (pending.empty()) {
        return;
    }

    if (options().sort_on_flush) {
        std::stable_sort(pending.begin(), pending.end(), less_diagnostic);
    }

    const auto emitters = emitter_snapshot();
    for (const Diagnostic& diagnostic : pending) {
        for (const auto& emitter : emitters) {
            emitter->emit(diagnostic);
        }
    }
    for (const auto& emitter : emitters) {
        emitter->flush();
    }
}

}  // namespace cora::diag
