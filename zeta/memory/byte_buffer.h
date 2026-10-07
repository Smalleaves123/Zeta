#ifndef ZETA_MEMORY_BYTE_BUFFER_H
#define ZETA_MEMORY_BYTE_BUFFER_H

/// @file   memory/byte_buffer.h
/// @brief  Owning byte storage with prefix consumption.

#include "zeta/memory/budget_allocator.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <new>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace zeta {

class ByteBufferView {
public:
    static constexpr std::size_t kNpos = static_cast<std::size_t>(-1);

    constexpr ByteBufferView() noexcept = default;

    constexpr explicit ByteBufferView(
        std::span<const std::byte> bytes) noexcept
        : bytes_(bytes) {}

    explicit ByteBufferView(std::string_view bytes) noexcept
        : bytes_(reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()) {}

    [[nodiscard]] constexpr std::span<const std::byte> Bytes() const noexcept {
        return bytes_;
    }

    [[nodiscard]] constexpr std::size_t Size() const noexcept {
        return bytes_.size();
    }

    [[nodiscard]] constexpr bool Empty() const noexcept {
        return bytes_.empty();
    }

    [[nodiscard]] constexpr const std::byte& operator[](
        std::size_t index) const noexcept {
        return bytes_[index];
    }

    [[nodiscard]] constexpr ByteBufferView Subspan(
        std::size_t offset, std::size_t count = kNpos) const noexcept {
        if (offset > bytes_.size()) return {};
        return ByteBufferView(bytes_.subspan(
            offset, std::min(count, bytes_.size() - offset)));
    }

    [[nodiscard]] std::string_view AsStringView() const noexcept {
        if (bytes_.empty()) return {};
        return std::string_view(
            reinterpret_cast<const char*>(bytes_.data()), bytes_.size());
    }

private:
    std::span<const std::byte> bytes_;
};

class ByteBuffer {
    using Storage = std::vector<std::byte, BudgetAllocator<std::byte>>;

public:
    using value_type = std::byte;

    ByteBuffer() = default;

    explicit ByteBuffer(ResourceBudget* budget) noexcept
        : storage_(BudgetAllocator<std::byte>(budget)) {}

    explicit ByteBuffer(std::size_t capacity, ResourceBudget* budget = nullptr)
        : storage_(BudgetAllocator<std::byte>(budget)) {
        Reserve(capacity);
    }

    ByteBuffer(const ByteBuffer& other) = default;

    ByteBuffer& operator=(const ByteBuffer& other) {
        if (this == &other) return *this;
        ByteBuffer copy(other);
        Swap(copy);
        return *this;
    }

    ByteBuffer(ByteBuffer&& other) noexcept
        : storage_(std::move(other.storage_))
        , read_offset_(std::exchange(other.read_offset_, 0)) {
        other.storage_.clear();
    }

    ByteBuffer& operator=(ByteBuffer&& other) noexcept {
        if (this == &other) return *this;
        storage_ = std::move(other.storage_);
        read_offset_ = std::exchange(other.read_offset_, 0);
        other.storage_.clear();
        return *this;
    }

    ~ByteBuffer() = default;

    void Append(std::span<const std::byte> bytes) {
        const Status status = TryAppend(bytes);
        if (!status.ok()) throw std::bad_alloc();
    }

