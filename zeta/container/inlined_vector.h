#ifndef ZETA_CONTAINER_INLINED_VECTOR_H
#define ZETA_CONTAINER_INLINED_VECTOR_H

/// @file   container/inlined_vector.h
/// @brief  A `std::vector`-like container with small-buffer optimization.
///
/// `zeta::InlinedVector<T, N>` stores up to `N` elements inline (no heap
/// allocation).  When the size exceeds `N`, elements are moved to the heap.
/// The API mirrors `std::vector`.
///
/// Example:
///   zeta::InlinedVector<int, 8> v = {1, 2, 3};  // no heap allocation
///   v.push_back(4);                               // still inline
///   for (int i = 5; i <= 20; ++i) v.push_back(i); // moves to heap at 9th

#include <algorithm>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <functional>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace zeta {

template <typename T, size_t N>
class InlinedVector {
    static_assert(N > 0, "InlinedVector requires N > 0");

    // Inline storage, properly aligned for T
    alignas(T) char inline_buf_[sizeof(T) * N];

    T*     data_     = inline_ptr();
    size_t size_     = 0;
    size_t capacity_ = N;

    bool is_inline() const noexcept { return data_ == inline_ptr(); }
    T*   inline_ptr()       noexcept {
        return reinterpret_cast<T*>(inline_buf_);
    }
    const T* inline_ptr() const noexcept {
        return reinterpret_cast<const T*>(inline_buf_);
    }

    [[nodiscard]] bool aliases_element(const T* value) const noexcept {
        std::less<const T*> less;
        return !less(value, data_) && !less(data_ + size_, value);
    }

    static T* allocate_heap(size_t count) {
        if (count > max_size_value()) {
            throw std::length_error("InlinedVector capacity is too large");
        }
        return static_cast<T*>(
            ::operator new(sizeof(T) * count,
                           std::align_val_t(alignof(T))));
    }

    static void deallocate_heap(T* data) noexcept {
        ::operator delete(data, std::align_val_t(alignof(T)));
    }

    static constexpr size_t max_size_value() noexcept {
        return std::numeric_limits<size_t>::max() / sizeof(T);
    }

    [[nodiscard]] size_t next_capacity() const {
        const size_t limit = max_size_value();
        if (capacity_ >= limit) {
            throw std::length_error("InlinedVector capacity is too large");
        }
        size_t new_cap = capacity_ > limit / 2 ? limit : capacity_ * 2;
        if (new_cap < 4) new_cap = std::min<size_t>(4, limit);
        return new_cap;
    }

    void alloc_heap(size_t new_cap) {
        T* new_data = allocate_heap(new_cap);
        size_t n = size_;
        size_t i = 0;
        try {
            for (; i < n; ++i) {
                ::new (new_data + i) T(std::move(data_[i]));
            }
        } catch (...) {
            // Destroy successfully moved elements in new storage.
            for (size_t j = 0; j < i; ++j) new_data[j].~T();
            deallocate_heap(new_data);
            throw;
        }
        // All moves succeeded — destroy old elements and swap.
        for (i = 0; i < n; ++i) data_[i].~T();
        if (!is_inline()) deallocate_heap(data_);
        data_ = new_data;
        capacity_ = new_cap;
    }

    void grow() {
        alloc_heap(next_capacity());
    }

    void grow_to(size_t required) {
        if (required > max_size_value()) {
            throw std::length_error("InlinedVector capacity is too large");
        }
        size_t new_cap = next_capacity();
        if (new_cap < required) new_cap = required;
        alloc_heap(new_cap);
    }

public:
    using value_type      = T;
    using size_type       = size_t;
    using difference_type = ptrdiff_t;
    using reference       = T&;
    using const_reference = const T&;
    using pointer         = T*;
    using const_pointer   = const T*;
    using iterator        = T*;
    using const_iterator  = const T*;
    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    // ── Construction / destruction ────────────────────────────────
    InlinedVector() = default;

    explicit InlinedVector(size_t count, const T& value = T{}) {
        reserve(count);
        try {
            for (size_t i = 0; i < count; ++i) {
                ::new (data_ + size_) T(value);
                ++size_;
            }
        } catch (...) {
            for (size_t j = 0; j < size_; ++j) data_[j].~T();
            if (!is_inline()) deallocate_heap(data_);
            throw;
        }
    }

    InlinedVector(std::initializer_list<T> ilist) {
        reserve(ilist.size());
        try {
            for (const T& v : ilist) {
                ::new (data_ + size_) T(v);
                ++size_;
            }
        } catch (...) {
            for (size_t j = 0; j < size_; ++j) data_[j].~T();
            if (!is_inline()) deallocate_heap(data_);
            throw;
        }
    }

    ~InlinedVector() {
        clear();
        if (!is_inline()) deallocate_heap(data_);
    }

