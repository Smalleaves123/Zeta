#ifndef ZETA_SERVICE_BULKHEAD_H
#define ZETA_SERVICE_BULKHEAD_H

/// @file   service/bulkhead.h
/// @brief  Request-aware bounded-concurrency isolation.

#include "zeta/service/request_context.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

namespace zeta {

class Bulkhead final {
public:
    class Permit final {
    public:
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;

        Permit(Permit&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr)) {}

        Permit& operator=(Permit&& other) noexcept {
            if (this != &other) {
                Release();
                owner_ = std::exchange(other.owner_, nullptr);
            }
            return *this;
        }

        ~Permit() { Release(); }

    private:
        explicit Permit(Bulkhead* owner) noexcept : owner_(owner) {}

        void Release() noexcept {
            if (owner_ != nullptr) {
                owner_->Release();
                owner_ = nullptr;
            }
        }

        Bulkhead* owner_;
        friend class Bulkhead;
    };

    explicit Bulkhead(std::size_t capacity) : capacity_(capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("bulkhead capacity must not be zero");
        }
        available_ = capacity;
    }

    Bulkhead(const Bulkhead&) = delete;
    Bulkhead& operator=(const Bulkhead&) = delete;

    [[nodiscard]] std::optional<Permit> TryAcquire() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (available_ == 0) return std::nullopt;
        --available_;
        return std::optional<Permit>(Permit(this));
    }

    [[nodiscard]] StatusOr<Permit> Acquire(const RequestContext& context) {
        const Status request_status = context.Check();
        if (!request_status.ok()) return request_status;

        std::unique_lock<std::mutex> lock(mutex_);
        auto registration = context.cancellation().Register([this] {
            condition_.notify_all();
        });

        for (;;) {
            const Status current_status = context.Check();
            if (!current_status.ok()) return current_status;
            if (available_ != 0) {
                --available_;
                return Permit(this);
            }

            const Duration remaining = context.Remaining();
            if (remaining == Duration::Infinite()) {
                condition_.wait(lock);
            } else if (condition_.wait_for(
                           lock,
                           remaining.ToChrono<std::chrono::nanoseconds>()) ==
                       std::cv_status::timeout) {
                const Status deadline_status = context.Check();
                if (!deadline_status.ok()) return deadline_status;
            }
        }
    }

    [[nodiscard]] std::size_t capacity() const noexcept {
        return capacity_;
    }

    [[nodiscard]] std::size_t available() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return available_;
    }

    [[nodiscard]] std::size_t in_flight() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return capacity_ - available_;
    }

private:
    void Release() noexcept {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (available_ < capacity_) ++available_;
        }
        condition_.notify_one();
    }

    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::size_t available_ = 0;
};

} // namespace zeta

#endif // ZETA_SERVICE_BULKHEAD_H
