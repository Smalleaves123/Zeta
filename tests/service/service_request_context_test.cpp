#include "zeta/service/context_executor.h"
#include "zeta/service/circuit_breaker.h"
#include "zeta/service/bulkhead.h"
#include "zeta/service/request_call.h"
#include "zeta/service/request_task_group.h"
#include "zeta/service/retry.h"
#include "zeta/service/propagation.h"
#include "zeta/service/log_adapter.h"
#include "zeta/futures/future.h"
#include "zeta/log/formatters.h"
#include "zeta/memory/resource_budget.h"
#include "tests/support/manual_executor.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void ConsumeThreadCpu(zeta::Duration duration) {
    const auto start = zeta::ThreadCpuClock::Now();
    REQUIRE(start.has_value());
    const auto deadline = zeta::Clock::Now() + zeta::Duration::Seconds(5).ToNanoseconds();
    std::atomic<unsigned> work{0};
    for (;;) {
        for (unsigned i = 0; i < 1000; ++i) {
            work.fetch_add(i, std::memory_order_relaxed);
        }
        const auto now = zeta::ThreadCpuClock::Now();
        REQUIRE(now.has_value());
        if (*now - *start >= duration) return;
        REQUIRE(zeta::Clock::Now() < deadline);
    }
}

zeta::RetryPolicy ImmediateRetries() {
    return zeta::RetryPolicy(
        zeta::ExponentialBackoff(zeta::Duration(), zeta::Duration()), 3);
}

} // namespace

TEST_CASE("RequestContext: defaults to an unbounded active request", "[service]") {
    const zeta::RequestContext context;

    REQUIRE(!context.IsCancelled());
    REQUIRE(!context.IsExpired());
    REQUIRE(!context.IsDone());
    REQUIRE(context.Check().ok());
    REQUIRE(context.Remaining() == zeta::Duration::Infinite());
}

TEST_CASE("RequestContext: reports deadline state", "[service]") {
    const auto context = zeta::RequestContext::WithTimeout(zeta::Duration());

    REQUIRE(context.IsExpired());
    REQUIRE(context.IsDone());
    REQUIRE(context.Check().code() == zeta::StatusCode::kDeadlineExceeded);
}

TEST_CASE("RequestContext: reports cooperative cancellation", "[service]") {
    zeta::CancellationSource source;
    const auto context = zeta::RequestContext::WithDeadline(
        zeta::Deadline::Never(), source.GetToken());

    REQUIRE(source.RequestCancellation());
    REQUIRE(!source.RequestCancellation());
    REQUIRE(context.IsCancelled());
    REQUIRE(context.Check().code() == zeta::StatusCode::kCancelled);
}

TEST_CASE("RequestContext: stores and updates request metadata", "[service]") {
    zeta::RequestContext context;
    REQUIRE(context.SetRequestId("request-42").ok());
    REQUIRE(context.SetTraceId("trace-7").ok());
    REQUIRE(context.SetMetadata("tenant", "acme").ok());
    REQUIRE(context.SetMetadata("tenant", "globex").ok());

    REQUIRE(context.request_id() == "request-42");
    REQUIRE(context.trace_id() == "trace-7");
    REQUIRE(context.GetMetadata("tenant").value() == "globex");
    REQUIRE(!context.GetMetadata("missing").has_value());
    REQUIRE(context.metadata().size() == 1);
}

TEST_CASE("RequestContext: child inherits request state and tightens deadline", "[service]") {
    zeta::CancellationSource source;
    const auto parent_deadline = zeta::Deadline(
        zeta::Clock::Now() + zeta::Duration::Seconds(5).ToRaw());
    auto parent = zeta::RequestContext::WithDeadline(
        parent_deadline, source.GetToken());
    REQUIRE(parent.SetRequestId("request-42").ok());
    REQUIRE(parent.SetTraceId("trace-7").ok());
    REQUIRE(parent.SetMetadata("tenant", "acme").ok());

    const auto child = parent.ChildWithTimeout(zeta::Duration::Seconds(1));

    REQUIRE(child.request_id() == "request-42");
    REQUIRE(child.trace_id() == "trace-7");
    REQUIRE(child.GetMetadata("tenant").value() == "acme");
    REQUIRE(child.deadline().time_point() < parent.deadline().time_point());
    REQUIRE(&child.cancellation() != &parent.cancellation());

    (void)source.RequestCancellation();
    REQUIRE(child.IsCancelled());
}

TEST_CASE("RequestContext: propagates through a generic metadata carrier", "[service]") {
    zeta::RequestContext source;
    REQUIRE(source.SetRequestId("request-42").ok());
    REQUIRE(source.SetTraceId("trace-7").ok());
    REQUIRE(source.SetMetadata("tenant", "acme").ok());

    zeta::RequestContext::Metadata carrier;
    REQUIRE(zeta::InjectRequestContext(source, carrier).ok());
    const auto target_result = zeta::ExtractRequestContext(carrier);

    REQUIRE(target_result.ok());
    const auto& target = *target_result;
    REQUIRE(target.request_id() == "request-42");
    REQUIRE(target.trace_id() == "trace-7");
    REQUIRE(target.GetMetadata("tenant").value() == "acme");
}

