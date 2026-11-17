// test_strata_sw_oit_gpu.cpp - opt-in weighted-blended OIT accumulation + resolve for the Strata
// software visibility GPU path.
//
// (AVBOIT weighted blended mode),

// strata_sw_composite_weighted_blended_cpu() in StrataSwRaster.cpp, and the device math lives in
// shaders/glsl/include/strata_sw_oit.glsl.
//
// HONEST LIMITS: no froxel volume, no exact-front-layer selection and no translucency;
// the subset accumulates every submitted triangle as one flat blended layer (no opaque/transparent
// split, static-only vertex stage). Textured alpha is covered by the textured accumulation
// permutation, which the last case below exercises. See StrataSwPassDesc for the full note.
//
// Shader registration: the modules ship under shaders/glsl and the build compiles them into
//   bin/test_shaders/strata_sw_oit_accum.comp.spv          (untextured permutation)
//   bin/test_shaders/strata_sw_oit_accum_textured.comp.spv (textured permutation)
//   bin/test_shaders/strata_sw_oit_resolve.comp.spv
// Without them every GPU case below skips cleanly. The production copies under bin/shaders are
// produced by samples/CMakeLists.txt from the same sources, one rule per output directory.

#include "strata/StrataSwPass.h"
#include "strata/StrataSwRaster.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "unit/renderer/test_strata_sw_shared.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

namespace {

constexpr u32 kOitWidth = 8u;
constexpr u32 kOitHeight = 8u;

bool oit_modules_available() {
    return !whale_gpu_test::read_effect_spirv("strata_sw_oit_accum.comp.spv").empty() &&
           !whale_gpu_test::read_effect_spirv("strata_sw_oit_resolve.comp.spv").empty();
}

bool oit_textured_module_available() {
    return !whale_gpu_test::read_effect_spirv("strata_sw_oit_accum_textured.comp.spv").empty();
}

// One shared skip gate: no device, no compute/storage-image, or the two OIT SPVs are not built.
bool oit_ready(whale_gpu_test::GpuContext& gpu, const char* name) {
    if (!gpu.valid()) {
        gpu.skip(name);
        return false;
    }
    const auto capabilities = gpu.device().capabilities();
    if (!capabilities.compute || !capabilities.storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP %s: compute/storage image unavailable\n", name);
        return false;
    }
    if (!oit_modules_available()) {
        test::count_gpu_skip();
        std::printf("    SKIP %s: OIT test shaders not compiled\n", name);
        return false;
    }
    return true;
}

StrataSwPassDesc oit_desc(u32 width = kOitWidth, u32 height = kOitHeight) {
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.weighted_blended_oit = true;
    // Every module - base visibility and the two OIT compute modules - ships under
    // shaders/glsl and is compiled into the same directory, so the pass reads one path.
    desc.oit_shader_directory = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
    return desc;
}

// The exact-ordering permutation's descriptor. Independent of the weighted subset: the
// test enables one at a time.
StrataSwPassDesc exact_desc(u32 width = kOitWidth, u32 height = kOitHeight) {
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = 1u;
    desc.oit_exact_order = true;
    desc.oit_exact_shader_directory = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
    return desc;
}

bool exact_modules_available() {
    return !whale_gpu_test::read_effect_spirv("strata_sw_oit_exact_accum.comp.spv").empty() &&
           !whale_gpu_test::read_effect_spirv("strata_sw_oit_exact_resolve.comp.spv").empty();
}

bool exact_ready(whale_gpu_test::GpuContext& gpu, const char* name) {
    if (!gpu.valid()) {
        gpu.skip(name);
        return false;
    }
    const auto capabilities = gpu.device().capabilities();
    if (!capabilities.compute || !capabilities.storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP %s: compute/storage image unavailable\n", name);
        return false;
    }
    if (!exact_modules_available()) {
        test::count_gpu_skip();
        std::printf("    SKIP %s: exact-ordering OIT shaders not compiled\n", name);
        return false;
    }
    return true;
}

StrataSwView oit_view() {
    StrataSwView view;
    view.width = kOitWidth;
    view.height = kOitHeight;
    view.view_projection = Mat4::identity();
    view.backface_cull = true;
    return view;
}

// Two triangles forming a full-screen quad at `depth`, front-facing under an identity view.
std::vector<StrataSwTriangle> full_quad(f32 x0, f32 y0, f32 x1, f32 y1, f32 depth,
                                        u32 material_id = 0u) {
    std::vector<StrataSwTriangle> result;
    result.push_back(
        screen_triangle_px(x0, y0, x1, y0, x0, y1, kOitWidth, kOitHeight, depth, 0u));
    result.push_back(
        screen_triangle_px(x1, y0, x1, y1, x0, y1, kOitWidth, kOitHeight, depth, 0u));
    for (StrataSwTriangle& triangle : result) {
        triangle.material_id = material_id;
    }
    return result;
}

std::vector<StrataSwTriangle> joined(std::vector<StrataSwTriangle> first,
                                     const std::vector<StrataSwTriangle>& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}

bool render_oit(StrataSwPass& pass, rhi::Device& device,
                std::span<const StrataSwTriangle> triangles,
                std::span<const StrataSwMaterial> materials, StrataSwOitTarget& out,
                std::span<const StrataSwTexture> textures = {}) {
    if (!pass.set_materials(materials) || !pass.set_triangles(triangles, Mat4::identity())) {
        return false;
    }
    if (!textures.empty()) {
        std::vector<u32> slots;
        if (!pass.set_textures(textures, &slots)) {
            return false;
        }
    }
    bool recorded = false;
    if (!device.submit_immediate(
            [&](rhi::CommandList& commands) { recorded = pass.record(commands, 0u); }) ||
        !recorded) {
        return false;
    }
    return pass.readback(0u, out);
}

// GPU and CPU fixed-point arithmetic can differ by a couple of u32 units where GLSL pow/log and
// std::pow/std::log round differently; compare decoded RGBA8 bytes with a small tolerance.
bool colors_close(const StrataSwOitTarget& gpu, const StrataSwOitTarget& cpu, u32 tolerance = 4u) {
    if (!gpu.valid() || !cpu.valid() || gpu.width != cpu.width || gpu.height != cpu.height) {
        return false;
    }
    for (usize pixel = 0; pixel < gpu.pixels_rgba8.size(); ++pixel) {
        for (u32 channel = 0; channel < 4u; ++channel) {
            const u32 shift = channel * 8u;
            const u32 a = (gpu.pixels_rgba8[pixel] >> shift) & 0xFFu;
            const u32 b = (cpu.pixels_rgba8[pixel] >> shift) & 0xFFu;
            const u32 delta = a > b ? a - b : b - a;
            if (delta > tolerance) {
                return false;
            }
        }
    }
    return true;
}

u32 channel(const StrataSwOitTarget& target, u32 x, u32 y, u32 index) {
    return (target.at(x, y) >> (index * 8u)) & 0xFFu;
}


// per-material opt-out), so every fixture below declares its blend
// mode. A material that never set `blend_mode` resolves to Opaque and is the
// background the resolve composites over, which is what the split test checks.
StrataSwMaterial layered(u8 r, u8 g, u8 b, f32 alpha, u32 flags = 0u) {
    StrataSwMaterial material;
    material.base_color = {r / 255.0f, g / 255.0f, b / 255.0f, alpha};
    material.blend_mode = static_cast<u32>(StrataSwBlendMode::Translucent);
    material.reserved1 = flags;
    return material;
}

// The oracle's packing rule, so a test can predict a resolve's exact output word.
u32 byte_of(f32 value) {
    return static_cast<u32>(std::floor(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f));
}

// Textured weighted-blended OIT: one translucent layer with an albedo texture and
// an alpha mask, so the accumulation path must fetch a texel, multiply the base
// colour and discard the masked-out fragments - the same rule the source-over path
// and the CPU oracle apply.
TEST_CASE(strata_sw_oit_gpu_textured_alpha_matches_cpu_oracle) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_textured_alpha_matches_cpu_oracle")) {
        return;
    }
    if (!oit_textured_module_available()) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_oit_gpu_textured_alpha_matches_cpu_oracle: "
                    "textured OIT shader not compiled\n");
        return;
    }
    const auto capabilities = gpu.device().capabilities();
    if (!capabilities.descriptor_indexing) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_oit_gpu_textured_alpha_matches_cpu_oracle: no descriptor "
                    "indexing\n");
        return;
    }

    // The textured accumulation permutation needs the sampled material array, which the pass
    // only hosts when the GBuffer permutation and descriptor indexing are both live.
    StrataSwPassDesc desc = oit_desc();
    desc.gbuffer = true;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());

    // A half/half mask across x, so half the pixels keep their fragment and half are
    // discarded: that is the part of the rule an untextured permutation cannot see.
    const std::array<StrataSwTexture, 1> textures = {make_half_alpha_texture(4u)};
    std::vector<u32> texture_slots;
    REQUIRE(pass.set_textures(textures, &texture_slots));
    REQUIRE(texture_slots.size() == 1u);

    // UVs cover the texture across the quad, so the albedo fetch (and therefore the
    // mask) varies across the rasterised pixels: the left half samples texels x=0,1
    // (alpha 0) and the right half samples texels x=2,3 (alpha 255).
    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.35f, 0u);
    for (StrataSwTriangle& triangle : triangles) {
        triangle.uv[0] = {0.0f, 0.0f};
        triangle.uv[1] = {1.0f, 0.0f};
        triangle.uv[2] = {1.0f, 1.0f};
    }

    StrataSwMaterial material;
    material.base_color = {0.60f, 0.35f, 0.20f, 0.80f};
    material.blend_mode = static_cast<u32>(StrataSwBlendMode::Translucent);
    material.flags = kStrataSwMaterialAlphaMask;
    // GPU slots are 1-based (slot 0 is the internal fallback), the CPU oracle's table is
    // 0-based, so the CPU copy indexes the same payload at 0.
    material.albedo_texture = texture_slots[0];
    material.alpha_texture = texture_slots[0];
    material.alpha_cutoff = 0.5f;
    const std::array<StrataSwMaterial, 1> materials = {material};
    StrataSwMaterial cpu_material = material;
    cpu_material.albedo_texture = 0u;
    cpu_material.alpha_texture = 0u;
    const std::array<StrataSwMaterial, 1> cpu_materials = {cpu_material};

    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target, textures));
    REQUIRE(gpu_target.valid());
    const StrataSwOitConfig config;
    const StrataSwOitTarget cpu_target = strata_sw_composite_weighted_blended_cpu(
        triangles, cpu_materials, textures, oit_view(), config);
    REQUIRE(cpu_target.valid());
    CHECK(colors_close(gpu_target, cpu_target));

    // The right half (texel alpha 255) keeps its fragment; the left half (texel alpha
    // 0) is masked out and stays at the clear colour. Both sides must match the
    // oracle byte-for-byte-ish, so the comparison with the CPU oracle is the
    // assertion and these two checks only prove the two halves differ.
    const u32 gpu_right = channel(gpu_target, 7u, 7u, 3u);
    const u32 cpu_right = channel(cpu_target, 7u, 7u, 3u);
    CHECK(gpu_right > 0u);
    CHECK_NEAR(static_cast<f32>(gpu_right), static_cast<f32>(cpu_right), 6.0f);
    const u32 gpu_left = channel(gpu_target, 1u, 1u, 3u);
    const u32 cpu_left = channel(cpu_target, 1u, 1u, 3u);
    CHECK_NEAR(static_cast<f32>(gpu_left), static_cast<f32>(cpu_left), 6.0f);
    CHECK(gpu_right != gpu_left);
    std::printf("    textured OIT: gpu alpha left/right = %u/%u, cpu = %u/%u\n", gpu_left,
                gpu_right, cpu_left, cpu_right);
}

} // namespace

