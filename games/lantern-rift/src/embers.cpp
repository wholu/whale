#include "embers.h"

#include "whale/core/Log.h"

#include <fstream>
#include <random>
#include <vector>

namespace lantern_rift {

using namespace whale;

namespace {

struct EmberVertex {
    Vec3 anchor;
    f32 corner_x;
    f32 corner_y;
};

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const usize size = static_cast<usize>(file.tellg());
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(size);
    file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

} // namespace

bool Embers::create(rhi::Device& device, const Level& level, const std::filesystem::path& shader_dir) {
    // Embers are born where there is heat: around the lanterns, plus a thin drift along the rift floor. The seed
    // comes from the level so the same rift always shows the same sparks.
    std::mt19937 rng(level.seed ^ 0x9e3779b9u);
    std::uniform_real_distribution<f32> spread(-1.0f, 1.0f);

    static const f32 corners[6][2] = {
        {-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f},
    };

    std::vector<EmberVertex> vertices;
    const u32 per_lantern = 26u;
    for (const Lantern& lantern : level.lanterns) {
        for (u32 index = 0; index < per_lantern; ++index) {
            const Vec3 anchor{lantern.position.x + spread(rng) * 0.9f,
                              lantern.position.y - 0.2f + std::abs(spread(rng)) * 0.6f,
                              lantern.position.z + spread(rng) * 0.9f};
            for (const auto& corner : corners) {
                vertices.push_back({anchor, corner[0], corner[1]});
            }
        }
    }
    // A few in the open, so the air of the rift itself reads as dusty and warm.
    for (u32 index = 0; index < 60u; ++index) {
        const Vec3 anchor{spread(rng) * 6.0f, 0.1f + std::abs(spread(rng)) * 0.4f,
                          level.spawn.z - std::abs(spread(rng)) * 30.0f};
        for (const auto& corner : corners) {
            vertices.push_back({anchor, corner[0], corner[1]});
        }
    }
    ember_count_ = static_cast<u32>(vertices.size() / 6u);
    vertex_count_ = static_cast<u32>(vertices.size());

    vertex_buffer_ = device.create_buffer(vertices.data(),
                                          static_cast<u32>(vertices.size() * sizeof(EmberVertex)),
                                          rhi::BufferUsage::Vertex);
    if (!vertex_buffer_) {
        WHALE_LOG_ERROR("embers", "failed to create the ember vertex buffer");
        return false;
    }

    const std::vector<u8> vertex_code = read_binary_file(shader_dir / "ember.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_dir / "ember.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("embers", "ember shaders missing in {}", shader_dir.string());
        return false;
    }

    static const rhi::VertexAttribute attributes[] = {
        {0, 0u, rhi::VertexFormat::Float3},
        {1, 12u, rhi::VertexFormat::Float2},
    };
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.attributes = attributes;
    desc.vertex_stride = sizeof(EmberVertex);
    desc.depth_test = true;      // an ember behind a wall must not show through it
    desc.depth_write = false;    // an ember is light: it must not occlude the next ember
    desc.cull_back_faces = false;
    desc.additive_blend = true;
    desc.push_constant_size = sizeof(EmberPush);
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("embers", "failed to create the ember pipeline");
        return false;
    }
    WHALE_LOG_INFO("embers", "{} embers, {} vertices, static buffer", ember_count_, vertex_count_);
    return true;
}

void Embers::draw(rhi::CommandList& commands, const EmberPush& push) {
    commands.bind_pipeline(*pipeline_);
    commands.bind_vertex_buffer(*vertex_buffer_);
    commands.push_constants(&push, sizeof(push));
    commands.draw(vertex_count_);
}

} // namespace lantern_rift
