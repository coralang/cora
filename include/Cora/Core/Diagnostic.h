/**
 * @file Diagnostic.h
 * @brief Defines the materialized diagnostic value type: severity, labels,
 *        suggestions, notes, and a stable identity.
 *
 * Diagnostics here are plain values with no dependency on the engine or on an
 * output format. Front ends build them, the engine filters/reports them, and
 * emitters render them without reaching back into compiler state.
 */
#ifndef CORA_DIAGNOSTIC_DIAGNOSTIC_H
#define CORA_DIAGNOSTIC_DIAGNOSTIC_H

#include <Cora/Core/SourceLocation.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
// #include <utility>

/** @brief Diagnostic construction, classification, and reporting. */
namespace cora::diag {

using SourceSpan =
    cora::core::SourceSpan;  ///< Source range used by every label.

/**
 * @brief Severity of a diagnostic.
 *
 * The ordering is intentional: values at or above `Warning` participate in
 * warning/error accounting.
 */
enum class Severity : std::uint8_t {
    Ignored,  ///< Suppressed diagnostic; never displayed.
    Remark,   ///< Informational remark below note level.
    Note,     ///< Contextual note attached to another diagnostic.
    Help,     ///< Suggested action for the user.
    Warning,  ///< Recoverable problem; participates in warning counts.
    Error,    ///< Compilation-blocking problem.
    Fatal,    ///< Unrecoverable problem; reporting may stop.
};

/**
 * @brief Returns true when `severity` blocks compilation.
 *
 * @param[in] severity Severity to classify.
 * @return True for `Error` and `Fatal`.
 */
[[nodiscard]] constexpr bool is_error_severity(Severity severity) noexcept {
    return severity == Severity::Error || severity == Severity::Fatal;
}

/**
 * @brief Returns true when `severity` is a warning.
 *
 * @param[in] severity Severity to classify.
 * @return True for `Warning`.
 */
[[nodiscard]] constexpr bool is_warning_severity(Severity severity) noexcept {
    return severity == Severity::Warning;
}

/**
 * @brief Returns the lowercase display name of a severity.
 *
 * @param[in] severity Severity to name.
 * @return Static name such as `"error"` or `"fatal error"`.
 */
[[nodiscard]] constexpr const char* severity_name(Severity severity) noexcept {
    switch (severity) {
        case Severity::Ignored:
            return "ignored";
        case Severity::Remark:
            return "remark";
        case Severity::Note:
            return "note";
        case Severity::Help:
            return "help";
        case Severity::Warning:
            return "warning";
        case Severity::Error:
            return "error";
        case Severity::Fatal:
            return "fatal error";
    }
    return "unknown";
}

/**
 * @brief How a source label is rendered.
 */
enum class LabelStyle {
    Primary,   ///< Rendered with ^^^
    Secondary  ///< Rendered with ---
};

/**
 * @brief Returns the lowercase display name of a label style.
 *
 * @param[in] style Style to name.
 * @return `"primary"` or `"secondary"`.
 */
[[nodiscard]] constexpr const char* label_style_name(
    LabelStyle style) noexcept {
    return style == LabelStyle::Primary ? "primary" : "secondary";
}

/**
 * @brief Whether a machine-applicable fix can be applied automatically.
 */
enum class Applicability {
    MachineApplicable,  ///< Safe to auto-apply (e.g. cora fix / IDE quick-fix)
    MaybeIncorrect,     ///< Likely right, requires human review
    HasPlaceholders     ///< Contains template placeholders like `<expr>`
};

/**
 * @brief Returns the lowercase display name of an applicability class.
 *
 * @param[in] applicability Applicability to name.
 * @return Static name such as `"machine-applicable"`.
 */
[[nodiscard]] constexpr const char* applicability_name(
    Applicability applicability) noexcept {
    switch (applicability) {
        case Applicability::MachineApplicable:
            return "machine-applicable";
        case Applicability::MaybeIncorrect:
            return "maybe-incorrect";
        case Applicability::HasPlaceholders:
            return "has-placeholders";
    }
    return "unknown";
}

/**
 * @brief One source label attached to a diagnostic.
 *
 * A diagnostic may carry any number of labels; at least one primary label is
 * conventional for errors. Labels are value types and own their message.
 */
struct Label {
    SourceSpan span{};                       ///< Highlighted source range.
    std::string message;                     ///< Optional label text.
    LabelStyle style = LabelStyle::Primary;  ///< Rendering style.

