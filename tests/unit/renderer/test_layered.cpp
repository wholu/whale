#include "whale/renderer/GBuffer.h"
#include "whale/renderer/LayeredMaterial.h"
#include "whale/renderer/PbrMath.h"
#include "whale/material/ClosureModel.h"
#include "whale/rhi/Device.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace whale;

namespace pbr = whale::renderer::pbr;

namespace {

renderer::LayeredSlab make_slab(const Vec3& color, f32 coverage, renderer::SlabBlendMode blend) {
    renderer::LayeredSlab slab;
    slab.base_color = color;
    slab.coverage = coverage;
    slab.blend = blend;
    slab.roughness = 0.4f;
    slab.metallic = 0.0f;
    return slab;
}

renderer::LayeredMaterial make_three_layer_material() {
    renderer::LayeredMaterial material;
    material.slab_count = 3;
    material.slabs[0] = make_slab({0.80f, 0.20f, 0.10f}, 1.0f, renderer::SlabBlendMode::LinearBlend);
    material.slabs[1] = make_slab({0.10f, 0.70f, 0.20f}, 0.5f, renderer::SlabBlendMode::LinearBlend);
    material.slabs[2] = make_slab({0.10f, 0.20f, 0.80f}, 0.25f, renderer::SlabBlendMode::LinearBlend);
    return material;
}

struct CoatProbe {
    f32 f0 = 0.04f;
    f32 attenuation = 0.0f;
    f32 lobe = 0.0f;
};

// Exact mirror of the GPU probe and the deferred slab coat wiring: the composed coat F0 feeds
// both the view attenuation and the coat specular lobe.
CoatProbe slab_coat_probe(const renderer::LayeredComposite& composite, const Vec3& view,
                          const Vec3& light) {
    pbr::BsdfParams params;
    params.normal = composite.normal;
    params.lobes.coat_normal = composite.coat_normal;
    params.lobes.coat_normal_blend = composite.coat_normal_blend;
    const Vec3 coat_normal = pbr::blended_coat_normal(params);
    const f32 coat_no_v = std::fmax(dot(coat_normal, view), 1.0e-4f);
    const f32 coat_no_l = pbr::saturate(dot(coat_normal, light));
    const f32 f0 = pbr::saturate(composite.clearcoat_f0);

    CoatProbe probe;
    probe.f0 = composite.clearcoat_f0;
    probe.attenuation = pbr::fresnel_schlick(f0, coat_no_v) * pbr::saturate(composite.clearcoat);
    probe.lobe = pbr::clearcoat_lobe(coat_normal, view, light, composite.clearcoat_roughness,
                                     coat_no_l, f0, composite.clearcoat)
                     .x;
    return probe;
}

std::vector<renderer::LayeredMaterial> parity_materials() {
    std::vector<renderer::LayeredMaterial> materials;

    materials.push_back(make_three_layer_material());

    renderer::LayeredMaterial film;
    film.slab_count = 2;
    film.slabs[0] = make_slab({0.55f, 0.42f, 0.30f}, 1.0f, renderer::SlabBlendMode::LinearBlend);
    film.slabs[1] = make_slab({1.0f, 1.0f, 1.0f}, 1.0f, renderer::SlabBlendMode::ThinFilm);
    film.slabs[1].thin_film_nm = 420.0f;
    film.slabs[1].thin_film_ior = 1.45f;
    film.slabs[1].roughness = 0.08f;
    materials.push_back(film);

    renderer::LayeredMaterial add;
    add.slab_count = 3;
    add.slabs[0] = make_slab({0.30f, 0.35f, 0.40f}, 1.0f, renderer::SlabBlendMode::LinearBlend);
    add.slabs[1] = make_slab({0.80f, 0.70f, 0.20f}, 0.6f, renderer::SlabBlendMode::Add);
    add.slabs[1].emissive = {0.05f, 0.03f, 0.01f};
    add.slabs[2] = make_slab({0.20f, 0.60f, 0.80f}, 0.4f, renderer::SlabBlendMode::LinearBlend);
    add.slabs[2].fuzz = 0.75f;
    add.slabs[2].fuzz_color = {0.9f, 0.8f, 0.7f};
    add.slabs[2].fuzz_roughness = 0.7f;
    materials.push_back(add);

    renderer::LayeredMaterial mask;
    mask.slab_count = 4;
    mask.coverage_mask = true;
    mask.slabs[0] = make_slab({0.25f, 0.25f, 0.25f}, 1.0f, renderer::SlabBlendMode::LinearBlend);
    mask.slabs[1] = make_slab({0.90f, 0.50f, 0.10f}, 0.8f, renderer::SlabBlendMode::LinearBlend);
    mask.slabs[2] = make_slab({0.20f, 0.90f, 0.40f}, 0.55f, renderer::SlabBlendMode::Add);
    mask.slabs[3] = make_slab({1.0f, 1.0f, 1.0f}, 0.9f, renderer::SlabBlendMode::ThinFilm);
    mask.slabs[3].thin_film_nm = 650.0f;
    mask.slabs[3].thin_film_ior = 1.6f;
    materials.push_back(mask);

    renderer::LayeredMaterial single;
    single.slab_count = 1;
    single.slabs[0] = make_slab({0.12f, 0.35f, 0.62f}, 1.0f, renderer::SlabBlendMode::LinearBlend);
    single.slabs[0].metallic = 1.0f;
    single.slabs[0].roughness = 0.22f;
    materials.push_back(single);

    renderer::LayeredMaterial lobes;
    lobes.slab_count = 2;
    lobes.slabs[0] = make_slab({0.55f, 0.42f, 0.30f}, 1.0f, renderer::SlabBlendMode::LinearBlend);
    lobes.slabs[0].anisotropy = -0.6f;
    lobes.slabs[0].transmission = 0.35f;
    lobes.slabs[0].ior = 1.42f;
    lobes.slabs[1] = make_slab({0.90f, 0.85f, 0.70f}, 0.7f, renderer::SlabBlendMode::LinearBlend);
    lobes.slabs[1].clearcoat = 0.8f;
    lobes.slabs[1].clearcoat_roughness = 0.18f;
    lobes.slabs[1].coat_normal_blend = 0.4f;
    lobes.slabs[1].fuzz = 0.65f;
    lobes.slabs[1].fuzz_color = {0.95f, 0.80f, 0.60f};
    lobes.slabs[1].fuzz_roughness = 0.4f;
    lobes.slabs[1].anisotropy = 0.5f;
    materials.push_back(lobes);

    // Slab coat-IOR cases. 0 is the explicit "not authored" sentinel; 1.5 is the conventional
    // coat IOR (0.04); 1.8 is non-default; -1 is invalid and must also fall back to 0.04.
    for (f32 coat_ior : {0.0f, 1.5f, 1.8f, -1.0f}) {
        renderer::LayeredMaterial coat;
        coat.slab_count = 1;
        coat.slabs[0] = make_slab({0.62f, 0.48f, 0.34f}, 1.0f,
                                  renderer::SlabBlendMode::LinearBlend);
        coat.slabs[0].clearcoat = 1.0f;
        coat.slabs[0].clearcoat_roughness = 0.20f;
        coat.slabs[0].coat_ior = coat_ior;
        materials.push_back(coat);
    }

    return materials;
}

std::vector<material::ClosureMaterial> closure_parity_materials() {
    std::vector<material::ClosureMaterial> materials;

    material::ClosureMaterial opaque;
    opaque.closure_count = 1;
    opaque.closures[0].type = material::ClosureType::Diffuse;
    opaque.closures[0].weight = 1.0f;
    opaque.closures[0].base_color = {0.55f, 0.42f, 0.30f};
    materials.push_back(opaque);

    material::ClosureMaterial metal_coat;
    metal_coat.closure_count = 4;
    metal_coat.closures[0].type = material::ClosureType::Diffuse;
    metal_coat.closures[0].weight = 0.20f;
    metal_coat.closures[0].base_color = {0.20f, 0.18f, 0.15f};
    metal_coat.closures[1].type = material::ClosureType::Specular;
    metal_coat.closures[1].weight = 0.55f;
    metal_coat.closures[1].base_color = {0.95f, 0.72f, 0.30f};
    metal_coat.closures[1].metallic = 1.0f;
    metal_coat.closures[1].roughness = 0.22f;
    metal_coat.closures[2].type = material::ClosureType::Clearcoat;
    metal_coat.closures[2].weight = 0.20f;
    metal_coat.closures[2].ior = 1.5f;
    metal_coat.closures[2].roughness = 0.08f;
    metal_coat.closures[3].type = material::ClosureType::Custom;
    metal_coat.closures[3].weight = 0.05f;
    metal_coat.closures[3].f0 = {0.35f, 0.20f, 0.08f};
    metal_coat.closures[3].roughness = 0.4f;
    materials.push_back(metal_coat);

    material::ClosureMaterial thin;
    thin.closure_count = 3;
    thin.closures[0].type = material::ClosureType::Transmission;
    thin.closures[0].weight = 0.60f;
    thin.closures[0].base_color = {0.45f, 0.78f, 0.90f};
    thin.closures[0].ior = 1.45f;
    thin.closures[0].thickness = 0.15f;
    thin.closures[1].type = material::ClosureType::Specular;
    thin.closures[1].weight = 0.35f;
    thin.closures[1].base_color = {0.90f, 0.92f, 0.95f};
    thin.closures[1].metallic = 0.0f;
    thin.closures[1].ior = 1.45f;
    thin.closures[1].roughness = 0.05f;
    thin.closures[2].type = material::ClosureType::Clearcoat;
    thin.closures[2].weight = 0.05f;
    thin.closures[2].ior = 1.5f;
    materials.push_back(thin);

    material::ClosureMaterial masked;
    masked.closure_count = 4;
    masked.coverage_mask = true;
    for (u32 index = 0; index < 4; ++index) {
        masked.closures[index].type = static_cast<material::ClosureType>(index % 3u);
        masked.closures[index].weight = 0.9f;
        masked.closures[index].layer_mask = 0.85f;
        masked.closures[index].base_color = {0.2f + 0.2f * static_cast<f32>(index), 0.5f, 0.8f};
        masked.closures[index].roughness = 0.2f + 0.2f * static_cast<f32>(index);
        masked.closures[index].ior = 1.3f + 0.1f * static_cast<f32>(index);
    }
    materials.push_back(masked);

    return materials;
}

} // namespace