    InlinedVector(const InlinedVector& other)
        requires std::copy_constructible<T> {
        reserve(other.size_);
        try {
            for (size_t i = 0; i < other.size_; ++i) {
                ::new (data_ + size_) T(other.data_[i]);
                ++size_;
            }
        } catch (...) {
            for (size_t j = 0; j < size_; ++j) data_[j].~T();
            if (!is_inline()) deallocate_heap(data_);
            throw;
        }
    }

    InlinedVector& operator=(const InlinedVector& other)
        requires std::copy_constructible<T> {
        if (this != &other) {
            clear();
            reserve(other.size_);
            for (size_t i = 0; i < other.size_; ++i) {
                ::new (data_ + size_) T(other.data_[i]);
                ++size_;
            }
        }
        return *this;
    }

    InlinedVector(InlinedVector&& other)
        noexcept(std::is_nothrow_move_constructible_v<T>) {
        if (other.is_inline()) {
            // Move inline elements one by one
            try {
                for (size_t i = 0; i < other.size_; ++i) {
                    ::new (inline_ptr() + size_) T(std::move(other.inline_ptr()[i]));
                    ++size_;
                }
            } catch (...) {
                for (size_t j = 0; j < size_; ++j) inline_ptr()[j].~T();
                throw;
            }
            other.destroy_inline();
        } else {
            // Steal heap pointer
            data_     = other.data_;
            size_     = other.size_;
            capacity_ = other.capacity_;
            other.data_     = other.inline_ptr();
            other.size_     = 0;
            other.capacity_ = N;
        }
    }

    InlinedVector& operator=(InlinedVector&& other)
        noexcept(std::is_nothrow_move_constructible_v<T>) {
        if (this != &other) {
            clear();
            if (!is_inline()) deallocate_heap(data_);

            if (other.is_inline()) {
                data_     = inline_ptr();
                capacity_ = N;
                for (size_t i = 0; i < other.size_; ++i) {
                    ::new (data_ + size_) T(std::move(other.inline_ptr()[i]));
                    ++size_;
                }
                other.destroy_inline();
            } else {
                data_     = other.data_;
                size_     = other.size_;
                capacity_ = other.capacity_;
                other.data_     = other.inline_ptr();
                other.size_     = 0;
                other.capacity_ = N;
            }
        }
        return *this;
    }

    // ── Capacity ──────────────────────────────────────────────────
    size_t size()     const noexcept { return size_; }
    size_t capacity() const noexcept { return capacity_; }
    bool   empty()    const noexcept { return size_ == 0; }
    size_t max_size() const noexcept { return max_size_value(); }

    void reserve(size_t n) {
        if (n > max_size_value()) {
            throw std::length_error("InlinedVector capacity is too large");
        }
        if (n > capacity_) grow_to(n);
    }

    void shrink_to_fit() {
        if (is_inline()) return;
        if (size_ <= N) {
            // Move back to inline.  Build into inline first, then
            // destroy old heap data — if a move throws, the heap
            // buffer is still intact and the destructor will free it.
            T* old_data = data_;
            size_t i = 0;
            try {
                for (; i < size_; ++i) {
                    ::new (inline_ptr() + i) T(std::move(old_data[i]));
                }
            } catch (...) {
                for (size_t j = 0; j < i; ++j) inline_ptr()[j].~T();
                throw;
            }
            for (i = 0; i < size_; ++i) old_data[i].~T();
            deallocate_heap(old_data);
            data_ = inline_ptr();
            capacity_ = N;
        } else {
            // Reallocate to exact size
            T* new_data = allocate_heap(size_);
            size_t i = 0;
            try {
                for (; i < size_; ++i) {
                    ::new (new_data + i) T(std::move(data_[i]));
                }
            } catch (...) {
                for (size_t j = 0; j < i; ++j) new_data[j].~T();
                deallocate_heap(new_data);
                throw;
            }
            for (i = 0; i < size_; ++i) data_[i].~T();
            deallocate_heap(data_);
            data_ = new_data;
            capacity_ = size_;
        }
    }

    // ── Element access ────────────────────────────────────────────
    T& operator[](size_t i)             noexcept { assert(i < size_); return data_[i]; }
    const T& operator[](size_t i) const noexcept { assert(i < size_); return data_[i]; }

    T& at(size_t i) {
        if (i >= size_) throw std::out_of_range("InlinedVector::at");
        return data_[i];
    }
    const T& at(size_t i) const {
        if (i >= size_) throw std::out_of_range("InlinedVector::at");
        return data_[i];
    }

    T& front()       noexcept { assert(!empty()); return data_[0]; }
    const T& front() const noexcept { assert(!empty()); return data_[0]; }
    T& back()        noexcept { assert(!empty()); return data_[size_ - 1]; }
    const T& back()  const noexcept { assert(!empty()); return data_[size_ - 1]; }

