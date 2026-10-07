#ifndef ZETA_TIME_THREAD_CPU_CLOCK_H
#define ZETA_TIME_THREAD_CPU_CLOCK_H

/// @file   time/thread_cpu_clock.h
/// @brief  CPU time consumed by the calling thread, excluding waits.

#include "zeta/time/duration.h"

#include <cstdint>
#include <limits>
#include <optional>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#define ZETA_THREAD_CPU_CLOCK_RESTORE_NOMINMAX
#endif
#include <windows.h>
#ifdef ZETA_THREAD_CPU_CLOCK_RESTORE_NOMINMAX
#undef NOMINMAX
#undef ZETA_THREAD_CPU_CLOCK_RESTORE_NOMINMAX
#endif
#elif defined(__unix__) || defined(__APPLE__)
#include <time.h>
#endif

namespace zeta {

/// Readings from different threads must not be compared. Unsupported platforms
/// and OS failures return nullopt; there is no wall-clock or process fallback.
class ThreadCpuClock final {
public:
    ThreadCpuClock() = delete;

    [[nodiscard]] static std::optional<Duration> Now() noexcept {
#if defined(_WIN32)
        FILETIME creation, exit, kernel, user;
        if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) {
            return std::nullopt;
        }
        const auto ticks = [](const FILETIME& value) {
            return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) |
                   value.dwLowDateTime;
        };
        const auto kernel_ticks = ticks(kernel);
        const auto user_ticks = ticks(user);
        constexpr auto maximum =
            static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()) / 100;
        if (user_ticks > maximum || kernel_ticks > maximum - user_ticks) {
            return Duration::Infinite();
        }
        return Duration::Nanoseconds(
            static_cast<std::int64_t>((kernel_ticks + user_ticks) * 100));
#elif defined(CLOCK_THREAD_CPUTIME_ID)
        timespec value{};
        if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) != 0 ||
            value.tv_sec < 0 || value.tv_nsec < 0 || value.tv_nsec >= 1'000'000'000) {
            return std::nullopt;
        }
        constexpr auto maximum =
            static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
        const auto seconds = static_cast<std::uint64_t>(value.tv_sec);
        const auto nanoseconds = static_cast<std::uint64_t>(value.tv_nsec);
        if (seconds > maximum / 1'000'000'000 ||
            nanoseconds > maximum - seconds * 1'000'000'000) {
            return Duration::Infinite();
        }
        return Duration::Nanoseconds(
            static_cast<std::int64_t>(seconds * 1'000'000'000 + nanoseconds));
#else
        return std::nullopt;
#endif
    }
};

} // namespace zeta

#endif // ZETA_TIME_THREAD_CPU_CLOCK_H
