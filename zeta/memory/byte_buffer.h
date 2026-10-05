#ifndef ZETA_MEMORY_BYTE_BUFFER_H
#define ZETA_MEMORY_BYTE_BUFFER_H

/// @file   memory/byte_buffer.h
/// @brief  Owning byte storage with prefix consumption.

#include "zeta/memory/resource_budget.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <limits>
#include <new>
#include <span>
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
public:
    using value_type = std::byte;

    ByteBuffer() = default;

    explicit ByteBuffer(ResourceBudget* budget) noexcept
        : budget_(budget) {}

    explicit ByteBuffer(std::size_t capacity, ResourceBudget* budget = nullptr)
        : budget_(budget) {
        Reserve(capacity);
    }

    ByteBuffer(const ByteBuffer& other)
        : storage_(other.storage_)
        , read_offset_(other.read_offset_)
        , budget_(other.budget_) {
        if (budget_ != nullptr && other.budget_bytes_ != 0) {
            const Status status = budget_->TryReserveMemory(other.budget_bytes_);
            if (!status.ok()) throw std::bad_alloc();
            budget_bytes_ = other.budget_bytes_;
        }
    }

    ByteBuffer& operator=(const ByteBuffer& other) {
        if (this == &other) return *this;
        ByteBuffer copy(other);
        Swap(copy);
        return *this;
    }

    ByteBuffer(ByteBuffer&& other) noexcept
        : storage_(std::move(other.storage_))
        , read_offset_(other.read_offset_)
        , budget_(other.budget_)
        , budget_bytes_(other.budget_bytes_) {
        other.read_offset_ = 0;
        other.budget_ = nullptr;
        other.budget_bytes_ = 0;
    }

    ByteBuffer& operator=(ByteBuffer&& other) noexcept {
        if (this == &other) return *this;
        ReleaseBudget();
        storage_ = std::move(other.storage_);
        read_offset_ = other.read_offset_;
        budget_ = other.budget_;
        budget_bytes_ = other.budget_bytes_;
        other.read_offset_ = 0;
        other.budget_ = nullptr;
        other.budget_bytes_ = 0;
        return *this;
    }

    ~ByteBuffer() {
        ReleaseBudget();
    }

    void Append(std::span<const std::byte> bytes) {
        const Status status = TryAppend(bytes);
        if (!status.ok()) throw std::bad_alloc();
    }

    [[nodiscard]] Status TryAppend(std::span<const std::byte> bytes) {
        if (bytes.empty()) return OkStatus();
        // A view returned by ReadableBytes() may alias storage_.  Copy aliased
        // input before compaction or vector growth invalidates that view, and
        // before vector::insert sees iterators from the destination vector.
        if (AliasesStorage(bytes)) {
            try {
                const std::vector<std::byte> copy(bytes.begin(), bytes.end());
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
        if (bytes.size() > std::numeric_limits<std::size_t>::max() -
                               storage_.size()) {
            return ResourceExhaustedError("byte buffer size overflow");
        }
        const Status capacity_status = TryReserve(storage_.size() + bytes.size());
        if (!capacity_status.ok()) return capacity_status;
        try {
            storage_.insert(storage_.end(), bytes.begin(), bytes.end());
        } catch (const std::bad_alloc&) {
            return ResourceExhaustedError("byte buffer append allocation failed");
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
        Compact();
        if (budget_ == nullptr) {
            try {
                storage_.reserve(capacity);
            } catch (const std::bad_alloc&) {
                return ResourceExhaustedError("byte buffer reserve allocation failed");
            } catch (...) {
                return InternalError("byte buffer reserve failed");
            }
            return OkStatus();
        }
        if (capacity <= budget_bytes_ && capacity <= storage_.capacity()) {
            return OkStatus();
        }

        std::size_t delta = 0;
        if (capacity > budget_bytes_) delta = capacity - budget_bytes_;
        if (budget_ != nullptr && delta != 0) {
            const Status status = budget_->TryReserveMemory(delta);
            if (!status.ok()) return status;
        }
        try {
            if (capacity > storage_.capacity()) storage_.reserve(capacity);
        } catch (const std::bad_alloc&) {
            if (budget_ != nullptr && delta != 0) budget_->ReleaseMemory(delta);
            return ResourceExhaustedError("byte buffer reserve allocation failed");
        } catch (...) {
            if (budget_ != nullptr && delta != 0) budget_->ReleaseMemory(delta);
            return InternalError("byte buffer reserve failed");
        }
        budget_bytes_ += delta;
        return OkStatus();
    }

    [[nodiscard]] std::size_t Capacity() const noexcept {
        return storage_.capacity();
    }

    [[nodiscard]] std::size_t ReservedMemory() const noexcept {
        return budget_bytes_;
    }

    [[nodiscard]] ResourceBudget* budget() const noexcept {
        return budget_;
    }

private:
    void ReleaseBudget() noexcept {
        if (budget_ != nullptr && budget_bytes_ != 0) {
            budget_->ReleaseMemory(budget_bytes_);
        }
        budget_bytes_ = 0;
    }

    void Swap(ByteBuffer& other) noexcept {
        storage_.swap(other.storage_);
        std::swap(read_offset_, other.read_offset_);
        std::swap(budget_, other.budget_);
        std::swap(budget_bytes_, other.budget_bytes_);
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

    std::vector<std::byte> storage_;
    std::size_t read_offset_ = 0;
    ResourceBudget* budget_ = nullptr;
    std::size_t budget_bytes_ = 0;
};

} // namespace zeta

#endif // ZETA_MEMORY_BYTE_BUFFER_H
