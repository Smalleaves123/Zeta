#ifndef ZETA_SERVICE_REQUEST_CALL_H
#define ZETA_SERVICE_REQUEST_CALL_H

/// @file   service/request_call.h
/// @brief  Request-aware backend call orchestration.

#include "zeta/service/bulkhead.h"
#include "zeta/service/circuit_breaker.h"
#include "zeta/service/retry.h"
#include "zeta/memory/resource_budget.h"

#include <functional>
#include <optional>
#include <utility>

namespace zeta {

/// Composes request propagation, concurrency isolation, circuit breaking, and
/// retry into one backend-call boundary.
class RequestCall final {
public:
    RequestCall(RequestContext context,
                RetryPolicy policy,
                CircuitBreaker* breaker = nullptr,
                Bulkhead* bulkhead = nullptr,
                RequestRetry::RetryPredicate predicate = {},
                ResourceBudget* budget = nullptr)
        : context_(budget != nullptr ? context.WithBudget(budget) : std::move(context))
        , retry_(context_, std::move(policy), std::move(predicate))
        , breaker_(breaker)
        , bulkhead_(bulkhead) {}

    RequestCall(const RequestCall&) = delete;
    RequestCall& operator=(const RequestCall&) = delete;

    [[nodiscard]] const RequestContext& context() const noexcept {
        return context_;
    }

    [[nodiscard]] ResourceBudget* budget() const noexcept {
        return retry_.budget();
    }

    template <typename Operation>
        requires std::invocable<Operation&, const RequestContext&>
    [[nodiscard]] auto Run(Operation&& operation) ->
        std::remove_cvref_t<
            std::invoke_result_t<Operation&, const RequestContext&>> {
        using Result = std::remove_cvref_t<
            std::invoke_result_t<Operation&, const RequestContext&>>;
        static_assert(service_internal::RetryResult<Result>,
                      "RequestCall operation must return Status or StatusOr<T>");

        if (!service_internal::CpuBudgetScope::Checkpoint(budget())) {
            return service_internal::RetryResultTraits<Result>::FromStatus(
                UnavailableError("thread CPU clock unavailable"));
        }
        const Status request_status = context_.Check();
        if (!request_status.ok()) {
            return service_internal::RetryResultTraits<Result>::FromStatus(request_status);
        }

        std::optional<Bulkhead::Permit> bulkhead_permit;
        if (bulkhead_ != nullptr) {
            auto acquired = bulkhead_->Acquire(context_);
            if (!acquired.ok()) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    acquired.status());
            }
            bulkhead_permit.emplace(std::move(acquired).value());
        }

        std::optional<CircuitBreaker::Permit> breaker_permit;
        if (breaker_ != nullptr) {
            auto acquired = breaker_->Acquire(context_);
            if (!acquired.ok()) {
                return service_internal::RetryResultTraits<Result>::FromStatus(
                    acquired.status());
            }
            breaker_permit.emplace(std::move(acquired).value());
        }

        Result result = retry_.Run(std::forward<Operation>(operation));
        if (breaker_permit.has_value()) {
            if (service_internal::RetryResultTraits<Result>::ok(result)) {
                breaker_permit->Success();
            } else {
                breaker_permit->Failure();
            }
        }
        return result;
    }

private:
    RequestContext context_;
    RequestRetry retry_;
    CircuitBreaker* breaker_;
    Bulkhead* bulkhead_;
};

} // namespace zeta

#endif // ZETA_SERVICE_REQUEST_CALL_H
