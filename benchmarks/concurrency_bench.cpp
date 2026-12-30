#include "zeta/futures/async_queue.h"
#include "zeta/service/circuit_breaker.h"
#include "zeta/synchronization/bounded_queue.h"
#include "zeta/synchronization/channel.h"
#include "zeta/synchronization/lock_free_queue.h"
#include "zeta/synchronization/once.h"

#include <benchmark/benchmark.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kProducerCount = 4;
constexpr std::size_t kConsumerCount = 4;

static void BM_CircuitBreakerIgnore(benchmark::State& state) {
    zeta::CircuitBreaker breaker;
    for (auto _ : state) {
        auto permit = breaker.TryAcquire();
        permit->Ignore();
        benchmark::ClobberMemory();
    }
}

static void BM_CircuitBreakerHalfOpenIgnore(benchmark::State& state) {
    zeta::CircuitBreaker breaker({
        .failure_threshold = 1,
        .open_duration = zeta::Duration(),
    });
    auto failure = breaker.TryAcquire();
    failure->Failure();
    for (auto _ : state) {
        auto permit = breaker.TryAcquire();
        if (!permit.has_value() || permit->state() != zeta::CircuitBreaker::State::kHalfOpen) {
            state.SkipWithError("ignored probe did not release half-open admission");
            return;
        }
        permit->Ignore();
        benchmark::ClobberMemory();
    }
}

static void BM_CallOnceCompleted(benchmark::State& state) {
    zeta::OnceFlag flag;
    zeta::CallOnce(flag, [] {});
    for (auto _ : state) {
        zeta::CallOnce(flag, [] {});
        benchmark::ClobberMemory();
    }
}

static void BM_StdCallOnceCompleted(benchmark::State& state) {
    std::once_flag flag;
    std::call_once(flag, [] {});
    for (auto _ : state) {
        std::call_once(flag, [] {});
        benchmark::ClobberMemory();
    }
}

template <typename Flag, typename Call>
void OnceRetryBenchmark(benchmark::State& state, Call call) {
    for (auto _ : state) {
        Flag flag;
        try {
            call(flag, [] { throw 1; });
        } catch (int) {}
        int initialized = 0;
        call(flag, [&] { initialized = 42; });
        if (initialized != 42) {
            state.SkipWithError("initialization was not retried");
            return;
        }
        benchmark::DoNotOptimize(initialized);
    }
}

static void BM_CallOnceRetry(benchmark::State& state) {
    OnceRetryBenchmark<zeta::OnceFlag>(state, [](auto& flag, auto fn) {
        zeta::CallOnce(flag, std::move(fn));
    });
}

static void BM_StdCallOnceRetry(benchmark::State& state) {
    OnceRetryBenchmark<std::once_flag>(state, [](auto& flag, auto fn) {
        std::call_once(flag, std::move(fn));
    });
}

static void BM_LockFreeQueueSpsc(benchmark::State& state) {
    const auto count = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        zeta::LockFreeQueue<std::size_t> queue(count);
        std::atomic<std::size_t> sum{0};

        std::thread producer([&] {
            for (std::size_t value = 0; value != count; ++value) {
                while (!queue.TryPush(value)) std::this_thread::yield();
            }
        });
        std::thread consumer([&] {
            for (std::size_t index = 0; index != count; ++index) {
                for (;;) {
                    if (auto value = queue.TryPop()) {
                        sum.fetch_add(*value, std::memory_order_relaxed);
                        break;
                    }
                    std::this_thread::yield();
                }
            }
        });

        producer.join();
        consumer.join();
        benchmark::DoNotOptimize(sum.load(std::memory_order_relaxed));
    }
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

static void BM_LockFreeQueueMpmc(benchmark::State& state) {
    const auto per_producer = static_cast<std::size_t>(state.range(0));
    const auto total = per_producer * kProducerCount;
    for (auto _ : state) {
        zeta::LockFreeQueue<std::size_t> queue(256);
        std::atomic<std::size_t> consumed{0};
        std::atomic<std::size_t> sum{0};
        std::thread producers[kProducerCount];
        std::thread consumers[kConsumerCount];

        for (std::size_t producer = 0; producer != kProducerCount; ++producer) {
            producers[producer] = std::thread([&, producer] {
                const auto first = producer * per_producer;
                for (std::size_t index = 0; index != per_producer; ++index) {
                    const auto value = first + index;
                    while (!queue.TryPush(value)) std::this_thread::yield();
                }
            });
        }
        for (std::size_t consumer = 0; consumer != kConsumerCount; ++consumer) {
            consumers[consumer] = std::thread([&] {
                for (;;) {
                    if (consumed.load(std::memory_order_relaxed) >= total) break;
                    if (auto value = queue.TryPop()) {
                        sum.fetch_add(*value, std::memory_order_relaxed);
                        consumed.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        std::this_thread::yield();
                    }
                }
            });
        }

        for (auto& producer : producers) producer.join();
        for (auto& consumer : consumers) consumer.join();
        benchmark::DoNotOptimize(sum.load(std::memory_order_relaxed));
    }
    state.SetItemsProcessed(
        state.iterations() * static_cast<std::int64_t>(total));
}

