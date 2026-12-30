#include "apps/tenant_tasks/task_service.h"

#include <charconv>
#include <chrono>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace tasks = zeta::apps::tenant_tasks;

namespace {

bool ParseNumber(std::string_view text, std::size_t& value) {
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

void PrintStatus(const zeta::Status& status) {
    std::cout << status.ToString() << '\n';
}

void PrintTask(tasks::TaskService& service, const std::string& tenant, const std::string& id) {
    const auto job = service.Get(tenant, id);
    if (!job.ok()) {
        PrintStatus(job.status());
        return;
    }
    std::cout << tenant << '/' << id << " state=" << tasks::TaskStateName(job->state)
              << " attempts=" << job->attempts << " cpu_us=" << job->cpu_used.ToMicroseconds()
              << " status=" << job->status.ToString();
    if (job->result.has_value()) {
        std::cout << " bytes=" << job->result->bytes << " lines=" << job->result->lines
                  << " words=" << job->result->words;
    }
    std::cout << '\n';
}

void PrintTenant(tasks::TaskService& service, const std::string& tenant) {
    const auto state = service.Inspect(tenant);
    if (!state.ok()) {
        PrintStatus(state.status());
        return;
    }
    const char* circuit = state->circuit == zeta::CircuitBreaker::State::kClosed ? "closed"
                          : state->circuit == zeta::CircuitBreaker::State::kOpen ? "open"
                                                                                 : "half-open";
    std::cout << tenant << " queued=" << state->queued << " running=" << state->running
              << " retained=" << state->retained
              << " input_memory_bytes=" << state->input_memory_bytes
              << " submitted=" << state->submitted << " rejected=" << state->rejected
              << " succeeded=" << state->succeeded << " failed=" << state->failed
              << " cancelled=" << state->cancelled << " cpu_us=" << state->cpu_used.ToMicroseconds()
              << " circuit=" << circuit << '\n';
}

void Help() {
    std::cout << "submit TENANT ID TIMEOUT_MS TEXT\n"
              << "get TENANT ID\n"
              << "cancel TENANT ID\n"
              << "forget TENANT ID\n"
              << "stats TENANT\n"
              << "wait TIMEOUT_MS\n"
              << "quit [drain|cancel]\n"
              << "help\n";
}

// Bound ingress storage before parsing or submitting. An overlong line is
// consumed and rejected without growing the buffer further.
bool ReadLine(std::string& line, bool& too_long) {
    constexpr std::size_t limit = 1024 * 1024 + 512;
    line.clear();
    too_long = false;
    bool read_any = false;
    char ch = 0;
    while (std::cin.get(ch)) {
        read_any = true;
        if (ch == '\n')
            break;
        if (line.size() < limit)
            line.push_back(ch);
        else
            too_long = true;
    }
    return read_any;
}

bool NoMore(std::istringstream& command) {
    command >> std::ws;
    return command.eof();
}

int Demo() {
    tasks::TenantConfig acme;
    acme.id = "acme";
    tasks::TenantConfig beta;
    beta.id = "beta";
    tasks::TaskService service({acme, beta});
    const auto first = service.Submit("acme", "report-1", "hello zeta\nhello tenant\n");
    const auto second = service.Submit("beta", "report-1", "independent tenant workload");
    if (!first.ok() || !second.ok() || !service.WaitIdle(std::chrono::seconds(5)))
        return 1;
    PrintTask(service, "acme", "report-1");
    PrintTask(service, "beta", "report-1");
    std::cout << "duplicate: ";
    PrintStatus(service.Submit("acme", "report-1", "duplicate"));
    std::cout << "oversized: ";
    PrintStatus(service.Submit("acme", "too-large", std::string(acme.max_payload_bytes + 1, 'x')));
    PrintTenant(service, "acme");
    PrintTenant(service, "beta");
    service.Shutdown();
    return service.Get("acme", "report-1")->state == tasks::TaskState::kSucceeded &&
                   service.Get("beta", "report-1")->state == tasks::TaskState::kSucceeded
               ? 0
               : 1;
}

int Run(int argc, char** argv) {
    std::size_t workers = 2;
    std::vector<tasks::TenantConfig> tenants;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--demo" && argc == 2)
            return Demo();
        if (arg == "--help") {
            std::cout << "zeta_task_service [--tenant ID ...] [--workers N]\n"
                      << "zeta_task_service --demo\n\n"
                      << "Default tenants: acme, beta. Tasks and results live in memory.\n\n";
            Help();
            return 0;
        }
        if (arg == "--tenant" && i + 1 < argc) {
            tasks::TenantConfig config;
            config.id = argv[++i];
            tenants.push_back(std::move(config));
        } else if (arg == "--workers" && i + 1 < argc) {
            if (!ParseNumber(argv[++i], workers) || workers == 0 || workers > 64) {
                std::cerr << "workers must be between 1 and 64\n";
                return 2;
            }
        } else {
            std::cerr << "invalid option: " << arg << " (see --help)\n";
            return 2;
        }
    }
    if (tenants.empty()) {
        tasks::TenantConfig acme;
        acme.id = "acme";
        tasks::TenantConfig beta;
        beta.id = "beta";
        tenants = {std::move(acme), std::move(beta)};
    }
    tasks::TaskService service(std::move(tenants), workers);
    Help();
    std::string line;
    bool too_long = false;
    while (ReadLine(line, too_long)) {
        if (too_long) {
            PrintStatus(zeta::ResourceExhaustedError("command too long"));
            continue;
        }
        std::istringstream command(line);
        std::string action, tenant, id, number;
        command >> action;
        if (action.empty())
            continue;
        if (action == "submit") {
            std::size_t timeout = 0;
            if (!(command >> tenant >> id >> number) || !ParseNumber(number, timeout) ||
                timeout == 0 || timeout > 3'600'000) {
                PrintStatus(
                    zeta::InvalidArgumentError("expected tenant, id, timeout 1..3600000 ms, text"));
                continue;
            }
            // Exactly one separator belongs to the command; preserve any
            // further spaces in the text itself. Empty input is valid.
            if (command.peek() == ' ' || command.peek() == '\t')
                command.get();
            std::string text;
            std::getline(command, text);
            PrintStatus(service.Submit(
                tenant, id, text,
                zeta::RequestContext::WithTimeout(
                    zeta::Duration::Milliseconds(static_cast<std::int64_t>(timeout)))));
        } else if (action == "get" || action == "cancel" || action == "forget") {
            if (!(command >> tenant >> id) || !NoMore(command)) {
                PrintStatus(zeta::InvalidArgumentError("expected tenant and task id"));
            } else if (action == "get")
                PrintTask(service, tenant, id);
            else if (action == "cancel")
                PrintStatus(service.Cancel(tenant, id));
            else
                PrintStatus(service.Forget(tenant, id));
        } else if (action == "stats" && (command >> tenant) && NoMore(command)) {
            PrintTenant(service, tenant);
        } else if (action == "wait") {
            std::size_t timeout = 0;
            if (!(command >> number) || !NoMore(command) || !ParseNumber(number, timeout) ||
                timeout > 3'600'000) {
                PrintStatus(zeta::InvalidArgumentError("expected timeout 0..3600000 ms"));
            } else {
                PrintStatus(service.WaitIdle(std::chrono::milliseconds(timeout))
                                ? zeta::OkStatus()
                                : zeta::DeadlineExceededError("tasks still active"));
            }
        } else if (action == "quit") {
            std::string mode;
            command >> mode;
            if ((!mode.empty() && mode != "drain" && mode != "cancel") || !NoMore(command)) {
                PrintStatus(zeta::InvalidArgumentError("expected drain or cancel"));
                continue;
            }
            service.Shutdown(mode == "cancel" ? tasks::ShutdownMode::kCancel
                                              : tasks::ShutdownMode::kDrain);
            return 0;
        } else if (action == "help" && NoMore(command))
            Help();
        else
            PrintStatus(zeta::InvalidArgumentError("unknown command or invalid arguments"));
    }
    service.Shutdown();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return Run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
