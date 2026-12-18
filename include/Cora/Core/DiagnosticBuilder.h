/**
 * @file DiagnosticBuilder.h
 * @brief Defines the stack-only fluent builder that submits diagnostics on
 *        destruction.
 *
 * The builder is the zero-cost fast path: when its diagnostic is filtered out,
 * it holds no engine pointer and its methods become no-ops. A live builder
 * accumulates one `Diagnostic` value and transfers it to the engine exactly
 * once, either on `emit()` or at scope exit.
 */
#ifndef CORA_DIAGNOSTIC_BUILDER_H
#define CORA_DIAGNOSTIC_BUILDER_H

#include <Cora/Core/Diagnostic.h>

#include <string>
#include <string_view>
#include <utility>

/** @brief Diagnostic construction, classification, and reporting. */
namespace cora::diag {

class DiagnosticEngine;  ///< Submission sink; see DiagnosticEngine.h.

/// Stack-only fluent builder with automatic RAII submission.
///
/// The builder is disabled when its diagnostic is filtered out. Disabled
/// builders do not allocate, copy messages, or touch the engine; this is the
/// foundation of the zero-cost diagnostic path.
///
/// Usage:
///     engine.emit(DiagID::warn_unused_variable, span, name)
///           .note("prefix it with '_' to silence this warning");
///
/// The diagnostic is submitted when the builder goes out of scope. Call
/// `emit()` to submit early, or `cancel()` to suppress it.
class DiagnosticBuilder {
   public:
    /// @brief Creates an inactive builder.
    DiagnosticBuilder() = default;

    /**
     * @brief Creates a builder for a generic diagnostic.
     *
     * @param[in,out] engine Submission engine; null creates an inactive
     *        builder.
     * @param[in] severity Diagnostic severity.
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable code.
     */
    DiagnosticBuilder(DiagnosticEngine* engine, Severity severity,
                      std::string_view message, std::string_view code = {});
    /**
     * @brief Creates a builder around an already materialized diagnostic.
     *
     * @param[in,out] engine Submission engine; null creates an inactive
     *        builder.
     * @param[in] diagnostic Diagnostic to submit.
     */
    DiagnosticBuilder(DiagnosticEngine* engine, Diagnostic diagnostic);

    /// @brief Submits the diagnostic when still active.
    ~DiagnosticBuilder();

    DiagnosticBuilder(const DiagnosticBuilder&) =
        delete;  ///< Builders are unique owners.
    DiagnosticBuilder& operator=(const DiagnosticBuilder&) =
        delete;  ///< Builders are unique owners.

    /**
     * @brief Transfers pending state from `other`.
     *
     * @param[in,out] other Builder left inactive and unbound.
     */
    DiagnosticBuilder(DiagnosticBuilder&& other) noexcept;
    /**
     * @brief Replaces this builder's state with `other`'s.
     *
     * Any diagnostic already owned by `*this` is submitted first.
     *
     * @param[in,out] other Builder left inactive and unbound.
     * @return `*this`.
     */
    DiagnosticBuilder& operator=(DiagnosticBuilder&& other) noexcept;

    /// @brief Returns true when methods still mutate and submission is pending.
    [[nodiscard]] bool active() const noexcept {
        return engine_ != nullptr && !cancelled_ && !emitted_;
    }
    /// @brief Returns `active()`.
    explicit operator bool() const noexcept { return active(); }

    /// @brief Returns the accumulated diagnostic.
    [[nodiscard]] const Diagnostic& diagnostic() const noexcept {
        return diagnostic_;
    }
    /// @brief Returns the accumulated diagnostic for mutation.
    [[nodiscard]] Diagnostic& diagnostic() noexcept { return diagnostic_; }

    /**
     * @brief Replaces the stable code when active.
     *
     * @param[in] value New code.
     * @return `*this`.
     */
    DiagnosticBuilder& code(std::string_view value) {
        if (active()) {
            diagnostic_.set_code(value);
        }
        return *this;
    }

    /**
     * @brief Replaces the message when active.
     *
     * @param[in] value New message.
     * @return `*this`.
     */
    DiagnosticBuilder& message(std::string_view value) {
        if (active()) {
            diagnostic_.set_message(value);
        }
        return *this;
    }

