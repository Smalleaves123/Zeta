#include "zeta/time/clock.h"
#include "zeta/time/thread_cpu_clock.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <limits>
#include <thread>

using namespace zeta;

TEST_CASE("thread_cpu_clock: measures work and excludes sleep", "[clock][cpu]") {
    const auto start = ThreadCpuClock::Now();
    if (!start.has_value()) SKIP("Thread CPU clock is unavailable");
    REQUIRE(*start >= Duration());
    std::atomic<unsigned> work{0};
    auto end = start;
    const auto deadline = Clock::Now() + Duration::Seconds(5).ToNanoseconds();
    do {
        for (unsigned i = 0; i < 1000; ++i) {
            work.fetch_add(i, std::memory_order_relaxed);
        }
        end = ThreadCpuClock::Now();
        REQUIRE(end.has_value());
        REQUIRE(Clock::Now() < deadline);
    } while (*end - *start < Duration::Milliseconds(2));
    REQUIRE(*end >= *start);

    const auto wall_start = Clock::Now();
    const auto sleep_start = ThreadCpuClock::Now();
    Clock::SleepFor(Duration::Milliseconds(50));
    const auto sleep_end = ThreadCpuClock::Now();
    REQUIRE(sleep_start.has_value());
    REQUIRE(sleep_end.has_value());
    const auto wall_elapsed = Clock::Between(wall_start, Clock::Now());
    REQUIRE(*sleep_end >= *sleep_start);
    REQUIRE(*sleep_end - *sleep_start < wall_elapsed / 2);
}

// ═══════════════════════════════════════════════════════════════════════
// Clock (monotonic)
// ═══════════════════════════════════════════════════════════════════════

TEST_CASE("clock: Now returns increasing values", "[clock][monotonic]") {
    auto t1 = zeta::Clock::Now();
    auto t2 = zeta::Clock::Now();
    REQUIRE(t2 >= t1);
}

TEST_CASE("clock: Between computes positive duration", "[clock][monotonic]") {
    auto t1 = zeta::Clock::Now();
    // Busy-wait a tiny bit.
    std::atomic<int> x{0};
    for (int i = 0; i < 100000; ++i) {
        x.fetch_add(i, std::memory_order_relaxed);
    }
    (void)x;
    auto t2 = zeta::Clock::Now();

    Duration d = zeta::Clock::Between(t1, t2);
    REQUIRE(d.ToNanoseconds() >= 0);
}

TEST_CASE("clock: ToDuration is reversible", "[clock][monotonic]") {
    auto now = zeta::Clock::Now();
    Duration d = zeta::Clock::ToDuration(now);
    REQUIRE(d.ToRaw() == now);
}

TEST_CASE("clock: Between saturates integer overflow", "[clock][extreme]") {
    const auto max = std::numeric_limits<zeta::Clock::time_point>::max();
    const auto min = std::numeric_limits<zeta::Clock::time_point>::min();

    REQUIRE(zeta::Clock::Between(-1, max) == zeta::Duration::Infinite());
    REQUIRE(zeta::Clock::Between(1, min) == zeta::Duration::NegativeInfinite());
}

TEST_CASE("clock: sleep between gives measurable duration", "[clock][monotonic]") {
    auto t1 = zeta::Clock::Now();
    zeta::Clock::SleepFor(Duration::Milliseconds(10));
    auto t2 = zeta::Clock::Now();

    Duration d = zeta::Clock::Between(t1, t2);
    REQUIRE(d.ToNanoseconds() > 0);
}

TEST_CASE("clock: SleepUntil reaches target", "[clock][monotonic]") {
    auto t1 = zeta::Clock::Now();
    auto target = t1 + Duration::Milliseconds(5).ToNanoseconds();
    zeta::Clock::SleepUntil(target);
    auto t2 = zeta::Clock::Now();
    REQUIRE(t2 >= target);
}

// ═══════════════════════════════════════════════════════════════════════
// RealClock (wall-clock)
// ═══════════════════════════════════════════════════════════════════════

TEST_CASE("real_clock: Now is reasonable", "[clock][wall]") {
    auto t = zeta::RealClock::Now();
    // Should be > year 2020 (roughly 50 years * nanoseconds per year)
    int64_t ns_2020 = 50LL * 365 * 24 * 3600 * 1'000'000'000LL;
    REQUIRE(t > ns_2020);
}

TEST_CASE("real_clock: ToDuration round-trip", "[clock][wall]") {
    auto now = zeta::RealClock::Now();
    Duration d = zeta::RealClock::ToDuration(now);
    REQUIRE(d.ToRaw() == now);
}

TEST_CASE("real_clock: SleepUntil returns after deadline", "[clock][wall]") {
    auto start = zeta::RealClock::Now();
    auto target = start + Duration::Milliseconds(5).ToNanoseconds();
    zeta::RealClock::SleepUntil(target);
    auto end = zeta::RealClock::Now();
    REQUIRE(end >= target);
}