    T* data()             noexcept { return data_; }
    const T* data() const noexcept { return data_; }

    // ── Iterators ─────────────────────────────────────────────────
    iterator       begin()        noexcept { return data_; }
    const_iterator begin()  const noexcept { return data_; }
    const_iterator cbegin() const noexcept { return data_; }
    iterator       end()          noexcept { return data_ + size_; }
    const_iterator end()    const noexcept { return data_ + size_; }
    const_iterator cend()   const noexcept { return data_ + size_; }

    reverse_iterator       rbegin()        noexcept { return reverse_iterator(end()); }
    const_reverse_iterator rbegin()  const noexcept { return const_reverse_iterator(end()); }
    reverse_iterator       rend()          noexcept { return reverse_iterator(begin()); }
    const_reverse_iterator rend()    const noexcept { return const_reverse_iterator(begin()); }

    // ── Modifiers ─────────────────────────────────────────────────
    void push_back(const T& v) {
        if (size_ >= capacity_ && aliases_element(&v)) {
            T copy(v);
            grow();
            ::new (data_ + size_) T(std::move(copy));
            ++size_;
            return;
        }
        if (size_ >= capacity_) grow();
        ::new (data_ + size_) T(v);
        ++size_;
    }

    void push_back(T&& v) {
        if (size_ >= capacity_ && aliases_element(&v)) {
            T moved(std::move(v));
            grow();
            ::new (data_ + size_) T(std::move(moved));
            ++size_;
            return;
        }
        if (size_ >= capacity_) grow();
        ::new (data_ + size_) T(std::move(v));
        ++size_;
    }

    template <typename... Args>
    T& emplace_back(Args&&... args) {
        if (size_ >= capacity_) {
            const size_t new_cap = next_capacity();
            T* new_data = allocate_heap(new_cap);
            size_t relocated = 0;
            bool appended = false;
            try {
                // Arguments may refer to any part of the existing storage.
                // Construct first, while all old elements are still alive.
                ::new (new_data + size_) T(std::forward<Args>(args)...);
                appended = true;
                for (; relocated < size_; ++relocated) {
                    ::new (new_data + relocated) T(std::move_if_noexcept(data_[relocated]));
                }
            } catch (...) {
                for (size_t i = 0; i < relocated; ++i) new_data[i].~T();
                if (appended) new_data[size_].~T();
                deallocate_heap(new_data);
                throw;
            }
            for (size_t i = 0; i < size_; ++i) data_[i].~T();
            if (!is_inline()) deallocate_heap(data_);
            data_ = new_data;
            capacity_ = new_cap;
            return data_[size_++];
        }
        ::new (data_ + size_) T(std::forward<Args>(args)...);
        ++size_;
        return data_[size_ - 1];
    }

    void pop_back() {
        assert(!empty());
        data_[--size_].~T();
    }

    iterator insert(const_iterator pos, const T& v) {
        if (aliases_element(&v)) {
            T copy(v);
            return emplace(pos, std::move(copy));
        }
        return emplace(pos, v);
    }

    iterator insert(const_iterator pos, T&& v) {
        if (aliases_element(&v)) {
            T moved(std::move(v));
            return emplace(pos, std::move(moved));
        }
        return emplace(pos, std::move(v));
    }

    template <typename... Args>
    iterator emplace(const_iterator pos, Args&&... args) {
        if constexpr (sizeof...(Args) == 1) {
            auto forwarded_args =
                std::forward_as_tuple(std::forward<Args>(args)...);
            using Argument = decltype(std::get<0>(forwarded_args));
            if constexpr (std::is_same_v<std::remove_cvref_t<Argument>, T>) {
                const T* argument = std::addressof(std::get<0>(forwarded_args));
                if (aliases_element(argument)) {
                    if constexpr (std::is_lvalue_reference_v<Argument>) {
                        T copy(std::get<0>(forwarded_args));
                        return emplace(pos, std::move(copy));
                    } else {
                        T moved(std::move(std::get<0>(forwarded_args)));
                        return emplace(pos, std::move(moved));
                    }
                }
            }
        }
        size_t idx = static_cast<size_t>(pos - data_);
        if (size_ >= capacity_) {
            size_t new_cap = next_capacity();
            T* new_data = allocate_heap(new_cap);
            size_t i = 0;
            size_t constructed = 0;
            try {
                // Build elements before idx.
                for (; i < idx; ++i) {
                    ::new (new_data + i) T(std::move(data_[i]));
                    ++constructed;
                }
                // Construct new element.
                ::new (new_data + idx) T(std::forward<Args>(args)...);
                ++constructed;
                // Build elements after idx.
                for (i = idx; i < size_; ++i) {
                    ::new (new_data + i + 1) T(std::move(data_[i]));
                    ++constructed;
                }
            } catch (...) {
                for (size_t j = 0; j < constructed; ++j)
                    new_data[j].~T();
                deallocate_heap(new_data);
                throw;
            }
            // All constructions succeeded — destroy old elements.
            for (i = 0; i < size_; ++i) data_[i].~T();
            if (!is_inline()) deallocate_heap(data_);
            data_ = new_data;
            capacity_ = new_cap;
        } else {
            // Shift right: data_[size_-1 .. idx] → data_[size_ .. idx+1].
            // The loop's last iteration (i==idx+1) destroys data_[idx],
            // so we must NOT call data_[idx].~T() again.
            for (size_t i = size_; i > idx; --i) {
                ::new (data_ + i) T(std::move(data_[i - 1]));
                data_[i - 1].~T();
            }
            ::new (data_ + idx) T(std::forward<Args>(args)...);
        }
        ++size_;
        return data_ + idx;
    }

