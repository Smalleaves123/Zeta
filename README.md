# Zeta — A Modern C++20 Utility Library

Zeta is a header-only C++20 library inspired by [Abseil](https://github.com/abseil/abseil-cpp), focusing on **efficiency-critical primitives** that outperform or complement their standard-library counterparts. Every component is designed for real production use — not demos.

Current release: `0.13.0`. See [CHANGELOG.md](./CHANGELOG.md), the
[API stability policy](./docs/api-stability.md), and the
[release workflow](./docs/release.md).

## Quick Start

```cpp
#include <zeta/container/flat_hash_map.h>
#include <zeta/strings/str_cat.h>
#include <zeta/container/inlined_vector.h>

int main() {
    // Swiss Table hash map (2-3x faster than std::unordered_map)
    zeta::flat_hash_map<std::string, int> m;
    m["hello"] = 42;
    m.try_emplace("world", 99);

    // Single-allocation string concatenation
    std::string msg = zeta::StrCat("pi = ", 3.14, ", answer = ", 42);

    // Small-buffer-optimized vector (no heap for ≤ N elements)
    zeta::InlinedVector<int, 8> v = {1, 2, 3};
    v.push_back(4); // still on the stack
}
```

## Building

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build                    # 68 CTest targets
```

### Examples

```bash
cmake -S . -B build/examples -DZETA_BUILD_EXAMPLES=ON -DZETA_BUILD_TESTS=OFF
cmake --build build/examples
./build/examples/examples/zeta_example_quickstart
./build/examples/examples/zeta_example_strings_pipeline
```

More example programs: [examples/README.md](./examples/README.md).

### Business application

The [multi-tenant text task service](./apps/tenant_tasks/README.md) provides a
working CLI with tenant-scoped submission, results, cancellation, round-robin
dispatch, queue/concurrency limits, input-memory and CPU budgets, retries,
circuit breaking, and drain/cancel shutdown.

```bash
cmake -S . -B build/apps -DCMAKE_BUILD_TYPE=Release \
  -DZETA_BUILD_APPS=ON -DZETA_BUILD_TESTS=OFF
cmake --build build/apps
./build/apps/apps/tenant_tasks/zeta_task_service --demo
```

Applications are opt-in; CI presets build and test them automatically.

### Fuzzing

```bash
cmake -S . -B build-fuzz -DZETA_BUILD_FUZZERS=ON -DZETA_BUILD_TESTS=OFF
cmake --build build-fuzz
./build-fuzz/fuzz/strings_split_fuzz
./build-fuzz/fuzz/strings_utils_fuzz
./build-fuzz/fuzz/strings_join_fuzz
./build-fuzz/fuzz/strings_format_fuzz
./build-fuzz/fuzz/strings_escaping_fuzz
./build-fuzz/fuzz/hash_hash_fuzz
./build-fuzz/fuzz/strings_str_cat_fuzz
./build-fuzz/fuzz/numeric_int128_fuzz
./build-fuzz/fuzz/container_inlined_vector_fuzz
./build-fuzz/fuzz/strings_numbers_fuzz
./build-fuzz/fuzz/status_status_fuzz
./build-fuzz/fuzz/status_statusor_fuzz
./build-fuzz/fuzz/trace_context_fuzz
./build-fuzz/fuzz/container_btree_map_fuzz
./build-fuzz/fuzz/container_node_hash_map_fuzz
./build-fuzz/fuzz/container_flat_hash_map_fuzz
./build-fuzz/fuzz/container_flat_hash_set_fuzz
./build-fuzz/fuzz/memory_byte_buffer_fuzz
./build-fuzz/fuzz/futures_async_queue_fuzz
./build-fuzz/fuzz/crc32c_fuzz
./build-fuzz/fuzz/random_random_fuzz
```

Override `ZETA_FUZZING_ENGINE` if your local toolchain needs different
sanitizer or libFuzzer flags.

More detailed local workflow and corpus layout: [fuzz/README.md](./fuzz/README.md).
OSS-Fuzz bootstrap files live in `fuzz/project.yaml` and `fuzz/oss_fuzz_build.sh`.

**Requirements:** C++20, CMake 3.20+. The library is header-only — just add `-I<path-to-zeta>` to your build.

### CMake Targets

Zeta keeps `zeta::zeta` as a compatibility umbrella target, but the preferred
integration style is Abseil-like module linking:

```cmake
find_package(zeta REQUIRED CONFIG)

target_link_libraries(my_app PRIVATE
    zeta::status
    zeta::strings
    zeta::time
)
```

Available module targets currently include:

- `zeta::bits`
- `zeta::algorithm`
- `zeta::base`
- `zeta::debugging`
- `zeta::cleanup`
- `zeta::container`
- `zeta::crc`
- `zeta::flags`
- `zeta::hash`
- `zeta::log`
- `zeta::memory`
- `zeta::metrics`
- `zeta::futures`
- `zeta::service`
- `zeta::functional`
- `zeta::meta`
- `zeta::numeric`
- `zeta::random`
- `zeta::status`
- `zeta::strings`
- `zeta::synchronization`
- `zeta::time`
- `zeta::types`
- `zeta::utility`

To validate an installed package from a release build, install it to a staging
prefix and build the repository's consumer smoke test against that prefix:

```bash
cmake --install build --prefix "$PWD/stage"
cmake -S cmake/package_smoke_test -B build/package-smoke \
  -DCMAKE_PREFIX_PATH="$PWD/stage"
cmake --build build/package-smoke
./build/package-smoke/zeta_package_smoke_test
```

The smoke test covers both the `zeta::zeta` compatibility target and individual
module targets, including the installed Futures coroutine header.

**SIMD backends** are auto-detected:
| Platform | Backend | Probing speed |
|----------|---------|--------------|
| ARM64 (Apple Silicon) | NEON | 16 slots / instruction |
| x86-64 | SSE2 | 16 slots / instruction |
| Other | Scalar | loop fallback |

---

## Project Structure

```
cpp-/
├── CMakeLists.txt                    # Top-level build
├── zeta/                             # Library root (equivalent to absl/)
│   ├── base/                         # Foundational helpers
│   ├── debugging/                    # Assertions, stack traces, crash handling
│   ├── algorithm/                    # Container-friendly standard algorithms
│   ├── crc/                          # CRC32C checksums
│   ├── strings/                      # Text building, parsing, matching, escaping
│   │   └── internal/                 # Non-public string implementation detail
│   ├── status/                       # Error model and propagation helpers
│   ├── time/                         # Civil time, clocks, timestamps, durations
│   ├── container/                    # Hash and ordered containers
│   │   └── internal/                 # Container internals, not API-stable
│   ├── memory/                       # Buffers, pools, views, and callable adapters
│   ├── functional/                   # Callable composition helpers
│   ├── metrics/                      # Counters, gauges, histograms, timers
│   ├── futures/                      # Promise / future contract and chaining
│   ├── service/                      # Request-scoped deadlines, metadata, cancellation, propagation
│   ├── types/                        # Optional / variant / any value types
│   ├── synchronization/              # Mutex / queues / once / notification
│   ├── hash/                         # Hash framework
│   ├── random/                       # PRNG, distributions, reproducible sampling
│   ├── numeric/                      # Numeric primitives
│   ├── flags/                        # Typed flags, env, help, validation
│   ├── log/                          # Lightweight logging
│   ├── bits/                         # Low-level bit utilities
│   ├── cleanup/                      # Scope guard utilities
│   ├── meta/                         # Traits and compile-time helpers
│   └── utility/                      # Compatibility bucket; shrinking over time
├── tests/                            # Module-oriented tests and usage docs
├── examples/                         # End-user examples
├── apps/                             # Runnable business applications
├── benchmarks/                       # Microbenchmarks
└── fuzz/                             # Fuzz targets and corpora
```

Tests are intentionally written to read like usage notes for the public API.
See [tests/README.md](./tests/README.md) for the conventions we follow.
The complete dependency and ownership map is in
[docs/module-map.md](./docs/module-map.md).

### Structure Direction

The project is intentionally converging on an Abseil-style layout:

- Public headers live under `zeta/<module>/...`
- Module internals live under `zeta/<module>/internal/...`
- CMake exposes one target per module
- `zeta::zeta` remains for compatibility, not as the preferred long-term entry

Modules such as `bits` and `utility` currently remain public for compatibility,
but new APIs should prefer landing in clearer domain modules like `base`,
`strings`, `status`, `time`, `memory`, or `container`.

---

## Module Reference

### `zeta/base/` — Portability and Annotations

Portable compiler, platform, architecture, attribute, optimization, and
thread-safety annotation helpers for library and application code.

```cpp
#include <zeta/base/attributes.h>
#include <zeta/base/config.h>
#include <zeta/base/optimization.h>

ZETA_MUST_USE_RESULT int ComputeValue();

int value = ComputeValue();
ZETA_ASSUME(value >= 0);
```

The macros degrade to portable no-ops where a compiler-specific feature is not
available, keeping public headers usable across supported toolchains.

### `zeta/flags/` — Typed Configuration

Flags support typed values, `--flag value` and `--flag=value` syntax,
environment-variable defaults, generated help text, and validators for
configuration startup checks.

```cpp
ZETA_FLAG_ENV(int32, port, 8080, "Listen port", "APP_PORT");
FLAGS_port.SetValidator([](const int32_t& value) {
    return value > 0 && value < 65536;
}, "must be a valid TCP port");

const auto parsed = zeta::ParseCommandLineChecked(argc, argv);
if (!parsed.ok()) return 1;
```

Use `zeta::FormatFlagsHelp()` to generate deterministic, documentation-ready
help output containing types, defaults, environment names, and required markers.

### `zeta/time/civil_time.h` — Civil Time and Time Zones

`CivilDate` and `CivilTime` model calendar values without silently attaching a
time zone. They support ISO parsing/formatting, leap-year arithmetic, UTC and
local conversion, and deterministic fixed-offset conversion.

```cpp
const auto civil = zeta::ParseCivilTime("2024-02-29T12:30:00.125");
const auto instant = civil->ToUnixNanos(zeta::TimeZoneSpec::Utc());
const auto local = zeta::CivilTime::FromUnixNanos(
    *instant, zeta::TimeZoneSpec::FixedOffset(480));
```

Named IANA zones are intentionally left to platform time-zone databases;
`TimeZoneSpec::FixedOffset()` provides stable protocol and test behavior.

### `zeta/debugging/` — Assertions and Failure Diagnostics

The debugging module provides debug-only assertions, always-on checks, stack
capture, best-effort symbolization, and fatal-signal handlers. Stack and
symbol APIs degrade safely on unsupported platforms.

```cpp
#include <zeta/debugging/assert.h>
#include <zeta/debugging/stack_trace.h>

ZETA_CHECK(config != nullptr);
const auto trace = zeta::CaptureStackTrace();
std::cerr << trace.ToString();
```

Call `zeta::InstallFailureSignalHandler()` early in process startup when crash
diagnostics should be written to stderr.

### `zeta/log/` — Structured Logging

Streaming logs support runtime severity filtering, pluggable sinks, file
rotation, structured key/value fields, and JSON-lines output.

```cpp
ZETA_LOG(INFO)
    .WithField("request_id", request_id)
    .WithField("component", "storage")
    << "request completed";
```

Use `zeta::JsonLogFormatter` with a custom sink when logs must be consumed by
an observability pipeline.

The logging module intentionally does not depend on request or transport
types. Applications that use `zeta::service` can opt into correlation through
`zeta/service/log_adapter.h`:

```cpp
#include <zeta/service/log_adapter.h>

zeta::WithRequestContext(
    zeta::LogMessage(zeta::log_internal::LogSeverity::INFO, __FILE__, __LINE__),
    context)
    << "request completed";
```

### 2. `zeta/crc/crc32c.h` — CRC32C Checksums

Portable Castagnoli CRC32C with both one-shot and streaming APIs:

```cpp
auto checksum = zeta::ComputeCrc32c("123456789");

zeta::Crc32cAccumulator stream;
stream.Update("1234");
stream.Update("56789");
auto same_checksum = stream.Finalize();
```

The API uses standard initial/final XOR semantics and is suitable for storage,
cache, and network frame integrity checks.

### `zeta/functional/` — Callable Composition

Small, allocation-free helpers for composing callbacks and visitors:
`Overload`, `compose`, and `pipe`.

```cpp
const auto normalize = zeta::compose(
    [](std::string value) { return value + "!"; },
    [](int value) { return std::to_string(value); });

const auto text = normalize(42);  // "42!"
```

Use `zeta::Overload{...}` with `std::visit` to keep variant dispatch local and
readable.

### `zeta/random/` — Distributions and Reproducible Sampling

`BitGen` supports explicit reseeding, raw random bits, normal and exponential
distributions, and deterministic range shuffling.

```cpp
zeta::BitGen gen(20260714);
const auto first = gen();
gen.seed(20260714);
assert(gen() == first);

const bool bit = zeta::RandomBit(gen);
const double latency = zeta::Exponential(gen, 2.0);
```

### `zeta/memory/function_ref.h`


A lightweight, non-owning, type-erased callable reference — analogous to `std::string_view` but for callables.

| Feature | `std::function` | `zeta::function_ref` |
|---------|:---:|:---:|
| Heap allocation | May allocate | **Never** |
| Size (typical) | 32+ bytes | **16 bytes** (2 pointers) |
| Owns the callable | Yes | No (view only) |
| noexcept variant | No | **Yes** |

```cpp
#include <zeta/memory/function_ref.h>

void for_each(int* data, size_t n, zeta::function_ref<void(int&)> fn) {
    for (size_t i = 0; i < n; ++i) fn(data[i]);
}

int main() {
    int sum = 0;
    for_each(arr, n, [&sum](int& x) { sum += x; });        // lambda
    for_each(arr, n, [factor = 2](int& x) { x *= factor; }); // capture lambda

    // noexcept variant
    zeta::function_ref<int(int) noexcept> ref = [](int x) noexcept { return x * 2; };
}
```

---

### 2. `zeta/memory/span.h`

`zeta::Span<T>` is a thin alias over `std::span<T>` for non-owning views over contiguous data.

```cpp
#include <zeta/memory/span.h>

std::vector<int> v = {1, 2, 3};
zeta::Span<int> s(v);
auto tail = s.subspan(1);  // view of {2, 3}
```

---

### 3. `zeta/memory/byte_buffer.h`

`ByteBuffer` owns binary data while allowing callers to append chunks and
consume a readable prefix. It has no transport, framing, or protocol policy.

```cpp
#include <zeta/memory/byte_buffer.h>

zeta::ByteBuffer buffer;
buffer.Append("header");
buffer.Append(std::span<const std::byte>(payload.data(), payload.size()));

auto readable = buffer.ReadableBytes();
if (readable.size() >= frame_size) {
    ParseFrame(readable.first(frame_size));
    buffer.Consume(frame_size);
}
```

`Consume()` returns `false` without changing the buffer when the requested
prefix is larger than the readable data. `Reserve()` retains capacity across
`Clear()` and prefix compaction.

`ByteBufferView` is a non-owning view over readable bytes. `Subspan()` and
`AsStringView()` inspect or slice data without copying; the view is invalidated
when its source buffer reallocates or is destroyed.

---

### 4. `zeta/memory/memory_pool.h` and `object_pool.h`

`MemoryPool` reuses aligned fixed-size raw blocks in chunks. `ObjectPool<T>`
adds construction and destruction for typed objects without requiring a
general-purpose allocator at each call site.

```cpp
#include <zeta/memory/object_pool.h>

zeta::ObjectPool<Node> nodes(128);
Node* node = nodes.Create(/* constructor arguments */);
Use(node);
nodes.Destroy(node);
```

Pool storage is released by the pool destructor. Outstanding objects must be
destroyed before the pool is destroyed; `MemoryPool::Clear()` invalidates all
outstanding raw blocks.

`ResourceBudget` can be shared across buffers and pools to limit a request or
tenant's memory. `ByteBuffer::TryAppend()` and `TryReserve()` return
`ResourceExhausted` when allocation exceeds the budget. `BudgetAllocator<T>`
also supports standard containers:

```cpp
#include <zeta/memory/budget_allocator.h>

zeta::ResourceBudget budget({.memory_bytes = 1024 * 1024});
std::vector<int, zeta::BudgetAllocator<int>> values{
    zeta::BudgetAllocator<int>(&budget)};
```

The budget must outlive its containers. Accounting includes each live
allocation: buffer growth temporarily charges both old and new storage, and
alias appends charge their temporary snapshot. A growth request can therefore
fail even if its final capacity fits the limit. `Clear()` retains buffer
capacity and its charge; destruction releases it. Pool budgets count backing
chunks rather than active objects or tracking metadata.

---

### 5. `zeta/memory/any_invocable.h`

Move-only owning callable wrapper for cases where `function_ref` is too short-lived
and `std::function` is too copy-oriented.

```cpp
#include <zeta/memory/any_invocable.h>

zeta::AnyInvocable<int(int)> fn =
    [offset = std::make_unique<int>(40)](int x) { return x + *offset; };

int answer = fn(2);  // 42
```

---

### 6. `zeta/memory/bind_front.h`

Front-binds leading arguments without the ceremony or type-erasure cost of `std::bind`.

```cpp
#include <zeta/memory/bind_front.h>

auto add_40 = zeta::bind_front([](int a, int b) { return a + b; }, 40);
int answer = add_40(2);  // 42
```

---

### 5. `zeta/strings/str_cat.h` — `StrCat` / `StrAppend`

Efficient variadic concatenation. Unlike `a + b + c` (which creates intermediate temporaries), `StrCat` pre-computes the total length and performs **one allocation**.

```cpp
#include <zeta/strings/str_cat.h>

std::string s = zeta::StrCat("x = ", 10, ", y = ", 3.14, ", ok = ", true);
// s == "x = 10, y = 3.14, ok = true"

// Append to existing string (single reallocation)
std::string buf = "log: ";
zeta::StrAppend(buf, "event=", event_id, ", ts=", timestamp);
```

Supported types: `const char*`, `std::string`, `std::string_view`, `char`, `bool`, all integral types, `float`, `double`.

`zeta::Format` accepts the same arguments with `{}` or positional `{N}`
placeholders. Invalid or unavailable placeholders remain in the output:
`Format("{} {}", 1)` returns `"1 {}"`, and `Format("{9999999999}", 1)`
returns the original placeholder. Positional indices do not advance the
automatic index. With no arguments, the input is copied literally.

---

### 6. `zeta/strings/str_split.h` — `StrSplit`

Zero-copy split yielding `std::string_view` pieces. No heap allocations, no substring copies.

`SkipEmpty` skips consecutive delimiters iteratively, keeping stack usage
constant even for long runs of empty pieces.

```cpp
#include <zeta/strings/str_split.h>

// By single character
for (auto part : zeta::StrSplit("a,b,c", ','))
    std::cout << part << "\n"; // "a", "b", "c"

// By multi-character string
for (auto part : zeta::StrSplit("key=>value=>flag", "=>"))
    std::cout << part << "\n"; // "key", "value", "flag"

// By any character in a set
for (auto part : zeta::StrSplit("x, y; z", ByAnyChar{",; "}, SkipEmpty))
    std::cout << part << "\n"; // "x", "y", "z"
```

**Options (compile-time, zero-cost):**
| Option | Effect |
|--------|--------|
| `SkipEmpty` | Omit empty pieces between consecutive delimiters |
| `MaxSplits_t{N}` | Stop after producing `N` pieces (remainder in last piece) |

```cpp
// Split into at most 3 pieces
for (auto p : StrSplit("a:b:c:d:e", ':', MaxSplits_t{3}))
    // produces: "a", "b", "c:d:e"
```

---

### 7. `zeta/strings/str_join.h` — `StrJoin`

Join elements of a range with a delimiter. Pre-computes total length for a single allocation.

```cpp
#include <zeta/strings/str_join.h>

std::vector<std::string> v = {"a", "b", "c"};
std::string s = zeta::StrJoin(v, ", ");   // "a, b, c"

std::vector<int> nums = {1, 2, 3, 4};
std::string csv = zeta::StrJoin(nums, ","); // "1,2,3,4"

// Initializer list
std::string dash = zeta::StrJoin({"x", "y", "z"}, "-"); // "x-y-z"
```

---

### 8. `zeta/strings/str_utils.h` — Predicates, Stripping, Replacement

```cpp
#include <zeta/strings/str_utils.h>

// ── Predicates ──
bool ok = zeta::StartsWith("hello world", "hello");      // true
bool ok = zeta::EndsWith("file.txt", ".txt");             // true
bool ok = zeta::StrContains("hello world", "lo wo");      // true
bool ok = zeta::StartsWithIgnoreCase("Hello", "hello");   // true

// ── Stripping (returns string_view, zero-copy) ──
auto sv = zeta::StripPrefix("--verbose", "--");           // "verbose"
auto sv = zeta::StripSuffix("data.tar.gz", ".gz");        // "data.tar"
auto sv = zeta::StripAsciiWhitespace("  hello  ");        // "hello"

// ── Case conversion ──
std::string lo = zeta::AsciiStrToLower("Hello World!");   // "hello world!"
std::string hi = zeta::AsciiStrToUpper("Hello World!");   // "HELLO WORLD!"

// ── Replacement ──
std::string s = zeta::StrReplaceFirst("a,b,c", ",", "|");  // "a|b,c"
std::string s = zeta::StrReplaceAll("a,b,c", ",", "|");    // "a|b|c"
```

---

### 9. `zeta/container/flat_hash_map.h` & `flat_hash_set.h`

Swiss Table hash containers. Typically **2–3× faster** than `std::unordered_map` with ~30% less memory.

**Why it's faster:**
- **Flat storage** — all slots in a contiguous array (cache-friendly)
- **1-byte metadata per slot** — 16 slots probed in a single SIMD instruction
- **Open addressing** — no pointer-chasing linked lists

```cpp
#include <zeta/container/flat_hash_map.h>
#include <zeta/container/flat_hash_set.h>

// ── Map ──────────────────────────────────────────────
zeta::flat_hash_map<std::string, int> m;
m["alpha"] = 1;
m["beta"]  = 2;

// try_emplace — key + value args, no value constructed if key exists
auto [it, ok] = m.try_emplace("gamma", 3);

// insert_or_assign — overwrite if key exists
m.insert_or_assign("alpha", 100);  // now m["alpha"] == 100

for (const auto& [k, v] : m)
    std::cout << k << " = " << v << "\n";

// const-correct lookup
const auto& cm = m;
auto cit = cm.find("alpha");  // returns const_iterator

// ── Set ──────────────────────────────────────────────
zeta::flat_hash_set<int> s = {1, 2, 3, 4, 5};
if (s.contains(3)) { /* ... */ }
s.erase(2);

// ── Heterogeneous lookup (no temporary std::string!) ─
struct TransparentHash {
    using is_transparent = void;
    size_t operator()(std::string_view sv) const noexcept {
        return std::hash<std::string_view>{}(sv);
    }
};
struct TransparentEq {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept {
        return a == b;
    }
};

zeta::flat_hash_map<std::string, int, TransparentHash, TransparentEq> hm;
hm["hello"] = 42;
auto it = hm.find("hello"sv);  // no std::string constructed!
```

The flat tables use 7-bit fingerprint control bytes, SIMD group matching, and
triangular group probing. The maximum load factor is `0.875`; `load_factor()`
reports the current ratio. Insertion can invalidate all iterators when it
 grows or rebuilds the table, while an insertion that does not rehash keeps
 them valid. Erasing invalidates the erased iterator. `rehash()` and `reserve()`
invalidate all flat-table iterators. Rehashing provides the strong guarantee
for copyable values and the basic guarantee for move-only values.

For bulk loading, use `insert_range(first, last)`. Node tables additionally
support `extract()` and node-handle `insert()`, so a value can move between
tables without reconstructing its heap allocation.

---

### 10. `zeta/container/fixed_array.h` — `FixedArray<T, N>`

Runtime-sized fixed array with inline storage for small counts and heap spill for larger ones.

```cpp
#include <zeta/container/fixed_array.h>

zeta::FixedArray<int, 8> values(4, 7);
values[2] = 42;

for (int v : values) {
    std::cout << v << "\n";
}
```

### 8. `zeta/status/result.h`

`zeta::Result<T>` is an alias for `zeta::StatusOr<T>` when a result-oriented name is clearer in application code.

```cpp
#include <zeta/status/result.h>

zeta::Result<int> ParseInt(std::string_view s);
```

`ZETA_RETURN_IF_ERROR` works in functions returning `Status` or `StatusOr<T>`,
including `StatusOr<void>` and move-only values. It evaluates its status
expression once and evaluates streamed annotations only on error:

```cpp
#include <zeta/status/status_macros.h>

zeta::Status CheckConfig();
zeta::StatusOr<int> ReadCount();

zeta::StatusOr<int> LoadCount() {
    ZETA_RETURN_IF_ERROR(CheckConfig()) << "loading count";
    return ReadCount();
}
```

### `zeta/status/status_chain.h` — Error Context and Causes

`StatusChain` preserves the compact `Status` ABI while allowing service code
to attach context and underlying causes before flattening into `StatusOr`.

```cpp
auto status = zeta::ChainStatus(zeta::InternalError("request failed"))
                  .AddContext("loading profile")
                  .CausedBy(zeta::UnavailableError("database unavailable"))
                  .ToStatus();
```

Use `ContainsCode()` when matching an error anywhere in the chain instead of
parsing flattened message text.

**Full API surface:**
| Method | Description |
|--------|------------|
| `find(key)` | Heterogeneous lookup, const + non-const |
| `contains(key)` | Fast membership test, `const` |
| `count(key)` | Returns 0 or 1 |
| `at(key)` | Bounds-checked access, const + non-const |
| `operator[]` | Insert-or-access (map only) |
| `insert(pair)` | Insert if key not present |
| `emplace(args...)` | In-place construction |
| `try_emplace(key, args...)` | Key + value args, no value constructed if duplicate |
| `insert_or_assign(key, value)` | Overwrite if key exists (map only) |
| `erase(key)` | Heterogeneous erase |
| `erase(iterator)` | Erase by position |
| `erase(first, last)` | Erase iterator range |
| `clear()` | Remove all elements |
| `swap(other)` | O(1) pointer swap |
| `reserve(n)` / `rehash(n)` | Pre-allocate buckets |
| `load_factor()` / `max_load_factor()` | Inspect the 7/8 load policy |
| `hash_function()` / `key_eq()` | Inspect the configured hash and equality objects |
| `insert_range(first, last)` | Bulk insertion from an iterator range |
| `extract()` / node `insert()` | Transfer node-table values without reconstruction |
| `merge(source)` | Transfer non-duplicate nodes between node tables |
| `==` / `!=` | Value equality comparison |

---

### 7. `zeta/container/inlined_vector.h` — `InlinedVector<T, N>`

A `std::vector` with **small-buffer optimization**. Up to `N` elements are stored **inside the object** (on the stack), avoiding heap allocation entirely. When the size exceeds `N`, elements are transparently moved to the heap.

```cpp
#include <zeta/container/inlined_vector.h>

// Up to 8 elements stored inline — no heap allocation
zeta::InlinedVector<int, 8> v = {1, 2, 3};

v.push_back(4);          // still inline
v.push_back(5);          // still inline
// ... up to 8

v.push_back(9);          // 9th element → moves to heap (transparent)
// v now has heap-backed storage with capacity ≥ 16

v.shrink_to_fit();       // if size ≤ 8, moves back to inline storage

// Full std::vector API:
v.emplace_back(10);
v.insert(v.begin(), 0);
v.erase(v.begin() + 2);
v.resize(3);
v.reserve(100);
```

`emplace_back()` constructs the new element before relocating existing elements
during growth, so its arguments may borrow existing elements or their subobjects.
Relocation copies when a throwing move has a copy alternative, and failed growth
destroys all newly constructed elements. If a move-only element's move throws,
old values may be moved from, while the vector retains valid object lifetimes.
Appending with available capacity keeps the direct construction path.

**When to use:** Replace `std::vector<T>` with `InlinedVector<T, N>` when most instances hold ≤ N elements. Common choices:
| N | Typical use |
|---|------------|
| 4–8 | Function arguments, small collections |
| 16–32 | Token lists, path components, word buffers |
| 64–128 | Per-request buffers, line readers |

---

### 11. `zeta/metrics/metrics.h` — Counters, Gauges, and Histograms

Metrics are local, thread-safe instruments. Zeta intentionally does not impose
a global registry or wire format, so applications can export snapshots to
Prometheus, OpenTelemetry, logs, or an internal backend.

```cpp
zeta::metrics::Counter requests;
zeta::metrics::Gauge in_flight;
zeta::metrics::Histogram latency({1'000'000, 10'000'000, 100'000'000});

requests.Increment();
in_flight.Add(1);
{
    zeta::metrics::ScopedTimer timer(latency);
    in_flight.Add(-1);
}
auto snapshot = latency.Snapshot();
```

Histogram bounds are inclusive and the final bucket captures overflow samples.
`ScopedTimer` records monotonic elapsed nanoseconds.

### `zeta/container/` — Small Maps, Caches, and Intrusive Lists

`SmallMap<Key, Value, N>` keeps entries in `InlinedVector` storage and is a
good fit for metadata and configuration maps that usually contain only a few
keys. `LruCache`/`LRUCache` and `LfuCache`/`LFUCache` provide non-thread-safe
bounded caches; `Find()` returns a pointer and updates recency/frequency while
supporting values that are not copyable. `IntrusiveList` links caller-owned
objects through an embedded hook and never takes ownership.

```cpp
#include <zeta/container/lfu_cache.h>
#include <zeta/container/lru_cache.h>
#include <zeta/container/small_map.h>

zeta::SmallMap<std::string, std::string, 8> metadata;
metadata["tenant"] = "acme";

zeta::LRUCache<std::string, Payload> cache(1024);
cache.Put("key", payload);
if (auto* value = cache.Find("key")) Use(*value);
```

---

### 12. `zeta/futures/future.h` — Future / Promise Composition

`Future<T>` is a single-consumer result chain. `Then()` runs only for successful
values, while `ThenTry()` receives the complete `StatusOr<T>` and is useful for
fan-in or error-aware adapters.

```cpp
auto [promise, future] = zeta::makePromiseContract<int>();
zeta::CancellationSource cancellation;

auto result = std::move(future).GetFor(
    std::chrono::milliseconds(100), cancellation.GetToken());
// result is either the value, DeadlineExceeded, or Cancelled.
```

`Executor` is an independent scheduling interface. Use `InlineExecutor` for
deterministic execution or `ThreadPoolExecutor` for basic background work.
`TaskGroup` adds structured cancellation and joining; task exceptions are
reported by `Wait()` and trigger group cancellation.

`TaskGroup(executor, &budget)` limits queued tasks through a shared
`ResourceBudget` and records each task's thread CPU time. A task reserves one
`queue_items` slot on admission and releases it when execution starts or the
executor discards it. Running tasks no longer occupy a queue slot; cancelling
a queued task keeps its charge until it is dequeued or discarded. A rejected
admission returns `ResourceExhausted` without cancelling accepted tasks.

Use `SpawnStatus()` for a callback returning `Status`: its first error is
reported by `Wait()` and cancels peers. An executor that discards an accepted
task produces `Cancelled` instead of leaving `Wait()` blocked. CPU charges and
captured-resource destruction complete before `Wait()` returns. The budget
must outlive the group; CPU limits apply cooperatively at task boundaries.
The group does not charge its scheduling metadata or callable allocations to
`memory_bytes`; use budgeted buffers, pools, or allocators for captured data.

`AsyncQueue<T>` connects producers and consumers through `Future<T>`:

```cpp
zeta::AsyncQueue<Message> queue(128);
auto next = queue.Receive(cancellation.GetToken());
if (auto result = std::move(next).GetFor(timeout, cancellation.GetToken());
    result.ok()) {
    Handle(*result);
}
```

Closing an async queue rejects new sends, drains already buffered values, and
completes pending receives with the supplied status. It has no transport or
service-specific semantics.

Pass a `ResourceBudget*` as the second constructor argument to bound queue
memory and outstanding work across multiple queues. Both buffered values and
pending receivers consume one `queue_items` slot; receivers release it on
delivery, cancellation, or close. If a slot or memory allocation is denied,
`Receive()` returns a ready Future with `ResourceExhausted`. Reading a buffered
value does not allocate a waiter, so a full memory budget still permits draining.
Direct delivery to an existing receiver does not need an additional slot.

The memory charge covers the queue state and its shared control block, deque
blocks and maps, waiter objects and control blocks, and waiter list nodes.
Future states, cancellation registrations, status message allocations, and heap
storage owned by `T` are outside this accounting. The budget must outlive the
queue and all concurrent operations, including cancellation callbacks. Buffered
values keep their queue-item charge after close until drained or destroyed.

For C++20 coroutine-based composition, include `zeta/futures/coroutine.h` and
return `zeta::Coroutine<T>` from the coroutine function. Awaiting a Future
returns a `StatusOr<T>`, so errors can be propagated without exceptions:

```cpp
zeta::Coroutine<int> AddOne(zeta::Future<int> input) {
    auto result = co_await std::move(input);
    if (!result.ok()) co_return result.status();
    co_return result.value() + 1;
}

auto [promise, input] = zeta::makePromiseContract<int>();
auto output = AddOne(std::move(input)).GetFuture();
promise.SetValue(41);
auto result = std::move(output).Get();  // 42
```

The complete runnable version is
[`examples/futures_coroutine.cpp`](./examples/futures_coroutine.cpp).

Cancellation is cooperative: it stops the caller's wait and does not forcibly
terminate a producer or continuation. `Via()` borrows its `Executor`; the
executor must outlive the `SemiFuture` and all continuations scheduled on it.

### `zeta/synchronization/once.h` — One-Time Initialization

`CallOnce(flag, initializer)` completes a `OnceFlag` only after the initializer
returns successfully. An exception propagates to that caller, and another call
can retry. Concurrent attempts are serialized; all successful returns observe
the initializer's writes. This follows `std::call_once` retry semantics and
changes the earlier behavior that marked a failed attempt as complete.
`CallOnce` may also propagate a lock failure, even for a `noexcept` initializer.

### `zeta/synchronization/channel.h` — Thread-Safe Message Passing

`Channel<T>` is a mutex-protected queue with blocking and non-blocking send and
receive operations. A capacity of zero creates an unbounded queue; closing a
channel rejects new values, wakes waiters, and lets consumers drain queued
values. `BoundedQueue<T>` provides mutex-protected, non-blocking fixed-capacity
operations when callers prefer explicit full/empty results.

```cpp
#include <zeta/synchronization/channel.h>

zeta::Channel<std::string> messages(128);
messages.Send("ready");
if (auto message = messages.TryReceive()) {
    Handle(*message);
}
messages.Close();
```

`Channel<T>` supports move-only values. `Receive()` returns `std::nullopt` only
when the channel is closed and empty.

`Channel<T>` and `BoundedQueue<T>` accept a borrowed `ResourceBudget*` after the
capacity argument. They charge deque blocks and maps to `memory_bytes` and
buffered values to `queue_items`. Enqueue operations return `false` if storage
allocation fails; other value-construction exceptions propagate and roll back
the reserved queue slot. Constructors can throw `std::bad_alloc`, including
when the standard library allocates initial deque storage. Clearing or draining
releases queue slots; retained deque storage stays charged until deallocated.
The budget must outlive the queue. Heap storage owned by `T` is not included.

If a blocking sender fails after being admitted, the channel wakes another
sender for the available slot. Budget exhaustion rejects an enqueue instead
of waiting for another component to return shared budget.

`LockFreeQueue<T>` is a bounded MPMC queue for `TryPush()` and `TryPop()` when
callers need lock-free progress and can handle a full or empty result. Its
capacity is rounded up to a power of two, and `T` must be nothrow-movable.

### `zeta/service/` — Request Context and Propagation

`RequestContext` carries request IDs, Trace IDs, W3C Trace Context, metadata,
deadlines, and cooperative cancellation state. Child contexts inherit the
request state while being allowed to tighten the deadline. Metadata is bounded
to 64 entries, 128-byte keys, and 4096-byte values. Generic metadata carriers
can be used by HTTP and RPC adapters without coupling Zeta to a transport
implementation.

```cpp
zeta::CancellationSource cancellation;
auto context = zeta::RequestContext::WithTimeout(
    zeta::Duration::Seconds(2), cancellation.GetToken());
if (!context.SetRequestId("request-42").ok()) return 1;
if (!context.SetMetadata("tenant", "acme").ok()) return 1;

zeta::RequestContext::Metadata headers;
if (!zeta::InjectRequestContext(context, headers).ok()) return 1;
auto downstream = zeta::ExtractRequestContext(headers);
if (!downstream.ok()) return 1;
```

`TraceContext::ParseTraceParent()` accepts W3C `traceparent` values and
`zeta::WithRequestContext()` from `service/log_adapter.h` adds request, trace,
and span fields to structured logs without coupling `zeta::log` to services.

`RequestTaskGroup` binds structured task lifetime to a `RequestContext`. Tasks
receive a derived context with the request and group cancellation sources
combined, and expired requests are rejected before scheduling:

```cpp
zeta::RequestTaskGroup tasks(executor, context);
tasks.Spawn([](const zeta::RequestContext& task_context) {
    if (!task_context.Check().ok()) return;
    // Child work observes request and group cancellation.
});
```

It automatically uses the context's budget for queued-task admission and CPU
accounting. Requests cancelled or expired while queued skip their callback and
report that status through `Wait()`. Task CPU time is recorded even on exception
exits, and nested `RequestCall`/`RequestRetry` operations sharing the budget
charge each CPU interval once. `PendingTasks()` includes queued and running
tasks, while the queue budget counts only tasks awaiting execution.

`RequestRetry` applies a `RetryPolicy` without losing request cancellation or
deadline state. Its default predicate retries transient
`Unavailable`/`ResourceExhausted`/`Aborted` failures:

```cpp
zeta::RequestRetry retry(context, policy);
auto result = retry.Run([](const zeta::RequestContext& task_context) {
    return CallBackend(task_context);
});
```

`CircuitBreaker` exposes a move-only permit. Successful calls close or
recover the breaker; failed or abandoned permits count as failures. Explicit
`Permit::Ignore()` completes a neutral outcome such as cancellation, deadline
expiry, or local rejection without changing failure/recovery counts. An ignored
half-open probe releases its slot for another probe and leaves the breaker
half-open. Context-aware `Acquire()` rejects cancelled and expired requests before
opening a backend call.

```cpp
zeta::CircuitBreaker breaker;
auto permit = breaker.Acquire(context);
if (!permit.ok()) return permit.status();
auto result = CallBackend(context);
if (result.ok()) permit->Success();
else permit->Failure();
```

`Bulkhead` limits concurrent backend calls with request-aware Permit
acquisition. A full bulkhead waits until capacity is released, or returns
cancelled/deadline-exceeded when the request can no longer wait:

```cpp
zeta::Bulkhead backend_slots(64);
auto slot = backend_slots.Acquire(context);
if (!slot.ok()) return slot.status();
return CallBackend(context);  // slot releases at scope exit
```

`RequestCall` composes all four policies at one backend boundary: it acquires
the bulkhead first, then the breaker, runs the request-aware retry loop, and
records the final outcome on the breaker.

```cpp
zeta::RequestCall call(context, policy, &breaker, &backend_slots);
auto result = call.Run([](const zeta::RequestContext& ctx) {
    return CallBackend(ctx);
});
```

Attach a `ResourceBudget` to the context to share CPU accounting across retries
and child calls:

```cpp
zeta::ResourceBudget budget({.cpu_time = zeta::Duration::Milliseconds(20)});
zeta::RequestCall call(context.WithBudget(&budget), policy);
```

`RequestRetry` and `RequestCall` measure the calling thread's CPU time for each
synchronous operation. Sleep, I/O waits, and retry backoff do not consume the
CPU limit. Exception exits are charged while preserving the original exception;
nested calls sharing a budget charge each CPU interval once. An explicit budget
argument also replaces the budget in the context passed to the operation and
its children. `RequestContext::Check()` reports exhausted CPU budgets after
cancellation and deadline checks; a zero limit rejects work before admission.

Enforcement is cooperative at operation boundaries: it cannot interrupt an
operation, and work on other threads needs its own budgeted call boundary.
Budgets are borrowed and must outlive all calls and contexts. Reaching a finite
CPU limit exhausts it. `ThreadCpuClock::Now()` returns `nullopt` if the platform
does not support thread CPU time or an OS read fails; budgeted calls report
`Unavailable` rather than substituting wall time or process CPU time.

---

## Design Principles

1. **Modern C++ first.** C++20 throughout — concepts, `if constexpr`, `constexpr` where possible, `[[no_unique_address]]`, `std::to_chars`, fold expressions.

2. **Zero-cost abstractions.** Template flags (e.g. `SkipEmpty`, `MaxSplits`) are compile-time, not runtime booleans. SIMD backend selection uses `if constexpr`.

3. **Const-correctness.** `const_iterator` is a distinct type. `find`/`contains`/`count` have proper `const` overloads. Heterogeneous lookup works on `const` tables.

4. **Heterogeneous by default.** Any lookup/erase/count method templates on the key type, constrained with transparent hash/equal detection.

5. **Production reliability.** 68 CTest targets, sanitizer presets, fuzz targets, and move-only type coverage. Exception-safe insert paths and explicit iterator invalidation semantics.

---

## Performance (Micro-benchmarks)

Measured on Apple M1, clang-16, Release build. Results are indicative — always benchmark with your own workload.

| Benchmark | `std::unordered_map` | `zeta::flat_hash_map` | Speedup |
|-----------|:---:|:---:|:---:|
| Insert 1M int→int | 48 ms | 21 ms | **2.3×** |
| Lookup 1M (hit) | 22 ms | 9 ms | **2.4×** |
| Erase 500k | 18 ms | 8 ms | **2.3×** |
| Memory (1M pairs) | 48 MB | 32 MB | **33% less** |

The benchmark suite also includes `time/retry` control-flow coverage so retry/backoff policies can be measured alongside container hot paths.

Futures and coroutine benchmarks can be built and run with:

```bash
cmake -S . -B build-bench -DZETA_BUILD_BENCHMARKS=ON -DZETA_BUILD_TESTS=OFF
cmake --build build-bench --target futures_bench
./build-bench/benchmarks/futures_bench
```

`futures_bench` covers promise/future completion, continuation dispatch,
thread-pool scheduling, fan-in operations, cancellation registration, delayed
tasks, coroutine `co_await`, and a `std::future` baseline. Fan-in benchmarks
complete every input before the next iteration so pending continuations do not
spill into later samples.

Container and memory baselines can be built and run with:

```bash
cmake --build build-bench --target flat_hash_map_bench container_memory_bench
./build-bench/benchmarks/container_memory_bench --benchmark_min_time=0.01s
./build-bench/benchmarks/flat_hash_map_bench --benchmark_min_time=0.01s
```

`container_memory_bench` covers `std::vector` versus `InlinedVector`,
`SmallMap` versus `std::unordered_map`, fixed-block `MemoryPool` versus
`operator new`, `ObjectPool` versus new/delete, and `ByteBuffer` append/consume
paths. The pool benchmarks reserve their steady-state capacity before timing so
allocation growth is measured separately from reuse.

Concurrency queue baselines can be built and run with:

```bash
cmake --build build-bench --target concurrency_bench
./build-bench/benchmarks/concurrency_bench --benchmark_min_time=0.01s
```

`concurrency_bench` covers lock-free queue SPSC/MPMC throughput, mutex queue
contention, blocking channel send/receive and close/drain behavior, plus
`AsyncQueue` pending receives, cancellation, waiter cancellation batches, and
bounded/unbounded buffering.

Cache baselines can be built and run with:

```bash
cmake --build build-bench --target cache_bench
./build-bench/benchmarks/cache_bench --benchmark_min_time=0.01s
```

`cache_bench` measures LRU/LFU hot-key hits and insertion/eviction churn at
capacities 16, 128, and 1024. Each cache is populated before timing starts;
each churn iteration inserts eight times the cache capacity in new keys into
the full cache. Initialization and destruction are excluded from the timing.
LFU hits reuse list nodes, but creating a new frequency bucket may still
allocate. The results expose the remaining cost of frequency updates.

| Benchmark | `std::vector` | `zeta::InlinedVector<T,8>` | Benefit |
|-----------|:---:|:---:|:---:|
| Create 1M (size ≤ 3) | 1M allocs | **0 allocs** | No heap |
| Push 1000× (avg size 5) | 7-8 allocs/iter | **0 allocs/iter** | No heap |

---

## License & Contributing

MIT License. Contributions welcome — open an issue or PR with benchmarks and tests.