TEST_CASE("RequestContext: validates W3C traceparent", "[service][trace]") {
    const auto parsed = zeta::TraceContext::ParseTraceParent(
        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");

    REQUIRE(parsed.ok());
    REQUIRE(parsed->trace_id() == "4bf92f3577b34da6a3ce929d0e0e4736");
    REQUIRE(parsed->span_id() == "00f067aa0ba902b7");
    REQUIRE(parsed->sampled());
    REQUIRE(parsed->ToTraceParent() ==
            "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");

    zeta::RequestContext context;
    REQUIRE(context.SetTraceContext(*parsed).ok());
    zeta::RequestContext::Metadata carrier;
    REQUIRE(zeta::InjectRequestContext(context, carrier).ok());
    REQUIRE(carrier.front().first == zeta::kTraceParentHeader);
    REQUIRE(carrier.front().second == parsed->ToTraceParent());
}

TEST_CASE("RequestContext: rejects untrusted metadata limits", "[service]") {
    zeta::RequestContext context;
    REQUIRE_FALSE(context.SetMetadata("", "value").ok());
    REQUIRE_FALSE(context.SetMetadata(
        std::string(zeta::RequestContext::kMaxMetadataKeyLength + 1, 'k'),
        "value").ok());
    REQUIRE_FALSE(context.SetMetadata(
        "key",
        std::string(zeta::RequestContext::kMaxMetadataValueLength + 1, 'v')).ok());

    for (std::size_t index = 0;
         index < zeta::RequestContext::kMaxMetadataEntries;
         ++index) {
        REQUIRE(context.SetMetadata("key-" + std::to_string(index), "value").ok());
    }
    REQUIRE(context.SetMetadata("overflow", "value").code() ==
            zeta::StatusCode::kResourceExhausted);
}

TEST_CASE("RequestContext: enriches structured logs through an adapter",
          "[service][log]") {
    auto path = std::filesystem::temp_directory_path() /
        "zeta_service_log_context_test.log";
    std::filesystem::remove(path);

    const auto trace = zeta::TraceContext::ParseTraceParent(
        "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");
    REQUIRE(trace.ok());

    zeta::RequestContext context;
    REQUIRE(context.SetRequestId("request-42").ok());
    REQUIRE(context.SetTraceContext(*trace).ok());

    {
        zeta::JsonLogFormatter formatter;
        zeta::log_internal::FileLogSink sink(path, 0, false);
        zeta::log_internal::ScopedLogSink scoped_sink(&sink);
        zeta::log_internal::ScopedLogFormatter scoped_formatter(&formatter);
        zeta::WithRequestContext(
            zeta::LogMessage(zeta::log_internal::LogSeverity::INFO,
                             "context.cpp", 21),
            context)
            << "request completed";
    }

    std::ifstream in(path);
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    REQUIRE(content.find("\"request_id\":\"request-42\"") !=
            std::string::npos);
    REQUIRE(content.find("\"trace_id\":\"4bf92f3577b34da6a3ce929d0e0e4736\"") !=
            std::string::npos);
    REQUIRE(content.find("\"span_id\":\"00f067aa0ba902b7\"") !=
            std::string::npos);

    std::filesystem::remove(path);
}

TEST_CASE("RequestContextScope: installs and restores nested contexts",
          "[service][context]") {
    REQUIRE(zeta::CurrentRequestContext() == nullptr);

    zeta::RequestContext outer;
    REQUIRE(outer.SetRequestId("outer").ok());
    zeta::RequestContext inner;
    REQUIRE(inner.SetRequestId("inner").ok());

    {
        zeta::RequestContextScope outer_scope(outer);
        REQUIRE(zeta::CurrentRequestContext() == &outer);
        {
            zeta::RequestContextScope inner_scope(inner);
            REQUIRE(zeta::CurrentRequestContext() == &inner);
        }
        REQUIRE(zeta::CurrentRequestContext() == &outer);
    }
    REQUIRE(zeta::CurrentRequestContext() == nullptr);
}

TEST_CASE("ContextExecutor: propagates context and cleans up worker scope",
          "[service][context][concurrency]") {
    zeta::RequestContext context = zeta::RequestContext::WithTimeout(
        zeta::Duration::Seconds(5));
    REQUIRE(context.SetRequestId("request-42").ok());
    REQUIRE(context.SetTraceId("trace-7").ok());
    REQUIRE(context.SetMetadata("tenant", "acme").ok());

    zeta::ThreadPoolExecutor pool(1);
    zeta::ContextExecutor executor(pool, context);

    std::promise<std::string> observed;
    auto observed_result = observed.get_future();
    executor.Add([&observed] {
        const auto* current = zeta::CurrentRequestContext();
        if (current == nullptr) {
            observed.set_value("missing");
            return;
        }
        observed.set_value(
            std::string(current->request_id()) + ":" +
            std::string(current->trace_id()) + ":" +
            std::string(current->GetMetadata("tenant").value_or("")));
    });

    REQUIRE(observed_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(observed_result.get() == "request-42:trace-7:acme");

    std::promise<bool> cleaned;
    auto cleaned_result = cleaned.get_future();
    pool.Add([&cleaned] {
        cleaned.set_value(zeta::CurrentRequestContext() == nullptr);
    });
    REQUIRE(cleaned_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(cleaned_result.get());
}

TEST_CASE("ContextExecutor: propagates context through Future continuation",
          "[service][context][futures]") {
    zeta::CancellationSource cancellation;
    zeta::RequestContext context = zeta::RequestContext::WithTimeout(
        zeta::Duration::Seconds(5), cancellation.GetToken());
    REQUIRE(context.SetRequestId("request-42").ok());
    REQUIRE(context.SetTraceId("trace-7").ok());

    zeta::ThreadPoolExecutor pool(1);
    zeta::ContextExecutor executor(pool, context);
    auto [promise, future] = zeta::makePromiseContract<int>();
    std::promise<bool> observed;
    auto observed_result = observed.get_future();

    auto next = std::move(future).Via(executor).Then([&observed](int value) {
        const auto* current = zeta::CurrentRequestContext();
        observed.set_value(
            current != nullptr && current->request_id() == "request-42" &&
            current->trace_id() == "trace-7" && !current->IsCancelled() &&
            !current->IsExpired());
        return value + 1;
    });

    REQUIRE(promise.SetValue(41).ok());
    const auto output = std::move(next).Get();
    REQUIRE(output.ok());
    REQUIRE(*output == 42);
    REQUIRE(observed_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(observed_result.get());
}

TEST_CASE("RequestTaskGroup: propagates request context to tasks",
          "[service][context][task_group]") {
    zeta::RequestContext context = zeta::RequestContext::WithTimeout(
        zeta::Duration::Seconds(5));
    REQUIRE(context.SetRequestId("request-42").ok());
    REQUIRE(context.SetTraceId("trace-7").ok());
    REQUIRE(context.SetMetadata("tenant", "acme").ok());

    zeta::ThreadPoolExecutor pool(1);
    zeta::RequestTaskGroup group(pool, context);
    std::promise<bool> observed;
    auto observed_result = observed.get_future();

    REQUIRE(group.Spawn([&observed](const zeta::RequestContext& task_context) {
        const auto* current = zeta::CurrentRequestContext();
        observed.set_value(
            current == &task_context &&
            task_context.request_id() == "request-42" &&
            task_context.trace_id() == "trace-7" &&
            task_context.GetMetadata("tenant").value_or("") == "acme" &&
            !task_context.IsCancelled());
    }).ok());

    REQUIRE(observed_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(observed_result.get());
    REQUIRE(group.Wait().ok());
}

TEST_CASE("RequestTaskGroup: request cancellation reaches running tasks",
          "[service][context][task_group][cancellation]") {
    zeta::CancellationSource request_cancellation;
    auto context = zeta::RequestContext::WithDeadline(
        zeta::Deadline::Never(), request_cancellation.GetToken());
    zeta::ThreadPoolExecutor pool(1);
    zeta::RequestTaskGroup group(pool, context);

    std::promise<void> started;
    auto started_result = started.get_future();
    std::promise<bool> cancelled;
    auto cancelled_result = cancelled.get_future();

    REQUIRE(group.Spawn([&](const zeta::RequestContext& task_context) {
        started.set_value();
        while (!task_context.IsCancelled()) {
            std::this_thread::yield();
        }
        cancelled.set_value(task_context.Check().code() ==
                            zeta::StatusCode::kCancelled);
    }).ok());

    REQUIRE(started_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(request_cancellation.RequestCancellation());
    REQUIRE(cancelled_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(cancelled_result.get());
    REQUIRE(group.Wait().ok());
}

TEST_CASE("RequestTaskGroup: group cancellation reaches running tasks",
          "[service][context][task_group][cancellation]") {
    zeta::RequestContext context;
    zeta::ThreadPoolExecutor pool(1);
    zeta::RequestTaskGroup group(pool, context);

    std::promise<void> started;
    auto started_result = started.get_future();
    std::promise<bool> cancelled;
    auto cancelled_result = cancelled.get_future();

    REQUIRE(group.Spawn([&](const zeta::RequestContext& task_context) {
        started.set_value();
        while (!task_context.IsCancelled()) {
            std::this_thread::yield();
        }
        cancelled.set_value(task_context.IsCancelled());
    }).ok());

    REQUIRE(started_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    group.Cancel();
    REQUIRE(cancelled_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(cancelled_result.get());
    REQUIRE(group.Wait().ok());
}

TEST_CASE("RequestTaskGroup: expired requests do not start tasks",
          "[service][context][task_group][deadline]") {
    const auto context = zeta::RequestContext::WithTimeout(zeta::Duration());
    zeta::InlineExecutor executor;
    zeta::RequestTaskGroup group(executor, context);
    bool started = false;

    const auto status = group.Spawn([&](const zeta::RequestContext&) {
        started = true;
    });
    REQUIRE(status.code() == zeta::StatusCode::kDeadlineExceeded);
    REQUIRE_FALSE(started);
    REQUIRE(group.Wait().ok());
}

TEST_CASE("RequestTaskGroup: queued cancellation retains quota until dequeue",
          "[service][task_group][budget][cancellation]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget({.queue_items = 1});
    zeta::CancellationSource cancellation;
    const auto context = zeta::RequestContext::WithDeadline(
        zeta::Deadline::Never(), cancellation.GetToken(), &budget);
    zeta_test::ManualExecutor executor;
    zeta::RequestTaskGroup group(executor, context);
    bool ran = false;
    REQUIRE(group.Spawn([&](const zeta::RequestContext&) { ran = true; }).ok());
    REQUIRE(budget.QueueUsed() == 1);
    REQUIRE(cancellation.RequestCancellation());
    REQUIRE(budget.QueueUsed() == 1);
    executor.RunAll();
    REQUIRE_FALSE(ran);
    REQUIRE(budget.QueueUsed() == 0);
    REQUIRE(group.Wait().code() == zeta::StatusCode::kCancelled);
}

TEST_CASE("RequestTaskGroup: queued CPU exhaustion reports its original status",
          "[service][task_group][budget][cpu]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget({.queue_items = 1,
                               .cpu_time = zeta::Duration::Milliseconds(1)});
    zeta_test::ManualExecutor executor;
    zeta::RequestTaskGroup group(executor, zeta::RequestContext().WithBudget(&budget));
    bool ran = false;
    REQUIRE(group.Spawn([&](const zeta::RequestContext&) { ran = true; }).ok());
    REQUIRE_FALSE(budget.RecordCpu(zeta::Duration::Milliseconds(1)));
    executor.RunAll();
    REQUIRE_FALSE(ran);
    REQUIRE(budget.QueueUsed() == 0);
    REQUIRE(group.Wait().code() == zeta::StatusCode::kResourceExhausted);
}

TEST_CASE("RequestTaskGroup: CPU charges finish before Wait and stop queued peers",
          "[service][task_group][budget][cpu]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget({.cpu_time = zeta::Duration::Milliseconds(1)});
    zeta_test::ManualExecutor executor;
    zeta::RequestTaskGroup group(executor, zeta::RequestContext().WithBudget(&budget));
    int calls = 0;
    REQUIRE(group.Spawn([&](const zeta::RequestContext& ctx) {
        REQUIRE(ctx.budget() == &budget);
        ++calls;
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
    }).ok());
    REQUIRE(group.Spawn([&](const zeta::RequestContext&) { ++calls; }).ok());
    executor.RunAll();
    REQUIRE(group.Wait().code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(calls == 1);
    REQUIRE(budget.CpuUsed() >= zeta::Duration::Milliseconds(2));
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("RequestTaskGroup: exceptions charge CPU and release queued quota",
          "[service][task_group][budget][exception]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget({.queue_items = 1});
    zeta::InlineExecutor executor;
    zeta::RequestTaskGroup group(executor, zeta::RequestContext().WithBudget(&budget));
    REQUIRE(group.Spawn([](const zeta::RequestContext&) {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        throw std::runtime_error("task exception");
    }).ok());
    REQUIRE(group.Wait().code() == zeta::StatusCode::kInternal);
    REQUIRE(budget.CpuUsed() >= zeta::Duration::Milliseconds(2));
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("RequestTaskGroup: nested request calls share CPU accounting",
          "[service][task_group][budget][cpu]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget;
    zeta::InlineExecutor executor;
    zeta::RequestTaskGroup group(executor, zeta::RequestContext().WithBudget(&budget));
    const auto start = zeta::ThreadCpuClock::Now();
    REQUIRE(group.Spawn([](const zeta::RequestContext& ctx) {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        zeta::RequestCall call(ctx.Child(), ImmediateRetries());
        REQUIRE(call.Run([](const zeta::RequestContext&) {
            ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
            return zeta::OkStatus();
        }).ok());
    }).ok());
    REQUIRE(group.Wait().ok());
    const auto end = zeta::ThreadCpuClock::Now();
    REQUIRE(start.has_value());
    REQUIRE(end.has_value());
    REQUIRE(budget.CpuUsed() >= zeta::Duration::Milliseconds(4));
    REQUIRE(budget.CpuUsed() <= *end - *start);
}

TEST_CASE("RequestTaskGroup: sleeping tasks do not consume wall time as CPU",
          "[service][task_group][budget][cpu]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget({.cpu_time = zeta::Duration::Milliseconds(10)});
    zeta::InlineExecutor executor;
    zeta::RequestTaskGroup group(executor, zeta::RequestContext().WithBudget(&budget));
    REQUIRE(group.Spawn([](const zeta::RequestContext&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }).ok());
    REQUIRE(group.Wait().ok());
    REQUIRE_FALSE(budget.CpuExceeded());
}

TEST_CASE("RequestRetry: retries transient failures until success",
          "[service][retry]") {
    zeta::RequestRetry retry(
        zeta::RequestContext(),
        zeta::RetryPolicy(
            zeta::ExponentialBackoff(zeta::Duration(), zeta::Duration()), 3));
    int attempts = 0;

    const auto result = retry.Run([&](const zeta::RequestContext&) {
        ++attempts;
        if (attempts < 3) return zeta::UnavailableError("temporary");
        return zeta::OkStatus();
    });

    REQUIRE(result.ok());
    REQUIRE(attempts == 3);
}

TEST_CASE("RequestRetry: does not retry permanent failures",
          "[service][retry]") {
    zeta::RequestRetry retry(
        zeta::RequestContext(),
        zeta::RetryPolicy(
            zeta::ExponentialBackoff(zeta::Duration(), zeta::Duration()), 5));
    int attempts = 0;

    const auto result = retry.Run([&](const zeta::RequestContext&) {
        ++attempts;
        return zeta::InvalidArgumentError("bad request");
    });

    REQUIRE(result.code() == zeta::StatusCode::kInvalidArgument);
    REQUIRE(attempts == 1);
}

TEST_CASE("RequestRetry: supports StatusOr values",
          "[service][retry]") {
    zeta::RequestRetry retry(
        zeta::RequestContext(),
        zeta::RetryPolicy(
            zeta::ExponentialBackoff(zeta::Duration(), zeta::Duration()), 2));
    int attempts = 0;

    const auto result = retry.Run([&](const zeta::RequestContext&)
                                      -> zeta::StatusOr<int> {
        ++attempts;
        if (attempts == 1) return zeta::UnavailableError("temporary");
        return 42;
    });

    REQUIRE(result.ok());
    REQUIRE(*result == 42);
    REQUIRE(attempts == 2);
}

TEST_CASE("RequestRetry: cancellation stops a backoff wait",
          "[service][retry][cancellation]") {
    zeta::CancellationSource cancellation;
    auto context = zeta::RequestContext::WithDeadline(
        zeta::Deadline::Never(), cancellation.GetToken());
    zeta::RequestRetry retry(
        context,
        zeta::RetryPolicy(
            zeta::ExponentialBackoff(zeta::Duration::Seconds(5),
                                     zeta::Duration::Seconds(5)),
            3));
    std::promise<void> attempted;
    auto attempted_result = attempted.get_future();

    auto result_future = std::async(std::launch::async, [&] {
        return retry.Run([&](const zeta::RequestContext&) {
            attempted.set_value();
            return zeta::UnavailableError("temporary");
        });
    });

    REQUIRE(attempted_result.wait_for(std::chrono::seconds(1)) ==
            std::future_status::ready);
    REQUIRE(cancellation.RequestCancellation());
    const auto result = result_future.get();
    REQUIRE(result.code() == zeta::StatusCode::kCancelled);
}

TEST_CASE("CircuitBreaker: opens after threshold failures",
          "[service][circuit_breaker]") {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 2,
        .open_duration = zeta::Duration::Seconds(10),
        .half_open_success_threshold = 1,
    });

    auto first = breaker.TryAcquire();
    REQUIRE(first.has_value());
    first->Failure();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kClosed);

    auto second = breaker.TryAcquire();
    REQUIRE(second.has_value());
    second->Failure();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kOpen);
    REQUIRE_FALSE(breaker.TryAcquire().has_value());
    REQUIRE(breaker.consecutive_failures() == 2);
}

TEST_CASE("CircuitBreaker: half-open probe recovers after success",
          "[service][circuit_breaker]") {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 1,
        .open_duration = zeta::Duration(),
        .half_open_success_threshold = 1,
    });

    auto failed = breaker.TryAcquire();
    REQUIRE(failed.has_value());
    failed->Failure();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kHalfOpen);

    auto probe = breaker.TryAcquire();
    REQUIRE(probe.has_value());
    REQUIRE(probe->state() == zeta::CircuitBreaker::State::kHalfOpen);
    REQUIRE_FALSE(breaker.TryAcquire().has_value());
    probe->Success();

    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kClosed);
    REQUIRE(breaker.TryAcquire().has_value());
}

TEST_CASE("CircuitBreaker: context status is checked before acquisition",
          "[service][circuit_breaker][context]") {
    zeta::CancellationSource cancellation;
    auto context = zeta::RequestContext::WithDeadline(
        zeta::Deadline::Never(), cancellation.GetToken());
    REQUIRE(cancellation.RequestCancellation());

    zeta::CircuitBreaker breaker;
    auto cancelled = breaker.Acquire(context);
    REQUIRE_FALSE(cancelled.ok());
    REQUIRE(cancelled.status().code() == zeta::StatusCode::kCancelled);

    const auto expired =
        zeta::RequestContext::WithTimeout(zeta::Duration());
    auto deadline = breaker.Acquire(expired);
    REQUIRE_FALSE(deadline.ok());
    REQUIRE(deadline.status().code() ==
            zeta::StatusCode::kDeadlineExceeded);
}

TEST_CASE("CircuitBreaker: ignored outcomes preserve failures and complete once",
          "[service][circuit_breaker]") {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 2,
        .open_duration = zeta::Duration::Seconds(10),
    });
    auto first = breaker.TryAcquire();
    REQUIRE(first.has_value());
    first->Failure();
    {
        auto neutral = breaker.TryAcquire();
        REQUIRE(neutral.has_value());
        neutral->Ignore();
        neutral->Success();
        neutral->Failure();
        neutral->Ignore();
        REQUIRE(breaker.consecutive_failures() == 1);
    }
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kClosed);
    REQUIRE(breaker.consecutive_failures() == 1);
    auto second = breaker.TryAcquire();
    REQUIRE(second.has_value());
    second->Failure();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kOpen);
}

