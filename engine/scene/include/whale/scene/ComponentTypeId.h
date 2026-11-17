#pragma once

#include "whale/core/Config.h"

#include <atomic>

namespace whale {

// Process-local component type id. Ids are assigned lazily and are *not*
// stable across runs; serialization stores names, never these numbers.
using ComponentTypeId = u32;

inline constexpr ComponentTypeId kInvalidComponentTypeId = 0;

[[nodiscard]] inline ComponentTypeId next_component_type_id() noexcept {
    static std::atomic<u32> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

template<typename T> [[nodiscard]] ComponentTypeId type_id() noexcept {
    static const ComponentTypeId id = next_component_type_id();
    return id;
}

} // namespace whale
