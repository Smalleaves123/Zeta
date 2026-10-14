#include "zeta/synchronization/once.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <latch>
#include <stdexcept>
#include <thread>
#include <vector>

TEST_CASE("once: calls function exactly once", "[sync][once]") {
    zeta::OnceFlag flag;
    int count = 0;

    std::vector<std::thread> threads;
    for (int i = 0; i < 10; ++i) {
        threads.emplace_back([&] {
            zeta::CallOnce(flag, [&] { ++count; });
        });
    }
    for (auto& t : threads) t.join();

    REQUIRE(count == 1);
}

TEST_CASE("once: already called returns quickly", "[sync][once]") {
    zeta::OnceFlag flag;
    zeta::CallOnce(flag, [] {});

    // Second call should be a no-op (fast path).
    int count = 0;
    zeta::CallOnce(flag, [&] { ++count; });
    REQUIRE(count == 0);
}

TEST_CASE("once: two separate flags", "[sync][once]") {
    zeta::OnceFlag a;
    zeta::OnceFlag b;
    int count = 0;

    zeta::CallOnce(a, [&] { ++count; });
    REQUIRE(count == 1);

    zeta::CallOnce(b, [&] { ++count; });
    REQUIRE(count == 2);
}

TEST_CASE("once: exceptions allow retry until initialization succeeds", "[sync][once][exception]") {
    zeta::OnceFlag flag;
    int attempts = 0;
    int initialized = 0;

    auto fn = [&] {
        ++attempts;
        if (attempts < 3) throw std::runtime_error("init failed");
        initialized = 42;
    };

    REQUIRE_THROWS_AS(zeta::CallOnce(flag, fn), std::runtime_error);
    REQUIRE_THROWS_AS(zeta::CallOnce(flag, fn), std::runtime_error);
    REQUIRE_NOTHROW(zeta::CallOnce(flag, fn));
    REQUIRE(attempts == 3);
    REQUIRE(initialized == 42);
    zeta::CallOnce(flag, [&] { ++attempts; });
    REQUIRE(attempts == 3);
}

TEST_CASE("once: concurrent callers retry failures and observe published data",
          "[sync][once][exception][concurrency]") {
    constexpr int kCallers = 10;
    zeta::OnceFlag flag;
    std::latch ready(kCallers);
    std::latch start(1);
    int attempts = 0;
    int initialized = 0;
    std::atomic<int> failures{0};
    std::atomic<int> successful_returns{0};
    std::atomic<int> invalid_reads{0};
    std::vector<std::jthread> threads;
    for (int i = 0; i < kCallers; ++i) {
        threads.emplace_back([&] {
            ready.count_down();
            start.wait();
            try {
                zeta::CallOnce(flag, [&] {
                    if (++attempts <= 3) throw std::runtime_error("init failed");
                    initialized = 42;
                });
                if (initialized != 42) ++invalid_reads;
                ++successful_returns;
            } catch (const std::runtime_error&) {
                ++failures;
            }
        });
    }
    ready.wait();
    start.count_down();
    for (auto& thread : threads) thread.join();
    REQUIRE(attempts == 4);
    REQUIRE(failures.load() == 3);
    REQUIRE(successful_returns.load() == kCallers - 3);
    REQUIRE(invalid_reads.load() == 0);
    REQUIRE(initialized == 42);
}

TEST_CASE("once: forwards an rvalue callable and supports noexcept initialization",
          "[sync][once]") {
    struct RvalueInitializer {
        int* value;
        void operator()() && noexcept { *value = 42; }
    };
    zeta::OnceFlag flag;
    int initialized = 0;
    zeta::CallOnce(flag, RvalueInitializer{&initialized});
    REQUIRE(initialized == 42);
    zeta::CallOnce(flag, []() noexcept {});
    REQUIRE(initialized == 42);
}
