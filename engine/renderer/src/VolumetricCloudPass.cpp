#include "whale/renderer/VolumetricCloudPass.h"

#include "whale/renderer/CloudSecondLight.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <fstream>
#include <span>
#include <utility>
#include <vector>

namespace whale::renderer {
namespace {

// std140 layout shared with shaders/glsl/volumetric_cloud.comp and
// shaders/glsl/volumetric_cloud_composite.frag. Keep this in sync with both declarations.
struct CloudUniforms {
    Vec4 camera_position;
    Vec4 camera_forward;
    Vec4 camera_right;
    Vec4 camera_up;
    Vec4 sun_direction;
    Vec4 sun_color;
    Vec4 albedo;
    Vec4 layer;
    Vec4 shape;
    Vec4 phase;
    Vec4 multi;
    Vec4 tracing;
    Vec4 sampling;
    Vec4 grid;
    Vec4 misc;
    Vec4 noise;       // x mode, y tiles x, z tiles y, w frame count
    Vec4 noise_scale; // x noise-lattice units per flipbook tile
    Vec4 atmosphere;  // x per-sample enabled, y bottom radius km, z top radius km,
 // w outer-space illuminance
    Vec4 light1_direction; // xyz toward light1, w unused
    Vec4 light1_color;     // rgb final illuminance, w unused
    Vec4 local_lights[4];       // xyz position, w range
    Vec4 local_light_colors[4]; // rgb colour x intensity, w volumetric scattering intensity
    Vec4 local_light_params;    // x count, y shadow sample count, z/w unused
    Vec4 distant_light;         // rgb luminance, w enabled
    Vec4 ground_contribution;   // rgb GroundAlbedo, w enabled
};
static_assert(sizeof(CloudUniforms) == 496, "CloudUniforms must match std140");

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
 *error = std::move(message);
    }
}

std::unique_ptr<rhi::Pipeline> make_composite_pipeline(
    rhi::Device& device, const std::vector<u8>& vertex, const std::vector<u8>& fragment,
    std::span<const rhi::DescriptorSetLayout*> layouts) {
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex;
    desc.fragment_spirv = fragment;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.cull_back_faces = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    desc.depth_attachment = false;
    desc.color_attachment_count = 1;
    return device.create_pipeline(desc);
}

} // namespace

VolumetricCloudPass::VolumetricCloudPass() = default;
VolumetricCloudPass::~VolumetricCloudPass() = default;

void VolumetricCloudPass::destroy() {
    trace_pipeline_.reset();
    trace_per_sample_pipeline_.reset();
    trace_second_light_pipeline_.reset();
    composite_pipeline_.reset();
    for (auto& set : composite_sets_) {
        set.reset();
    }
    for (auto& set : trace_sets_) {
        set.reset();
    }
    for (auto& buffer : uniforms_) {
        buffer.reset();
    }
    composite_layout_.reset();
    trace_layout_.reset();
    noise_fallback_sampler_.reset();
    noise_fallback_.reset();
    transmittance_fallback_.reset();
    sampler_.reset();
    cloud_depth_.reset();
    cloud_color_.reset();
    trace_width_ = 0;
    trace_height_ = 0;
    width_ = 0;
    height_ = 0;
    frames_in_flight_ = 0;
}

bool VolumetricCloudPass::create_targets(rhi::Device& device, u32 width, u32 height,
                                         std::string* error) {
    trace_width_ = std::max(1u, (width + 1u) / 2u);
    trace_height_ = std::max(1u, (height + 1u) / 2u);

    rhi::TextureDesc color_desc;
    color_desc.width = trace_width_;
    color_desc.height = trace_height_;
    color_desc.format = rhi::TextureFormat::Rgba16Float;
    color_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    color_desc.name = "volumetric_cloud_color";
    cloud_color_ = device.create_texture(color_desc);

    rhi::TextureDesc depth_desc;
    depth_desc.width = trace_width_;
    depth_desc.height = trace_height_;
    depth_desc.format = rhi::TextureFormat::Rgba16Float;
    depth_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    depth_desc.name = "volumetric_cloud_depth";
    cloud_depth_ = device.create_texture(depth_desc);

    if (!cloud_color_ || !cloud_depth_) {
        set_error(error, "failed to allocate the half-resolution cloud targets");
        return false;
    }
    return true;
}

