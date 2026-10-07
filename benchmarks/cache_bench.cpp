#include "zeta/container/lfu_cache.h"
#include "zeta/container/lru_cache.h"

#include <benchmark/benchmark.h>

#include <cstddef>

namespace {

template <typename Cache>
void Populate(Cache& cache, std::size_t capacity) {
    for (std::size_t key = 0; key != capacity; ++key) {
        cache.Put(key, key * 2);
    }
}

static void BM_LruHotHit(benchmark::State& state) {
    const auto capacity = static_cast<std::size_t>(state.range(0));
    zeta::LruCache<std::size_t, std::size_t> cache(capacity);
    Populate(cache, capacity);
    const auto hot_key = capacity / 2;

    for (auto _ : state) {
        benchmark::DoNotOptimize(cache.Find(hot_key));
    }
    state.SetItemsProcessed(state.iterations());
}

static void BM_LfuHotHit(benchmark::State& state) {
    const auto capacity = static_cast<std::size_t>(state.range(0));
    zeta::LfuCache<std::size_t, std::size_t> cache(capacity);
    Populate(cache, capacity);
    const auto hot_key = capacity / 2;

    for (auto _ : state) {
        benchmark::DoNotOptimize(cache.Find(hot_key));
    }
    state.SetItemsProcessed(state.iterations());
}

template <typename Cache>
void RunPutEvict(benchmark::State& state) {
    const auto capacity = static_cast<std::size_t>(state.range(0));
    const auto operations = capacity * 8;
    Cache cache(capacity);
    Populate(cache, capacity);
    auto next_key = capacity;

    for (auto _ : state) {
        for (std::size_t index = 0; index != operations; ++index) {
            const auto key = next_key++;
            benchmark::DoNotOptimize(cache.Put(key, key * 2));
        }
        benchmark::DoNotOptimize(cache.size());
    }
    state.SetItemsProcessed(
        state.iterations() * static_cast<benchmark::IterationCount>(operations));
}

static void BM_LruPutEvict(benchmark::State& state) {
    RunPutEvict<zeta::LruCache<std::size_t, std::size_t>>(state);
}

static void BM_LfuPutEvict(benchmark::State& state) {
    RunPutEvict<zeta::LfuCache<std::size_t, std::size_t>>(state);
}

}  // namespace

BENCHMARK(BM_LruHotHit)->Arg(16)->Arg(128)->Arg(1024);
BENCHMARK(BM_LfuHotHit)->Arg(16)->Arg(128)->Arg(1024);
BENCHMARK(BM_LruPutEvict)->Arg(16)->Arg(128)->Arg(1024);
BENCHMARK(BM_LfuPutEvict)->Arg(16)->Arg(128)->Arg(1024);

BENCHMARK_MAIN();
