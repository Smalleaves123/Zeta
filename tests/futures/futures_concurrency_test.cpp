#include "zeta/futures/async_queue.h"
#include "zeta/futures/executor.h"
#include "zeta/futures/task_group.h"
#include "zeta/memory/resource_budget.h"
#include "zeta/memory/byte_buffer.h"
#include "zeta/time/clock.h"
#include "zeta/time/thread_cpu_clock.h"
#include "tests/support/manual_executor.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <latch>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

TEST_CASE("CancellationToken: registrations run once and can be reset",
          "[futures][cancellation]") {
    zeta::CancellationSource source;
    auto token = source.GetToken();
    std::atomic<int> calls{0};
    auto registration = token.Register([&] {
        calls.fetch_add(1, std::memory_order_relaxed);
    });

    registration.Reset();
    REQUIRE(source.RequestCancellation());
    REQUIRE_FALSE(source.RequestCancellation());
    REQUIRE(calls.load(std::memory_order_relaxed) == 0);

    (void)token.Register([&] {
        calls.fetch_add(1, std::memory_order_relaxed);
    });
    REQUIRE(calls.load(std::memory_order_relaxed) == 1);
}

TEST_CASE("CancellationToken: immediate callback exceptions are contained",
          "[futures][cancellation][exception]") {
    zeta::CancellationSource source;
    REQUIRE(source.RequestCancellation());

    REQUIRE_NOTHROW((void)source.GetToken().Register([] {
        throw std::runtime_error("callback failed");
    }));
}

TEST_CASE("CancellationRegistration: reset races safely with cancellation",
          "[futures][cancellation][race]") {
    for (int iteration = 0; iteration != 200; ++iteration) {
        zeta::CancellationSource source;
        std::atomic<int> callbacks{0};
        auto registration = source.GetToken().Register([&callbacks] {
            callbacks.fetch_add(1, std::memory_order_relaxed);
        });

        std::thread requester([&source] {
            (void)source.RequestCancellation();
        });
        registration.Reset();
        requester.join();

        REQUIRE(callbacks.load(std::memory_order_relaxed) <= 1);
    }
}

TEST_CASE("ThreadPoolExecutor: runs submitted tasks", "[futures][executor]") {
    zeta::ThreadPoolExecutor executor(2);
    std::atomic<int> completed{0};

    for (int index = 0; index < 8; ++index) {
        executor.Add([&completed] {
            completed.fetch_add(1, std::memory_order_relaxed);
        });
    }
    executor.Shutdown();

    REQUIRE(completed.load(std::memory_order_relaxed) == 8);
    REQUIRE(executor.IsShutdown());
    REQUIRE_THROWS(executor.Add([] {}));
}

TEST_CASE("ThreadPoolExecutor: reports task exceptions to handler",
          "[futures][executor][exception]") {
    std::atomic<int> errors{0};
    std::atomic<bool> saw_runtime_error{false};
    zeta::ThreadPoolExecutor executor(
        1, [&errors, &saw_runtime_error](std::exception_ptr error) {
            if (error == nullptr) return;
            try {
                std::rethrow_exception(error);
            } catch (const std::runtime_error&) {
                saw_runtime_error.store(true, std::memory_order_relaxed);
                errors.fetch_add(1, std::memory_order_relaxed);
            }
        });

    executor.Add([] { throw std::runtime_error("task failed"); });
    executor.Shutdown();
    REQUIRE(saw_runtime_error.load(std::memory_order_relaxed));
    REQUIRE(errors.load(std::memory_order_relaxed) == 1);
}

TEST_CASE("Future: continuation falls back when executor rejects work",
          "[futures][executor]") {
    zeta::ThreadPoolExecutor executor(1);
    executor.Shutdown();
    auto [promise, future] = zeta::makePromiseContract<int>();
    auto next = std::move(future).Via(executor).Then([](int value) {
        return value + 1;
    });

    REQUIRE(promise.SetValue(41).ok());
    auto result = std::move(next).Get();
    REQUIRE(result.ok());
    REQUIRE(result.value() == 42);
}

TEST_CASE("Future: continuation exceptions become downstream errors",
          "[futures][executor][exception]") {
    zeta::ThreadPoolExecutor executor(1);
    auto [promise, future] = zeta::makePromiseContract<int>();
    auto next = std::move(future).Via(executor).Then([](int) -> int {
        throw std::runtime_error("continuation failed");
    });

    REQUIRE(promise.SetValue(1).ok());
    auto result = std::move(next).Get();
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.status().code() == zeta::StatusCode::kInternal);
}

