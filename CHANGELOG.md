# Changelog

All notable changes to Zeta are documented here.

## [Unreleased]

### Added

- Optional `zeta_task_service` business application: tenant-scoped text tasks,
  bounded input storage and history, fair dispatch, concurrency isolation,
  task/tenant CPU budgets, request propagation, cancellation, retries, circuit
  breaking, and drain/cancel shutdown. Enable `ZETA_BUILD_APPS`; CI presets also
  build its scenario and CLI integration tests.
- `CircuitBreaker::Permit::Ignore()` for neutral outcomes. It preserves failure
  and recovery counts and releases a half-open probe for another attempt;
  abandoned permits continue to count as failures.
- `zeta::service::RequestContext` for request-scoped IDs, Trace IDs, metadata,
  deadlines, and cooperative cancellation.
- Generic request-context propagation helpers for HTTP and RPC metadata
  carriers.
- W3C `traceparent` parsing, metadata size limits, and optional structured-log
  correlation through `zeta/service/log_adapter.h`.
- Standalone `futures/cancellation.h` for lightweight cancellation consumers.
- Generic `zeta::ByteBuffer` for owning binary storage with prefix consumption.
- Thread-safe `zeta::Channel<T>` with bounded/unbounded queues, blocking
  operations, move-only value support, and explicit close semantics.
- `ByteBufferView` for non-owning zero-copy byte inspection and slicing.
- Chunked `MemoryPool` and typed `ObjectPool<T>` for reusable allocations.
- `SmallMap`, `IntrusiveList`, LRU/LFU caches, a non-blocking
  `BoundedQueue<T>`, and a bounded MPMC `LockFreeQueue<T>`.
- Independent `Executor`/`ThreadPoolExecutor` scheduling primitives and
  structured `TaskGroup` cancellation/joining.
- `AsyncQueue<T>` for Future-based receive, bounded buffering, close
  propagation, and cancellation-aware pending receivers.
- C++20 coroutine adapters in `zeta/futures/coroutine.h`, including
  `zeta::Coroutine`, Future `co_await`, and coroutine fan-in helpers.
- Container and memory performance baselines for hash maps, inline vectors,
  fixed-block pools, object pools, and byte buffers.
- Futures and executor stress coverage plus a `futures_bench` microbenchmark
  for completion, continuation, fan-in, cancellation, scheduling, and
  coroutine-await paths.

### Changed

- Task-service cancel shutdown now interrupts a concurrent drain before waiting
  for worker joins. Circuit outcomes are recorded from the final published task
  status, so cancellation, timeout, and local resource/input rejection do not
  reset failures or falsely recover a half-open circuit. Added regression,
  concurrent-probe, installed-consumer, and neutral-outcome benchmark coverage.
- `StatusBuilder` now converts directly to `StatusOr<T>`, allowing
  `ZETA_RETURN_IF_ERROR` to propagate plain or streamed errors from result-returning
  functions, including void and move-only result types. Existing `Status`
  returns and annotation behavior are preserved without another header dependency.
- `InlinedVector::emplace_back()` now constructs the appended element before
  relocation, preserving arguments that alias existing elements, subobjects,
  or character storage. Growth uses copy relocation when moving may throw and
  copying is available, and cleans up all new elements on failure. Throwing
  moves of move-only elements may change old values but retain valid lifetimes.
- `CallOnce()` now completes its flag only after a successful initializer;
  exceptions propagate and allow later callers to retry, matching
  `std::call_once`. This replaces the earlier attempt-once behavior. The function
  also forwards its callable and no longer promises `noexcept` based solely on
  the initializer, allowing lock failures to propagate. Added standard-library
  baselines for completed calls and retry after exception.
- B-tree move construction and assignment now leave the source empty and
  reusable. Insertion lazily recreates the source root, preserving `noexcept`
  moves for both `btree_map` and `btree_set`.
- `Format()` now checks positional-index arithmetic and preserves invalid or
  unavailable placeholders instead of dropping their text. `StrSplit()` with
  `SkipEmpty` skips empty pieces iteratively, avoiding stack overflow for long
  delimiter runs while retaining its existing piece-limit behavior.
- Floating-point `hash_combine()` now reads only the value's width, normalizes
  signed zero, and uses the standard value hash for extended types wider than
  64 bits. Hashes of `float`, negative zero, and extended floating values may
  change; non-zero `double` values retain their existing representation hash.