bool VolumetricCloudPass::create(rhi::Device& device,
                                 const std::filesystem::path& shader_directory, u32 width,
                                 u32 height, std::string* error) {
    destroy();

    if (!device.capabilities().compute) {
        set_error(error, "compute shaders are unavailable");
        return false;
    }
    if (width == 0 || height == 0) {
        set_error(error, "the scene extent is empty");
        return false;
    }
    width_ = width;
    height_ = height;

    const std::vector<u8> vertex = read_binary_file(shader_directory / "fullscreen.vert.spv");
    const std::vector<u8> trace_code =
        read_binary_file(shader_directory / "volumetric_cloud.comp.spv");
    const std::vector<u8> composite_code =
        read_binary_file(shader_directory / "volumetric_cloud_composite.frag.spv");
    if (vertex.empty() || trace_code.empty() || composite_code.empty()) {
        set_error(error, "failed to read cloud shader modules from " + shader_directory.string());
        return false;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        set_error(error, "failed to create the cloud sampler");
        return false;
    }

 // Binding 4 is valid from the first frame. The white texel is only a placeholder: mode 0 in
 // the noise block keeps the procedural branch and never reads it.
    {
        rhi::TextureDesc noise_desc;
        noise_desc.width = 1;
        noise_desc.height = 1;
        noise_desc.format = rhi::TextureFormat::Rgba8Unorm;
        noise_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        noise_desc.name = "volumetric_cloud_noise_fallback";
        noise_fallback_ = device.create_texture(noise_desc);
        const u8 white[4] = {255, 255, 255, 255};
        rhi::SamplerDesc noise_sampler_desc;
        noise_sampler_desc.linear = true;
        noise_sampler_desc.repeat = true;
        noise_sampler_desc.mip_linear = false;
        noise_fallback_sampler_ = device.create_sampler(noise_sampler_desc);
        if (!noise_fallback_ || !noise_fallback_sampler_ ||
            !device.upload_texture(*noise_fallback_, white, sizeof(white))) {
            set_error(error, "failed to create the cloud noise fallback");
            return false;
        }
    }

 // Binding 5 (per-sample atmosphere transmittance) is valid from the first frame too: a
 // 1x1 white texel keeps the term at 1 until the sky pass hands over its LUT, so the
 // disabled permutation never samples an unbound descriptor.
    {
        rhi::TextureDesc lut_desc;
        lut_desc.width = 1;
        lut_desc.height = 1;
        lut_desc.format = rhi::TextureFormat::Rgba16Float;
        lut_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        lut_desc.name = "volumetric_cloud_transmittance_fallback";
        transmittance_fallback_ = device.create_texture(lut_desc);
        const f32 white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        if (!transmittance_fallback_ ||
            !device.upload_texture(*transmittance_fallback_, white, sizeof(white))) {
            set_error(error, "failed to create the cloud transmittance fallback");
            return false;
        }
    }

    if (!create_targets(device, width, height, error)) {
        return false;
    }

    static const rhi::DescriptorBinding trace_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding composite_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    trace_layout_ = device.create_descriptor_set_layout(trace_bindings);
    composite_layout_ = device.create_descriptor_set_layout(composite_bindings);
    if (!trace_layout_ || !composite_layout_) {
        set_error(error, "failed to create the cloud descriptor layouts");
        return false;
    }
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        set_error(error, "RGBA16F storage images are unavailable");
        return false;
    }

    {
        const rhi::DescriptorSetLayout* layouts[] = {trace_layout_.get()};
        rhi::ComputePipelineDesc desc;
        desc.spirv = trace_code;
        desc.descriptor_layouts = layouts;
        desc.name = "volumetric-cloud-trace";
        trace_pipeline_ = device.create_compute_pipeline(desc);
        if (!trace_pipeline_) {
            set_error(error, "failed to create the cloud trace compute pipeline");
            return false;
        }

 // The per-sample atmosphere transmittance permutation compiles from the
 // same shared body with the macro defined (VolumetricCloud.usf
 // CLOUD_PER_SAMPLE_ATMOSPHERE_TRANSMITTANCE). The layout is shared: the
 // default shader simply never reads binding 5, which Vulkan allows.
        const std::vector<u8> per_sample_code =
            read_binary_file(shader_directory / "volumetric_cloud_per_sample.comp.spv");
        if (per_sample_code.empty()) {
            set_error(error, "failed to read the cloud per-sample shader module from " +
                                 shader_directory.string());
            return false;
        }
        rhi::ComputePipelineDesc per_sample_desc = desc;
        per_sample_desc.spirv = per_sample_code;
        per_sample_desc.name = "volumetric-cloud-trace-per-sample";
        trace_per_sample_pipeline_ = device.create_compute_pipeline(per_sample_desc);
        if (!trace_per_sample_pipeline_) {
            set_error(error, "failed to create the cloud per-sample trace pipeline");
            return false;
        }

 // CLOUD_SAMPLE_SECOND_LIGHT (VolumetricCloudRendering.cpp:2445-2447 sets
 // both permutation bits from the same scene state). The shader defines
 // both macros; the per-sample sub-behaviour is the host-written
 // cloud.atmosphere.x flag.
        const std::vector<u8> second_light_code =
            read_binary_file(shader_directory / "volumetric_cloud_second_light.comp.spv");
        if (second_light_code.empty()) {
            set_error(error, "failed to read the cloud second-light shader module from " +
                                 shader_directory.string());
            return false;
        }
        rhi::ComputePipelineDesc second_light_desc = desc;
        second_light_desc.spirv = second_light_code;
        second_light_desc.name = "volumetric-cloud-trace-second-light";
        trace_second_light_pipeline_ = device.create_compute_pipeline(second_light_desc);
        if (!trace_second_light_pipeline_) {
            set_error(error, "failed to create the cloud second-light trace pipeline");
            return false;
        }
    }
    {
        const rhi::DescriptorSetLayout* layouts[] = {composite_layout_.get()};
        composite_pipeline_ = make_composite_pipeline(device, vertex, composite_code, layouts);
        if (!composite_pipeline_) {
            set_error(error, "failed to create the cloud composite pipeline");
            return false;
        }
    }

    const u32 frames = std::min(device.frames_in_flight(), kFramesInFlight);
    frames_in_flight_ = frames;
    for (u32 frame = 0; frame < frames; ++frame) {
        uniforms_[frame] =
            device.create_buffer(nullptr, sizeof(CloudUniforms), rhi::BufferUsage::Uniform);
        trace_sets_[frame] = device.create_descriptor_set(*trace_layout_);
        composite_sets_[frame] = device.create_descriptor_set(*composite_layout_);
        if (!uniforms_[frame] || !trace_sets_[frame] || !composite_sets_[frame]) {
            set_error(error, "failed to create cloud per-frame resources");
            return false;
        }
        trace_sets_[frame]->write_uniform_buffer(0, *uniforms_[frame], sizeof(CloudUniforms));
        composite_sets_[frame]->write_uniform_buffer(0, *uniforms_[frame],
                                                     sizeof(CloudUniforms));
        trace_sets_[frame]->write_storage_image(2, *cloud_color_);
        trace_sets_[frame]->write_storage_image(3, *cloud_depth_);
        trace_sets_[frame]->write_combined_image_sampler(4, *noise_fallback_,
 *noise_fallback_sampler_);
        trace_sets_[frame]->write_combined_image_sampler(5, *transmittance_fallback_, *sampler_);
        composite_sets_[frame]->write_combined_image_sampler(3, *cloud_color_, *sampler_);
        composite_sets_[frame]->write_combined_image_sampler(4, *cloud_depth_, *sampler_);
    }
    return true;
}