TEST_CASE("CircuitBreaker: ignored probes release admission without counting recovery",
          "[service][circuit_breaker]") {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 1,
        .open_duration = zeta::Duration(),
        .half_open_success_threshold = 2,
    });
    auto failed = breaker.TryAcquire();
    REQUIRE(failed.has_value());
    failed->Failure();
    auto first_success = breaker.TryAcquire();
    REQUIRE(first_success.has_value());
    first_success->Success();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kHalfOpen);
    auto neutral = breaker.TryAcquire();
    REQUIRE(neutral.has_value());
    REQUIRE_FALSE(breaker.TryAcquire().has_value());
    neutral->Ignore();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kHalfOpen);
    REQUIRE(breaker.consecutive_failures() == 1);
    auto next = breaker.TryAcquire();
    REQUIRE(next.has_value());
    neutral->Success();
    neutral->Failure();
    neutral->Ignore();
    REQUIRE_FALSE(breaker.TryAcquire().has_value());
    auto moved = std::move(*next);
    next->Ignore();
    REQUIRE_FALSE(breaker.TryAcquire().has_value());
    moved.Success();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kClosed);
}

TEST_CASE("CircuitBreaker: concurrent ignored probes remain exclusive",
          "[service][circuit_breaker][concurrency]") {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 1,
        .open_duration = zeta::Duration(),
    });
    auto failed = breaker.TryAcquire();
    REQUIRE(failed.has_value());
    failed->Failure();
    std::atomic<unsigned> active{0};
    std::atomic<unsigned> overlapping{0};
    std::atomic<unsigned> ignored{0};
    std::vector<std::thread> callers;
    for (unsigned caller = 0; caller < 4; ++caller) {
        callers.emplace_back([&] {
            for (unsigned attempt = 0; attempt < 128; ++attempt) {
                auto permit = breaker.TryAcquire();
                if (!permit.has_value()) {
                    std::this_thread::yield();
                    continue;
                }
                if (active.fetch_add(1) != 0) ++overlapping;
                std::this_thread::yield();
                --active;
                permit->Ignore();
                ++ignored;
            }
        });
    }
    for (auto& caller : callers) caller.join();
    REQUIRE(ignored.load() != 0);
    REQUIRE(overlapping.load() == 0);
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kHalfOpen);
    REQUIRE(breaker.consecutive_failures() == 1);
    auto recovery = breaker.TryAcquire();
    REQUIRE(recovery.has_value());
    recovery->Success();
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kClosed);
}