TEST_CASE(layered_pack_layout_round_trip) {
    using namespace renderer;
    CHECK(sizeof(LayeredSlabGpu) == 128);
    CHECK(sizeof(LayeredMaterialGpu) == 528);
    CHECK(offsetof(LayeredMaterialGpu, slabs) == 16);
    CHECK(offsetof(LayeredMaterialGpu, slabs) + sizeof(LayeredSlabGpu) == 144);
    CHECK(offsetof(LayeredMaterialGpu, slabs) + 3 * sizeof(LayeredSlabGpu) == 400);

    LayeredMaterial material;
    material.slab_count = 4;
    material.coverage_mask = true;
    for (u32 index = 0; index < 4; ++index) {
        LayeredSlab& slab = material.slabs[index];
        slab.base_color = {0.1f + 0.2f * static_cast<f32>(index),
                           0.3f + 0.1f * static_cast<f32>(index),
                           0.7f - 0.15f * static_cast<f32>(index)};
        slab.normal = normalize(Vec3{0.0f, 1.0f, 0.2f * static_cast<f32>(index)});
        slab.roughness = 0.1f + 0.2f * static_cast<f32>(index);
        slab.metallic = 0.25f * static_cast<f32>(index) / 3.0f;
        slab.emissive = {0.01f * static_cast<f32>(index), 0.02f, 0.03f};
        slab.thickness = 0.5f * static_cast<f32>(index);
        slab.ior = 1.4f;
        slab.coverage = 1.0f - 0.2f * static_cast<f32>(index);
        slab.fuzz = 0.1f * static_cast<f32>(index);
        slab.fuzz_color = {0.5f, 0.6f, 0.7f};
        slab.fuzz_roughness = 0.6f;
        slab.thin_film_nm = 100.0f * static_cast<f32>(index);
        slab.thin_film_ior = 1.5f;
        slab.clearcoat = 0.25f * static_cast<f32>(index);
        slab.clearcoat_roughness = 0.1f + 0.1f * static_cast<f32>(index);
        slab.coat_normal_blend = 0.2f * static_cast<f32>(index);
        slab.anisotropy = -0.5f + 0.25f * static_cast<f32>(index);
        slab.transmission = 0.15f * static_cast<f32>(index);
        slab.blend = static_cast<SlabBlendMode>(index % 3);
    }

    const LayeredMaterialGpu packed = pack_layered_material(7, material);
    CHECK(packed.header.x == 4.0f);
    CHECK(packed.header.y == 7.0f);
    CHECK(packed.header.z == 1.0f);

    const LayeredMaterial unpacked = unpack_layered_material(packed);
    CHECK(unpacked.slab_count == 4);
    CHECK(unpacked.coverage_mask);
    for (u32 index = 0; index < 4; ++index) {
        const LayeredSlab& a = material.slabs[index];
        const LayeredSlab& b = unpacked.slabs[index];
        CHECK_NEAR(b.base_color.x, a.base_color.x, 1.0e-6);
        CHECK_NEAR(b.base_color.y, a.base_color.y, 1.0e-6);
        CHECK_NEAR(b.base_color.z, a.base_color.z, 1.0e-6);
        CHECK_NEAR(b.normal.y, a.normal.y, 1.0e-6);
        CHECK_NEAR(b.roughness, a.roughness, 1.0e-6);
        CHECK_NEAR(b.metallic, a.metallic, 1.0e-6);
        CHECK_NEAR(b.emissive.x, a.emissive.x, 1.0e-6);
        CHECK_NEAR(b.thickness, a.thickness, 1.0e-6);
        CHECK_NEAR(b.ior, a.ior, 1.0e-6);
        CHECK_NEAR(b.coverage, a.coverage, 1.0e-6);
        CHECK_NEAR(b.fuzz, a.fuzz, 1.0e-6);
        CHECK_NEAR(b.thin_film_nm, a.thin_film_nm, 1.0e-6);
        CHECK_NEAR(b.clearcoat, a.clearcoat, 1.0e-6);
        CHECK_NEAR(b.clearcoat_roughness, a.clearcoat_roughness, 1.0e-6);
        CHECK_NEAR(b.coat_normal_blend, a.coat_normal_blend, 1.0e-6);
        CHECK_NEAR(b.anisotropy, a.anisotropy, 1.0e-6);
        CHECK_NEAR(b.transmission, a.transmission, 1.0e-6);
        CHECK(b.blend == a.blend);
    }

    // Id 0 is reserved for the single-layer path, and ids are clamped at packing time.
    const LayeredMaterialGpu reserved = pack_layered_material(200, material);
    CHECK(reserved.header.y == 127.0f);
}

