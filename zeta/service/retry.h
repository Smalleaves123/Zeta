#ifndef ZETA_SERVICE_RETRY_H
#define ZETA_SERVICE_RETRY_H

/// @file   service/retry.h
/// @brief  Request-aware retry with deadline and cancellation propagation.

#include "zeta/service/request_context.h"
#include "zeta/memory/internal/cpu_budget_scope.h"
#include "zeta/status/statusor.h"
#include "zeta/time/retry.h"

#include <concepts>
#include <chrono>
#include <functional>
#include <type_traits>
#include <utility>

namespace zeta {

namespace service_internal {

using memory_internal::CpuBudgetScope;

template <typename Result>
struct RetryResultTraits;

template <>
struct RetryResultTraits<Status> {
    static bool ok(const Status& result) noexcept { return result.ok(); }
    static const Status& status(const Status& result) noexcept { return result; }
    static Status FromStatus(Status status) noexcept { return status; }
};

template <typename T>
struct RetryResultTraits<StatusOr<T>> {
    static bool ok(const StatusOr<T>& result) noexcept { return result.ok(); }
    static const Status& status(const StatusOr<T>& result) noexcept {
        return result.status();
    }
    static StatusOr<T> FromStatus(Status status) noexcept {
        return StatusOr<T>(std::move(status));
    }
};

template <typename Result>
concept RetryResult = requires(const Result& result, Status status) {
    { RetryResultTraits<Result>::ok(result) } -> std::convertible_to<bool>;
    { RetryResultTraits<Result>::status(result) } ->
        std::same_as<const Status&>;
    { RetryResultTraits<Result>::FromStatus(std::move(status)) } ->
        std::same_as<Result>;
};

} // namespace service_internal

/// A retry runner bound to one request's deadline and cancellation token.
///
/// By default only transient service failures are retried. Callers can supply
/// a predicate when a backend has different retryability rules.
class RequestRetry final {
public:
    using RetryPredicate = std::function<bool(const Status&)>;

    RequestRetry(RequestContext context,
                 RetryPolicy policy,
                 RetryPredicate predicate = {},
                 ResourceBudget* budget = nullptr)
        : context_(budget != nullptr ? context.WithBudget(budget) : std::move(context))
        , policy_(std::move(policy))
        , predicate_(predicate ? std::move(predicate)
                               : RetryPredicate(DefaultPredicate))
        , budget_(context_.budget()) {}

    [[nodiscard]] const RequestContext& context() const noexcept {
        return context_;
    }

    [[nodiscard]] const RetryPolicy& policy() const noexcept {
        return policy_;
    }

    [[nodiscard]] ResourceBudget* budget() const noexcept {
        return budget_;
    }

    template <typename Operation>
        requires std::invocable<Operation&, const RequestContext&>
    [[nodiscard]] auto Run(Operation&& operation) -> std::remove_cvref_t<
        std::invoke_result_t<Operation&, const RequestContext&>> {
        using Result = std::remove_cvref_t<
            std::invoke_result_t<Operation&, const RequestContext&>>;
        static_assert(service_internal::RetryResult<Result>,
                      "RequestRetry operation must return Status or StatusOr<T>");

        for (;;) {
            const Status request_status = context_.Check();
            if (!request_status.ok()) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    request_status);
            }

            service_internal::CpuBudgetScope cpu_scope(budget_);
            if (!cpu_scope.available()) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    UnavailableError("thread CPU clock unavailable"));
            }
            if (budget_ != nullptr && budget_->CpuExceeded()) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    ResourceExhaustedError("request CPU budget exhausted"));
            }

            Result result = std::invoke(operation, context_);
            const auto cpu_remaining = cpu_scope.Finish();
            if (!cpu_remaining.has_value()) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    UnavailableError("thread CPU clock unavailable"));
            }
            if (!*cpu_remaining) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    ResourceExhaustedError("request CPU budget exhausted"));
            }
            const auto& result_status =
                service_internal::RetryResultTraits<Result>::status(result);
            if (service_internal::RetryResultTraits<Result>::ok(result) ||
                !predicate_(result_status) || !policy_.CanRetry()) {
                return result;
            }

            Duration delay = policy_.NextDelay();
            const Duration remaining = context_.Remaining();
            if (remaining != Duration::Infinite()) {
                delay = Min(delay, remaining);
            }

            if (delay == Duration::Infinite()) {
                if (context_.cancellation().IsValid()) {
                    context_.cancellation().Wait();
                } else {
                    Clock::SleepFor(delay);
                }
            } else if (context_.cancellation().WaitFor(
                           delay.ToChrono<std::chrono::nanoseconds>())) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    CancelledError("request retry cancelled"));
            } else if (!context_.cancellation().IsValid()) {
                Clock::SleepFor(delay);
            }
            policy_.Advance();
        }
    }

    [[nodiscard]] static bool DefaultPredicate(const Status& status) noexcept {
        switch (status.code()) {
        case StatusCode::kUnavailable:
        case StatusCode::kResourceExhausted:
        case StatusCode::kAborted:
            return true;
        default:
            return false;
        }
    }

private:
    RequestContext context_;
    RetryPolicy policy_;
    RetryPredicate predicate_;
    ResourceBudget* budget_ = nullptr;
};

} // namespace zeta

#endif // ZETA_SERVICE_RETRY_H
