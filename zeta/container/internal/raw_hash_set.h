#ifndef ZETA_CONTAINER_INTERNAL_RAW_HASH_SET_H
#define ZETA_CONTAINER_INTERNAL_RAW_HASH_SET_H

/// @file   container/internal/raw_hash_set.h
/// @brief  Swiss Table: open-addressing hash table with SIMD probing.
///
/// Production-quality implementation supporting:
///   - F14-style fingerprint control bytes with triangular group probing
///   - NEON (ARM64) / SSE2 (x86-64) / scalar fallback
///   - Heterogeneous lookup (transparent hash / equal)
///   - Proper const-correctness with distinct const_iterator
///   - try_emplace, insert_or_assign, reserve, swap
///   - Exception-safe insert path

#include <cassert>
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "zeta/bits/bit_ops.h"

// ── SIMD backend selection ─────────────────────────────────────────
#if defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__aarch64__)
  #include <arm_neon.h>
  #define ZETA_CONTAINER_INTERNAL_NEON 1
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
  #include <emmintrin.h>
  #define ZETA_CONTAINER_INTERNAL_SSE2 1
#else
  #define ZETA_CONTAINER_INTERNAL_SCALAR 1
#endif

namespace zeta {
namespace container_internal {

// ── Constants ──────────────────────────────────────────────────────
enum Ctrl : int8_t {
    kEmpty    = static_cast<int8_t>(0b10000000),  // -128
    kDeleted  = static_cast<int8_t>(0b11111110),  // -2
    kSentinel = kDeleted,
};

constexpr size_t kGroupWidth = 16;
constexpr size_t kWidthMinus1 = 15;

// ── H2 ─────────────────────────────────────────────────────────────
inline uint8_t H2(size_t hash) noexcept {
    constexpr int kHashBits = std::numeric_limits<size_t>::digits;
    constexpr int kH2Shift = kHashBits > 7 ? kHashBits - 7 : 0;
    return static_cast<uint8_t>((hash >> kH2Shift) & 0x7F);
}

// ── SIMD bitmask extraction ────────────────────────────────────────
inline uint32_t MatchBitmask(const int8_t* ctrl, uint8_t h2) noexcept {
#if ZETA_CONTAINER_INTERNAL_NEON
    uint8x16_t c = vld1q_u8(reinterpret_cast<const uint8_t*>(ctrl));
    uint8x16_t match = vceqq_u8(c, vdupq_n_u8(h2));
    static const uint8_t bits[16] = {1,2,4,8,16,32,64,128,1,2,4,8,16,32,64,128};
    uint8x16_t masked = vandq_u8(match, vld1q_u8(bits));
    uint8x8_t p1 = vpadd_u8(vget_low_u8(masked), vget_high_u8(masked));
    uint8x8_t p2 = vpadd_u8(p1, p1);
    uint8x8_t p3 = vpadd_u8(p2, p2);
    return vget_lane_u16(vreinterpret_u16_u8(p3), 0);
#elif ZETA_CONTAINER_INTERNAL_SSE2
    __m128i ctrl_vec = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ctrl));
    __m128i h2_vec   = _mm_set1_epi8(static_cast<char>(h2));
    return static_cast<uint32_t>(
        _mm_movemask_epi8(_mm_cmpeq_epi8(ctrl_vec, h2_vec)));
#else
    uint32_t mask = 0;
    for (size_t i = 0; i < kGroupWidth; ++i)
        if (static_cast<uint8_t>(ctrl[i]) == h2) mask |= (1u << i);
    return mask;
#endif
}

inline uint32_t MatchEmptyOrDeleted(const int8_t* ctrl) noexcept {
#if ZETA_CONTAINER_INTERNAL_NEON
    uint8x16_t c = vld1q_u8(reinterpret_cast<const uint8_t*>(ctrl));
    uint8x16_t m = vorrq_u8(
        vceqq_u8(c, vdupq_n_u8(static_cast<uint8_t>(kEmpty))),
        vceqq_u8(c, vdupq_n_u8(static_cast<uint8_t>(kDeleted))));
    static const uint8_t bits[16] = {1,2,4,8,16,32,64,128,1,2,4,8,16,32,64,128};
    uint8x16_t masked = vandq_u8(m, vld1q_u8(bits));
    uint8x8_t p1 = vpadd_u8(vget_low_u8(masked), vget_high_u8(masked));
    uint8x8_t p2 = vpadd_u8(p1, p1);
    uint8x8_t p3 = vpadd_u8(p2, p2);
    return vget_lane_u16(vreinterpret_u16_u8(p3), 0);
#elif ZETA_CONTAINER_INTERNAL_SSE2
    __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ctrl));
    return static_cast<uint32_t>(_mm_movemask_epi8(_mm_or_si128(
        _mm_cmpeq_epi8(c, _mm_set1_epi8(static_cast<char>(kEmpty))),
        _mm_cmpeq_epi8(c, _mm_set1_epi8(static_cast<char>(kDeleted))))));
