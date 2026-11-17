// test_shadow_pipeline_instanced.cpp - lane E8: the GPU-driven family of the depth-only shadow cache.
//
// The cascade pass draws a whole batch with one indirect call, which only works if the depth pipeline can
// take the model matrix from per-instance attributes instead of the material block. Two things can go
// wrong silently: the instanced request can silently return the *per-item* pipeline (then every instance
// is drawn at the first item's transform), and a cache built without the module can still report success.
// These gates pin both, plus the key separation between the two families.

#include "whale/renderer/Shadow.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <array>
#include <cstddef>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

const rhi::VertexAttribute kAttributes[] = {
    {0, 0u, rhi::VertexFormat::Float3},
    {2, 12u, rhi::VertexFormat::Float2},
};

const rhi::VertexAttribute kInstanceAttributes[] = {
    {6, 0u, rhi::VertexFormat::Float4},
    {7, 16u, rhi::VertexFormat::Float4},
    {8, 32u, rhi::VertexFormat::Float4},
    {9, 48u, rhi::VertexFormat::Float4},
};

// Two test-only depth stages, one per attribute set: `shadow_item.vert` consumes the per-item
// locations and `shadow_instanced.vert` consumes the per-item ones plus the four model columns.
// Each pipeline gets the module that matches its own attributes, so validation has no
// declared-but-unread or read-but-undeclared location to complain about.
std::vector<u8> read_spirv(const char* filename) {
    return whale_gpu_test::read_test_spirv(filename);
}

} // namespace

// A cache created with the instanced module must hand back a *different* pipeline for the instanced
// request than for the per-item request; equal pointers would mean the model matrix silently comes from
// the material block and every instance of a batch is drawn at one transform.
TEST_CASE(shadow_pipeline_instanced_request_is_its_own_pipeline) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        test::count_gpu_skip();
        return;
    }
    rhi::Device& device = gpu.device();
    const std::vector<u8> vertex = read_spirv("shadow_item.vert.spv");
    const std::vector<u8> instanced_vertex = read_spirv("shadow_instanced.vert.spv");
    REQUIRE(!vertex.empty());

    auto shadow_layout = device.create_descriptor_set_layout({});
    auto material_layout = device.create_descriptor_set_layout({});
    REQUIRE(shadow_layout != nullptr);
    REQUIRE(material_layout != nullptr);

    ShadowPipelineDesc desc;
    desc.vertex_spirv = vertex;
    desc.instanced_vertex_spirv = instanced_vertex;
    desc.attributes = kAttributes;
    desc.instance_attributes = kInstanceAttributes;
    desc.instance_stride = static_cast<u32>(sizeof(Mat4));
    desc.shadow_layout = shadow_layout.get();
    desc.material_layout = material_layout.get();
    desc.vertex_stride = 20u;

    ShadowPipelineCache cache;
    REQUIRE(cache.create(device, desc));

    rhi::Pipeline* per_item = cache.get(false, false);
    rhi::Pipeline* instanced = cache.get(false, false, false, false, /*instanced=*/true);
    REQUIRE(per_item != nullptr);
    REQUIRE(instanced != nullptr);
    REQUIRE(per_item != instanced);
    // Same request twice must hit the cache instead of creating a second pipeline.
    REQUIRE(cache.get(false, false, false, false, true) == instanced);
    REQUIRE(cache.get(false, false) == per_item);
    cache.clear();
}

// Requesting the instanced family from a cache that has no instanced module must fail loudly instead of
// quietly returning the per-item pipeline, because the caller then draws a batch at one transform.
TEST_CASE(shadow_pipeline_instanced_request_without_a_module_fails) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        test::count_gpu_skip();
        return;
    }
    rhi::Device& device = gpu.device();
    const std::vector<u8> vertex = read_spirv("shadow_item.vert.spv");
    const std::vector<u8> instanced_vertex = read_spirv("shadow_instanced.vert.spv");
    REQUIRE(!vertex.empty());

    auto shadow_layout = device.create_descriptor_set_layout({});
    auto material_layout = device.create_descriptor_set_layout({});
    REQUIRE(shadow_layout != nullptr);
    REQUIRE(material_layout != nullptr);

    ShadowPipelineDesc desc;
    desc.vertex_spirv = vertex;
    desc.attributes = kAttributes;
    desc.shadow_layout = shadow_layout.get();
    desc.material_layout = material_layout.get();
    desc.vertex_stride = 20u;

    ShadowPipelineCache cache;
    REQUIRE(cache.create(device, desc));
    REQUIRE(cache.get(false, false) != nullptr);
    REQUIRE(cache.get(false, false, false, false, /*instanced=*/true) == nullptr);
    cache.clear();
}

// Side and masking still key the instanced family, so a two-sided batch cannot reuse the single-sided
// depth state (that would cull its back faces and open holes in the shadow).
TEST_CASE(shadow_pipeline_instanced_family_still_keys_on_raster_state) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        test::count_gpu_skip();
        return;
    }
    rhi::Device& device = gpu.device();
    const std::vector<u8> vertex = read_spirv("shadow_item.vert.spv");
    const std::vector<u8> instanced_vertex = read_spirv("shadow_instanced.vert.spv");
    REQUIRE(!vertex.empty());

    auto shadow_layout = device.create_descriptor_set_layout({});
    auto material_layout = device.create_descriptor_set_layout({});
    REQUIRE(shadow_layout != nullptr);
    REQUIRE(material_layout != nullptr);

    ShadowPipelineDesc desc;
    desc.vertex_spirv = vertex;
    desc.instanced_vertex_spirv = instanced_vertex;
    desc.attributes = kAttributes;
    desc.instance_attributes = kInstanceAttributes;
    desc.instance_stride = static_cast<u32>(sizeof(Mat4));
    desc.shadow_layout = shadow_layout.get();
    desc.material_layout = material_layout.get();
    desc.vertex_stride = 20u;

    ShadowPipelineCache cache;
    REQUIRE(cache.create(device, desc));
    rhi::Pipeline* single = cache.get(false, false, false, false, true);
    rhi::Pipeline* doubled = cache.get(false, true, false, false, true);
    REQUIRE(single != nullptr);
    REQUIRE(doubled != nullptr);
    REQUIRE(single != doubled);
    cache.clear();
}
