#include "whale/editor/ViewportRenderer.h"

#include "whale/core/Log.h"
#include "whale/editor/EditorScene.h"
#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/ShaderLibrary.h"
#include "whale/renderer/Shadow.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace whale::editor {

ViewportRenderer::ViewportRenderer() = default;
ViewportRenderer::~ViewportRenderer() = default;

bool ViewportRenderer::initialize(rhi::Device& device, const std::filesystem::path& shader_directory,
                                  EditorScene& scene) {
    device_ = &device;
    scene_ = &scene;
    shader_directory_ = shader_directory;
    return create_static_resources(shader_directory);
}

bool ViewportRenderer::create_static_resources(const std::filesystem::path& shader_directory) {
    static const rhi::DescriptorBinding camera_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding ibl_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding shadow_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    camera_layout_ = device_->create_descriptor_set_layout(camera_bindings);
    ibl_layout_ = device_->create_descriptor_set_layout(ibl_bindings);
    shadow_layout_ = device_->create_descriptor_set_layout(shadow_bindings);
    empty_layout_ = device_->create_descriptor_set_layout(std::span<const rhi::DescriptorBinding>());
    ambient_volumes_ = std::make_unique<renderer::AmbientVolumeField>();
    if (ambient_volumes_ == nullptr ||
        !ambient_volumes_->create(*device_, kFramesInFlight)) {
        WHALE_LOG_ERROR("editor", "failed to create the viewport AmbientVolume field");
        return false;
    }

    rhi::SamplerDesc ibl_desc;
    ibl_desc.linear = true;
    ibl_desc.repeat = false;
    ibl_desc.mip_linear = true;
    ibl_sampler_ = device_->create_sampler(ibl_desc);

    rhi::SamplerDesc lut_desc;
    lut_desc.linear = true;
    lut_desc.repeat = false;
    lut_desc.mip_linear = false;
    lut_sampler_ = device_->create_sampler(lut_desc);

    rhi::SamplerDesc shadow_desc;
    shadow_desc.linear = true;
    shadow_desc.repeat = false;
    shadow_desc.mip_linear = false;
    shadow_desc.compare = true;
    shadow_desc.compare_less_or_equal = true;
    shadow_sampler_ = device_->create_sampler(shadow_desc);

    rhi::SamplerDesc raw_desc;
    raw_desc.linear = false;
    raw_desc.repeat = false;
    raw_desc.mip_linear = false;
    raw_shadow_sampler_ = device_->create_sampler(raw_desc);

    if (!camera_layout_ || !ibl_layout_ || !shadow_layout_ || !empty_layout_ ||
        !ambient_volumes_ || !ambient_volumes_->valid() || !ibl_sampler_ || !lut_sampler_ ||
        !shadow_sampler_ || !raw_shadow_sampler_) {
        WHALE_LOG_ERROR("editor", "failed to create viewport descriptor layouts or samplers");
        return false;
    }
    if (!cloud_shadow_fallback_.create(*device_)) {
        WHALE_LOG_ERROR("editor", "failed to create the viewport cloud shadow fallback");
        return false;
    }

    // A one-cascade dummy array keeps the shadow set layout valid while the editor has no
    // shadow pass. The shader sees params.x == 0 and returns fully lit.
    rhi::TextureDesc shadow_desc_texture;
    shadow_desc_texture.width = 1;
    shadow_desc_texture.height = 1;
    shadow_desc_texture.format = rhi::TextureFormat::Depth32Float;
    shadow_desc_texture.usage =
        rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
    shadow_desc_texture.layers = 2;
    shadow_desc_texture.name = "editor_shadow_dummy";
    shadow_texture_ = device_->create_texture(shadow_desc_texture);
    if (!shadow_texture_) {
        WHALE_LOG_ERROR("editor", "failed to create the viewport shadow fallback");
        return false;
    }

    rhi::TextureDesc cube_desc;
    cube_desc.width = 1;
    cube_desc.height = 1;
    cube_desc.format = rhi::TextureFormat::Rgba16Float;
    cube_desc.usage = rhi::TextureUsage::Sampled;
    cube_desc.is_cubemap = true;
    cube_desc.name = "editor_ibl_cube";
    ibl_cube_ = device_->create_texture(cube_desc);
    rhi::TextureDesc lut_texture_desc;
    lut_texture_desc.width = 1;
    lut_texture_desc.height = 1;
    lut_texture_desc.format = rhi::TextureFormat::Rgba16Float;
    lut_texture_desc.usage = rhi::TextureUsage::Sampled;
    lut_texture_desc.name = "editor_brdf_lut";
    ibl_lut_ = device_->create_texture(lut_texture_desc);
    if (!ibl_cube_ || !ibl_lut_) {
        WHALE_LOG_ERROR("editor", "failed to create the viewport IBL fallbacks");
        return false;
    }

    // Bring the dummy sampled textures out of UNDEFINED so descriptor updates are valid
    // even though the shaders never read them while IBL and shadows are disabled.
    if (!device_->submit_immediate([this](rhi::CommandList& commands) {
            commands.transition(*shadow_texture_, rhi::TextureLayout::ShaderRead);
            commands.transition(*ibl_cube_, rhi::TextureLayout::ShaderRead);
            commands.transition(*ibl_lut_, rhi::TextureLayout::ShaderRead);
        })) {
        WHALE_LOG_ERROR("editor", "failed to transition viewport fallback textures");
        return false;
    }

    ibl_set_ = device_->create_descriptor_set(*ibl_layout_);
    shadow_set_ = device_->create_descriptor_set(*shadow_layout_);
    if (!ibl_set_ || !shadow_set_) {
        WHALE_LOG_ERROR("editor", "failed to allocate the viewport fallback descriptor sets");
        return false;
    }
    ibl_set_->write_combined_image_sampler(0, *ibl_cube_, *ibl_sampler_);
    ibl_set_->write_combined_image_sampler(1, *ibl_cube_, *ibl_sampler_);
    ibl_set_->write_combined_image_sampler(2, *ibl_lut_, *lut_sampler_);

    shadow_uniforms_ =
        device_->create_buffer(nullptr, sizeof(renderer::ShadowUniforms), rhi::BufferUsage::Uniform);
    renderer::ShadowUniforms zero_shadow{};
    if (!shadow_uniforms_ || !shadow_uniforms_->write(&zero_shadow, sizeof(zero_shadow))) {
        WHALE_LOG_ERROR("editor", "failed to create the viewport shadow uniforms");
        return false;
    }
    shadow_set_->write_uniform_buffer(0, *shadow_uniforms_, sizeof(renderer::ShadowUniforms));
    shadow_set_->write_combined_image_sampler(1, *shadow_texture_, *shadow_sampler_);
    shadow_set_->write_combined_image_sampler(2, *shadow_texture_, *raw_shadow_sampler_);
    shadow_set_->write_combined_image_sampler(4, *cloud_shadow_fallback_.map(),
                                              *cloud_shadow_fallback_.sampler());
    shadow_set_->write_uniform_buffer(5, *cloud_shadow_fallback_.uniforms(),
                                      sizeof(renderer::CloudShadowUniforms));

    for (FrameResources& frame : frames_) {
        frame.camera = device_->create_buffer(nullptr, sizeof(CameraUniforms), rhi::BufferUsage::Uniform);
        frame.lights = device_->create_buffer(nullptr, sizeof(LightUniforms), rhi::BufferUsage::Uniform);
        frame.view = device_->create_buffer(nullptr, sizeof(ViewParams), rhi::BufferUsage::Uniform);
        frame.set = device_->create_descriptor_set(*camera_layout_);
        if (!frame.camera || !frame.lights || !frame.view || !frame.set) {
            WHALE_LOG_ERROR("editor", "failed to create viewport per-frame resources");
            return false;
        }
        frame.set->write_uniform_buffer(0, *frame.camera, sizeof(CameraUniforms));
        frame.set->write_uniform_buffer(1, *frame.lights, sizeof(LightUniforms));
        frame.set->write_uniform_buffer(2, *frame.view, sizeof(ViewParams));
    }

    // Exposure and bloom inputs are 1x1 textures: the editor uses a fixed exposure and no
    // bloom in M12, but the tonemap shader samples both unconditionally.
    const f32 exposure_value = std::log2(1.15f);
    rhi::TextureDesc exposure_desc;
    exposure_desc.width = 1;
    exposure_desc.height = 1;
    exposure_desc.format = rhi::TextureFormat::R32Float;
    exposure_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    exposure_desc.name = "editor_exposure";
    exposure_texture_ = device_->create_texture(exposure_desc);
    rhi::TextureDesc bloom_desc;
    bloom_desc.width = 1;
    bloom_desc.height = 1;
    // Rgba8Unorm keeps the 4-byte upload path valid; the value is black either way.
    bloom_desc.format = rhi::TextureFormat::Rgba8Unorm;
    bloom_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    bloom_desc.name = "editor_bloom_fallback";
    bloom_fallback_ = device_->create_texture(bloom_desc);
    if (!exposure_texture_ || !bloom_fallback_) {
        WHALE_LOG_ERROR("editor", "failed to create tonemap fallback textures");
        return false;
    }
    const u8 zero_rgba[4] = {0, 0, 0, 0};
    if (!device_->upload_texture(*exposure_texture_, &exposure_value, sizeof(exposure_value)) ||
        !device_->upload_texture(*bloom_fallback_, zero_rgba, sizeof(zero_rgba))) {
        WHALE_LOG_ERROR("editor", "failed to upload tonemap fallback textures");
        return false;
    }

    const rhi::VertexAttribute attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::MeshVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(renderer::MeshVertex, tangent)), rhi::VertexFormat::Float4},
    };
    shaders_ = std::make_unique<renderer::ShaderLibrary>(*device_);
    renderer::ShaderLibraryDesc shader_desc;
    shader_desc.vertex_path = shader_directory / "pbr.vert.spv";
    shader_desc.fragment_directory = shader_directory;
    shader_desc.attributes = attributes;
    const rhi::DescriptorSetLayout* pbr_layouts[] = {
        camera_layout_.get(), &scene_->material_layout(), ibl_layout_.get(), shadow_layout_.get(),
        empty_layout_.get(), empty_layout_.get(), ambient_volumes_->descriptor_layout()};
    shader_desc.set_layouts = pbr_layouts;
    shader_desc.vertex_stride = sizeof(renderer::MeshVertex);
    if (!shaders_->load(shader_desc)) {
        WHALE_LOG_ERROR("editor", "failed to load the viewport PBR shaders");
        return false;
    }

    {
        std::string sky_error;
        if (!sky_.create(*device_, shader_directory, *camera_layout_, {}, &sky_error)) {
            WHALE_LOG_ERROR("editor", "failed to create the viewport sky atmosphere: {}", sky_error);
            return false;
        }
        if (!sky_.bake_transmittance(*device_, &sky_error)) {
            WHALE_LOG_ERROR("editor", "failed to bake the viewport sky transmittance: {}", sky_error);
            return false;
        }
    }

    if (!tonemap_.create(*device_, shader_directory / "fullscreen.vert.spv",
                         shader_directory / "tonemap.frag.spv", rhi::TextureFormat::Rgba8Unorm,
                         false)) {
        WHALE_LOG_ERROR("editor", "failed to create the viewport tonemap pass");
        return false;
    }
    return true;
}