TEST_CASE(strata_sw_oit_gpu_two_quads_match_cpu_oracle_and_near_dominates) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_two_quads_match_cpu_oracle_and_near_dominates")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));
    REQUIRE(pass.valid());
    CHECK(pass.weighted_blended_oit());
    CHECK(pass.oit_bytes() > 0u);

    // Near red quad submitted first, far blue quad second. Submission order is irrelevant for
    // weighted-blended OIT; the near layer must win by (z_far / z_near)^Exponent = (0.6/0.3)^2 = 4.
    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.3f, 0u);
    triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.6f, 1u));
    const std::array<StrataSwMaterial, 2> materials = {
        layered(255u, 0u, 0u, 0.5f), layered(0u, 0u, 255u, 0.5f)};

    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    REQUIRE(gpu_target.valid());
    const StrataSwOitConfig config;
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_weighted_blended_cpu(triangles, materials, {}, oit_view(), config);
    REQUIRE(cpu_target.valid());
    CHECK(colors_close(gpu_target, cpu_target));
    CHECK(gpu_target.stats.accumulated_fragments > 0u);
    CHECK(gpu_target.stats.overflow_saturates == 0u);

    const u32 red = channel(gpu_target, 4u, 4u, 0u);
    const u32 blue = channel(gpu_target, 4u, 4u, 2u);
    REQUIRE(blue != 0u);
    CHECK(std::abs(static_cast<i32>(red) - 4 * static_cast<i32>(blue)) <= 12);
    std::printf("    OIT 8x8: %u fragments, centre rgb=(%u,%u) ratio=%u\n",
                gpu_target.stats.accumulated_fragments, red, blue, red / blue);
}

