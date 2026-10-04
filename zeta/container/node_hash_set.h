#ifndef ZETA_CONTAINER_NODE_HASH_SET_H
#define ZETA_CONTAINER_NODE_HASH_SET_H

/// @file   container/node_hash_set.h
/// @brief  Node-based hash set — pointer-stable values.
///
/// Like `flat_hash_set` but with individually heap-allocated elements.
///
/// Example:
///   zeta::node_hash_set<std::string> s;
///   s.insert("hello");

#include "zeta/container/internal/raw_hash_set.h"

#include <cstddef>
#include <concepts>
#include <functional>
#include <initializer_list>
#include <memory>
#include <type_traits>
#include <utility>

namespace zeta {

template <typename K,
          typename Hash  = std::hash<K>,
          typename KeyEq = std::equal_to<K>>
class node_hash_set {
    using Node = K;

    struct NodePolicy {
        using key_type   = K;
        using value_type = std::unique_ptr<Node>;
        static const key_type& get_key(const value_type& v) noexcept { return *v; }
    };

    using Table = container_internal::raw_hash_set<NodePolicy, Hash, KeyEq>;

public:
    using key_type        = K;
    using value_type      = K;
    using size_type       = size_t;
    using hasher          = Hash;
    using key_equal       = KeyEq;

    class iterator {
        friend class node_hash_set;
        typename Table::iterator it_;
        explicit iterator(typename Table::iterator it) noexcept : it_(it) {}
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = K;
        using difference_type = std::ptrdiff_t;
        using pointer    = const K*;
        using reference  = const K&;

        iterator() noexcept = default;
        reference operator*()  const noexcept { return *it_->get(); }
        pointer   operator->() const noexcept { return it_->get(); }
        iterator& operator++() noexcept { ++it_; return *this; }
        iterator  operator++(int) noexcept { auto t = *this; ++(*this); return t; }
        friend bool operator==(iterator a, iterator b) noexcept { return a.it_ == b.it_; }
        friend bool operator!=(iterator a, iterator b) noexcept { return a.it_ != b.it_; }
    };

    class const_iterator {
        friend class node_hash_set;
        typename Table::const_iterator it_;
        explicit const_iterator(typename Table::const_iterator it) noexcept : it_(it) {}
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = K;
        using difference_type = std::ptrdiff_t;
        using pointer    = const K*;
        using reference  = const K&;

        const_iterator() noexcept = default;
        const_iterator(iterator it) noexcept : it_(it.it_) {}
        reference operator*()  const noexcept { return *it_->get(); }
        pointer   operator->() const noexcept { return it_->get(); }
        const_iterator& operator++() noexcept { ++it_; return *this; }
        const_iterator  operator++(int) noexcept { auto t = *this; ++(*this); return t; }
        friend bool operator==(const const_iterator& a, const const_iterator& b) noexcept { return a.it_ == b.it_; }
        friend bool operator!=(const const_iterator& a, const const_iterator& b) noexcept { return a.it_ != b.it_; }
    };

    class node_type {
        friend class node_hash_set;
        std::unique_ptr<K> value_;

        explicit node_type(std::unique_ptr<K> value) noexcept
            : value_(std::move(value)) {}

    public:
        node_type() noexcept = default;
        node_type(node_type&&) noexcept = default;
        node_type& operator=(node_type&&) noexcept = default;
        node_type(const node_type&) = delete;
        node_type& operator=(const node_type&) = delete;

        [[nodiscard]] bool empty() const noexcept { return !value_; }
        explicit operator bool() const noexcept { return !empty(); }
        [[nodiscard]] K& value() const noexcept { return *value_; }
    };

    struct insert_return_type {
        iterator position;
        bool inserted;
        node_type node;
    };

    // ── Construction ────────────────────────────────────────────────

    node_hash_set() = default;
    ~node_hash_set() = default;

    explicit node_hash_set(size_type bucket_count,
                           const Hash& hash = Hash(),
                           const KeyEq& eq = KeyEq())
        : table_(bucket_count, hash, eq) {}
    explicit node_hash_set(const Hash& hash, const KeyEq& eq = KeyEq())
        : table_(0, hash, eq) {}

    node_hash_set(std::initializer_list<value_type> ilist) {
        for (const auto& v : ilist) insert(v);
    }

    node_hash_set(const node_hash_set& other)
        requires std::copy_constructible<value_type> &&
                 std::copy_constructible<Hash> &&
                 std::copy_constructible<KeyEq>
        : table_(0, other.table_.hash_function(), other.table_.key_eq()) {
        for (auto& v : other) insert(v);
    }
    node_hash_set& operator=(const node_hash_set& other)
        requires std::copy_constructible<value_type> &&
                 std::copy_constructible<Hash> &&
                 std::copy_constructible<KeyEq> {
        if (this != &other) {
            node_hash_set copy(other);
            swap(copy);
        }
        return *this;
    }
    node_hash_set(node_hash_set&&) = default;
    node_hash_set& operator=(node_hash_set&&) = default;

    // ── Capacity ────────────────────────────────────────────────────