TEST_CASE(layered_library_ids) {
    using namespace renderer;
    LayeredMaterialLibrary library;
    CHECK(library.count() == 0);
    CHECK(library.records().size() == 1);
    CHECK(library.records()[0].header.x == 0.0f);

    const LayeredMaterial material = make_three_layer_material();
    CHECK(library.add(material) == 1);
    CHECK(library.add(material) == 2);
    CHECK(library.count() == 2);
    CHECK(library.records()[1].header.y == 1.0f);
    CHECK(library.records()[2].header.y == 2.0f);
    CHECK(library.bytes() == 3 * sizeof(LayeredMaterialGpu));

    LayeredMaterial empty;
    empty.slab_count = 0;
    CHECK(library.add(empty) == 0);

    library.clear();
    CHECK(library.count() == 0);
    CHECK(library.records().size() == 1);
}

TEST_CASE(layered_three_layer_blend) {
    using namespace renderer;
    const LayeredMaterial material = make_three_layer_material();
    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = normalize(Vec3{0.6f, 0.8f, 0.0f});
    const LayeredComposite result = evaluate_layered_material(material, n, v);

    // Vertical layering with uncorrelated coverage: the top surface is 0.25, the rest is the
    // mid/base stack (0.75). With cb == 1 after the first blend, coverage stays 1.
    CHECK_NEAR(result.coverage, 1.0f, 1.0e-6);
    CHECK_NEAR(result.top_weight, 0.25f, 1.0e-6);
    CHECK_NEAR(result.under_weight, 0.75f, 1.0e-6);
    CHECK(result.slab_count == 3);

    const Vec3 expected = Vec3{0.10f, 0.20f, 0.80f} * 0.25f +
                          (Vec3{0.10f, 0.70f, 0.20f} * 0.5f +
                           Vec3{0.80f, 0.20f, 0.10f} * 0.5f) *
                              0.75f;
    CHECK_NEAR(result.diffuse.x, expected.x, 1.0e-6);
    CHECK_NEAR(result.diffuse.y, expected.y, 1.0e-6);
    CHECK_NEAR(result.diffuse.z, expected.z, 1.0e-6);

    // Coverage that leaves holes: bottom 0.5, top 0.5 -> coverage 0.75.
    LayeredMaterial holes;
    holes.slab_count = 2;
    holes.slabs[0] = make_slab({0.2f, 0.2f, 0.2f}, 0.5f, SlabBlendMode::LinearBlend);
    holes.slabs[1] = make_slab({0.9f, 0.9f, 0.9f}, 0.5f, SlabBlendMode::LinearBlend);
    const LayeredComposite partial = evaluate_layered_material(holes, n, v);
    CHECK_NEAR(partial.coverage, 0.75f, 1.0e-6);
    CHECK_NEAR(partial.top_weight, 0.5f / 0.75f, 1.0e-6);
    CHECK_NEAR(partial.under_weight, 0.25f / 0.75f, 1.0e-6);
}