TEST_CASE(strata_sw_oit_gpu_reverse_submission_is_byte_identical) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_reverse_submission_is_byte_identical")) {
        return;
    }
    const std::array<StrataSwMaterial, 2> materials = {
        layered(255u, 0u, 0u, 0.5f), layered(0u, 0u, 255u, 0.35f)};
    std::vector<StrataSwTriangle> near = full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.25f, 0u);
    std::vector<StrataSwTriangle> far = full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.55f, 1u);

    StrataSwPass a;
    StrataSwPass b;
    REQUIRE(a.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), oit_desc()));
    REQUIRE(b.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), oit_desc()));
    StrataSwOitTarget first;
    StrataSwOitTarget second;
    REQUIRE(render_oit(a, gpu.device(), joined(near, far), materials, first));
    REQUIRE(render_oit(b, gpu.device(), joined(far, near), materials, second));
    REQUIRE(first.valid());
    REQUIRE(second.valid());
    // u32 fixed-point atomics are commutative, so reversing submission order must produce the
    // exact same packed target bytes (not just close colours).
    CHECK(first.pixels_rgba8 == second.pixels_rgba8);
    CHECK(first.stats.accumulated_fragments == second.stats.accumulated_fragments);
    CHECK(first.stats.overflow_saturates == second.stats.overflow_saturates);
}

TEST_CASE(strata_sw_oit_gpu_weight_floor_keeps_lone_low_opacity_layer) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_weight_floor_keeps_lone_low_opacity_layer")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));
    // The default DepthStart 0.05 and Exponent 2 floor a z=0.95 layer to 1/255: its Norm is tiny
    // but strictly positive, so the resolve must divide by it instead of dropping the layer.
    const std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.95f, 0u);
    const std::array<StrataSwMaterial, 1> materials = {
        layered(255u, 0u, 0u, 0.02f)};
    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_weighted_blended_cpu(triangles, materials, {}, oit_view(),
                                                 StrataSwOitConfig{});
    REQUIRE(gpu_target.valid());
    REQUIRE(cpu_target.valid());
    CHECK(colors_close(gpu_target, cpu_target));
    CHECK(channel(gpu_target, 4u, 4u, 0u) > 0u);
    CHECK(channel(gpu_target, 4u, 4u, 1u) == 0u);
    CHECK(gpu_target.stats.accumulated_fragments > 0u);
}

TEST_CASE(strata_sw_oit_gpu_additive_events_weight_one) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_additive_events_weight_one")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));

    StrataSwMaterial attenuating;
    attenuating.base_color = {0.0f, 0.0f, 1.0f, 0.5f};
    attenuating.blend_mode = static_cast<u32>(StrataSwBlendMode::Translucent);
    StrataSwMaterial additive;
    additive.base_color = {0.0f, 1.0f, 0.0f, 0.5f};
    additive.blend_mode = static_cast<u32>(StrataSwBlendMode::Translucent);
    additive.reserved1 = kStrataSwMaterialOitAdditive;
    const std::array<StrataSwMaterial, 2> materials = {attenuating, additive};

    // A far attenuating layer sets T; the additive event ignores depth weight (w = 1) and reveals
    // nothing, so its light survives scaled by (1 - T) / Norm.
    std::vector<StrataSwTriangle> triangles =
        full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.6f, 0u);
    triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.3f, 1u));
    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_weighted_blended_cpu(triangles, materials, {}, oit_view(),
                                                 StrataSwOitConfig{});
    REQUIRE(gpu_target.valid());
    CHECK(colors_close(gpu_target, cpu_target));
    const u32 green = channel(gpu_target, 4u, 4u, 1u);
    const u32 blue = channel(gpu_target, 4u, 4u, 2u);
    CHECK(green > blue);                    // additive light dominates the far blue attenuation
    CHECK(green > 100u);                    // 0.5 / (0.5 + small) * (1 - 0.5) is close to 0.5
    CHECK(channel(gpu_target, 4u, 4u, 0u) == 0u);
}

TEST_CASE(strata_sw_oit_gpu_opt_in_off_matches_existing_visibility_output) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_opt_in_off_matches_existing_visibility_output")) {
        return;
    }
    StrataSwPassDesc desc;
    desc.width = kOitWidth;
    desc.height = kOitHeight;
    desc.frame_slots = 1u;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    CHECK(!pass.weighted_blended_oit());
    CHECK(pass.oit_bytes() == 0u);

    // Two overlapping quads + a depth tie; exactly the shape the existing visibility parity test
    // uses. The default path must still resolve the nearest triangle with the original key bytes.
    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.6f, 1u);
    triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.3f, 2u));
    REQUIRE(pass.set_triangles(triangles, Mat4::identity()));
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = pass.record(commands, 0u); }));
    REQUIRE(recorded);
    StrataSwImage gpu_image;
    REQUIRE(pass.readback(0u, gpu_image));
    const StrataSwImage cpu_image = strata_sw_rasterize_cpu(triangles, oit_view());
    REQUIRE(gpu_image.valid());
    REQUIRE(cpu_image.valid());
    CHECK(gpu_image.keys == cpu_image.keys);
    CHECK(gpu_image.cluster == cpu_image.cluster);
    CHECK(gpu_image.stats.covered == cpu_image.stats.covered);
    // The OIT readback overload is inert when the opt-in is off.
    StrataSwOitTarget absent;
    CHECK(!pass.readback(0u, absent));
    CHECK(!absent.valid());
}

TEST_CASE(strata_sw_oit_gpu_bindless_128_materials_and_oob_parity) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_bindless_128_materials_and_oob_parity")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));

    constexpr u32 kCount = 128u;
    std::vector<StrataSwMaterial> materials(kCount);
    for (u32 index = 0u; index < kCount; ++index) {
        // Constant-factor albedo only; textured alpha is out of scope for this subset.
        materials[index].base_color = {static_cast<f32>(index & 3u) * 0.25f,
                                       static_cast<f32>((index >> 2u) & 3u) * 0.25f,
                                       static_cast<f32>((index >> 4u) & 3u) * 0.25f, 0.25f};
    }
    std::vector<StrataSwTriangle> triangles;
    for (u32 index = 0u; index < kCount; ++index) {
        const f32 depth = 0.10f + 0.006f * static_cast<f32>(index);
        triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, depth, index));
    }
    // Two out-of-range material ids must fall back to the default white opaque-ish layer on both
    // sides rather than indexing outside the 128-record table.
    triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.9f, 200u));

    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    // Two out-of-range material ids must fall back to the default white opaque-ish layer on
    // both sides rather than indexing outside the 128-record table. The counter is derived
    // from the submitted triangles, so it is read after the submit.
    CHECK(pass.oob_material_fallback_count() == 2u);
    const StrataSwOitConfig config;
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_weighted_blended_cpu(triangles, materials, {}, oit_view(), config);
    REQUIRE(gpu_target.valid());
    REQUIRE(cpu_target.valid());
    CHECK(colors_close(gpu_target, cpu_target));
    CHECK(gpu_target.stats.accumulated_fragments == cpu_target.stats.accumulated_fragments);
    CHECK(gpu_target.stats.overflow_saturates == 0u);
}

