#include "zeta/memory/byte_buffer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace {

void CheckEqual(const zeta::ByteBuffer& actual,
                const std::vector<std::byte>& expected,
                std::size_t offset) {
    if (actual.Size() != expected.size() - offset) __builtin_trap();
    auto bytes = actual.ReadableBytes();
    for (std::size_t index = 0; index != bytes.size(); ++index) {
        if (bytes[index] != expected[offset + index]) __builtin_trap();
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
    zeta::ByteBuffer actual;
    std::vector<std::byte> expected;
    std::size_t offset = 0;

    for (std::size_t index = 0; index < size; ++index) {
        const auto op = data[index] % 7U;
        const std::size_t count =
            std::min<std::size_t>(data[index] % 16U, size - index);

        switch (op) {
        case 0: {
            const auto* begin = reinterpret_cast<const std::byte*>(data + index);
            actual.Append(std::span<const std::byte>(begin, count));
            expected.insert(expected.end(), begin, begin + count);
            break;
        }
        case 1: {
            const std::size_t consume =
                actual.Size() == 0 ? 0 : data[index] % (actual.Size() + 1);
            if (!actual.Consume(consume)) __builtin_trap();
            offset += consume;
            break;
        }
        case 2:
            actual.Clear();
            expected.clear();
            offset = 0;
            break;
        case 3:
            actual.Reserve(static_cast<std::size_t>(data[index]));
            break;
        case 4:
            if (actual.Size() != expected.size() - offset) __builtin_trap();
            break;
        case 5:
            if (!actual.Empty() && actual.ReadableBytes().front() !=
                                      expected[offset]) {
                __builtin_trap();
            }
            break;
        case 6: {
            const std::size_t duplicate =
                actual.Size() == 0 ? 0 : data[index] % (actual.Size() + 1);
            if (duplicate != 0) {
                actual.Append(actual.ReadableBytes().first(duplicate));
                expected.insert(expected.end(), expected.begin() + offset,
                                expected.begin() + offset + duplicate);
            }
            break;
        }
        default:
            break;
        }

        CheckEqual(actual, expected, offset);
    }
    return 0;
}