#else
    uint32_t mask = 0;
    for (size_t i = 0; i < kGroupWidth; ++i)
        if (ctrl[i] == kEmpty || ctrl[i] == kDeleted) mask |= (1u << i);
    return mask;
#endif
}

inline uint32_t MatchEmpty(const int8_t* ctrl) noexcept {
#if ZETA_CONTAINER_INTERNAL_NEON
    uint8x16_t c = vld1q_u8(reinterpret_cast<const uint8_t*>(ctrl));
    uint8x16_t m = vceqq_u8(c, vdupq_n_u8(static_cast<uint8_t>(kEmpty)));
    static const uint8_t bits[16] = {1,2,4,8,16,32,64,128,1,2,4,8,16,32,64,128};
    uint8x16_t masked = vandq_u8(m, vld1q_u8(bits));
    uint8x8_t p1 = vpadd_u8(vget_low_u8(masked), vget_high_u8(masked));
    uint8x8_t p2 = vpadd_u8(p1, p1);
    uint8x8_t p3 = vpadd_u8(p2, p2);
    return vget_lane_u16(vreinterpret_u16_u8(p3), 0);
#elif ZETA_CONTAINER_INTERNAL_SSE2
    __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ctrl));
    return static_cast<uint32_t>(_mm_movemask_epi8(
        _mm_cmpeq_epi8(c, _mm_set1_epi8(static_cast<char>(kEmpty)))));
#else
    uint32_t mask = 0;
    for (size_t i = 0; i < kGroupWidth; ++i)
        if (ctrl[i] == kEmpty) mask |= (1u << i);
    return mask;
#endif
}

inline size_t LowestBitSet(uint32_t mask) noexcept {
    return static_cast<size_t>(zeta::countr_zero(mask));
}

// ── Policy helpers ─────────────────────────────────────────────────
template <typename K, typename V>
struct MapPolicy {
    using key_type   = K;
    using value_type = std::pair<const K, V>;
    static const key_type& get_key(const value_type& v) noexcept { return v.first; }
};

template <typename K>
struct SetPolicy {
    using key_type   = K;
    using value_type = K;
    static const key_type& get_key(const value_type& v) noexcept { return v; }
};

// ═══════════════════════════════════════════════════════════════════
// raw_hash_set
// ═══════════════════════════════════════════════════════════════════
template <typename Policy, typename Hash, typename KeyEq>
class raw_hash_set {
public:
    using key_type        = typename Policy::key_type;
    using stored_value_type = typename Policy::value_type;
    using hasher          = Hash;
    using key_equal       = KeyEq;
    using size_type       = size_t;
    using difference_type = ptrdiff_t;

private:
    // ── iterator_impl (templated on const-ness) ───────────────────
    template <bool IsConst>
    class iterator_impl {
        using maybe_const = std::conditional_t<IsConst, const stored_value_type,
                                                       stored_value_type>;
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = stored_value_type;
        using difference_type   = std::ptrdiff_t;
        using pointer           = maybe_const*;
        using reference         = maybe_const&;

        iterator_impl() noexcept
            : slot_(nullptr), ctrl_(nullptr), end_slot_(nullptr) {}

        // implicit conversion: iterator → const_iterator
        template <bool OtherConst,
                  typename = std::enable_if_t<IsConst && !OtherConst>>
        iterator_impl(const iterator_impl<OtherConst>& other) noexcept
            : slot_(other.slot_), ctrl_(other.ctrl_),
              end_slot_(other.end_slot_) {}

        reference operator*()  const noexcept { return *slot_; }
        pointer   operator->() const noexcept { return slot_; }

        iterator_impl& operator++() noexcept {
            ++slot_; ++ctrl_;
            skip_empty_or_deleted();
            return *this;
        }
        iterator_impl operator++(int) noexcept {
            iterator_impl tmp = *this;
            ++(*this);
            return tmp;
        }

