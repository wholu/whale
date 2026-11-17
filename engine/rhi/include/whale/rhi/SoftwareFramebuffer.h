#pragma once

// The software framebuffer surface: the headless rendering path a backend may
// offer, described entirely in the interface.
//
// This is where a "real second backend that renders" is small enough to land
// without pretending: the interface declares a *surface* - a CPU framebuffer
// with a clear, a triangle draw and a readback - and a backend library fills it
// in. The renderer above never learns which backend answered, because the
// surface is the contract, exactly like `DeviceCapabilities`.
//
// Everything is plain data and function pointers, so a backend can hand the
// table over without exposing a type of its own.

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <cstdint>

namespace whale::rhi::software {

using ObjectHandle = void*;
using ApiVersion = u32;
inline constexpr ApiVersion kApiVersion = 1;

// What the caller asks for. Width and height are the framebuffer's extent.
struct FrameDesc {
    u32 width = 0;
    u32 height = 0;
};

// One vertex in normalized device coordinates; `color` is linear RGBA.
struct Vertex {
    Vec3 position{};  // x/y in [-1, 1], z in [0, 1] (near = 0)
    Vec4 color{0.0f, 0.0f, 0.0f, 1.0f};
};

// The function table a backend fills in. A null entry is a loud failure, never
// a silent no-op: `acquire_software_framebuffer()` refuses the backend.
struct Api {
    ApiVersion version = kApiVersion;
    bool (*begin)(ObjectHandle object) = nullptr;
    // Fills the color target with one clear color.
    void (*clear)(ObjectHandle object, f32 red, f32 green, f32 blue, f32 alpha) = nullptr;
    // Rasterizes one triangle. Winding is counter-clockwise in screen space.
    void (*draw_triangle)(ObjectHandle object, const Vertex* vertices) = nullptr;
    // Copies the color target out as tightly packed RGBA u8, row-major.
    bool (*read_pixels)(ObjectHandle object, void* out, usize bytes) = nullptr;
    u32 (*width)(ObjectHandle object) = nullptr;
    u32 (*height)(ObjectHandle object) = nullptr;
    void (*destroy)(ObjectHandle object) = nullptr;
};

// Asks the selected backend for a software framebuffer. Returns false - after
// logging - when no backend offers the surface, or when the table a backend
// hands back is incomplete. `out_object` is owned by the caller and must be
// released through the same table's `destroy`.
[[nodiscard]] bool acquire_software_framebuffer(const FrameDesc& desc, Api* out_api,
                                                ObjectHandle* out_object);

} // namespace whale::rhi::software
