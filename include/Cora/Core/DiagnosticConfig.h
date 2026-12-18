/**
 * @file DiagnosticConfig.h
 * @brief Defines diagnostic output options and the thread-safe warning/error
 *        policy used on the diagnostic hot path.
 *
 * Display options are plain values read while compilation runs. Warning state
 * and counters live in atomics because worker threads query the effective
 * severity concurrently. Flag parsing mutates the atomics before work starts.
 */
#ifndef CORA_DIAGNOSTIC_CONFIG_H
#define CORA_DIAGNOSTIC_CONFIG_H

#include <Cora/Core/DiagnosticCodes.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

/** @brief Diagnostic construction, classification, and reporting. */
namespace cora::diag {

/// Output format selected by `-fdiagnostics-format=...`.
enum class DiagnosticFormat : std::uint8_t {
    Terminal,  ///< Human-readable clang-like text with source snippets.
    Json,      ///< Machine-readable JSON array.
    Lsp,       ///< LSP `publishDiagnostics` notifications.
};

/// User-facing diagnostic options. Display options are read-only while
/// compilation is running; warning/error controls live in `DiagnosticConfig`
/// and use atomics so they may be queried from worker threads.
struct DiagnosticOptions {
    std::size_t error_limit = 20;     ///< 0 means unlimited.
    bool warnings_as_errors = false;  ///< -Werror
    bool suppress_warnings = false;   ///< -w
    bool sort_on_flush = true;        ///< Deterministic output order.
    bool show_carets = true;          ///< Render `^^^` under primary labels.
    bool show_column = true;          ///< Include column numbers in locations.
    bool show_source_ranges =
        false;                 ///< Render full source ranges, not just starts.
    bool show_fixits = true;   ///< Render replacement suggestions.
    bool show_summary = true;  ///< Print final error/warning counts.
    bool show_option = true;   ///< Include the triggering `-W` option.
    bool color = true;         ///< Enable ANSI colors in terminal output.
    bool verify_mode =
        false;         ///< Reserved for diagnostic verification harnesses.
    bool fix = false;  ///< -fix / -fixit; suggestions are kept for the driver.
    bool absolute_paths = false;  ///< Print absolute source paths.
    DiagnosticFormat format =
        DiagnosticFormat::Terminal;  ///< Selected output format.
};

/// Thread-safe warning/error configuration.
///
/// The hot path (`effective_level`) performs only a few relaxed atomic loads.
/// The cold path (flag parsing) mutates the atomics before compilation starts.
class DiagnosticConfig {
   public:
    /**
     * @brief Creates a configuration from user options.
     *
     * Per-diagnostic overrides start unset; `-Werror` overrides start at
     * "inherit global".
     *
     * @param[in] options Initial display and policy options.
     */
    explicit DiagnosticConfig(DiagnosticOptions options = {})
        : options_(options),
          wall_(false),
          wextra_(false),
          pedantic_(false),
          all_werror_(options.warnings_as_errors),
          suppress_warnings_(options.suppress_warnings),
          error_limit_(options.error_limit) {
        for (auto& state : level_override_) {
            state.store(0, std::memory_order_relaxed);
        }
        for (auto& state : werror_override_) {
            state.store(-1, std::memory_order_relaxed);
        }
    }

    DiagnosticConfig(const DiagnosticConfig&) =
        delete;  ///< Owns atomics; not copyable.
    DiagnosticConfig& operator=(const DiagnosticConfig&) =
        delete;  ///< Owns atomics; not copyable.
    DiagnosticConfig(DiagnosticConfig&&) =
        delete;  ///< Owns atomics; not movable.
    DiagnosticConfig& operator=(DiagnosticConfig&&) =
        delete;  ///< Owns atomics; not movable.

    /// @brief Returns the immutable display options.
    [[nodiscard]] const DiagnosticOptions& options() const noexcept {
        return options_;
    }
    /// @brief Returns the mutable display options.
    [[nodiscard]] DiagnosticOptions& options() noexcept { return options_; }