        friend bool operator==(const iterator_impl& a,
                               const iterator_impl& b) noexcept {
            return a.slot_ == b.slot_;
        }
        friend bool operator!=(const iterator_impl& a,
                               const iterator_impl& b) noexcept {
            return !(a == b);
        }

    private:
        friend class raw_hash_set;
        template <bool> friend class iterator_impl;

        maybe_const*  slot_;
        const int8_t* ctrl_;
        maybe_const*  end_slot_;

        // Normal constructor: walks to first valid element
        iterator_impl(maybe_const* slot, const int8_t* ctrl,
                       maybe_const* end_slot) noexcept
            : slot_(slot), ctrl_(ctrl), end_slot_(end_slot) {
            skip_empty_or_deleted();
        }

        // End sentinel: slot_ == end_slot_ so skip is a no-op
        struct end_tag_t {};
        iterator_impl(end_tag_t, maybe_const* end_slot) noexcept
            : slot_(end_slot), ctrl_(nullptr), end_slot_(end_slot) {}

        void skip_empty_or_deleted() noexcept {
            while (slot_ != end_slot_ &&
                   (*ctrl_ == kEmpty || *ctrl_ == kDeleted)) {
                ++slot_; ++ctrl_;
            }
        }
    };

public:
    using iterator       = iterator_impl<false>;
    using const_iterator = iterator_impl<true>;
    using reference      = stored_value_type&;
    using const_reference = const stored_value_type&;
    using pointer        = stored_value_type*;
    using const_pointer  = const stored_value_type*;

private:
    template <typename LookupKey>
    static constexpr bool is_lookup_key_v =
        std::same_as<std::remove_cvref_t<LookupKey>, key_type> ||
        requires(const Hash& hash, const KeyEq& eq,
                 const LookupKey& lookup, const key_type& stored) {
            { hash(lookup) } -> std::convertible_to<size_t>;
            { eq(lookup, stored) } -> std::convertible_to<bool>;
        } ||
        requires(const Hash& hash, const KeyEq& eq,
                 const LookupKey& lookup, const key_type& stored) {
            { hash(lookup) } -> std::convertible_to<size_t>;
            { eq(stored, lookup) } -> std::convertible_to<bool>;
        };

public:

    // ── Construction / destruction ────────────────────────────────
    raw_hash_set() noexcept { reset_layout(); }

    explicit raw_hash_set(size_t bucket_count,
                          const Hash& hash = Hash(),
                          const KeyEq& eq = KeyEq())
        : hash_(hash), eq_(eq) {
        reset_layout();
        if (bucket_count > 0) rehash(bucket_count);
    }

    ~raw_hash_set() noexcept { destroy_slots(); }

    raw_hash_set(const raw_hash_set& other)
        requires std::copy_constructible<stored_value_type> &&
                 std::copyable<Hash> &&
                 std::copyable<KeyEq>
        : hash_(other.hash_), eq_(other.eq_) {
        reset_layout();
        copy_from(other);
    }
    raw_hash_set& operator=(const raw_hash_set& other)
        requires std::copy_constructible<stored_value_type> &&
                 std::copyable<Hash> &&
                 std::copyable<KeyEq> {
        if (this != &other) {
            hash_ = other.hash_; eq_ = other.eq_;
            destroy_slots();
            reset_layout();
            copy_from(other);
        }
        return *this;
    }

    raw_hash_set(raw_hash_set&& other) noexcept(
        std::is_nothrow_move_constructible_v<Hash> &&
        std::is_nothrow_move_constructible_v<KeyEq>)
        : ctrl_(other.ctrl_), slots_(other.slots_),
          size_(other.size_), deleted_(other.deleted_),
          capacity_(other.capacity_),
          hash_(std::move(other.hash_)), eq_(std::move(other.eq_)) {
        other.reset_layout();
    }
    raw_hash_set& operator=(raw_hash_set&& other) noexcept(
        std::is_nothrow_move_assignable_v<Hash> &&
        std::is_nothrow_move_assignable_v<KeyEq>) {
        if (this != &other) {
            destroy_slots();
            hash_ = std::move(other.hash_);
            eq_   = std::move(other.eq_);
            ctrl_ = other.ctrl_;  slots_ = other.slots_;
            size_ = other.size_;  deleted_ = other.deleted_;
            capacity_ = other.capacity_;
            other.reset_layout();
        }
        return *this;
    }

