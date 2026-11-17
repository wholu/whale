#pragma once

#include "whale/core/Config.h"

namespace whale::fuzz {

// Installs a process-wide budget for operator new. The limit is checked before
// the underlying malloc, so a single absurd vector reserve fails with
// std::bad_alloc instead of committing the machine. A limit of 0 disables it.
void set_allocation_limit(usize bytes);

[[nodiscard]] usize allocation_limit();

// True when at least one allocation was denied since the last clear.
[[nodiscard]] bool allocation_limit_hit();
void clear_allocation_limit_hit();

[[nodiscard]] usize allocation_used();
[[nodiscard]] usize allocation_peak();

// Resets the high-water mark. Live usage is tracked across the whole run, so
// peak is meaningful relative to the corpus and the harness itself.
void reset_allocation_peak();

} // namespace whale::fuzz