    /**
     * @brief Resolves the severity a table diagnostic would be reported at.
     *
     * Explicit per-ID overrides win over the table default; warning groups and
     * `-Werror` are applied afterward. The query is lock-free.
     *
     * @param[in] id Diagnostic to resolve.
     * @return Effective severity, or `Ignored` for invalid/suppressed IDs.
     */
    [[nodiscard]] Severity effective_level(DiagID id) const noexcept {
        const auto index = static_cast<std::size_t>(id);
        if (!is_valid_diag_id(id)) {
            return Severity::Ignored;
        }

        const std::uint8_t override_state =
            level_override_[index].load(std::memory_order_relaxed);
        if (override_state != 0) {
            const Severity override_level =
                static_cast<Severity>(override_state - 1);
            if (override_level == Severity::Ignored) {
                return Severity::Ignored;
            }
            return apply_warning_policy(index, override_level);
        }

        Severity severity = Severity::Ignored;
        switch (DiagTable[index].default_level) {
            case DiagDefault::Error:
                severity = Severity::Error;
                break;
            case DiagDefault::Warning:
                severity = Severity::Warning;
                break;
            case DiagDefault::WarningAll:
                severity = wall_.load(std::memory_order_relaxed)
                               ? Severity::Warning
                               : Severity::Ignored;
                break;
            case DiagDefault::WarningExtra:
                severity = wextra_.load(std::memory_order_relaxed)
                               ? Severity::Warning
                               : Severity::Ignored;
                break;
            case DiagDefault::Pedantic:
                severity = pedantic_.load(std::memory_order_relaxed)
                               ? Severity::Warning
                               : Severity::Ignored;
                break;
            case DiagDefault::Off:
                severity = Severity::Ignored;
                break;
        }

        return apply_warning_policy(index, severity);
    }

    /**
     * @brief Applies global `-w` and `-Werror` to a severity.
     *
     * @param[in] base Severity requested by the caller.
     * @return Possibly downgraded or upgraded severity.
     */
    [[nodiscard]] Severity effective_level(Severity base) const noexcept {
        if (base == Severity::Warning) {
            if (suppress_warnings_.load(std::memory_order_relaxed)) {
                return Severity::Ignored;
            }
            if (all_werror_.load(std::memory_order_relaxed)) {
                return Severity::Error;
            }
        }
        return base;
    }

    /**
     * @brief Returns true when `id` would be reported.
     *
     * @param[in] id Diagnostic to test.
     * @return True when the effective severity is not `Ignored`.
     */
    [[nodiscard]] bool is_enabled(DiagID id) const noexcept {
        return effective_level(id) != Severity::Ignored;
    }

    /**
     * @brief Sets an explicit severity override for one diagnostic.
     *
     * @param[in] id Diagnostic to override.
     * @param[in] level Severity to force.
     */
    void set_level(DiagID id, Severity level) noexcept {
        if (is_valid_diag_id(id)) {
            level_override_[static_cast<std::size_t>(id)].store(
                static_cast<std::uint8_t>(level) + 1,
                std::memory_order_relaxed);
        }
    }

    /**
     * @brief Removes the explicit severity override for one diagnostic.
     *
     * @param[in] id Diagnostic to reset.
     */
    void reset_level(DiagID id) noexcept {
        if (is_valid_diag_id(id)) {
            level_override_[static_cast<std::size_t>(id)].store(
                0, std::memory_order_relaxed);
        }
    }

    /**
     * @brief Enables a warning diagnostic at warning level.
     *
     * Errors are left unchanged: `-Wname` cannot demote a hard error.
     *
     * @param[in] id Warning to enable.
     */
    void enable_warning(DiagID id) noexcept {
        if (is_valid_diag_id(id) &&
            DiagTable[static_cast<std::size_t>(id)].default_level !=
                DiagDefault::Error) {
            set_level(id, Severity::Warning);
        }
    }

    /**
     * @brief Disables a diagnostic.
     *
     * @param[in] id Diagnostic to suppress.
     */
    void disable_warning(DiagID id) noexcept {
        set_level(id, Severity::Ignored);
    }

    /**
     * @brief Sets or clears the per-diagnostic `-Werror` override.
     *
     * @param[in] id Diagnostic to configure.
     * @param[in] enabled True to force an error, false to force a warning.
     */
    void set_werror(DiagID id, bool enabled) noexcept {
        if (is_valid_diag_id(id)) {
            werror_override_[static_cast<std::size_t>(id)].store(
                enabled ? 1 : 0, std::memory_order_relaxed);
        }
    }

    /**
     * @brief Clears the per-diagnostic `-Werror` override.
     *
     * @param[in] id Diagnostic to reset to the global policy.
     */
    void reset_werror(DiagID id) noexcept {
        if (is_valid_diag_id(id)) {
            werror_override_[static_cast<std::size_t>(id)].store(
                -1, std::memory_order_relaxed);
        }
    }

    /**
     * @brief Sets the global `-Werror` policy.
     *
     * @param[in] enabled True to promote warnings to errors.
     */
    void set_all_werror(bool enabled) noexcept {
        all_werror_.store(enabled, std::memory_order_relaxed);
        options_.warnings_as_errors = enabled;
    }

