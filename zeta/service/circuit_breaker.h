#ifndef ZETA_SERVICE_CIRCUIT_BREAKER_H
#define ZETA_SERVICE_CIRCUIT_BREAKER_H

/// @file   service/circuit_breaker.h
/// @brief  Thread-safe circuit breaker with closed/open/half-open states.

#include "zeta/service/request_context.h"

#include <cstddef>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

namespace zeta {

class CircuitBreaker final {
public:
    enum class State {
        kClosed,
        kOpen,
        kHalfOpen,
    };

    struct Options {
        std::size_t failure_threshold = 5;
        Duration open_duration = Duration::Seconds(1);
        std::size_t half_open_success_threshold = 1;
    };

    class Permit final {
    public:
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;

        Permit(Permit&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr))
            , state_(other.state_)
            , completed_(std::exchange(other.completed_, true)) {}

        Permit& operator=(Permit&& other) noexcept {
            if (this != &other) {
                Failure();
                owner_ = std::exchange(other.owner_, nullptr);
                state_ = other.state_;
                completed_ = std::exchange(other.completed_, true);
            }
            return *this;
        }

        ~Permit() { Failure(); }

        void Success() noexcept {
            if (owner_ == nullptr || completed_) return;
            completed_ = true;
            owner_->RecordSuccess(state_);
        }

        void Failure() noexcept {
            if (owner_ == nullptr || completed_) return;
            completed_ = true;
            owner_->RecordFailure(state_);
        }

        /// Completes a neutral outcome without changing failure or recovery
        /// counts. A half-open probe releases its slot for another attempt.
        /// Use this for local rejection, cancellation, or deadline expiry.
        void Ignore() noexcept {
            if (owner_ == nullptr || completed_) return;
            completed_ = true;
            owner_->RecordIgnored(state_);
        }

        [[nodiscard]] State state() const noexcept { return state_; }

    private:
        Permit(CircuitBreaker* owner, State state) noexcept
            : owner_(owner), state_(state) {}

        CircuitBreaker* owner_;
        State state_;
        bool completed_ = false;

        friend class CircuitBreaker;
    };

    CircuitBreaker()
        : CircuitBreaker(Options{5, Duration::Seconds(1), 1}) {}

    explicit CircuitBreaker(Options options)
        : options_(options) {
        if (options_.failure_threshold == 0) {
            options_.failure_threshold = 1;
        }
        if (options_.half_open_success_threshold == 0) {
            options_.half_open_success_threshold = 1;
        }
        if (options_.open_duration < Duration()) {
            options_.open_duration = Duration();
        }
    }

    CircuitBreaker(const CircuitBreaker&) = delete;
    CircuitBreaker& operator=(const CircuitBreaker&) = delete;

    [[nodiscard]] std::optional<Permit> TryAcquire() {
        std::lock_guard<std::mutex> lock(mutex_);
        RefreshLocked();
        if (state_ == State::kOpen) return std::nullopt;
        if (state_ == State::kHalfOpen) {
            if (probe_in_flight_) return std::nullopt;
            probe_in_flight_ = true;
        }
        Permit permit(this, state_);
        return std::optional<Permit>(std::move(permit));
    }

    [[nodiscard]] StatusOr<Permit> Acquire(
        const RequestContext& context) {
        const Status request_status = context.Check();
        if (!request_status.ok()) return request_status;
        auto permit = TryAcquire();
        if (!permit.has_value()) {
            return UnavailableError("circuit breaker is open");
        }
        return std::move(*permit);
    }

    [[nodiscard]] State state() const {
        std::lock_guard<std::mutex> lock(mutex_);
        RefreshLocked();
        return state_;
    }

    [[nodiscard]] std::size_t consecutive_failures() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return consecutive_failures_;
    }

    void Reset() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = State::kClosed;
        consecutive_failures_ = 0;
        half_open_successes_ = 0;
        probe_in_flight_ = false;
        open_until_ = 0;
    }

private:
    void RefreshLocked() const noexcept {
        if (state_ == State::kOpen && Clock::Now() >= open_until_) {
            state_ = State::kHalfOpen;
            half_open_successes_ = 0;
            probe_in_flight_ = false;
        }
    }

    void RecordSuccess(State permit_state) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (permit_state == State::kClosed) {
            if (state_ == State::kClosed) consecutive_failures_ = 0;
            return;
        }
        if (permit_state == State::kHalfOpen &&
            state_ == State::kHalfOpen) {
            probe_in_flight_ = false;
            ++half_open_successes_;
            if (half_open_successes_ >= options_.half_open_success_threshold) {
                state_ = State::kClosed;
                consecutive_failures_ = 0;
                half_open_successes_ = 0;
            }
        }
    }

    void RecordFailure(State permit_state) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (permit_state == State::kClosed) {
            if (state_ != State::kClosed) return;
            ++consecutive_failures_;
            if (consecutive_failures_ >= options_.failure_threshold) {
                OpenLocked();
            }
            return;
        }
        if (permit_state == State::kHalfOpen &&
            state_ == State::kHalfOpen) {
            OpenLocked();
        }
    }

    void RecordIgnored(State permit_state) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (permit_state == State::kHalfOpen && state_ == State::kHalfOpen) {
            probe_in_flight_ = false;
        }
    }

    void OpenLocked() noexcept {
        state_ = State::kOpen;
        consecutive_failures_ = options_.failure_threshold;
        half_open_successes_ = 0;
        probe_in_flight_ = false;
        const auto now = Clock::Now();
        const auto delay = options_.open_duration.ToNanoseconds();
        if (delay > 0 &&
            now > std::numeric_limits<Clock::time_point>::max() - delay) {
            open_until_ = std::numeric_limits<Clock::time_point>::max();
        } else {
            open_until_ = now + delay;
        }
    }

    Options options_;
    mutable std::mutex mutex_;
    mutable State state_ = State::kClosed;
    mutable std::size_t consecutive_failures_ = 0;
    mutable std::size_t half_open_successes_ = 0;
    mutable bool probe_in_flight_ = false;
    mutable Clock::time_point open_until_ = 0;
};

} // namespace zeta

#endif // ZETA_SERVICE_CIRCUIT_BREAKER_H
