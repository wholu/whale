#pragma once

// The software RHI backend's own header: what a consumer can ask about it
// without naming a type from the library.

#include "whale/core/Config.h"

namespace whale::rhi {

// True when this library was built and linked (its registration ran).
[[nodiscard]] bool software_backend_registered();

} // namespace whale::rhi
