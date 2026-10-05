#include "zeta/memory/memory_pool.h"
#include "zeta/memory/object_pool.h"
#include "zeta/memory/resource_budget.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace {

struct PooledValue {
    explicit PooledValue(int value) : value(value) {}
    ~PooledValue() { ++destructions; }

    int value;
    static inline int destructions = 0;
};

} // namespace

TEST_CASE("MemoryPool: reuses aligned fixed-size blocks", "[memory][pool]") {
    zeta::MemoryPool pool(sizeof(std::uint64_t), alignof(std::uint64_t), 2);
    pool.Reserve(3);

    REQUIRE(pool.Capacity() == 4);
    REQUIRE(pool.Available() == 4);

    void* first = pool.Allocate();
    void* second = pool.Allocate();
    REQUIRE(reinterpret_cast<std::uintptr_t>(first) % alignof(std::uint64_t) == 0);
    REQUIRE(reinterpret_cast<std::uintptr_t>(second) % alignof(std::uint64_t) == 0);
    REQUIRE(pool.Size() == 2);

    pool.Deallocate(first);
    REQUIRE(pool.Available() == 3);
    REQUIRE(pool.Allocate() == first);

    pool.Deallocate(second);
    pool.Deallocate(first);
    REQUIRE(pool.Size() == 0);
}

TEST_CASE("MemoryPool: rejects chunk byte overflow", "[memory][pool][capacity]") {
    zeta::MemoryPool pool(sizeof(std::uint64_t), alignof(std::uint64_t),
                          std::numeric_limits<std::size_t>::max());
    REQUIRE_THROWS_AS(pool.Reserve(1), std::bad_alloc);
}

TEST_CASE("ResourceBudget: tracks memory and CPU without overflow",
          "[memory][budget]") {
    zeta::ResourceBudget budget({16, 2, zeta::Duration::Milliseconds(3)});

    REQUIRE(budget.TryReserveMemory(16).ok());
    REQUIRE_FALSE(budget.TryReserveMemory(1).ok());
    budget.ReleaseMemory(64);
    REQUIRE(budget.MemoryUsed() == 0);

    REQUIRE(budget.TryReserveQueue(2).ok());
    REQUIRE_FALSE(budget.TryReserveQueue().ok());
    budget.ReleaseQueue(8);
    REQUIRE(budget.QueueUsed() == 0);

    REQUIRE(budget.RecordCpu(zeta::Duration::Milliseconds(2)));
    REQUIRE_FALSE(budget.RecordCpu(zeta::Duration::Milliseconds(2)));
    REQUIRE(budget.CpuExceeded());
    budget.ResetCpu();
    REQUIRE(budget.CpuUsed() == zeta::Duration());
}

TEST_CASE("MemoryPool: budget accounts chunks and releases on clear",
          "[memory][pool][budget]") {
    zeta::MemoryPool sizing(sizeof(std::uint64_t), alignof(std::uint64_t), 2);
    zeta::ResourceBudget budget({sizing.BlockSize() * 2 - 1, 4,
                                 zeta::Duration::Infinite()});
    zeta::MemoryPool pool(sizeof(std::uint64_t), alignof(std::uint64_t), 2,
                          &budget);

    REQUIRE_FALSE(pool.TryAllocate().ok());
    REQUIRE(budget.MemoryUsed() == 0);

    zeta::ResourceBudget second_budget({sizing.BlockSize() * 2, 4,
                                        zeta::Duration::Infinite()});
    zeta::MemoryPool second(sizeof(std::uint64_t), alignof(std::uint64_t), 2,
                            &second_budget);
    REQUIRE(second.TryAllocate().ok());
    REQUIRE(second_budget.MemoryUsed() == sizing.BlockSize() * 2);
    second.Clear();
    REQUIRE(second_budget.MemoryUsed() == 0);
}

TEST_CASE("ObjectPool: shares memory budget with backing storage",
          "[memory][pool][budget]") {
    zeta::ObjectPool<std::uint64_t> sizing(2);
    zeta::ResourceBudget budget({sizeof(std::uint64_t) * 2, 4,
                                 zeta::Duration::Infinite()});
    zeta::ObjectPool<std::uint64_t> pool(2, &budget);

    auto* value = pool.Create(7);
    REQUIRE(*value == 7);
    REQUIRE(budget.MemoryUsed() == pool.Capacity() * sizeof(std::uint64_t));
    pool.Destroy(value);
    REQUIRE(budget.MemoryUsed() == pool.Capacity() * sizeof(std::uint64_t));
    pool.Clear();
    REQUIRE(budget.MemoryUsed() == 0);
}

TEST_CASE("ObjectPool: constructs and destroys typed values",
          "[memory][pool]") {
    PooledValue::destructions = 0;
    zeta::ObjectPool<PooledValue> pool(2);
    pool.Reserve(3);

    auto* first = pool.Create(7);
    auto* second = pool.Create(9);
    REQUIRE(first->value == 7);
    REQUIRE(second->value == 9);
    REQUIRE(pool.Size() == 2);

    pool.Destroy(first);
    REQUIRE(PooledValue::destructions == 1);
    REQUIRE(pool.Size() == 1);
    pool.Destroy(second);
    REQUIRE(PooledValue::destructions == 2);
    REQUIRE(pool.Size() == 0);
}

TEST_CASE("ObjectPool: destroys live values when the pool is destroyed",
          "[memory][pool]") {
    PooledValue::destructions = 0;
    {
        zeta::ObjectPool<PooledValue> pool(2);
        (void)pool.Create(7);
        (void)pool.Create(9);
        REQUIRE(pool.Size() == 2);
    }
    REQUIRE(PooledValue::destructions == 2);
}

TEST_CASE("ObjectPool: reuses storage and tracking across cycles",
          "[memory][pool]") {
    PooledValue::destructions = 0;
    zeta::ObjectPool<PooledValue> pool(2);
    pool.Reserve(2);

    for (int cycle = 0; cycle != 4; ++cycle) {
        auto* first = pool.Create(cycle);
        auto* second = pool.Create(cycle + 1);
        REQUIRE(pool.Size() == 2);

        pool.Destroy(first);
        pool.Destroy(second);
        REQUIRE(pool.Size() == 0);
        REQUIRE(pool.Available() == pool.Capacity());
    }

    REQUIRE(PooledValue::destructions == 8);
}