TEST_CASE(layered_white_furnace_energy) {
    using namespace renderer;
    std::vector<LayeredMaterial> stacks;
    {
        LayeredMaterial linear;
        linear.slab_count = 4;
        for (u32 index = 0; index < 4; ++index) {
            linear.slabs[index] = make_slab({1.0f, 1.0f, 1.0f}, 0.9f - 0.2f * static_cast<f32>(index),
                                            SlabBlendMode::LinearBlend);
            linear.slabs[index].roughness = 0.3f + 0.15f * static_cast<f32>(index);
        }
        stacks.push_back(linear);
    }
    {
        LayeredMaterial additive;
        additive.slab_count = 4;
        for (u32 index = 0; index < 4; ++index) {
            additive.slabs[index] =
                make_slab({1.0f, 1.0f, 1.0f}, 0.8f, index == 0 ? SlabBlendMode::LinearBlend
                                                               : SlabBlendMode::Add);
        }
        stacks.push_back(additive);
    }
    {
        LayeredMaterial film;
        film.slab_count = 2;
        film.slabs[0] = make_slab({1.0f, 1.0f, 1.0f}, 1.0f, SlabBlendMode::LinearBlend);
        film.slabs[1] = make_slab({1.0f, 1.0f, 1.0f}, 1.0f, SlabBlendMode::ThinFilm);
        film.slabs[1].thin_film_nm = 520.0f;
        film.slabs[1].thin_film_ior = 1.45f;
        stacks.push_back(film);
    }
    {
        LayeredMaterial fuzz;
        fuzz.slab_count = 2;
        fuzz.slabs[0] = make_slab({1.0f, 1.0f, 1.0f}, 1.0f, SlabBlendMode::LinearBlend);
        fuzz.slabs[1] = make_slab({1.0f, 1.0f, 1.0f}, 0.7f, SlabBlendMode::Add);
        fuzz.slabs[1].fuzz = 1.0f;
        fuzz.slabs[1].fuzz_color = {1.0f, 1.0f, 1.0f};
        stacks.push_back(fuzz);
    }

    const Vec3 n{0.0f, 1.0f, 0.0f};
    f32 worst_albedo = 0.0f;
    f32 best_albedo = 1.0f;
    for (const LayeredMaterial& material : stacks) {
        for (f32 cos_theta = 0.05f; cos_theta <= 1.0f; cos_theta += 0.05f) {
            const Vec3 v = normalize(Vec3{std::sqrt(std::max(1.0f - cos_theta * cos_theta, 0.0f)),
                                          cos_theta, 0.0f});
            const LayeredComposite composite = evaluate_layered_material(material, n, v);
            CHECK(composite.diffuse.x <= 1.0f + 1.0e-5f);
            CHECK(composite.f0.x <= 1.0f + 1.0e-5f);
            const f32 albedo = layered_directional_albedo(composite, cos_theta);
            worst_albedo = std::max(worst_albedo, albedo);
            best_albedo = std::min(best_albedo, albedo);
            CHECK(albedo <= 1.0f + 1.0e-4f);
            CHECK(albedo >= 0.0f);
        }
    }
    std::printf("    layered white furnace: directional albedo in [%.6f, %.6f]\n",
                static_cast<double>(best_albedo), static_cast<double>(worst_albedo));
}

TEST_CASE(layered_thin_film_hue_monotonic) {
    using namespace renderer;
    constexpr f32 kFilmIor = 1.45f;
    constexpr f32 kUnderF0 = 0.04f;
    f32 previous_peak = 0.0f;
    u32 strict_increases = 0;
    for (f32 thickness = 140.0f; thickness <= 200.0f; thickness += 2.0f) {
        f32 peak_wavelength = 380.0f;
        f32 peak_value = -1.0f;
        for (u32 wavelength = 380; wavelength <= 780; ++wavelength) {
            const f32 value = thin_film_reflectance_wavelength(thickness, kFilmIor, 1.0f, kUnderF0,
                                                               static_cast<f32>(wavelength));
            if (value > peak_value) {
                peak_value = value;
                peak_wavelength = static_cast<f32>(wavelength);
            }
        }
        // For a fixed interference order the constructive peak moves to longer wavelengths as
        // the film grows.
        CHECK(peak_wavelength >= previous_peak);
        if (peak_wavelength > previous_peak + 1.0f) {
            ++strict_increases;
        }
        previous_peak = peak_wavelength;
    }
    CHECK(strict_increases >= 10);
    // Reflectance is bounded and the zero-thickness limit leaves the lamina untouched.
    for (f32 thickness : {0.0f, 50.0f, 420.0f, 1200.0f}) {
        const Vec3 rgb = thin_film_reflectance_rgb(thickness, kFilmIor, 1.0f,
                                                   Vec3{kUnderF0, kUnderF0, kUnderF0});
        CHECK(rgb.x >= 0.0f && rgb.x <= 1.0f);
        CHECK(rgb.y >= 0.0f && rgb.y <= 1.0f);
        CHECK(rgb.z >= 0.0f && rgb.z <= 1.0f);
    }
}

