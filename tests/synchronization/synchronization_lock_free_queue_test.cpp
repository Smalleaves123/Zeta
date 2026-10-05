#include "zeta/synchronization/lock_free_queue.h"
#include "zeta/memory/resource_budget.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {

struct ThrowingCopyValue {
    ThrowingCopyValue() = default;
    ThrowingCopyValue(const ThrowingCopyValue&) {
        throw std::runtime_error("copy failed");
    }
    ThrowingCopyValue& operator=(const ThrowingCopyValue&) = delete;
    ThrowingCopyValue(ThrowingCopyValue&&) noexcept = default;
    ThrowingCopyValue& operator=(ThrowingCopyValue&&) noexcept = default;
};

struct LargeValue {
    alignas(64) std::byte bytes[64]{};
};

} // namespace

TEST_CASE("LockFreeQueue: provides bounded non-blocking operations",
          "[sync][lock_free_queue]") {
    zeta::LockFreeQueue<int> minimum_queue(1);
    REQUIRE(minimum_queue.Capacity() == 2);
    REQUIRE(minimum_queue.TryPush(1));
    REQUIRE(minimum_queue.TryPush(2));
    REQUIRE_FALSE(minimum_queue.TryPush(3));

    zeta::LockFreeQueue<int> queue(4);

    REQUIRE(queue.Capacity() == 4);
    REQUIRE(queue.TryPush(1));
    REQUIRE(queue.TryPush(2));
    REQUIRE(queue.TryPop().value() == 1);
    REQUIRE(queue.TryPop().value() == 2);
    REQUIRE_FALSE(queue.TryPop().has_value());

    REQUIRE(queue.TryPush(3));
    REQUIRE(queue.TryPush(4));
    REQUIRE(queue.TryPush(5));
    REQUIRE(queue.TryPush(6));
    REQUIRE_FALSE(queue.TryPush(7));
}

TEST_CASE("LockFreeQueue: rejects overflowing cell storage",
          "[sync][lock_free_queue][capacity]") {
    REQUIRE_THROWS_AS(
        (zeta::LockFreeQueue<LargeValue>(
            std::numeric_limits<std::size_t>::max() >> 1)),
        std::invalid_argument);
}

TEST_CASE("LockFreeQueue: transfers values between producer and consumer",
          "[sync][lock_free_queue]") {
    zeta::LockFreeQueue<int> queue(64);
    constexpr int kValueCount = 2000;
    std::atomic<int> consumed{0};
    std::atomic<long long> sum{0};

    std::thread producer([&] {
        for (int value = 1; value <= kValueCount; ++value) {
            while (!queue.TryPush(value)) std::this_thread::yield();
        }
    });
    std::thread consumer([&] {
        while (consumed.load(std::memory_order_relaxed) < kValueCount) {
            if (auto value = queue.TryPop()) {
                sum.fetch_add(*value, std::memory_order_relaxed);
                consumed.fetch_add(1, std::memory_order_relaxed);
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();
    REQUIRE(consumed == kValueCount);
    REQUIRE(sum == static_cast<long long>(kValueCount) *
                         (kValueCount + 1) / 2);
    REQUIRE(queue.Empty());
}

TEST_CASE("LockFreeQueue: propagates throwing lvalue copies",
          "[sync][lock_free_queue][exception]") {
    zeta::LockFreeQueue<ThrowingCopyValue> queue(2);
    ThrowingCopyValue value;

    REQUIRE_THROWS_AS(queue.TryPush(value), std::runtime_error);
    REQUIRE(queue.Empty());
}

TEST_CASE("LockFreeQueue: accounts backing storage and queue items",
          "[sync][queue][budget]") {
    zeta::ResourceBudget budget({std::numeric_limits<std::size_t>::max(), 1,
                                 zeta::Duration::Infinite()});
    {
        zeta::LockFreeQueue<int> queue(1, &budget);
        REQUIRE(budget.MemoryUsed() != 0);
        REQUIRE(queue.TryPush(1));
        REQUIRE_FALSE(queue.TryPush(2));
        REQUIRE(budget.QueueUsed() == 1);
        REQUIRE(queue.TryPop().has_value());
        REQUIRE(budget.QueueUsed() == 0);
    }
    REQUIRE(budget.MemoryUsed() == 0);
}