TEST_CASE("TaskGroup: cancels and joins cooperative tasks",
          "[futures][task_group]") {
    zeta::ThreadPoolExecutor executor(2);
    zeta::TaskGroup group(executor);
    std::atomic<bool> started{false};

    REQUIRE(group.Spawn([&](zeta::CancellationToken token) {
        started.store(true, std::memory_order_release);
        while (!token.IsCancellationRequested()) {
            std::this_thread::yield();
        }
    }).ok());

    while (!started.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    group.Cancel();
    REQUIRE(group.Wait().ok());
    REQUIRE(group.IsCancelled());
    REQUIRE(group.PendingTasks() == 0);
}

TEST_CASE("TaskGroup: reports task exceptions", "[futures][task_group]") {
    zeta::InlineExecutor executor;
    zeta::TaskGroup group(executor);

    REQUIRE(group.Spawn([] { throw 1; }).ok());
    REQUIRE_FALSE(group.Wait().ok());
    REQUIRE_FALSE(group.Spawn([] {}).ok());
}

TEST_CASE("TaskGroup: shared budgets bound queued tasks and recover at task start",
          "[futures][task_group][budget]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget({.queue_items = 1});
    zeta_test::ManualExecutor executor;
    zeta::TaskGroup first(executor, &budget);
    zeta::TaskGroup second(executor, &budget);
    bool ran = false;
    REQUIRE(first.Spawn([&] {
        REQUIRE(budget.QueueUsed() == 0);
        REQUIRE(second.Spawn([&] { ran = true; }).ok());
        REQUIRE(budget.QueueUsed() == 1);
    }).ok());
    REQUIRE(budget.QueueUsed() == 1);
    REQUIRE(second.Spawn([] {}).code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(second.PendingTasks() == 0);
    REQUIRE_FALSE(second.IsCancelled());
    executor.RunAll();
    REQUIRE(ran);
    REQUIRE(first.Wait().ok());
    REQUIRE(second.Wait().ok());
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("TaskGroup: discarded tasks finish and release captured resources",
          "[futures][task_group][budget][discard]") {
    zeta::ResourceBudget budget({.memory_bytes = 128, .queue_items = 1});
    zeta_test::ManualExecutor executor;
    zeta::TaskGroup group(executor, &budget);
    bool ran = false;
    zeta::ByteBuffer buffer(32, &budget);
    REQUIRE(group.Spawn([buffer = std::move(buffer), &ran] { ran = true; }).ok());
    REQUIRE(budget.MemoryUsed() > 0);
    REQUIRE(budget.QueueUsed() == 1);
    REQUIRE(group.PendingTasks() == 1);
    executor.Discard();
    REQUIRE_FALSE(ran);
    REQUIRE(group.PendingTasks() == 0);
    REQUIRE(budget.QueueUsed() == 0);
    REQUIRE(budget.MemoryUsed() == 0);
    REQUIRE(group.Wait().code() == zeta::StatusCode::kCancelled);
}

TEST_CASE("TaskGroup: scheduling rejection completes once and rolls back quota",
          "[futures][task_group][budget][exception]") {
    struct RejectExecutor final : zeta::Executor {
        void Add(std::function<void()>) override { throw std::runtime_error("rejected"); }
    } executor;
    zeta::ResourceBudget budget({.queue_items = 1});
    zeta::TaskGroup group(executor, &budget);
    REQUIRE(group.Spawn([] {}).code() == zeta::StatusCode::kInternal);
    REQUIRE(group.PendingTasks() == 0);
    REQUIRE(budget.QueueUsed() == 0);
    REQUIRE(group.Wait().code() == zeta::StatusCode::kInternal);
}

TEST_CASE("TaskGroup: inline completion followed by scheduling failure cannot underflow",
          "[futures][task_group][budget][exception]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    struct RunThenThrowExecutor final : zeta::Executor {
        void Add(std::function<void()> task) override {
            task();
            throw std::runtime_error("after execution");
        }
    } executor;
    zeta::ResourceBudget budget({.queue_items = 1});
    zeta::TaskGroup group(executor, &budget);
    int calls = 0;
    REQUIRE(group.Spawn([&] { ++calls; }).code() == zeta::StatusCode::kInternal);
    REQUIRE(calls == 1);
    REQUIRE(group.PendingTasks() == 0);
    REQUIRE(budget.QueueUsed() == 0);
    REQUIRE(group.Wait().code() == zeta::StatusCode::kInternal);
}

TEST_CASE("TaskGroup: scheduling failure leaves a running task responsible for cleanup",
          "[futures][task_group][budget][exception][concurrency]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    struct StartThenThrowExecutor final : zeta::Executor {
        std::latch entered{1};
        std::latch finish{1};
        std::thread worker;

        ~StartThenThrowExecutor() override {
            if (worker.joinable()) worker.join();
        }

        void Add(std::function<void()> task) override {
            worker = std::thread(std::move(task));
            entered.wait();
            throw std::runtime_error("after starting execution");
        }
    } executor;
    zeta::ResourceBudget budget({.memory_bytes = 128, .queue_items = 1});
    zeta::TaskGroup group(executor, &budget);
    zeta::ByteBuffer buffer(32, &budget);
    const auto status = group.Spawn([buffer = std::move(buffer), &executor] {
        executor.entered.count_down();
        executor.finish.wait();
    });
    const auto pending = group.PendingTasks();
    const auto memory_used = budget.MemoryUsed();
    const auto queue_used = budget.QueueUsed();
    // Unblock before asserting so a failing check cannot strand the worker.
    executor.finish.count_down();
    executor.worker.join();
    REQUIRE(status.code() == zeta::StatusCode::kInternal);
    REQUIRE(pending == 1);
    REQUIRE(memory_used > 0);
    REQUIRE(queue_used == 0);
    REQUIRE(group.Wait().code() == zeta::StatusCode::kInternal);
    REQUIRE(group.PendingTasks() == 0);
    REQUIRE(budget.MemoryUsed() == 0);
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("TaskGroup: completed wrappers release captures before Wait",
          "[futures][task_group][budget][lifetime]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta_test::ManualExecutor executor;
    std::function<void()> retained;
    int calls = 0;
    {
        zeta::ResourceBudget budget({.memory_bytes = 128, .queue_items = 1});
        zeta::TaskGroup group(executor, &budget);
        zeta::ByteBuffer buffer(32, &budget);
        REQUIRE(group.Spawn([buffer = std::move(buffer), &calls] { ++calls; }).ok());
        retained = executor.Take();
        retained();
        REQUIRE(group.Wait().ok());
        REQUIRE(budget.MemoryUsed() == 0);
        REQUIRE(budget.QueueUsed() == 0);
    }
    // Retaining or invoking a completed wrapper cannot read the dead budget.
    retained();
    retained = {};
    REQUIRE(calls == 1);
}

TEST_CASE("TaskGroup: status tasks preserve their error and cancel peers",
          "[futures][task_group][status]") {
    zeta_test::ManualExecutor executor;
    zeta::TaskGroup group(executor);
    bool cancelled = false;
    REQUIRE(group.SpawnStatus([](zeta::CancellationToken) {
        return zeta::UnavailableError("backend failed");
    }).ok());
    REQUIRE(group.Spawn([&](zeta::CancellationToken token) {
        cancelled = token.IsCancellationRequested();
    }).ok());
    executor.RunAll();
    REQUIRE(cancelled);
    REQUIRE(group.Wait().code() == zeta::StatusCode::kUnavailable);
}

TEST_CASE("TaskGroup: zero queue and CPU limits reject before admission",
          "[futures][task_group][budget]") {
    zeta::ResourceBudget::Limits limits;
    SECTION("queue slots") { limits.queue_items = 0; }
    SECTION("CPU time") { limits.cpu_time = zeta::Duration(); }
    zeta::ResourceBudget budget(limits);
    zeta_test::ManualExecutor executor;
    zeta::TaskGroup group(executor, &budget);
    REQUIRE(group.Spawn([] {}).code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(group.PendingTasks() == 0);
    REQUIRE(budget.QueueUsed() == 0);
    REQUIRE(group.Wait().ok());
}

TEST_CASE("TaskGroup: worker CPU time is shared and visible when Wait returns",
          "[futures][task_group][budget][concurrency]") {
    if (!zeta::ThreadCpuClock::Now()) SKIP("Thread CPU clock is unavailable");
    zeta::ResourceBudget budget;
    zeta::ThreadPoolExecutor executor(2);
    zeta::TaskGroup group(executor, &budget);
    for (int i = 0; i < 2; ++i) {
        REQUIRE(group.SpawnStatus([](zeta::CancellationToken) {
            const auto start = zeta::ThreadCpuClock::Now();
            if (!start) return zeta::UnavailableError("clock failed");
            const auto deadline = zeta::Clock::Now() + zeta::Duration::Seconds(5).ToNanoseconds();
            std::atomic<unsigned> work{0};
            for (;;) {
                for (unsigned n = 0; n < 1000; ++n) {
                    work.fetch_add(n, std::memory_order_relaxed);
                }
                const auto now = zeta::ThreadCpuClock::Now();
                if (!now) return zeta::UnavailableError("clock failed");
                if (*now - *start >= zeta::Duration::Milliseconds(2)) return zeta::OkStatus();
                if (zeta::Clock::Now() >= deadline) {
                    return zeta::DeadlineExceededError("CPU test timed out");
                }
            }
        }).ok());
    }
    REQUIRE(group.Wait().ok());
    REQUIRE(group.PendingTasks() == 0);
    REQUIRE(budget.CpuUsed() >= zeta::Duration::Milliseconds(4));
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("AsyncQueue: delivers values and enforces capacity",
          "[futures][async_queue]") {
    zeta::AsyncQueue<int> queue(1);
    REQUIRE(queue.Send(42).ok());
    REQUIRE(queue.TrySend(43).code() == zeta::StatusCode::kResourceExhausted);

    auto result = std::move(queue.Receive()).Get();
    REQUIRE(result.ok());
    REQUIRE(result.value() == 42);
    queue.Close();
    REQUIRE_FALSE(std::move(queue.Receive()).Get().ok());
}

TEST_CASE("AsyncQueue: shares queue-item budget across producers",
          "[futures][async_queue][budget]") {
    zeta::ResourceBudget budget({std::numeric_limits<std::size_t>::max(), 2,
                                 zeta::Duration::Infinite()});
    zeta::AsyncQueue<int> first(0, &budget);
    zeta::AsyncQueue<int> second(0, &budget);

    REQUIRE(first.Send(1).ok());
    REQUIRE(second.Send(2).ok());
    REQUIRE(first.TrySend(3).code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(budget.QueueUsed() == 2);

    REQUIRE(std::move(first.Receive()).Get().ok());
    REQUIRE(budget.QueueUsed() == 1);
    second.Close();
    REQUIRE(budget.QueueUsed() == 1);
    REQUIRE(std::move(second.Receive()).Get().ok());
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("AsyncQueue: pending receivers share quota and release it on every exit",
          "[futures][async_queue][budget]") {
    zeta::ResourceBudget budget({.queue_items = 1});
    {
        zeta::AsyncQueue<int> first(0, &budget);
        zeta::AsyncQueue<int> second(0, &budget);
        const auto baseline = budget.MemoryUsed();
        zeta::CancellationSource source;
        auto pending = first.Receive(source.GetToken());
        REQUIRE(first.PendingReceivers() == 1);
        REQUIRE(budget.QueueUsed() == 1);
        REQUIRE(budget.MemoryUsed() > baseline);
        auto rejected = second.Receive();
        REQUIRE(rejected.IsReady());
        REQUIRE(std::move(rejected).Get().status().code() ==
                zeta::StatusCode::kResourceExhausted);
        REQUIRE(second.PendingReceivers() == 0);
        REQUIRE(budget.QueueUsed() == 1);
        REQUIRE(source.RequestCancellation());
        REQUIRE(pending.IsReady());
        REQUIRE(std::move(pending).Get().status().code() == zeta::StatusCode::kCancelled);
        REQUIRE(budget.QueueUsed() == 0);
        REQUIRE(budget.MemoryUsed() == baseline);

        auto delivered = second.Receive();
        REQUIRE(budget.QueueUsed() == 1);
        REQUIRE(second.Send(42).ok());
        REQUIRE(std::move(delivered).Get().value() == 42);
        REQUIRE(budget.QueueUsed() == 0);
        REQUIRE(budget.MemoryUsed() == baseline);

        auto closing = first.Receive();
        REQUIRE(budget.QueueUsed() == 1);
        first.Close(zeta::UnavailableError("closed"));
        REQUIRE(closing.IsReady());
        REQUIRE(std::move(closing).Get().status().code() == zeta::StatusCode::kUnavailable);
        REQUIRE(budget.QueueUsed() == 0);
        REQUIRE(budget.MemoryUsed() == baseline);
        REQUIRE(second.Send(7).ok());
        REQUIRE(budget.QueueUsed() == 1);
    }
    REQUIRE(budget.QueueUsed() == 0);
    REQUIRE(budget.MemoryUsed() == 0);
}

TEST_CASE("AsyncQueue: zero queue budget rejects buffering and waiting",
          "[futures][async_queue][budget]") {
    zeta::ResourceBudget budget({.queue_items = 0});
    zeta::AsyncQueue<int> queue(0, &budget);
    REQUIRE(queue.Send(1).code() == zeta::StatusCode::kResourceExhausted);
    auto rejected = queue.Receive();
    REQUIRE(rejected.IsReady());
    REQUIRE(std::move(rejected).Get().status().code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(queue.Size() == 0);
    REQUIRE(queue.PendingReceivers() == 0);
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("AsyncQueue: memory exhaustion rejects growth but allows draining",
          "[futures][async_queue][budget][memory]") {
    using Value = std::array<std::byte, 512>;
    zeta::ResourceBudget budget({64 * 1024});
    {
        zeta::AsyncQueue<Value> queue(0, &budget);
        for (int i = 0; i < 8; ++i) REQUIRE(queue.Send(Value{}).ok());
        const auto held = budget.MemoryRemaining();
        REQUIRE(budget.TryReserveMemory(held).ok());
        std::size_t attempts = 0;
        while (attempts < 1024 && queue.TrySend(Value{}).ok()) ++attempts;
        REQUIRE(attempts < 1024);
        REQUIRE(queue.TrySend(Value{}).code() == zeta::StatusCode::kResourceExhausted);
        REQUIRE(budget.QueueUsed() == queue.Size());
        auto ready = queue.Receive();
        REQUIRE(ready.IsReady());
        REQUIRE(std::move(ready).Get().ok());
        REQUIRE(budget.QueueUsed() == queue.Size());
        budget.ReleaseMemory(held);
        REQUIRE(queue.Send(Value{}).ok());
        queue.Close();
        while (queue.TryReceive()) {}
        REQUIRE(budget.QueueUsed() == 0);
    }
    REQUIRE(budget.MemoryUsed() == 0);
}

TEST_CASE("AsyncQueue: failed waiter allocations roll back memory and queue slots",
          "[futures][async_queue][budget][memory]") {
    std::size_t baseline = 0;
    std::size_t waiter_bytes = 0;
    {
        zeta::ResourceBudget sizing;
        zeta::AsyncQueue<int> queue(0, &sizing);
        baseline = sizing.MemoryUsed();
        auto waiting = queue.Receive();
        waiter_bytes = sizing.MemoryUsed() - baseline;
        REQUIRE(waiter_bytes > 0);
        queue.Close();
        REQUIRE(waiting.IsReady());
    }

    SECTION("state construction rejects insufficient memory") {
        zeta::ResourceBudget budget({0});
        REQUIRE_THROWS_AS((zeta::AsyncQueue<int>(0, &budget)), std::bad_alloc);
        REQUIRE(budget.MemoryUsed() == 0);
        REQUIRE(budget.QueueUsed() == 0);
    }
    SECTION("waiter object allocation fails before moving the promise") {
        zeta::ResourceBudget budget({baseline});
        zeta::AsyncQueue<int> queue(0, &budget);
        auto rejected = queue.Receive();
        REQUIRE(rejected.IsReady());
        REQUIRE(std::move(rejected).Get().status().code() ==
                zeta::StatusCode::kResourceExhausted);
        REQUIRE(queue.PendingReceivers() == 0);
        REQUIRE(budget.QueueUsed() == 0);
        REQUIRE(budget.MemoryUsed() == baseline);
    }
    SECTION("list allocation fails after moving the promise into the waiter") {
        zeta::ResourceBudget budget({baseline + waiter_bytes - 1});
        zeta::AsyncQueue<int> queue(0, &budget);
        auto rejected = queue.Receive();
        REQUIRE(rejected.IsReady());
        REQUIRE(std::move(rejected).Get().status().code() ==
                zeta::StatusCode::kResourceExhausted);
        REQUIRE(queue.PendingReceivers() == 0);
        REQUIRE(budget.QueueUsed() == 0);
        REQUIRE(budget.MemoryUsed() == baseline);
    }
}

TEST_CASE("AsyncQueue: releases receiver quota before running continuations",
          "[futures][async_queue][budget][continuation]") {
    zeta::ResourceBudget budget({.queue_items = 1});
    zeta::AsyncQueue<int> first(0, &budget);
    zeta::AsyncQueue<int> second(0, &budget);
    zeta::CancellationSource source;
    auto continuation = std::move(first.Receive(source.GetToken())).ThenTry(
        [&](zeta::StatusOr<int> result) {
            const auto status = second.Send(result.ok() ? result.value() : -1);
            return status.ok();
        });
    SECTION("direct delivery") {
        REQUIRE(first.Send(42).ok());
    }
    SECTION("cancellation") {
        REQUIRE(source.RequestCancellation());
    }
    SECTION("close") {
        first.Close();
    }
    REQUIRE(continuation.IsReady());
    REQUIRE(std::move(continuation).Get().value());
    REQUIRE(budget.QueueUsed() == 1);
    REQUIRE(second.TryReceive().has_value());
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("AsyncQueue: throwing moves preserve buffered item quota",
          "[futures][async_queue][budget][exception]") {
    struct Value {
        explicit Value(bool* fail) : fail(fail) {}
        Value(const Value&) = default;
        Value(Value&& other) : fail(other.fail) {
            if (*fail) throw std::runtime_error("move failed");
        }
        bool* fail;
    };
    zeta::ResourceBudget budget;
    bool fail = true;
    zeta::AsyncQueue<Value> queue(2, &budget);
    Value value(&fail);
    REQUIRE_THROWS_AS(queue.TrySend(value), std::runtime_error);
    REQUIRE(queue.Size() == 0);
    REQUIRE(budget.QueueUsed() == 0);
    fail = false;
    REQUIRE(queue.TrySend(value).ok());
    fail = true;
    REQUIRE_THROWS_AS(queue.TryReceive(), std::runtime_error);
    REQUIRE_THROWS_AS(queue.Receive(), std::runtime_error);
    REQUIRE(queue.Size() == 1);
    REQUIRE(budget.QueueUsed() == 1);
    fail = false;
    REQUIRE(queue.TryReceive().has_value());
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("AsyncQueue: pending receive observes cancellation",
          "[futures][async_queue][cancel]") {
    zeta::AsyncQueue<int> queue;
    zeta::CancellationSource source;
    auto pending = queue.Receive(source.GetToken());
    REQUIRE(queue.PendingReceivers() == 1);

    std::thread canceller([&source] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        (void)source.RequestCancellation();
    });

    auto result = std::move(pending).GetFor(
        std::chrono::seconds(1), source.GetToken());
    canceller.join();
    REQUIRE_FALSE(result.ok());
    REQUIRE(result.status().code() == zeta::StatusCode::kCancelled);
    REQUIRE(queue.PendingReceivers() == 0);
}

TEST_CASE("AsyncQueue: send and cancellation race safely",
          "[futures][async_queue][race]") {
    for (int iteration = 0; iteration != 200; ++iteration) {
        zeta::ResourceBudget budget({.queue_items = 1});
        zeta::AsyncQueue<int> queue(0, &budget);
        zeta::CancellationSource source;
        auto pending = queue.Receive(source.GetToken());
        std::atomic<bool> start{false};

        std::thread sender([&queue, &start, iteration] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            (void)queue.Send(iteration);
        });
        std::thread canceller([&source, &start] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            (void)source.RequestCancellation();
        });
        start.store(true, std::memory_order_release);
        sender.join();
        canceller.join();

        auto result = std::move(pending).Get();
        REQUIRE((result.ok() ||
                 result.status().code() == zeta::StatusCode::kCancelled));
        queue.Close();
        REQUIRE(budget.QueueUsed() == queue.Size());
        (void)queue.TryReceive();
        REQUIRE(budget.QueueUsed() == 0);
    }
}

TEST_CASE("AsyncQueue: removes cancelled waiters in place",
          "[futures][async_queue][cancel][stress]") {
    constexpr std::size_t kWaiters = 128;
    zeta::AsyncQueue<int> queue;
    std::vector<zeta::CancellationSource> sources(kWaiters);
    std::vector<zeta::Future<int>> futures;
    futures.reserve(kWaiters);

    for (std::size_t index = 0; index != kWaiters; ++index) {
        futures.push_back(queue.Receive(sources[index].GetToken()));
    }
    REQUIRE(queue.PendingReceivers() == kWaiters);

    for (std::size_t index = 0; index != kWaiters; index += 2) {
        REQUIRE(sources[index].RequestCancellation());
    }
    REQUIRE(queue.PendingReceivers() == kWaiters / 2);

    for (std::size_t index = 1; index < kWaiters; index += 2) {
        REQUIRE(queue.Send(static_cast<int>(index)).ok());
    }

    for (std::size_t index = 0; index != kWaiters; ++index) {
        auto result = std::move(futures[index]).Get();
        if (index % 2 == 0) {
            REQUIRE_FALSE(result.ok());
            REQUIRE(result.status().code() == zeta::StatusCode::kCancelled);
        } else {
            REQUIRE(result.ok());
            REQUIRE(result.value() == static_cast<int>(index));
        }
    }
}

TEST_CASE("AsyncQueue: close resolves all pending receivers",
          "[futures][async_queue][close]") {
    constexpr std::size_t kWaiters = 64;
    zeta::AsyncQueue<int> queue;
    std::vector<zeta::Future<int>> futures;
    futures.reserve(kWaiters);

    for (std::size_t index = 0; index != kWaiters; ++index) {
        futures.push_back(queue.Receive());
    }
    REQUIRE(queue.PendingReceivers() == kWaiters);

    queue.Close(zeta::UnavailableError("producer stopped"));
    REQUIRE(queue.IsClosed());
    REQUIRE(queue.PendingReceivers() == 0);

    for (auto& future : futures) {
        auto result = std::move(future).Get();
        REQUIRE_FALSE(result.ok());
        REQUIRE(result.status().code() == zeta::StatusCode::kUnavailable);
        REQUIRE(result.status().message() == "producer stopped");
    }
}

TEST_CASE("AsyncQueue: close preserves buffered values",
          "[futures][async_queue][close][buffer]") {
    zeta::AsyncQueue<int> queue(2);
    REQUIRE(queue.Send(7).ok());
    REQUIRE(queue.Send(8).ok());

    queue.Close(zeta::CancelledError("done"));
    REQUIRE(queue.IsClosed());
    REQUIRE(queue.Size() == 2);

    auto first = std::move(queue.Receive()).Get();
    auto second = std::move(queue.Receive()).Get();
    REQUIRE(first.ok());
    REQUIRE(second.ok());
    REQUIRE(first.value() == 7);
    REQUIRE(second.value() == 8);

    auto closed = std::move(queue.Receive()).Get();
    REQUIRE_FALSE(closed.ok());
    REQUIRE(closed.status().code() == zeta::StatusCode::kCancelled);
    REQUIRE(queue.Size() == 0);
}

TEST_CASE("AsyncQueue: send close and cancellation race resolves once",
          "[futures][async_queue][race][stress]") {
    for (int iteration = 0; iteration != 200; ++iteration) {
        zeta::ResourceBudget budget({.queue_items = 1});
        zeta::AsyncQueue<int> queue(0, &budget);
        zeta::CancellationSource source;
        auto pending = queue.Receive(source.GetToken());
        std::atomic<bool> start{false};

        std::thread sender([&queue, &start, iteration] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            (void)queue.Send(iteration);
        });
        std::thread canceller([&source, &start] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            (void)source.RequestCancellation();
        });
        std::thread closer([&queue, &start] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            queue.Close(zeta::UnavailableError("closed concurrently"));
        });

        start.store(true, std::memory_order_release);
        sender.join();
        canceller.join();
        closer.join();

        auto result = std::move(pending).Get();
        if (result.ok()) {
            REQUIRE(result.value() == iteration);
        } else {
            REQUIRE((result.status().code() == zeta::StatusCode::kCancelled ||
                     result.status().code() == zeta::StatusCode::kUnavailable));
        }
        REQUIRE(queue.PendingReceivers() == 0);
        REQUIRE(budget.QueueUsed() == queue.Size());
        (void)queue.TryReceive();
        REQUIRE(budget.QueueUsed() == 0);
    }
}
