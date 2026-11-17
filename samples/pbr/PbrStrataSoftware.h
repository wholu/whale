// `--strata-sw` setup: everything that happens once, before the first frame, to make the software
// visibility raster drawable.
//
// Split out of main() because the setup is a self-contained pipeline: it picks the extent, builds
// the triangle list (from the A/B fixture pages or from the synthetic preview scene), uploads
// materials and palettes, then runs the CPU oracle once so a capture can be compared against it.
// The pass object itself stays with the caller, which owns it for the whole run and resizes it.
#pragma once

#include "PbrOptions.h"
#include "PbrSceneTypes.h"
#include "PbrStrataAb.h"

#include "strata/StrataSwPass.h"
#include "whale/math/Mat4.h"
#include "whale/rhi/Device.h"

#include <vector>

namespace whale::pbr_sample {

// The uploaded geometry lives here rather than inside StrataSwPass so the caller can re-upload it
// with a new view-projection after a resize; the material tables are only needed at setup.
struct StrataSoftwareGeometry {
    std::vector<renderer::strata::StrataSwTriangle> triangles;
    std::vector<renderer::strata::StrataSwMaterial> materials;
    // CPU resolve mirror of `materials`: its texture fields are indices into the fixture texture
    // span instead of descriptor-array slots.
    std::vector<renderer::strata::StrataSwMaterial> cpu_materials;
    // Skinned/WPO fixture palettes, shared by the CPU oracle and the GPU upload.
    std::vector<renderer::strata::StrataSwSkinPalette> palettes;
};

struct StrataSoftwareInputs {
    const Options& options;
    rhi::Device& device;
    const AssetPaths& paths;
    // Owned by the caller: it lives for the whole run and is resized with the scene.
    renderer::strata::StrataSwPass& pass;
    // Scene extent. The visibility GBuffer path must match it pixel for pixel; the preview path
    // keeps the requested `--strata-sw-res`.
    u32 scene_width = 0;
    u32 scene_height = 0;
    // camera.view_projection(scene_aspect()). Baked into the triangle records, so a resize has to
    // rebuild them.
    Mat4 view_projection{};
    // `--strata-sw-gbuffer` after the deferred check, i.e. the caller's strata_sw_gbuffer_enabled.
    bool gbuffer_enabled = false;
    // The A/B fixture; only read when the GBuffer path is taken.
    const StrataSwAbFixture& fixture;
    const StrataSwAbTextureSet& fixture_textures;
};

struct StrataSoftwareResult {
    bool ready = false;
    // True when the pass must render the visibility GBuffer instead of the preview image. It is
    // cleared whenever the fixture upload fails, because replacing the mesh GBuffer with an empty
    // visibility image would render only the clear values.
    bool gbuffer_active = false;
};

// Fills `geometry` and returns the state the frame loop needs. Never throws and never fails hard:
// every failure logs and leaves the sample on the mesh raster path.
[[nodiscard]] StrataSoftwareResult setup_strata_software(const StrataSoftwareInputs& inputs,
                                                         StrataSoftwareGeometry& geometry);

} // namespace whale::pbr_sample
