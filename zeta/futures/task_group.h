#ifndef ZETA_FUTURES_TASK_GROUP_H
#define ZETA_FUTURES_TASK_GROUP_H

/// @file   futures/task_group.h
/// @brief  Structured task lifetime, cancellation, and joining.

#include "zeta/futures/cancellation.h"
#include "zeta/futures/executor.h"
#include "zeta/memory/internal/cpu_budget_scope.h"
#include "zeta/status/status.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace zeta {

class TaskGroup {
    struct State;
    struct PendingTask;

public:
    using Task = std::function<void(CancellationToken)>;
    using StatusTask = std::function<Status(CancellationToken)>;

    /// The borrowed budget limits queued tasks and charges task CPU time.
    /// It must outlive the group and its tasks. Closure storage is not charged.
    explicit TaskGroup(Executor& executor, ResourceBudget* budget = nullptr)
        : state_(std::make_shared<State>(&executor, budget)) {}

    TaskGroup(const TaskGroup&) = delete;
    TaskGroup& operator=(const TaskGroup&) = delete;
    TaskGroup(TaskGroup&&) = delete;
    TaskGroup& operator=(TaskGroup&&) = delete;

    ~TaskGroup() {
        Cancel();
        (void)Wait();
    }

    [[nodiscard]] Status Spawn(Task task) {
        if (!task) return InvalidArgumentError("task must not be empty");
        return SpawnStatus([task = std::move(task)](CancellationToken token) mutable {
            task(std::move(token));
            return OkStatus();
        });
    }

    /// Runs a task whose error becomes the group's failure and cancels peers.
    [[nodiscard]] Status SpawnStatus(StatusTask task) {
        if (!task) return InvalidArgumentError("task must not be empty");

        auto state = state_;
        if (!memory_internal::CpuBudgetScope::Checkpoint(state->budget)) {
            return UnavailableError("thread CPU clock unavailable");
        }
        auto pending = std::make_shared<PendingTask>(state, std::move(task));
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->accepting) {
                return FailedPreconditionError("task group is not accepting tasks");
            }
            if (state->budget != nullptr) {
                if (state->budget->CpuExceeded()) {
                    return ResourceExhaustedError("task CPU budget exhausted");
                }
                const Status status = state->budget->TryReserveQueue();
                if (!status.ok()) return status;
                pending->queued = true;
            }
            ++state->active_tasks;
            pending->admitted = true;
        }

        try {
            state->executor->Add([pending] { pending->Run(); });
        } catch (...) {
            Status failure = InternalError("task scheduling failed");
            RecordFailure(state, failure);
            pending->RejectScheduling();
            return failure;
        }
        return OkStatus();
    }

    [[nodiscard]] Status Spawn(std::function<void()> task) {
        if (!task) return InvalidArgumentError("task must not be empty");
        return Spawn([task = std::move(task)](CancellationToken) mutable {
            task();
        });
    }

    void Cancel() noexcept {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->accepting = false;
        }
        (void)state_->cancellation.RequestCancellation();
    }

    [[nodiscard]] Status Wait() {
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->accepting = false;
        state_->condition.wait(lock, [this] {
            return state_->active_tasks == 0;
        });
        return state_->failure;
    }

    [[nodiscard]] bool IsCancelled() const noexcept {
        return state_->cancellation.GetToken().IsCancellationRequested();
    }

    [[nodiscard]] CancellationToken Token() const noexcept {
        return state_->cancellation.GetToken();
    }

    [[nodiscard]] std::size_t PendingTasks() const noexcept {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->active_tasks;
    }

private:
    struct State {
        State(Executor* executor, ResourceBudget* budget)
            : executor(executor), budget(budget) {}

        Executor* executor;
        ResourceBudget* const budget;
        CancellationSource cancellation;
        std::mutex mutex;
        std::condition_variable condition;
        std::size_t active_tasks = 0;
        bool accepting = true;
        Status failure = OkStatus();
    };

    struct PendingTask {
        PendingTask(std::shared_ptr<State> state, StatusTask task)
            : state(std::move(state)), task(std::move(task)) {}

        ~PendingTask() {
            if (admitted && !finished.load(std::memory_order_acquire)) {
                RecordFailure(state, CancelledError("scheduled task discarded"));
                task = {};
                Complete();
            }
        }

        void Run() {
            if (started.exchange(true, std::memory_order_acq_rel) ||
                finished.load(std::memory_order_acquire)) return;
            auto operation = std::move(task);
            ReleaseQueue();
            Status status = OkStatus();
            try {
                memory_internal::CpuBudgetScope cpu_scope(state->budget);
                if (!cpu_scope.available()) {
                    status = UnavailableError("thread CPU clock unavailable");
                } else if (state->budget != nullptr && state->budget->CpuExceeded()) {
                    status = ResourceExhaustedError("task CPU budget exhausted");
                } else {
                    status = operation(state->cancellation.GetToken());
                }
                const auto remaining = cpu_scope.Finish();
                if (status.ok() && !remaining.has_value()) {
                    status = UnavailableError("thread CPU clock unavailable");
                } else if (status.ok() && !*remaining) {
                    status = ResourceExhaustedError("task CPU budget exhausted");
                }
            } catch (...) {
                status = InternalError("task failed with an exception");
            }
            if (!status.ok()) RecordFailure(state, std::move(status));
            // Destroy captured resources before Wait() can release their budget.
            operation = {};
            Complete();
        }

        void RejectScheduling() noexcept {
            // An executor may throw after starting the task. Only the owner
            // that claims it first may destroy captures and finish the task.
            if (started.exchange(true, std::memory_order_acq_rel)) return;
            task = {};
            Complete();
        }

        void ReleaseQueue() noexcept {
            if (queued.exchange(false, std::memory_order_acq_rel)) {
                state->budget->ReleaseQueue();
            }
        }

        void Complete() noexcept {
            if (!admitted || finished.exchange(true, std::memory_order_acq_rel)) return;
            ReleaseQueue();
            Finish(state);
        }

        const std::shared_ptr<State> state;
        StatusTask task;
        bool admitted = false;
        std::atomic<bool> queued{false};
        std::atomic<bool> started{false};
        std::atomic<bool> finished{false};
    };

    static void RecordFailure(const std::shared_ptr<State>& state, Status failure) noexcept {
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->failure.ok()) {
                state->failure = std::move(failure);
            }
            state->accepting = false;
        }
        (void)state->cancellation.RequestCancellation();
    }

    static void Finish(const std::shared_ptr<State>& state) noexcept {
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            --state->active_tasks;
        }
        state->condition.notify_all();
    }

    std::shared_ptr<State> state_;
};

} // namespace zeta

#endif // ZETA_FUTURES_TASK_GROUP_H
