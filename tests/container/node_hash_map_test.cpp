#include "zeta/container/node_hash_map.h"
#include "zeta/container/node_hash_set.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <stdexcept>
#include <vector>

struct SeededHash {
    std::size_t seed = 0;

    std::size_t operator()(int value) const noexcept {
        return std::hash<int>{}(value) ^ seed;
    }
};

// ═══════════════════════════════════════════════════════════════════════
// node_hash_map
// ═══════════════════════════════════════════════════════════════════════

TEST_CASE("node_hash_map: default construction", "[node_hash][map]") {
    zeta::node_hash_map<int, std::string> m;
    REQUIRE(m.empty());
    REQUIRE(m.size() == 0);
}

TEST_CASE("node_hash_map: insert and find", "[node_hash][map]") {
    zeta::node_hash_map<int, std::string> m;
    auto [it, ok] = m.insert({1, "one"});
    REQUIRE(ok);
    REQUIRE(it->first == 1);
    REQUIRE(it->second == "one");

    auto it2 = m.find(1);
    REQUIRE(it2 != m.end());
    REQUIRE(it2->second == "one");
}

TEST_CASE("node_hash_map: insert duplicate", "[node_hash][map]") {
    zeta::node_hash_map<int, std::string> m;
    m.insert({1, "one"});
    auto [it, ok] = m.insert({1, "another"});
    REQUIRE(!ok);
    REQUIRE(it->second == "one");
}

TEST_CASE("node_hash_map: operator[]", "[node_hash][map]") {
    zeta::node_hash_map<int, std::string> m;
    m[1] = "one";
    REQUIRE(m[1] == "one");
    m[1] = "ONE";
    REQUIRE(m[1] == "ONE");
    int key = 2;
    m[std::move(key)] = "two";
    REQUIRE(m.at(2) == "two");
}

TEST_CASE("node_hash_map: contains", "[node_hash][map]") {
    zeta::node_hash_map<int, int> m;
    m.insert({42, 0});
    REQUIRE(m.contains(42));
    REQUIRE(!m.contains(99));
    REQUIRE(m.count(42) == 1);
    REQUIRE(m.count(99) == 0);
}

TEST_CASE("node_hash_map: erase", "[node_hash][map]") {
    zeta::node_hash_map<int, int> m;
    m.insert({1, 0});
    m.insert({2, 0});
    REQUIRE(m.erase(1) == 1);
    REQUIRE(!m.contains(1));
    REQUIRE(m.erase(99) == 0);
}

TEST_CASE("node_hash_map: large insert", "[node_hash][map]") {
    zeta::node_hash_map<int, int> m;
    constexpr int N = 500;
    for (int i = 0; i < N; ++i) m.insert({i, i * 10});
    REQUIRE(m.size() == N);
    for (int i = 0; i < N; ++i) REQUIRE(m.contains(i));
}

TEST_CASE("node_hash_map: reserve and rehash", "[node_hash][map]") {
    zeta::node_hash_map<int, int> m;
    m.reserve(128);
    REQUIRE(m.capacity() >= 128);
    m.insert({1, 10});
    m.insert({2, 20});
    m.rehash(256);
    REQUIRE(m.capacity() >= 256);
    REQUIRE(m.at(1) == 10);
    REQUIRE(m.at(2) == 20);
}

TEST_CASE("node_hash_map: try_emplace", "[node_hash][map]") {
    zeta::node_hash_map<int, std::string> m;
    auto [it, ok] = m.try_emplace(1, "hello");
    REQUIRE(ok);
    REQUIRE(it->second == "hello");

    auto [it2, ok2] = m.try_emplace(1, "world");
    REQUIRE(!ok2);
    REQUIRE(it2->second == "hello");  // unchanged
}

TEST_CASE("node_hash_map: extract and reinsert node", "[node_hash][map]") {
    zeta::node_hash_map<int, std::string> source;
    source.insert({7, "seven"});
    auto node = source.extract(7);

    REQUIRE(node);
    REQUIRE(node.key() == 7);
    REQUIRE(node.mapped() == "seven");
    REQUIRE(source.empty());

    zeta::node_hash_map<int, std::string> target;
    auto result = target.insert(std::move(node));
    REQUIRE(result.inserted);
    REQUIRE(result.node.empty());
    REQUIRE(target.at(7) == "seven");
}