    [[nodiscard]] Status TryAppend(std::span<const std::byte> bytes) {
        if (bytes.empty()) return OkStatus();
        if (bytes.size() > storage_.max_size() - Size()) {
            return ResourceExhaustedError("byte buffer size overflow");
        }
        // A view returned by ReadableBytes() may alias storage_.  Copy aliased
        // input before compaction or vector growth invalidates that view, and
        // before vector::insert sees iterators from the destination vector.
        if (AliasesStorage(bytes)) {
            try {
                const Storage copy(bytes.begin(), bytes.end(),
                                   storage_.get_allocator());
                return TryAppend(std::span<const std::byte>(copy.data(), copy.size()));
            } catch (const std::bad_alloc&) {
                return ResourceExhaustedError("byte buffer append allocation failed");
            }
        }
        // Keep the consumed prefix as reusable headroom while there is still
        // enough tail capacity.  Compact only when an append would otherwise
        // grow the vector; this avoids repeatedly moving a large readable
        // suffix in receive/consume loops.
        if (bytes.size() > storage_.capacity() - storage_.size()) Compact();
        try {
            storage_.insert(storage_.end(), bytes.begin(), bytes.end());
        } catch (const std::bad_alloc&) {
            return ResourceExhaustedError("byte buffer append allocation failed");
        } catch (const std::length_error&) {
            return ResourceExhaustedError("byte buffer size overflow");
        }
        return OkStatus();
    }

    void Append(std::string_view bytes) {
        Append(std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()));
    }

    [[nodiscard]] Status TryAppend(std::string_view bytes) {
        return TryAppend(std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()));
    }

    [[nodiscard]] std::span<const std::byte> ReadableBytes() const noexcept {
        if (Empty()) return {};
        return std::span<const std::byte>(
            storage_.data() + read_offset_, Size());
    }

    [[nodiscard]] ByteBufferView ReadableView() const noexcept {
        return ByteBufferView(ReadableBytes());
    }

    [[nodiscard]] std::size_t Size() const noexcept {
        return storage_.size() - read_offset_;
    }

    [[nodiscard]] bool Empty() const noexcept {
        return Size() == 0;
    }

    [[nodiscard]] bool Consume(std::size_t bytes) noexcept {
        if (bytes > Size()) return false;
        read_offset_ += bytes;
        if (read_offset_ == storage_.size()) {
            Clear();
        }
        return true;
    }

    void Clear() noexcept {
        storage_.clear();
        read_offset_ = 0;
    }

    void Reserve(std::size_t capacity) {
        const Status status = TryReserve(capacity);
        if (!status.ok()) throw std::bad_alloc();
    }

    [[nodiscard]] Status TryReserve(std::size_t capacity) {
        if (capacity > storage_.max_size()) {
            return ResourceExhaustedError("byte buffer capacity overflow");
        }
        Compact();
        try {
            storage_.reserve(capacity);
        } catch (const std::bad_alloc&) {
            return ResourceExhaustedError("byte buffer reserve allocation failed");
        } catch (const std::length_error&) {
            return ResourceExhaustedError("byte buffer capacity overflow");
        }
        return OkStatus();
    }

    [[nodiscard]] std::size_t Capacity() const noexcept {
        return storage_.capacity();
    }

    [[nodiscard]] std::size_t ReservedMemory() const noexcept {
        return budget() != nullptr ? storage_.capacity() : 0;
    }

    [[nodiscard]] ResourceBudget* budget() const noexcept {
        return storage_.get_allocator().budget();
    }

private:
    void Swap(ByteBuffer& other) noexcept {
        storage_.swap(other.storage_);
        std::swap(read_offset_, other.read_offset_);
    }

    [[nodiscard]] bool AliasesStorage(
        std::span<const std::byte> bytes) const noexcept {
        if (storage_.empty()) return false;
        const auto* storage_begin = storage_.data();
        const auto* storage_end = storage_begin + storage_.size();
        const auto* bytes_begin = bytes.data();
        const auto* bytes_end = bytes_begin + bytes.size();
        std::less<const std::byte*> less;
        return less(bytes_begin, storage_end) && less(storage_begin, bytes_end);
    }

    void Compact() {
        if (read_offset_ == 0) return;
        if (read_offset_ == storage_.size()) {
            Clear();
            return;
        }

        const auto readable_begin = storage_.begin() + read_offset_;
        std::move(readable_begin, storage_.end(), storage_.begin());
        storage_.resize(Size());
        read_offset_ = 0;
    }

    Storage storage_;
    std::size_t read_offset_ = 0;
};

} // namespace zeta

#endif // ZETA_MEMORY_BYTE_BUFFER_H
