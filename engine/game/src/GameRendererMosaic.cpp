// GameRendererMosaic.cpp - The mosaic draw plan update, buckets and draws.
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

void GameRenderer::Impl::resolve_mosaic_bucket(MosaicMeshBucket& bucket) {
    if (bucket.resolved) {
        return;
    }
    bucket.resolved = true;
    bucket.mesh = mosaic_mesh.get();
    if (bucket.mesh_key.empty() || mosaic_content_root.empty()) {
        return;
    }

    const std::filesystem::path root(mosaic_content_root);
    const auto mesh_found = mosaic_meshes.find(bucket.mesh_key);
    if (mesh_found == mosaic_meshes.end()) {
        asset::CookedMesh cooked;
        std::string error;
        const std::filesystem::path path = root / bucket.mesh_key;
        if (asset::load_cooked_mesh(path, cooked, &error)) {
            std::unique_ptr<renderer::Mesh> mesh =
                renderer::upload_cooked_mesh(*device, cooked, bucket.mesh_key, &error);
            if (mesh != nullptr) {
                mosaic_meshes.emplace(bucket.mesh_key, std::move(mesh));
            } else {
                WHALE_LOG_WARN("game.render", "cooked Mosaic mesh '{}' upload failed: {}",
                             bucket.mesh_key, error);
                mosaic_meshes.emplace(bucket.mesh_key, nullptr);
            }
        } else {
            WHALE_LOG_WARN("game.render", "cooked Mosaic mesh '{}' unavailable: {}",
                         bucket.mesh_key, error);
            mosaic_meshes.emplace(bucket.mesh_key, nullptr);
        }
    }
    if (const auto found = mosaic_meshes.find(bucket.mesh_key);
        found != mosaic_meshes.end() && found->second != nullptr) {
        bucket.mesh = found->second.get();
        if (bucket.primitive >= bucket.mesh->submesh_count()) {
            bucket.primitive = 0;
        }
    }

    if (bucket.material_key.empty()) {
        return;
    }
    const auto texture_found = mosaic_textures.find(bucket.material_key);
    if (texture_found == mosaic_textures.end()) {
        asset::CookedTexture cooked;
        std::string error;
        const std::filesystem::path path =
            root / "materials" / (bucket.material_key + ".ktex");
        if (asset::load_cooked_texture(path, cooked, &error)) {
            std::unique_ptr<rhi::Texture> texture =
                renderer::upload_cooked_texture(*device, cooked, bucket.material_key, &error);
            if (texture != nullptr) {
                mosaic_textures.emplace(bucket.material_key, std::move(texture));
            } else {
                WHALE_LOG_WARN("game.render", "cooked Mosaic material '{}' upload failed: {}",
                             bucket.material_key, error);
                mosaic_textures.emplace(bucket.material_key, nullptr);
            }
        } else {
            WHALE_LOG_WARN("game.render", "cooked Mosaic material '{}' unavailable: {}",
                         bucket.material_key, error);
            mosaic_textures.emplace(bucket.material_key, nullptr);
        }
    }
    if (const auto found = mosaic_textures.find(bucket.material_key);
        found != mosaic_textures.end() && found->second != nullptr) {
        bucket.base_texture = found->second.get();
    }
}

