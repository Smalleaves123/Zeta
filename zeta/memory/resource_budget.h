#ifndef ZETA_MEMORY_RESOURCE_BUDGET_H
#define ZETA_MEMORY_RESOURCE_BUDGET_H

/// @file   memory/resource_budget.h
/// @brief  Thread-safe request/tenant resource accounting.

#include "zeta/status/status.h"
#include "zeta/time/duration.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>

namespace zeta {

/// A shared budget for resources owned by a request, tenant, or service.
///
/// A budget is deliberately independent of any allocator. Components reserve
/// memory and queue slots before allocating or enqueueing and release them
/// when ownership ends. Sharing one instance applies a limit across all of the
/// components used by a request or tenant.
class ResourceBudget final {
public:
    struct Limits {
        std::size_t memory_bytes = std::numeric_limits<std::size_t>::max();
        std::size_t queue_items = std::numeric_limits<std::size_t>::max();
        Duration cpu_time = Duration::Infinite();
    };

    ResourceBudget() noexcept = default;

    explicit ResourceBudget(Limits limits) noexcept
        : limits_(limits) {}

    ResourceBudget(const ResourceBudget&) = delete;
    ResourceBudget& operator=(const ResourceBudget&) = delete;

    [[nodiscard]] Status TryReserveMemory(std::size_t bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (bytes > limits_.memory_bytes - memory_used_) {
            return ResourceExhaustedError("memory budget exceeded");
        }
        memory_used_ += bytes;
        return OkStatus();
    }

    void ReleaseMemory(std::size_t bytes) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        memory_used_ = bytes >= memory_used_ ? 0 : memory_used_ - bytes;
    }

    [[nodiscard]] Status TryReserveQueue(std::size_t items = 1) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (items > limits_.queue_items - queue_used_) {
            return ResourceExhaustedError("queue budget exceeded");
        }
        queue_used_ += items;
        return OkStatus();
    }

    void ReleaseQueue(std::size_t items = 1) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_used_ = items >= queue_used_ ? 0 : queue_used_ - items;
    }

    /// Records consumed CPU time and returns whether any CPU budget remains.
    /// Negative durations are ignored. Reaching a finite limit exhausts it.
    [[nodiscard]] bool RecordCpu(Duration elapsed) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (elapsed <= Duration()) return CpuAvailable();
        const auto current = cpu_used_.ToNanoseconds();
        const auto delta = elapsed.ToNanoseconds();
        const auto maximum = std::numeric_limits<int64_t>::max();
        const auto remaining = maximum - current;
        cpu_used_ = Duration::FromRaw(
            delta > remaining ? maximum : current + delta);
        return CpuAvailable();
    }

    [[nodiscard]] bool CpuExceeded() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return !CpuAvailable();
    }

    void ResetCpu() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        cpu_used_ = Duration();
    }

    [[nodiscard]] std::size_t MemoryUsed() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return memory_used_;
    }

    [[nodiscard]] std::size_t MemoryRemaining() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return limits_.memory_bytes - memory_used_;
    }

    [[nodiscard]] std::size_t QueueUsed() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_used_;
    }

    [[nodiscard]] std::size_t QueueRemaining() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return limits_.queue_items - queue_used_;
    }

    [[nodiscard]] Duration CpuUsed() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return cpu_used_;
    }

    [[nodiscard]] Duration CpuRemaining() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (limits_.cpu_time == Duration::Infinite()) return Duration::Infinite();
        if (cpu_used_ >= limits_.cpu_time) return Duration();
        return limits_.cpu_time - cpu_used_;
    }

    [[nodiscard]] Limits limits() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return limits_;
    }

private:
    // Called only with mutex_ held. Infinite budgets remain available even
    // when the accumulated counter saturates.
    [[nodiscard]] bool CpuAvailable() const noexcept {
        return limits_.cpu_time == Duration::Infinite() ||
               cpu_used_ < limits_.cpu_time;
    }

    mutable std::mutex mutex_;
    Limits limits_;
    std::size_t memory_used_ = 0;
    std::size_t queue_used_ = 0;
    Duration cpu_used_;
};

} // namespace zeta

#endif // ZETA_MEMORY_RESOURCE_BUDGET_H