    iterator erase(const_iterator pos) {
        size_t idx = static_cast<size_t>(pos - data_);
        data_[idx].~T();
        for (size_t i = idx; i < size_ - 1; ++i) {
            ::new (data_ + i) T(std::move(data_[i + 1]));
            data_[i + 1].~T();
        }
        --size_;
        return data_ + idx;
    }

    void clear() {
        for (size_t i = 0; i < size_; ++i) data_[i].~T();
        size_ = 0;
    }

    void resize(size_t n, const T& val = T{}) {
        if (n < size_) {
            for (size_t i = n; i < size_; ++i) data_[i].~T();
        } else if (n > size_) {
            if (n > capacity_ && aliases_element(&val)) {
                T copy(val);
                reserve(n);
                for (size_t i = size_; i < n; ++i) {
                    ::new (data_ + i) T(copy);
                    ++size_;
                }
                return;
            }
            reserve(n);
            for (size_t i = size_; i < n; ++i) {
                ::new (data_ + i) T(val);
                ++size_;
            }
            return;
        }
        size_ = n;
    }

    void swap(InlinedVector& other) noexcept(std::is_nothrow_swappable_v<T> &&
                                             std::is_nothrow_move_constructible_v<T>) {
        using std::swap;
        // If both inline, swap element by element
        if (is_inline() && other.is_inline()) {
            size_t common = size_ < other.size_ ? size_ : other.size_;
            for (size_t i = 0; i < common; ++i) swap(data_[i], other.data_[i]);
            for (size_t i = common; i < other.size_; ++i)
                ::new (data_ + i) T(std::move(other.data_[i]));
            for (size_t i = common; i < size_; ++i)
                ::new (other.data_ + i) T(std::move(data_[i]));
            for (size_t i = other.size_; i < size_; ++i) data_[i].~T();
            for (size_t i = size_; i < other.size_; ++i) other.data_[i].~T();
            swap(size_, other.size_);
            return;
        }
        // Both heap-backed vectors only need their ownership metadata swapped.
        if (!is_inline() && !other.is_inline()) {
            swap(data_, other.data_);
            swap(size_, other.size_);
            swap(capacity_, other.capacity_);
            return;
        }

        // Move the inline objects into the heap-backed vector's own inline
        // storage before exchanging the heap pointer. Byte-copying these
        // objects would violate their lifetime and ownership invariants.
        if (is_inline() && !other.is_inline()) {
            const size_t inline_size = size_;
            size_t moved = 0;
            try {
                for (; moved < inline_size; ++moved) {
                    ::new (other.inline_ptr() + moved)
                        T(std::move(inline_ptr()[moved]));
                }
            } catch (...) {
                for (size_t i = 0; i < moved; ++i)
                    other.inline_ptr()[i].~T();
                throw;
            }

            for (size_t i = 0; i < inline_size; ++i) inline_ptr()[i].~T();

            T* heap_data = other.data_;
            const size_t heap_size = other.size_;
            const size_t heap_capacity = other.capacity_;
            data_ = heap_data;
            size_ = heap_size;
            capacity_ = heap_capacity;
            other.data_ = other.inline_ptr();
            other.size_ = inline_size;
            other.capacity_ = N;
            return;
        }

        // The reverse state is handled by the same transfer logic above.
        other.swap(*this);
    }

    friend void swap(InlinedVector& a, InlinedVector& b)
        noexcept(noexcept(a.swap(b))) {
        a.swap(b);
    }

    bool operator==(const InlinedVector& other) const {
        return size_ == other.size_ &&
               std::equal(begin(), end(), other.begin());
    }
    bool operator!=(const InlinedVector& other) const { return !(*this == other); }

private:
    void destroy_inline() noexcept {
        for (size_t i = 0; i < size_; ++i) inline_ptr()[i].~T();
        size_ = 0;
    }
};

} // namespace zeta

#endif // ZETA_CONTAINER_INLINED_VECTOR_H