TEST_CASE(strata_sw_oit_gpu_fixed_point_saturation_is_counted) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_fixed_point_saturation_is_counted")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));

    // Enough near-opaque layers that sum(-log(1-a)) exceeds the u32 fixed-point ceiling. The
    // saturating add counts the overflows and clamps revealage instead of wrapping to darkness.
    constexpr u32 kQuads = 4200u;
    StrataSwMaterial dense;
    dense.base_color = {1.0f, 0.0f, 0.0f, 0.99999994f};
    dense.blend_mode = static_cast<u32>(StrataSwBlendMode::Translucent);
    const std::array<StrataSwMaterial, 1> materials = {dense};
    const std::vector<StrataSwTriangle> one_quad =
        full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.5f, 0u);
    std::vector<StrataSwTriangle> triangles;
    triangles.reserve(static_cast<usize>(kQuads) * one_quad.size());
    for (u32 index = 0u; index < kQuads; ++index) {
        triangles.insert(triangles.end(), one_quad.begin(), one_quad.end());
    }
    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_weighted_blended_cpu(triangles, materials, {}, oit_view(),
                                                 StrataSwOitConfig{});
    REQUIRE(gpu_target.valid());
    // Each full-screen quad covers each pixel once (two disjoint triangles), not twice.
    CHECK(gpu_target.stats.accumulated_fragments == kQuads * kOitWidth * kOitHeight);
    CHECK(gpu_target.stats.overflow_saturates > 0u);
    CHECK(cpu_target.stats.overflow_saturates > 0u);
    // The host counters mirror the resolved target's tail words.
    CHECK(pass.oit_accumulated_fragments() == gpu_target.stats.accumulated_fragments);
    CHECK(pass.oit_overflow_saturates() == gpu_target.stats.overflow_saturates);
    // Saturated revealage means T -> 0, so the weighted average colour is the layer colour.
    CHECK(channel(gpu_target, 4u, 4u, 0u) > 250u);
}

// The exact-ordering permutation: three translucent layers at different depths, submitted in
// an order that is NOT the draw order, must composite back-to-front source-over exactly. The
// weighted permutation approximates this; this one must match the CPU oracle byte for byte.
TEST_CASE(strata_sw_oit_gpu_exact_ordering_matches_cpu_oracle) {
    whale_gpu_test::GpuContext gpu;
    if (!exact_ready(gpu, "strata_sw_oit_gpu_exact_ordering_matches_cpu_oracle")) {
        return;
    }

    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        exact_desc()));
    REQUIRE(pass.valid());
    CHECK(!pass.weighted_blended_oit());
    CHECK(pass.oit_bytes() > 0u);

    // Three full-screen layers at NDC z 0.30 / 0.55 / 0.80, so with an identity view the
    // submission order is near -> far. Both sides must reorder to far -> near before the
    // source-over pass, which is what the assertion below checks.
    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.30f, 0u);
    triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.55f, 1u));
    triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.80f, 2u));

    const std::array<StrataSwMaterial, 3> materials = {
        layered(255u, 0u, 0u, 0.35f),   // nearest: red, 35%
        layered(0u, 255u, 0u, 0.50f),   // middle: green, 50%
        layered(0u, 0u, 255u, 0.65f),   // farthest: blue, 65%
    };

    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    REQUIRE(gpu_target.valid());
    const StrataSwOitConfig config;
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_exact_order_cpu(triangles, materials, {}, oit_view(), config);
    REQUIRE(cpu_target.valid());

    // Exact ordering: every byte, not a tolerance. The layers cover every pixel once each, so
    // the per-pixel list has three entries and the composite is order-exact.
    CHECK(colors_close(gpu_target, cpu_target, 0u));
    CHECK(gpu_target.stats.accumulated_fragments == cpu_target.stats.accumulated_fragments);
    CHECK(gpu_target.stats.accumulated_fragments == 3u * kOitWidth * kOitHeight);
    CHECK(gpu_target.stats.overflow_saturates == 0u);
    CHECK(pass.oit_accumulated_fragments() == gpu_target.stats.accumulated_fragments);
    CHECK(pass.oit_overflow_saturates() == 0u);

    // The near layer is drawn last, so red is the largest channel - and the composite is not the
    // weighted average, which would leave a different balance because alpha varies per layer.
    const u32 red = channel(gpu_target, 4u, 4u, 0u);
    const u32 green = channel(gpu_target, 4u, 4u, 1u);
    const u32 blue = channel(gpu_target, 4u, 4u, 2u);
    CHECK(red >= green);
    CHECK(red >= blue);
    std::printf("    exact ordering: %u fragments, centre rgb=(%u,%u,%u)\n",
                gpu_target.stats.accumulated_fragments, red, green, blue);
}

// The exact-ordering permutation drops a layer past the per-pixel capacity and counts it on
// both sides, exactly as the CPU oracle does.
TEST_CASE(strata_sw_oit_gpu_exact_ordering_counts_dropped_layers) {
    whale_gpu_test::GpuContext gpu;
    if (!exact_ready(gpu, "strata_sw_oit_gpu_exact_ordering_counts_dropped_layers")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        exact_desc()));

    // Twelve full-screen layers: the store holds eight per pixel, so four per pixel are dropped.
    constexpr u32 kLayers = 12u;
    std::vector<StrataSwTriangle> triangles;
    for (u32 index = 0u; index < kLayers; ++index) {
        const f32 depth = 0.2f + 0.05f * static_cast<f32>(index);
        triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, depth, 0u));
    }
    const std::array<StrataSwMaterial, 1> materials = {layered(255u, 255u, 255u, 0.4f)};

    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_exact_order_cpu(triangles, materials, {}, oit_view(),
                                            StrataSwOitConfig{});
    REQUIRE(gpu_target.valid());
    REQUIRE(cpu_target.valid());
    CHECK(gpu_target.stats.accumulated_fragments == cpu_target.stats.accumulated_fragments);
    CHECK(gpu_target.stats.overflow_saturates == cpu_target.stats.overflow_saturates);
    CHECK(gpu_target.stats.overflow_saturates == 4u * kOitWidth * kOitHeight);
    CHECK(pass.oit_overflow_saturates() == gpu_target.stats.overflow_saturates);
    std::printf("    exact ordering dropped: %u fragments, %u dropped\n",
                gpu_target.stats.accumulated_fragments, gpu_target.stats.overflow_saturates);
}

