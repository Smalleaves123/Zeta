#include "zeta/container/flat_hash_map.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace {

void CheckEqual(const zeta::flat_hash_map<int, int>& actual,
                const std::unordered_map<int, int>& expected) {
    if (actual.size() != expected.size()) __builtin_trap();
    for (const auto& [key, value] : expected) {
        auto it = actual.find(key);
        if (it == actual.end() || it->second != value) __builtin_trap();
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
    zeta::flat_hash_map<int, int> actual;
    std::unordered_map<int, int> expected;

    for (std::size_t index = 0; index < size; ++index) {
        const auto op = data[index] % 8U;
        const int key = static_cast<int>(static_cast<std::int8_t>(data[index]));
        const int value = static_cast<int>(
            static_cast<std::int8_t>(index + 1 < size ? data[index + 1] : 0));

        switch (op) {
        case 0:
            actual.emplace(key, value);
            expected.emplace(key, value);
            break;
        case 1:
            actual.insert_or_assign(key, value);
            expected.insert_or_assign(key, value);
            break;
        case 2:
            if (actual.erase(key) != expected.erase(key)) __builtin_trap();
            break;
        case 3:
            if (actual.contains(key) != (expected.find(key) != expected.end())) {
                __builtin_trap();
            }
            break;
        case 4:
            actual.reserve(static_cast<std::size_t>(data[index]));
            expected.reserve(static_cast<std::size_t>(data[index]));
            break;
        case 5:
            actual.rehash(static_cast<std::size_t>(data[index]));
            break;
        case 6:
            actual.clear();
            expected.clear();
            break;
        case 7:
            if (!expected.empty()) {
                const auto sample = expected.begin();
                auto it = actual.find(sample->first);
                if (it == actual.end() || it->second != sample->second) {
                    __builtin_trap();
                }
            }
            break;
        default:
            break;
        }

        CheckEqual(actual, expected);
    }
    return 0;
}
