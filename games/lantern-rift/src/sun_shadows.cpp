#include "sun_shadows.h"

#include "whale/core/Log.h"

#include <fstream>
#include <vector>

namespace lantern_rift {

using namespace whale;

namespace {

// The map covers the whole rift: 68 m long, 14 m wide, 12 m tall. A single static map at this size is what makes a
// one-shot bake possible; a cascade system would be the answer if the level were larger.
constexpr f32 kExtentX = 34.0f;
constexpr f32 kExtentZ = 12.0f;
constexpr f32 kHeight = 14.0f;
constexpr u32 kResolution = 2048u;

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

Vec3 SunShadows::sun_direction() {
    // Low, warm, from behind the player's left shoulder: the direction the sky shader draws its disc in, so the
    // shadows and the light agree about where the sun is.
    const Vec3 direction{0.42f, 0.62f, -0.62f};
    return normalize(direction);
}

Mat4 SunShadows::light_view_projection() {
    const Vec3 sun = sun_direction();
    // The light camera sits up the sun vector from the middle of the rift and looks back down it.
    const Vec3 centre{0.0f, 2.0f, 0.0f};
    const Vec3 eye = centre + sun * 90.0f;
    const Mat4 view = Mat4::look_at_rh(eye, centre, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 projection =
        Mat4::ortho_rh_zo(-kExtentX, kExtentX, -kExtentZ, kExtentZ, 1.0f, 140.0f);
    // The ortho box is expressed in light space: the long axis of the rift is along the light's y once the light is
    // looking down, so the extents above are swapped into place here rather than guessed.
    return projection * view;
}

Vec4 shadow_coordinate(const Mat4& light_view_projection, const Vec3& world) {
    const f32 x = light_view_projection.m[0] * world.x + light_view_projection.m[4] * world.y +
                  light_view_projection.m[8] * world.z + light_view_projection.m[12];
    const f32 y = light_view_projection.m[1] * world.x + light_view_projection.m[5] * world.y +
                  light_view_projection.m[9] * world.z + light_view_projection.m[13];
    const f32 z = light_view_projection.m[2] * world.x + light_view_projection.m[6] * world.y +
                  light_view_projection.m[10] * world.z + light_view_projection.m[14];
    const f32 w = light_view_projection.m[3] * world.x + light_view_projection.m[7] * world.y +
                  light_view_projection.m[11] * world.z + light_view_projection.m[15];
    const f32 inverse_w = w != 0.0f ? 1.0f / w : 1.0f;
    return Vec4{(x * inverse_w) * 0.5f + 0.5f, (y * inverse_w) * 0.5f + 0.5f, z * inverse_w, 0.0f};
}

bool SunShadows::create(rhi::Device& device, const std::filesystem::path& shader_dir) {
    rhi::TextureDesc desc;
    desc.width = kResolution;
    desc.height = kResolution;
    desc.format = rhi::TextureFormat::Depth32Float;
    desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
    desc.name = "lantern_sun_shadow";
    shadow_texture_ = device.create_texture(desc);
    if (!shadow_texture_) {
        WHALE_LOG_ERROR("shadows", "failed to create the sun shadow map");
        return false;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;  // depth is compared, never filtered
    sampler_desc.repeat = false;  // outside the map is "far away", which the border colour gives us
    sampler_ = device.create_sampler(sampler_desc);

    static const rhi::DescriptorBinding binding[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(binding);
    if (!layout_ || !sampler_) {
        return false;
    }
    shadow_set_ = device.create_descriptor_set(*layout_);
    shadow_set_->write_combined_image_sampler(0, *shadow_texture_, *sampler_);

    const std::vector<u8> vertex_code = read_binary_file(shader_dir / "shadow.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_dir / "shadow.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("shadows", "shadow shaders missing in {}", shader_dir.string());
        return false;
    }

    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex_code;
    pipeline_desc.fragment_spirv = fragment_code;
    static const rhi::VertexAttribute attributes[] = {
        {0, 0u, rhi::VertexFormat::Float3},  // position only: the depth pass ignores everything else
    };
    pipeline_desc.attributes = attributes;
    pipeline_desc.vertex_stride = 60u;  // every mesh in this game is 60 bytes per vertex
    pipeline_desc.depth_test = true;
    pipeline_desc.depth_write = true;
    // No culling: this pass runs through an upright viewport (no flip), the geometry is single-sided blades as
    // well as boxes, and a shadow caster missing is far worse than a few extra depth writes.
    pipeline_desc.cull_back_faces = false;
    pipeline_desc.cull_front_faces = false;
    // A depth-only pipeline RHI-side declares zero colour attachments; without this the draw is illegal against the
    // zero-attachment render pass that begin_depth_rendering() opens.
    pipeline_desc.depth_only = true;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.push_constant_size = sizeof(Mat4);
    pipeline_ = device.create_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("shadows", "failed to create the shadow depth pipeline");
        return false;
    }
    return true;
}

void SunShadows::render(rhi::CommandList& commands, const rhi::Buffer& scene_vertices,
                        u32 scene_vertex_count, const rhi::Buffer* flora_vertices,
                        u32 flora_vertex_count) {
    if (!pipeline_) {
        return;
    }
    const Mat4 light = light_view_projection();
    commands.transition(*shadow_texture_, rhi::TextureLayout::DepthAttachment);
    commands.begin_depth_rendering(*shadow_texture_, 0u, false, 1.0f);
    commands.bind_pipeline(*pipeline_);
    commands.push_constants(&light, sizeof(light));
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kResolution), static_cast<f32>(kResolution));
    commands.set_scissor(0, 0, kResolution, kResolution);
    commands.bind_vertex_buffer(scene_vertices);
    commands.draw(scene_vertex_count);
    if (flora_vertices && flora_vertex_count > 0u) {
        commands.bind_vertex_buffer(*flora_vertices);
        commands.draw(flora_vertex_count);
    }
    commands.end_rendering();
    commands.transition(*shadow_texture_, rhi::TextureLayout::ShaderRead);
}

} // namespace lantern_rift