    // ── Capacity ──────────────────────────────────────────────────
    size_t size()      const noexcept { return size_; }
    size_t capacity()  const noexcept { return capacity_; }
    bool   empty()     const noexcept { return size_ == 0; }
    size_t max_size()  const noexcept {
        const size_t max_capacity = max_capacity_value();
        return max_capacity - max_capacity / 8;
    }
    float load_factor() const noexcept {
        return capacity_ == 0
                   ? 0.0F
                   : static_cast<float>(size_) /
                         static_cast<float>(capacity_);
    }
    float max_load_factor() const noexcept { return 0.875F; }
    const Hash& hash_function() const noexcept { return hash_; }
    const KeyEq& key_eq() const noexcept { return eq_; }

    // ── Public rehash / reserve ───────────────────────────────────
    void reserve(size_t n) {
        if (n > max_size()) {
            throw std::length_error("hash table capacity is too large");
        }
        if (n > capacity_) rehash(n);
    }
    void rehash(size_t n)  { rehash_impl(n); }

    // ── Lookup (heterogeneous when Hash/KeyEq are transparent) ────
    template <typename K = key_type>
        requires is_lookup_key_v<K>
    iterator find(const K& key) {
        size_t idx = find_impl(key, hash_(key));
        return iterator_at(idx);
    }
    template <typename K = key_type>
        requires is_lookup_key_v<K>
    const_iterator find(const K& key) const {
        size_t idx = find_impl(key, hash_(key));
        return const_iterator_at(idx);
    }

    template <typename K = key_type>
        requires is_lookup_key_v<K>
    bool contains(const K& key) const {
        return find_impl(key, hash_(key)) != capacity_;
    }

    template <typename K = key_type>
        requires is_lookup_key_v<K>
    size_t count(const K& key) const {
        return contains(key) ? 1 : 0;
    }

    // ── Insert ────────────────────────────────────────────────────
    std::pair<iterator, bool> insert(const stored_value_type& v) {
        return insert_stored(v);
    }
    std::pair<iterator, bool> insert(stored_value_type&& v) {
        return insert_stored(std::move(v));
    }

