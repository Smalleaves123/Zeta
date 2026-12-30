#include "apps/tenant_tasks/task_service.h"

#include "zeta/service/context_executor.h"
#include "zeta/time/thread_cpu_clock.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace tasks = zeta::apps::tenant_tasks;
using namespace std::chrono_literals;

namespace {

tasks::TenantConfig Config(std::string id) {
    tasks::TenantConfig config;
    config.id = std::move(id);
    config.max_retries = 0;
    config.retry_delay = zeta::Duration();
    config.task_timeout = zeta::Duration::Seconds(30);
    config.task_cpu_time = zeta::Duration::Seconds(5);
    return config;
}

class Gate {
public:
    void Enter(const zeta::RequestContext& context) {
        std::unique_lock<std::mutex> lock(mutex_);
        entered_ = true;
        changed_.notify_all();
        const auto limit = std::chrono::steady_clock::now() + 5s;
        while (!open_ && !context.IsDone() && std::chrono::steady_clock::now() < limit) {
            changed_.wait_for(lock, 1ms);
        }
    }

    bool AwaitEntry() {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, 5s, [&] { return entered_; });
    }

    void Open() {
        std::lock_guard<std::mutex> lock(mutex_);
        open_ = true;
        changed_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool entered_ = false;
    bool open_ = false;
};

// Release before the service drains even when REQUIRE exits a test early.
struct OpenOnExit {
    Gate& gate;
    ~OpenOnExit() { gate.Open(); }
};

template<typename Predicate>
bool Eventually(Predicate predicate) {
    const auto limit = std::chrono::steady_clock::now() + 5s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= limit)
            return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

}  // namespace

TEST_CASE("Text tasks count ASCII words and preserve line boundaries", "[app][tasks]") {
    struct Example {
        std::string input;
        std::size_t lines;
        std::size_t words;
    };
    const std::vector<Example> examples{{"", 0, 0},
                                        {"hello", 1, 1},
                                        {"hello world\n", 1, 2},
                                        {"\n\n", 2, 0},
                                        {"a\r\nb\tc\vd\fe", 2, 5},
                                        {std::string(4095, 'x') + " word\nnext", 2, 3},
                                        {"中文 文本", 1, 2},
                                        {std::string("a\0b", 3), 1, 1}};
    for (const auto& example : examples) {
        const auto output = tasks::AnalyzeText({}, zeta::ByteBufferView(example.input));
        REQUIRE(output.ok());
        CHECK(output->bytes == example.input.size());
        CHECK(output->lines == example.lines);
        CHECK(output->words == example.words);
    }
}

TEST_CASE("Task IDs and result visibility are scoped to each tenant", "[app][tasks]") {
    tasks::TaskService service({Config("acme"), Config("beta")});
    REQUIRE(service.Submit("acme", "daily", "one two\n").ok());
    REQUIRE(service.Submit("beta", "daily", "three").ok());
    REQUIRE(service.WaitIdle(5s));
    REQUIRE(service.Get("acme", "daily").ok());
    REQUIRE(service.Get("beta", "daily").ok());
    CHECK(service.Get("acme", "daily")->result->words == 2);
    CHECK(service.Get("beta", "daily")->result->words == 1);
    CHECK(service.Submit("acme", "daily", "duplicate").code() == zeta::StatusCode::kAlreadyExists);
    REQUIRE(service.Submit("acme", "private", "secret").ok());
    CHECK(service.Get("beta", "private").status().code() == zeta::StatusCode::kNotFound);
    CHECK(service.Cancel("beta", "private").code() == zeta::StatusCode::kNotFound);
    CHECK(service.Forget("beta", "private").code() == zeta::StatusCode::kNotFound);
    CHECK(service.Submit("unknown", "task", "x").code() == zeta::StatusCode::kNotFound);
}

