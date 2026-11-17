// GameRendererGraph.cpp - The frame graph and the per-frame uniforms.
//
// Split out of engine/game/src/GameRenderer.cpp by the module-layout split lane. The
// definitions moved verbatim; GameRenderer::Impl now lives in GameRendererImpl.h.

#include "whale/game/GameRenderer.h"

#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/core/Log.h"
#include "whale/game/GameWorld.h"
#include "whale/game/MosaicDraw.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/math/ShadowCascade.h"
#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/AssetUpload.h"
#include "whale/renderer/Bloom.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Ibl.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/Profiler.h"
#include "whale/renderer/ShaderLibrary.h"
#include "whale/renderer/Shadow.h"
#include "whale/renderer/Sky.h"
#include "whale/renderer/Tonemap.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>


#include "GameRendererImpl.h"

namespace whale::game {

Mat4 GameRenderer::Impl::item_model(const GpuItem& item) const {
    if (item.skinned) {
        return item.npc ? world->npc_model() : world->player_model();
    }
    if (item.entity < world->instances().size()) {
        return world->instance_transform(item.entity);
    }
    return Mat4::identity();
}

bool GameRenderer::Impl::build_graph(u32 width, u32 height, std::string* error) {
    if (graph != nullptr) {
        device->wait_idle();
    }

    auto next = std::make_unique<renderer::FrameGraph>(*device);
    next->set_profiler(profiler);
    const renderer::TextureHandle backbuffer = next->import_backbuffer();

    rhi::TextureDesc hdr_desc;
    hdr_desc.width = width;
    hdr_desc.height = height;
    hdr_desc.format = rhi::TextureFormat::Rgba16Float;
    hdr_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    hdr_desc.name = "game_scene_hdr";
    const renderer::TextureHandle hdr = next->create_texture(hdr_desc);

    rhi::TextureDesc depth_desc;
    depth_desc.width = width;
    depth_desc.height = height;
    depth_desc.format = rhi::TextureFormat::Depth32Float;
    depth_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
    depth_desc.name = "game_scene_depth";
    const renderer::TextureHandle depth = next->create_texture(depth_desc);

    rhi::TextureDesc velocity_desc;
    velocity_desc.width = width;
    velocity_desc.height = height;
    velocity_desc.format = rhi::TextureFormat::Rg16Float;
    velocity_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    velocity_desc.name = "game_scene_velocity";
    const renderer::TextureHandle velocity = next->create_texture(velocity_desc);

    if (hdr == renderer::FrameGraph::kInvalid || depth == renderer::FrameGraph::kInvalid ||
        velocity == renderer::FrameGraph::kInvalid) {
        if (error != nullptr) {
            *error = "failed to create scene graph textures";
        }
        return false;
    }

    const renderer::TextureHandle shadow = next->import_texture(*shadow_texture);
    const renderer::TextureHandle sky_transmittance = next->import_texture(*sky.transmittance());
    const renderer::TextureHandle sky_view = next->import_texture(*sky.skyview());
    for (u32 cascade = 0; cascade < kShadowCascades; ++cascade) {
        next->add_depth_pass(
            "game.shadow" + std::to_string(cascade), shadow, cascade, cascade != 0, 1.0f,
            [this, cascade](rhi::CommandList& commands) { draw_shadow(commands, cascade); });
    }

    // Sky-view LUT is cheap (192x104) and depends only on camera height and sun direction.
    {
        renderer::FrameGraph::RasterTargets lut_targets;
        lut_targets.color = sky_view;
        lut_targets.load_color = false;
        next->add_raster_pass("game.sky_view_lut", lut_targets,
                              [this](rhi::CommandList& commands) { draw_sky_view(commands); });
        next->add_read("game.sky_view_lut", sky_transmittance);
    }

    renderer::FrameGraph::RasterTargets sky_targets;
    sky_targets.color = hdr;
    sky_targets.color1 = velocity;
    sky_targets.depth = depth;
    sky_targets.load_color = false;
    sky_targets.load_depth = false;
    sky_targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
    next->add_raster_pass("game.sky", sky_targets,
                          [this](rhi::CommandList& commands) { draw_sky(commands); });
    next->add_read("game.sky", sky_transmittance);
    next->add_read("game.sky", sky_view);

    renderer::FrameGraph::RasterTargets opaque_targets;
    opaque_targets.color = hdr;
    opaque_targets.color1 = velocity;
    opaque_targets.depth = depth;
    opaque_targets.load_color = true;
    opaque_targets.load_depth = true;
    opaque_targets.clear_depth = 1.0f;
    next->add_raster_pass("game.opaque", opaque_targets,
                          [this](rhi::CommandList& commands) { draw_opaque(commands); });

    const renderer::TextureHandle exposure = next->import_texture(*exposure_texture);
    renderer::TextureHandle bloom_handle = renderer::FrameGraph::kInvalid;
    if (bloom_ready) {
        renderer::BloomConfig bloom_config;
        bloom_config.threshold = 1.0f;
        bloom_config.knee = 0.5f;
        bloom_config.levels = 5;
        bloom_handle = bloom.add_to_graph(*next, hdr, exposure, bloom_config);
    }

    renderer::FrameGraph::RasterTargets tonemap_targets;
    tonemap_targets.color = backbuffer;
    tonemap_targets.load_color = true;
    next->add_raster_pass("game.tonemap", tonemap_targets,
                          [this](rhi::CommandList& commands) {
                              renderer::TonemapParams params;
                              params.exposure = 1.0f;
                              params.flags =
                                  renderer::tonemap_needs_shader_encode(device->swapchain_format())
                                      ? renderer::TonemapFlagEncodeSrgb
                                      : 0u;
                              params.bloom_strength = bloom_ready ? 0.06f : 0.0f;
                              tonemap.record(commands, params);
                          });
    next->add_read("game.tonemap", hdr);
    next->add_read("game.tonemap", exposure);
    if (bloom_handle != renderer::FrameGraph::kInvalid) {
        next->add_read("game.tonemap", bloom_handle);
    }
    next->add_read("game.opaque", shadow);
    next->compile();

    rhi::Texture* hdr_texture = next->texture(hdr);
    rhi::Texture* bloom_texture = bloom_handle != renderer::FrameGraph::kInvalid
                                      ? next->texture(bloom_handle)
                                      : black_bloom.get();
    if (hdr_texture == nullptr || bloom_texture == nullptr ||
        !tonemap.set_sources(*device, *hdr_texture, *exposure_texture, *bloom_texture)) {
        if (error != nullptr) {
            *error = "failed to bind tonemap sources";
        }
        return false;
    }

    graph = std::move(next);
    hdr_handle = hdr;
    graph_width = width;
    graph_height = height;
    WHALE_LOG_INFO("game.render", "scene graph: {}x{}, {} live pass(es)", width, height,
                 graph->live_pass_count());
    return true;
}

void GameRenderer::Impl::update_uniforms(const renderer::Camera& camera) {
    const u32 width = device->width();
    const u32 height = device->height();
    const f32 aspect = static_cast<f32>(width) / static_cast<f32>(std::max(1u, height));
    const usize frame_index = static_cast<usize>(device->frame_index() % kFramesInFlight);
    FrameResources& frame = frames[frame_index];

    CameraUniforms camera_data{};
    camera_data.view = camera.view();
    camera_data.projection = camera.projection(aspect);
    camera_data.view_projection = camera_data.projection * camera_data.view;
    camera_data.prev_view_projection = previous_view_projection;
    camera_data.view_projection_unjittered = camera_data.view_projection;
    camera_data.position_exposure = Vec4(camera.position(), 1.0f);

    LightUniforms light_data{};
    u32 point_count = 0;
    for (const SceneLight& light : world->scene().lights) {
        if (light.type == SceneLight::Type::Directional) {
            const Vec3 direction = normalize(light.direction);
            sun_direction = direction;
            sun_color = light.color;
            light_data.direction = Vec4(direction, 0.0f);
            light_data.color = Vec4(light.color * light.intensity, 1.0f);
        } else if (point_count < 8) {
            GpuLight& gpu = light_data.lights[point_count++];
            gpu.position_range = Vec4(light.position, light.range);
            gpu.color_intensity = Vec4(light.color * light.intensity, 1.0f);
            gpu.direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);
        }
    }
    light_data.counts = Vec4(static_cast<f32>(point_count), 0.0f, 0.0f, 0.0f);