TEST_CASE("node_hash_map: duplicate node insert returns node",
          "[node_hash][map]") {
    zeta::node_hash_map<int, int> source{{1, 10}};
    zeta::node_hash_map<int, int> target{{1, 20}};
    auto node = source.extract(1);
    auto result = target.insert(std::move(node));

    REQUIRE_FALSE(result.inserted);
    REQUIRE(result.node);
    REQUIRE(result.node.key() == 1);
    REQUIRE(target.at(1) == 20);
}

TEST_CASE("node_hash_map: range insertion and erase_if", "[node_hash][map]") {
    const std::vector<std::pair<const int, int>> values = {{1, 10}, {2, 20}, {3, 30}};
    zeta::node_hash_map<int, int> m;
    m.insert_range(values.begin(), values.end());
    REQUIRE(m.size() == 3);

    REQUIRE(zeta::erase_if(m, [](const auto& entry) {
        return entry.first % 2 == 1;
    }) == 2);
    REQUIRE(m.size() == 1);
    REQUIRE(m.contains(2));
}

TEST_CASE("node_hash_map: merge transfers nodes and keeps duplicates",
          "[node_hash][map][merge]") {
    zeta::node_hash_map<int, std::string> source = {
        {1, "one"}, {2, "two"}, {3, "three"}};
    zeta::node_hash_map<int, std::string> target = {{2, "existing"}};
    const auto* moved_value = &source.find(1)->second;

    target.merge(source);

    REQUIRE(target.size() == 3);
    REQUIRE(target.at(1) == "one");
    REQUIRE(target.at(2) == "existing");
    REQUIRE(target.at(3) == "three");
    REQUIRE(source.size() == 1);
    REQUIRE(source.contains(2));
    REQUIRE(&target.find(1)->second == moved_value);
}

TEST_CASE("node_hash_map: self merge is a no-op", "[node_hash][map][merge]") {
    zeta::node_hash_map<int, int> m = {{1, 10}, {2, 20}};
    m.merge(m);
    REQUIRE(m.size() == 2);
    REQUIRE(m.at(1) == 10);
    REQUIRE(m.at(2) == 20);
}

TEST_CASE("node_hash_map: const lookup and iteration", "[node_hash][map][const]") {
    const zeta::node_hash_map<int, std::string> m = {{1, "one"}, {2, "two"}};
    REQUIRE(m.contains(1));
    REQUIRE(m.find(2) != m.end());
    REQUIRE(m.at(1) == "one");

    std::vector<int> keys;
    for (const auto& [k, v] : m) {
        (void)v;
        keys.push_back(k);
    }
    REQUIRE(keys.size() == 2);
}

TEST_CASE("node_hash_map: at throws for missing key", "[node_hash][map]") {
    zeta::node_hash_map<int, std::string> m;
    REQUIRE_THROWS_AS(m.at(1), std::out_of_range);
}

TEST_CASE("node_hash_map: swap and equality", "[node_hash][map]") {
    zeta::node_hash_map<int, int> a = {{1, 10}, {2, 20}};
    zeta::node_hash_map<int, int> b = {{3, 30}};
    a.swap(b);
    REQUIRE(a.contains(3));
    REQUIRE(b.contains(1));
    REQUIRE(a != b);

    zeta::node_hash_map<int, int> c = {{1, 10}, {2, 20}};
    REQUIRE(c == c);
}

TEST_CASE("node_hash_map: copy preserves hash policy", "[node_hash][map]") {
    using Map = zeta::node_hash_map<int, int, SeededHash>;
    Map source(0, SeededHash{0x1234});
    source.insert({1, 10});

    Map copied(source);
    REQUIRE(copied.hash_function().seed == 0x1234);
    REQUIRE(copied.contains(1));

    Map assigned(0, SeededHash{0x9999});
    assigned = source;
    REQUIRE(assigned.hash_function().seed == 0x1234);
    REQUIRE(assigned.contains(1));
}

// ═══════════════════════════════════════════════════════════════════════
// node_hash_set
// ═══════════════════════════════════════════════════════════════════════