    /// @brief Creates an empty primary label at an invalid span.
    Label() = default;
    /**
     * @brief Creates a label.
     *
     * @param[in] source_span Highlighted range.
     * @param[in] label_message Optional label text.
     * @param[in] label_style Rendering style.
     */
    Label(SourceSpan source_span, std::string label_message = {},
          LabelStyle label_style = LabelStyle::Primary)
        : span(source_span),
          message(std::move(label_message)),
          style(label_style) {}
};

/**
 * @brief One machine-applicable source replacement.
 */
struct Suggestion {
    SourceSpan span{};        ///< Range to replace.
    std::string replacement;  ///< Replacement text.
    std::string message;      ///< Optional explanation.
    Applicability applicability =
        Applicability::MachineApplicable;  ///< Safety class.

    /// @brief Creates an empty machine-applicable suggestion.
    Suggestion() = default;
    /**
     * @brief Creates a suggestion.
     *
     * @param[in] source_span Range to replace.
     * @param[in] replacement_text Replacement text.
     * @param[in] suggestion_message Optional explanation.
     * @param[in] suggestion_applicability Safety class.
     */
    Suggestion(SourceSpan source_span, std::string replacement_text,
               std::string suggestion_message = {},
               Applicability suggestion_applicability =
                   Applicability::MachineApplicable)
        : span(source_span),
          replacement(std::move(replacement_text)),
          message(std::move(suggestion_message)),
          applicability(suggestion_applicability) {}
};

/**
 * @brief A fully materialized diagnostic.
 *
 * `Diagnostic` is a plain value type. It is intentionally independent of the
 * engine and of any output format so that emitters can be plugged in without
 * touching the compiler front-end. Copies are deep; `std::move` avoids copying
 * the label, hint, and suggestion vectors.
 */
class Diagnostic {
   public:
    /// @brief Creates an error diagnostic with an empty message.
    Diagnostic() = default;
    /**
     * @brief Creates a diagnostic with a severity and message.
     *
     * @param[in] severity Diagnostic severity.
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable diagnostic code.
     */
    Diagnostic(Severity severity, std::string_view message,
               std::string_view code = {});

    /**
     * @brief Creates an error diagnostic.
     *
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable diagnostic code.
     * @return Materialized error.
     */
    static Diagnostic error(std::string_view message,
                            std::string_view code = {});
    /**
     * @brief Creates a warning diagnostic.
     *
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable diagnostic code.
     * @return Materialized warning.
     */
    static Diagnostic warning(std::string_view message,
                              std::string_view code = {});
    /**
     * @brief Creates a remark diagnostic.
     *
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable diagnostic code.
     * @return Materialized remark.
     */
    static Diagnostic remark(std::string_view message,
                             std::string_view code = {});
    /**
     * @brief Creates a note diagnostic.
     *
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable diagnostic code.
     * @return Materialized note.
     */
    static Diagnostic note(std::string_view message,
                           std::string_view code = {});
    /**
     * @brief Creates a help diagnostic.
     *
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable diagnostic code.
     * @return Materialized help entry.
     */
    static Diagnostic help(std::string_view message,
                           std::string_view code = {});
    /**
     * @brief Creates a fatal diagnostic.
     *
     * @param[in] message Human-readable message.
     * @param[in] code Optional stable diagnostic code.
     * @return Materialized fatal diagnostic.
     */
    static Diagnostic fatal(std::string_view message,
                            std::string_view code = {});