void VolumetricCloudPass::set_noise_texture(rhi::Device& device, rhi::Texture& texture,
                                            rhi::Sampler& sampler) {
    (void)device;
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (trace_sets_[frame]) {
            trace_sets_[frame]->write_combined_image_sampler(4, texture, sampler);
        }
    }
}

void VolumetricCloudPass::set_transmittance_lut(rhi::Device& device, rhi::Texture& texture) {
    (void)device;
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (trace_sets_[frame]) {
            trace_sets_[frame]->write_combined_image_sampler(5, texture, *sampler_);
        }
    }
}

void VolumetricCloudPass::rebind_targets() {
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (!trace_sets_[frame] || !composite_sets_[frame]) {
            continue;
        }
        trace_sets_[frame]->write_storage_image(2, *cloud_color_);
        trace_sets_[frame]->write_storage_image(3, *cloud_depth_);
        composite_sets_[frame]->write_combined_image_sampler(3, *cloud_color_, *sampler_);
        composite_sets_[frame]->write_combined_image_sampler(4, *cloud_depth_, *sampler_);
    }
}

bool VolumetricCloudPass::resize(rhi::Device& device, u32 width, u32 height,
                                 std::string* error) {
    if (width == 0 || height == 0) {
        set_error(error, "the scene extent is empty");
        return false;
    }
    if (width == width_ && height == height_ && cloud_color_ && cloud_depth_) {
        return true;
    }
    width_ = width;
    height_ = height;
    cloud_color_.reset();
    cloud_depth_.reset();
    if (!create_targets(device, width, height, error)) {
        return false;
    }
    rebind_targets();
    return true;
}