    [[nodiscard]] size_t size()      const noexcept { return table_.size(); }
    [[nodiscard]] bool   empty()     const noexcept { return table_.empty(); }
    [[nodiscard]] size_t capacity()  const noexcept { return table_.capacity(); }
    [[nodiscard]] size_t max_size()  const noexcept { return table_.max_size(); }
    [[nodiscard]] float load_factor() const noexcept {
        return table_.load_factor();
    }
    float max_load_factor() const noexcept { return table_.max_load_factor(); }
    const hasher& hash_function() const noexcept {
        return table_.hash_function();
    }
    const key_equal& key_eq() const noexcept { return table_.key_eq(); }
    void reserve(size_t n) { table_.reserve(n); }
    void rehash(size_t n) { table_.rehash(n); }

    // ── Lookup ──────────────────────────────────────────────────────

    template <typename LK = K>
    [[nodiscard]] iterator find(const LK& key) {
        return iterator(table_.find(key));
    }
    template <typename LK = K>
    [[nodiscard]] const_iterator find(const LK& key) const {
        return const_iterator(table_.find(key));
    }
    template <typename LK = K>
    [[nodiscard]] bool contains(const LK& key) const {
        return table_.contains(key);
    }

    template <typename LK = K>
    [[nodiscard]] size_t count(const LK& key) const {
        return table_.count(key);
    }

    // ── Insert ──────────────────────────────────────────────────────

    std::pair<iterator, bool> insert(const K& v) {
        auto result = table_.insert(std::make_unique<K>(v));
        return {iterator(result.first), result.second};
    }
    std::pair<iterator, bool> insert(K&& v) {
        auto result = table_.insert(std::make_unique<K>(std::move(v)));
        return {iterator(result.first), result.second};
    }

    insert_return_type insert(node_type&& node) {
        if (node.empty()) return {end(), false, {}};
        auto existing = find(node.value());
        if (existing != end()) return {existing, false, std::move(node)};
        auto result = table_.insert(std::move(node.value_));
        return {iterator(result.first), result.second, std::move(node)};
    }

    node_type extract(const_iterator position) {
        if (position == end()) return {};
        return node_type(table_.extract(position.it_));
    }

    template <typename LK = K>
    node_type extract(const LK& key) {
        auto position = find(key);
        return position == end() ? node_type{} : extract(const_iterator(position));
    }

    template <typename InputIt>
    void insert_range(InputIt first, InputIt last) {
        for (; first != last; ++first) insert(*first);
    }

    /// Transfers non-duplicate nodes from source without reconstructing them.
    /// Nodes whose keys already exist remain in source.
    void merge(node_hash_set& source) {
        if (this == &source) return;
        for (auto it = source.begin(); it != source.end();) {
            auto current = it++;
            if (find(*current) != end()) continue;

            auto node = source.extract(const_iterator(current));
            try {
                auto result = insert(std::move(node));
                if (!result.inserted && result.node) {
                    source.insert(std::move(result.node));
                }
            } catch (...) {
                if (node) source.insert(std::move(node));
                throw;
            }
        }
    }

    // ── Erase ───────────────────────────────────────────────────────

    template <typename LK = K,
              typename = std::enable_if_t<
                  !std::is_convertible_v<const LK&, const_iterator>>>
    size_t erase(const LK& key) {
        return table_.erase(key);
    }

    iterator erase(const_iterator position) {
        return iterator(table_.erase(position.it_));
    }

    iterator erase(const_iterator first, const_iterator last) {
        return iterator(table_.erase(first.it_, last.it_));
    }

    void clear() { table_.clear(); }

    // ── Iterators ───────────────────────────────────────────────────

    [[nodiscard]] iterator begin() noexcept { return iterator(table_.begin()); }
    [[nodiscard]] iterator end()   noexcept { return iterator(table_.end()); }
    [[nodiscard]] const_iterator begin() const noexcept { return const_iterator(table_.begin()); }
    [[nodiscard]] const_iterator end() const noexcept { return const_iterator(table_.end()); }
    [[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
    [[nodiscard]] const_iterator cend() const noexcept { return end(); }

    void swap(node_hash_set& other) noexcept(
        std::is_nothrow_swappable_v<Hash> &&
        std::is_nothrow_swappable_v<KeyEq>) {
        table_.swap(other.table_);
    }
    friend void swap(node_hash_set& a, node_hash_set& b)
        noexcept(noexcept(a.swap(b))) {
        a.swap(b);
    }

    bool operator==(const node_hash_set& other) const {
        if (size() != other.size()) return false;
        for (const auto& v : *this) {
            if (!other.contains(v)) return false;
        }
        return true;
    }
    bool operator!=(const node_hash_set& other) const { return !(*this == other); }

private:
    Table table_;
};

template <typename K, typename Hash, typename KeyEq, typename Pred>
size_t erase_if(node_hash_set<K, Hash, KeyEq>& set, Pred pred) {
    size_t removed = 0;
    for (auto it = set.begin(); it != set.end();) {
        if (pred(*it)) {
            it = set.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

} // namespace zeta

#endif // ZETA_CONTAINER_NODE_HASH_SET_H