TEST_CASE(layered_coverage_edge_cases) {
    using namespace renderer;
    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = normalize(Vec3{0.6f, 0.8f, 0.0f});

    const LayeredMaterial material = make_three_layer_material();
    const LayeredComposite full = evaluate_layered_material(material, n, v, 1.0f);
    const LayeredComposite masked = evaluate_layered_material(material, n, v, 0.0f);
    LayeredMaterial single;
    single.slab_count = 1;
    single.slabs[0] = material.slabs[0];
    const LayeredComposite base = evaluate_layered_material(single, n, v);
    CHECK_NEAR(masked.coverage, base.coverage, 1.0e-6);
    CHECK_NEAR(masked.diffuse.x, base.diffuse.x, 1.0e-6);
    CHECK_NEAR(masked.diffuse.y, base.diffuse.y, 1.0e-6);
    CHECK_NEAR(masked.diffuse.z, base.diffuse.z, 1.0e-6);
    CHECK_NEAR(masked.f0.x, base.f0.x, 1.0e-6);
    CHECK_NEAR(masked.roughness, base.roughness, 1.0e-6);
    CHECK(full.top_weight > masked.top_weight);

    LayeredMaterial holes = make_three_layer_material();
    for (LayeredSlab& slab : holes.slabs) {
        slab.coverage = 0.0f;
    }
    const LayeredComposite empty = evaluate_layered_material(holes, n, v);
    CHECK_NEAR(empty.coverage, 0.0f, 1.0e-6);
    CHECK_NEAR(empty.diffuse.x, 0.0f, 1.0e-6);
    CHECK_NEAR(empty.f0.x, 0.0f, 1.0e-6);

    LayeredMaterial none;
    none.slab_count = 0;
    const LayeredComposite zero = evaluate_layered_material(none, n, v);
    CHECK_NEAR(zero.coverage, 0.0f, 1.0e-6);
    CHECK(zero.slab_count == 0);

    // Four slabs are accepted; a fifth count is clamped by the packed record.
    LayeredMaterial four = make_three_layer_material();
    four.slab_count = 4;
    four.slabs[3] = make_slab({0.3f, 0.4f, 0.5f}, 0.5f, SlabBlendMode::Add);
    CHECK(evaluate_layered_material(four, n, v).slab_count == 4);
    four.slab_count = 9;
    CHECK(evaluate_layered_material(four, n, v).slab_count == 4);
}

TEST_CASE(material_layered_slab_coat_ior_f0_parity) {
    using namespace renderer;
    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = normalize(Vec3{0.6f, 0.8f, 0.0f});

    auto coat_material = [](f32 ior) {
        LayeredMaterial material;
        material.slab_count = 1;
        material.slabs[0] = make_slab({0.62f, 0.48f, 0.34f}, 1.0f, SlabBlendMode::LinearBlend);
        material.slabs[0].clearcoat = 1.0f;
        material.slabs[0].clearcoat_roughness = 0.20f;
        material.slabs[0].coat_ior = ior;
        return material;
    };

    // The authored IOR uses the same conversion as pbr::clearcoat_f0() (forward) and
    // material::closure_ior_f0() (closure). Absent/invalid/zero keep the literal 0.04.
    for (f32 ior : {1.0001f, 1.5f, 1.8f, 2.0f, 3.0f}) {
        const f32 expected = pbr::clearcoat_f0(ior);
        CHECK_NEAR(expected, pbr::ior_f0(ior), 1.0e-7f);
        CHECK_NEAR(expected, material::closure_ior_f0(ior), 1.0e-7f);
        const LayeredComposite composite = evaluate_layered_material(coat_material(ior), n, v);
        CHECK_NEAR(composite.clearcoat_f0, expected, 1.0e-7f);
    }
    CHECK_NEAR(pbr::clearcoat_f0(1.5f), 0.04f, 1.0e-7f);
    CHECK(pbr::clearcoat_f0(1.8f) > pbr::clearcoat_f0(1.5f));

    for (f32 sentinel : {0.0f, -1.0f, std::nanf("")}) {
        const LayeredComposite composite = evaluate_layered_material(coat_material(sentinel), n, v);
        CHECK(composite.clearcoat_f0 == 0.04f);
    }
    CHECK(evaluate_layered_material(coat_material(1.5f), n, v).clearcoat_f0 !=
          evaluate_layered_material(coat_material(1.8f), n, v).clearcoat_f0);

    // Authored 1.5 is the conventional coat and matches the absent sentinel within the F0 ULP.
    CHECK_NEAR(evaluate_layered_material(coat_material(1.5f), n, v).clearcoat_f0,
               evaluate_layered_material(coat_material(0.0f), n, v).clearcoat_f0, 1.0e-7f);

    // A second slab blends F0 with the same coverage weights as the other lobe parameters.
    LayeredMaterial stacked = coat_material(1.8f);
    stacked.slab_count = 2;
    stacked.slabs[1] = make_slab({0.30f, 0.40f, 0.50f}, 0.5f, SlabBlendMode::LinearBlend);
    stacked.slabs[1].clearcoat = 1.0f;
    stacked.slabs[1].coat_ior = 1.5f;
    const LayeredComposite blended = evaluate_layered_material(stacked, n, v);
    CHECK_NEAR(blended.clearcoat_f0,
               0.5f * pbr::clearcoat_f0(1.5f) + 0.5f * pbr::clearcoat_f0(1.8f), 1.0e-6f);

    // Pack/unpack keeps the sentinel explicit and the authored value on the reserved.x slot.
    const LayeredMaterialGpu packed = pack_layered_material(7, coat_material(1.8f));
    CHECK(packed.slabs[0].reserved.x == 1.8f);
    CHECK(packed.slabs[0].reserved.y == 0.0f);
    CHECK(packed.slabs[0].reserved.z == 0.0f);
    CHECK(packed.slabs[0].reserved.w == 0.0f);
    CHECK(unpack_layered_material(packed).slabs[0].coat_ior == 1.8f);
    const LayeredMaterialGpu absent = pack_layered_material(7, coat_material(0.0f));
    CHECK(absent.slabs[0].reserved.x == 0.0f);
    CHECK(unpack_layered_material(absent).slabs[0].coat_ior == 0.0f);
    const LayeredMaterialGpu invalid = pack_layered_material(7, coat_material(-1.0f));
    CHECK(invalid.slabs[0].reserved.x == 0.0f);
    CHECK(unpack_layered_material(invalid).slabs[0].coat_ior == 0.0f);

    // The slab lobe/attenuation path consumes the composed F0, not the old literal 0.04.
    const LayeredComposite authored_18 = evaluate_layered_material(coat_material(1.8f), n, v);
    const LayeredComposite authored_default = evaluate_layered_material(coat_material(0.0f), n, v);
    const Vec3 light = normalize(Vec3{-0.3f, 0.85f, 0.45f});
    const CoatProbe probe_18 = slab_coat_probe(authored_18, v, light);
    const CoatProbe probe_default = slab_coat_probe(authored_default, v, light);
    CHECK(std::fabs(probe_18.attenuation - probe_default.attenuation) > 1.0e-6f);
    CHECK(std::fabs(probe_18.lobe - probe_default.lobe) > 1.0e-6f);
}