    /**
     * @brief Adds a primary label when active and the span is valid.
     *
     * @param[in] span Highlighted range.
     * @param[in] label_message Optional label text.
     * @return `*this`.
     */
    DiagnosticBuilder& primary(SourceSpan span,
                               std::string_view label_message = {}) {
        if (active() && span.is_valid()) {
            diagnostic_.add_label(span, label_message, LabelStyle::Primary);
        }
        return *this;
    }

    /**
     * @brief Adds a secondary label when active and the span is valid.
     *
     * @param[in] span Highlighted range.
     * @param[in] label_message Optional label text.
     * @return `*this`.
     */
    DiagnosticBuilder& secondary(SourceSpan span,
                                 std::string_view label_message = {}) {
        if (active() && span.is_valid()) {
            diagnostic_.add_label(span, label_message, LabelStyle::Secondary);
        }
        return *this;
    }

    /**
     * @brief Adds a label when active and the span is valid.
     *
     * @param[in] span Highlighted range.
     * @param[in] label_message Optional label text.
     * @param[in] style Rendering style.
     * @return `*this`.
     */
    DiagnosticBuilder& label(SourceSpan span,
                             std::string_view label_message = {},
                             LabelStyle style = LabelStyle::Primary) {
        if (active() && span.is_valid()) {
            diagnostic_.add_label(span, label_message, style);
        }
        return *this;
    }

    /**
     * @brief Appends a note when active.
     *
     * @param[in] note_message Note text.
     * @return `*this`.
     */
    DiagnosticBuilder& note(std::string_view note_message) {
        if (active()) {
            diagnostic_.add_hint(note_message);
        }
        return *this;
    }

    /**
     * @brief Appends a hint when active.
     *
     * @param[in] hint_message Hint text.
     * @return `*this`.
     */
    DiagnosticBuilder& hint(std::string_view hint_message) {
        if (active()) {
            diagnostic_.add_hint(hint_message);
        }
        return *this;
    }

    /**
     * @brief Appends a `help:`-prefixed hint when active.
     *
     * @param[in] help_message Help text without the prefix.
     * @return `*this`.
     */
    DiagnosticBuilder& help(std::string_view help_message) {
        if (active()) {
            std::string text("help: ");
            text.append(help_message.data(), help_message.size());
            diagnostic_.add_hint(text);
        }
        return *this;
    }

    /**
     * @brief Adds a replacement suggestion when active and the span is valid.
     *
     * @param[in] span Range to replace.
     * @param[in] replacement Replacement text.
     * @param[in] message Optional explanation.
     * @param[in] applicability Safety class.
     * @return `*this`.
     */
    DiagnosticBuilder& suggest(
        SourceSpan span, std::string_view replacement,
        std::string_view message = {},
        Applicability applicability = Applicability::MachineApplicable) {
        if (active() && span.is_valid()) {
            diagnostic_.add_suggestion(span, replacement, message,
                                       applicability);
        }
        return *this;
    }

    /**
     * @brief Alias for `suggest`.
     *
     * @param[in] span Range to replace.
     * @param[in] replacement Replacement text.
     * @param[in] message Optional explanation.
     * @param[in] applicability Safety class.
     * @return `*this`.
     */
    DiagnosticBuilder& fix(
        SourceSpan span, std::string_view replacement,
        std::string_view message = {},
        Applicability applicability = Applicability::MachineApplicable) {
        return suggest(span, replacement, message, applicability);
    }

    /// Cancel submission. Useful for speculative parsing/backtracking.
    void cancel() noexcept { cancelled_ = true; }
    /// @brief Alias for `cancel`.
    void suppress() noexcept { cancel(); }

    /// Submit early. Safe to call multiple times; only the first call reports.
    void emit();

   private:
    DiagnosticEngine* engine_ =
        nullptr;              ///< Submission sink; null means inactive.
    Diagnostic diagnostic_;   ///< Diagnostic under construction.
    bool cancelled_ = false;  ///< True after `cancel()`.
    bool emitted_ = false;    ///< True after the first submission.
};

}  // namespace cora::diag

#endif  // CORA_DIAGNOSTIC_BUILDER_H
