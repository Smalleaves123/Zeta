#include "zeta/container/lfu_cache.h"
#include "zeta/container/lru_cache.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <vector>

TEST_CASE("LruCache: recent access controls eviction", "[container][cache]") {
    zeta::LruCache<std::string, int> cache(2);

    REQUIRE(cache.Put("a", 1));
    REQUIRE(cache.Put("b", 2));
    REQUIRE(cache.Find("a") != nullptr);
    REQUIRE(cache.Put("c", 3));
    REQUIRE(cache.Find("a") != nullptr);
    REQUIRE(cache.Find("b") == nullptr);
    REQUIRE(cache.Find("c") != nullptr);

    REQUIRE_FALSE(cache.Put("a", 4));
    REQUIRE(*cache.Find("a") == 4);
}

TEST_CASE("LfuCache: frequency controls eviction with recency ties",
          "[container][cache]") {
    zeta::LfuCache<std::string, int> cache(2);

    REQUIRE(cache.Put("a", 1));
    REQUIRE(cache.Put("b", 2));
    REQUIRE(cache.Find("a") != nullptr);
    REQUIRE(cache.Put("c", 3));
    REQUIRE(cache.Find("a") != nullptr);
    REQUIRE(cache.Find("b") == nullptr);
    REQUIRE(cache.Find("c") != nullptr);

    REQUIRE(cache.Erase("a"));
    REQUIRE(cache.size() == 1);
    REQUIRE_FALSE(cache.Erase("missing"));

    zeta::LfuCache<std::string, int> recomputed(2);
    REQUIRE(recomputed.Put("a", 1));
    REQUIRE(recomputed.Put("b", 2));
    REQUIRE(recomputed.Find("a") != nullptr);
    REQUIRE(recomputed.Erase("b"));
    REQUIRE(recomputed.Put("c", 3));
    REQUIRE(recomputed.Put("d", 4));
    REQUIRE(recomputed.Find("a") != nullptr);
    REQUIRE(recomputed.Find("c") == nullptr);
    REQUIRE(recomputed.Find("d") != nullptr);
}

TEST_CASE("Caches: support non-copyable values through Find",
          "[container][cache]") {
    zeta::LruCache<int, std::string> cache(1);
    REQUIRE(cache.Put(7, "value"));
    std::string* value = cache.Find(7);
    REQUIRE(value != nullptr);
    *value = "updated";
    REQUIRE(*cache.Find(7) == "updated");
}

TEST_CASE("LfuCache: promotions into existing buckets preserve value pointers",
          "[container][cache][lfu]") {
    zeta::LfuCache<std::string, int> cache(3);
    REQUIRE(cache.Put("a", 1));
    REQUIRE(cache.Put("b", 2));
    REQUIRE(cache.Put("c", 3));
    const auto& observed = cache;
    const int* first = observed.Find("a");
    const int* second = observed.Find("b");

    // The second promotion merges into the first key's bucket on every round.
    for (int round = 0; round != 64; ++round) {
        REQUIRE(cache.Find("a") == first);
        REQUIRE(cache.Find("b") == second);
    }
    REQUIRE_FALSE(cache.Put("a", 4));
    REQUIRE(cache.Find("b") == second);
    REQUIRE(observed.Find("a") == first);
    REQUIRE(*first == 4);

    REQUIRE(cache.Put("d", 5));
    REQUIRE_FALSE(cache.Contains("c"));
    REQUIRE(cache.Contains("a"));
    REQUIRE(cache.Contains("b"));
    REQUIRE(cache.Contains("d"));
}

TEST_CASE("LfuCache: nodes remain linked across frequency bucket growth",
          "[container][cache][lfu]") {
    constexpr std::size_t kCapacity = 64;
    zeta::LfuCache<std::size_t, std::size_t> cache(kCapacity);
    const auto& observed = cache;
    std::vector<const std::size_t*> values;
    for (std::size_t key = 0; key != kCapacity; ++key) {
        REQUIRE(cache.Put(key, key * 2));
        values.push_back(observed.Find(key));
    }

    // Build a distinct frequency bucket for each key, growing the hash table
    // while list iterators already stored in other entries remain live.
    for (std::size_t key = 0; key != kCapacity; ++key) {
        for (std::size_t hit = 0; hit <= key; ++hit) {
            REQUIRE(cache.Find(key) == values[key]);
        }
    }
    REQUIRE(cache.size() == kCapacity);
    for (std::size_t key = 0; key != kCapacity; ++key) {
        REQUIRE(observed.Find(key) == values[key]);
        REQUIRE(*values[key] == key * 2);
        REQUIRE(cache.Erase(key));
    }
    REQUIRE(cache.empty());
    REQUIRE(cache.Put(7, 42));
    REQUIRE(*cache.Find(7) == 42);
}
