/**
 * @file DiagnosticEngine.h
 * @brief Defines the thread-safe diagnostic coordinator shared by compiler
 *        workers: policy queries, builder factories, buffering, and emitters.
 *
 * Diagnostics are buffered under a mutex and emitted only on `flush()` or
 * `finish()`, so parallel workers never contend on an output stream. Counters
 * are atomics; the limit notice is injected once when the error cap is hit.
 */
#ifndef CORA_DIAGNOSTIC_ENGINE_H
#define CORA_DIAGNOSTIC_ENGINE_H

#include <Cora/Core/Diagnostic.h>
#include <Cora/Core/DiagnosticBuilder.h>
#include <Cora/Core/DiagnosticConfig.h>

#include <atomic>
#include <cstddef>
#include <iosfwd>
#include <memory>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace cora::core {
class SourceManager;  ///< File and source-text lookup used by emitters.
}

/** @brief Diagnostic construction, classification, and reporting. */
namespace cora::diag {

class DiagnosticEmitter;  ///< Output backend attached to the engine.

/// Thread-safe coordinator shared by all compiler worker threads.
///
/// Diagnostics are buffered and emitted on `flush()`/`finish()` so that
/// parallel workers never contend on the output stream. Multiple emitters can
/// be attached; each diagnostic is forwarded to every emitter in order.
class DiagnosticEngine {
   public:
    /**
     * @brief Creates an engine with the supplied policy.
     *
     * @param[in] options Initial diagnostic options.
     */
    explicit DiagnosticEngine(DiagnosticOptions options = {});
    /// @brief Flushes remaining diagnostics and releases emitters.
    ~DiagnosticEngine() = default;

    DiagnosticEngine(const DiagnosticEngine&) =
        delete;  ///< Shared by workers; not copyable.
    DiagnosticEngine& operator=(const DiagnosticEngine&) =
        delete;  ///< Shared by workers; not copyable.

    /// @brief Returns the mutable configuration (policy plus options).
    [[nodiscard]] DiagnosticConfig& config() noexcept { return config_; }
    /// @brief Returns the configuration.
    [[nodiscard]] const DiagnosticConfig& config() const noexcept {
        return config_;
    }
    /// @brief Returns the immutable options subset.
    [[nodiscard]] const DiagnosticOptions& options() const noexcept {
        return config_.options();
    }
    /// @brief Returns the mutable options subset.
    [[nodiscard]] DiagnosticOptions& options() noexcept {
        return config_.options();
    }

    // ── Zero-boilerplate builder factories ──────────────────────────────
    /**
     * @brief Starts a generic error with no stable code or span.
     *
     * @param[in] message Human-readable message.
     * @return Builder bound to this engine, or an inactive builder when
     *         errors are disabled.
     */
    DiagnosticBuilder error(std::string_view message) {
        return make_generic(Severity::Error, message);
    }
    /**
     * @brief Starts a generic warning.
     *
     * @param[in] message Human-readable message.
     * @return Builder bound to this engine.
     */
    DiagnosticBuilder warning(std::string_view message) {
        return make_generic(Severity::Warning, message);
    }
    /**
     * @brief Starts a generic remark.
     *
     * @param[in] message Human-readable message.
     * @return Builder bound to this engine.
     */
    DiagnosticBuilder remark(std::string_view message) {
        return make_generic(Severity::Remark, message);
    }
    /**
     * @brief Starts a generic note.
     *
     * @param[in] message Human-readable message.
     * @return Builder bound to this engine.
     */
    DiagnosticBuilder note(std::string_view message) {
        return make_generic(Severity::Note, message);
    }
    /**
     * @brief Starts a generic help entry.
     *
     * @param[in] message Human-readable message.
     * @return Builder bound to this engine.
     */
    DiagnosticBuilder help(std::string_view message) {
        return make_generic(Severity::Help, message);
    }
    /**
     * @brief Starts a generic fatal diagnostic.
     *
     * @param[in] message Human-readable message.
     * @return Builder bound to this engine.
     */
    DiagnosticBuilder fatal(std::string_view message) {
        return make_generic(Severity::Fatal, message);
    }

    /**
     * @brief Builds a table diagnostic without placeholder arguments.
     *
     * @param[in] id Diagnostic to build.
     * @return Builder, or an inactive builder when the diagnostic is disabled.
     */
    DiagnosticBuilder diag(DiagID id);
    /**
     * @brief Builds a table diagnostic with a primary span.
     *
     * @param[in] id Diagnostic to build.
     * @param[in] span Attached source span.
     * @return Builder, or an inactive builder when the diagnostic is disabled.
     */
    DiagnosticBuilder diag(DiagID id, SourceSpan span);

