// GameRendererDraw.cpp - The shadow and opaque draw passes.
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

void GameRenderer::Impl::draw_shadow(rhi::CommandList& commands, u32 cascade_index) {
    if (cascade_index >= cascades.size()) {
        return;
    }
    const usize frame_index = static_cast<usize>(device->frame_index() % kFramesInFlight);
    const ShadowCascade& cascade = cascades[cascade_index];
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(shadow_settings.resolution),
                          static_cast<f32>(shadow_settings.resolution));
    commands.set_scissor(0, 0, shadow_settings.resolution, shadow_settings.resolution);

    for (u32 pass = 0; pass < 2; ++pass) {
        const bool masked = pass == 1;
        for (const GpuItem& item : items) {
            if (!item.enabled || !item.cast_shadow || item.alpha_mask != masked || item.mesh == nullptr) {
                continue;
            }
            if (!cascade.cull_frustum.intersects(item.bounds)) {
                continue;
            }
            rhi::Pipeline* pipeline = shadow_pipelines.get(item.alpha_mask, item.double_sided, item.skinned);
            if (pipeline == nullptr || !item.materials[frame_index]) {
                continue;
            }
            commands.bind_pipeline(*pipeline);
            commands.bind_descriptor_set(0, *frames[frame_index].cascade_set[cascade_index]);
            commands.bind_descriptor_set(1, item.materials[frame_index]->descriptor_set());
            item.mesh->bind(commands);
            item.mesh->draw(commands, item.submesh);
        }
        if (pass == 0) {
            draw_mosaic_shadow(commands, frame_index, cascade_index);
        }
    }
}

void GameRenderer::Impl::draw_sky_view(rhi::CommandList& commands) {
    const usize frame_index = static_cast<usize>(device->frame_index() % kFramesInFlight);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(sky.skyview_width()),
                          static_cast<f32>(sky.skyview_height()));
    commands.set_scissor(0, 0, sky.skyview_width(), sky.skyview_height());
    sky.record_skyview(commands, *frames[frame_index].set, static_cast<u32>(frame_index));
}

void GameRenderer::Impl::draw_sky(rhi::CommandList& commands) {
    const usize frame_index = static_cast<usize>(device->frame_index() % kFramesInFlight);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(device->width()), static_cast<f32>(device->height()));
    commands.set_scissor(0, 0, device->width(), device->height());
    sky.record_sky(commands, *frames[frame_index].set, static_cast<u32>(frame_index));
}

void GameRenderer::Impl::draw_opaque(rhi::CommandList& commands) {
    const usize frame_index = static_cast<usize>(device->frame_index() % kFramesInFlight);
    commands.set_viewport(0.0f, static_cast<f32>(device->height()), static_cast<f32>(device->width()),
                          -static_cast<f32>(device->height()));
    commands.set_scissor(0, 0, device->width(), device->height());

    draw_calls = 0;
    for (const GpuItem& item : items) {
        if (!item.enabled || item.mesh == nullptr || !item.materials[frame_index]) {
            continue;
        }
        u32 permutation = item.materials[frame_index]->permutation();
        if (item.skinned) {
            permutation |= renderer::ShaderPermutationSkinned;
        }
        rhi::Pipeline* pipeline =
            shaders->get(permutation, false, rhi::TextureFormat::Rgba16Float, true, true, true,
                         !item.double_sided, item.front_face_clockwise, true);
        if (pipeline == nullptr) {
            continue;
        }
        commands.bind_pipeline(*pipeline);
        commands.bind_descriptor_set(0, *frames[frame_index].set);
        commands.bind_descriptor_set(2, *ibl_set);
        commands.bind_descriptor_set(1, item.materials[frame_index]->descriptor_set());
        commands.bind_descriptor_set(3, *frames[frame_index].shadow_set);
        if (rhi::DescriptorSet* ambient = ambient_volumes->descriptor_set(frame_index)) {
            commands.bind_descriptor_set(6, *ambient);
        }
        item.mesh->bind(commands);
        item.mesh->draw(commands, item.submesh);
        ++draw_calls;
    }
    draw_mosaic_opaque(commands, frame_index);
}

GameRenderer::GameRenderer() : impl_(std::make_unique<Impl>()) {}
GameRenderer::~GameRenderer() = default;

bool GameRenderer::initialize(rhi::Device& device, const std::filesystem::path& shader_directory,
                              const GameWorld& world, const CookedScenePlan* cooked, std::string* error) {
    Impl& impl = *impl_;
    impl.device = &device;
    impl.world = &world;
    impl.shader_directory = shader_directory;

    if (!impl.create_static_resources(error)) {
        return false;
    }
    impl.uploader = std::make_unique<renderer::AssetUploader>(device);

    impl.items.clear();
    const SceneDefinition& scene = world.scene();
    for (usize entity = 0; entity < scene.entities.size(); ++entity) {
        const SceneEntity& entry = scene.entities[entity];
        if (!entry.mesh.empty()) {
            if (const asset::Model* model = world.model(entry.mesh); model != nullptr) {
                impl.add_model_items(entry.mesh, *model, entity);
            }
        }
    }
    impl.add_procedural_items();
    impl.add_character_items();
    impl.cooked_item_start = impl.items.size();
    if (cooked != nullptr && cooked->active) {
        std::string cooked_error;
        if (!impl.apply_cooked_plan(*cooked, &cooked_error)) {
            if (error != nullptr) {
                *error = "cooked plan failed: " + cooked_error;
            }
            return false;
        }
    }
    if (impl.items.empty()) {
        if (error != nullptr) {
            *error = "the scene produced no draw items";
        }
        return false;
    }

    if (!impl.build_graph(std::max(1u, device.width()), std::max(1u, device.height()), error)) {
        return false;
    }
    WHALE_LOG_INFO("game.render", "renderer ready: {} draw item(s), {} cooked", impl.items.size(),
                 impl.cooked_draws);
    return true;
}