void VolumetricCloudPass::set_targets(rhi::Device& device, rhi::Texture& scene_depth,
                                      rhi::Texture& scene_color) {
    (void)device;
    for (u32 frame = 0; frame < frames_in_flight_; ++frame) {
        if (!trace_sets_[frame] || !composite_sets_[frame]) {
            continue;
        }
        trace_sets_[frame]->write_combined_image_sampler(1, scene_depth, *sampler_);
        composite_sets_[frame]->write_combined_image_sampler(1, scene_depth, *sampler_);
        composite_sets_[frame]->write_combined_image_sampler(2, scene_color, *sampler_);
    }
}

void VolumetricCloudPass::update(rhi::Device& device, u32 frame,
                                 const CloudFrameParams& params) {
    (void)device;
    const u32 slot = frame % kFramesInFlight;
    if (!uniforms_[slot]) {
        return;
    }

    const CloudLayerParams& layer = params.layer;
    const Vec3 sun_direction = safe_light_direction(params.sun.direction);
    const Vec3 sun_color{std::max(params.sun.color.x, 0.0f),
                         std::max(params.sun.color.y, 0.0f),
                         std::max(params.sun.color.z, 0.0f)};
    const u32 octave_count =
        std::clamp(1u + layer.multi_scatter_octaves, 1u, kCloudMaxOctaves);

    CloudUniforms uniforms{};
    uniforms.camera_position = Vec4(params.camera_position, params.time);
    uniforms.camera_forward = Vec4(params.camera_forward, 0.0f);
    uniforms.camera_right = Vec4(params.camera_right, 0.0f);
    uniforms.camera_up = Vec4(params.camera_up, 0.0f);
    uniforms.sun_direction =
        Vec4(sun_direction, std::max(params.sun.illuminance, 0.0f));
    uniforms.sun_color = Vec4(sun_color, layer.phase_g);
    uniforms.albedo = Vec4(layer.albedo, 0.0f);
    uniforms.layer = Vec4(layer.planet_radius_km, layer.bottom_altitude_km,
                          layer.layer_height_km, std::max(layer.density, 0.0f));
    uniforms.shape = Vec4(std::clamp(layer.coverage, 0.0f, 1.0f), layer.shape_scale,
                          layer.detail_scale, layer.erosion);
    uniforms.phase = Vec4(layer.phase_g2, layer.phase_blend,
                          std::clamp(layer.multi_scatter_contribution, 0.0f, 1.0f),
                          std::clamp(layer.multi_scatter_extinction, 0.0f, 1.0f));
    uniforms.multi = Vec4(std::clamp(layer.multi_scatter_phase, 0.0f, 1.0f), layer.ambient,
                          layer.bottom_visibility, static_cast<f32>(octave_count));
    uniforms.tracing = Vec4(layer.tracing_max_m, layer.shadow_distance_m,
                            static_cast<f32>(layer.sample_count_min),
                            static_cast<f32>(layer.sample_count_max));
    uniforms.sampling = Vec4(layer.sample_count_distance_m,
                             static_cast<f32>(layer.shadow_steps), layer.stop_transmittance,
                             layer.tracing_start_m);
    uniforms.grid = Vec4(static_cast<f32>(trace_width_), static_cast<f32>(trace_height_),
                         static_cast<f32>(width_), static_cast<f32>(height_));
    uniforms.misc = Vec4(params.near_plane, params.far_plane, layer.wind.x, layer.wind.y);
    uniforms.noise = Vec4(params.noise.enabled ? 1.0f : 0.0f, params.noise.tiles_x,
                          params.noise.tiles_y, params.noise.frame_count);
    uniforms.noise_scale = Vec4(params.noise.domain, 0.0f, 0.0f, 0.0f);
 // VolumetricCloud.usf:620-624 and 869-877: the permutation state plus the
 // radii the per-sample lookup needs, and the outer-space illuminance the
 // permutation swaps the light for.
    uniforms.atmosphere =
        Vec4(params.per_sample_transmittance ? 1.0f : 0.0f, params.atmosphere_bottom_radius_km,
             params.atmosphere_top_radius_km, params.outer_illuminance);
 // CLOUD_SAMPLE_SECOND_LIGHT (VolumetricCloud.usf:626-644): the direction and
 // the final illuminance (illuminance x CloudScatteredLuminanceScale) are
 // resolved on the host; the shader never re-derives the gate. A disabled
 // light writes zeros, and the default pipelines never read the members.
    const bool light1_enabled = cloud_second_light_enabled_for_cloud(&params.light1);
    const Vec3 light1_rgb =
        light1_enabled ? cloud_second_light_illuminance_final(&params.light1,
                                                              params.per_sample_transmittance)
                       : Vec3::zero();
    const Vec3 light1_direction =
        light1_enabled ? safe_light_direction(params.light1.direction) : Vec3::unit_y();
    uniforms.light1_direction = Vec4(light1_direction, 0.0f);
    uniforms.light1_color = Vec4(light1_rgb, 0.0f);
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298): the scene's
 // point lights, capped to the four slots the uniform block carries. A zero
 // count makes the whole term vanish in the shader, so the disabled path needs
 // no permutation of its own.
    u32 local_light_count = 0;
    for (const CloudLocalLight& light : params.local_lights) {
        if (local_light_count >= 4) {
            break;
        }
        if (!cloud_local_light_contributes(light)) {
            continue;
        }
        uniforms.local_lights[local_light_count] =
            Vec4(light.position, std::max(light.range, 1.0e-3f));
        uniforms.local_light_colors[local_light_count] =
            Vec4(std::max(light.color.x, 0.0f), std::max(light.color.y, 0.0f),
                 std::max(light.color.z, 0.0f),
                 std::max(light.volumetric_scattering_intensity, 0.0f));
        ++local_light_count;
    }
    uniforms.local_light_params = Vec4(
        static_cast<f32>(local_light_count),
        std::max(params.local_lights_shadow_sample_count, 0.0f), 0.0f, 0.0f);
 // the reference's distant sky light luminance (VolumetricCloud.usf:693-714, 891-900).
    uniforms.distant_light = Vec4(params.distant_luminance, params.distant_sky_light ? 1.0f : 0.0f);
 // MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION
 // (VolumetricCloud.usf:913-982): the ground albedo rides with the enable flag.
    uniforms.ground_contribution =
        Vec4(params.ground_albedo, params.ground_contribution ? 1.0f : 0.0f);
    uniforms_[slot]->write(&uniforms, sizeof(uniforms));
 // The dispatcher picks the pipeline before the dispatch (below), exactly like
 // the reference's permutation resolution at VolumetricCloudRendering.cpp:2447.
    frame_per_sample_[slot] = params.per_sample_transmittance;
    frame_second_light_[slot] = light1_enabled;
    frame_local_lights_[slot] = local_light_count > 0;
    frame_distant_light_[slot] = params.distant_sky_light;
    frame_ground_contribution_[slot] = params.ground_contribution;
}

