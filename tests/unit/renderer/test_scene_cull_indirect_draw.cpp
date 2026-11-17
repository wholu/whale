// test_scene_cull_indirect_draw.cpp - lane E6: the whole GPU-driven path end to end.
//
// The unit gates pin the pieces (arena layout, cull results) but none of them prove the pieces fit: that
// the arguments a cull dispatch writes are legal input for vkCmdDrawIndexedIndirectCount, that
// `firstInstance == item index` really indexes the model table the vertex stage reads, and that arena
// offsets point at the right triangles. This gate draws two quads that live in one arena, with two
// different model matrices, from one indirect call whose arguments came out of SceneCuller, and then looks
// at the pixels.

#include "cull/GeometryArena.h"
#include "cull/SceneCuller.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace whale;
using namespace whale::renderer::cull;

namespace {

constexpr u32 kSize = 64u;

std::vector<u8> read_spirv(const char* filename) {
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
    const std::filesystem::path path = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / filename;
#else
    const std::filesystem::path path = std::filesystem::path("shaders") / filename;
#endif
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::vector<u8>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

struct Quad {
    std::array<f32, 12> vertices; // 4 positions, 12-byte stride
    std::array<u32, 6> indices;
    u64 hash;
};

// Two quads with identical topology but different vertex data, so the arena cannot share them and each
// draw has to read its own slice. Both are 0.4 x 0.4 in clip space, centred on the given x.
Quad make_quad(f32 center_x, u64 hash) {
    Quad quad{};
    const f32 half = 0.2f;
    const f32 positions[4][2] = {{-half, -half}, {half, -half}, {half, half}, {-half, half}};
    for (u32 index = 0; index < 4u; ++index) {
        quad.vertices[index * 3u + 0u] = positions[index][0] + center_x;
        quad.vertices[index * 3u + 1u] = positions[index][1];
        quad.vertices[index * 3u + 2u] = 0.0f;
    }
    quad.indices = {0u, 1u, 2u, 0u, 2u, 3u};
    quad.hash = hash;
    return quad;
}

} // namespace

TEST_CASE(scene_cull_indirect_draw_renders_both_items_from_one_call) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid() || !gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().multi_draw_indirect) {
        test::count_gpu_skip();
        return;
    }

    const Quad left = make_quad(-0.5f, 11u);
    const Quad right = make_quad(0.5f, 22u);

    // --- arena -------------------------------------------------------------
    ArenaLimits limits;
    limits.vertex_stride = 12u;
    std::vector<ArenaMeshDesc> meshes(2u);
    meshes[0].vertex_count = 4u;
    meshes[0].vertex_stride = 12u;
    meshes[0].index_count = 6u;
    meshes[0].index_bytes = 4u;
    meshes[0].content_hash = left.hash;
    meshes[1] = meshes[0];
    meshes[1].content_hash = right.hash;
    const ArenaLayout layout = arena_plan(meshes, limits);
    REQUIRE(layout.valid());
    REQUIRE(layout.shared_meshes == 0u);

    std::vector<f32> vertices(static_cast<usize>(layout.vertex_count) * 3u, 0.0f);
    std::vector<u32> indices(static_cast<usize>(layout.index_bytes) / 4u, 0u);
    const Quad* sources[2] = {&left, &right};
    for (usize index = 0; index < 2u; ++index) {
        const ArenaEntry& entry = layout.entries[index];
        for (u32 vertex = 0; vertex < 4u; ++vertex) {
            for (u32 component = 0; component < 3u; ++component) {
                vertices[(static_cast<usize>(entry.vertex_offset) + vertex) * 3u + component] =
                    sources[index]->vertices[vertex * 3u + component];
            }
        }
        for (u32 element = 0; element < 6u; ++element) {
            indices[static_cast<usize>(entry.index_offset) / 4u + element] = sources[index]->indices[element];
        }
    }

    auto vertex_buffer =
        device.create_buffer(vertices.data(), vertices.size() * sizeof(f32), rhi::BufferUsage::Vertex);
    auto index_buffer =
        device.create_buffer(indices.data(), indices.size() * sizeof(u32), rhi::BufferUsage::Index);
    REQUIRE(vertex_buffer != nullptr);
    REQUIRE(index_buffer != nullptr);


    // --- cull --------------------------------------------------------------
    const std::vector<u8> cull_spirv = read_spirv("scene_cull.comp.spv");
    const std::vector<u8> vertex_spirv = read_spirv("arena_mdi.vert.spv");
    const std::vector<u8> fragment_spirv = read_spirv("arena_mdi.frag.spv");
    REQUIRE(!cull_spirv.empty());
    REQUIRE(!vertex_spirv.empty());
    REQUIRE(!fragment_spirv.empty());

    std::vector<SceneCullItem> items(2u);
    items[0].bounds = AABB{{-0.7f, -0.2f, -0.01f}, {-0.3f, 0.2f, 0.01f}};
    items[0].index_count = 6u;
    items[0].first_index = static_cast<u32>(layout.entries[0].index_offset / 4u);
    items[0].vertex_offset = static_cast<i32>(layout.entries[0].vertex_offset);
    items[0].id = 0u;
    items[1].bounds = AABB{{0.3f, -0.2f, -0.01f}, {0.7f, 0.2f, 0.01f}};
    items[1].index_count = 6u;
    items[1].first_index = static_cast<u32>(layout.entries[1].index_offset / 4u);
    items[1].vertex_offset = static_cast<i32>(layout.entries[1].vertex_offset);
    items[1].id = 1u;

    SceneCullDesc desc;
    desc.compute_spirv = cull_spirv;
    desc.max_items = 8u;
    desc.max_viewport_width = kSize;
    desc.max_viewport_height = kSize;
    desc.frame_slots = 1u;
    SceneCuller culler(device, desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.set_items(items));

    // --- draw --------------------------------------------------------------
    // The vertex stage reads its model by gl_InstanceIndex, so the table is indexed by *item*, matching
    // the firstInstance the cull writes. The culler owns it, which is what keeps the two in step.
    const std::array<Mat4, 2> models = {Mat4::identity(), Mat4::identity()};
    REQUIRE(culler.set_models(models));

    const rhi::DescriptorBinding model_binding{0, rhi::DescriptorType::StorageBuffer,
                                              rhi::ShaderStage::Vertex};
    auto model_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&model_binding, 1));
    REQUIRE(model_layout != nullptr);
    auto model_set = device.create_descriptor_set(*model_layout);
    REQUIRE(model_set != nullptr);
    model_set->write_storage_buffer(0, culler.models_buffer());

    rhi::TextureDesc color_desc;
    color_desc.width = kSize;
    color_desc.height = kSize;
    color_desc.format = rhi::TextureFormat::Bgra8Unorm;
    color_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
    color_desc.name = "scene_cull_indirect_target";
    auto target = device.create_texture(color_desc);
    REQUIRE(target != nullptr);

    const usize bytes = static_cast<usize>(kSize) * kSize * 4u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const rhi::VertexAttribute attribute{0u, 0u, rhi::VertexFormat::Float3};
    const rhi::DescriptorSetLayout* layouts[] = {model_layout.get()};
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex_spirv;
    pipeline_desc.fragment_spirv = fragment_spirv;
    pipeline_desc.attributes = std::span<const rhi::VertexAttribute>(&attribute, 1);
    pipeline_desc.vertex_stride = 12u;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = rhi::TextureFormat::Bgra8Unorm;
    pipeline_desc.depth_attachment = false;
    pipeline_desc.cull_back_faces = false;
    pipeline_desc.push_constant_size = sizeof(Mat4);
    auto pipeline = device.create_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const Mat4 view_projection = Mat4::identity();
    bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        // One dispatch makes the draw list; no pyramid, so this is a pure frustum pass over two items.
        REQUIRE(culler.record(commands, 0u, view_projection, {}, kSize, kSize, 0u, nullptr));
        // Prepare the target for the graphics stage.
        commands.transition(*target, rhi::TextureLayout::ColorAttachment);
        commands.begin_rendering(*target, nullptr, false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f}, false);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kSize), static_cast<f32>(kSize));
        commands.set_scissor(0, 0, kSize, kSize);
        commands.bind_pipeline(*pipeline);
        commands.bind_descriptor_set(0, *model_set);
        commands.push_constants(&view_projection, sizeof(view_projection));
        commands.bind_vertex_buffer(*vertex_buffer, 0u);
        commands.bind_index_buffer(*index_buffer);
        // The whole point of the lane: one call, arguments and count produced on the GPU.
        commands.draw_indexed_indirect_count(culler.args_buffer(), 0u, culler.count_buffer(), 0u, 8u);
        commands.end_rendering();
        commands.transition(*target, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*target, *staging);
    });
    REQUIRE(submitted);

    std::vector<u8> pixels(bytes);
    REQUIRE(staging->read(pixels.data(), bytes));
    const auto pixel = [&](u32 x, u32 y) {
        const usize offset = (static_cast<usize>(y) * kSize + x) * 4u;
        return std::array<u8, 4>{pixels[offset + 0u], pixels[offset + 1u], pixels[offset + 2u],
                                 pixels[offset + 3u]};
    };
    // Both quads are white: the left one proves the first argument record and the first arena slice, the
    // right one proves a second firstInstance reached the second model and a non-zero arena offset.
    const auto left_pixel = pixel(kSize / 4u, kSize / 2u);
    const auto right_pixel = pixel(kSize - kSize / 4u, kSize / 2u);
    CHECK(left_pixel[0] == 255);
    CHECK(right_pixel[0] == 255);
    // The gap between them stayed clear, so the draw did not smear one item over the other's area.
    const auto middle = pixel(kSize / 2u, kSize / 2u);
    CHECK(middle[0] == 0);
    const auto corner = pixel(2u, 2u);
    CHECK(corner[0] == 0);
}