    /// @brief Returns the diagnostic severity.
    [[nodiscard]] Severity severity() const noexcept { return severity_; }
    /// @brief Returns the stable code, or an empty string when unset.
    [[nodiscard]] const std::string& code() const noexcept { return code_; }
    /// @brief Returns the primary message.
    [[nodiscard]] const std::string& message() const noexcept {
        return message_;
    }
    /// @brief Returns every source label in insertion order.
    [[nodiscard]] const std::vector<Label>& labels() const noexcept {
        return labels_;
    }
    /// @brief Returns every hint/note string in insertion order.
    [[nodiscard]] const std::vector<std::string>& hints() const noexcept {
        return hints_;
    }
    /// @brief Alias for `hints()`; notes share the hint storage.
    [[nodiscard]] const std::vector<std::string>& notes() const noexcept {
        return hints_;
    }
    /// @brief Returns every suggested replacement in insertion order.
    [[nodiscard]] const std::vector<Suggestion>& suggestions() const noexcept {
        return suggestions_;
    }

    /// @brief Returns true when a stable code is present.
    [[nodiscard]] bool has_code() const noexcept { return !code_.empty(); }
    /// @brief Returns true when the severity is `Error` or `Fatal`.
    [[nodiscard]] bool is_error() const noexcept {
        return is_error_severity(severity_);
    }
    /// @brief Returns true when the severity is `Warning`.
    [[nodiscard]] bool is_warning() const noexcept {
        return is_warning_severity(severity_);
    }

    /// True when the engine/builder already applied -Werror policy to this
    /// diagnostic. Directly reported diagnostics start unresolved.
    [[nodiscard]] bool severity_resolved() const noexcept {
        return severity_resolved_;
    }
    /**
     * @brief Marks whether -Werror policy has already been applied.
     *
     * @param[in] resolved New resolution state.
     */
    void set_severity_resolved(bool resolved) noexcept {
        severity_resolved_ = resolved;
    }

    /// The first primary label, or the first label if no primary label exists.
    [[nodiscard]] SourceSpan primary_span() const noexcept;
    /// @brief Returns the diagnostic's fallback span.
    [[nodiscard]] SourceSpan span() const noexcept { return span_; }
    /// @brief Returns the revision used for cache invalidation.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    /**
     * @brief Sets the revision stamp.
     *
     * @param[in] revision New revision value.
     */
    void set_revision(std::uint64_t revision) noexcept { revision_ = revision; }
    /// @brief Returns a stable identity string combining code, severity, and
    ///        message for deduplication.
    [[nodiscard]] std::string identity() const;
    /**
     * @brief Sets the fallback span.
     *
     * @param[in] span New span.
     */
    void set_span(SourceSpan span) noexcept { span_ = span; }

    /**
     * @brief Replaces the severity.
     *
     * @param[in] severity New severity.
     */
    void set_severity(Severity severity) noexcept { severity_ = severity; }
    /**
     * @brief Replaces the stable code.
     *
     * @param[in] code New code; may be empty.
     */
    void set_code(std::string_view code);
    /**
     * @brief Replaces the primary message.
     *
     * @param[in] message New message.
     */
    void set_message(std::string_view message);

    /**
     * @brief Appends a fully constructed label.
     *
     * @param[in] label Label to append.
     */
    void add_label(Label label);
    /**
     * @brief Appends a label built from components.
     *
     * @param[in] span Highlighted range.
     * @param[in] message Optional label text.
     * @param[in] style Rendering style.
     */
    void add_label(SourceSpan span, std::string_view message = {},
                   LabelStyle style = LabelStyle::Primary);
    /**
     * @brief Appends a hint string.
     *
     * @param[in] hint Hint text.
     */
    void add_hint(std::string_view hint);
    /**
     * @brief Appends a note; notes and hints share storage.
     *
     * @param[in] note Note text.
     */
    void add_note(std::string_view note) { add_hint(note); }
    /**
     * @brief Appends a fully constructed suggestion.
     *
     * @param[in] suggestion Suggestion to append.
     */
    void add_suggestion(Suggestion suggestion);
    /**
     * @brief Appends a suggestion built from components.
     *
     * @param[in] span Range to replace.
     * @param[in] replacement Replacement text.
     * @param[in] message Optional explanation.
     * @param[in] applicability Safety class.
     */
    void add_suggestion(
        SourceSpan span, std::string_view replacement,
        std::string_view message = {},
        Applicability applicability = Applicability::MachineApplicable);