bool ViewportRenderer::build_graph(u32 width, u32 height) {
    if (graph_) {
        // The old graph owns the viewport texture that ImGui may still reference in an
        // in-flight submission.
        device_->wait_idle();
    }

    auto next = std::make_unique<renderer::FrameGraph>(*device_);
    const renderer::TextureHandle backbuffer = next->import_backbuffer();
    next->add_clear_pass("editor.clear", backbuffer, {0.045f, 0.05f, 0.06f, 1.0f});

    rhi::TextureDesc hdr_desc;
    hdr_desc.width = width;
    hdr_desc.height = height;
    hdr_desc.format = rhi::TextureFormat::Rgba16Float;
    hdr_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    hdr_desc.name = "editor_viewport_hdr";
    const renderer::TextureHandle hdr = next->create_texture(hdr_desc);

    rhi::TextureDesc velocity_desc;
    velocity_desc.width = width;
    velocity_desc.height = height;
    velocity_desc.format = rhi::TextureFormat::Rg16Float;
    velocity_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    velocity_desc.name = "editor_viewport_velocity";
    const renderer::TextureHandle velocity = next->create_texture(velocity_desc);

    rhi::TextureDesc depth_desc;
    depth_desc.width = width;
    depth_desc.height = height;
    depth_desc.format = rhi::TextureFormat::Depth32Float;
    depth_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
    depth_desc.name = "editor_viewport_depth";
    const renderer::TextureHandle depth = next->create_texture(depth_desc);

    rhi::TextureDesc viewport_desc;
    viewport_desc.width = width;
    viewport_desc.height = height;
    viewport_desc.format = rhi::TextureFormat::Rgba8Unorm;
    // TransferSrc keeps the resolved viewport readable for PIE captures. The
    // editor already exposes screenshot capture on the backbuffer; the offscreen
    // viewport needs the same copy source bit.
    viewport_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                          rhi::TextureUsage::TransferSrc;
    viewport_desc.name = "editor_viewport_color";
    const renderer::TextureHandle viewport = next->create_texture(viewport_desc);

    if (hdr == renderer::FrameGraph::kInvalid || velocity == renderer::FrameGraph::kInvalid ||
        depth == renderer::FrameGraph::kInvalid || viewport == renderer::FrameGraph::kInvalid) {
        WHALE_LOG_ERROR("editor", "failed to create viewport graph textures");
        return false;
    }

    const renderer::TextureHandle sky_transmittance = next->import_texture(*sky_.transmittance());
    const renderer::TextureHandle sky_view = next->import_texture(*sky_.skyview());

    {
        renderer::FrameGraph::RasterTargets lut_targets;
        lut_targets.color = sky_view;
        lut_targets.load_color = false;
        next->add_raster_pass("editor.sky_view_lut", lut_targets,
                              [this](rhi::CommandList& commands) { draw_sky_view(commands); });
        next->add_read("editor.sky_view_lut", sky_transmittance);
    }

    renderer::FrameGraph::RasterTargets sky_targets;
    sky_targets.color = hdr;
    sky_targets.color1 = velocity;
    sky_targets.depth = depth;
    sky_targets.load_color = false;
    sky_targets.load_depth = false;
    sky_targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
    next->add_raster_pass("editor.sky", sky_targets,
                          [this](rhi::CommandList& commands) { draw_sky(commands); });
    next->add_read("editor.sky", sky_transmittance);
    next->add_read("editor.sky", sky_view);

    renderer::FrameGraph::RasterTargets opaque_targets;
    opaque_targets.color = hdr;
    opaque_targets.color1 = velocity;
    opaque_targets.depth = depth;
    opaque_targets.load_color = true;
    opaque_targets.load_depth = true;
    opaque_targets.clear_depth = 1.0f;
    next->add_raster_pass("editor.opaque", opaque_targets,
                          [this](rhi::CommandList& commands) { draw_opaque(commands); });

    renderer::FrameGraph::RasterTargets tonemap_targets;
    tonemap_targets.color = viewport;
    tonemap_targets.load_color = false;
    next->add_raster_pass("editor.tonemap", tonemap_targets,
                          [this, width, height](rhi::CommandList& commands) {
                              renderer::TonemapParams params;
                              params.exposure = 1.0f;
                              params.flags = renderer::TonemapFlagEncodeSrgb;
                              tonemap_.record(commands, params, width, height);
                          });
    next->add_read("editor.tonemap", hdr);

    // The viewport target is consumed outside the graph (ImGui::Image), so keep its writer
    // alive explicitly; otherwise the graph correctly culls every scene pass.
    next->add_side_effect(viewport);
    next->compile();
    if (rhi::Texture* hdr_texture = next->texture(hdr)) {
        if (!tonemap_.set_sources(*device_, *hdr_texture, *exposure_texture_, *bloom_fallback_)) {
            WHALE_LOG_ERROR("editor", "failed to bind the viewport tonemap sources");
            return false;
        }
    } else {
        return false;
    }

    graph_ = std::move(next);
    viewport_handle_ = viewport;
    width_ = width;
    height_ = height;
    WHALE_LOG_INFO("editor", "viewport graph: {}x{}, {} live pass(es)", width, height,
                 graph_->live_pass_count());
    return true;
}