// The AVBOIT "no cost when nothing splats" gate, read

// thing - a splat side counted on the accumulating path, mirrored on the resolve
// path - and neither runs when it fails. Whale's equivalents are the OIT
// accumulation dispatches and the resolve dispatch, both gated on the counted
// triangle list, and the readback produces on the host what the skipped resolve
// would have produced. The CPU oracle is the yardstick: an empty accumulator is
// the resolve's background branch, so the result must be byte-identical.
TEST_CASE(strata_sw_oit_gpu_skips_every_dispatch_when_nothing_splats) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_skips_every_dispatch_when_nothing_splats")) {
        return;
    }

    // A background the skip path must reproduce: a non-zero colour, so the test
    // cannot pass by coincidence with the default cleared target.
    StrataSwPassDesc desc = oit_desc();
    desc.oit_background = {0.25f, 0.5f, 0.75f, 0.0f};

    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());
    const std::vector<StrataSwTriangle> triangles;
    const std::vector<StrataSwMaterial> materials;
    StrataSwOitTarget target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, target));
    REQUIRE(target.valid());

    // The gate, measured: no OIT dispatch was issued at all.
    const u32 empty_dispatches = pass.oit_dispatches();
    CHECK(pass.oit_splat_triangles() == 0u);
    CHECK(empty_dispatches == 0u);
    CHECK(target.stats.accumulated_fragments == 0u);
    CHECK(target.stats.overflow_saturates == 0u);
    // The skipped resolve's output: the background branch of the resolve, packed.
    const u32 want = (byte_of(0.25f) | (byte_of(0.5f) << 8u) | (byte_of(0.75f) << 16u) |
                      (byte_of(0.0f) << 24u));
    CHECK(target.at(0u, 0u) == want);
    CHECK(target.at(3u, 5u) == want);
    // And the CPU oracle for the same empty scene agrees byte-for-byte.
    const StrataSwOitConfig config{0.05f, 2.0f, 1.0f / 255.0f, {0.25f, 0.5f, 0.75f, 0.0f}};
    const StrataSwOitTarget cpu =
        strata_sw_composite_weighted_blended_cpu(triangles, materials, {}, oit_view(), config);
    REQUIRE(cpu.valid());
    CHECK(target.pixels_rgba8 == cpu.pixels_rgba8);

    // The other side of the same rule: submit something and the dispatches run,
    // so the gate is a count and not a mode that switches the pass off.
    const std::vector<StrataSwTriangle> one =
        full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.4f, 0u);
    const std::array<StrataSwMaterial, 1> material = {layered(255u, 0u, 0u, 0.5f)};
    StrataSwOitTarget splatted;
    REQUIRE(render_oit(pass, gpu.device(), one, material, splatted));
    CHECK(pass.oit_splat_triangles() == one.size());
    const u32 splat_dispatches = pass.oit_dispatches();
    CHECK(splat_dispatches >= 2u);
    CHECK(splatted.stats.accumulated_fragments > 0u);
    const u32 centre = channel(splatted, 4u, 4u, 0u);
    CHECK(centre != want);
    std::printf("    OIT gate: empty scene -> %u dispatches, word 0x%08x == oracle; one quad -> "
                "%u dispatches, %u fragments\n",
                empty_dispatches, target.at(0u, 0u), splat_dispatches,
                splatted.stats.accumulated_fragments);

    // The exact-ordering permutation is the second opt-in, and its two dispatches
    // are gated by the same count. Its background render is oracle-checked too,
    // because the resolve that was skipped composites source-over over the
    // background, which with no fragments is the background itself.
    if (exact_modules_available()) {
        StrataSwPass exact;
        StrataSwPassDesc exact_settings = exact_desc();
        exact_settings.oit_background = {0.25f, 0.5f, 0.75f, 0.0f};
        REQUIRE(exact.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                             exact_settings));
        StrataSwOitTarget empty_exact;
        REQUIRE(render_oit(exact, gpu.device(), triangles, materials, empty_exact));
        REQUIRE(empty_exact.valid());
        CHECK(exact.oit_dispatches() == 0u);
        CHECK(empty_exact.stats.accumulated_fragments == 0u);
        CHECK(empty_exact.at(0u, 0u) == want);
        const StrataSwOitTarget exact_cpu = strata_sw_composite_exact_order_cpu(
            triangles, materials, {}, oit_view(),
            StrataSwOitConfig{0.05f, 2.0f, 1.0f / 255.0f, {0.25f, 0.5f, 0.75f, 0.0f}});
        REQUIRE(exact_cpu.valid());
        CHECK(empty_exact.pixels_rgba8 == exact_cpu.pixels_rgba8);
        StrataSwOitTarget one_exact;
        REQUIRE(render_oit(exact, gpu.device(), one, material, one_exact));
        CHECK(exact.oit_dispatches() >= 2u);
        CHECK(one_exact.stats.accumulated_fragments > 0u);
    }
}


