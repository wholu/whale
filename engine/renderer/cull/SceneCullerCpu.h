#pragma once

// CPU reference for the GPU scene cull (lane E4).
//
// The device pass must never drop an item the reference keeps: a false "occluded" hides geometry, while
// a missed cull only costs a draw. This reference is therefore written to be exactly as conservative as
// `shaders/glsl/scene_cull.comp` and no more: the same plane test, the same projection rules, the same
// pyramid walk (`cull/HizOcclusion.h`), and the same "keep it when in doubt" fallbacks. Device gates
// compare the two lists.

#include "cull/HizOcclusion.h"
#include "cull/SceneCuller.h"
#include "whale/math/Mat4.h"

#include <array>
#include <vector>

namespace whale::renderer::cull {

struct SceneCullCpuView {
    Mat4 view_projection{};
    std::array<Vec4, 6> planes{};
    u32 viewport_width = 0;
    u32 viewport_height = 0;
    u32 padding_texels = 0;
};

// Same plane extraction the GPU path uses, so a gate that compares the two is comparing one algorithm.
[[nodiscard]] SceneCullCpuView scene_cull_cpu_view(const Mat4& view_projection, u32 viewport_width,
                                                   u32 viewport_height, u32 padding_texels);

// Returns the ids of the items that survive, in table order.
[[nodiscard]] std::vector<u32> scene_cull_cpu(const SceneCullCpuView& view,
                                              std::span<const SceneCullItem> items,
                                              const HizPyramidView& pyramid);

} // namespace whale::renderer::cull
