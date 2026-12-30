#include "apps/tenant_tasks/task_service.h"

#include "zeta/service/context_executor.h"
#include "zeta/service/request_call.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

namespace zeta::apps::tenant_tasks {
namespace {

bool ValidId(std::string_view id) {
    if (id.empty() || id.size() > RequestContext::kMaxRequestIdLength)
        return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
               ch == '-' || ch == '_' || ch == '.';
    });
}

bool Terminal(TaskState state) {
    return state != TaskState::kQueued && state != TaskState::kRunning;
}

bool BackendFailure(const Status& status) {
    return status.code() == StatusCode::kUnavailable || status.code() == StatusCode::kInternal;
}

RetryPolicy NoRetries() {
    return RetryPolicy(ExponentialBackoff(Duration(), Duration()), 0);
}

struct QueueReservation {
    ResourceBudget* budget;
    ~QueueReservation() {
        if (budget != nullptr)
            budget->ReleaseQueue();
    }
};

}  // namespace

StatusOr<TextSummary> AnalyzeText(const RequestContext& context, ByteBufferView input) {
    TextSummary summary;
    summary.bytes = input.Size();
    bool in_word = false;
    const auto text = input.AsStringView();
    // Bound each synchronous CPU-accounting interval as well as checking the
    // request during scanning. Nested calls checkpoint the surrounding budget.
    for (std::size_t offset = 0; offset < text.size();) {
        RequestCall chunk(context, NoRetries());
        const Status status = chunk.Run([&](const RequestContext&) -> Status {
            const auto length = std::min<std::size_t>(4096, text.size() - offset);
            for (char ch : text.substr(offset, length)) {
                const bool space =
                    ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
                if (!space && !in_word)
                    ++summary.words;
                in_word = !space;
                if (ch == '\n')
                    ++summary.lines;
            }
            offset += length;
            return OkStatus();
        });
        if (!status.ok())
            return status;
    }
    const Status status = context.Check();
    if (!status.ok())
        return status;
    if (!text.empty() && text.back() != '\n')
        ++summary.lines;
    return summary;
}

const char* TaskStateName(TaskState state) noexcept {
    switch (state) {
        case TaskState::kQueued:
            return "queued";
        case TaskState::kRunning:
            return "running";
        case TaskState::kSucceeded:
            return "succeeded";
        case TaskState::kFailed:
            return "failed";
        case TaskState::kCancelled:
            return "cancelled";
    }
    return "unknown";
}

struct TaskService::Impl {
    struct Job {
        Job(std::string job_id, RequestContext request, const TenantConfig& config,
            ResourceBudget& tenant_budget)
            : id(std::move(job_id))
            , parent_link(cancellation.Link(request.cancellation()))
            , budget(ResourceBudget::Limits{config.max_payload_bytes, 0, config.task_cpu_time})
            , context(request.ChildWithTimeout(config.task_timeout)
                          .WithCancellation(cancellation.GetToken())
                          .WithBudget(&budget))
            , input(&tenant_budget) {}

        std::string id;
        CancellationSource cancellation;
        CancellationRegistration parent_link;
        ResourceBudget budget;
        RequestContext context;
        ByteBuffer input;
        TaskState state = TaskState::kQueued;
        Status status;
        std::optional<TextSummary> result;
        std::size_t attempts = 0;
        bool cancel_requested = false;
        // The worker keeps admission until the final task status is published.
        std::optional<CircuitBreaker::Permit> circuit_permit;
    };

    struct Tenant {
        explicit Tenant(TenantConfig value)
            : config(std::move(value))
            , budget(config.resources)
            , breaker(config.circuit) {}

        TenantConfig config;
        // These owners outlive all jobs and their input buffers.
        ResourceBudget budget;
        CircuitBreaker breaker;
        std::map<std::string, std::shared_ptr<Job>, std::less<>> jobs;
        std::deque<std::shared_ptr<Job>> queue;
        std::size_t running = 0;
        std::size_t submitted = 0;
        std::size_t rejected = 0;
        std::size_t succeeded = 0;
        std::size_t failed = 0;
        std::size_t cancelled = 0;
    };

