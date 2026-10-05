#ifndef ZETA_FUTURES_CANCELLATION_H
#define ZETA_FUTURES_CANCELLATION_H

/// @file   futures/cancellation.h
/// @brief  Cooperative cancellation source and observation token.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <condition_variable>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <utility>

namespace zeta {

class CancellationRegistration;

namespace detail {

struct CancellationCallback;
using CancellationCallbackPtr = std::shared_ptr<CancellationCallback>;
using CancellationCallbackList = std::list<CancellationCallbackPtr>;

struct CancellationCallback {
    std::function<void()> callback;
    CancellationCallbackList::iterator position;
    bool linked = false;
};

struct CancellationState {
    std::mutex mutex;
    std::condition_variable condition;
    bool requested = false;
    CancellationCallbackList callbacks;
};

} // namespace detail

class CancellationRegistration {
public:
    CancellationRegistration() = default;
    CancellationRegistration(const CancellationRegistration&) = delete;
    CancellationRegistration& operator=(const CancellationRegistration&) = delete;

    CancellationRegistration(CancellationRegistration&& other) noexcept {
        std::lock_guard<std::mutex> lock(other.mutex_);
        state_ = std::move(other.state_);
        callback_ = std::move(other.callback_);
    }

    CancellationRegistration& operator=(CancellationRegistration&& other) noexcept {
        if (this != &other) {
            std::shared_ptr<detail::CancellationState> old_state;
            detail::CancellationCallbackPtr old_callback;
            {
                std::scoped_lock lock(mutex_, other.mutex_);
                old_state = std::move(state_);
                old_callback = std::move(callback_);
                state_ = std::move(other.state_);
                callback_ = std::move(other.callback_);
            }
            RemoveCallback(std::move(old_state), std::move(old_callback));
        }
        return *this;
    }

    ~CancellationRegistration() {
        Reset();
    }

    void Reset() noexcept {
        std::shared_ptr<detail::CancellationState> state;
        detail::CancellationCallbackPtr callback;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            state = std::move(state_);
            callback = std::move(callback_);
        }
        RemoveCallback(std::move(state), std::move(callback));
    }

private:
    static void RemoveCallback(
        std::shared_ptr<detail::CancellationState> state,
        detail::CancellationCallbackPtr callback) noexcept {
        if (state == nullptr || callback == nullptr) return;

        std::lock_guard<std::mutex> lock(state->mutex);
        if (!callback->linked) return;
        state->callbacks.erase(callback->position);
        callback->linked = false;
    }

    CancellationRegistration(
        std::shared_ptr<detail::CancellationState> state,
        detail::CancellationCallbackPtr callback)
        : state_(std::move(state)), callback_(std::move(callback)) {}

    mutable std::mutex mutex_;
    std::shared_ptr<detail::CancellationState> state_;
    detail::CancellationCallbackPtr callback_;

    friend class CancellationToken;
};

class CancellationToken {
public:
    CancellationToken() = default;

    [[nodiscard]] bool IsValid() const noexcept {
        return state_ != nullptr;
    }

    [[nodiscard]] bool IsCancellationRequested() const noexcept {
        if (state_ == nullptr) return false;
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->requested;
    }

    /// Blocks until cancellation is requested.
    void Wait() const {
        if (state_ == nullptr) return;
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->condition.wait(lock, [this] {
            return state_->requested;
        });
    }

    /// Waits for cancellation, returning true if it arrived before timeout.
    template <typename Rep, typename Period>
    [[nodiscard]] bool WaitFor(
        std::chrono::duration<Rep, Period> timeout) const {
        if (state_ == nullptr) return false;
        std::unique_lock<std::mutex> lock(state_->mutex);
        return state_->condition.wait_for(lock, timeout, [this] {
            return state_->requested;
        });
    }

    /// Registers a callback that runs once when cancellation is requested.
    /// If cancellation already happened, the callback runs synchronously.
    /// Callback exceptions are contained so registration has the same
    /// non-throwing behavior as CancellationSource::RequestCancellation().
    [[nodiscard]] CancellationRegistration Register(
        std::function<void()> callback) const {
        if (state_ == nullptr || !callback) return {};

        auto callback_entry =
            std::make_shared<detail::CancellationCallback>();
        callback_entry->callback = std::move(callback);
        bool invoke_now = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->requested) {
                invoke_now = true;
            } else {
                state_->callbacks.push_back(callback_entry);
                callback_entry->position = std::prev(state_->callbacks.end());
                callback_entry->linked = true;
            }
        }

        if (invoke_now) {
            try {
                callback_entry->callback();
            } catch (...) {
            }
        }
        return CancellationRegistration(
            invoke_now ? nullptr : state_,
            invoke_now ? nullptr : std::move(callback_entry));
    }

private:
    explicit CancellationToken(std::shared_ptr<detail::CancellationState> state)
        : state_(std::move(state)) {}

    std::shared_ptr<detail::CancellationState> state_;

    friend class CancellationSource;
};

class CancellationSource {
public:
    CancellationSource()
        : state_(std::make_shared<detail::CancellationState>()) {}

    [[nodiscard]] CancellationToken GetToken() const noexcept {
        return CancellationToken(state_);
    }

    /// Links this source to a parent token. The returned registration keeps
    /// the link alive; cancellation of the parent requests cancellation on
    /// this source. The callback only retains a weak state reference, so it
    /// is safe for the source to be destroyed before the registration.
    [[nodiscard]] CancellationRegistration Link(
        const CancellationToken& parent) const {
        const std::weak_ptr<detail::CancellationState> weak_state = state_;
        return parent.Register([weak_state] {
            if (auto state = weak_state.lock(); state != nullptr) {
                (void)RequestStateCancellation(std::move(state));
            }
        });
    }

    [[nodiscard]] bool RequestCancellation() noexcept {
        return RequestStateCancellation(state_);
    }

private:
    static bool RequestStateCancellation(
        std::shared_ptr<detail::CancellationState> state) noexcept {
        detail::CancellationCallbackList callbacks;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->requested) return false;
            state->requested = true;
            callbacks = std::move(state->callbacks);
            for (const auto& callback : callbacks) callback->linked = false;
        }
        state->condition.notify_all();

        for (auto& callback : callbacks) {
            try {
                callback->callback();
            } catch (...) {
            }
        }
        return true;
    }
    std::shared_ptr<detail::CancellationState> state_;
};

} // namespace zeta

#endif // ZETA_FUTURES_CANCELLATION_H