TEST_CASE("Busy tenants alternate dispatch instead of monopolizing the backlog", "[app][tasks]") {
    Gate gate;
    std::vector<std::string> order;  // One worker; read only after WaitIdle.
    tasks::TaskService service(
        {Config("acme"), Config("beta")}, 1,
        [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            order.emplace_back(context.request_id());
            if (context.request_id() == "a1")
                gate.Enter(context);
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "a1", "hold").ok());
    REQUIRE(gate.AwaitEntry());
    REQUIRE(service.Submit("acme", "a2", "two").ok());
    REQUIRE(service.Submit("acme", "a3", "three").ok());
    REQUIRE(service.Submit("beta", "b1", "one").ok());
    REQUIRE(service.Submit("beta", "b2", "two").ok());
    gate.Open();
    REQUIRE(service.WaitIdle(5s));
    CHECK(order == std::vector<std::string>{"a1", "b1", "a2", "b2", "a3"});
}

TEST_CASE("A tenant at its concurrency cap does not occupy another worker", "[app][tasks]") {
    Gate gate;
    tasks::TaskService service(
        {Config("acme"), Config("beta")}, 2,
        [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (context.request_id() == "a1")
                gate.Enter(context);
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "a1", "hold").ok());
    REQUIRE(gate.AwaitEntry());
    REQUIRE(service.Submit("acme", "a2", "waiting").ok());
    REQUIRE(service.Submit("beta", "b1", "independent").ok());
    REQUIRE(Eventually(
        [&] { return service.Get("beta", "b1")->state == tasks::TaskState::kSucceeded; }));
    CHECK(service.Get("acme", "a2")->state == tasks::TaskState::kQueued);
    CHECK(service.Inspect("acme")->running == 1);
    CHECK_FALSE(service.WaitIdle(0ms));
    gate.Open();
    REQUIRE(service.WaitIdle(5s));
}

TEST_CASE("Queue saturation rejects only that tenant and cancellation restores admission",
          "[app][tasks]") {
    Gate gate;
    auto acme = Config("acme");
    acme.resources.queue_items = 1;
    tasks::TaskService service(
        {acme, Config("beta")}, 2,
        [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (context.request_id() == "hold")
                gate.Enter(context);
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "hold", "x").ok());
    REQUIRE(gate.AwaitEntry());
    REQUIRE(service.Submit("acme", "queued", "waiting").ok());
    CHECK(service.Submit("acme", "excess", "x").code() == zeta::StatusCode::kResourceExhausted);
    CHECK(service.Get("acme", "excess").status().code() == zeta::StatusCode::kNotFound);
    REQUIRE(service.Submit("beta", "ok", "x").ok());
    REQUIRE(service.Cancel("acme", "queued").ok());
    CHECK(service.Get("acme", "queued")->state == tasks::TaskState::kCancelled);
    CHECK(service.Get("acme", "queued")->attempts == 0);
    CHECK(service.Inspect("acme")->queued == 0);
    REQUIRE(service.Submit("acme", "replacement", "x").ok());
    gate.Open();
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
    CHECK(service.Inspect("acme")->succeeded == 2);
    CHECK(service.Inspect("acme")->cancelled == 1);
    CHECK(service.Inspect("acme")->rejected == 1);
}

TEST_CASE("Input allocation failures roll back queue reservations and release memory",
          "[app][tasks]") {
    Gate gate;
    auto acme = Config("acme");
    acme.resources.memory_bytes = 6;
    acme.resources.queue_items = 2;
    tasks::TaskService service(
        {acme, Config("beta")}, 2,
        [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (context.request_id() == "hold")
                gate.Enter(context);
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "hold", "abc").ok());
    REQUIRE(gate.AwaitEntry());
    REQUIRE(service.Submit("acme", "queued", "def").ok());
    CHECK(service.Inspect("acme")->input_memory_bytes == 6);
    CHECK(service.Submit("acme", "excess", "x").code() == zeta::StatusCode::kResourceExhausted);
    CHECK(service.Inspect("acme")->queued == 1);
    CHECK(service.Inspect("acme")->input_memory_bytes == 6);
    REQUIRE(service.Submit("beta", "independent", "abcdefg").ok());
    REQUIRE(service.Cancel("acme", "queued").ok());
    CHECK(service.Inspect("acme")->input_memory_bytes == 3);
    REQUIRE(service.Submit("acme", "replacement", "def").ok());
    gate.Open();
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
}