TEST_CASE("Bulkhead: limits concurrent permits and releases with RAII",
          "[service][bulkhead]") {
    zeta::Bulkhead bulkhead(1);
    {
        auto first_result = bulkhead.Acquire(zeta::RequestContext());
        REQUIRE(first_result.ok());
        auto first = std::move(first_result).value();
        REQUIRE(bulkhead.in_flight() == 1);
        REQUIRE_FALSE(bulkhead.TryAcquire().has_value());
        REQUIRE(bulkhead.available() == 0);
    }
    REQUIRE(bulkhead.in_flight() == 0);
    REQUIRE(bulkhead.available() == 1);
}

TEST_CASE("Bulkhead: queued acquisition wakes when permit is released",
          "[service][bulkhead][concurrency]") {
    zeta::Bulkhead bulkhead(1);
    std::future<zeta::StatusOr<zeta::Bulkhead::Permit>> pending;
    {
        auto first_result = bulkhead.Acquire(zeta::RequestContext());
        REQUIRE(first_result.ok());
        auto first = std::move(first_result).value();
        pending = std::async(std::launch::async, [&] {
            return bulkhead.Acquire(zeta::RequestContext());
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        REQUIRE(bulkhead.in_flight() == 1);
    }

    auto second = pending.get();
    REQUIRE(second.ok());
    REQUIRE(bulkhead.in_flight() == 1);
}

TEST_CASE("Bulkhead: cancellation wakes a queued acquisition",
          "[service][bulkhead][cancellation]") {
    zeta::Bulkhead bulkhead(1);
    zeta::CancellationSource cancellation;
    auto context = zeta::RequestContext::WithDeadline(
        zeta::Deadline::Never(), cancellation.GetToken());
    std::future<zeta::StatusOr<zeta::Bulkhead::Permit>> pending;
    {
        auto first_result = bulkhead.Acquire(zeta::RequestContext());
        REQUIRE(first_result.ok());
        auto first = std::move(first_result).value();
        pending = std::async(std::launch::async, [&] {
            return bulkhead.Acquire(context);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        REQUIRE(cancellation.RequestCancellation());
        auto result = pending.get();
        REQUIRE_FALSE(result.ok());
        REQUIRE(result.status().code() == zeta::StatusCode::kCancelled);
    }
}

TEST_CASE("Bulkhead: deadline rejects a queued acquisition",
          "[service][bulkhead][deadline]") {
    zeta::Bulkhead bulkhead(1);
    const auto context = zeta::RequestContext::WithTimeout(
        zeta::Duration::Milliseconds(20));
    auto first_result = bulkhead.Acquire(zeta::RequestContext());
    REQUIRE(first_result.ok());
    auto first = std::move(first_result).value();

    auto pending = std::async(std::launch::async, [&] {
        return bulkhead.Acquire(context);
    });
    auto result = pending.get();
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.status().code() == zeta::StatusCode::kDeadlineExceeded);
}

TEST_CASE("RequestCall: composes isolation, breaker, and retry",
          "[service][request_call]") {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 2,
        .open_duration = zeta::Duration::Seconds(10),
        .half_open_success_threshold = 1,
    });
    zeta::Bulkhead bulkhead(1);
    zeta::RequestCall call(
        zeta::RequestContext(),
        zeta::RetryPolicy(
            zeta::ExponentialBackoff(zeta::Duration(), zeta::Duration()), 3),
        &breaker, &bulkhead);
    int attempts = 0;

    const auto result = call.Run([&](const zeta::RequestContext&) {
        ++attempts;
        if (attempts == 1) return zeta::UnavailableError("temporary");
        return zeta::OkStatus();
    });

    REQUIRE(result.ok());
    REQUIRE(attempts == 2);
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kClosed);
    REQUIRE(bulkhead.in_flight() == 0);
    REQUIRE(bulkhead.available() == 1);
}