TEST_CASE(material_layered_slab_coat_ior_layout) {
    using namespace renderer;
    // The new channel reuses reserved.x of the eighth vec4. The 128-byte slab stride and the
    // 528-byte record are unchanged, so every later slab offset stays put.
    CHECK(sizeof(LayeredSlabGpu) == 128);
    CHECK(sizeof(LayeredMaterialGpu) == 528);
    CHECK(offsetof(LayeredMaterialGpu, slabs) == 16);
    CHECK(offsetof(LayeredSlabGpu, reserved) == 112);
    CHECK(offsetof(LayeredSlabGpu, reserved) + sizeof(Vec4) == sizeof(LayeredSlabGpu));
    CHECK(offsetof(LayeredMaterialGpu, slabs) + sizeof(LayeredSlabGpu) == 144);
    CHECK(offsetof(LayeredMaterialGpu, slabs) + 2 * sizeof(LayeredSlabGpu) == 272);
    CHECK(offsetof(LayeredMaterialGpu, slabs) + 3 * sizeof(LayeredSlabGpu) == 400);

    LayeredMaterial material;
    material.slab_count = 1;
    material.slabs[0].coat_ior = 1.8f;
    const LayeredMaterialGpu packed = pack_layered_material(3, material);
    std::array<u8, sizeof(LayeredMaterialGpu)> bytes{};
    std::memcpy(bytes.data(), &packed, sizeof(packed));
    const usize coat_offset =
        offsetof(LayeredMaterialGpu, slabs) + offsetof(LayeredSlabGpu, reserved);
    f32 packed_ior = 0.0f;
    std::memcpy(&packed_ior, bytes.data() + coat_offset, sizeof(f32));
    CHECK(packed_ior == 1.8f);
    // The adjacent channels stay zero: the coat IOR has no padding overlap.
    f32 packed_y = 0.0f;
    std::memcpy(&packed_y, bytes.data() + coat_offset + sizeof(f32), sizeof(f32));
    CHECK(packed_y == 0.0f);
}

TEST_CASE(layered_gbuffer_flags_packing) {
    using namespace renderer;
    // With no layered material the byte is the R1 value, bit for bit.
    CHECK(pack_gbuffer_material_flags(false, 0) == 0u);
    CHECK(pack_gbuffer_material_flags(true, 0) == 1u);
    CHECK(pack_gbuffer_material_flags(true, 0) == static_cast<u32>(GBufferMaterialFlag::NoShadow));

    for (u32 id = 0; id <= kMaxLayeredMaterialId; ++id) {
        const u32 packed = pack_gbuffer_material_flags(false, id);
        CHECK(gbuffer_layered_material_id(packed) == id);
        CHECK((packed & 1u) == 0u);
    }
    const u32 both = pack_gbuffer_material_flags(true, 37);
    CHECK((both & 1u) == 1u);
    CHECK(gbuffer_layered_material_id(both) == 37u);
    CHECK(pack_gbuffer_material_flags(false, 300) == pack_gbuffer_material_flags(false, 127));
}