    Impl(std::vector<TenantConfig> configs, std::size_t count, Processor process)
        : processor(std::move(process)) {
        if (count == 0 || configs.empty() || !processor) {
            throw std::invalid_argument("workers, tenants and processor are required");
        }
        for (auto& config : configs) {
            if (!ValidId(config.id) || config.max_running == 0 || config.max_retained == 0 ||
                config.max_payload_bytes == 0 || config.task_timeout <= Duration() ||
                config.task_cpu_time < Duration() || config.resources.cpu_time < Duration() ||
                config.retry_delay < Duration()) {
                throw std::invalid_argument("invalid tenant configuration");
            }
            if (FindTenant(config.id) != nullptr) {
                throw std::invalid_argument("duplicate tenant id");
            }
            tenants.push_back(std::make_unique<Tenant>(std::move(config)));
        }
        workers.reserve(count);
        try {
            for (std::size_t i = 0; i < count; ++i) {
                workers.emplace_back([this] { WorkerLoop(); });
            }
        } catch (...) {
            Shutdown(ShutdownMode::kCancel);
            throw;
        }
    }

    Tenant* FindTenant(std::string_view id) const {
        for (const auto& tenant : tenants) {
            if (tenant->config.id == id)
                return tenant.get();
        }
        return nullptr;
    }

    bool Idle() const {
        return std::all_of(tenants.begin(), tenants.end(), [](const auto& tenant) {
            return tenant->queue.empty() && tenant->running == 0;
        });
    }

    bool HasPending() const {
        return std::any_of(tenants.begin(), tenants.end(),
                           [](const auto& tenant) { return !tenant->queue.empty(); });
    }

    bool Runnable() const {
        return std::any_of(tenants.begin(), tenants.end(), [](const auto& tenant) {
            return !tenant->queue.empty() && tenant->running < tenant->config.max_running;
        });
    }

    Status Submit(std::string_view tenant_id, std::string id, std::string_view input,
                  RequestContext context) {
        std::lock_guard<std::mutex> lock(mutex);
        Tenant* tenant = FindTenant(tenant_id);
        if (tenant == nullptr)
            return NotFoundError("tenant not found");
        const auto reject = [&](Status status) {
            ++tenant->rejected;
            return status;
        };
        if (stopping)
            return reject(UnavailableError("service is stopping"));
        if (!ValidId(id))
            return reject(InvalidArgumentError("invalid task id"));
        // A caller's borrowed budget must not escape into this asynchronous
        // service. Tasks own their CPU budget; the tenant owns input storage.
        context = context.WithBudget(nullptr);
        const Status active = context.Check();
        if (!active.ok())
            return reject(active);
        if (tenant->budget.CpuExceeded()) {
            return reject(ResourceExhaustedError("tenant CPU budget exhausted"));
        }
        if (tenant->jobs.contains(id))
            return reject(AlreadyExistsError("task id exists"));
        if (input.size() > tenant->config.max_payload_bytes) {
            return reject(ResourceExhaustedError("task input too large"));
        }
        if (tenant->jobs.size() >= tenant->config.max_retained) {
            return reject(ResourceExhaustedError("retained task limit reached; forget a task"));
        }
        const Status slot = tenant->budget.TryReserveQueue();
        if (!slot.ok())
            return reject(slot);
        QueueReservation reservation{&tenant->budget};
        try {
            auto job = std::make_shared<Job>(std::move(id), std::move(context), tenant->config,
                                             tenant->budget);
            const Status request_id = job->context.SetRequestId(job->id);
            const Status metadata = job->context.SetMetadata("tenant", tenant->config.id);
            const Status stored = request_id.ok() && metadata.ok()
                                      ? job->input.TryAppend(input)
                                      : (!request_id.ok() ? request_id : metadata);
            if (!stored.ok()) {
                return reject(stored);
            }
            tenant->jobs.emplace(job->id, job);
            try {
                tenant->queue.push_back(job);
            } catch (...) {
                tenant->jobs.erase(job->id);
                throw;
            }
        } catch (const std::bad_alloc&) {
            return reject(ResourceExhaustedError("task allocation failed"));
        }
        reservation.budget = nullptr;  // The pending queue now owns the slot.
        ++tenant->submitted;
        changed.notify_all();
        return OkStatus();
    }

