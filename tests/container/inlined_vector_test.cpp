#include "zeta/container/inlined_vector.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

struct ThrowingItem {
    static inline int live_count = 0;
    static inline int copy_calls = 0;
    static inline int move_calls = 0;
    static inline int copy_throw_after = -1;
    static inline int move_throw_after = -1;

    int value = 0;

    ThrowingItem() : value(0) { ++live_count; }
    explicit ThrowingItem(int v) : value(v) { ++live_count; }

    ThrowingItem(const ThrowingItem& other) : value(other.value) {
        if (copy_throw_after >= 0 && copy_calls++ >= copy_throw_after) {
            throw std::runtime_error("copy");
        }
        ++live_count;
    }

    ThrowingItem(ThrowingItem&& other) noexcept(false) : value(other.value) {
        if (move_throw_after >= 0 && move_calls++ >= move_throw_after) {
            throw std::runtime_error("move");
        }
        ++live_count;
        other.value = -1;
    }

    ThrowingItem& operator=(const ThrowingItem&) = default;
    ThrowingItem& operator=(ThrowingItem&&) = default;

    ~ThrowingItem() { --live_count; }

    static void Reset() {
        live_count = 0;
        copy_calls = 0;
        move_calls = 0;
        copy_throw_after = -1;
        move_throw_after = -1;
    }
};

struct alignas(64) OverAlignedItem {
    int value = 0;
};

} // namespace

// ═══════════════════════════════════════════════════════════════════
// Construction and basic access
// ═══════════════════════════════════════════════════════════════════

TEST_CASE("InlinedVector: default construction", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v;
    REQUIRE(v.empty());
    REQUIRE(v.size() == 0);
    REQUIRE(v.capacity() >= 4);
}

TEST_CASE("InlinedVector: push_back inline", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v;
    v.push_back(1);
    v.push_back(2);
    v.push_back(3);
    REQUIRE(v.size() == 3);
    REQUIRE(v[0] == 1);
    REQUIRE(v[1] == 2);
    REQUIRE(v[2] == 3);
    REQUIRE(v.capacity() == 4); // still inline
}

TEST_CASE("InlinedVector: push_back overflow to heap", "[inlined_vector]") {
    zeta::InlinedVector<int, 2> v;
    v.push_back(1);
    v.push_back(2);
    REQUIRE(v.capacity() == 2);
    v.push_back(3); // triggers heap allocation
    REQUIRE(v.size() == 3);
    REQUIRE(v[0] == 1);
    REQUIRE(v[1] == 2);
    REQUIRE(v[2] == 3);
    REQUIRE(v.capacity() >= 3);
}

TEST_CASE("InlinedVector: push_back rvalue", "[inlined_vector]") {
    zeta::InlinedVector<std::string, 4> v;
    std::string s = "hello";
    v.push_back(std::move(s));
    REQUIRE(v[0] == "hello");
}

TEST_CASE("InlinedVector: initializer_list", "[inlined_vector]") {
    zeta::InlinedVector<int, 8> v = {1, 2, 3, 4, 5};
    REQUIRE(v.size() == 5);
    REQUIRE(v[2] == 3);
}

TEST_CASE("InlinedVector: emplace_back", "[inlined_vector]") {
    zeta::InlinedVector<std::string, 4> v;
    v.emplace_back(3, 'x');
    REQUIRE(v[0] == "xxx");
}

TEST_CASE("InlinedVector: emplace_back preserves element aliases across growth",
          "[inlined_vector][alias]") {
    zeta::InlinedVector<std::string, 2> values{std::string(128, 'a'), std::string(128, 'b')};
    SECTION("inline to heap") {
        const auto& aliased = values.front();
        auto& appended = values.emplace_back(aliased);
        REQUIRE(appended == std::string(128, 'a'));
        REQUIRE(&appended == &values.back());
        REQUIRE(values.front() == std::string(128, 'a'));
    }
    SECTION("heap to larger heap") {
        values.emplace_back(128, 'c');
        values.emplace_back(128, 'd');
        REQUIRE(values.size() == values.capacity());
        auto& appended = values.emplace_back(values.front());
        REQUIRE(appended == std::string(128, 'a'));
        REQUIRE(values.front() == std::string(128, 'a'));
    }
}