TEST_CASE("Completed history is bounded and explicit forgetting permits ID reuse", "[app][tasks]") {
    auto config = Config("acme");
    config.max_retained = 1;
    tasks::TaskService service({config});
    REQUIRE(service.Submit("acme", "one", "x").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Submit("acme", "two", "x").code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(service.Forget("acme", "one").ok());
    CHECK(service.Get("acme", "one").status().code() == zeta::StatusCode::kNotFound);
    REQUIRE(service.Submit("acme", "one", "new input").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "one")->result->words == 2);
    CHECK(service.Inspect("acme")->retained == 1);
    CHECK(service.Inspect("acme")->submitted == 2);
}

TEST_CASE("Cancellation wins over a processor returning a late successful result", "[app][tasks]") {
    Gate gate;
    tasks::TaskService service(
        {Config("acme")}, 1, [&](const auto& context, auto) -> zeta::StatusOr<tasks::TextSummary> {
            gate.Enter(context);
            return tasks::TextSummary{10, 1, 2};
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "one", "x").ok());
    REQUIRE(gate.AwaitEntry());
    CHECK(service.Forget("acme", "one").code() == zeta::StatusCode::kFailedPrecondition);
    REQUIRE(service.Cancel("acme", "one").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "one")->state == tasks::TaskState::kCancelled);
    CHECK_FALSE(service.Get("acme", "one")->result.has_value());
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
    CHECK(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kClosed);
    CHECK(service.Cancel("acme", "one").ok());
}

TEST_CASE("Parent cancellation and request metadata propagate into the processor", "[app][tasks]") {
    Gate gate;
    std::atomic<bool> observed = false;
    tasks::TaskService service(
        {Config("acme")}, 1, [&](const auto& context, auto) -> zeta::StatusOr<tasks::TextSummary> {
            observed = zeta::CurrentRequestContext() == &context && context.request_id() == "one" &&
                       context.trace_id() == "trace-42" && context.GetMetadata("tenant") == "acme";
            gate.Enter(context);
            return tasks::TextSummary{};
        });
    OpenOnExit release{gate};
    zeta::CancellationSource parent;
    auto context =
        zeta::RequestContext::WithTimeout(zeta::Duration::Seconds(20), parent.GetToken());
    REQUIRE(context.SetTraceId("trace-42").ok());
    REQUIRE(context.SetMetadata("tenant", "spoofed").ok());
    REQUIRE(service.Submit("acme", "one", "x", context).ok());
    REQUIRE(gate.AwaitEntry());
    REQUIRE(parent.RequestCancellation());
    REQUIRE(service.WaitIdle(5s));
    CHECK(observed.load());
    CHECK(service.Get("acme", "one")->state == tasks::TaskState::kCancelled);
}

TEST_CASE("Expired queued tasks never invoke the processor", "[app][tasks]") {
    Gate gate;
    tasks::TaskService service(
        {Config("acme")}, 1,
        [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (context.request_id() == "hold")
                gate.Enter(context);
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "hold", "x").ok());
    REQUIRE(gate.AwaitEntry());
    const auto context = zeta::RequestContext::WithTimeout(zeta::Duration::Milliseconds(100));
    REQUIRE(service.Submit("acme", "expired", "x", context).ok());
    REQUIRE(Eventually([&] { return context.IsExpired(); }));
    gate.Open();
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "expired")->status.code() == zeta::StatusCode::kDeadlineExceeded);
    CHECK(service.Get("acme", "expired")->attempts == 0);
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
}