    if (!logged_lights) {
        logged_lights = true;
        WHALE_LOG_INFO("game.render",
                     "lights: {} scene entries, sun dir ({:.3f},{:.3f},{:.3f}) color "
                     "({:.2f},{:.2f},{:.2f}) points={}",
                     world->scene().lights.size(), static_cast<f64>(light_data.direction.x),
                     static_cast<f64>(light_data.direction.y),
                     static_cast<f64>(light_data.direction.z),
                     static_cast<f64>(light_data.color.x), static_cast<f64>(light_data.color.y),
                     static_cast<f64>(light_data.color.z), point_count);
    }

    ViewParams view_data{};
    view_data.inv_view_projection = renderer::unprojection_matrix(camera_data.view_projection);
    view_data.debug_flags = Vec4(0.0f, 1.0f, 1.0f, 0.0f);
    view_data.sky_params = Vec4(1.0f, sun_direction.x, sun_direction.y, sun_direction.z);
    view_data.sun_color = Vec4(sun_color * kSkySunScale, 1.0f);

    if (shadows_enabled) {
        ShadowCameraView shadow_view;
        shadow_view.position = camera.position();
        shadow_view.forward = camera.forward();
        shadow_view.right = camera.right();
        shadow_view.up = camera.up();
        shadow_view.tan_half_fov_y = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
        shadow_view.aspect = aspect;
        shadow_view.near_plane = camera.near_plane();
        shadow_view.far_plane = camera.far_plane();
        cascades = build_shadow_cascades(shadow_view, -sun_direction, shadow_settings);
        const renderer::ShadowUniforms shadow_data =
            renderer::build_shadow_uniforms(cascades, shadow_settings, -sun_direction);
        frame.shadow->write(&shadow_data, sizeof(shadow_data));
        for (u32 cascade = 0; cascade < cascades.size() && cascade < kMaxShadowCascades; ++cascade) {
            frame.cascade[cascade]->write(&cascades[cascade].view_proj, sizeof(Mat4));
        }
    } else {
        renderer::ShadowUniforms shadow_data{};
        shadow_data.params = {0.0f, shadow_settings.normal_bias, shadow_settings.constant_bias,
                              static_cast<f32>(shadow_settings.resolution)};
        frame.shadow->write(&shadow_data, sizeof(shadow_data));
    }

    bool ibl_enabled = ibl.valid();
    view_data.debug_flags.y = ibl_enabled ? 1.0f : 0.0f;

    frame.camera->write(&camera_data, sizeof(camera_data));
    frame.lights->write(&light_data, sizeof(light_data));
    frame.view->write(&view_data, sizeof(view_data));
    previous_view_projection = camera_data.view_projection_unjittered;

    for (GpuItem& item : items) {
        if (!item.enabled) {
            continue;
        }
        renderer::MaterialUniforms uniforms = item.uniforms;
        uniforms.model = item_model(item);
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.prev_model = item.previous_model;
        item.previous_model = uniforms.model;
        if (item.skinned) {
            item.bounds = AABB::from_center_extents(
                item.npc ? world->render_npc_position() : world->render_player_position(),
                {1.0f, 1.2f, 1.0f});
        } else if (item.entity < world->instances().size()) {
            item.bounds = world->instance_bounds(item.entity);
        }
        for (auto& material : item.materials) {
            if (material) {
                (void)material->update(uniforms);
                if (item.skinned) {
                    (void)material->update_palette(item.npc ? world->npc_palette()
                                                            : world->player_palette());
                }
            }
        }
    }
}


} // namespace whale::game