TEST_CASE("InlinedVector: emplace_back preserves subobject and multiargument aliases",
          "[inlined_vector][alias]") {
    zeta::InlinedVector<std::string, 2> values{std::string(128, 'a'), std::string(128, 'b')};
    SECTION("data pointer and size") {
        values.front() = "short";
        values.emplace_back(values.front().data(), values.front().size());
        REQUIRE(values.back() == "short");
    }
    SECTION("substring constructor") {
        values.emplace_back(values.front(), 16, 32);
        REQUIRE(values.back() == std::string(32, 'a'));
    }
    SECTION("integer subobject") {
        ThrowingItem::Reset();
        zeta::InlinedVector<ThrowingItem, 2> items;
        items.emplace_back(7);
        items.emplace_back(8);
        items.emplace_back(items.front().value);
        REQUIRE(items.back().value == 7);
        REQUIRE(items.front().value == 7);
    }
}

TEST_CASE("InlinedVector: emplace_back forwards move-only aliases during growth",
          "[inlined_vector][alias][move_only]") {
    zeta::InlinedVector<std::unique_ptr<int>, 2> values;
    values.emplace_back(std::make_unique<int>(42));
    values.emplace_back(std::make_unique<int>(7));
    int* original = values.front().get();
    auto& appended = values.emplace_back(std::move(values.front()));
    REQUIRE(appended.get() == original);
    REQUIRE_FALSE(values.front());
    REQUIRE(*values[1] == 7);
}

TEST_CASE("InlinedVector: emplace_back failures clean up staged elements",
          "[inlined_vector][alias][exception]") {
    ThrowingItem::Reset();
    {
        zeta::InlinedVector<ThrowingItem, 2> values;
        values.emplace_back(7);
        values.emplace_back(8);
        const auto* original_data = values.data();
        const auto original_capacity = values.capacity();
        SECTION("appended construction fails") { ThrowingItem::copy_throw_after = 0; }
        SECTION("first relocation fails") { ThrowingItem::copy_throw_after = 1; }
        SECTION("second relocation fails") { ThrowingItem::copy_throw_after = 2; }
        REQUIRE_THROWS_AS(values.emplace_back(values.front()), std::runtime_error);
        REQUIRE(values.size() == 2);
        REQUIRE(values.capacity() == original_capacity);
        REQUIRE(values.data() == original_data);
        REQUIRE(values.front().value == 7);
        REQUIRE(values.back().value == 8);
        REQUIRE(ThrowingItem::live_count == 2);
    }
    REQUIRE(ThrowingItem::live_count == 0);
}

TEST_CASE("InlinedVector: throwing move-only relocation leaves valid lifetimes",
          "[inlined_vector][move_only][exception]") {
    ThrowingItem::Reset();
    {
        using Item = std::pair<std::unique_ptr<int>, ThrowingItem>;
        zeta::InlinedVector<Item, 2> values;
        values.emplace_back(std::make_unique<int>(7), ThrowingItem(7));
        values.emplace_back(std::make_unique<int>(8), ThrowingItem(8));
        const auto* original_data = values.data();
        SECTION("first relocation fails") { ThrowingItem::move_throw_after = 1; }
        SECTION("second relocation fails") { ThrowingItem::move_throw_after = 2; }
        REQUIRE_THROWS_AS(values.emplace_back(std::make_unique<int>(9), ThrowingItem(9)),
                          std::runtime_error);
        REQUIRE(values.size() == 2);
        REQUIRE(values.capacity() == 2);
        REQUIRE(values.data() == original_data);
        REQUIRE(ThrowingItem::live_count == 2);
    }
    REQUIRE(ThrowingItem::live_count == 0);
}

TEST_CASE("InlinedVector: pop_back", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    v.pop_back();
    REQUIRE(v.size() == 2);
    REQUIRE(v.back() == 2);
}

TEST_CASE("InlinedVector: pop_back single element", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v = {42};
    v.pop_back();
    REQUIRE(v.empty());
}

TEST_CASE("InlinedVector: front/back", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {10, 20, 30};
    REQUIRE(v.front() == 10);
    REQUIRE(v.back() == 30);
}

