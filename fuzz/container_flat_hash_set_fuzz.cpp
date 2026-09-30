#include "zeta/container/flat_hash_set.h"

#include <cstddef>
#include <cstdint>
#include <unordered_set>

namespace {

void CheckEqual(const zeta::flat_hash_set<int>& actual,
                const std::unordered_set<int>& expected) {
    if (actual.size() != expected.size()) __builtin_trap();
    for (int value : expected) {
        if (!actual.contains(value)) __builtin_trap();
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
    zeta::flat_hash_set<int> actual;
    std::unordered_set<int> expected;

    for (std::size_t index = 0; index < size; ++index) {
        const auto op = data[index] % 7U;
        const int value = static_cast<int>(
            static_cast<std::int8_t>(index + 1 < size ? data[index + 1] : 0));

        switch (op) {
        case 0:
            if (actual.insert(value).second != expected.insert(value).second) {
                __builtin_trap();
            }
            break;
        case 1:
            if (actual.erase(value) != expected.erase(value)) __builtin_trap();
            break;
        case 2:
            if (actual.contains(value) != (expected.find(value) != expected.end())) {
                __builtin_trap();
            }
            break;
        case 3:
            actual.reserve(static_cast<std::size_t>(data[index]));
            expected.reserve(static_cast<std::size_t>(data[index]));
            break;
        case 4:
            actual.rehash(static_cast<std::size_t>(data[index]));
            break;
        case 5:
            actual.clear();
            expected.clear();
            break;
        case 6:
            if (!expected.empty()) {
                const int sample = *expected.begin();
                if (!actual.contains(sample)) __builtin_trap();
            }
            break;
        default:
            break;
        }

        CheckEqual(actual, expected);
    }
    return 0;
}
