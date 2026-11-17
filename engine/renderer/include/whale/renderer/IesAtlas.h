#pragma once

// Normalized IES profile atlas.
//
// Profiles are baked into one 512x512 RGBA16F 2D texture arranged as 4x4 cells of 128x128 texels.
// Texture x is the vertical angle fraction and texture y the horizontal angle fraction, matching
// the reference's profile texture layout. Each cell has a two-texel border that replicates the
// nearest edge, so linear filtering at a cell boundary cannot reach a neighbouring profile.
//
// A 2D atlas is used instead of a texture array because the current RHI upload path copies only
// array layer zero. The shader contract is unchanged: a 1-based slot selects one profile.

#include "whale/renderer/IesProfile.h"
#include "whale/rhi/Resources.h"

#include <memory>
#include <span>
#include <vector>

namespace whale::rhi {
class Device;
}

namespace whale::renderer::ies {

inline constexpr u32 kAtlasCellsX = 4;
inline constexpr u32 kAtlasCellsY = 4;
inline constexpr u32 kAtlasCellSize = 128;
inline constexpr u32 kAtlasWidth = kAtlasCellsX * kAtlasCellSize;
inline constexpr u32 kAtlasHeight = kAtlasCellsY * kAtlasCellSize;
inline constexpr u32 kAtlasInset = 2;
// The profile data occupies texels 2..125 in each axis: 124 sampled texels and 123 intervals.
inline constexpr u32 kAtlasProfileSpan = 124;
inline constexpr u32 kAtlasCapacity = kAtlasCellsX * kAtlasCellsY;

struct AtlasImage {
    u32 width = kAtlasWidth;
    u32 height = kAtlasHeight;
    std::vector<u16> texels; // RGBA16F, tightly packed, four channels per texel

    [[nodiscard]] bool valid() const;
};

// IEEE 754 binary16 conversion. Round-to-nearest-even for normal and subnormal values; infinities
// and NaNs are preserved with a non-zero payload.
[[nodiscard]] u16 float_to_half(f32 value);
[[nodiscard]] f32 half_to_float(u16 value);

// Bakes one profile into a cell of cell_size x cell_size RGBA16F texels. The output span must hold
// cell_size * cell_size * 4 half values. Values are clamped to [0, 1] after normalization by the
// profile peak. Returns false when the profile, the span size or the cell size is invalid.
[[nodiscard]] bool bake_profile_cell(const Profile& profile, std::span<u16> out_rgba16,
                                     u32 cell_size = kAtlasCellSize);

// Bakes up to kAtlasCapacity profiles into a fresh 512x512 atlas. Slot 1 is cell (0, 0); slot 16
// is cell (3, 3). Unused cells stay zero. Returns false when the profile list exceeds capacity.
[[nodiscard]] bool compose_atlas(std::span<const Profile> profiles, AtlasImage& out);

// CPU twin of the shader's atlas lookup. Slot is 1-based; 0 and values above kAtlasCapacity
// return zero. u is the vertical fraction, v the horizontal fraction. Both are clamped to [0, 1].
// The returned value is the red channel, which equals the normalized profile value.
[[nodiscard]] f32 sample_atlas(const AtlasImage& atlas, u32 slot, f32 u, f32 v);

// Creates and uploads the atlas. Returns nullptr with a log message on failure. The texture is
// Rgba16Float with Sampled | TransferDst usage.
[[nodiscard]] std::unique_ptr<rhi::Texture> create_ies_atlas_texture(rhi::Device& device,
                                                                     const AtlasImage& atlas,
                                                                     const char* name = "ies_atlas");

// 1x1 white RGBA16F fallback bound by Lux when no profile atlas is supplied.
[[nodiscard]] std::unique_ptr<rhi::Texture> create_ies_fallback_texture(
    rhi::Device& device, const char* name = "ies_fallback");

[[nodiscard]] constexpr u32 slot_cell_x(u32 slot) { return (slot - 1u) % kAtlasCellsX; }
[[nodiscard]] constexpr u32 slot_cell_y(u32 slot) { return (slot - 1u) / kAtlasCellsX; }

} // namespace whale::renderer::ies