TEST_CASE("InlinedVector: data()", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    REQUIRE(v.data() != nullptr);
    REQUIRE(v.data()[0] == 1);
    REQUIRE(v.data()[2] == 3);
}

TEST_CASE("InlinedVector: data() after heap transition", "[inlined_vector]") {
    zeta::InlinedVector<int, 2> v = {1, 2, 3, 4}; // on heap
    REQUIRE(v.data() != nullptr);
    REQUIRE(v.data()[0] == 1);
    REQUIRE(v.data()[3] == 4);
}

TEST_CASE("InlinedVector: push_back preserves aliased value across growth",
          "[inlined_vector][alias]") {
    zeta::InlinedVector<std::string, 2> values = {"first", "second"};

    values.push_back(values[0]);

    REQUIRE(values[2] == "first");
}

TEST_CASE("InlinedVector: resize preserves aliased fill value across growth",
          "[inlined_vector][alias]") {
    zeta::InlinedVector<std::string, 2> values = {"first", "second"};

    values.resize(4, values[0]);

    REQUIRE(values[2] == "first");
    REQUIRE(values[3] == "first");
}

TEST_CASE("InlinedVector: insert preserves aliased value while shifting",
          "[inlined_vector][alias]") {
    zeta::InlinedVector<std::string, 4> values = {"first", "second", "third"};

    values.insert(values.begin(), values[1]);

    REQUIRE(values[0] == "second");
    REQUIRE(values[1] == "first");
    REQUIRE(values[2] == "second");
    REQUIRE(values[3] == "third");
}

TEST_CASE("InlinedVector: emplace preserves aliased value while shifting",
          "[inlined_vector][alias]") {
    zeta::InlinedVector<std::string, 2> values = {"first", "second"};

    values.emplace(values.begin(), values[1]);

    REQUIRE(values[0] == "second");
    REQUIRE(values[1] == "first");
    REQUIRE(values[2] == "second");
}

TEST_CASE("InlinedVector: heap storage honors over-aligned element types",
          "[inlined_vector][alignment]") {
    zeta::InlinedVector<OverAlignedItem, 2> values;
    values.emplace_back();
    values.emplace_back();
    values.emplace_back();

    REQUIRE(values.size() == 3);
    REQUIRE(reinterpret_cast<std::uintptr_t>(values.data()) %
                alignof(OverAlignedItem) ==
            0);
}

TEST_CASE("InlinedVector: at()", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    REQUIRE(v.at(1) == 2);
    REQUIRE_THROWS_AS(v.at(5), std::out_of_range);
}

// ═══════════════════════════════════════════════════════════════════
// Capacity management
// ═══════════════════════════════════════════════════════════════════

TEST_CASE("InlinedVector: reserve", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v;
    v.reserve(100);
    REQUIRE(v.capacity() >= 100);
    REQUIRE(v.size() == 0);
}

TEST_CASE("InlinedVector: rejects oversized reserve", "[inlined_vector][capacity]") {
    zeta::InlinedVector<int, 4> values;
    REQUIRE_THROWS_AS(values.reserve(std::numeric_limits<std::size_t>::max()),
                      std::length_error);
}

TEST_CASE("InlinedVector: reserve less than current", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v;
    v.reserve(100);
    size_t cap = v.capacity();
    v.reserve(10); // should be no-op
    REQUIRE(v.capacity() == cap);
}

TEST_CASE("InlinedVector: resize", "[inlined_vector]") {
    zeta::InlinedVector<int, 8> v = {1, 2, 3};
    v.resize(5, 99);
    REQUIRE(v.size() == 5);
    REQUIRE(v[3] == 99);
    REQUIRE(v[4] == 99);
    v.resize(2);
    REQUIRE(v.size() == 2);
}

TEST_CASE("InlinedVector: resize to zero", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    v.resize(0);
    REQUIRE(v.empty());
}

TEST_CASE("InlinedVector: clear", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    v.clear();
    REQUIRE(v.empty());
}

TEST_CASE("InlinedVector: clear idempotent", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    v.clear();
    v.clear();
    REQUIRE(v.empty());
}