TEST_CASE("node_hash_set: basic operations", "[node_hash][set]") {
    zeta::node_hash_set<int> s;
    auto [it, ok] = s.insert(42);
    REQUIRE(ok);
    REQUIRE(*it == 42);
    REQUIRE(s.contains(42));
    REQUIRE(!s.contains(99));
    REQUIRE(s.count(42) == 1);
    REQUIRE(s.count(99) == 0);
    REQUIRE(s.erase(42) == 1);
    REQUIRE(s.empty());
}

TEST_CASE("node_hash_set: extract and reinsert node", "[node_hash][set]") {
    zeta::node_hash_set<int> source = {7};
    auto node = source.extract(7);
    REQUIRE(node);
    REQUIRE(node.value() == 7);
    REQUIRE(source.empty());

    zeta::node_hash_set<int> target;
    auto result = target.insert(std::move(node));
    REQUIRE(result.inserted);
    REQUIRE(result.node.empty());
    REQUIRE(target.contains(7));
}

TEST_CASE("node_hash_set: range insertion and erase_if", "[node_hash][set]") {
    const std::vector<int> values = {1, 2, 3, 4};
    zeta::node_hash_set<int> s;
    s.insert_range(values.begin(), values.end());
    REQUIRE(zeta::erase_if(s, [](int value) { return value % 2 == 0; }) == 2);
    REQUIRE(s.size() == 2);
    REQUIRE(s.contains(1));
    REQUIRE(s.contains(3));
}

TEST_CASE("node_hash_set: merge transfers nodes and keeps duplicates",
          "[node_hash][set][merge]") {
    zeta::node_hash_set<int> source = {1, 2, 3};
    zeta::node_hash_set<int> target = {2};
    const auto* moved_value = &*source.find(1);

    target.merge(source);

    REQUIRE(target.size() == 3);
    REQUIRE(target.contains(1));
    REQUIRE(target.contains(2));
    REQUIRE(target.contains(3));
    REQUIRE(source.size() == 1);
    REQUIRE(source.contains(2));
    REQUIRE(&*target.find(1) == moved_value);
}

TEST_CASE("node_hash_set: self merge is a no-op", "[node_hash][set][merge]") {
    zeta::node_hash_set<int> s = {1, 2};
    s.merge(s);
    REQUIRE(s.size() == 2);
    REQUIRE(s.contains(1));
    REQUIRE(s.contains(2));
}

TEST_CASE("node_hash_set: large insert", "[node_hash][set]") {
    zeta::node_hash_set<int> s;
    for (int i = 0; i < 500; ++i) s.insert(i);
    REQUIRE(s.size() == 500);
    for (int i = 0; i < 500; ++i) REQUIRE(s.contains(i));
}

TEST_CASE("node_hash_set: reserve and rehash", "[node_hash][set]") {
    zeta::node_hash_set<int> s;
    s.reserve(128);
    REQUIRE(s.capacity() >= 128);
    s.insert(1);
    s.insert(2);
    s.rehash(256);
    REQUIRE(s.capacity() >= 256);
    REQUIRE(s.contains(1));
    REQUIRE(s.contains(2));
}

TEST_CASE("node_hash_set: const iteration and lookup", "[node_hash][set][const]") {
    const zeta::node_hash_set<int> s = {1, 2, 3};
    REQUIRE(s.contains(2));
    REQUIRE(s.find(3) != s.end());
    int sum = 0;
    for (const int& v : s) sum += v;
    REQUIRE(sum == 6);
}

TEST_CASE("node_hash_set: swap and equality", "[node_hash][set]") {
    zeta::node_hash_set<int> a = {1, 2};
    zeta::node_hash_set<int> b = {3};
    a.swap(b);
    REQUIRE(a.contains(3));
    REQUIRE(b.contains(1));
    REQUIRE(a != b);

    zeta::node_hash_set<int> c = {1, 2};
    REQUIRE(c == c);
}

TEST_CASE("node_hash_set: copy preserves hash policy", "[node_hash][set]") {
    using Set = zeta::node_hash_set<int, SeededHash>;
    Set source(0, SeededHash{0x5678});
    source.insert(1);

    Set copied(source);
    REQUIRE(copied.hash_function().seed == 0x5678);
    REQUIRE(copied.contains(1));

    Set assigned(0, SeededHash{0x9999});
    assigned = source;
    REQUIRE(assigned.hash_function().seed == 0x5678);
    REQUIRE(assigned.contains(1));
}