void VolumetricCloudPass::record_trace(rhi::CommandList& commands, u32 frame) {
    if (!trace_pipeline_ || !trace_per_sample_pipeline_ || !trace_second_light_pipeline_ ||
        !cloud_color_ || !cloud_depth_) {
        return;
    }
    const u32 slot = frame % kFramesInFlight;
    if (!trace_sets_[slot]) {
        return;
    }
 // The permutation resolution mirrors the reference's
 // FRenderVolumetricCloudRenderViewCS::FPermutationDomain: the combined shader
 // defines the second-light, local-light, distant-light, ground-contribution
 // and per-sample macros, and the host-written uniform state picks the
 // sub-behaviours at runtime.
    rhi::Pipeline& pipeline =
        (frame_second_light_[slot] || frame_local_lights_[slot] || frame_distant_light_[slot] ||
         frame_ground_contribution_[slot])
            ? *trace_second_light_pipeline_
            : frame_per_sample_[slot] ? *trace_per_sample_pipeline_ : *trace_pipeline_;
    commands.bind_compute_pipeline(pipeline);
    commands.bind_compute_descriptor_set(0, *trace_sets_[slot]);
    const u32 groups_x = (trace_width_ + 7u) / 8u;
    const u32 groups_y = (trace_height_ + 7u) / 8u;
    commands.dispatch(groups_x, groups_y, 1);
    commands.compute_to_graphics_barrier();
}

void VolumetricCloudPass::record_composite(rhi::CommandList& commands, u32 frame) {
    if (!composite_pipeline_) {
        return;
    }
    const u32 slot = frame % kFramesInFlight;
    if (!composite_sets_[slot]) {
        return;
    }
    commands.bind_pipeline(*composite_pipeline_);
    commands.bind_descriptor_set(0, *composite_sets_[slot]);
    commands.draw(3);
}

} // namespace whale::renderer
