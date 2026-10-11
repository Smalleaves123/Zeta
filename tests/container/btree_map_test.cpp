#include "zeta/container/btree_map.h"
#include "zeta/container/btree_set.h"

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace {

struct ThrowingMoveAssignment {
    static inline bool throw_on_move_assignment = false;

    int value = 0;

    ThrowingMoveAssignment() = default;
    explicit ThrowingMoveAssignment(int v) : value(v) {}
    ThrowingMoveAssignment(const ThrowingMoveAssignment&) = default;
    ThrowingMoveAssignment& operator=(const ThrowingMoveAssignment&) = default;
    ThrowingMoveAssignment(ThrowingMoveAssignment&& other) noexcept
        : value(other.value) {}
    ThrowingMoveAssignment& operator=(ThrowingMoveAssignment&& other) {
        if (throw_on_move_assignment) {
            throw std::runtime_error("move assignment");
        }
        value = other.value;
        return *this;
    }
};

struct CountingKey {
    static inline int copies = 0;

    CountingKey() = default;
    explicit CountingKey(int value) : value(value) {}
    CountingKey(const CountingKey& other) : value(other.value) { ++copies; }
    CountingKey(CountingKey&&) noexcept = default;
    CountingKey& operator=(const CountingKey&) = default;
    CountingKey& operator=(CountingKey&&) noexcept = default;

    friend bool operator<(const CountingKey& left,
                          const CountingKey& right) noexcept {
        return left.value < right.value;
    }

    int value;
};

} // namespace

// ═══════════════════════════════════════════════════════════════════════
// btree_map
// ═══════════════════════════════════════════════════════════════════════

TEST_CASE("btree_map: default construction", "[btree][map]") {
    zeta::btree_map<int, std::string> m;
    REQUIRE(m.empty());
    REQUIRE(m.size() == 0);
}

TEST_CASE("btree_map: insert and find", "[btree][map]") {
    zeta::btree_map<int, std::string> m;
    auto [it, ok] = m.insert({1, "one"});
    REQUIRE(ok);
    REQUIRE(it->first == 1);
    REQUIRE(it->second == "one");

    auto it2 = m.find(1);
    REQUIRE(it2 != m.end());
    REQUIRE(it2->second == "one");
}

TEST_CASE("btree_map: insert duplicate", "[btree][map]") {
    zeta::btree_map<int, std::string> m;
    m.insert({1, "one"});
    auto [it, ok] = m.insert({1, "another"});
    REQUIRE(!ok);
    REQUIRE(it->second == "one");  // unchanged
}

TEST_CASE("btree_map: operator[]", "[btree][map]") {
    zeta::btree_map<int, std::string> m;
    m[1] = "one";
    REQUIRE(m[1] == "one");
    m[1] = "ONE";
    REQUIRE(m[1] == "ONE");
}

TEST_CASE("btree_map: ordered iteration", "[btree][map]") {
    zeta::btree_map<int, int> m;
    m.insert({3, 30});
    m.insert({1, 10});
    m.insert({2, 20});

    int prev = 0;
    for (auto& [k, v] : m) {
        REQUIRE(k > prev);
        prev = k;
    }
}

TEST_CASE("btree_map: iterator can modify mapped values", "[btree][map]") {
    zeta::btree_map<int, int> m;
    m.insert({1, 10});
    m.insert({2, 20});

    for (auto& [key, value] : m) {
        value += key;
    }

    REQUIRE(m.find(1)->second == 11);
    REQUIRE(m.find(2)->second == 22);
}

TEST_CASE("btree_map: decrementing end yields the last element", "[btree][map]") {
    zeta::btree_map<int, int> m;
    for (int value = 0; value < 100; ++value) {
        m.insert({value, value * 10});
    }

    auto it = m.end();
    --it;
    REQUIRE(it->first == 99);
    REQUIRE(it->second == 990);
}

TEST_CASE("btree_map: contains", "[btree][map]") {
    zeta::btree_map<int, int> m;
    m.insert({42, 0});
    REQUIRE(m.contains(42));
    REQUIRE(!m.contains(99));
}

TEST_CASE("btree_map: lookup does not copy stored keys", "[btree][map]") {
    zeta::btree_map<CountingKey, int> m;
    m.insert({CountingKey(7), 42});

    CountingKey::copies = 0;
    CountingKey query(7);
    auto it = m.find(query);

    REQUIRE(it != m.end());
    REQUIRE(it->second == 42);
    REQUIRE(CountingKey::copies == 0);
}

TEST_CASE("btree_map: erase", "[btree][map]") {
    zeta::btree_map<int, int> m;
    m.insert({1, 0});
    m.insert({2, 0});
    REQUIRE(m.erase(1) == 1);
    REQUIRE(!m.contains(1));
    REQUIRE(m.contains(2));
    REQUIRE(m.erase(99) == 0);
}

TEST_CASE("btree_map: large insert", "[btree][map]") {
    zeta::btree_map<int, int> m;
    constexpr int N = 500;
    for (int i = 0; i < N; ++i) m.insert({i, i * 10});
    REQUIRE(m.size() == N);
    for (int i = 0; i < N; ++i) {
        REQUIRE(m.contains(i));
    }
}

