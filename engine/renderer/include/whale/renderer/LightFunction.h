#pragma once

// Light functions: a 2D pattern projected from a local light onto the receiver.
//
// The reference implements light functions as material graphs rendered into a texture atlas, then
// samples the atlas with a per-light light-space transform. This engine has a fixed material
// permutation set and no material graph, so the bounded v1 accepts an authored grayscale image
// directly. The runtime contract is the same: a deduplicated atlas slot, a per-light projection
// transform, spot/point UV generation, a disabled-brightness fade, and a multiplier applied to the
// light before shading.
//
// The atlas is 4x4 cells of 128x128 RGBA8 texels. Each cell reserves a two-texel border that
// replicates the nearest profile edge, so linear filtering at a cell boundary cannot read a
// neighbouring slot. Cell texels 2..125 carry the authored image; the shader maps [0, 1] UV to
// pixel centres 2.5..125.5. Texels store sqrt(value) and the shader squares the sampled value,
// matching the reference's gamma-compressed atlas.
//
// A record is 80 bytes and is indexed by the light's position in the canonical Lux light buffer:
//   params          x = fade distance, y = disabled brightness, z = 1-based atlas slot,
//                   w = tan(outer cone) for spot lights, -1 for point lights
//   world_to_light  column-major world -> light transform, light travel axis is +Z
//
// Slot 0 disables the function (multiplier 1). Slots above kAtlasCapacity read black. The module
// has no RHI dependency outside the two texture helpers, so the CPU twins can be tested headless.

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <memory>
#include <span>
#include <vector>

namespace whale::rhi {
class Device;
class Texture;
}

namespace whale::renderer::light_function {

inline constexpr u32 kAtlasCellsX = 4;
inline constexpr u32 kAtlasCellsY = 4;
inline constexpr u32 kAtlasCellSize = 128;
inline constexpr u32 kAtlasWidth = kAtlasCellsX * kAtlasCellSize;
inline constexpr u32 kAtlasHeight = kAtlasCellsY * kAtlasCellSize;
inline constexpr u32 kAtlasInset = 2;
// Authored texels are 2..125: 124 samples and 123 intervals.
inline constexpr u32 kAtlasProfileSpan = kAtlasCellSize - 2u * kAtlasInset;
inline constexpr u32 kAtlasCapacity = kAtlasCellsX * kAtlasCellsY;
inline constexpr f32 kDefaultFadeDistance = 100000.0f;

// Authored grayscale source. `texels` is row-major, one linear byte per texel in [0, 255].
struct Image {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> texels;

    [[nodiscard]] bool valid() const;
};

// Composed RGBA8 atlas. RGB carry sqrt(value) in [0, 255]; alpha is 255. Unused cells stay zero.
struct AtlasImage {
    u32 width = kAtlasWidth;
    u32 height = kAtlasHeight;
    std::vector<u8> texels;

    [[nodiscard]] bool valid() const;
};

// Deduplicates authored images by a caller-stable 64-bit id and bakes them into atlas slots in
// insertion order. Id 0 is reserved for "no function"; add() returns 0 when the id is invalid, the
// image is invalid, or the atlas is full.
class Atlas {
public:
    void clear();

    [[nodiscard]] u32 add(u64 function_id, const Image& image);
    [[nodiscard]] u32 slot_for(u64 function_id) const;
    [[nodiscard]] u32 slot_count() const { return static_cast<u32>(entries_.size()); }
    [[nodiscard]] const AtlasImage& image() const { return image_; }

private:
    struct Entry {
        u64 function_id = 0;
        u32 slot = 0;
    };

    std::vector<Entry> entries_;
    AtlasImage image_;
};

// Bakes one source image into a cell-sized RGBA8 buffer. The span must hold
// cell_size * cell_size * 4 bytes. The two-texel border replicates the nearest authored edge.
[[nodiscard]] bool bake_cell(const Image& image, std::span<u8> out_rgba8,
                             u32 cell_size = kAtlasCellSize);

// CPU twin of the shader's atlas lookup. Slot is 1-based. Sampling filters the encoded values
// first and squares the result, exactly like the GPU's linear filter followed by the shader's
// gamma decompression. Returns zero for slot 0, an invalid atlas, or a slot above capacity.
[[nodiscard]] f32 sample_atlas(const AtlasImage& atlas, u32 slot, f32 u, f32 v);

struct Record {
    // x = fade distance, y = disabled brightness, z = 1-based atlas slot,
    // w = tan(outer cone) for spot lights, -1 for point lights.
    Vec4 params{0.0f, kDefaultFadeDistance, 0.0f, -1.0f};
    Mat4 world_to_light = Mat4::identity();
};
static_assert(sizeof(Record) == 80, "Record must match the std430 80-byte per-light layout");
static_assert(offsetof(Record, params) == 0);
static_assert(offsetof(Record, world_to_light) == 16);

// Authoring input for one light. `travel_axis` is the direction the luminaire emits along (the
// spot cone axis, or world down for an oriented point-light pattern). The deterministic basis uses
// world +Y unless the axis is nearly vertical, then world +X. The scene format has no pattern yaw
// yet; this is recorded as a v1 limitation.
struct Desc {
    u32 atlas_slot = 0; // 1-based; 0 disables the function
    f32 fade_distance = kDefaultFadeDistance;
    f32 disabled_brightness = 0.0f;
    Vec3 light_position{};
    Vec3 travel_axis{0.0f, -1.0f, 0.0f};
    bool spot = false;
    f32 outer_cone_radians = 0.0f;
};

[[nodiscard]] Record make_record(const Desc& desc);

// CPU twin of the shader's light-space projection. `world` is the receiver. Returns false when the
// transform is degenerate (zero axis, zero-length local vector, or a spot on the light plane).
// u and v are wrapped into [0, 1) with fract(), matching the reference.
[[nodiscard]] bool project_uv(const Record& record, const Vec3& world, f32& u, f32& v);

// Reference fade: saturate((fade_distance - view_distance) / (fade_distance * 0.2)). A
// non-positive fade distance disables fading and returns 1.
[[nodiscard]] f32 fade_alpha(const Record& record, const Vec3& world, const Vec3& camera_position);

// Full CPU multiplier for one light: no slot -> 1, invalid slot/atlas -> 0, otherwise the sampled
// value blended from disabled_brightness by fade_alpha().
[[nodiscard]] f32 evaluate(const Record& record, const AtlasImage& atlas, const Vec3& world,
                           const Vec3& camera_position);

// Creates and uploads the atlas as Rgba8Unorm with Sampled | TransferDst usage. Returns nullptr
// with a log message on failure.
[[nodiscard]] std::unique_ptr<rhi::Texture> create_atlas_texture(rhi::Device& device,
                                                                 const AtlasImage& atlas,
                                                                 const char* name = "light_function_atlas");

// 1x1 white fallback used when a frame supplies no light-function atlas.
[[nodiscard]] std::unique_ptr<rhi::Texture> create_fallback_texture(
    rhi::Device& device, const char* name = "light_function_fallback");

[[nodiscard]] constexpr u32 slot_cell_x(u32 slot) { return (slot - 1u) % kAtlasCellsX; }
[[nodiscard]] constexpr u32 slot_cell_y(u32 slot) { return (slot - 1u) / kAtlasCellsX; }

} // namespace whale::renderer::light_function
