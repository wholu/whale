#pragma once

// The null RHI backend: a first-class backend that answers support and then
// refuses to build a device.
//
// Why it exists: a "no device" configuration must not be a special path in the
// renderer. the reference's own DynamicRHI loads NullDrv exactly this way - the same
// interface, the same selection, and the loud failure happens where a real
// backend would have failed. It is what lets a headless lane (CI, a tool, a
// server) run the engine's startup path with a device that answers honestly
// instead of pretending.
//
// It is registered in its own library, through the same factory pair every
// backend uses, so nothing on the interface side mentions it.

#include "whale/core/Config.h"

#include <cstdint>

namespace whale::rhi {

// The feature levels this backend answers. A level above it is refused loudly
// rather than partially implemented, which is the contract's rule: support is a
// yes that honours every entry point, or a no.
inline constexpr u32 kNullBackendMaxFeatureLevel = 2;

// True when this library was built and linked.
[[nodiscard]] bool null_backend_linked();

} // namespace whale::rhi
