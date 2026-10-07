#include "zeta/synchronization/bounded_queue.h"
#include "zeta/memory/resource_budget.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <limits>
#include <memory>
#include <stdexcept>

TEST_CASE("BoundedQueue: rejects pushes when full", "[sync][queue]") {
    zeta::BoundedQueue<int> queue(2);

    REQUIRE(queue.TryPush(1));
    REQUIRE(queue.TryPush(2));
    REQUIRE(queue.Full());
    REQUIRE_FALSE(queue.TryPush(3));
    REQUIRE(queue.TryPop().value() == 1);
    REQUIRE(queue.TryPush(3));
    REQUIRE(queue.TryPop().value() == 2);
    REQUIRE(queue.TryPop().value() == 3);
    REQUIRE(queue.Empty());
}

TEST_CASE("BoundedQueue: supports move-only values and clearing",
          "[sync][queue]") {
    zeta::BoundedQueue<std::unique_ptr<int>> queue(2);
    REQUIRE(queue.TryPush(std::make_unique<int>(42)));
    REQUIRE(queue.Size() == 1);
    queue.Clear();
    REQUIRE(queue.Empty());
    REQUIRE_FALSE(queue.TryPop().has_value());
}

TEST_CASE("BoundedQueue: releases shared queue-item budget",
          "[sync][queue][budget]") {
    zeta::ResourceBudget budget({std::numeric_limits<std::size_t>::max(), 1,
                                 zeta::Duration::Infinite()});
    {
        zeta::BoundedQueue<int> queue(2, &budget);
        REQUIRE(queue.TryPush(1));
        REQUIRE_FALSE(queue.TryPush(2));
        REQUIRE(budget.QueueUsed() == 1);
        queue.Clear();
        REQUIRE(budget.QueueUsed() == 0);
    }
}

TEST_CASE("BoundedQueue: storage allocations obey the memory budget",
          "[sync][queue][budget][memory]") {
    using Value = std::array<std::byte, 512>;
    zeta::ResourceBudget budget({64 * 1024});
    {
        zeta::BoundedQueue<Value> queue(1024, &budget);
        for (int i = 0; i < 8; ++i) REQUIRE(queue.TryPush(Value{}));
        REQUIRE(budget.MemoryUsed() > 0);
        const auto held = budget.MemoryRemaining();
        REQUIRE(budget.TryReserveMemory(held).ok());
        while (queue.TryPush(Value{})) {}
        REQUIRE_FALSE(queue.Full());
        REQUIRE(budget.QueueUsed() == queue.Size());
        REQUIRE_FALSE(queue.TryPush(Value{}));
        REQUIRE(budget.QueueUsed() == queue.Size());

        budget.ReleaseMemory(held);
        REQUIRE(queue.TryPush(Value{}));
        queue.Clear();
        REQUIRE(budget.QueueUsed() == 0);
    }
    REQUIRE(budget.MemoryUsed() == 0);
}

TEST_CASE("BoundedQueue: throwing moves preserve queue quota",
          "[sync][queue][budget][exception]") {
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
    zeta::BoundedQueue<Value> queue(2, &budget);
    Value value(&fail);
    REQUIRE_THROWS_AS(queue.TryPush(value), std::runtime_error);
    REQUIRE(queue.Empty());
    REQUIRE(budget.QueueUsed() == 0);
    fail = false;
    REQUIRE(queue.TryPush(value));
    fail = true;
    REQUIRE_THROWS_AS(queue.TryPop(), std::runtime_error);
    REQUIRE(queue.Size() == 1);
    REQUIRE(budget.QueueUsed() == 1);
    fail = false;
    REQUIRE(queue.TryPop().has_value());
    REQUIRE(budget.QueueUsed() == 0);
}