TEST_CASE("InlinedVector: shrink_to_fit inline", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3}; // inline
    v.shrink_to_fit();
    REQUIRE(v.size() == 3);
    REQUIRE(v.capacity() >= 4); // stays inline
}

TEST_CASE("InlinedVector: shrink_to_fit heap to inline", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v;
    for (int i = 0; i < 10; ++i) v.push_back(i); // on heap
    REQUIRE(v.capacity() > 4);
    for (int i = 0; i < 6; ++i) v.pop_back(); // back to 4 elements — fits inline
    v.shrink_to_fit();
    // After shrink_to_fit, size ≤ InlinedCapacity → should be back inline
    REQUIRE(v.size() == 4);
    REQUIRE(v[0] == 0);
    REQUIRE(v[3] == 3);
}

// ═══════════════════════════════════════════════════════════════════
// Modifiers
// ═══════════════════════════════════════════════════════════════════

TEST_CASE("InlinedVector: insert", "[inlined_vector]") {
    zeta::InlinedVector<int, 8> v = {1, 2, 4};
    v.insert(v.begin() + 2, 3);
    REQUIRE(v.size() == 4);
    REQUIRE(v[0] == 1);
    REQUIRE(v[1] == 2);
    REQUIRE(v[2] == 3);
    REQUIRE(v[3] == 4);
}

TEST_CASE("InlinedVector: insert at beginning", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 8> v = {2, 3};
    v.insert(v.begin(), 1);
    REQUIRE(v == zeta::InlinedVector<int, 8>({1, 2, 3}));
}

TEST_CASE("InlinedVector: insert at end", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 8> v = {1, 2};
    v.insert(v.end(), 3);
    REQUIRE(v == zeta::InlinedVector<int, 8>({1, 2, 3}));
}

TEST_CASE("InlinedVector: insert rvalue", "[inlined_vector]") {
    zeta::InlinedVector<std::string, 4> v = {"a", "c"};
    std::string b = "b";
    v.insert(v.begin() + 1, std::move(b));
    REQUIRE(v[0] == "a");
    REQUIRE(v[1] == "b");
    REQUIRE(v[2] == "c");
}

TEST_CASE("InlinedVector: erase", "[inlined_vector]") {
    zeta::InlinedVector<int, 8> v = {1, 2, 3, 4};
    auto it = v.erase(v.begin() + 1);
    REQUIRE(v.size() == 3);
    REQUIRE(v[0] == 1);
    REQUIRE(v[1] == 3);
    REQUIRE(*it == 3);
}

TEST_CASE("InlinedVector: erase first element", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    v.erase(v.begin());
    REQUIRE(v[0] == 2);
    REQUIRE(v.size() == 2);
}

TEST_CASE("InlinedVector: erase last element", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    v.erase(v.end() - 1);
    REQUIRE(v.size() == 2);
    REQUIRE(v.back() == 2);
}

TEST_CASE("InlinedVector: erase single element", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v = {42};
    v.erase(v.begin());
    REQUIRE(v.empty());
}

// ═══════════════════════════════════════════════════════════════════
// Iterators
// ═══════════════════════════════════════════════════════════════════

TEST_CASE("InlinedVector: iteration", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    int sum = 0;
    for (int x : v) sum += x;
    REQUIRE(sum == 6);
}

TEST_CASE("InlinedVector: rbegin/rend", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    auto it = v.rbegin();
    REQUIRE(*it++ == 3);
    REQUIRE(*it++ == 2);
    REQUIRE(*it++ == 1);
    REQUIRE(it == v.rend());
}

TEST_CASE("InlinedVector: cbegin/cend", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    auto it = v.cbegin();
    REQUIRE(*it == 1);
    size_t count = 0;
    for (auto cit = v.cbegin(); cit != v.cend(); ++cit) ++count;
    REQUIRE(count == v.size());
}

// ═══════════════════════════════════════════════════════════════════
// Copy / move / assignment
// ═══════════════════════════════════════════════════════════════════

TEST_CASE("InlinedVector: copy", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> a = {1, 2, 3};
    auto b = a;
    REQUIRE(b.size() == 3);
    REQUIRE(a == b);
}