TEST_CASE("RequestCall: open breaker rejects before operation",
          "[service][request_call][circuit_breaker]") {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 1,
        .open_duration = zeta::Duration::Seconds(10),
        .half_open_success_threshold = 1,
    });
    auto failed = breaker.TryAcquire();
    REQUIRE(failed.has_value());
    failed->Failure();

    zeta::RequestCall call(
        zeta::RequestContext(),
        zeta::RetryPolicy(
            zeta::ExponentialBackoff(zeta::Duration(), zeta::Duration()), 3),
        &breaker);
    int attempts = 0;
    const auto result = call.Run([&](const zeta::RequestContext&) {
        ++attempts;
        return zeta::OkStatus();
    });

    REQUIRE_FALSE(result.ok());
    REQUIRE(result.code() == zeta::StatusCode::kUnavailable);
    REQUIRE(attempts == 0);
}

TEST_CASE("RequestCall: stops when request CPU budget is exhausted",
          "[service][request_call][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget({
        std::numeric_limits<std::size_t>::max(),
        std::numeric_limits<std::size_t>::max(),
        zeta::Duration::Milliseconds(1)});
    zeta::RequestCall call(
        zeta::RequestContext().WithBudget(&budget),
        zeta::RetryPolicy(
            zeta::ExponentialBackoff(zeta::Duration(), zeta::Duration()), 3),
        nullptr, nullptr);

    const auto result = call.Run([](const zeta::RequestContext&) {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        return zeta::OkStatus();
    });

    REQUIRE(result.code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(budget.CpuExceeded());
    REQUIRE(call.budget() == &budget);
}