// ). The accumulation gathers only a Translucent material;
// an opaque or masked submission is the background the resolve composites over,
// which is how the source-over compositor already treats it. The two sides must
// agree on which triangles contribute: the same scene is fed to the device
// permutation and the CPU oracle, and the opaque layer must be invisible to both
// while the translucent one is visible to both.
TEST_CASE(strata_sw_oit_gpu_opaque_materials_are_the_background_not_a_layer) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_opaque_materials_are_the_background_not_a_layer")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));
    REQUIRE(pass.valid());

    // A non-black background, so "the opaque layer is invisible" cannot be confused
    // with "the target stayed cleared". The pass's own configuration is replaced to
    // match, because the resolve composites over the push-constant background.
    StrataSwOitConfig config;
    config.background = {0.1f, 0.1f, 0.1f, 0.0f};
    pass.set_oit_config(config);

    // The same scene twice: once with the near quad's material Translucent, once
    // with it Opaque. Only the translucent submission may accumulate.
    const std::array<StrataSwMaterial, 2> materials = {layered(255u, 0u, 0u, 0.5f),
                                                      layered(0u, 0u, 255u, 0.5f)};
    std::array<StrataSwMaterial, 2> opaque_near = materials;
    opaque_near[0].blend_mode = static_cast<u32>(StrataSwBlendMode::Opaque);
    std::array<StrataSwMaterial, 2> masked_near = materials;
    masked_near[0].blend_mode = static_cast<u32>(StrataSwBlendMode::Masked);

    const std::vector<StrataSwTriangle> triangles =
        joined(full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.3f, 0u),
               full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.7f, 1u));

    StrataSwOitTarget translucent;
    StrataSwOitTarget opaque;
    StrataSwOitTarget masked;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, translucent));
    REQUIRE(render_oit(pass, gpu.device(), triangles, opaque_near, opaque));
    REQUIRE(render_oit(pass, gpu.device(), triangles, masked_near, masked));

    // The translucent scene accumulates both layers; the opaque and masked variants
    // accumulate only the far blue one, so they carry strictly fewer fragments and
    // exactly the same count as each other (Opaque and Masked are both background).
    const u32 both = translucent.stats.accumulated_fragments;
    const u32 one = opaque.stats.accumulated_fragments;
    CHECK(both > one);
    CHECK(opaque.stats.accumulated_fragments == masked.stats.accumulated_fragments);
    CHECK(one == static_cast<u32>(kOitWidth * kOitHeight));
    // And the CPU oracle agrees on the counts, so the split is the same rule on
    // both paths rather than a device-side shortcut.
    const StrataSwOitTarget cpu_opaque = strata_sw_composite_weighted_blended_cpu(
        triangles, opaque_near, {}, oit_view(), config);
    const StrataSwOitTarget cpu_translucent = strata_sw_composite_weighted_blended_cpu(
        triangles, materials, {}, oit_view(), config);
    REQUIRE(cpu_opaque.valid());
    REQUIRE(cpu_translucent.valid());
    CHECK(opaque.stats.accumulated_fragments == cpu_opaque.stats.accumulated_fragments);
    CHECK(both == cpu_translucent.stats.accumulated_fragments);
    // TEMPORARY DEBUG
    CHECK(colors_close(opaque, cpu_opaque));
    CHECK(colors_close(translucent, cpu_translucent));

    // With the near layer opaque, the far blue layer is the only accumulated
    // contribution: its revealage is unchanged, so the blue channel survives. The
    // near quad's red is now the GATHERED background - the resolve composites the
    // layers over the nearest opaque/masked fragment rather than over a flat colour -
    // so the near quad is still visible through the far layer's transmittance.
    const u32 blue_translucent = channel(translucent, 4u, 4u, 2u);
    const u32 blue_opaque = channel(opaque, 4u, 4u, 2u);
    const u32 red_translucent = channel(translucent, 4u, 4u, 0u);
    const u32 red_opaque = channel(opaque, 4u, 4u, 0u);
    CHECK(blue_opaque > blue_translucent);
    CHECK(red_translucent > 0u);
    // The gathered background is the near quad's own base colour (255, 0, 0), so the
    // red channel is that colour through the far layer's transmittance (~0.5), which
    // is about half of 255 - not the push-constant background (0.1) that the
    // uncovered-pixel fallback would give. This is what separates "the opaque quad is
    // the background" from "the opaque quad vanished":
    const u32 red_expected = byte_of(1.0f) / 2u;
    CHECK(red_opaque >= red_expected - 8u);
    CHECK(red_opaque <= red_expected + 8u);
    CHECK(red_opaque > byte_of(config.background.x) + 40u);

    std::printf("    OIT split: translucent scene %u fragments (red %u, blue %u), opaque or masked "
                "near layer %u fragments (red %u, blue %u), oracle agrees, gathered background "
                "red %u vs push-constant %u\n",
                both, red_translucent, blue_translucent, one, red_opaque, blue_opaque, red_opaque,
                byte_of(config.background.x));
}