TEST_CASE("Deadlines also reject successful results returned after expiry", "[app][tasks]") {
    tasks::TaskService service({Config("acme")}, 1,
                               [](const auto& context, auto) -> zeta::StatusOr<tasks::TextSummary> {
                                   while (!context.IsExpired())
                                       std::this_thread::sleep_for(1ms);
                                   return tasks::TextSummary{1, 1, 1};
                               });
    REQUIRE(service
                .Submit("acme", "slow", "x",
                        zeta::RequestContext::WithTimeout(zeta::Duration::Milliseconds(50)))
                .ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "slow")->status.code() == zeta::StatusCode::kDeadlineExceeded);
    CHECK_FALSE(service.Get("acme", "slow")->result.has_value());
}

TEST_CASE("Only transient failures retry and the attempt count includes the first call",
          "[app][tasks]") {
    auto config = Config("acme");
    config.max_retries = 2;
    std::atomic<unsigned> calls = 0;
    tasks::TaskService service(
        {config}, 1, [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (++calls < 3)
                return zeta::UnavailableError("try again");
            return tasks::AnalyzeText(context, input);
        });
    REQUIRE(service.Submit("acme", "one", "one two").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "one")->state == tasks::TaskState::kSucceeded);
    CHECK(service.Get("acme", "one")->attempts == 3);
    CHECK(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kClosed);
}

TEST_CASE("Circuit failures are isolated per tenant and client errors do not trip them",
          "[app][tasks]") {
    auto acme = Config("acme");
    acme.circuit.failure_threshold = 1;
    acme.circuit.open_duration = zeta::Duration::Seconds(60);
    tasks::TaskService service(
        {acme, Config("beta")}, 2,
        [](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (input.AsStringView() == "bad")
                return zeta::InvalidArgumentError("bad input");
            if (input.AsStringView() == "fail")
                return zeta::UnavailableError("backend down");
            return tasks::AnalyzeText(context, input);
        });
    REQUIRE(service.Submit("acme", "bad", "bad").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "bad")->attempts == 1);
    CHECK(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kClosed);
    REQUIRE(service.Submit("acme", "failure", "fail").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kOpen);
    REQUIRE(service.Submit("acme", "blocked", "healthy").ok());
    REQUIRE(service.Submit("beta", "healthy", "healthy").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "blocked")->attempts == 0);
    CHECK(service.Get("acme", "blocked")->status.code() == zeta::StatusCode::kUnavailable);
    CHECK(service.Get("beta", "healthy")->state == tasks::TaskState::kSucceeded);
}