    /**
     * @brief Formats and builds a table diagnostic.
     *
     * @tparam Args Placeholder argument types.
     * @param[in] id Diagnostic to build.
     * @param[in] span Attached source span.
     * @param[in] args Values substituted into the format string.
     * @return Builder, or an inactive builder when the diagnostic is disabled.
     */
    template <typename... Args>
    DiagnosticBuilder emit(DiagID id, SourceSpan span, Args&&... args) {
        return emit_impl(id, span, std::forward<Args>(args)...);
    }

    /**
     * @brief Formats and builds a table diagnostic without a source span.
     *
     * @tparam First First placeholder argument; must not be `SourceSpan`.
     * @tparam Rest Remaining placeholder arguments.
     * @param[in] id Diagnostic to build.
     * @param[in] first First substitution value.
     * @param[in] rest Remaining substitution values.
     * @return Builder, or an inactive builder when the diagnostic is disabled.
     */
    template <typename First, typename... Rest,
              std::enable_if_t<!std::is_same_v<std::decay_t<First>, SourceSpan>,
                               int> = 0>
    DiagnosticBuilder emit(DiagID id, First&& first, Rest&&... rest) {
        return emit_impl(id, SourceSpan{}, std::forward<First>(first),
                         std::forward<Rest>(rest)...);
    }

    /**
     * @brief Builds a table diagnostic with no formatting arguments.
     *
     * @param[in] id Diagnostic to build.
     * @return Builder, or an inactive builder when the diagnostic is disabled.
     */
    DiagnosticBuilder emit(DiagID id) { return diag(id); }

    // ── Policy queries ───────────────────────────────────────────────────
    /**
     * @brief Returns true when `id` would be reported.
     *
     * Applies the per-ID level, warning-group policy, and the global warning
     * switch without formatting the message.
     *
     * @param[in] id Diagnostic to test.
     * @return True when the diagnostic is enabled at any severity.
     */
    [[nodiscard]] bool is_enabled(DiagID id) const noexcept;
    /**
     * @brief Returns true when any diagnostic of `severity` can be reported.
     *
     * @param[in] severity Severity to test.
     * @return True when the severity passes the current policy.
     */
    [[nodiscard]] bool is_enabled(Severity severity) const noexcept;

    // ── Submission / output ──────────────────────────────────────────────
    /**
     * @brief Applies policy, updates counters, and buffers a diagnostic.
     *
     * @param[in] diagnostic Diagnostic to submit.
     */
    void report(Diagnostic diagnostic);

    /**
     * @brief Appends an emitter to the output fan-out.
     *
     * @param[in] emitter Emitter to attach; null is ignored.
     */
    void add_emitter(std::shared_ptr<DiagnosticEmitter> emitter);

    /**
     * @brief Constructs and attaches an emitter.
     *
     * @tparam Emitter Concrete emitter type.
     * @tparam Args Constructor argument types.
     * @param[in] args Arguments forwarded to the emitter constructor.
     * @return Shared pointer to the attached emitter.
     */
    template <typename Emitter, typename... Args>
    std::shared_ptr<Emitter> emplace_emitter(Args&&... args) {
        auto emitter = std::make_shared<Emitter>(std::forward<Args>(args)...);
        add_emitter(emitter);
        return emitter;
    }

    /**
     * @brief Attaches a built-in text/JSON/color emitter.
     *
     * @param[in] format Output format.
     * @param[in] source_manager Source lookup used for excerpts.
     * @param[in,out] out Destination stream; must outlive the engine.
     */
    void add_output(DiagnosticFormat format,
                    const cora::core::SourceManager& source_manager,
                    std::ostream& out);

    /// @brief Returns the number of attached emitters.
    [[nodiscard]] std::size_t emitter_count() const;
    /// @brief Detaches every emitter without flushing.
    void clear_emitters();

    /// Emit all buffered diagnostics. Emitters remain open for another batch.
    void flush();

    /// Flush and finalize all emitters. Idempotent.
    void finish();

