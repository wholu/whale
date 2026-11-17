#pragma once

// The R12 Glint probe GI volume decode: the DDGI grid description, the world
// far-field and the quality bit flags, all resolved from the options, plus the
// degenerate-bounds check that disables Glint.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged.

#include "PbrOptions.h"
#include "PbrSceneTypes.h"
#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/GlintReflections.h"
#include "whale/renderer/GlintSurfaces.h"
#include "whale/rhi/Device.h"

#include <span>
#include <vector>

namespace whale::pbr_sample {

// Returns whether Glint stays enabled; the volume is filled in when it does.
// The caller keeps the reference alias so the frame loop sees the same object.
bool setup_glint_volume(const Options& options, bool& glint_enabled, whale::renderer::GlintVolume& volume);

// Everything Glint owns for the run: the DDGI probe pass, the box proxies both the probe tracer
// and the surface capture read, and the card-based L2 surface cache with its reflection pass.
struct GlintScene {
    renderer::GlintPass pass;
    renderer::GlintVolume volume;
    renderer::GlintSun sun;
    std::vector<renderer::GlintBox> boxes;
    // Index of the --lava pool in `boxes`; `boxes.size()` when the flag is off.
    usize lava_box_index = 0;
    renderer::GlintSurfaceConfig surface_config;
    renderer::GlintSurfaceCachePass surface_pass;
    renderer::GlintReflectionsPass reflections_pass;
    bool surfaces_enabled = false;

    // Releases the passes in dependency order: reflections read the surface cache, the cache reads
    // the probe atlases.
    void destroy();
};

// The scene the box proxies are built from. The proxies exist so the probe tracer, the surface
// capture and the CPU reference all share one coordinate system.
struct GlintSceneInputs {
    rhi::Device& device;
    const AssetPaths& paths;
    const Options& options;
    std::span<const DrawItem> draw_items;
    const renderer::SunLighting& sun;
};

// Resolves the volume, builds the box proxies and creates the passes. Clears `glint_enabled` when
// the device cannot run the probe pass (the caller then keeps the IBL ambient); returns false only
// for a failure the run cannot continue from.
bool setup_glint(const GlintSceneInputs& inputs, GlintScene& scene, bool& glint_enabled);

// The --lava pulse: a deterministic, frame-index-driven emissive cycle. No wall-clock input, so a
// deterministic run reproduces its hashes exactly. Period 16 frames with peak 3.0 - the default
// 10-frame dump captures the rise, the peak and the early fall.
[[nodiscard]] f32 glint_lava_emissive(u64 frame_number);

} // namespace whale::pbr_sample