TEST_CASE("Neutral task outcomes leave half-open circuits available for another probe",
          "[app][tasks][regression]") {
    Gate gate;
    auto config = Config("acme");
    config.circuit.failure_threshold = 1;
    config.circuit.open_duration = zeta::Duration();
    tasks::TaskService service(
        {config}, 1, [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (input.AsStringView() == "down")
                return zeta::UnavailableError("backend down");
            if (input.AsStringView() == "hold") {
                gate.Enter(context);
                return tasks::TextSummary{};
            }
            if (input.AsStringView() == "invalid")
                return zeta::InvalidArgumentError("bad input");
            if (input.AsStringView() == "exhausted")
                return zeta::ResourceExhaustedError("local limit");
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "failure", "down").ok());
    REQUIRE(service.WaitIdle(5s));
    REQUIRE(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kHalfOpen);

    SECTION("cancelled probe") {
        REQUIRE(service.Submit("acme", "neutral", "hold").ok());
        REQUIRE(gate.AwaitEntry());
        REQUIRE(service.Cancel("acme", "neutral").ok());
        REQUIRE(service.WaitIdle(5s));
        CHECK(service.Get("acme", "neutral")->state == tasks::TaskState::kCancelled);
    }
    SECTION("expired probe") {
        REQUIRE(service
                    .Submit("acme", "neutral", "hold",
                            zeta::RequestContext::WithTimeout(zeta::Duration::Milliseconds(100)))
                    .ok());
        REQUIRE(gate.AwaitEntry());
        REQUIRE(service.WaitIdle(5s));
        CHECK(service.Get("acme", "neutral")->status.code() == zeta::StatusCode::kDeadlineExceeded);
    }
    SECTION("invalid input probe") {
        REQUIRE(service.Submit("acme", "neutral", "invalid").ok());
        REQUIRE(service.WaitIdle(5s));
        CHECK(service.Get("acme", "neutral")->status.code() == zeta::StatusCode::kInvalidArgument);
    }
    SECTION("local budget failure probe") {
        REQUIRE(service.Submit("acme", "neutral", "exhausted").ok());
        REQUIRE(service.WaitIdle(5s));
        CHECK(service.Get("acme", "neutral")->status.code() ==
              zeta::StatusCode::kResourceExhausted);
    }

    CHECK(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kHalfOpen);
    REQUIRE(service.Submit("acme", "healthy", "one two").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "healthy")->attempts == 1);
    CHECK(service.Get("acme", "healthy")->state == tasks::TaskState::kSucceeded);
    CHECK(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kClosed);
}

TEST_CASE("Neutral task outcomes preserve the existing infrastructure failure count",
          "[app][tasks][regression]") {
    auto config = Config("acme");
    config.circuit.failure_threshold = 2;
    config.circuit.open_duration = zeta::Duration::Seconds(60);
    tasks::TaskService service({config}, 1,
                               [](const auto&, auto input) -> zeta::StatusOr<tasks::TextSummary> {
                                   if (input.AsStringView() == "down")
                                       return zeta::UnavailableError("backend down");
                                   return zeta::InvalidArgumentError("bad input");
                               });
    REQUIRE(service.Submit("acme", "first", "down").ok());
    REQUIRE(service.WaitIdle(5s));
    REQUIRE(service.Submit("acme", "neutral", "invalid").ok());
    REQUIRE(service.WaitIdle(5s));
    REQUIRE(service.Submit("acme", "second", "down").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Inspect("acme")->circuit == zeta::CircuitBreaker::State::kOpen);
}

TEST_CASE("Processor exceptions are recorded and workers continue serving tasks", "[app][tasks]") {
    tasks::TaskService service(
        {Config("acme")}, 1,
        [](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (input.AsStringView() == "throw")
                throw std::runtime_error("failure");
            return tasks::AnalyzeText(context, input);
        });
    REQUIRE(service.Submit("acme", "exception", "throw").ok());
    REQUIRE(service.Submit("acme", "healthy", "one two").ok());
    REQUIRE(service.WaitIdle(5s));
    CHECK(service.Get("acme", "exception")->status.code() == zeta::StatusCode::kInternal);
    CHECK(service.Get("acme", "healthy")->state == tasks::TaskState::kSucceeded);
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
}