    /// @brief Removes all message text, labels, hints, and suggestions.
    void clear();

    /**
     * @brief Sets the code and returns this diagnostic for chaining.
     *
     * @param[in] code New code.
     * @return `*this`.
     */
    Diagnostic& with_code(std::string_view code) {
        set_code(code);
        return *this;
    }

    /**
     * @brief Sets the message and returns this diagnostic for chaining.
     *
     * @param[in] message New message.
     * @return `*this`.
     */
    Diagnostic& with_message(std::string_view message) {
        set_message(message);
        return *this;
    }

    /**
     * @brief Sets the fallback span and returns this diagnostic.
     *
     * @param[in] span New span.
     * @return `*this`.
     */
    Diagnostic& with_span(SourceSpan span) {
        set_span(span);
        return *this;
    }

    /**
     * @brief Adds a primary label and returns this diagnostic.
     *
     * @param[in] span Highlighted range.
     * @param[in] label_message Optional label text.
     * @return `*this`.
     */
    Diagnostic& with_primary(SourceSpan span,
                             std::string_view label_message = {}) {
        add_label(span, label_message, LabelStyle::Primary);
        return *this;
    }

    /**
     * @brief Adds a secondary label and returns this diagnostic.
     *
     * @param[in] span Highlighted range.
     * @param[in] label_message Optional label text.
     * @return `*this`.
     */
    Diagnostic& with_secondary(SourceSpan span,
                               std::string_view label_message = {}) {
        add_label(span, label_message, LabelStyle::Secondary);
        return *this;
    }

    /**
     * @brief Adds a label and returns this diagnostic.
     *
     * @param[in] span Highlighted range.
     * @param[in] label_message Optional label text.
     * @param[in] style Rendering style.
     * @return `*this`.
     */
    Diagnostic& with_label(SourceSpan span, std::string_view label_message = {},
                           LabelStyle style = LabelStyle::Primary) {
        add_label(span, label_message, style);
        return *this;
    }

    /**
     * @brief Appends a hint and returns this diagnostic.
     *
     * @param[in] hint Hint text.
     * @return `*this`.
     */
    Diagnostic& with_hint(std::string_view hint) {
        add_hint(hint);
        return *this;
    }

    /**
     * @brief Appends a note and returns this diagnostic.
     *
     * @param[in] note Note text.
     * @return `*this`.
     */
    Diagnostic& with_note(std::string_view note) {
        add_hint(note);
        return *this;
    }

    /**
     * @brief Appends a suggestion and returns this diagnostic.
     *
     * @param[in] span Range to replace.
     * @param[in] replacement Replacement text.
     * @param[in] message Optional explanation.
     * @param[in] applicability Safety class.
     * @return `*this`.
     */
    Diagnostic& with_suggestion(
        SourceSpan span, std::string_view replacement,
        std::string_view message = {},
        Applicability applicability = Applicability::MachineApplicable) {
        add_suggestion(span, replacement, message, applicability);
        return *this;
    }

   private:
    Severity severity_ = Severity::Error;  ///< Diagnostic severity.
    bool severity_resolved_ = false;  ///< True once -Werror policy was applied.
    std::uint64_t revision_ = 0;      ///< Revision stamp for caching/dedup.
    SourceSpan span_{};          ///< Fallback span when no label supplies one.
    std::string code_;           ///< Stable machine-readable code.
    std::string message_;        ///< Primary human-readable message.
    std::vector<Label> labels_;  ///< Source labels in insertion order.
    std::vector<std::string> hints_;  ///< Hints and notes in insertion order.
    std::vector<Suggestion>
        suggestions_;  ///< Suggested fixes in insertion order.
};

}  // namespace cora::diag

#endif  // CORA_DIAGNOSTIC_DIAGNOSTIC_H