// The per-pixel opaque background gather (base-pass
// input). 's OIT resolve composites its translucent
// layers over what the base pass wrote; Whale's equivalent is the nearest
// opaque/masked fragment submitted in the same frame, gathered per pixel by the
// same nearest-wins rule the source-over compositor uses. This test proves the
// four properties that gather has to have:
//   1. the NEAREST opaque fragment wins, not the first submitted and not the last,
//      because every fragment is recorded by a different workgroup;
//   2. the far opaque fragment is still the background where the near one does not
//      reach, so a submission never vanishes from the output;
//   3. a pixel no opaque fragment reaches falls back to the caller's background
//      colour, exactly as the source-over compositor falls back to its clear colour;
//   4. the result is IDENTICAL on every re-record of the same scene, which is what
//      makes a cross-workgroup gather correct at all: the winner is decided by one
//      atomicMin on a key that names the winning triangle, and the resolve reads
//      that triangle's material colour back from the table.
// Both permutations gather the same background and each agrees with its own CPU
// oracle.
TEST_CASE(strata_sw_oit_gpu_background_gather_picks_the_nearest_opaque_fragment) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_background_gather_picks_the_nearest_opaque_fragment")) {
        return;
    }
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));
    REQUIRE(pass.valid());

    // A non-black background, so a pixel whose background came from the fallback can
    // never be confused with one that came from the gather.
    StrataSwOitConfig config;
    config.background = {0.1f, 0.1f, 0.1f, 0.0f};
    pass.set_oit_config(config);

    // Far translucent blue full-screen, a full-screen opaque red quad behind it and a
    // near opaque green quad covering [1,7]x[1,7]. Only the far layer accumulates;
    // both opaque quads are gathered as the background.
    StrataSwMaterial blue = layered(0u, 0u, 255u, 0.5f);
    StrataSwMaterial red = layered(255u, 0u, 0u, 0.5f);
    StrataSwMaterial green = layered(0u, 255u, 0u, 0.5f);
    red.blend_mode = static_cast<u32>(StrataSwBlendMode::Opaque);
    green.blend_mode = static_cast<u32>(StrataSwBlendMode::Opaque);
    const std::array<StrataSwMaterial, 3> materials = {blue, red, green};

    std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.90f, 0u);
    triangles = joined(std::move(triangles), full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.60f, 1u));
    triangles = joined(std::move(triangles), full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.30f, 2u));

    StrataSwOitTarget gpu_target;
    REQUIRE(render_oit(pass, gpu.device(), triangles, materials, gpu_target));
    const StrataSwOitTarget cpu_target =
        strata_sw_composite_weighted_blended_cpu(triangles, materials, {}, oit_view(), config);
    REQUIRE(gpu_target.valid());
    REQUIRE(cpu_target.valid());
    CHECK(colors_close(gpu_target, cpu_target));
    // Only the far translucent submission accumulates: both opaque quads are gathered
    // as the background, so the fragment count is one layer per covered pixel and the
    // CPU oracle agrees on it.
    CHECK(gpu_target.stats.accumulated_fragments == cpu_target.stats.accumulated_fragments);
    CHECK(gpu_target.stats.accumulated_fragments ==
          static_cast<u32>(kOitWidth * kOitHeight));

    // 1. The centre pixel: the NEAR green quad won the gather even though the red quad
    // is full-screen and was submitted after it, so the far blue layer composites over
    // green. Green and blue survive at the layer's transmittance, and red is absent
    // entirely - the red quad lost the gather, it did not blend in.
    const u32 centre_red = channel(gpu_target, 4u, 4u, 0u);
    const u32 centre_green = channel(gpu_target, 4u, 4u, 1u);
    const u32 centre_blue = channel(gpu_target, 4u, 4u, 2u);
    const u32 half = byte_of(0.5f);
    CHECK(centre_green >= half - 8u);
    CHECK(centre_green <= half + 8u);
    CHECK(centre_blue >= half - 8u);
    CHECK(centre_blue <= half + 8u);
    CHECK(centre_red <= 4u);

    // 2. A pixel only the far red quad reaches (x = 1, y = 0 is outside the near quad,
    // which covers [1,7]x[1,7]): the near quad is not the background anywhere it does
    // not cover, so the far opaque quad's colour shows through instead.
    const u32 edge_red = channel(gpu_target, 1u, 0u, 0u);
    const u32 edge_green = channel(gpu_target, 1u, 0u, 1u);
    CHECK(edge_red >= half - 8u);
    CHECK(edge_red <= half + 8u);
    CHECK(edge_green <= 4u);

    // 3. The fallback, isolated: the same scene without either opaque quad. Every
    // pixel's background is then the caller's colour, composited under the far blue
    // layer's transmittance - the clear-colour fallback, byte for byte.
    const std::vector<StrataSwTriangle> only_far = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.90f, 0u);
    const StrataSwOitTarget cpu_only_far =
        strata_sw_composite_weighted_blended_cpu(only_far, materials, {}, oit_view(), config);
    StrataSwOitTarget only_far_target;
    REQUIRE(render_oit(pass, gpu.device(), only_far, materials, only_far_target));
    REQUIRE(cpu_only_far.valid());
    CHECK(colors_close(only_far_target, cpu_only_far));
    // The far layer's transmittance is ~0.5, so the caller's background shows through at
    // half strength: red and green are half the push-constant colour, and neither is a
    // quad's colour - which is what makes this the fallback rather than a gather.
    const u32 fallback_red = byte_of(config.background.x * 0.5f);
    const u32 fallback_green = byte_of(config.background.y * 0.5f);
    CHECK(channel(only_far_target, 4u, 4u, 0u) >= fallback_red - 8u);
    CHECK(channel(only_far_target, 4u, 4u, 0u) <= fallback_red + 8u);
    CHECK(channel(only_far_target, 1u, 0u, 1u) >= fallback_green - 8u);
    CHECK(channel(only_far_target, 1u, 0u, 1u) <= fallback_green + 8u);
    // The far blue layer still covers every pixel, so blue stays the layer's own.
    CHECK(channel(only_far_target, 4u, 4u, 2u) >= byte_of(0.5f) - 8u);

    // 4. Determinism across re-records: the same scene recorded eight times must be
    // byte-identical. The gather is one atomicMin per fragment on a key that names the
    // winning triangle, so the winner never depends on the order the workgroups ran in
    // - which is the property a plain colour store could not provide.
    const StrataSwOitTarget first = gpu_target;
    for (u32 attempt = 0; attempt < 8u; ++attempt) {
        StrataSwOitTarget again;
        REQUIRE(render_oit(pass, gpu.device(), triangles, materials, again));
        CHECK(again.pixels_rgba8 == first.pixels_rgba8);
    }

    // Depth tie: two opaque quads at the SAME depth. The key's low 16 bits are the
    // triangle index, so the SMALLER index wins deterministically - which, because the
    // index follows the submission order, is the earliest submitted at the tied depth,
    // exactly like a LESS depth test. The CPU oracle uses the same rule, so whichever
    // order the pair is submitted in, both sides agree.
    // Order A puts the red quad first (triangle 0), so red wins the tie.
    std::vector<StrataSwTriangle> tie_red_wins_list =
        joined(full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.5f, 1u),
               full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.5f, 2u));
    // Order B puts the green quad first (triangle 0), so green wins its tie instead.
    std::vector<StrataSwTriangle> tie_green_wins_list =
        joined(full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.5f, 2u),
               full_quad(1.0f, 1.0f, 7.0f, 7.0f, 0.5f, 1u));
    tie_red_wins_list = joined(std::move(tie_red_wins_list),
                               full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.9f, 0u));
    tie_green_wins_list = joined(std::move(tie_green_wins_list),
                                 full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.9f, 0u));
    StrataSwOitTarget tie_red_wins;
    StrataSwOitTarget tie_green_wins;
    REQUIRE(render_oit(pass, gpu.device(), tie_red_wins_list, materials, tie_red_wins));
    REQUIRE(render_oit(pass, gpu.device(), tie_green_wins_list, materials, tie_green_wins));
    const StrataSwOitTarget tie_red_cpu = strata_sw_composite_weighted_blended_cpu(
        tie_red_wins_list, materials, {}, oit_view(), config);
    const StrataSwOitTarget tie_green_cpu = strata_sw_composite_weighted_blended_cpu(
        tie_green_wins_list, materials, {}, oit_view(), config);
    CHECK(colors_close(tie_red_wins, tie_red_cpu));
    CHECK(colors_close(tie_green_wins, tie_green_cpu));
    // The winner is the earlier triangle in each order, so the two orders disagree on
    // the colour but never on the rule - and neither ever mixes the two quads' colours,
    // which is what "one key decides winner and tie-break" means.
    const u32 tie_red = channel(tie_red_wins, 4u, 4u, 0u);
    const u32 tie_red_lost = channel(tie_red_wins, 4u, 4u, 1u);
    const u32 tie_green = channel(tie_green_wins, 4u, 4u, 1u);
    const u32 tie_green_lost = channel(tie_green_wins, 4u, 4u, 0u);
    CHECK(tie_red >= half - 8u);
    CHECK(tie_red <= half + 8u);
    CHECK(tie_red_lost <= 4u);
    CHECK(tie_green >= half - 8u);
    CHECK(tie_green <= half + 8u);
    CHECK(tie_green_lost <= 4u);

    // The exact-ordering permutation gathers the same background for the same scene:
    // its composite is source-over of the far layer over the gathered green quad. The
    // comparison uses the weighted path's tolerance rather than byte equality because
    // the exact permutation STORES each layer colour quantised to 8 bits while the CPU
    // oracle composites the float, so a composite can differ by one byte on any scene -
    // the gather itself is the same decision on both sides, which is what this checks.
    if (exact_ready(gpu, "strata_sw_oit_gpu_background_gather_picks_the_nearest_opaque_fragment")) {
        StrataSwPass exact_pass;
        REQUIRE(exact_pass.create(gpu.device(),
                                  test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                                  exact_desc()));
        REQUIRE(exact_pass.valid());
        StrataSwOitTarget exact_target;
        REQUIRE(render_oit(exact_pass, gpu.device(), triangles, materials, exact_target));
        const StrataSwOitTarget exact_cpu =
            strata_sw_composite_exact_order_cpu(triangles, materials, {}, oit_view(), config);
        REQUIRE(exact_target.valid());
        REQUIRE(exact_cpu.valid());
        CHECK(colors_close(exact_target, exact_cpu));
        CHECK(exact_target.stats.accumulated_fragments ==
              exact_cpu.stats.accumulated_fragments);
        CHECK(exact_target.stats.accumulated_fragments ==
              static_cast<u32>(kOitWidth * kOitHeight));
        // The same gathered background as the weighted permutation: the near green quad
        // at the centre, the far red quad at the edge.
        const u32 exact_green = channel(exact_target, 4u, 4u, 1u);
        const u32 exact_red = channel(exact_target, 4u, 4u, 0u);
        const u32 exact_edge_red = channel(exact_target, 1u, 0u, 0u);
        CHECK(exact_green >= half - 8u);
        CHECK(exact_green <= half + 8u);
        CHECK(exact_red <= 4u);
        CHECK(exact_edge_red >= half - 8u);
        CHECK(exact_edge_red <= half + 8u);
        std::printf("    background gather: weighted centre rgb=(%u,%u,%u), edge rgb=(%u,%u,"
                    "%u), exact centre rgb=(%u,%u,%u), edge red %u, tie red %u, oracle "
                    "agrees\n",
                    centre_red, centre_green, centre_blue, edge_red, edge_green,
                    channel(gpu_target, 1u, 0u, 2u), exact_red, exact_green,
                    channel(exact_target, 4u, 4u, 2u), exact_edge_red, tie_red);
        return;
    }
    std::printf("    background gather: weighted centre rgb=(%u,%u,%u), edge rgb=(%u,%u,%u), "
                "tie red %u, oracle agrees\n",
                centre_red, centre_green, centre_blue, edge_red, edge_green,
                channel(gpu_target, 1u, 0u, 2u), tie_red);
}