- `TaskGroup` now accepts a shared queue/CPU budget; `RequestTaskGroup` uses
  its context's budget automatically. Queued tasks release quota at execution
  or discard, and CPU charges and captured-resource cleanup finish before
  `Wait()`. `SpawnStatus()` preserves task errors, discarded tasks report
  cancellation, and queued request cancellation/expiry is reported by `Wait()`.
- `BoundedQueue`, `Channel`, and `AsyncQueue` now charge deque storage against
  memory budgets and roll back queue slots on failed enqueues. `AsyncQueue`
  also charges its state and waiter storage, bounds pending receivers through
  the shared queue-item budget, and releases their quota on delivery, cancel,
  or close. Buffered receives no longer allocate a waiter.
- Failed blocking `Channel::Send()` operations now wake another waiting
  sender instead of leaving available channel capacity unused.
- Request CPU budgets now measure thread CPU time rather than wall time,
  charge exception exits, and avoid duplicate charges for nested calls.
  Explicit budget overrides propagate to operation contexts and children;
  zero and exhausted limits reject admission through `RequestContext::Check()`.
- `ByteBuffer` now uses `BudgetAllocator` to reserve actual allocation bytes
  before allocation, including copies, alias snapshots, and the peak storage
  during growth. Appends with available tail space preserve the readable address.
- Removed the application-service dependency from `zeta::log`; request-context
  enrichment now lives in an optional service-side adapter.
- `CancellationToken` remains usable without Future and now supports
  cancellation registrations for generic asynchronous components.
- Future completion, continuation dispatch, and cancellation registration now
  synchronize concurrent completion/cancellation/reset races.
- LFU frequency updates now splice existing list nodes between buckets, avoiding
  a list-node allocation on every cache hit. Minimum-frequency updates on hits
  no longer scan the frequency buckets.
- `ObjectPool` reuses active-set tracking nodes across create/destroy cycles,
  reducing steady-state bookkeeping allocations without changing its API.
- `ByteBuffer` append now reuses available tail capacity before compacting a
  consumed prefix, reducing data movement in streaming read/consume loops.
- Added synchronization and asynchronous queue benchmarks covering SPSC/MPMC
  throughput, blocking channel drain, buffering, pending receives, and waiter
  cancellation batches.
- `AsyncQueue` removes cancelled waiters through stable list iterators, avoiding
  a linear scan of all pending receivers during cancellation.
- Added a CI ThreadSanitizer preset and Linux Clang workflow job for the
  concurrency test suite.
- Added portable fuzz smoke coverage for flat hash containers, `ByteBuffer`,
  and `AsyncQueue` operation sequences.
- Added a benchmark smoke CI job for hash, container/memory, and concurrency
  hot paths.
- Added LRU/LFU cache benchmarks for hot-key hits and insertion/eviction churn,
  including cache benchmark smoke coverage in CI.
- Fixed built-in `Int128::Abs()` truncation for values with non-zero high bits
  and removed signed-overflow undefined behavior from fixed-width arithmetic.
- Cancellation registrations now unlink callback nodes in constant time instead
  of scanning every registered callback during reset.
- `ByteBuffer::Append()` now safely handles spans that alias the buffer's own
  readable storage, including append operations that compact or grow it.
- `FixedArray` and `InlinedVector` now use aligned heap allocation for
  over-aligned element types.
- Flat hash table slots now preserve alignment for over-aligned map keys and
  values during allocation and rehash.
- `InlinedVector` now preserves values when insertion, append, or resize
  arguments alias existing elements across a reallocation or shift.
- Direct `InlinedVector::emplace()` calls now receive the same protection for
  single-element arguments that alias existing storage.
- B-tree lookups now borrow stored keys instead of copying them through a
  `noexcept` accessor, avoiding unnecessary allocations and termination on a
  failed key copy.
- Container capacity calculations now reject overflow and oversized requests
  across `InlinedVector`, `FixedArray`, `MemoryPool`, and hash tables.
- `LockFreeQueue` now rejects capacities whose cell-array size would overflow.
- String concatenation, joining, replacement, and `Cord` growth now check
  length additions before reserving or updating storage sizes.
- `ByteBuffer` alias detection now uses overflow-safe pointer ordering.
- Hash containers now expose load-factor metrics, bulk range insertion, and
  node-table extraction/insertion with transparent heterogeneous lookup
  constraints and triangular fingerprint probing.
- Node hash tables now provide `count()`, map rvalue `operator[]`, and
  exception-aware `merge()` for transferring non-duplicate nodes.
- All hash-table wrappers now preserve and expose configured hash/equality
  objects, with constructors for custom stateful policies.
- Added `RequestTaskGroup`, which combines request and group cancellation,
  propagates `RequestContext` into structured tasks, and rejects expired work
  before scheduling.