TEST_CASE("InlinedVector: copy assignment", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> a = {1, 2, 3};
    zeta::InlinedVector<int, 4> b;
    b = a;
    REQUIRE(b.size() == 3);
    REQUIRE(b[0] == 1);
    REQUIRE(b[2] == 3);
}

TEST_CASE("InlinedVector: move", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> a = {1, 2, 3};
    auto b = std::move(a);
    REQUIRE(b.size() == 3);
    REQUIRE(a.empty());
}

TEST_CASE("InlinedVector: move assignment", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> a = {1, 2, 3};
    zeta::InlinedVector<int, 4> b;
    b = std::move(a);
    REQUIRE(b.size() == 3);
}

TEST_CASE("InlinedVector: count constructor cleans up on copy throw", "[inlined_vector][exception]") {
    ThrowingItem::Reset();
    ThrowingItem::copy_throw_after = 1;
    try {
        zeta::InlinedVector<ThrowingItem, 4> v(3, ThrowingItem(7));
        (void)v;
        FAIL("expected copy construction to throw");
    } catch (const std::runtime_error&) {
        REQUIRE(ThrowingItem::live_count == 0);
    }
}

TEST_CASE("InlinedVector: initializer_list cleans up on copy throw", "[inlined_vector][exception]") {
    ThrowingItem::Reset();
    ThrowingItem::copy_throw_after = 1;
    try {
        zeta::InlinedVector<ThrowingItem, 4> v = {ThrowingItem(1), ThrowingItem(2), ThrowingItem(3)};
        (void)v;
        FAIL("expected copy construction to throw");
    } catch (const std::runtime_error&) {
        REQUIRE(ThrowingItem::live_count == 0);
    }
}

TEST_CASE("InlinedVector: copy assignment stays valid on throw", "[inlined_vector][exception]") {
    ThrowingItem::Reset();
    zeta::InlinedVector<ThrowingItem, 4> a = {ThrowingItem(1), ThrowingItem(2), ThrowingItem(3)};
    zeta::InlinedVector<ThrowingItem, 4> b = {ThrowingItem(9)};
    ThrowingItem::copy_calls = 0;
    ThrowingItem::copy_throw_after = 1;
    REQUIRE_THROWS_AS(b = a, std::runtime_error);
    REQUIRE(b.size() == 1);
    REQUIRE(b[0].value == 1);
}

TEST_CASE("InlinedVector: heap copy", "[inlined_vector]") {
    zeta::InlinedVector<int, 2> a = {1, 2, 3, 4}; // on heap
    auto b = a;
    REQUIRE(b.size() == 4);
    REQUIRE(b[0] == 1);
    REQUIRE(b[3] == 4);
}

TEST_CASE("InlinedVector: swap", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> a = {1, 2};
    zeta::InlinedVector<int, 4> b = {3, 4, 5};
    a.swap(b);
    REQUIRE(a.size() == 3);
    REQUIRE(b.size() == 2);
    REQUIRE(a[0] == 3);
    REQUIRE(b[0] == 1);
}

TEST_CASE("InlinedVector: self-swap", "[inlined_vector][edge]") {
    zeta::InlinedVector<int, 4> v = {1, 2, 3};
    v.swap(v);
    REQUIRE(v.size() == 3);
    REQUIRE(v[0] == 1);
    REQUIRE(v[2] == 3);
}

TEST_CASE("InlinedVector: heap move", "[inlined_vector]") {
    zeta::InlinedVector<int, 2> a = {1, 2, 3, 4, 5};
    REQUIRE(a.capacity() > 2);
    auto b = std::move(a);
    REQUIRE(b.size() == 5);
    REQUIRE(a.empty());
}

TEST_CASE("InlinedVector: shrink_to_fit heap path is exception safe", "[inlined_vector][exception]") {
    ThrowingItem::Reset();
    zeta::InlinedVector<ThrowingItem, 2> v;
    v.emplace_back(1);
    v.emplace_back(2);
    v.emplace_back(3);
    v.emplace_back(4);
    ThrowingItem::move_throw_after = 1;
    REQUIRE_THROWS_AS(v.shrink_to_fit(), std::runtime_error);
    REQUIRE(v.size() == 4);
    REQUIRE(ThrowingItem::live_count == 4);
}