void GameRenderer::destroy() {
    Impl& impl = *impl_;
    if (impl.device != nullptr) {
        impl.device->wait_idle();
    }
    // The frame graph and source resources can go immediately; cooked objects
    // are only destroyed after wait_idle() and a final retire_all().
    impl.graph.reset();
    impl.destroy_mosaic_resources();
    impl.sky.destroy();
    impl.tonemap = renderer::TonemapPass{};
    impl.bloom = renderer::BloomPass{};
    impl.bloom_ready = false;
    impl.shadow_pipelines.clear();
    impl.shaders.reset();
    impl.items.clear();
    impl.meshes.clear();
    impl.cooked_meshes.clear();
    impl.cooked_textures.clear();
    if (impl.uploader != nullptr) {
        impl.uploader->retire_all();
        impl.uploader.reset();
    }
    impl.pending_cooked.reset();
    impl.cooked_draws = 0;
    impl.cooked_generation = 0;
    impl.cooked_item_start = 0;
    impl.frames = {};
    impl.ibl_set.reset();
    impl.ibl = renderer::IblTextures{};
    impl.shadow_texture.reset();
    impl.exposure_texture.reset();
    impl.black_bloom.reset();
    impl.raw_shadow_sampler.reset();
    impl.shadow_sampler.reset();
    // Set-3 bindings 4/5: the game renderer always binds the white/zero fallback.
    impl.cloud_shadow_fallback.destroy();
    impl.lut_sampler.reset();
    impl.ibl_sampler.reset();
    impl.material_sampler.reset();
    if (impl.ambient_volumes != nullptr) {
        impl.ambient_volumes->destroy();
        impl.ambient_volumes.reset();
    }
    impl.unused_layout5.reset();
    impl.unused_layout4.reset();
    impl.shadow_layout.reset();
    impl.shadow_depth_layout.reset();
    impl.ibl_layout.reset();
    impl.material_layout.reset();
    impl.camera_layout.reset();
    impl.textures.clear();
    impl.texture_cache.clear();
    impl.white_srgb = nullptr;
    impl.flat_normal = nullptr;
    impl.default_orm = nullptr;
    impl.black_emissive = nullptr;
    impl.device = nullptr;
    impl.world = nullptr;
    impl.graph_width = 0;
    impl.graph_height = 0;
}

bool GameRenderer::render(rhi::CommandList& commands, const renderer::Camera& camera,
                          const MosaicDrawPlan* mosaic) {
    Impl& impl = *impl_;
    if (impl.device == nullptr || impl.world == nullptr) {
        return false;
    }
    // This runs after Device::begin_frame(), so the slot fence for the frame
    // that dropped the object has been observed. Release retired GPU objects
    // first, then upload the queued cooked generation, which only queues its
    // own predecessors for a later boundary.
    const u64 frame_index = impl.device->frame_index();
    if (impl.uploader != nullptr) {
        impl.uploader->retire_for_frame(frame_index);
    }
    if (impl.pending_cooked != nullptr) {
        std::shared_ptr<const CookedScenePlan> plan = std::move(impl.pending_cooked);
        impl.pending_cooked.reset();
        std::string apply_error;
        if (!impl.apply_cooked_plan(*plan, &apply_error)) {
            WHALE_LOG_ERROR("game.render", "cooked plan apply failed: {}", apply_error);
        } else {
            WHALE_LOG_INFO("game.content",
                         "applied cooked generation {} at frame {}: {} cooked draw item(s), {} "
                         "pending retirement(s)",
                         plan->generation, frame_index, impl.cooked_draws,
                         impl.uploader != nullptr ? impl.uploader->pending_retirements() : 0);
        }
    }

    const u32 width = std::max(1u, impl.device->width());
    const u32 height = std::max(1u, impl.device->height());
    if (impl.graph == nullptr || width != impl.graph_width || height != impl.graph_height) {
        std::string error;
        if (!impl.build_graph(width, height, &error)) {
            WHALE_LOG_ERROR("game.render", "graph rebuild failed: {}", error);
            return false;
        }
    }
    impl.update_uniforms(camera);
    if (mosaic != nullptr) {
        impl.update_mosaic(*mosaic);
    } else {
        // Keep the pre-Mosaic path byte-identical: no streamed instance draws.
        impl.mosaic_draw_calls = 0;
        impl.mosaic_instance_count = 0;
        impl.mosaic_shadow_casters = 0;
        for (MosaicMeshBucket& bucket : impl.mosaic_buckets) {
            bucket.count = 0;
        }
    }
    impl.graph->set_backbuffer(impl.device->backbuffer());
    impl.graph->execute(commands);
    return true;
}


} // namespace whale::game