    /// try_emplace: only construct value if key not present.
    /// Receives key separately from value constructor args.
    template <typename... Args>
    std::pair<iterator, bool> try_emplace(const key_type& key,
                                          Args&&... args) {
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) return {iterator_at(idx), false};
        stored_value_type v(std::piecewise_construct,
                     std::forward_as_tuple(key),
                     std::forward_as_tuple(std::forward<Args>(args)...));
        return emplace_new(key, hash_val, std::move(v));
    }
    template <typename... Args>
    std::pair<iterator, bool> try_emplace(key_type&& key,
                                          Args&&... args) {
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) return {iterator_at(idx), false};
        stored_value_type v(std::piecewise_construct,
                     std::forward_as_tuple(std::move(key)),
                     std::forward_as_tuple(std::forward<Args>(args)...));
        return emplace_new(v.first, hash_val, std::move(v));
    }

    /// insert_or_assign: overwrite if key exists, insert otherwise.
    template <typename M>
    std::pair<iterator, bool> insert_or_assign(const key_type& key,
                                                M&& obj) {
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) {
            slots_[idx].second = std::forward<M>(obj);
            return {iterator_at(idx), false};
        }
        stored_value_type v(key, std::forward<M>(obj));
        return emplace_new(key, hash_val, std::move(v));
    }
    template <typename M>
    std::pair<iterator, bool> insert_or_assign(key_type&& key,
                                                M&& obj) {
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) {
            slots_[idx].second = std::forward<M>(obj);
            return {iterator_at(idx), false};
        }
        stored_value_type v(std::move(key), std::forward<M>(obj));
        const key_type& k = Policy::get_key(v);
        return emplace_new(k, hash_val, std::move(v));
    }

    // ── Emplace (general) ─────────────────────────────────────────
    template <typename... Args>
    std::pair<iterator, bool> emplace(Args&&... args) {
        return emplace_impl(std::forward<Args>(args)...);
    }

    // ── Erase (heterogeneous) ─────────────────────────────────────
    iterator erase(const_iterator pos) {
        size_t idx = static_cast<size_t>(pos.slot_ - slots_);
        pos.slot_->~stored_value_type();
        set_ctrl(idx, kDeleted);
        --size_;
        ++deleted_;
        return iterator_at(idx + 1); // next valid
    }

    stored_value_type extract(const_iterator pos) {
        assert(pos != end());
        const size_t idx = static_cast<size_t>(pos.slot_ - slots_);
        auto* slot = const_cast<stored_value_type*>(pos.slot_);
        stored_value_type value(std::move(*slot));
        slot->~stored_value_type();
        set_ctrl(idx, kDeleted);
        --size_;
        ++deleted_;
        return std::move(value);
    }

    template <typename K = key_type>
        requires is_lookup_key_v<K>
    std::optional<stored_value_type> extract(const K& key) {
        size_t idx = find_impl(key, hash_(key));
        if (idx == capacity_) return std::nullopt;
        return extract(const_iterator_at(idx));
    }

    iterator erase(const_iterator first, const_iterator last) {
        while (first != last) {
            first = erase(first);
        }
        return iterator_at(static_cast<size_t>(first.slot_ - slots_));
    }

    // SFINAE guard: K must not be iterator or const_iterator
    template <typename K = key_type,
              typename = std::enable_if_t<
                  is_lookup_key_v<K> &&
                  !std::is_convertible_v<const K&, const_iterator>>>
    size_t erase(const K& key) {
        size_t idx = find_impl(key, hash_(key));
        if (idx == capacity_) return 0;
        slots_[idx].~stored_value_type();
        set_ctrl(idx, kDeleted);
        --size_;
        ++deleted_;
        return 1;
    }

    template <typename InputIt>
    void insert_range(InputIt first, InputIt last) {
        for (; first != last; ++first) insert(*first);
    }

    void clear() {
        destroy_slots();
        reset_layout();
    }

    // ── Iterators ─────────────────────────────────────────────────
    iterator       begin()        noexcept { return make_iter(slots_); }
    iterator       end()          noexcept {
        return capacity_ ? iterator{iter_end_tag{}, slots_ + capacity_}
                         : iterator{};
    }
    const_iterator begin()  const noexcept { return make_citer(slots_); }
    const_iterator end()    const noexcept {
        return capacity_ ? const_iterator{citer_end_tag{}, slots_ + capacity_}
                         : const_iterator{};
    }
    const_iterator cbegin() const noexcept { return begin(); }
    const_iterator cend()   const noexcept { return end(); }

    // ── operator[] (map only) ─────────────────────────────────────
    template <typename V = stored_value_type>
    typename V::second_type& operator[](const key_type& key) {
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) return slots_[idx].second;
        stored_value_type v(key, typename V::second_type{});
        auto [it, _] = emplace_new(key, hash_val, std::move(v));
        return it->second;
    }
    template <typename V = stored_value_type>
    typename V::second_type& operator[](key_type&& key) {
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) return slots_[idx].second;
        stored_value_type v(std::move(key), typename V::second_type{});
        auto [it, _] = emplace_new(v.first, hash_val, std::move(v));
        return it->second;
    }

    // ── Swap ──────────────────────────────────────────────────────
    void swap(raw_hash_set& other) noexcept(
        std::is_nothrow_swappable_v<Hash> &&
        std::is_nothrow_swappable_v<KeyEq>) {
        using std::swap;
        swap(ctrl_,     other.ctrl_);
        swap(slots_,    other.slots_);
        swap(size_,     other.size_);
        swap(deleted_,  other.deleted_);
        swap(capacity_, other.capacity_);
        swap(hash_,     other.hash_);
        swap(eq_,       other.eq_);
    }
    friend void swap(raw_hash_set& a, raw_hash_set& b)
        noexcept(noexcept(a.swap(b))) {
        a.swap(b);
    }

    // ── Equality ──────────────────────────────────────────────────
    bool operator==(const raw_hash_set& other) const {
        if (size_ != other.size_) return false;
        for (const auto& v : other) {
            auto it = find(Policy::get_key(v));
            if (it == end() || !eq_(Policy::get_key(v),
                                    Policy::get_key(*it)))
                return false;
        }
        return true;
    }
    bool operator!=(const raw_hash_set& other) const {
        return !(*this == other);
    }