- Added `RequestRetry`, which couples retry backoff to request deadlines and
  cancellation and supports `Status` and `StatusOr<T>` operations.
- Added a thread-safe `CircuitBreaker` with closed/open/half-open states,
  single-probe recovery, and request-aware permit acquisition.
- Added request-aware `Bulkhead` isolation with bounded concurrency and
  cancellation/deadline-aware waiting.
- Added `RequestCall` to compose bulkhead admission, circuit-breaker
  permits, request-aware retry, and final outcome recording.
- Package smoke coverage now links every exported module target and includes
  representative headers from the previously untested modules.
- Added a Windows MSVC 2022 configure, build, and test preset to CI.

## [0.13.0] - 2026-07-14

### Added

- `StatusChain` for structured error context, underlying causes, code matching,
  and flattening into existing `StatusOr` flows.

## [0.12.0] - 2026-07-14

### Added

- `CivilDate` and `CivilTime` with leap-year arithmetic and ISO parsing.
- UTC, local, and deterministic fixed-offset time-zone conversion.
- Civil-time formatting and negative Unix timestamp boundary coverage.

## [0.11.0] - 2026-07-14

### Added

- Typed flag parsing for separated values, `float`, and environment-backed
  flags via `ZETA_FLAG_ENV`.
- `ParseCommandLineChecked()` and `ValidateFlags()` for non-exiting startup
  configuration validation.
- Per-flag validators, required flag metadata, and deterministic generated
  help through `FormatFlagsHelp()`.

## [0.10.0] - 2026-07-14

### Added

- New `zeta::debugging` module with `ZETA_ASSERT`, `ZETA_CHECK`, and
  `ZETA_DCHECK` diagnostics.
- Portable `StackTrace` capture and best-effort `Symbolize()` support.
- Failure signal handlers that print raw stack frames for common fatal signals.

## [0.9.0] - 2026-07-14

### Added

- Public `BitGen::seed()` for reproducible stream resets.
- `RandomBit()` and `UniformBits()` for raw random bit generation.
- `Normal()` and `Exponential()` distributions plus deterministic `Shuffle()`.

## [0.8.0] - 2026-07-14

### Added

- New `zeta::functional` module with `Overload`, right-to-left `compose`,
  and left-to-right `pipe` helpers.
- Move-only callable composition coverage using `AnyInvocable`.

## [0.7.0] - 2026-07-13

### Added

- Structured `LogField` records and `LogMessage::WithField()` key/value
  logging.
- `JsonLogFormatter` for JSON-lines output with string escaping.
- `ZETA_LOG_IF` for conditional logging without constructing disabled records.
- Structured record support in the default and rotating file sinks while
  preserving the legacy sink overload.

## [0.6.0] - 2026-07-13

### Added

- Portable compiler, platform, architecture, attribute, optimization, and
  thread-safety annotation helpers in `zeta/base/`.
- `ZETA_DEPRECATED`, `ZETA_MUST_USE_RESULT`, `ZETA_NO_UNIQUE_ADDRESS`,
  `ZETA_ASSUME`, `ZETA_PREFETCH`, and `ZETA_RESTRICT` portability macros.

## [0.5.0] - 2026-07-13

### Added

- ASCII character helpers and case conversion in `zeta/strings/ascii.h`.
- Wildcard matching in `zeta/strings/match.h`.
- C-style escaping and `StatusOr`-based unescaping in
  `zeta/strings/escaping.h`.
- Positional `$0` ... `$9` substitution in `zeta/strings/substitute.h`.

## [0.4.0] - 2026-07-13

### Added

- `zeta::crc`: portable CRC32C computation, streaming extension, tests, and
  fuzz coverage.

## [0.3.0] - 2026-07-13

### Added

- `zeta::algorithm`: container-friendly wrappers for common standard
  algorithms, including search, predicates, sorting, transforms, and numeric
  accumulation.

## [0.2.0] - 2026-07-13

### Added

- `zeta::metrics`: thread-safe `Counter`, `Gauge`, `Histogram`, and
  `ScopedTimer` primitives.
- Cooperative Future cancellation with `CancellationSource`/
  `CancellationToken`, `Promise::Cancel()`, and `Future::GetFor()`.
- Portable fuzz smoke mode, libFuzzer engine selection, and CI fuzz coverage.

### Changed

- Future fan-in combinators now use continuations instead of detached helper
  threads.
- Tests link individual module targets to validate transitive dependencies.
- `Duration` division by zero follows the documented non-throwing behavior.

## [0.1.0]

Initial modular C++20 utility library release.
