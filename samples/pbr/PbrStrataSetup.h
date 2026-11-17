#pragma once

// The Strata setup the frame needs before any draw item is built, out of `main.cpp`.
//
// Four decisions, each opt-in and each able to say no without stopping the frame:
//   * the cull module (`strata_cull.comp.spv`) - without it every item keeps the mesh path,
//   * geometry pages (`--strata-geometry-pages`) plus the descriptor layout its vertex stage reads,
//   * the previous-frame depth pyramid, which Strata occlusion, SSR Hi-Z and `--scene-cull` all share,
//   * and the two flags derived from it (occlusion, repair) that keep `--ssr-hiz` from silently changing the
//     Strata path.
//
// The pyramid is one object with three consumers on purpose: a second pyramid would be a second set of
// slot buffers for the same depth, and the passes that read it only agree because there is exactly one.

#include "PbrOptions.h"

#include "whale/rhi/Device.h"
#include "strata/StrataClusterTable.h"
#include "strata/StrataCuller.h"
#include "strata/StrataHzbPass.h"

#include <filesystem>
#include <memory>
#include <vector>

namespace whale::pbr_sample {

struct StrataSetup {
    // One upload per distinct cluster table: cullers are per item, but a scene repeats its meshes.
    renderer::strata::StrataClusterTable cluster_tables;

    std::vector<u8> spirv;
    std::vector<u8> geometry_args_spirv;
    std::unique_ptr<rhi::DescriptorSetLayout> geometry_layout;

    // Strata is on (the module loaded) / geometry pages are usable (module + layout).
    bool enabled = false;
    bool geometry_enabled = false;

    renderer::strata::StrataHzbPass hzb_pass;
    // The pyramid exists / Strata may occlude with it / the repair pass may run.
    bool hzb_enabled = false;
    bool hzb_occlusion = false;
    bool repair_enabled = false;
    // Whether anyone asked for the pyramid, including the two consumers that are not Strata.
    bool wants_depth_pyramid = false;

    void build(rhi::Device& device, const std::filesystem::path& shader_dir, const Options& options,
               bool strata_requested, bool bindless_active);
};

} // namespace whale::pbr_sample
