#ifndef ZETA_SERVICE_REQUEST_TASK_GROUP_H
#define ZETA_SERVICE_REQUEST_TASK_GROUP_H

/// @file   service/request_task_group.h
/// @brief  Structured tasks bound to a request context.

#include "zeta/futures/task_group.h"
#include "zeta/service/context_executor.h"

#include <functional>
#include <utility>

namespace zeta {

/// A TaskGroup whose tasks inherit a request deadline, metadata, and
/// cancellation state. Request cancellation and group cancellation are
/// combined into the context passed to each task.
class RequestTaskGroup final {
public:
    using Task = std::function<void(const RequestContext&)>;

    RequestTaskGroup(Executor& executor, RequestContext context)
        : context_(std::move(context)), group_(executor, context_.budget()) {}

    RequestTaskGroup(const RequestTaskGroup&) = delete;
    RequestTaskGroup& operator=(const RequestTaskGroup&) = delete;
    RequestTaskGroup(RequestTaskGroup&&) = delete;
    RequestTaskGroup& operator=(RequestTaskGroup&&) = delete;

    ~RequestTaskGroup() = default;

    [[nodiscard]] Status Spawn(Task task) {
        if (!task) return InvalidArgumentError("task must not be empty");

        const Status request_status = context_.Check();
        if (!request_status.ok()) return request_status;

        auto context = context_;
        return group_.SpawnStatus(
            [context = std::move(context), task = std::move(task)](
                CancellationToken group_token) mutable -> Status {
                CancellationSource combined;
                auto request_link = combined.Link(context.cancellation());
                auto group_link = combined.Link(group_token);
                RequestContext task_context =
                    context.WithCancellation(combined.GetToken());
                RequestContextScope scope(task_context);
                const Status task_status = task_context.Check();
                if (!task_status.ok()) return task_status;
                task(task_context);
                return OkStatus();
            });
    }

    void Cancel() noexcept { group_.Cancel(); }

    [[nodiscard]] Status Wait() { return group_.Wait(); }

    [[nodiscard]] bool IsCancelled() const noexcept {
        return group_.IsCancelled() || context_.IsCancelled();
    }

    [[nodiscard]] std::size_t PendingTasks() const noexcept {
        return group_.PendingTasks();
    }

    [[nodiscard]] const RequestContext& context() const noexcept {
        return context_;
    }

private:
    RequestContext context_;
    TaskGroup group_;
};

} // namespace zeta

#endif // ZETA_SERVICE_REQUEST_TASK_GROUP_H
