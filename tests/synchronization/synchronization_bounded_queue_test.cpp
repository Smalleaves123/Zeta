#include "zeta/synchronization/bounded_queue.h"
#include "zeta/memory/resource_budget.h"

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <memory>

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