void ViewportRenderer::update_uniforms(const renderer::Camera& camera, u32 width, u32 height) {
    const usize frame_index = static_cast<usize>(device_->frame_index() % kFramesInFlight);
    FrameResources& frame = frames_[frame_index];
    const f32 aspect = static_cast<f32>(width) / static_cast<f32>(std::max(1u, height));
    const f32 exposure = 1.0f;

    CameraUniforms camera_data{};
    const Mat4 view = camera.view();
    const Mat4 projection = camera.projection(aspect);
    camera_data.view = view;
    camera_data.projection = projection;
    camera_data.view_projection = projection * view;
    camera_data.prev_view_projection = camera_data.view_projection;
    camera_data.view_projection_unjittered = camera_data.view_projection;
    camera_data.position_exposure = Vec4(camera.position(), exposure);

    LightUniforms light_data{};
    const Vec3 light_direction = normalize(Vec3{0.72f, 0.45f, 0.28f});
    light_data.direction = Vec4(light_direction, 0.0f);
    light_data.color = Vec4(3.2f, 3.0f, 2.7f, 1.0f);
    light_data.counts = Vec4(2.0f, 0.0f, 0.0f, 0.0f);
    light_data.lights[0].position_range = Vec4(-4.0f, 3.0f, 4.0f, 14.0f);
    light_data.lights[0].color_intensity = Vec4(12.0f, 8.0f, 5.0f, 1.0f);
    light_data.lights[0].direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);
    light_data.lights[1].position_range = Vec4(5.0f, 2.5f, -3.0f, 14.0f);
    light_data.lights[1].color_intensity = Vec4(3.0f, 5.5f, 12.0f, 1.0f);
    light_data.lights[1].direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);

    ViewParams view_data{};
    view_data.inv_view_projection = renderer::unprojection_matrix(camera_data.view_projection);
    // x = debug view, y = IBL, z = direct lighting. IBL is off in M12: the editor has no
    // baked environment yet, so direct + two point lights carry the image.
    view_data.debug_flags = Vec4(0.0f, 0.0f, 1.0f, 0.0f);
    const Vec3 sun_direction = normalize(Vec3{0.35f, 0.62f, 0.70f});
    view_data.sky_params = Vec4(1.0f, sun_direction.x, sun_direction.y, sun_direction.z);
    // The atmosphere model consumes linear sun illuminance, not a display tint.
    view_data.sun_color = Vec4(Vec3{1.0f, 0.88f, 0.74f} * 18.0f, 1.0f);

    frame.camera->write(&camera_data, sizeof(camera_data));
    frame.lights->write(&light_data, sizeof(light_data));
    frame.view->write(&view_data, sizeof(view_data));
}