    /// @brief Returns the global `-Werror` policy.
    [[nodiscard]] bool all_werror() const noexcept {
        return all_werror_.load(std::memory_order_relaxed);
    }

    /// @brief Alias for `all_werror()`.
    [[nodiscard]] bool warnings_as_errors() const noexcept {
        return all_werror();
    }
    /// @brief Alias for `set_all_werror()`.
    void set_warnings_as_errors(bool enabled) noexcept {
        set_all_werror(enabled);
    }

    /**
     * @brief Sets whether `-Wall` warnings are enabled.
     *
     * @param[in] enabled New state.
     */
    void set_wall(bool enabled) noexcept {
        wall_.store(enabled, std::memory_order_relaxed);
    }
    /// @brief Returns whether `-Wall` is active.
    [[nodiscard]] bool wall() const noexcept {
        return wall_.load(std::memory_order_relaxed);
    }

    /**
     * @brief Sets whether `-Wextra` warnings are enabled.
     *
     * @param[in] enabled New state.
     */
    void set_wextra(bool enabled) noexcept {
        wextra_.store(enabled, std::memory_order_relaxed);
    }
    /// @brief Returns whether `-Wextra` is active.
    [[nodiscard]] bool wextra() const noexcept {
        return wextra_.load(std::memory_order_relaxed);
    }

    /**
     * @brief Sets whether `-Wpedantic` warnings are enabled.
     *
     * @param[in] enabled New state.
     */
    void set_pedantic(bool enabled) noexcept {
        pedantic_.store(enabled, std::memory_order_relaxed);
    }
    /// @brief Returns whether `-Wpedantic` is active.
    [[nodiscard]] bool pedantic() const noexcept {
        return pedantic_.load(std::memory_order_relaxed);
    }

    /**
     * @brief Sets the global warning suppressor (`-w`).
     *
     * @param[in] enabled True to drop every warning.
     */
    void set_suppress_warnings(bool enabled) noexcept {
        suppress_warnings_.store(enabled, std::memory_order_relaxed);
        options_.suppress_warnings = enabled;
    }
    /// @brief Returns whether warnings are globally suppressed.
    [[nodiscard]] bool suppress_warnings() const noexcept {
        return suppress_warnings_.load(std::memory_order_relaxed);
    }

    /**
     * @brief Sets the maximum number of reported errors.
     *
     * @param[in] limit Error cap; zero means unlimited.
     */
    void set_error_limit(std::size_t limit) noexcept {
        error_limit_.store(limit, std::memory_order_relaxed);
        options_.error_limit = limit;
    }
    /// @brief Returns the maximum number of reported errors.
    [[nodiscard]] std::size_t error_limit() const noexcept {
        return error_limit_.load(std::memory_order_relaxed);
    }

   private:
    /**
     * @brief Applies `-w` and `-Werror` to a resolved warning severity.
     *
     * @param[in] index Diagnostic table index.
     * @param[in] severity Severity before warning policy.
     * @return Final effective severity.
     */
    [[nodiscard]] Severity apply_warning_policy(
        std::size_t index, Severity severity) const noexcept {
        if (severity != Severity::Warning) {
            return severity;
        }
        if (suppress_warnings_.load(std::memory_order_relaxed)) {
            return Severity::Ignored;
        }

        const std::int8_t override_state =
            werror_override_[index].load(std::memory_order_relaxed);
        if (override_state == 1) {
            return Severity::Error;
        }
        if (override_state == 0) {
            return Severity::Warning;
        }
        return all_werror_.load(std::memory_order_relaxed) ? Severity::Error
                                                           : Severity::Warning;
    }

    DiagnosticOptions options_;  ///< Display and policy options.

    std::array<std::atomic<std::uint8_t>, NumDiags>
        level_override_{};  ///< 0 = unset, else Severity + 1.
    std::array<std::atomic<std::int8_t>, NumDiags>
        werror_override_{};  ///< -1 = inherit, 0 = warning, 1 = error.

    std::atomic<bool> wall_;               ///< -Wall state.
    std::atomic<bool> wextra_;             ///< -Wextra state.
    std::atomic<bool> pedantic_;           ///< -Wpedantic state.
    std::atomic<bool> all_werror_;         ///< Global -Werror state.
    std::atomic<bool> suppress_warnings_;  ///< Global -w state.
    std::atomic<std::size_t>
        error_limit_;  ///< Error cap; zero means unlimited.
};

}  // namespace cora::diag

#endif  // CORA_DIAGNOSTIC_CONFIG_H