    // ── Counters / summary ───────────────────────────────────────────────
    /// @brief Returns true when at least one error was accepted.
    [[nodiscard]] bool has_errors() const noexcept {
        return error_count_.load(std::memory_order_relaxed) > 0;
    }
    /// @brief Returns the number of accepted errors.
    [[nodiscard]] std::size_t error_count() const noexcept {
        return error_count_.load(std::memory_order_relaxed);
    }
    /// @brief Returns the number of accepted warnings.
    [[nodiscard]] std::size_t warning_count() const noexcept {
        return warning_count_.load(std::memory_order_relaxed);
    }
    /// @brief Returns the number of errors dropped by the error cap.
    [[nodiscard]] std::size_t suppressed_error_count() const noexcept {
        return suppressed_error_count_.load(std::memory_order_relaxed);
    }
    /// @brief Returns the number of diagnostics accepted for output.
    [[nodiscard]] std::size_t reported_count() const noexcept {
        return reported_count_.load(std::memory_order_relaxed);
    }
    /// @brief Returns the number of diagnostics filtered before output.
    [[nodiscard]] std::size_t skipped_count() const noexcept {
        return skipped_count_.load(std::memory_order_relaxed);
    }
    /// @brief Returns true once the error cap was reached.
    [[nodiscard]] bool limit_hit() const noexcept {
        return limit_hit_.load(std::memory_order_relaxed);
    }
    /// @brief Returns true after `finish()` completed.
    [[nodiscard]] bool finished() const noexcept {
        return finished_.load(std::memory_order_relaxed);
    }
    /// @brief Returns the number of diagnostics waiting to be flushed.
    [[nodiscard]] std::size_t buffered_count() const;
    /// @brief Returns the process exit code implied by the counters.
    [[nodiscard]] int exit_code() const noexcept {
        return has_errors() ? 1 : 0;
    }

   private:
    /**
     * @brief Creates a generic builder honoring severity policy.
     *
     * @param[in] severity Diagnostic severity.
     * @param[in] message Human-readable message.
     * @return Bound builder or an inactive builder.
     */
    DiagnosticBuilder make_generic(Severity severity, std::string_view message);
    /**
     * @brief Creates a bound builder for a table diagnostic.
     *
     * @param[in] id Diagnostic ID.
     * @param[in] span Attached span.
     * @param[in] message Already formatted message.
     * @return Bound builder or an inactive builder.
     */
    DiagnosticBuilder make_builder(DiagID id, SourceSpan span,
                                   std::string_view message);

    /**
     * @brief Formats only when enabled, then binds a builder.
     *
     * @tparam Args Placeholder argument types.
     * @param[in] id Diagnostic ID.
     * @param[in] span Attached span.
     * @param[in] args Placeholder arguments.
     * @return Bound builder or an inactive builder.
     */
    template <typename... Args>
    DiagnosticBuilder emit_impl(DiagID id, SourceSpan span, Args&&... args) {
        if (!is_enabled(id)) {
            return DiagnosticBuilder{};
        }
        return make_builder(id, span,
                            format_diag(id, std::forward<Args>(args)...));
    }

    /// @brief Builds the one-time "too many errors" notice.
    [[nodiscard]] Diagnostic make_limit_notice() const;
    /// @brief Copies the emitter list under the emitter mutex.
    [[nodiscard]] std::vector<std::shared_ptr<DiagnosticEmitter>>
    emitter_snapshot() const;
    /// @brief Flushes while `flush_mutex_` is held by the caller.
    void flush_locked();

    DiagnosticConfig config_;  ///< Policy, options, and per-ID overrides.

    mutable std::mutex buffer_mutex_;  ///< Guards `buffer_`.
    std::vector<Diagnostic> buffer_;   ///< Diagnostics awaiting the next flush.

    mutable std::mutex emitter_mutex_;  ///< Guards `emitters_`.
    std::vector<std::shared_ptr<DiagnosticEmitter>>
        emitters_;  ///< Output fan-out.

    std::mutex flush_mutex_;  ///< Serializes concurrent flush/finish calls.

    std::atomic<std::size_t> error_count_{0};    ///< Accepted errors.
    std::atomic<std::size_t> warning_count_{0};  ///< Accepted warnings.
    std::atomic<std::size_t> suppressed_error_count_{
        0};  ///< Errors dropped by the cap.
    std::atomic<std::size_t> reported_count_{
        0};  ///< Diagnostics queued for output.
    std::atomic<std::size_t> skipped_count_{
        0};  ///< Diagnostics filtered by policy.
    std::atomic<bool> limit_hit_{
        false};  ///< True once the error cap is reached.
    std::atomic<bool> limit_notice_added_{
        false};                          ///< True after the notice is queued.
    std::atomic<bool> finished_{false};  ///< True after `finish()`.
};

}  // namespace cora::diag

#endif  // CORA_DIAGNOSTIC_ENGINE_H