void ViewportRenderer::draw_sky_view(rhi::CommandList& commands) {
    const usize frame_index = static_cast<usize>(device_->frame_index() % kFramesInFlight);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(sky_.skyview_width()),
                          static_cast<f32>(sky_.skyview_height()));
    commands.set_scissor(0, 0, sky_.skyview_width(), sky_.skyview_height());
    sky_.record_skyview(commands, *frames_[frame_index].set, static_cast<u32>(frame_index));
}

void ViewportRenderer::draw_sky(rhi::CommandList& commands) {
    const usize frame_index = static_cast<usize>(device_->frame_index() % kFramesInFlight);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(width_), static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);
    sky_.record_sky(commands, *frames_[frame_index].set, static_cast<u32>(frame_index));
}

void ViewportRenderer::draw_opaque(rhi::CommandList& commands) {
    const usize frame_index = static_cast<usize>(device_->frame_index() % kFramesInFlight);
    commands.set_viewport(0.0f, static_cast<f32>(height_), static_cast<f32>(width_),
                          -static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);

    for (const EditorScene::DrawItem& item : scene_->draw_items()) {
        if (item.material == nullptr) {
            continue;
        }
        renderer::Mesh* mesh = scene_->mesh(item.mesh);
        if (mesh == nullptr) {
            continue;
        }
        rhi::Pipeline* pipeline = shaders_->get(
            item.material->permutation(), false, rhi::TextureFormat::Rgba16Float, true, true, true,
            false, true, true);
        if (pipeline == nullptr) {
            continue;
        }
        commands.bind_pipeline(*pipeline);
        commands.bind_descriptor_set(0, *frames_[frame_index].set);
        commands.bind_descriptor_set(2, *ibl_set_);
        commands.bind_descriptor_set(1, item.material->descriptor_set());
        commands.bind_descriptor_set(3, *shadow_set_);
        if (rhi::DescriptorSet* ambient = ambient_volumes_->descriptor_set(frame_index)) {
            commands.bind_descriptor_set(6, *ambient);
        }
        mesh->bind(commands);
        for (u32 submesh = 0; submesh < mesh->submesh_count(); ++submesh) {
            mesh->draw(commands, submesh);
        }
    }
    last_draw_calls_ = static_cast<u32>(scene_->draw_items().size());
}

