#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/rhi/Device.h"

#include <memory>
#include <span>

namespace whale::renderer {

inline constexpr u32 kMaxSkinBones = 128;
inline constexpr u64 kSkinPaletteBytes = kMaxSkinBones * sizeof(Mat4);

// Host-visible 8 KiB palette UBO. Static materials contain an identity palette
// so they can share the same set-1 layout; skinned draws overwrite it before
// recording. The palette is bound at set 1 binding 5 because Vulkan guarantees
// four descriptor sets and set 0-3 are already used.
class SkinPalette {
public:
    SkinPalette();
    ~SkinPalette();

    SkinPalette(const SkinPalette&) = delete;
    SkinPalette& operator=(const SkinPalette&) = delete;
    SkinPalette(SkinPalette&&) = delete;
    SkinPalette& operator=(SkinPalette&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device);
    [[nodiscard]] bool update(std::span<const Mat4> matrices);
    [[nodiscard]] const rhi::Buffer& buffer() const;
    // CPU mirror of the installed matrix (identity for an unset slot). Used by
    // callers that need the palette values on the host, e.g. the previous-frame
    // palette handoff for the Strata page velocity permutation.
    [[nodiscard]] const Mat4& matrix(u32 index) const noexcept;

private:
    std::unique_ptr<rhi::Buffer> buffer_;
    Mat4 matrices_[kMaxSkinBones]{};
};

} // namespace whale::renderer