TEST_CASE(layered_gpu_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("layered_gpu_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP layered_gpu_matches_cpu: no compute support\n");
        return;
    }

    const std::vector<rhi::DescriptorBinding> bindings = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);

    renderer::LayeredMaterialLibrary library;
    const std::vector<renderer::LayeredMaterial> materials = parity_materials();
    for (const renderer::LayeredMaterial& material : materials) {
        REQUIRE(library.add(material) != 0);
    }
    const u32 case_count = library.count() * 2u;
    const usize output_bytes = static_cast<usize>(case_count) * 7u * sizeof(Vec4);

    auto input = device.create_buffer(library.data(), library.bytes(), rhi::BufferUsage::Storage);
    auto output = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Staging);
    REQUIRE(input != nullptr);
    REQUIRE(output != nullptr);
    REQUIRE(staging != nullptr);

    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_buffer(0, *input, library.bytes());
    descriptors->write_storage_buffer(1, *output, output_bytes);

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("layered_eval.comp.spv");
    REQUIRE(!spirv.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "s1-layered-eval";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 material_count = library.count();
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.push_compute_constants(&material_count, sizeof(material_count));
        commands.dispatch((case_count + 63u) / 64u);
        commands.buffer_barrier(*output, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*output, *staging, output_bytes);
    }));

    std::vector<Vec4> results(case_count * 7u);
    REQUIRE(staging->read(results.data(), results.size() * sizeof(Vec4)));

    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = normalize(Vec3{0.6f, 0.8f, 0.0f});
    const Vec3 light = normalize(Vec3{-0.3f, 0.85f, 0.45f});
    f32 max_error = 0.0f;
    for (u32 case_index = 0; case_index < case_count; ++case_index) {
        const u32 variant = case_index % 2u;
        const u32 id = case_index / 2u + 1u;
        const f32 mask = variant == 0u ? 1.0f : 0.35f;
        const renderer::LayeredComposite cpu =
            renderer::evaluate_layered_material(library.records()[id], n, v, mask);
        const usize base = static_cast<usize>(case_index) * 7u;
        const Vec4& diffuse = results[base + 0u];
        const Vec4& specular = results[base + 1u];
        const Vec4& emission = results[base + 2u];
        const Vec4& lobes = results[base + 3u];
        const Vec4& sheen = results[base + 4u];
        const Vec4& coat = results[base + 5u];
        const Vec4& coat_probe_gpu = results[base + 6u];
        const CoatProbe expected_coat = slab_coat_probe(cpu, v, light);
        max_error = std::max({max_error, std::fabs(diffuse.x - cpu.diffuse.x),
                              std::fabs(diffuse.y - cpu.diffuse.y),
                              std::fabs(diffuse.z - cpu.diffuse.z),
                              std::fabs(diffuse.w - cpu.coverage),
                              std::fabs(specular.x - cpu.f0.x), std::fabs(specular.y - cpu.f0.y),
                              std::fabs(specular.z - cpu.f0.z),
                              std::fabs(specular.w - cpu.roughness),
                              std::fabs(emission.x - cpu.emissive.x),
                              std::fabs(emission.y - cpu.emissive.y),
                              std::fabs(emission.z - cpu.emissive.z),
                              std::fabs(emission.w - cpu.metallic),
                              std::fabs(lobes.x - cpu.clearcoat),
                              std::fabs(lobes.y - cpu.clearcoat_roughness),
                              std::fabs(lobes.z - cpu.anisotropy),
                              std::fabs(lobes.w - cpu.transmission),
                              std::fabs(sheen.x - cpu.sheen),
                              std::fabs(sheen.y - cpu.sheen_roughness),
                              std::fabs(sheen.z - cpu.sheen_tint.x),
                              std::fabs(sheen.w - cpu.sheen_tint.y),
                              std::fabs(coat.x - cpu.sheen_tint.z),
                              std::fabs(coat.y - cpu.coat_normal.x),
                              std::fabs(coat.z - cpu.coat_normal.y),
                              std::fabs(coat.w - cpu.coat_normal.z),
                              std::fabs(coat_probe_gpu.x - expected_coat.f0),
                              std::fabs(coat_probe_gpu.y - expected_coat.attenuation),
                              std::fabs(coat_probe_gpu.z - expected_coat.lobe)});
    }
    std::printf("    layered GPU/CPU max error: %.3e\n", static_cast<double>(max_error));
    CHECK(max_error <= 2.0e-4f);
}

TEST_CASE(layered_closure_pack_round_trip) {
    using namespace renderer;
    material::ClosureMaterial material;
    material.closure_count = 4;
    material.coverage_mask = true;
    for (u32 index = 0; index < 4; ++index) {
        material::MaterialClosure& closure = material.closures[index];
        closure.type = static_cast<material::ClosureType>(index % 5u);
        closure.weight = 0.1f + 0.2f * static_cast<f32>(index);
        closure.base_color = {0.1f + 0.2f * static_cast<f32>(index), 0.4f, 0.8f};
        closure.metallic = 0.25f * static_cast<f32>(index);
        closure.roughness = 0.1f + 0.15f * static_cast<f32>(index);
        closure.ior = 1.2f + 0.2f * static_cast<f32>(index);
        closure.f0 = {0.05f * static_cast<f32>(index), 0.2f, 0.3f};
        closure.normal = normalize(Vec3{0.0f, 1.0f, -0.1f * static_cast<f32>(index)});
        closure.thickness = 0.1f * static_cast<f32>(index);
        closure.layer_mask = 1.0f - 0.1f * static_cast<f32>(index);
        closure.emissive = {0.01f * static_cast<f32>(index), 0.0f, 0.0f};
    }

    const LayeredMaterialGpu packed = pack_closure_material(9, material);
    CHECK(packed.header.x == 4.0f);
    CHECK(packed.header.y == 9.0f);
    CHECK(packed.header.z == 1.0f);
    CHECK(packed.header.w == kLayeredFormClosures);
    CHECK(layered_record_is_closure(packed));

    const material::ClosureMaterial unpacked = unpack_closure_material(packed);
    CHECK(unpacked.closure_count == 4);
    CHECK(unpacked.coverage_mask);
    for (u32 index = 0; index < 4; ++index) {
        const material::MaterialClosure& a = material.closures[index];
        const material::MaterialClosure& b = unpacked.closures[index];
        CHECK(b.type == a.type);
        CHECK_NEAR(b.weight, a.weight, 1.0e-6);
        CHECK_NEAR(b.base_color.x, a.base_color.x, 1.0e-6);
        CHECK_NEAR(b.metallic, a.metallic, 1.0e-6);
        CHECK_NEAR(b.roughness, a.roughness, 1.0e-6);
        CHECK_NEAR(b.ior, a.ior, 1.0e-6);
        CHECK_NEAR(b.f0.x, a.f0.x, 1.0e-6);
        CHECK_NEAR(b.normal.z, a.normal.z, 1.0e-6);
        CHECK_NEAR(b.thickness, a.thickness, 1.0e-6);
        CHECK_NEAR(b.layer_mask, a.layer_mask, 1.0e-6);
    }

    // A legacy layered record keeps the slab form and the same record size.
    LayeredMaterial legacy;
    legacy.slab_count = 1;
    const LayeredMaterialGpu slab_record = pack_layered_material(4, legacy);
    CHECK(slab_record.header.w == kLayeredFormSlabs);
    CHECK(!layered_record_is_closure(slab_record));
    CHECK(sizeof(LayeredMaterialGpu) == 528);
}