private:
    int8_t*     ctrl_     = nullptr;
    stored_value_type* slots_    = nullptr;
    size_t      size_     = 0;
    size_t      deleted_  = 0;
    size_t      capacity_ = 0;
    [[no_unique_address]] Hash   hash_;
    [[no_unique_address]] KeyEq  eq_;

    // ── Internal iterator factories ───────────────────────────────
    using iter_end_tag = typename iterator::end_tag_t;
    using citer_end_tag = typename const_iterator::end_tag_t;

    iterator make_iter(stored_value_type* slot) noexcept {
        if (capacity_ == 0) return end();
        return iterator{slot, ctrl_ + (slot - slots_),
                        slots_ + capacity_};
    }
    const_iterator make_citer(const stored_value_type* slot) const noexcept {
        if (capacity_ == 0) return end();
        return const_iterator{slot, ctrl_ + (slot - slots_),
                              slots_ + capacity_};
    }
    iterator iterator_at(size_t idx) noexcept {
        if (idx >= capacity_) return end();
        return iterator{slots_ + idx, ctrl_ + idx, slots_ + capacity_};
    }
    const_iterator const_iterator_at(size_t idx) const noexcept {
        if (idx >= capacity_) return end();
        return const_iterator{slots_ + idx, ctrl_ + idx,
                              slots_ + capacity_};
    }

    // ── Helpers ──────────────────────────────────────────────────
    void reset_layout() noexcept {
        ctrl_ = nullptr; slots_ = nullptr;
        size_ = 0; deleted_ = 0; capacity_ = 0;
    }

    void set_ctrl(size_t i, int8_t val) noexcept {
        assert(capacity_ > 0 && i < capacity_);
        ctrl_[i] = val;
        if (i < kGroupWidth + 1) ctrl_[capacity_ + i] = val;
    }

    void destroy_slots() noexcept {
        if (!slots_) return;
        for (size_t i = 0; i < capacity_; ++i)
            if (ctrl_[i] != kEmpty && ctrl_[i] != kDeleted)
                slots_[i].~stored_value_type();
        DeallocateSlots(slots_);
        ::operator delete(ctrl_);
        reset_layout();
    }

    static stored_value_type* AllocateSlots(size_t count) {
        if (count > std::numeric_limits<size_t>::max() /
                        sizeof(stored_value_type)) {
            throw std::length_error("hash table capacity is too large");
        }
        return static_cast<stored_value_type*>(
            ::operator new(sizeof(stored_value_type) * count,
                           std::align_val_t(alignof(stored_value_type))));
    }

    static void DeallocateSlots(stored_value_type* slots) noexcept {
        ::operator delete(
            slots, std::align_val_t(alignof(stored_value_type)));
    }

    static size_t next_power_of_2(size_t n) noexcept {
        return bit_ceil(n);
    }

    static constexpr size_t max_capacity_value() noexcept {
        constexpr size_t max = std::numeric_limits<size_t>::max();
        constexpr size_t control_overhead = kGroupWidth + 1;
        constexpr size_t by_control = max > control_overhead
                                           ? max - control_overhead
                                           : 0;
        constexpr size_t by_slots = max / sizeof(stored_value_type);
        constexpr size_t allocatable = by_control < by_slots
                                           ? by_control
                                           : by_slots;
        return bit_floor(allocatable);
    }

    static size_t checked_next_capacity(size_t capacity) {
        const size_t max_capacity = max_capacity_value();
        if (capacity == 0) return std::min<size_t>(16, max_capacity);
        if (capacity > max_capacity / 2) {
            throw std::length_error("hash table capacity is too large");
        }
        return capacity * 2;
    }

    // ── Rehash ────────────────────────────────────────────────────
    void rehash_impl(size_t new_capacity) {
        new_capacity = next_power_of_2(new_capacity);
        const size_t max_capacity = max_capacity_value();
        if (new_capacity == 0 || new_capacity > max_capacity) {
            throw std::length_error("hash table capacity is too large");
        }
        constexpr size_t control_overhead = kGroupWidth + 1;
        if (new_capacity > std::numeric_limits<size_t>::max() -
                               control_overhead) {
            throw std::length_error("hash table capacity is too large");
        }
        const size_t control_count = new_capacity + control_overhead;
        int8_t* old_ctrl = ctrl_;
        stored_value_type* old_slots = slots_;
        size_t old_capacity = capacity_;
        size_t old_size = size_;
        size_t old_deleted = deleted_;

        if (new_capacity < capacity_) return;
        if (new_capacity == capacity_ && deleted_ == 0) return;

        auto delete_ctrl = [](int8_t* p) noexcept { ::operator delete(p); };
        auto delete_slots = [](stored_value_type* p) noexcept {
            DeallocateSlots(p);
        };

        std::unique_ptr<int8_t, decltype(delete_ctrl)> new_ctrl_guard(
            static_cast<int8_t*>(::operator new(sizeof(int8_t) *
                                                control_count)),
            delete_ctrl);
        std::unique_ptr<stored_value_type, decltype(delete_slots)> new_slots_guard(
            AllocateSlots(new_capacity), delete_slots);

        // Point the table at the new storage while we populate it, but do not
        // touch the old storage until the transfer has fully succeeded.
        ctrl_ = new_ctrl_guard.get();
        slots_ = new_slots_guard.get();
        capacity_ = new_capacity;
        size_ = 0;
        deleted_ = 0;

        std::memset(ctrl_, kEmpty, control_count);

        try {
            if (old_slots) {
                for (size_t i = 0; i < old_capacity; ++i) {
                    if (old_ctrl[i] != kEmpty && old_ctrl[i] != kDeleted) {
                        stored_value_type* src = old_slots + i;
                        size_t hv = hash_(Policy::get_key(*src));
                        size_t pos = prepare_insert(hv);
                        // Copy when possible so a throwing rehash preserves the
                        // old table. Move-only values receive the basic guarantee.
                        ::new (slots_ + pos)
                            stored_value_type(std::move_if_noexcept(*src));
                        set_ctrl(pos, static_cast<int8_t>(H2(hv)));
                        ++size_;
                    }
                }
            }
        } catch (...) {
            for (size_t j = 0; j < capacity_; ++j) {
                if (ctrl_[j] != kEmpty && ctrl_[j] != kDeleted)
                    slots_[j].~stored_value_type();
            }
            ctrl_ = old_ctrl;
            slots_ = old_slots;
            capacity_ = old_capacity;
            size_ = old_size;
            deleted_ = old_deleted;
            throw;
        }

        if (old_slots) {
            for (size_t i = 0; i < old_capacity; ++i) {
                if (old_ctrl[i] != kEmpty && old_ctrl[i] != kDeleted)
                    old_slots[i].~stored_value_type();
            }
            DeallocateSlots(old_slots);
            ::operator delete(old_ctrl);
        }

        new_ctrl_guard.release();
        new_slots_guard.release();
    }

    void copy_from(const raw_hash_set& other) {
        if (other.capacity_ == 0) return;
        try {
            rehash_impl(other.capacity_);
            for (size_t i = 0; i < other.capacity_; ++i) {
                if (other.ctrl_[i] != kEmpty && other.ctrl_[i] != kDeleted) {
                    const stored_value_type& src = other.slots_[i];
                    size_t hv = hash_(Policy::get_key(src));
                    size_t pos = prepare_insert(hv);
                    ::new (slots_ + pos) stored_value_type(src);
                    set_ctrl(pos, static_cast<int8_t>(H2(hv)));
                    ++size_;
                }
            }
        } catch (...) {
            destroy_slots();
            reset_layout();
            throw;
        }
    }

    // ── Probe: find matching key or return capacity_ ──────────────
    template <typename K>
    size_t find_impl(const K& key, size_t hash_val) const {
        if (capacity_ == 0) return capacity_;
        assert(capacity_ > 0 && zeta::has_single_bit(capacity_)); // power of 2
        uint8_t h2 = H2(hash_val);
        size_t pos = hash_val & (capacity_ - 1);
        const size_t group_count =
            (capacity_ + kGroupWidth - 1) / kGroupWidth;
        size_t groups_probed = 0;

        for (;;) {
            const int8_t* group = ctrl_ + pos;
            uint32_t mask = MatchBitmask(group, h2);

            while (mask != 0) {
                size_t off = LowestBitSet(mask);
                size_t idx = (pos + off) & (capacity_ - 1);
                if (ctrl_[idx] == kEmpty) return capacity_;
                if (keys_equal(key, Policy::get_key(slots_[idx]))) return idx;
                mask &= (mask - 1);
            }

            if (MatchEmpty(group) != 0) return capacity_;
            if (++groups_probed >= group_count) {
                // A table can temporarily contain only live or deleted
                // slots after a full erase cycle. Bound the probe so lookup
                // still terminates; the next insertion will rebuild it.
                return capacity_;
            }
            // Triangular group offsets spread colliding keys across probe
            // groups while retaining SIMD-friendly, fixed-width loads.
            pos = (pos + groups_probed * kGroupWidth) & (capacity_ - 1);
        }
    }

    template <typename K>
    bool keys_equal(const K& lookup, const key_type& stored) const {
        if constexpr (requires { eq_(lookup, stored); }) {
            return eq_(lookup, stored);
        } else {
            return eq_(stored, lookup);
        }
    }

    // ── Insert: find empty/deleted slot ───────────────────────────
    size_t prepare_insert(size_t hash_val) noexcept {
        assert(capacity_ > 0 && zeta::has_single_bit(capacity_));
        size_t pos = hash_val & (capacity_ - 1);
        size_t groups_probed = 0;
        size_t first_deleted = capacity_;

        for (;;) {
            const int8_t* group = ctrl_ + pos;
            uint32_t mask = MatchEmptyOrDeleted(group);

            while (mask != 0) {
                size_t off = LowestBitSet(mask);
                size_t idx = (pos + off) & (capacity_ - 1);
                if (ctrl_[idx] == kEmpty)
                    return (first_deleted != capacity_) ? first_deleted : idx;
                if (first_deleted == capacity_) first_deleted = idx;
                mask &= (mask - 1);
            }
            ++groups_probed;
            pos = (pos + groups_probed * kGroupWidth) & (capacity_ - 1);
        }
    }

    // ── Emplace helpers ───────────────────────────────────────────
    // General emplace (constructs value first, may be wasteful)
    template <typename... Args>
    std::pair<iterator, bool> emplace_impl(Args&&... args) {
        stored_value_type tmp(std::forward<Args>(args)...);
        const key_type& key = Policy::get_key(tmp);
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) return {iterator_at(idx), false};
        return emplace_new(key, hash_val, std::move(tmp));
    }

    // Low-level emplace: key already hashed, not present, value args follow
    template <typename... Args>
    std::pair<iterator, bool> emplace_new(const key_type& /*key*/,
                                          size_t hash_val,
                                          Args&&... args) {
        ensure_capacity_for_insert();
        size_t pos = prepare_insert(hash_val);
        if (ctrl_[pos] == kDeleted) --deleted_;
        ::new (slots_ + pos) stored_value_type(std::forward<Args>(args)...);
        set_ctrl(pos, static_cast<int8_t>(H2(hash_val)));
        ++size_;
        return {iterator_at(pos), true};
    }

    std::pair<iterator, bool> insert_stored(stored_value_type&& value) {
        return insert_stored(value);
    }

    std::pair<iterator, bool> insert_stored(stored_value_type& value) {
        const key_type& key = Policy::get_key(value);
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) return {iterator_at(idx), false};

        // Grow before moving from the caller's value so a failed allocation
        // or throwing rehash leaves an rvalue insert argument intact.
        ensure_capacity_for_insert();
        size_t pos = prepare_insert(hash_val);
        if (ctrl_[pos] == kDeleted) --deleted_;
        ::new (slots_ + pos) stored_value_type(std::move(value));
        set_ctrl(pos, static_cast<int8_t>(H2(hash_val)));
        ++size_;
        return {iterator_at(pos), true};
    }

    std::pair<iterator, bool> insert_stored(const stored_value_type& value) {
        const key_type& key = Policy::get_key(value);
        size_t hash_val = hash_(key);
        size_t idx = find_impl(key, hash_val);
        if (idx != capacity_) return {iterator_at(idx), false};

        ensure_capacity_for_insert();
        size_t pos = prepare_insert(hash_val);
        if (ctrl_[pos] == kDeleted) --deleted_;
        ::new (slots_ + pos) stored_value_type(value);
        set_ctrl(pos, static_cast<int8_t>(H2(hash_val)));
        ++size_;
        return {iterator_at(pos), true};
    }

    void ensure_capacity_for_insert() {
        const size_t load_limit = capacity_ - capacity_ / 8;
        if (capacity_ == 0 || size_ >= load_limit) {
            rehash_impl(checked_next_capacity(capacity_));
        } else if (deleted_ >= load_limit - size_) {
            rehash_impl(capacity_);
        }
    }
};

} // namespace container_internal
} // namespace zeta

#undef ZETA_CONTAINER_INTERNAL_NEON
#undef ZETA_CONTAINER_INTERNAL_SSE2
#undef ZETA_CONTAINER_INTERNAL_SCALAR

#endif // ZETA_CONTAINER_INTERNAL_RAW_HASH_SET_H