static void BM_BoundedQueueMpmc(benchmark::State& state) {
    const auto per_producer = static_cast<std::size_t>(state.range(0));
    const auto total = per_producer * kProducerCount;
    for (auto _ : state) {
        zeta::BoundedQueue<std::size_t> queue(256);
        std::atomic<std::size_t> consumed{0};
        std::atomic<std::size_t> sum{0};
        std::thread producers[kProducerCount];
        std::thread consumers[kConsumerCount];

        for (std::size_t producer = 0; producer != kProducerCount; ++producer) {
            producers[producer] = std::thread([&, producer] {
                const auto first = producer * per_producer;
                for (std::size_t index = 0; index != per_producer; ++index) {
                    const auto value = first + index;
                    while (!queue.TryPush(value)) std::this_thread::yield();
                }
            });
        }
        for (std::size_t consumer = 0; consumer != kConsumerCount; ++consumer) {
            consumers[consumer] = std::thread([&] {
                for (;;) {
                    if (consumed.load(std::memory_order_relaxed) >= total) break;
                    if (auto value = queue.TryPop()) {
                        sum.fetch_add(*value, std::memory_order_relaxed);
                        consumed.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        std::this_thread::yield();
                    }
                }
            });
        }

        for (auto& producer : producers) producer.join();
        for (auto& consumer : consumers) consumer.join();
        benchmark::DoNotOptimize(sum.load(std::memory_order_relaxed));
    }
    state.SetItemsProcessed(
        state.iterations() * static_cast<std::int64_t>(total));
}

static void BM_ChannelBlockingSpsc(benchmark::State& state) {
    const auto count = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        zeta::Channel<std::size_t> channel(64);
        std::atomic<std::size_t> sum{0};
        std::thread producer([&] {
            for (std::size_t value = 0; value != count; ++value) {
                benchmark::DoNotOptimize(channel.Send(value));
            }
            channel.Close();
        });
        std::thread consumer([&] {
            while (auto value = channel.Receive()) {
                sum.fetch_add(*value, std::memory_order_relaxed);
            }
        });

        producer.join();
        consumer.join();
        benchmark::DoNotOptimize(sum.load(std::memory_order_relaxed));
    }
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

static void BM_ChannelCloseDrain(benchmark::State& state) {
    const auto count = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        zeta::Channel<std::size_t> channel(count);
        for (std::size_t value = 0; value != count; ++value) {
            benchmark::DoNotOptimize(channel.TrySend(value));
        }
        channel.Close();

        std::size_t drained = 0;
        while (channel.Receive()) ++drained;
        benchmark::DoNotOptimize(drained);
    }
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

static void BM_AsyncQueuePendingReceive(benchmark::State& state) {
    const auto capacity = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        zeta::AsyncQueue<int> queue(capacity);
        auto future = queue.Receive();
        benchmark::DoNotOptimize(queue.Send(42));
        auto result = std::move(future).Get();
        benchmark::DoNotOptimize(result.ok());
    }
    state.SetItemsProcessed(state.iterations());
}

static void BM_AsyncQueueCancellationRace(benchmark::State& state) {
    for (auto _ : state) {
        zeta::AsyncQueue<int> queue;
        zeta::CancellationSource source;
        auto future = queue.Receive(source.GetToken());
        std::thread canceller([&source] {
            (void)source.RequestCancellation();
        });
        canceller.join();
        auto result = std::move(future).Get();
        benchmark::DoNotOptimize(result.ok());
    }
    state.SetItemsProcessed(state.iterations());
}

static void BM_AsyncQueueCancelMany(benchmark::State& state) {
    const auto count = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        zeta::AsyncQueue<int> queue;
        std::vector<zeta::CancellationSource> sources(count);
        std::vector<zeta::Future<int>> futures;
        futures.reserve(count);
        for (std::size_t index = 0; index != count; ++index) {
            futures.push_back(queue.Receive(sources[index].GetToken()));
        }
        for (auto& source : sources) {
            benchmark::DoNotOptimize(source.RequestCancellation());
        }
        for (auto& future : futures) {
            benchmark::DoNotOptimize(std::move(future).Get().ok());
        }
    }
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

static void BM_AsyncQueueBuffered(benchmark::State& state) {
    const auto capacity = static_cast<std::size_t>(state.range(0));
    constexpr std::size_t kOperations = 64;
    for (auto _ : state) {
        zeta::AsyncQueue<int> queue(capacity);
        for (std::size_t index = 0; index != kOperations; ++index) {
            benchmark::DoNotOptimize(queue.Send(static_cast<int>(index)));
            auto value = queue.TryReceive();
            benchmark::DoNotOptimize(value.has_value());
        }
    }
    state.SetItemsProcessed(state.iterations() * kOperations);
}

}  // namespace

BENCHMARK(BM_LockFreeQueueSpsc)->Arg(64)->Arg(1024);
BENCHMARK(BM_CircuitBreakerIgnore);
BENCHMARK(BM_CircuitBreakerHalfOpenIgnore);
BENCHMARK(BM_CallOnceCompleted);
BENCHMARK(BM_StdCallOnceCompleted);
BENCHMARK(BM_CallOnceRetry);
BENCHMARK(BM_StdCallOnceRetry);
BENCHMARK(BM_LockFreeQueueMpmc)->Arg(64)->Arg(256);
BENCHMARK(BM_BoundedQueueMpmc)->Arg(64)->Arg(256);
BENCHMARK(BM_ChannelBlockingSpsc)->Arg(64)->Arg(1024);
BENCHMARK(BM_ChannelCloseDrain)->Arg(64)->Arg(1024);
BENCHMARK(BM_AsyncQueuePendingReceive)->Arg(0)->Arg(64);
BENCHMARK(BM_AsyncQueueCancellationRace);
BENCHMARK(BM_AsyncQueueCancelMany)->Arg(64)->Arg(256)->Arg(1024);
BENCHMARK(BM_AsyncQueueBuffered)->Arg(0)->Arg(1)->Arg(64);

BENCHMARK_MAIN();
