#include "zeta/futures/async_queue.h"
#include "zeta/futures/executor.h"
#include "zeta/futures/task_group.h"
#include "zeta/memory/resource_budget.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <exception>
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
        zeta::AsyncQueue<int> queue;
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
        zeta::AsyncQueue<int> queue;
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
    }
}
