// The software RHI backend: a CPU rasterizer behind the same factory pair.
//
// It is a real backend, not a stub: it owns a color target and a depth buffer,
// rasterizes triangles with barycentric coverage and a depth test, and reads
// pixels back. That is enough for a headless lane to run the engine's rendering
// contract end to end - clear, draw, read, compare - with no device.
//
// Contract: docs/design/rhi-multibackend-notes.md (Room A). Registration is the
// same pair of functions every backend uses, in this library's own file.

#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/SoftwareFramebuffer.h"

#include "whale/core/Log.h"
#include "whale/rhi/software/SoftwareBackend.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

namespace whale::rhi {

namespace {

struct Rgba8 {
    u8 red = 0;
    u8 green = 0;
    u8 blue = 0;
    u8 alpha = 0;
};

// The framebuffer object a caller owns. Plain data plus a table: the caller
// reaches it only through software::Api, so nothing here is public.
struct SoftwareFramebuffer {
    u32 width = 0;
    u32 height = 0;
    std::vector<Rgba8> color;
    std::vector<f32> depth;
};

f32 edge(const Vec2& a, const Vec2& b, const Vec2& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

f32 to_byte(f32 value) {
    return std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f;
}

bool sw_begin(software::ObjectHandle object) {
    const auto* buffer = static_cast<const SoftwareFramebuffer*>(object);
    return buffer != nullptr && !buffer->color.empty();
}

void sw_clear(software::ObjectHandle object, f32 red, f32 green, f32 blue, f32 alpha) {
    auto* buffer = static_cast<SoftwareFramebuffer*>(object);
    if (buffer == nullptr) {
        return;
    }
    const Rgba8 clear{static_cast<u8>(to_byte(red)), static_cast<u8>(to_byte(green)),
                      static_cast<u8>(to_byte(blue)), static_cast<u8>(to_byte(alpha))};
    std::fill(buffer->color.begin(), buffer->color.end(), clear);
    std::fill(buffer->depth.begin(), buffer->depth.end(), 1.0f);
}

// Clip space to screen space: x in [-1, 1] maps to [0, width), and y flips so a
// counter-clockwise winding in device space stays front-facing in the buffer.
Vec2 sw_screen(u32 width, u32 height, const Vec3& position) {
    const f32 sx = (position.x * 0.5f + 0.5f) * static_cast<f32>(width);
    const f32 sy = (1.0f - (position.y * 0.5f + 0.5f)) * static_cast<f32>(height);
    return {sx, sy};
}

void sw_draw_triangle(software::ObjectHandle object, const software::Vertex* vertices) {
    auto* buffer = static_cast<SoftwareFramebuffer*>(object);
    if (buffer == nullptr || vertices == nullptr) {
        return;
    }
    const Vec2 a = sw_screen(buffer->width, buffer->height, vertices[0].position);
    const Vec2 b = sw_screen(buffer->width, buffer->height, vertices[1].position);
    const Vec2 c = sw_screen(buffer->width, buffer->height, vertices[2].position);
    const f32 area = edge(a, b, c);
    if (area == 0.0f || !std::isfinite(area)) {
        return;  // degenerate
    }
    const f32 inverse = 1.0f / area;

    const f32 min_x = std::floor(std::min({a.x, b.x, c.x}));
    const f32 max_x = std::ceil(std::max({a.x, b.x, c.x}));
    const f32 min_y = std::floor(std::min({a.y, b.y, c.y}));
    const f32 max_y = std::ceil(std::max({a.y, b.y, c.y}));
    const i32 first_x = std::max(0, static_cast<i32>(min_x));
    const i32 last_x = std::min(static_cast<i32>(buffer->width) - 1, static_cast<i32>(max_x));
    const i32 first_y = std::max(0, static_cast<i32>(min_y));
    const i32 last_y = std::min(static_cast<i32>(buffer->height) - 1, static_cast<i32>(max_y));

    for (i32 y = first_y; y <= last_y; ++y) {
        for (i32 x = first_x; x <= last_x; ++x) {
            // Sample at the pixel centre, so a shared edge is never claimed by
            // both triangles and no visible hole opens on either side.
            const Vec2 point{static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f};
            const f32 w0 = edge(b, c, point) * inverse;
            const f32 w1 = edge(c, a, point) * inverse;
            const f32 w2 = edge(a, b, point) * inverse;
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) {
                continue;
            }
            const f32 z = w0 * vertices[0].position.z + w1 * vertices[1].position.z +
                          w2 * vertices[2].position.z;
            const std::size_t index =
                static_cast<std::size_t>(y) * buffer->width + static_cast<std::size_t>(x);
            if (z >= buffer->depth[index]) {
                continue;  // depth test: near is the smaller z
            }
            buffer->depth[index] = z;
            const Vec4 mixed = vertices[0].color * w0 + vertices[1].color * w1 +
                               vertices[2].color * w2;
            Rgba8& texel = buffer->color[index];
            texel.red = static_cast<u8>(to_byte(mixed.x));
            texel.green = static_cast<u8>(to_byte(mixed.y));
            texel.blue = static_cast<u8>(to_byte(mixed.z));
            texel.alpha = static_cast<u8>(to_byte(mixed.w));
        }
    }
}

bool sw_read_pixels(software::ObjectHandle object, void* out, usize bytes) {
    const auto* buffer = static_cast<const SoftwareFramebuffer*>(object);
    if (buffer == nullptr || out == nullptr) {
        return false;
    }
    const usize needed = static_cast<usize>(buffer->color.size()) * sizeof(Rgba8);
    if (bytes < needed) {
        return false;
    }
    std::memcpy(out, buffer->color.data(), needed);
    return true;
}

u32 sw_width(software::ObjectHandle object) {
    const auto* buffer = static_cast<const SoftwareFramebuffer*>(object);
    return buffer != nullptr ? buffer->width : 0;
}

u32 sw_height(software::ObjectHandle object) {
    const auto* buffer = static_cast<const SoftwareFramebuffer*>(object);
    return buffer != nullptr ? buffer->height : 0;
}

void sw_destroy(software::ObjectHandle object) {
    delete static_cast<SoftwareFramebuffer*>(object);
}

bool software_is_supported(u32 feature_level) {
    return feature_level >= kMinFeatureLevel && feature_level <= kMaxFeatureLevel;
}

void* software_create_device(const DeviceDesc&) {
    // The device path is not what this backend is for: it answers the software
    // surface. Refusing loudly keeps "a backend that renders" from being
    // mistaken for "a backend that can present".
    WHALE_LOG_ERROR("rhi", "software backend: no device object (use the software surface)");
    return nullptr;
}

void software_destroy_device(void*) {}

bool software_create_surface(const software::FrameDesc& desc, software::Api* api,
                             void** out_object) {
    if (api == nullptr || out_object == nullptr || desc.width == 0 || desc.height == 0) {
        return false;
    }
    auto buffer = std::make_unique<SoftwareFramebuffer>();
    buffer->width = desc.width;
    buffer->height = desc.height;
    buffer->color.assign(static_cast<std::size_t>(desc.width) * desc.height, Rgba8{});
    buffer->depth.assign(static_cast<std::size_t>(desc.width) * desc.height, 1.0f);
    *out_object = buffer.release();

    api->version = software::kApiVersion;
    api->begin = sw_begin;
    api->clear = sw_clear;
    api->draw_triangle = sw_draw_triangle;
    api->read_pixels = sw_read_pixels;
    api->width = sw_width;
    api->height = sw_height;
    api->destroy = sw_destroy;
    return true;
}

bool register_software_backend() {
    BackendEntry entry{};
    entry.id = BackendId::Software;
    entry.name = "software";
    entry.is_supported = software_is_supported;
    entry.create = software_create_device;
    entry.destroy = software_destroy_device;
    entry.create_software_surface = software_create_surface;
    return register_backend(entry);
}

} // namespace

// Linking this library is the registration.
static const bool g_software_registered = register_software_backend();

bool software_backend_registered() {
    return g_software_registered;
}

} // namespace whale::rhi