void GameRenderer::Impl::update_mosaic(const MosaicDrawPlan& plan) {
    mosaic_draw_calls = 0;
    mosaic_instance_count = 0;
    mosaic_shadow_casters = 0;
    ++mosaic_bucket_frame;
    for (MosaicMeshBucket& bucket : mosaic_buckets) {
        bucket.count = 0;
    }
    if (mosaic_pipeline == nullptr || mosaic_shadow_pipeline == nullptr ||
        mosaic_mesh == nullptr) {
        return;
    }
    if (mosaic_content_root != plan.content_root) {
        // Content roots are stable for a run. Clearing here only happens when a
        // caller swaps worlds between frames; the renderer is idle at that point.
        mosaic_meshes.clear();
        mosaic_textures.clear();
        mosaic_content_root = plan.content_root;
        for (MosaicMeshBucket& bucket : mosaic_buckets) {
            bucket.resolved = false;
            bucket.mesh = nullptr;
            bucket.base_texture = nullptr;
            bucket.material.reset();
        }
    }
    const usize frame_index = static_cast<usize>(device->frame_index() % kFramesInFlight);
    for (const MosaicDrawBucket& source : plan.buckets) {
        const u32 count = source.instance_count();
        if (count == 0) {
            continue;
        }
        MosaicMeshBucket* bucket = nullptr;
        for (MosaicMeshBucket& candidate : mosaic_buckets) {
            if (candidate.name == source.name && candidate.mesh_key == source.mesh &&
                candidate.material_key == source.material &&
                candidate.primitive == source.primitive) {
                bucket = &candidate;
                break;
            }
        }
        if (bucket == nullptr) {
            mosaic_buckets.emplace_back();
            bucket = &mosaic_buckets.back();
            bucket->name = source.name;
            bucket->mesh_key = source.mesh;
            bucket->material_key = source.material;
            bucket->primitive = source.primitive;
            bucket->base_color = source.base_color;
            bucket->roughness = source.roughness;
            bucket->metallic = source.metallic;
        }
        resolve_mosaic_bucket(*bucket);
        bucket->last_used_frame = mosaic_bucket_frame;
        if (bucket->material == nullptr) {
            renderer::MaterialUniforms uniforms;
            uniforms.model = Mat4::identity();
            uniforms.normal_matrix = Mat4::identity();
            uniforms.prev_model = Mat4::identity();
            uniforms.base_color = bucket->base_texture != nullptr
                                      ? Vec4{1.0f, 1.0f, 1.0f, 1.0f}
                                      : bucket->base_color;
            uniforms.params = {bucket->metallic, bucket->roughness, 1.0f, 1.0f};
            uniforms.flags = 0;
            rhi::Texture* base = bucket->base_texture != nullptr ? bucket->base_texture : white_srgb;
            auto material = std::make_unique<renderer::Material>();
            if (!material->create(*device, *material_layout, uniforms,
                                  renderer::MaterialTextures{base, flat_normal, default_orm,
                                                             black_emissive},
                                  *material_sampler)) {
                WHALE_LOG_WARN("game.render", "Mosaic bucket '{}' material failed", bucket->name);
                continue;
            }
            bucket->material = std::move(material);
        }
        if (count > bucket->capacities[frame_index] || bucket->instances[frame_index] == nullptr) {
            // Keep headroom so a bucket that grows by a few instances does not reallocate every
            // frame; the growth is geometric without a power-of-two overflow.
            u32 capacity = std::max(64u, count);
            if (count < 0x80000000u) {
                capacity = std::max(capacity, count + count / 2u);
            }
            auto buffer = device->create_buffer(nullptr,
                                                static_cast<u64>(capacity) * sizeof(Mat4),
                                                rhi::BufferUsage::DynamicVertex);
            if (buffer == nullptr) {
                WHALE_LOG_WARN("game.render", "Mosaic instance buffer allocation failed");
                continue;
            }
            bucket->instances[frame_index] = std::move(buffer);
            bucket->capacities[frame_index] = capacity;
        }
        mosaic_staging.clear();
        mosaic_staging.reserve(count);
        for (const u32 index : source.instances) {
            if (index < plan.instances.size()) {
                mosaic_staging.push_back(plan.instances[index].transform);
            }
        }
        const usize written = mosaic_staging.size();
        if (written == 0 ||
            !bucket->instances[frame_index]->write(mosaic_staging.data(),
                                                   static_cast<u64>(written) * sizeof(Mat4))) {
            continue;
        }
        bucket->count = static_cast<u32>(written);
        bucket->bounds = source.bounds;
        bucket->cast_shadow = source.cast_shadow;
        mosaic_instance_count += bucket->count;
    }

    // Retire buckets that have not been referenced for a while. Group products are content
    // addressed, so a long traversal visits a new mesh key almost every block; without this the
    // bucket table (and one instance buffer per flight slot) grows for the process lifetime.
    constexpr u64 kBucketRetireFrames = 120;
    mosaic_buckets.erase(
        std::remove_if(mosaic_buckets.begin(), mosaic_buckets.end(),
                       [this](const MosaicMeshBucket& bucket) {
                           return bucket.count == 0 &&
                                  mosaic_bucket_frame - bucket.last_used_frame >
                                      kBucketRetireFrames;
                       }),
        mosaic_buckets.end());

    // Release products no live bucket references. A failed load leaves a null entry, which is
    // also dropped once the key is unreferenced so a later retry is possible.
    std::unordered_set<std::string> live_meshes;
    std::unordered_set<std::string> live_textures;
    for (const MosaicMeshBucket& bucket : mosaic_buckets) {
        if (!bucket.mesh_key.empty()) {
            live_meshes.insert(bucket.mesh_key);
        }
        if (!bucket.material_key.empty()) {
            live_textures.insert(bucket.material_key);
        }
    }
    for (auto it = mosaic_meshes.begin(); it != mosaic_meshes.end();) {
        it = live_meshes.count(it->first) != 0u ? std::next(it) : mosaic_meshes.erase(it);
    }
    for (auto it = mosaic_textures.begin(); it != mosaic_textures.end();) {
        it = live_textures.count(it->first) != 0u ? std::next(it) : mosaic_textures.erase(it);
    }
}

void GameRenderer::Impl::draw_mosaic_opaque(rhi::CommandList& commands, usize frame_index) {
    if (mosaic_pipeline == nullptr || mosaic_mesh == nullptr || ibl_set == nullptr) {
        return;
    }
    for (const MosaicMeshBucket& bucket : mosaic_buckets) {
        if (bucket.count == 0 || bucket.material == nullptr ||
            bucket.instances[frame_index] == nullptr) {
            continue;
        }
        renderer::Mesh* mesh = bucket.mesh != nullptr ? bucket.mesh : mosaic_mesh.get();
        if (mesh == nullptr) {
            continue;
        }
        commands.bind_pipeline(*mosaic_pipeline);
        commands.bind_descriptor_set(0, *frames[frame_index].set);
        commands.bind_descriptor_set(2, *ibl_set);
        commands.bind_descriptor_set(1, bucket.material->descriptor_set());
        commands.bind_descriptor_set(3, *frames[frame_index].shadow_set);
        if (rhi::DescriptorSet* ambient = ambient_volumes->descriptor_set(frame_index)) {
            commands.bind_descriptor_set(6, *ambient);
        }
        mesh->bind(commands);
        commands.bind_vertex_buffer(*bucket.instances[frame_index], 1);
        mesh->draw_instanced(commands, bucket.primitive, bucket.count);
        ++mosaic_draw_calls;
        ++draw_calls;
    }
}


} // namespace whale::game
