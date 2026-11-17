#pragma once

#include <initializer_list>
#include <memory>
#include <type_traits>
#include <utility>

#include "whale/core/Config.h"

namespace whale {

// Contiguous, growable array. The only dynamic container used by core code.
//
// Invariants:
//  - [0, size_) contains constructed objects.
//  - [size_, capacity_) contains raw, uninitialized storage.
//  - capacity_ is either 0 or a power-of-two multiple of the growth policy.
template <typename T>
class Array {
public:
    using value_type = T;
    using iterator = T*;
    using const_iterator = const T*;

    Array() = default;

    explicit Array(usize initial_capacity) { reserve(initial_capacity); }

    Array(std::initializer_list<T> values) {
        reserve(values.size());
        for (const T& value : values) {
            push_back(value);
        }
    }

    ~Array() {
        clear();
        free_storage(data_, capacity_);
    }

    Array(const Array& other) {
        reserve(other.size_);
        for (const T& value : other) {
            push_back(value);
        }
    }

    Array& operator=(const Array& other) {
        if (this == &other) {
            return *this;
        }
        clear();
        reserve(other.size_);
        for (const T& value : other) {
            push_back(value);
        }
        return *this;
    }

    Array(Array&& other) noexcept
        : data_(other.data_), size_(other.size_), capacity_(other.capacity_) {
        other.data_ = nullptr;
        other.size_ = 0;
        other.capacity_ = 0;
    }

    Array& operator=(Array&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        clear();
        free_storage(data_, capacity_);
        data_ = other.data_;
        size_ = other.size_;
        capacity_ = other.capacity_;
        other.data_ = nullptr;
        other.size_ = 0;
        other.capacity_ = 0;
        return *this;
    }

    void reserve(usize new_capacity) {
        if (new_capacity <= capacity_) {
            return;
        }
        reallocate(new_capacity);
    }

    void resize(usize new_size) {
        if (new_size < size_) {
            std::destroy_n(data_ + new_size, size_ - new_size);
            size_ = new_size;
            return;
        }
        if (new_size > size_) {
            reserve(new_size);
            usize constructed = size_;
            try {
                for (usize index = size_; index < new_size; ++index) {
                    std::construct_at(data_ + index);
                    ++constructed;
                }
            } catch (...) {
                std::destroy_n(data_ + size_, constructed - size_);
                throw;
            }
            size_ = new_size;
        }
    }

    template <typename... Args>
    T& emplace_back(Args&&... args) {
        if (size_ == capacity_) {
            reallocate(capacity_ == 0 ? 8 : capacity_ * 2);
        }
        std::construct_at(data_ + size_, std::forward<Args>(args)...);
        ++size_;
        return data_[size_ - 1];
    }

    void push_back(const T& value) { emplace_back(value); }
    void push_back(T&& value) { emplace_back(std::move(value)); }

    void pop_back() {
        WHALE_ASSERT(size_ > 0, "pop_back on an empty Array");
        --size_;
        std::destroy_at(data_ + size_);
    }

    void clear() noexcept {
        if (data_ != nullptr) {
            std::destroy_n(data_, size_);
        }
        size_ = 0;
    }

    [[nodiscard]] T& operator[](usize index) {
        WHALE_ASSERT(index < size_, "Array index out of bounds");
        return data_[index];
    }

    [[nodiscard]] const T& operator[](usize index) const {
        WHALE_ASSERT(index < size_, "Array index out of bounds");
        return data_[index];
    }

    [[nodiscard]] T& front() {
        WHALE_ASSERT(size_ > 0, "front on an empty Array");
        return data_[0];
    }
    [[nodiscard]] const T& front() const {
        WHALE_ASSERT(size_ > 0, "front on an empty Array");
        return data_[0];
    }
    [[nodiscard]] T& back() {
        WHALE_ASSERT(size_ > 0, "back on an empty Array");
        return data_[size_ - 1];
    }
    [[nodiscard]] const T& back() const {
        WHALE_ASSERT(size_ > 0, "back on an empty Array");
        return data_[size_ - 1];
    }

    [[nodiscard]] T* data() noexcept { return data_; }
    [[nodiscard]] const T* data() const noexcept { return data_; }
    [[nodiscard]] usize size() const noexcept { return size_; }
    [[nodiscard]] usize capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

    [[nodiscard]] iterator begin() noexcept { return data_; }
    [[nodiscard]] iterator end() noexcept { return data_ + size_; }
    [[nodiscard]] const_iterator begin() const noexcept { return data_; }
    [[nodiscard]] const_iterator end() const noexcept { return data_ + size_; }

private:
    [[nodiscard]] static T* allocate_storage(usize count) {
        // A noinline boundary: the optimiser inlines this tiny helper and then
        // cannot relate the region size returned by ::operator new to the
        // constructs that follow, which trips -Wstringop-overflow on some GCC
        // builds even though every access is in bounds.
        return allocate_storage_impl(count);
    }

    [[nodiscard]] __attribute__((noinline)) static T* allocate_storage_impl(usize count) {
        const usize bytes = count * sizeof(T);
        if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
            return static_cast<T*>(::operator new(bytes, std::align_val_t{alignof(T)}));
        } else {
            return static_cast<T*>(::operator new(bytes));
        }
    }

    static void free_storage(T* pointer, usize count) noexcept {
        (void)count;
        if (pointer == nullptr) {
            return;
        }
        if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
            ::operator delete(pointer, std::align_val_t{alignof(T)});
        } else {
            ::operator delete(pointer);
        }
    }

    void reallocate(usize new_capacity) {
        T* new_data = allocate_storage(new_capacity);

        usize constructed = 0;
        try {
            if constexpr (std::is_nothrow_move_constructible_v<T>) {
                for (usize index = 0; index < size_; ++index) {
                    ::new (static_cast<void*>(new_data + index)) T(std::move(data_[index]));
                    ++constructed;
                }
            } else {
                for (usize index = 0; index < size_; ++index) {
                    ::new (static_cast<void*>(new_data + index)) T(data_[index]);
                    ++constructed;
                }
            }
        } catch (...) {
            std::destroy_n(new_data, constructed);
            free_storage(new_data, new_capacity);
            throw;
        }

        std::destroy_n(data_, size_);
        free_storage(data_, capacity_);
        data_ = new_data;
        capacity_ = new_capacity;
    }

    T* data_ = nullptr;
    usize size_ = 0;
    usize capacity_ = 0;
};

} // namespace whale