TEST_CASE("CPU limits are enforced independently for tasks and tenants", "[app][tasks][cpu]") {
    auto config = Config("acme");
    SECTION("an already exhausted task does no work") {
        config.task_cpu_time = zeta::Duration();
        tasks::TaskService service({config});
        REQUIRE(service.Submit("acme", "one", "x").ok());
        REQUIRE(service.WaitIdle(5s));
        CHECK(service.Get("acme", "one")->status.code() == zeta::StatusCode::kResourceExhausted);
        CHECK(service.Get("acme", "one")->attempts == 0);
    }
    SECTION("an already exhausted tenant rejects admission") {
        config.resources.cpu_time = zeta::Duration();
        tasks::TaskService service({config});
        CHECK(service.Submit("acme", "one", "x").code() == zeta::StatusCode::kResourceExhausted);
        CHECK(service.Inspect("acme")->retained == 0);
        CHECK(service.Inspect("acme")->input_memory_bytes == 0);
    }
    SECTION("actual CPU consumption exhausts the configured budget") {
        const bool tenant_limit = GENERATE(false, true);
        if (tenant_limit)
            config.resources.cpu_time = zeta::Duration::Milliseconds(1);
        else
            config.task_cpu_time = zeta::Duration::Milliseconds(1);
        tasks::TaskService service({config}, 1,
                                   [](const auto&, auto) -> zeta::StatusOr<tasks::TextSummary> {
                                       const auto start = zeta::ThreadCpuClock::Now();
                                       if (!start.has_value())
                                           return zeta::UnavailableError("clock unavailable");
                                       const auto deadline = std::chrono::steady_clock::now() + 2s;
                                       std::atomic<unsigned> work{0};
                                       while (std::chrono::steady_clock::now() < deadline) {
                                           for (unsigned i = 0; i < 1000; ++i)
                                               work.fetch_add(i, std::memory_order_relaxed);
                                           const auto now = zeta::ThreadCpuClock::Now();
                                           if (!now.has_value())
                                               return zeta::UnavailableError("clock unavailable");
                                           if (*now - *start >= zeta::Duration::Milliseconds(2))
                                               return tasks::TextSummary{};
                                       }
                                       return zeta::InternalError("CPU test watchdog");
                                   });
        REQUIRE(service.Submit("acme", "one", "x").ok());
        REQUIRE(service.WaitIdle(5s));
        CHECK(service.Get("acme", "one")->status.code() == zeta::StatusCode::kResourceExhausted);
        CHECK(service.Get("acme", "one")->cpu_used >= zeta::Duration::Milliseconds(1));
        CHECK(service.Inspect("acme")->cpu_used >= service.Get("acme", "one")->cpu_used);
        if (tenant_limit) {
            CHECK(service.Submit("acme", "two", "x").code() ==
                  zeta::StatusCode::kResourceExhausted);
        }
    }
}

TEST_CASE("Shutdown cancels or drains all accepted tasks and closes admission", "[app][tasks]") {
    Gate gate;
    tasks::TaskService service(
        {Config("acme")}, 1,
        [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (context.request_id() == "hold")
                gate.Enter(context);
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "hold", "x").ok());
    REQUIRE(gate.AwaitEntry());
    REQUIRE(service.Submit("acme", "queued", "x").ok());
    SECTION("cancel signals active work and removes pending tasks") {
        service.Shutdown(tasks::ShutdownMode::kCancel);
        CHECK(service.Get("acme", "hold")->state == tasks::TaskState::kCancelled);
        CHECK(service.Get("acme", "queued")->state == tasks::TaskState::kCancelled);
        CHECK(service.Get("acme", "queued")->attempts == 0);
    }
    SECTION("drain completes the queue") {
        gate.Open();
        service.Shutdown();
        CHECK(service.Get("acme", "hold")->state == tasks::TaskState::kSucceeded);
        CHECK(service.Get("acme", "queued")->state == tasks::TaskState::kSucceeded);
    }
    CHECK(service.WaitIdle(0ms));
    CHECK(service.Inspect("acme")->queued == 0);
    CHECK(service.Inspect("acme")->running == 0);
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
    CHECK(service.Submit("acme", "late", "x").code() == zeta::StatusCode::kUnavailable);
    service.Shutdown();
}

