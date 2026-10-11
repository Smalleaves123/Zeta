#ifndef ZETA_STRINGS_FORMAT_H
#define ZETA_STRINGS_FORMAT_H

/// @file   strings/format.h
/// @brief  Lightweight string formatting — `zeta::Format("hello {}", name)`.
///
/// Unlike `std::format` (C++20) or `fmtlib`, this implementation is a
/// minimal, header-only formatter that supports `{}` placeholders and the
/// common positional specifier `{0}`, `{1}`, ...
///
/// Arguments are converted via their `AlphaNum` wrapper (see
/// `strings/internal/alpha_num.h`), so all types supported by `StrCat`
/// are automatically supported by `Format`.
///
/// Example:
///   std::string s = zeta::Format("x={}, y={}", 10, 3.14);
///   // s == "x=10, y=3.14"

#include <cassert>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "zeta/strings/internal/alpha_num.h"

namespace zeta {

// ═══════════════════════════════════════════════════════════════════════
// Format
// ═══════════════════════════════════════════════════════════════════════

namespace strings_internal {

// Parse a single `{N}` or `{}` placeholder and return the position after
// the closing `}`.  `pos` is the index of the placed argument (0-based,
// incrementing for each `{}`).
[[nodiscard]] inline const char* ParsePlaceholder(
    const char* fmt, const char* end, size_t& arg_index) noexcept {
    const char* p = fmt;
    assert(p != end && *p == '{');
    ++p; // skip '{'

    if (p != end && *p == '}') {
        // '{}' — auto-increment.
        ++p;
        return p;
    }

    // '{' — literal brace.
    if (p != end && *p == '{') { ++p; return p; }

    // '{N}' — parse index.
    constexpr size_t kInvalidIndex = std::numeric_limits<size_t>::max();
    const char* digits = p;
    size_t idx = 0;
    bool overflow = false;
    while (p != end && *p >= '0' && *p <= '9') {
        const size_t digit = static_cast<size_t>(*p - '0');
        if (!overflow) {
            if (idx > (kInvalidIndex - digit) / 10) {
                overflow = true;
            } else {
                idx = idx * 10 + digit;
            }
        }
        ++p;
    }
    if (p != digits && p != end && *p == '}') {
        arg_index = overflow ? kInvalidIndex : idx;
        ++p;
        return p;
    }

    // Malformed — treat as literal text.
    arg_index = kInvalidIndex;
    return fmt + 1;
}

} // namespace strings_internal

/// Format a string with `{}` / `{N}` placeholders.
///
/// @param fmt   Format string: `"hello {} world {1}"`
/// @param args  Zero or more arguments convertible to AlphaNum.
///
/// All arguments are converted to string pieces and spliced into the
/// result.  `{{` produces a literal `{`, `}}` a literal `}`.
/// Malformed placeholders, out-of-range indices, and placeholders without an
/// available argument are preserved literally. Positional indices do not
/// advance the index used by `{}`. With no arguments, the input is copied.
template <typename... Args>
[[nodiscard]] std::string Format(const char* fmt, const Args&... args) {
    using strings_internal::AlphaNum;
    constexpr size_t kNumArgs = sizeof...(Args);

    std::string result;
    result.reserve(128);

    if constexpr (kNumArgs == 0) {
        // Fast path: just copy the format string literally (no placeholders).
        result = fmt;
        return result;
    } else {
        const AlphaNum pieces[] = {AlphaNum(args)...};

        const char* end = fmt;
        while (*end) ++end;

        size_t auto_index = 0;
        const char* p = fmt;
        while (p != end) {
            if (*p == '{') {
                if (p + 1 != end && *(p + 1) == '{') {
                    result += '{';
                    p += 2;
                } else if (p + 1 != end && *(p + 1) == '}') {
                    if (auto_index < kNumArgs) {
                        result += pieces[auto_index++].piece();
                    } else {
                        result += "{}";
                    }
                    p += 2;
                } else {
                    const char* placeholder = p;
                    size_t idx = auto_index;
                    p = strings_internal::ParsePlaceholder(p, end, idx);
                    if (idx < kNumArgs) {
                        result += pieces[idx].piece();
                    } else {
                        result.append(placeholder, static_cast<size_t>(p - placeholder));
                    }
                }
            } else if (*p == '}') {
                if (p + 1 != end && *(p + 1) == '}') {
                    result += '}';
                    p += 2;
                } else {
                    result += '}';  // lone '}' — copy literally
                    ++p;
                }
            } else {
                result += *p;
                ++p;
            }
        }
    }
    return result;
}

/// Overload for `std::string` format strings.
template <typename... Args>
[[nodiscard]] std::string Format(const std::string& fmt, const Args&... args) {
    return Format(fmt.c_str(), args...);
}

/// Overload for `std::string_view` format strings.
template <typename... Args>
[[nodiscard]] std::string Format(std::string_view fmt, const Args&... args) {
    // Create null-terminated copy.
    return Format(std::string(fmt).c_str(), args...);
}

} // namespace zeta

#endif // ZETA_STRINGS_FORMAT_H