    StatusOr<TextSummary> Process(Tenant& tenant, Job& job) {
        try {
            const Status active = job.context.Check();
            if (!active.ok())
                return active;
            if (tenant.budget.CpuExceeded()) {
                return ResourceExhaustedError("tenant CPU budget exhausted");
            }
            auto permit = tenant.breaker.Acquire(job.context);
            if (!permit.ok())
                return permit.status();
            job.circuit_permit.emplace(std::move(permit).value());

            // Different nested budgets charge the same CPU interval to both
            // the task and tenant. Retry sleeps consume no thread CPU time.
            RequestCall tenant_call(job.context.WithBudget(&tenant.budget), NoRetries());
            return tenant_call.Run([&](const RequestContext&) -> StatusOr<TextSummary> {
                RequestCall call(job.context,
                                 RetryPolicy(ExponentialBackoff(tenant.config.retry_delay,
                                                                tenant.config.retry_delay),
                                             tenant.config.max_retries),
                                 nullptr, nullptr, [](const Status& status) {
                                     return status.code() == StatusCode::kUnavailable;
                                 });
                return call.Run([&](const RequestContext& context) -> StatusOr<TextSummary> {
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        ++job.attempts;
                    }
                    RequestContextScope scope(context);
                    auto result = processor(context, job.input.ReadableView());
                    const Status current = context.Check();
                    if (!current.ok())
                        return current;
                    return result;
                });
            });
        } catch (const std::bad_alloc&) {
            return ResourceExhaustedError("processor allocation failed");
        } catch (...) {
            return InternalError("processor threw an exception");
        }
    }

    // Called with mutex held, once for each accepted task. Resource release
    // precedes terminal state publication and WaitIdle notification.
    void Complete(Tenant& tenant, Job& job, StatusOr<TextSummary> output) {
        if (job.cancel_requested || job.context.IsCancelled()) {
            output = CancelledError("task cancelled");
        } else {
            // The worker may have waited for the state mutex after processing.
            // Enforce the deadline again at result publication.
            const Status current = job.context.Check();
            if (!current.ok())
                output = current;
        }
        if (job.circuit_permit.has_value()) {
            if (output.ok())
                job.circuit_permit->Success();
            else if (BackendFailure(output.status()))
                job.circuit_permit->Failure();
            else
                job.circuit_permit->Ignore();
            job.circuit_permit.reset();
        }
        job.input = ByteBuffer(&tenant.budget);
        job.status = output.status();
        if (output.ok()) {
            job.result = *output;
            job.state = TaskState::kSucceeded;
            ++tenant.succeeded;
        } else if (output.status().code() == StatusCode::kCancelled) {
            job.state = TaskState::kCancelled;
            ++tenant.cancelled;
        } else {
            job.state = TaskState::kFailed;
            ++tenant.failed;
        }
    }

    void WorkerLoop() {
        for (;;) {
            Tenant* tenant = nullptr;
            std::shared_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [&] { return Runnable() || (stopping && !HasPending()); });
                if (stopping && !HasPending())
                    return;
                for (std::size_t step = 0; step < tenants.size(); ++step) {
                    const auto index = (cursor + step) % tenants.size();
                    auto& candidate = *tenants[index];
                    if (candidate.queue.empty() ||
                        candidate.running >= candidate.config.max_running) {
                        continue;
                    }
                    tenant = &candidate;
                    job = std::move(candidate.queue.front());
                    candidate.queue.pop_front();
                    candidate.budget.ReleaseQueue();
                    ++candidate.running;
                    job->state = TaskState::kRunning;
                    cursor = (index + 1) % tenants.size();
                    break;
                }
            }
            auto output = Process(*tenant, *job);
            {
                std::lock_guard<std::mutex> lock(mutex);
                Complete(*tenant, *job, std::move(output));
                --tenant->running;
            }
            changed.notify_all();
        }
    }

    void Shutdown(ShutdownMode mode) {
        std::vector<std::shared_ptr<Job>> active;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
            if (mode == ShutdownMode::kCancel) {
                for (auto& tenant : tenants) {
                    for (auto& job : tenant->queue) {
                        job->cancel_requested = true;
                        tenant->budget.ReleaseQueue();
                        Complete(*tenant, *job, CancelledError("service stopped"));
                    }
                    tenant->queue.clear();
                    for (auto& [id, job] : tenant->jobs) {
                        if (job->state == TaskState::kRunning) {
                            job->cancel_requested = true;
                            active.push_back(job);
                        }
                    }
                }
            }
        }
        // Callbacks may query/cancel jobs; invoke them outside the state mutex.
        for (auto& job : active)
            (void)job->cancellation.RequestCancellation();
        changed.notify_all();
        // Only joining is serialized. A concurrent cancel must signal workers
        // even while another caller is blocked draining them.
        std::lock_guard<std::mutex> join_lock(join_mutex);
        for (auto& worker : workers) {
            if (worker.joinable())
                worker.join();
        }
        workers.clear();
    }

    Processor processor;
    std::vector<std::unique_ptr<Tenant>> tenants;
    mutable std::mutex mutex;
    mutable std::condition_variable changed;
    std::mutex join_mutex;
    std::vector<std::thread> workers;
    std::size_t cursor = 0;
    bool stopping = false;
};

