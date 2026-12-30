#ifndef ZETA_APPS_TENANT_TASKS_TASK_SERVICE_H
#define ZETA_APPS_TENANT_TASKS_TASK_SERVICE_H

#include "zeta/memory/byte_buffer.h"
#include "zeta/service/circuit_breaker.h"
#include "zeta/service/request_context.h"
#include "zeta/status/statusor.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeta::apps::tenant_tasks {

struct TextSummary {
    std::size_t bytes = 0;
    std::size_t lines = 0;
    std::size_t words = 0;
};

// Counts byte-oriented words separated by ASCII whitespace. Empty input has
// zero lines; a trailing newline does not add another empty line.
[[nodiscard]] StatusOr<TextSummary> AnalyzeText(const RequestContext& context,
                                                ByteBufferView input);

enum class TaskState { kQueued, kRunning, kSucceeded, kFailed, kCancelled };
[[nodiscard]] const char* TaskStateName(TaskState state) noexcept;

struct TenantConfig {
    std::string id;
    // Memory covers allocated input-buffer capacity. Queue slots cover waiting
    // tasks; running tasks have a separate concurrency limit.
    ResourceBudget::Limits resources{4 * 1024 * 1024, 32, Duration::Infinite()};
    std::size_t max_running = 1;
    std::size_t max_retained = 128;
    std::size_t max_payload_bytes = 1024 * 1024;
    Duration task_timeout = Duration::Seconds(5);
    Duration task_cpu_time = Duration::Milliseconds(100);
    std::size_t max_retries = 2;
    Duration retry_delay = Duration::Milliseconds(1);
    CircuitBreaker::Options circuit;
};

struct TaskSnapshot {
    std::string id;
    TaskState state = TaskState::kQueued;
    Status status;
    std::optional<TextSummary> result;
    std::size_t attempts = 0;
    Duration cpu_used;
};

struct TenantSnapshot {
    std::size_t queued = 0;
    std::size_t running = 0;
    std::size_t retained = 0;
    std::size_t input_memory_bytes = 0;
    std::size_t submitted = 0;
    std::size_t rejected = 0;
    std::size_t succeeded = 0;
    std::size_t failed = 0;
    std::size_t cancelled = 0;
    Duration cpu_used;
    CircuitBreaker::State circuit = CircuitBreaker::State::kClosed;
};

enum class ShutdownMode { kDrain, kCancel };

// An in-memory text-processing application. Tenant configuration is fixed at
// startup. All operations are tenant-scoped and thread-safe. The processor is
// shared by workers: it must be thread-safe, cooperative, and safe to retry.
// Neither the processor nor its cancellation callbacks may call WaitIdle or
// Shutdown on their own service.
class TaskService final {
public:
    using Processor = std::function<StatusOr<TextSummary>(const RequestContext&, ByteBufferView)>;

    explicit TaskService(std::vector<TenantConfig> tenants, std::size_t workers = 2,
                         Processor processor = AnalyzeText);
    ~TaskService();

    TaskService(const TaskService&) = delete;
    TaskService& operator=(const TaskService&) = delete;

    // IDs are unique within a tenant until Forget. Admission reserves a queue
    // slot and copies input into budgeted storage before reporting success.
    [[nodiscard]] Status Submit(std::string_view tenant, std::string id, std::string_view input,
                                RequestContext context = {});
    [[nodiscard]] StatusOr<TaskSnapshot> Get(std::string_view tenant, std::string_view id) const;
    [[nodiscard]] Status Cancel(std::string_view tenant, std::string_view id);
    [[nodiscard]] Status Forget(std::string_view tenant, std::string_view id);
    [[nodiscard]] StatusOr<TenantSnapshot> Inspect(std::string_view tenant) const;
    [[nodiscard]] bool WaitIdle(std::chrono::milliseconds timeout) const;

    // Rejects new work and joins workers. Drain completes accepted tasks;
    // Cancel also removes pending tasks and signals active processors. Repeated
    // calls are safe, and a concurrent Cancel interrupts a pending Drain.
    // Destruction drains. No hard preemption is performed.
    void Shutdown(ShutdownMode mode = ShutdownMode::kDrain);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace zeta::apps::tenant_tasks

#endif  // ZETA_APPS_TENANT_TASKS_TASK_SERVICE_H
