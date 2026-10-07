#include "zeta/synchronization/channel.h"
#include "zeta/memory/resource_budget.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>

TEST_CASE("Channel: sends and receives values", "[sync][channel]") {
    zeta::Channel<int> channel;

    REQUIRE(channel.Send(42));
    REQUIRE(channel.Size() == 1);
    REQUIRE(channel.TryReceive().value() == 42);
    REQUIRE(channel.Size() == 0);

    channel.Close();
    REQUIRE_FALSE(channel.Send(7));
    REQUIRE_FALSE(channel.TryReceive().has_value());
}

TEST_CASE("Channel: supports move-only values", "[sync][channel]") {
    zeta::Channel<std::unique_ptr<int>> channel;
    auto value = std::make_unique<int>(42);

    REQUIRE(channel.Send(std::move(value)));
    REQUIRE(value == nullptr);

    auto received = channel.Receive();
    REQUIRE(received.has_value());
    REQUIRE(**received == 42);
}

TEST_CASE("Channel: bounded sends fail without blocking when full",
          "[sync][channel]") {
    zeta::Channel<int> channel(1);

    REQUIRE(channel.TrySend(1));
    REQUIRE_FALSE(channel.TrySend(2));
    REQUIRE(channel.TryReceive().value() == 1);
    REQUIRE(channel.TrySend(2));
}

TEST_CASE("Channel: close wakes receivers and drains queued values",
          "[sync][channel]") {
    zeta::Channel<int> draining(1);
    REQUIRE(draining.TrySend(1));
    draining.Close();
    REQUIRE(draining.Receive().value() == 1);
    REQUIRE_FALSE(draining.Receive().has_value());

    zeta::Channel<int> channel(1);
    std::promise<bool> receiver_returned;
    auto receiver_result = receiver_returned.get_future();

    std::thread receiver([&] {
        receiver_returned.set_value(!channel.Receive().has_value());
    });

    channel.Close();
    receiver.join();
    REQUIRE(receiver_result.get());
    REQUIRE(channel.IsClosed());
    REQUIRE_FALSE(channel.Receive().has_value());

    REQUIRE(channel.TrySend(1) == false);
}

TEST_CASE("Channel: enforces shared queue-item budget",
          "[sync][channel][budget]") {
    zeta::ResourceBudget budget({std::numeric_limits<std::size_t>::max(), 2,
                                 zeta::Duration::Infinite()});
    zeta::Channel<int> channel(0, &budget);

    REQUIRE(channel.TrySend(1));
    REQUIRE(channel.TrySend(2));
    REQUIRE_FALSE(channel.TrySend(3));
    REQUIRE(budget.QueueUsed() == 2);
    REQUIRE(channel.TryReceive().has_value());
    REQUIRE(budget.QueueUsed() == 1);
    channel.Close();
    REQUIRE(channel.TryReceive().has_value());
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("Channel: memory exhaustion rejects storage growth and preserves quota",
          "[sync][channel][budget][memory]") {
    using Value = std::array<std::byte, 512>;
    zeta::ResourceBudget budget({64 * 1024});
    {
        zeta::Channel<Value> channel(0, &budget);
        for (int i = 0; i < 8; ++i) REQUIRE(channel.TrySend(Value{}));
        REQUIRE(budget.MemoryUsed() > 0);
        const auto held = budget.MemoryRemaining();
        REQUIRE(budget.TryReserveMemory(held).ok());
        // The remaining allocated tail space can still accept values.
        std::size_t attempts = 0;
        while (attempts < 1024 && channel.TrySend(Value{})) ++attempts;
        REQUIRE(attempts < 1024);
        REQUIRE_FALSE(channel.Send(Value{}));
        REQUIRE(budget.QueueUsed() == channel.Size());

        budget.ReleaseMemory(held);
        REQUIRE(channel.Send(Value{}));
        channel.Close();
        REQUIRE(budget.QueueUsed() == channel.Size());
        while (channel.TryReceive()) {}
        REQUIRE(budget.QueueUsed() == 0);
    }
    REQUIRE(budget.MemoryUsed() == 0);
}

TEST_CASE("Channel: throwing moves preserve queue quota",
          "[sync][channel][budget][exception]") {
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
    zeta::Channel<Value> channel(0, &budget);
    Value value(&fail);
    REQUIRE_THROWS_AS(channel.TrySend(value), std::runtime_error);
    REQUIRE_THROWS_AS(channel.Send(value), std::runtime_error);
    REQUIRE(budget.QueueUsed() == 0);
    fail = false;
    REQUIRE(channel.TrySend(value));
    fail = true;
    REQUIRE_THROWS_AS(channel.TryReceive(), std::runtime_error);
    REQUIRE_THROWS_AS(channel.Receive(), std::runtime_error);
    REQUIRE(channel.Size() == 1);
    REQUIRE(budget.QueueUsed() == 1);
    fail = false;
    REQUIRE(channel.Receive().has_value());
    REQUIRE(budget.QueueUsed() == 0);
}

TEST_CASE("Channel: failed blocking sends wake other senders for available capacity",
          "[sync][channel][budget][exception][blocking]") {
    struct Value {
        explicit Value(int* failure) : failure(failure) {}
        Value(Value&& other) : failure(other.failure) {
            if (*failure == 1) throw std::bad_alloc();
            if (*failure == 2) throw std::runtime_error("move failed");
        }
        int* failure;
    };
    int failure = 0;
    SECTION("allocation failure") { failure = 1; }
    SECTION("value construction failure") { failure = 2; }
    int success = 0;
    zeta::ResourceBudget budget({.queue_items = 1});
    zeta::Channel<Value> channel(1, &budget);
    REQUIRE(channel.Send(Value(&success)));
    std::promise<void> started[2];
    std::future<bool> senders[2];
    for (int i = 0; i < 2; ++i) {
        auto ready = started[i].get_future();
        senders[i] = std::async(std::launch::async, [&, i] {
            started[i].set_value();
            try {
                return channel.Send(Value(&failure));
            } catch (const std::runtime_error&) {
                return false;
            }
        });
        ready.wait();
    }
    // Let both senders encounter the full channel before releasing its slot.
    for (auto& sender : senders) {
        CHECK(sender.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout);
    }
    const auto received = channel.Receive();
    bool completed[2];
    for (int i = 0; i < 2; ++i) {
        completed[i] = senders[i].wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    }
    // Close before asserting so a regression cannot leave threads blocked.
    channel.Close();
    for (int i = 0; i < 2; ++i) {
        CHECK_FALSE(senders[i].get());
        CHECK(completed[i]);
    }
    REQUIRE(received.has_value());
    REQUIRE(channel.Size() == 0);
    REQUIRE(budget.QueueUsed() == 0);
}