TaskService::TaskService(std::vector<TenantConfig> tenants, std::size_t workers,
                         Processor processor)
    : impl_(std::make_unique<Impl>(std::move(tenants), workers, std::move(processor))) {}

TaskService::~TaskService() {
    impl_->Shutdown(ShutdownMode::kDrain);
}

Status TaskService::Submit(std::string_view tenant, std::string id, std::string_view input,
                           RequestContext context) {
    return impl_->Submit(tenant, std::move(id), input, std::move(context));
}

StatusOr<TaskSnapshot> TaskService::Get(std::string_view tenant_id, std::string_view id) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto* tenant = impl_->FindTenant(tenant_id);
    if (tenant == nullptr)
        return NotFoundError("tenant not found");
    const auto found = tenant->jobs.find(id);
    if (found == tenant->jobs.end())
        return NotFoundError("task not found");
    const auto& job = *found->second;
    return TaskSnapshot{job.id,     job.state,    job.status,
                        job.result, job.attempts, job.budget.CpuUsed()};
}

Status TaskService::Cancel(std::string_view tenant_id, std::string_view id) {
    std::shared_ptr<Impl::Job> job;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto* tenant = impl_->FindTenant(tenant_id);
        if (tenant == nullptr)
            return NotFoundError("tenant not found");
        const auto found = tenant->jobs.find(id);
        if (found == tenant->jobs.end())
            return NotFoundError("task not found");
        job = found->second;
        if (Terminal(job->state))
            return OkStatus();
        job->cancel_requested = true;
        if (job->state == TaskState::kQueued) {
            std::erase(tenant->queue, job);
            tenant->budget.ReleaseQueue();
            impl_->Complete(*tenant, *job, CancelledError("task cancelled"));
        }
    }
    (void)job->cancellation.RequestCancellation();
    impl_->changed.notify_all();
    return OkStatus();
}

Status TaskService::Forget(std::string_view tenant_id, std::string_view id) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto* tenant = impl_->FindTenant(tenant_id);
    if (tenant == nullptr)
        return NotFoundError("tenant not found");
    const auto found = tenant->jobs.find(id);
    if (found == tenant->jobs.end())
        return NotFoundError("task not found");
    if (!Terminal(found->second->state))
        return FailedPreconditionError("task is active");
    tenant->jobs.erase(found);
    return OkStatus();
}

StatusOr<TenantSnapshot> TaskService::Inspect(std::string_view tenant_id) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto* tenant = impl_->FindTenant(tenant_id);
    if (tenant == nullptr)
        return NotFoundError("tenant not found");
    return TenantSnapshot{tenant->queue.size(),        tenant->running,        tenant->jobs.size(),
                          tenant->budget.MemoryUsed(), tenant->submitted,      tenant->rejected,
                          tenant->succeeded,           tenant->failed,         tenant->cancelled,
                          tenant->budget.CpuUsed(),    tenant->breaker.state()};
}

bool TaskService::WaitIdle(std::chrono::milliseconds timeout) const {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    return impl_->changed.wait_for(lock, timeout, [&] { return impl_->Idle(); });
}

void TaskService::Shutdown(ShutdownMode mode) {
    impl_->Shutdown(mode);
}

}  // namespace zeta::apps::tenant_tasks