TEST_CASE(layered_closure_gpu_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("layered_closure_gpu_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP layered_closure_gpu_matches_cpu: no compute support\n");
        return;
    }

    const std::vector<rhi::DescriptorBinding> bindings = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);

    renderer::LayeredMaterialLibrary library;
    const std::vector<material::ClosureMaterial> materials = closure_parity_materials();
    for (const material::ClosureMaterial& material : materials) {
        REQUIRE(library.add(material) != 0);
    }
    const u32 case_count = library.count() * 2u;
    const usize output_bytes = static_cast<usize>(case_count) * 6u * sizeof(Vec4);

    auto input = device.create_buffer(library.data(), library.bytes(), rhi::BufferUsage::Storage);
    auto output = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Staging);
    REQUIRE(input != nullptr);
    REQUIRE(output != nullptr);
    REQUIRE(staging != nullptr);

    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_buffer(0, *input, library.bytes());
    descriptors->write_storage_buffer(1, *output, output_bytes);

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("closure_eval.comp.spv");
    REQUIRE(!spirv.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "lamina-closure-eval";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 material_count = library.count();
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.push_compute_constants(&material_count, sizeof(material_count));
        commands.dispatch((case_count + 63u) / 64u);
        commands.buffer_barrier(*output, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*output, *staging, output_bytes);
    }));

    std::vector<Vec4> results(case_count * 6u);
    REQUIRE(staging->read(results.data(), results.size() * sizeof(Vec4)));

    const Vec3 n{0.0f, 1.0f, 0.0f};
    const Vec3 v = normalize(Vec3{0.6f, 0.8f, 0.0f});
    f32 max_error = 0.0f;
    for (u32 case_index = 0; case_index < case_count; ++case_index) {
        const u32 variant = case_index % 2u;
        const u32 id = case_index / 2u + 1u;
        const f32 mask = variant == 0u ? 1.0f : 0.35f;
        const material::ClosureComposite cpu =
            renderer::evaluate_closure_composite(library.records()[id], n, v, mask);
        const usize base = static_cast<usize>(case_index) * 6u;
        const Vec4& diffuse = results[base + 0u];
        const Vec4& specular = results[base + 1u];
        const Vec4& emission = results[base + 2u];
        const Vec4& lobes = results[base + 3u];
        const Vec4& weights = results[base + 4u];
        const Vec4& normal = results[base + 5u];
        max_error = std::max({max_error, std::fabs(diffuse.x - cpu.diffuse.x),
                              std::fabs(diffuse.y - cpu.diffuse.y),
                              std::fabs(diffuse.z - cpu.diffuse.z),
                              std::fabs(diffuse.w - cpu.coverage),
                              std::fabs(specular.x - cpu.f0.x),
                              std::fabs(specular.y - cpu.f0.y),
                              std::fabs(specular.z - cpu.f0.z),
                              std::fabs(specular.w - cpu.roughness),
                              std::fabs(emission.x - cpu.emissive.x),
                              std::fabs(emission.y - cpu.emissive.y),
                              std::fabs(emission.z - cpu.emissive.z),
                              std::fabs(emission.w - cpu.metallic),
                              std::fabs(lobes.x - cpu.transmission),
                              std::fabs(lobes.y - cpu.clearcoat),
                              std::fabs(lobes.z - cpu.weight_sum),
                              std::fabs(lobes.w - cpu.coat_attenuation),
                              std::fabs(weights.x - cpu.closures[0].weight),
                              std::fabs(weights.y - cpu.closures[1].weight),
                              std::fabs(weights.z - cpu.closures[2].weight),
                              std::fabs(weights.w - cpu.closures[3].weight),
                              std::fabs(normal.x - cpu.normal.x),
                              std::fabs(normal.y - cpu.normal.y),
                              std::fabs(normal.z - cpu.normal.z),
                              std::fabs(normal.w - static_cast<f32>(cpu.closure_count))});
    }
    std::printf("    layered closure GPU/CPU max error: %.3e\n",
                static_cast<double>(max_error));
    CHECK(max_error <= 2.0e-4f);
}

TEST_CASE(layered_material_non_finite_ior_and_anisotropy_stay_finite) {
    // clamp01() and clamp_roughness() both refuse a non-finite input, but the two std::clamp
    // calls for anisotropy and ior did not: std::clamp only compares, and every comparison with
    // NaN is false, so a NaN slipped through into the composite and into the packed GPU slab.
    const auto finite_composite = [](const renderer::LayeredMaterial& material) {
        const renderer::LayeredComposite composite = renderer::evaluate_layered_material(
            material, Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
        return std::isfinite(composite.diffuse.x) && std::isfinite(composite.f0.x) &&
               std::isfinite(composite.roughness) && std::isfinite(composite.anisotropy) &&
               std::isfinite(composite.transmission_ior) && std::isfinite(composite.transmission);
    };

    renderer::LayeredMaterial material = make_three_layer_material();
    CHECK(finite_composite(material));

    material.slabs[0].ior = std::nanf("");
    material.slabs[1].anisotropy = std::nanf("");
    CHECK(finite_composite(material));

    material.slabs[2].ior = std::nanf("");
    material.slabs[2].anisotropy = std::nanf("");
    CHECK(finite_composite(material));
}
