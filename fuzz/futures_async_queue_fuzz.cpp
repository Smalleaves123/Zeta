#include "zeta/futures/async_queue.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

struct PendingReceive {
    zeta::CancellationSource source;
    zeta::Future<int> future;
};

void DrainReady(std::vector<PendingReceive>& pending) {
    for (std::size_t index = 0; index < pending.size();) {
        if (!pending[index].future.IsReady()) {
            ++index;
            continue;
        }
        (void)std::move(pending[index].future).Get();
        pending[index] = std::move(pending.back());
        pending.pop_back();
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
    zeta::AsyncQueue<int> queue(8);
    std::vector<PendingReceive> pending;

    for (std::size_t index = 0; index < size; ++index) {
        const auto op = data[index] % 6U;
        const int value = static_cast<int>(
            static_cast<std::int8_t>(index + 1 < size ? data[index + 1] : 0));

        switch (op) {
        case 0:
            (void)queue.TrySend(value);
            break;
        case 1: {
            PendingReceive receive;
            receive.future = queue.Receive(receive.source.GetToken());
            pending.push_back(std::move(receive));
            break;
        }
        case 2:
            if (!pending.empty()) {
                const auto selected = data[index] % pending.size();
                (void)pending[selected].source.RequestCancellation();
            }
            break;
        case 3:
            (void)queue.TryReceive();
            break;
        case 4:
            (void)queue.TrySend(value);
            (void)queue.TryReceive();
            break;
        case 5:
            if (queue.PendingReceivers() > pending.size()) __builtin_trap();
            break;
        default:
            break;
        }
        DrainReady(pending);
    }

    queue.Close();
    DrainReady(pending);
    for (auto& receive : pending) {
        (void)std::move(receive.future).Get();
    }
    return 0;
}