// Opt-in alpha inversion for the translucency composite
// Composure "Add Invert Alpha to the Translucency pass",
// ). The composite's alpha is replaced with 1 - alpha and its RGB is left
// alone, so a pass whose alpha carries occlusion rather than coverage can be read as
// the other convention without re-rendering. Off by default, which keeps every
// existing output byte-identical.
TEST_CASE(strata_sw_oit_gpu_invert_alpha_flips_only_alpha) {
    whale_gpu_test::GpuContext gpu;
    if (!oit_ready(gpu, "strata_sw_oit_gpu_invert_alpha_flips_only_alpha")) {
        return;
    }
    const std::array<StrataSwMaterial, 1> material = {layered(200u, 100u, 50u, 0.60f)};
    const std::vector<StrataSwTriangle> triangles = full_quad(0.0f, 0.0f, 8.0f, 8.0f, 0.4f, 0u);

    StrataSwOitConfig straight;
    StrataSwOitConfig inverted;
    inverted.invert_alpha = true;

    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                        oit_desc()));
    REQUIRE(pass.valid());

    StrataSwOitTarget plain;
    StrataSwOitTarget flipped;
    pass.set_oit_config(straight);
    REQUIRE(render_oit(pass, gpu.device(), triangles, material, plain));
    pass.set_oit_config(inverted);
    REQUIRE(render_oit(pass, gpu.device(), triangles, material, flipped));
    REQUIRE(plain.valid());
    REQUIRE(flipped.valid());
    CHECK(pass.oit_config().invert_alpha);

    // The CPU oracle agrees on the inverted result, which is the assertion that
    // matters: the option is one rule on both paths.
    const StrataSwOitTarget cpu_plain =
        strata_sw_composite_weighted_blended_cpu(triangles, material, {}, oit_view(), straight);
    const StrataSwOitTarget cpu_flipped =
        strata_sw_composite_weighted_blended_cpu(triangles, material, {}, oit_view(), inverted);
    REQUIRE(cpu_plain.valid());
    REQUIRE(cpu_flipped.valid());
    CHECK(colors_close(plain, cpu_plain));
    CHECK(colors_close(flipped, cpu_flipped));

    // Alpha is inverted per pixel; RGB is untouched; and inverting twice restores.
    usize inverted_pixels = 0u;
    for (usize pixel = 0; pixel < plain.pixels_rgba8.size(); ++pixel) {
        const u32 before = plain.pixels_rgba8[pixel];
        const u32 after = flipped.pixels_rgba8[pixel];
        CHECK((before & 0x00FFFFFFu) == (after & 0x00FFFFFFu));
        const u32 alpha_before = (before >> 24u) & 0xFFu;
        const u32 alpha_after = (after >> 24u) & 0xFFu;
        CHECK(alpha_after == (0xFFu - alpha_before));
        if (alpha_before != alpha_after) {
            ++inverted_pixels;
        }
    }
    CHECK(inverted_pixels > 0u);
    std::printf("    invert alpha: alpha %u -> %u on every pixel, RGB identical, oracle agrees\n",
                (channel(plain, 4u, 4u, 3u)), (channel(flipped, 4u, 4u, 3u)));

    // The exact-ordering permutation honours the same option.
    if (exact_modules_available()) {
        StrataSwPass exact;
        REQUIRE(exact.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR),
                             exact_desc()));
        exact.set_oit_config(inverted);
        StrataSwOitTarget exact_flipped;
        REQUIRE(render_oit(exact, gpu.device(), triangles, material, exact_flipped));
        const StrataSwOitTarget exact_cpu = strata_sw_composite_exact_order_cpu(
            triangles, material, {}, oit_view(), inverted);
        REQUIRE(exact_flipped.valid());
        REQUIRE(exact_cpu.valid());
        CHECK(colors_close(exact_flipped, exact_cpu));
        const u32 alpha = (exact_flipped.at(4u, 4u) >> 24u) & 0xFFu;
        CHECK(alpha == (0xFFu - byte_of(0.6f)) || alpha == (0xFFu - byte_of(0.6f)) + 1u);
    }
}
