#ifndef ZETA_TESTS_SUPPORT_MANUAL_EXECUTOR_H
#define ZETA_TESTS_SUPPORT_MANUAL_EXECUTOR_H

#include "zeta/futures/executor.h"

#include <deque>
#include <functional>
#include <utility>

namespace zeta_test {

/// Single-threaded test executor with explicit run/discard control.
class ManualExecutor final : public zeta::Executor {
public:
    void Add(std::function<void()> task) override { tasks_.push_back(std::move(task)); }

    void RunAll() {
        while (!tasks_.empty()) {
            auto task = Take();
            task();
        }
    }

    [[nodiscard]] std::function<void()> Take() {
        auto task = std::move(tasks_.front());
        tasks_.pop_front();
        return task;
    }

    void Discard() { tasks_.clear(); }

private:
    std::deque<std::function<void()>> tasks_;
};

} // namespace zeta_test

#endif // ZETA_TESTS_SUPPORT_MANUAL_EXECUTOR_H