TEST_CASE("btree_map: failed split leaves the map unchanged",
          "[btree][map][exception]") {
    zeta::btree_map<int, ThrowingMoveAssignment> m;
    for (int i = 0; i < 64; ++i) {
        REQUIRE(m.insert({i, ThrowingMoveAssignment(i)}).second);
    }

    ThrowingMoveAssignment::throw_on_move_assignment = true;
    REQUIRE_THROWS_AS(
        m.insert({100, ThrowingMoveAssignment(100)}), std::runtime_error);
    ThrowingMoveAssignment::throw_on_move_assignment = false;

    REQUIRE(m.size() == 64);
    REQUIRE_FALSE(m.contains(100));
    int count = 0;
    for (const auto& item : m) {
        REQUIRE(item.first == count);
        ++count;
    }
    REQUIRE(count == 64);
}

TEST_CASE("btree_map: erase from internal node keeps ordering intact", "[btree][map][erase]") {
    zeta::btree_map<int, int> m;
    constexpr int N = 200;
    for (int i = 0; i < N; ++i) m.insert({i, i});

    REQUIRE(m.erase(100) == 1);
    REQUIRE(!m.contains(100));
    REQUIRE(m.size() == N - 1);
    REQUIRE(m.contains(99));
    REQUIRE(m.contains(101));
    REQUIRE(m.contains(32));
    REQUIRE(m.contains(65));
}

TEST_CASE("btree_map: moved sources are empty and reusable", "[btree][map][move]") {
    using Map = zeta::btree_map<int, int>;
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<Map>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<Map>);
    Map source;
    for (int i = 0; i < 100; ++i) source.insert({i, i * 2});
    const auto verify = [&](const Map& destination) {
        REQUIRE(destination.size() == 100);
        REQUIRE(source.empty());
        REQUIRE(source.size() == 0);
        REQUIRE(source.begin() == source.end());
        REQUIRE_FALSE(source.contains(0));
        REQUIRE(source.erase(0) == 0);
        const Map copied(source);
        REQUIRE(copied.empty());
        for (int i = 0; i < 100; ++i) {
            REQUIRE(source.insert({i, i * 3}).second);
            REQUIRE(destination.find(i)->second == i * 2);
        }
        REQUIRE(source.size() == 100);
        source.clear();
        REQUIRE(source.empty());
        source[200] = 400;
        REQUIRE(source.find(200)->second == 400);
    };
    SECTION("move construction") {
        const Map destination(std::move(source));
        verify(destination);
    }
    SECTION("move assignment replaces existing contents") {
        Map destination;
        destination.insert({-1, -1});
        destination = std::move(source);
        REQUIRE_FALSE(destination.contains(-1));
        verify(destination);
    }
}

TEST_CASE("btree_map: empty and repeated moves preserve valid sources",
          "[btree][map][move]") {
    zeta::btree_map<int, std::unique_ptr<int>> source;
    auto destination = std::move(source);
    REQUIRE(destination.empty());
    REQUIRE(source.insert({1, std::make_unique<int>(7)}).second);
    destination = std::move(source);
    REQUIRE(source.empty());
    REQUIRE(*destination.find(1)->second == 7);
    source = std::move(destination);
    REQUIRE(destination.empty());
    REQUIRE(*source.find(1)->second == 7);
    REQUIRE(destination.insert({2, std::make_unique<int>(8)}).second);
    REQUIRE(*destination.find(2)->second == 8);
}

// ═══════════════════════════════════════════════════════════════════════
// btree_set
// ═══════════════════════════════════════════════════════════════════════

TEST_CASE("btree_set: basic operations", "[btree][set]") {
    zeta::btree_set<int> s;
    auto [it, ok] = s.insert(42);
    REQUIRE(ok);
    REQUIRE(*it == 42);
    REQUIRE(s.contains(42));
    REQUIRE(!s.contains(99));
    REQUIRE(s.erase(42) == 1);
    REQUIRE(s.empty());
}

TEST_CASE("btree_set: ordered iteration", "[btree][set]") {
    zeta::btree_set<int> s;
    for (int v : {5, 3, 1, 4, 2}) s.insert(v);
    int expected = 1;
    for (int v : s) {
        REQUIRE(v == expected);
        ++expected;
    }
}

TEST_CASE("btree_set: moved sources are empty and reusable", "[btree][set][move]") {
    zeta::btree_set<int> source{1, 2, 3};
    auto destination = std::move(source);
    REQUIRE(destination.size() == 3);
    REQUIRE(source.empty());
    REQUIRE(source.begin() == source.end());
    REQUIRE(source.insert(4).second);
    REQUIRE(source.contains(4));
    source = std::move(destination);
    REQUIRE(source.size() == 3);
    REQUIRE(destination.empty());
    REQUIRE(destination.begin() == destination.end());
    const zeta::btree_set<int> copied(destination);
    REQUIRE(copied.empty());
    REQUIRE(destination.insert(5).second);
    REQUIRE(destination.size() == 1);
    REQUIRE(destination.erase(5) == 1);
    REQUIRE(destination.empty());
}