TEST_CASE("RequestRetry: sleeping operations and backoff do not consume CPU time",
          "[service][retry][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget::Limits limits;
    limits.cpu_time = zeta::Duration::Milliseconds(10);
    zeta::ResourceBudget budget(limits);
    zeta::RequestRetry retry(
        zeta::RequestContext().WithBudget(&budget),
        zeta::RetryPolicy(zeta::ExponentialBackoff(
            zeta::Duration::Milliseconds(20), zeta::Duration::Milliseconds(20)), 2));
    int attempts = 0;
    const auto result = retry.Run([&](const zeta::RequestContext&) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return ++attempts == 1 ? zeta::UnavailableError("try again") : zeta::OkStatus();
    });
    REQUIRE(result.ok());
    REQUIRE(attempts == 2);
    REQUIRE(budget.CpuUsed() < limits.cpu_time);
}

TEST_CASE("RequestCall: zero budget rejects before acquiring backend policies",
          "[service][request_call][budget]") {
    zeta::ResourceBudget::Limits limits;
    limits.cpu_time = zeta::Duration();
    zeta::ResourceBudget budget(limits);
    zeta::ResourceBudget inherited;
    zeta::Bulkhead bulkhead(1);
    auto occupied = bulkhead.TryAcquire();
    REQUIRE(occupied.has_value());
    zeta::CircuitBreaker breaker;
    zeta::RequestCall call(zeta::RequestContext().WithBudget(&inherited),
                           ImmediateRetries(), &breaker, &bulkhead, {}, &budget);
    REQUIRE(call.context().budget() == &budget);
    REQUIRE(call.context().IsDone());
    REQUIRE(call.context().IsCpuExhausted());
    int attempts = 0;
    const auto result = call.Run([&](const zeta::RequestContext&) {
        ++attempts;
        return zeta::OkStatus();
    });
    REQUIRE(result.code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(attempts == 0);
    REQUIRE(breaker.state() == zeta::CircuitBreaker::State::kClosed);
}

TEST_CASE("RequestRetry: explicit budgets propagate to operations and children",
          "[service][retry][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget inherited;
    zeta::ResourceBudget override;
    zeta::RequestRetry retry(zeta::RequestContext().WithBudget(&inherited),
                            ImmediateRetries(), {}, &override);
    REQUIRE(retry.context().budget() == &override);
    const auto result = retry.Run([&](const zeta::RequestContext& ctx) {
        REQUIRE(ctx.budget() == &override);
        REQUIRE(ctx.Child().budget() == &override);
        REQUIRE(ctx.ChildWithTimeout(zeta::Duration::Seconds(1)).budget() == &override);
        return zeta::StatusOr<int>(42);
    });
    REQUIRE(result.ok());
    REQUIRE(result.value() == 42);
    REQUIRE(inherited.CpuUsed() == zeta::Duration());
}

TEST_CASE("RequestRetry: exception exits record CPU and preserve the exception",
          "[service][retry][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget;
    zeta::RequestRetry retry(zeta::RequestContext().WithBudget(&budget), ImmediateRetries());
    REQUIRE_THROWS_AS(retry.Run([](const zeta::RequestContext&) -> zeta::Status {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        throw std::runtime_error("backend exception");
    }), std::runtime_error);
    REQUIRE(budget.CpuUsed() >= zeta::Duration::Milliseconds(2));
    const auto used = budget.CpuUsed();
    REQUIRE(retry.Run([](const zeta::RequestContext&) {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        return zeta::OkStatus();
    }).ok());
    REQUIRE(budget.CpuUsed() >= used + zeta::Duration::Milliseconds(2));
}

TEST_CASE("RequestCall: nested shared budgets charge CPU intervals once",
          "[service][request_call][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget;
    zeta::ResourceBudget other;
    zeta::RequestCall outer(zeta::RequestContext().WithBudget(&budget), ImmediateRetries());
    const auto start = zeta::ThreadCpuClock::Now();
    const auto result = outer.Run([&](const zeta::RequestContext& ctx) {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        // A different budget between two scopes for the original budget must
        // not cause the outer scope to charge the inner CPU interval again.
        zeta::RequestCall middle(ctx, ImmediateRetries(), nullptr, nullptr, {}, &other);
        return middle.Run([&](const zeta::RequestContext&) {
            zeta::RequestCall inner(ctx.Child(), ImmediateRetries());
            return inner.Run([](const zeta::RequestContext&) {
                ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
                return zeta::OkStatus();
            });
        });
    });
    const auto end = zeta::ThreadCpuClock::Now();
    REQUIRE(result.ok());
    REQUIRE(start.has_value());
    REQUIRE(end.has_value());
    REQUIRE(budget.CpuUsed() >= zeta::Duration::Milliseconds(4));
    REQUIRE(budget.CpuUsed() <= *end - *start);
    REQUIRE(other.CpuUsed() >= zeta::Duration::Milliseconds(2));
}

TEST_CASE("RequestRetry: nested admission checkpoints the outer CPU usage",
          "[service][retry][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget::Limits limits;
    limits.cpu_time = zeta::Duration::Milliseconds(1);
    zeta::ResourceBudget budget(limits);
    zeta::RequestRetry outer(zeta::RequestContext().WithBudget(&budget), ImmediateRetries());
    int inner_attempts = 0;
    const auto result = outer.Run([&](const zeta::RequestContext& ctx) {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        zeta::RequestRetry inner(ctx.Child(), ImmediateRetries());
        return inner.Run([&](const zeta::RequestContext&) {
            ++inner_attempts;
            return zeta::OkStatus();
        });
    });
    REQUIRE(result.code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(inner_attempts == 0);
}

TEST_CASE("RequestCall: nested exhausted budgets reject before bulkhead waits",
          "[service][request_call][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget::Limits limits;
    limits.cpu_time = zeta::Duration::Milliseconds(1);
    zeta::ResourceBudget budget(limits);
    zeta::Bulkhead bulkhead(1);
    auto occupied = bulkhead.TryAcquire();
    REQUIRE(occupied.has_value());
    zeta::RequestCall outer(zeta::RequestContext::WithTimeout(
        zeta::Duration::Seconds(2), {}, &budget), ImmediateRetries());
    int inner_attempts = 0;
    const auto result = outer.Run([&](const zeta::RequestContext& ctx) {
        ConsumeThreadCpu(zeta::Duration::Milliseconds(2));
        zeta::RequestCall inner(ctx.Child(), ImmediateRetries(), nullptr, &bulkhead);
        const auto inner_result = inner.Run([&](const zeta::RequestContext&) {
            ++inner_attempts;
            return zeta::OkStatus();
        });
        // Inspect the nested result before the outer scope can mask it with
        // its own exhausted-budget result.
        REQUIRE(inner_result.code() == zeta::StatusCode::kResourceExhausted);
        REQUIRE_FALSE(ctx.IsExpired());
        return inner_result;
    });
    REQUIRE(result.code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(inner_attempts == 0);
}