bool ViewportRenderer::prepare(u32 width, u32 height) {
    width = std::max(1u, width);
    height = std::max(1u, height);
    if (graph_ == nullptr) {
        return build_graph(width, height);
    }
    if (width == width_ && height == height_) {
        pending_stable_frames_ = 0;
        return true;
    }

    // Coalesce resize storms (docked splitters and --resize-stress): keep displaying the
    // previous target until the requested size is unchanged for two frames, so at most
    // one graph rebuild happens per settle rather than one per drag frame.
    if (width != pending_width_ || height != pending_height_) {
        pending_width_ = width;
        pending_height_ = height;
        pending_stable_frames_ = 0;
        return true;
    }
    if (pending_stable_frames_ < 1u) {
        ++pending_stable_frames_;
        return true;
    }
    pending_stable_frames_ = 0;
    // The old graph owns the viewport texture that ImGui may still reference in an
    // in-flight submission. The RHI exposes no deferred-destroy queue, so this single
    // idle wait per settled size is what keeps validation clean; it is not per frame.
    return build_graph(width, height);
}

void ViewportRenderer::render(rhi::CommandList& commands, const renderer::Camera& camera, u32 width,
                              u32 height) {
    if (device_ == nullptr || scene_ == nullptr || graph_ == nullptr || !tonemap_.valid()) {
        return;
    }
    // The graph is prepared before the UI frame, so its target matches the descriptor that
    // ImGui just drew. A one-frame size lag while dragging a splitter is intentional.
    width = width == 0 ? width_ : width;
    height = height == 0 ? height_ : height;

    scene_->sync();
    scene_->update();
    update_uniforms(camera, width_, height_);

    graph_->set_backbuffer(device_->backbuffer());
    graph_->execute(commands);
    // ImGui samples the viewport target after the graph, so it must leave the attachment
    // layout the tonemap pass wrote it in.
    if (rhi::Texture* color = texture()) {
        commands.transition(*color, rhi::TextureLayout::ShaderRead);
    }
}

