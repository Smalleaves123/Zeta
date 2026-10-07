#ifndef ZETA_MEMORY_INTERNAL_CPU_BUDGET_SCOPE_H
#define ZETA_MEMORY_INTERNAL_CPU_BUDGET_SCOPE_H

/// @file   memory/internal/cpu_budget_scope.h
/// @brief  Shared CPU accounting for synchronous request and task boundaries.

#include "zeta/memory/resource_budget.h"
#include "zeta/time/thread_cpu_clock.h"

#include <optional>

namespace zeta::memory_internal {

/// Charges synchronous work on this thread. A nested scope with the same
/// budget checkpoints its ancestor, then resumes it after the nested work.
/// Thus each CPU interval is recorded once, including exception unwinding.
class CpuBudgetScope final {
public:
    explicit CpuBudgetScope(ResourceBudget* budget) noexcept : budget_(budget) {
        if (budget_ == nullptr) return;
        start_ = ThreadCpuClock::Now();
        previous_ = active_;
        for (auto* scope = previous_; scope != nullptr; scope = scope->previous_) {
            if (scope->budget_ == budget_) {
                ancestor_ = scope;
                ancestor_->RecordUntil(start_);
                break;
            }
        }
        active_ = this;
    }

    CpuBudgetScope(const CpuBudgetScope&) = delete;
    CpuBudgetScope& operator=(const CpuBudgetScope&) = delete;

    ~CpuBudgetScope() { (void)Finish(); }

    [[nodiscard]] bool available() const noexcept {
        return budget_ == nullptr || start_.has_value();
    }

    /// Flush an active operation before a nested call can wait for admission.
    [[nodiscard]] static bool Checkpoint(ResourceBudget* budget) noexcept {
        if (budget == nullptr) return true;
        for (auto* scope = active_; scope != nullptr; scope = scope->previous_) {
            if (scope->budget_ == budget) {
                const auto now = ThreadCpuClock::Now();
                scope->RecordUntil(now);
                scope->start_ = now;
                return !scope->clock_failed_;
            }
        }
        return true;
    }

    // nullopt reports a failed clock read; the operation must not silently
    // consume an unmeasured finite CPU budget.
    [[nodiscard]] std::optional<bool> Finish() noexcept {
        if (finished_ || budget_ == nullptr) return result_;
        finished_ = true;
        const auto end = ThreadCpuClock::Now();
        RecordUntil(end);
        active_ = previous_;
        if (ancestor_ != nullptr) ancestor_->start_ = end;
        result_ = clock_failed_ ? std::nullopt
                              : std::optional<bool>(!budget_->CpuExceeded());
        return result_;
    }

private:
    void RecordUntil(const std::optional<Duration>& end) noexcept {
        if (!start_.has_value() || !end.has_value() || *end < *start_) {
            clock_failed_ = true;
            return;
        }
        (void)budget_->RecordCpu(*end - *start_);
    }

    inline static thread_local CpuBudgetScope* active_ = nullptr;
    ResourceBudget* budget_;
    CpuBudgetScope* previous_ = nullptr;
    CpuBudgetScope* ancestor_ = nullptr;
    std::optional<Duration> start_;
    std::optional<bool> result_ = true;
    bool clock_failed_ = false;
    bool finished_ = false;
};

} // namespace zeta::memory_internal

#endif // ZETA_MEMORY_INTERNAL_CPU_BUDGET_SCOPE_H