TEST_CASE("Concurrent cancel shutdown interrupts a drain and joins all callers",
          "[app][tasks][regression]") {
    Gate gate;
    std::atomic<bool> observed_cancel = false;
    auto config = Config("acme");
    config.task_timeout = zeta::Duration::Infinite();
    tasks::TaskService service(
        {config}, 2, [&](const auto& context, auto input) -> zeta::StatusOr<tasks::TextSummary> {
            if (context.request_id() == "hold") {
                gate.Enter(context);
                observed_cancel = context.IsCancelled();
            }
            return tasks::AnalyzeText(context, input);
        });
    OpenOnExit release{gate};
    REQUIRE(service.Submit("acme", "hold", "one").ok());
    REQUIRE(gate.AwaitEntry());
    REQUIRE(service.Submit("acme", "queued", "two").ok());
    auto drain = std::async(std::launch::async, [&] { service.Shutdown(); });
    // A duplicate ID observes closed admission without introducing extra work.
    const bool draining = Eventually([&] {
        return service.Submit("acme", "hold", "one").code() == zeta::StatusCode::kUnavailable;
    });
    auto cancel =
        std::async(std::launch::async, [&] { service.Shutdown(tasks::ShutdownMode::kCancel); });
    auto another_drain = std::async(std::launch::async, [&] { service.Shutdown(); });
    const bool cancelled_promptly = cancel.wait_for(2s) == std::future_status::ready;
    // Rescue an unfixed implementation before assertions or future destructors
    // can block: successful completion alone must not satisfy this regression.
    gate.Open();
    drain.get();
    cancel.get();
    another_drain.get();
    CHECK(draining);
    CHECK(cancelled_promptly);
    CHECK(observed_cancel.load());
    CHECK(service.Get("acme", "hold")->state == tasks::TaskState::kCancelled);
    CHECK(service.Get("acme", "queued")->state == tasks::TaskState::kCancelled);
    CHECK(service.Get("acme", "queued")->attempts == 0);
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
    CHECK(service.WaitIdle(0ms));
    service.Shutdown(tasks::ShutdownMode::kCancel);
}

TEST_CASE("Concurrent producers cannot admit duplicate IDs", "[app][tasks]") {
    tasks::TaskService service({Config("acme")}, 2);
    std::atomic<unsigned> accepted = 0;
    std::atomic<unsigned> duplicates = 0;
    std::vector<std::thread> producers;
    for (unsigned i = 0; i < 8; ++i) {
        producers.emplace_back([&] {
            const auto status = service.Submit("acme", "same", "one two");
            if (status.ok())
                ++accepted;
            if (status.code() == zeta::StatusCode::kAlreadyExists)
                ++duplicates;
        });
    }
    for (auto& producer : producers)
        producer.join();
    REQUIRE(service.WaitIdle(5s));
    CHECK(accepted.load() == 1);
    CHECK(duplicates.load() == 7);
    CHECK(service.Inspect("acme")->submitted == 1);
    CHECK(service.Get("acme", "same")->attempts == 1);
}

TEST_CASE("Invalid configuration and ingress fail before work is retained", "[app][tasks]") {
    CHECK_THROWS_AS(tasks::TaskService({}, 1), std::invalid_argument);
    CHECK_THROWS_AS(tasks::TaskService({Config("acme")}, 0), std::invalid_argument);
    CHECK_THROWS_AS(tasks::TaskService({Config("acme"), Config("acme")}), std::invalid_argument);
    CHECK_THROWS_AS(tasks::TaskService({Config("bad/id")}), std::invalid_argument);
    auto config = Config("acme");
    config.max_payload_bytes = 3;
    tasks::TaskService service({config});
    CHECK(service.Submit("acme", "", "x").code() == zeta::StatusCode::kInvalidArgument);
    CHECK(service.Submit("acme", "bad/id", "x").code() == zeta::StatusCode::kInvalidArgument);
    CHECK(service.Submit("acme", "too-large", "1234").code() ==
          zeta::StatusCode::kResourceExhausted);
    CHECK(
        service.Submit("acme", "expired", "x", zeta::RequestContext::WithTimeout(zeta::Duration()))
            .code() == zeta::StatusCode::kDeadlineExceeded);
    CHECK(service.Inspect("acme")->retained == 0);
    CHECK(service.Inspect("acme")->input_memory_bytes == 0);
    CHECK(service.Inspect("acme")->rejected == 4);
}