rhi::Texture* ViewportRenderer::texture() const {
    return graph_ != nullptr ? graph_->texture(viewport_handle_) : nullptr;
}

u32 ViewportRenderer::pass_count() const {
    return graph_ != nullptr ? graph_->live_pass_count() : 0;
}

void ViewportRenderer::destroy() {
    graph_.reset();
    sky_.destroy();
    tonemap_ = renderer::TonemapPass{};
    shaders_.reset();
    graph_.reset();
    viewport_handle_ = renderer::FrameGraph::kInvalid;
    frames_ = {};
    shadow_set_.reset();
    ibl_set_.reset();
    shadow_uniforms_.reset();
    bloom_fallback_.reset();
    exposure_texture_.reset();
    ibl_lut_.reset();
    ibl_cube_.reset();
    shadow_texture_.reset();
    raw_shadow_sampler_.reset();
    shadow_sampler_.reset();
    cloud_shadow_fallback_.destroy();
    lut_sampler_.reset();
    ibl_sampler_.reset();
    ambient_volumes_.reset();
    empty_layout_.reset();
    shadow_layout_.reset();
    ibl_layout_.reset();
    camera_layout_.reset();
    device_ = nullptr;
    scene_ = nullptr;
    width_ = 0;
    height_ = 0;
}

} // namespace whale::editor
