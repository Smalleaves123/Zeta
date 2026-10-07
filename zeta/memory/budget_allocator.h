#ifndef ZETA_MEMORY_BUDGET_ALLOCATOR_H
#define ZETA_MEMORY_BUDGET_ALLOCATOR_H

/// @file   memory/budget_allocator.h
/// @brief  Standard allocator adapter that reserves actual allocation bytes.

#include "zeta/memory/resource_budget.h"

#include <cstddef>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>

namespace zeta {

/// Charges each live allocation to a borrowed budget, including temporary
/// storage during container growth. The budget must outlive all allocations.
/// Copies retain the budget; moves and swaps transfer it with the storage.
template <typename T>
class BudgetAllocator {
public:
    using value_type = T;
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;

    BudgetAllocator() noexcept = default;
    explicit BudgetAllocator(ResourceBudget* budget) noexcept : budget_(budget) {}

    template <typename U>
    BudgetAllocator(const BudgetAllocator<U>& other) noexcept
        : budget_(other.budget()) {}

    [[nodiscard]] T* allocate(std::size_t count) {
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
            throw std::bad_array_new_length();
        }
        const std::size_t bytes = count * sizeof(T);
        if (budget_ != nullptr && !budget_->TryReserveMemory(bytes).ok()) {
            throw std::bad_alloc();
        }
        try {
            return std::allocator<T>().allocate(count);
        } catch (...) {
            if (budget_ != nullptr) budget_->ReleaseMemory(bytes);
            throw;
        }
    }

    void deallocate(T* memory, std::size_t count) noexcept {
        std::allocator<T>().deallocate(memory, count);
        if (budget_ != nullptr) budget_->ReleaseMemory(count * sizeof(T));
    }

    [[nodiscard]] ResourceBudget* budget() const noexcept { return budget_; }

    template <typename U>
    [[nodiscard]] bool operator==(const BudgetAllocator<U>& other) const noexcept {
        return budget_ == other.budget();
    }

private:
    ResourceBudget* budget_ = nullptr;
};

} // namespace zeta

#endif // ZETA_MEMORY_BUDGET_ALLOCATOR_H
