#pragma once

// The sample's shared scene types and helpers: the std140 uniform layouts shared with
// shaders/glsl, the asset path resolution, the bottom-up capture conversion, the SSR ghost
// measurement, the Halton sequence and the per-draw payload.
//
// Split out of samples/pbr/main.cpp by the module-layout split lane: the declarations
// here and the definitions in PbrSceneTypes.cpp are byte-identical to the lines they
// came from (proved by build/verify_pbr_scene_types.py against HEAD). Nothing about the
// behaviour changed.

#include "strata/StrataCuller.h"
#include "whale/animation/FootPlacement.h"
#include "whale/golden/Image.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/GpuSkinCache.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/VirtualTexture.h"
#include "whale/rhi/Resources.h"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>

namespace whale::pbr_sample {

// Maximum RHI frames in flight. Per-frame arrays are sized for this; the active prefix is
// device.frames_in_flight(), set from --frames-in-flight (2 or 3, default 2).
constexpr whale::u32 kMaxFramesInFlight = 3;
constexpr whale::u32 kGridSize = 7;
constexpr whale::f32 kGridSpacing = 1.15f;
// Neutral same-scene content (`--scene neutral`). The transforms and material values are
// mirrored by tools/same-scene/export_scene.py; keep both definitions in sync.
constexpr whale::u32 kNeutralSphereCount = 6;
constexpr whale::f32 kNeutralSphereSpacing = 1.25f;
constexpr whale::f32 kNeutralSphereY = 0.55f;
// The neutral floor reaches past the 2000 m far plane so the below-horizon sky gap is under a
// pixel. 700 UV tiles over 4200 m keeps the checker cell at 3 m, matching the sample's 60 m /
// 10 tile floor.
constexpr whale::f32 kNeutralFloorHalfExtent = 2100.0f;
constexpr whale::f32 kNeutralFloorUvTiles = 700.0f;
constexpr whale::f32 kNeutralCameraFar = 2000.0f;
constexpr whale::f32 kColorChartPatchSize = 0.56f;
constexpr whale::f32 kColorChartSpacing = 0.63f;
constexpr whale::f32 kColorChartCameraZ = 4.30f;

// std140 layouts shared with shaders/glsl/pbr.vert and pbr.frag.
struct CameraUniforms {
    alignas(16) whale::Mat4 view;
    alignas(16) whale::Mat4 projection;
    alignas(16) whale::Mat4 view_projection;
    alignas(16) whale::Mat4 prev_view_projection;
    alignas(16) whale::Mat4 view_projection_unjittered;
    alignas(16) whale::Vec4 position_exposure; // xyz + exposure
};
static_assert(sizeof(CameraUniforms) == 336, "Camera UBO must match std140 layout");

struct GpuLight {
    alignas(16) whale::Vec4 position_range;
    alignas(16) whale::Vec4 color_intensity;
    alignas(16) whale::Vec4 direction_type;
    alignas(16) whale::Vec4 spot_params;
};
static_assert(sizeof(GpuLight) == 64);

struct LightUniforms {
    alignas(16) whale::Vec4 direction;
    alignas(16) whale::Vec4 color;
    alignas(16) whale::Vec4 ambient;
    alignas(16) whale::Vec4 counts;
    GpuLight lights[8];
};
static_assert(sizeof(LightUniforms) == 576, "Light UBO must match std140 layout");

// Per-instance payload of the Lux demo orbs. std430 in lux_orb.vert.
struct OrbInstance {
    alignas(16) whale::Vec4 position_radius;
    alignas(16) whale::Vec4 color_intensity;
};
static_assert(sizeof(OrbInstance) == 32);

struct ViewParams {
    alignas(16) whale::Mat4 inv_view_projection;
    alignas(16) whale::Vec4 debug_flags; // x = debug view, y = IBL, z = direct
    alignas(16) whale::Vec4 sky_params;  // x = intensity, yzw = sun direction
    alignas(16) whale::Vec4 sun_color;   // rgb
};
static_assert(sizeof(ViewParams) == 112, "View UBO must match std140 layout");

struct AssetPaths {
    std::filesystem::path directory;
    std::filesystem::path gltf;
    std::filesystem::path shaders;
};

// --- SSR production readback -----------------------------------------------------------------
//
// `--ssr-readback <dir>` dumps the final rendered frame's SSR inputs and outputs without changing
// the rendered image. The unit test replays the CPU oracles on these bytes, so the readback is a
// measurement of the production courtyard GBuffer rather than a synthetic fixture. Every texture
// is copied on its own staging buffer; the mode is deterministic only when the caller also passes
// --headless --deterministic and a fixed frame count.
struct GhostMeasurement {
    bool valid = false;
    whale::u32 object_pixels = 0;
    whale::u32 ghost_pixels = 0;
    whale::u32 trail_pixels = 0; // longest horizontal run of bleed, in pixels
    whale::f32 ratio = 0.0f;     // ghost / object area
};

struct DrawItem {
    whale::renderer::Mesh* mesh = nullptr;
    whale::u32 submesh = 0;
    whale::renderer::Material* material = nullptr;
    bool double_sided = false;
    bool alpha_mask = false;
    bool cast_shadow = true;
    bool receive_shadow = true;
    whale::AABB bounds{};
    bool skinned = false;
    // Diffuse albedo used by the Glint probe ray tracer (materials do not expose their uniforms).
    whale::Vec3 albedo{0.55f, 0.55f, 0.55f};
    // Emitted radiance of this item, zero for a non-emitter. Lux turns a non-zero entry into a
    // cluster light proxy (engine/renderer/lux/LuxEmissiveProxies.h) so emissive geometry lights
    // its surroundings instead of only showing its own glow.
    whale::Vec3 emissive{};
    whale::Mat4 model = whale::Mat4::identity();
    whale::renderer::strata::StrataCuller* strata = nullptr;
    // Set by SceneCullSetup::build() (`--scene-cull`): this item is drawn by an indirect batch and the
    // per-item loop must skip it. Default false keeps every existing path byte-identical.
    bool scene_batched = false;
    // Non-null selects the virtual-textured fragment library and binds its
    // descriptor set at set 4.
    whale::renderer::VirtualTexture* vtex = nullptr;
    // Non-null selects the SKIN_CACHE vertex module: the draw reads the animated
    // position/normal/tangent arrays from this cache instance instead of
    // evaluating the material palette. The instance index is the frame slot.
    whale::renderer::GpuSkinCache* skin_cache = nullptr;
    // Draw this alpha-masked item through the deferred GBuffer's alpha-test permutation instead of
    // the forward overlay. The Strata visibility A/B fixture uses it so both paths run the same
    // deferred lighting pass; every other masked item keeps the forward path.
    bool alpha_mask_deferred = false;
    // v2 opt-in: blended (translucent) item. It keeps the page path only when a
    // blend-enabled page permutation is compiled; transparent items draw after
    // opaque ones and are ordered back-to-front by the sample.
    bool transparent = false;
};

// The helpers above, defined in PbrSceneTypes.cpp.

const char* foot_phase_name(whale::anim::FootPlantPhase phase);
AssetPaths resolve_paths(const char* executable);
whale::golden::Image capture_to_image(std::span<const whale::u8> pixels, whale::u32 width, whale::u32 height,
                                      bool bgra);
bool is_bgra_format(whale::rhi::TextureFormat format);
GhostMeasurement measure_ghost(const whale::golden::Image& image);
whale::f32 halton(whale::u32 index, whale::u32 base);
std::string read_environment(const char* name);

} // namespace whale::pbr_sample

