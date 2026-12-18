/**
 * @file DiagnosticBuilder.cpp
 * @brief Implements builder construction, move semantics, RAII submission, and
 *        early `emit()`.
 *
 * An inactive builder owns no engine and its destructor is a no-op. Move
 * assignment submits any diagnostic already owned by the destination before
 * taking the source's state, so diagnostics are never silently dropped.
 */

#include <Cora/Core/DiagnosticBuilder.h>
#include <Cora/Core/DiagnosticEngine.h>

#include <utility>

namespace cora::diag {
DiagnosticBuilder::DiagnosticBuilder(DiagnosticEngine* engine,
                                     Severity severity,
                                     std::string_view message,
                                     std::string_view code)
    : engine_(engine), diagnostic_(severity, message, code) {}

DiagnosticBuilder::DiagnosticBuilder(DiagnosticEngine* engine,
                                     Diagnostic diagnostic)
    : engine_(engine), diagnostic_(std::move(diagnostic)) {}

DiagnosticBuilder::~DiagnosticBuilder() { emit(); }

DiagnosticBuilder::DiagnosticBuilder(DiagnosticBuilder&& other) noexcept
    : engine_(other.engine_),
      diagnostic_(std::move(other.diagnostic_)),
      cancelled_(other.cancelled_),
      emitted_(other.emitted_) {
    other.engine_ = nullptr;
    other.emitted_ = true;
}

DiagnosticBuilder& DiagnosticBuilder::operator=(
    DiagnosticBuilder&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    emit();
    engine_ = other.engine_;
    diagnostic_ = std::move(other.diagnostic_);
    cancelled_ = other.cancelled_;
    emitted_ = other.emitted_;
    other.engine_ = nullptr;
    other.emitted_ = true;
    return *this;
}

void DiagnosticBuilder::emit() {
    if (emitted_) {
        return;
    }
    emitted_ = true;
    if (engine_ == nullptr || cancelled_) {
        return;
    }
    engine_->report(diagnostic_);
}

}  // namespace cora::diag