TEST_CASE("InlinedVector: heap emplace stays valid on throw", "[inlined_vector][exception]") {
    ThrowingItem::Reset();
    zeta::InlinedVector<ThrowingItem, 2> v;
    v.emplace_back(1);
    v.emplace_back(3);
    ThrowingItem::move_throw_after = 1;
    REQUIRE_THROWS_AS(v.emplace(v.begin() + 1, ThrowingItem(2)), std::runtime_error);
    REQUIRE(v.size() == 2);
    REQUIRE(ThrowingItem::live_count == 2);
}

TEST_CASE("InlinedVector: move-only type", "[inlined_vector]") {
    zeta::InlinedVector<std::unique_ptr<int>, 4> v;
    v.push_back(std::make_unique<int>(42));
    REQUIRE(*v[0] == 42);
    v.emplace_back(std::make_unique<int>(99));
    REQUIRE(*v[1] == 99);
    REQUIRE(v.size() == 2);
}

TEST_CASE("InlinedVector: swap preserves nontrivial objects across storage",
          "[inlined_vector][swap]") {
    zeta::InlinedVector<std::string, 2> inline_values;
    inline_values.push_back(std::string(128, 'a'));

    zeta::InlinedVector<std::string, 2> heap_values;
    heap_values.push_back(std::string(128, 'b'));
    heap_values.push_back(std::string(128, 'c'));
    heap_values.push_back(std::string(128, 'd'));

    inline_values.swap(heap_values);

    REQUIRE(inline_values.size() == 3);
    REQUIRE(inline_values[0] == std::string(128, 'b'));
    REQUIRE(inline_values[2] == std::string(128, 'd'));
    REQUIRE(heap_values.size() == 1);
    REQUIRE(heap_values[0] == std::string(128, 'a'));
}

TEST_CASE("InlinedVector: move-only types are not copyable", "[inlined_vector][compile]") {
    static_assert(!std::is_copy_constructible_v<zeta::InlinedVector<std::unique_ptr<int>, 4>>);
    static_assert(!std::is_copy_assignable_v<zeta::InlinedVector<std::unique_ptr<int>, 4>>);
}

TEST_CASE("InlinedVector: operator==", "[inlined_vector]") {
    zeta::InlinedVector<int, 4> a = {1, 2, 3};
    zeta::InlinedVector<int, 4> b = {1, 2, 3};
    zeta::InlinedVector<int, 4> c = {1, 2};
    REQUIRE(a == b);
    REQUIRE(a != c);
}

// ═══════════════════════════════════════════════════════════════════
// Property-based invariants
// ═══════════════════════════════════════════════════════════════════

TEST_CASE("InlinedVector: size <= capacity invariant", "[inlined_vector][property]") {
    zeta::InlinedVector<int, 4> v;
    REQUIRE(v.size() <= v.capacity());
    for (int i = 0; i < 20; ++i) {
        v.push_back(i);
        REQUIRE(v.size() <= v.capacity());
    }
    for (int i = 0; i < 10; ++i) {
        v.pop_back();
        REQUIRE(v.size() <= v.capacity());
    }
}

TEST_CASE("InlinedVector: push_back preserves previous elements", "[inlined_vector][property]") {
    zeta::InlinedVector<int, 4> v;
    for (int i = 0; i < 10; ++i) {
        v.push_back(i * 10);
        for (int j = 0; j <= i; ++j) {
            REQUIRE(v[j] == j * 10);
        }
    }
}

TEST_CASE("InlinedVector: clear leaves capacity unchanged", "[inlined_vector][property]") {
    zeta::InlinedVector<int, 4> v;
    v.reserve(100);
    v.push_back(1);
    v.push_back(2);
    size_t cap = v.capacity();
    v.clear();
    REQUIRE(v.empty());
    REQUIRE(v.capacity() == cap);
}

TEST_CASE("InlinedVector: data() and operator[] equivalence", "[inlined_vector][property]") {
    zeta::InlinedVector<int, 4> v = {10, 20, 30, 40};
    for (size_t i = 0; i < v.size(); ++i) {
        REQUIRE(v[i] == v.data()[i]);
    }
}
