#ifndef ZETA_STRINGS_INTERNAL_SIZE_UTILS_H
#define ZETA_STRINGS_INTERNAL_SIZE_UTILS_H

#include <cstddef>
#include <limits>
#include <stdexcept>

namespace zeta::strings_internal {

[[nodiscard]] inline std::size_t CheckedSizeAdd(
    std::size_t left, std::size_t right) {
    if (right > std::numeric_limits<std::size_t>::max() - left) {
        throw std::length_error("string size is too large");
    }
    return left + right;
}

} // namespace zeta::strings_internal

#endif // ZETA_STRINGS_INTERNAL_SIZE_UTILS_H
