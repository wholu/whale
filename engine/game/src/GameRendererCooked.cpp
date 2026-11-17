// GameRendererCooked.cpp - Cooked-scene plans, model and character items.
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

rhi::Texture* GameRenderer::Impl::texture_for(const asset::Material& material) {
    if (!material.base_color_texture.valid()) {
        return white_srgb;
    }
    const std::string key = material.base_color_texture.path.empty()
                                ? "embedded:" + std::to_string(material.base_color_texture.bytes.size())
                                : material.base_color_texture.path.string();
    const auto found = texture_cache.find(key);
    if (found != texture_cache.end()) {
        return found->second;
    }
    asset::Image image;
    if (!load_ref_image(material.base_color_texture, image) || !image.valid()) {
        WHALE_LOG_WARN("game.render", "base-color texture failed to load for '{}'", key);
        return white_srgb;
    }
    rhi::TextureDesc desc;
    desc.width = image.width;
    desc.height = image.height;
    desc.format = rhi::TextureFormat::Rgba8Srgb;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = "game_base_color";
    rhi::Texture* texture = add_texture(desc, image.pixels.data(), image.pixels.size());
    if (texture != nullptr) {
        texture_cache.emplace(key, texture);
        return texture;
    }
    return white_srgb;
}

renderer::Mesh* GameRenderer::Impl::create_mesh(std::span<const renderer::MeshVertex> vertices,
                                                std::span<const u32> indices,
                                                std::span<const renderer::Submesh> submeshes,
                                                const char* name) {
    auto mesh = std::make_unique<renderer::Mesh>();
    if (!mesh->create(*device, vertices, indices, submeshes)) {
        WHALE_LOG_WARN("game.render", "failed to create mesh '{}'", name);
        return nullptr;
    }
    renderer::Mesh* pointer = mesh.get();
    meshes.emplace(name, std::move(mesh));
    return pointer;
}

renderer::Mesh* GameRenderer::Impl::model_mesh(const std::string& key, const asset::Model& model) {
    const auto found = meshes.find(key);
    if (found != meshes.end()) {
        return found->second.get();
    }
    std::vector<renderer::MeshVertex> vertices;
    vertices.reserve(model.vertices.size());
    for (const asset::MeshVertex& source : model.vertices) {
        vertices.push_back({source.position, source.normal, source.uv, source.tangent, source.joints,
                            source.weights});
    }
    std::vector<renderer::Submesh> submeshes;
    submeshes.reserve(model.submeshes.size());
    for (const asset::Submesh& source : model.submeshes) {
        submeshes.push_back({source.first_index, source.index_count, source.material_index});
    }
    return create_mesh(vertices, model.indices, submeshes, key.c_str());
}

bool GameRenderer::Impl::make_material(GpuItem& item, renderer::MaterialUniforms uniforms,
                                       std::array<const rhi::Texture*, 4> textures) {
    item.uniforms = uniforms;
    item.textures = textures;
    for (auto& material : item.materials) {
        material = std::make_unique<renderer::Material>();
        if (!material->create(*device, *material_layout, uniforms,
                              renderer::MaterialTextures{textures[0], textures[1], textures[2],
                                                         textures[3]},
                              *material_sampler)) {
            return false;
        }
    }
    return true;
}

void GameRenderer::Impl::release_cooked(u64 drop_frame) {
    // Cooked draw items are appended after the source/procedural/character set,
    // so removal is a tail resize. Their materials are owned by the items and
    // must be handed to the uploader before the items are erased.
    if (items.size() > cooked_item_start) {
        for (usize index = cooked_item_start; index < items.size(); ++index) {
            for (auto& material : items[index].materials) {
                if (material != nullptr && uploader != nullptr) {
                    uploader->retire_material(std::move(material), drop_frame);
                }
            }
        }
        items.resize(cooked_item_start);
    }
    if (uploader != nullptr) {
        for (auto& mesh : cooked_meshes) {
            uploader->retire_mesh(std::move(mesh), drop_frame);
        }
        for (auto& texture : cooked_textures) {
            uploader->retire_texture(std::move(texture), drop_frame);
        }
    }
    cooked_meshes.clear();
    cooked_textures.clear();
    // Every source draw becomes visible again. apply_cooked_plan() disables the
    // entities that the new generation covers.
    for (GpuItem& item : items) {
        if (!item.skinned) {
            item.enabled = true;
        }
    }
    cooked_draws = 0;
}

bool GameRenderer::Impl::apply_cooked_plan(const CookedScenePlan& plan, std::string* error) {
    // analogue: refuse a generation that is no longer mounted
    // before touching any draw item. Gate OFF keeps the v1 path untouched.
    if (cooked_unmount_notify_enabled() && lifecycle_subscription != 0 &&
        (!cooked_mounted || plan.generation != mounted_generation)) {
        note_cooked_stale_plan();
        if (error != nullptr) {
            *error = "cooked plan generation is no longer mounted";
        }
        return false;
    }
    if (uploader == nullptr || world == nullptr) {
        if (error != nullptr) {
            *error = "cooked plan applied without a device uploader";
        }
        return false;
    }

    release_cooked(uploader->frame_boundary_drop_frame(device->frame_index()));
    cooked_item_start = items.size();
    cooked_generation = plan.generation;
    if (!plan.active) {
        WHALE_LOG_INFO("game.render",
                     "cooked plan generation {} is inactive; the source glTF draws stay active",
                     plan.generation);
        return true;
    }

    std::map<std::string, renderer::Mesh*> mesh_by_path;
    std::map<std::string, rhi::Texture*> texture_by_material;
    for (const CookedMeshProduct& product : plan.meshes) {
        if (mesh_by_path.contains(product.product_path)) {
            continue;
        }
        std::string upload_error;
        std::unique_ptr<renderer::Mesh> mesh =
            uploader->upload_mesh(product.mesh, product.product_path, &upload_error);
        if (mesh == nullptr) {
            WHALE_LOG_WARN("game.render", "cooked mesh '{}' upload failed: {}", product.product_path,
                         upload_error);
            continue;
        }
        renderer::Mesh* pointer = mesh.get();
        cooked_meshes.push_back(std::move(mesh));
        mesh_by_path.emplace(product.product_path, pointer);
    }
    for (const CookedMaterial& cooked_material : plan.materials) {
        std::string upload_error;
        std::unique_ptr<rhi::Texture> texture =
            uploader->upload_texture(cooked_material.texture, cooked_material.product_path, &upload_error);
        if (texture == nullptr) {
            WHALE_LOG_WARN("game.render", "cooked texture '{}' upload failed: {}", cooked_material.product_path,
                         upload_error);
            continue;
        }
        rhi::Texture* pointer = texture.get();
        cooked_textures.push_back(std::move(texture));
        texture_by_material.emplace(cooked_material.name, pointer);
    }

    const SceneDefinition& scene = world->scene();
    for (const CookedEntityDraw& draw : plan.draws) {
        if (draw.entity >= scene.entities.size() || draw.entity >= world->instances().size() ||
            draw.mesh >= plan.meshes.size()) {
            continue;
        }
        const auto mesh_found = mesh_by_path.find(draw.mesh_product);
        if (mesh_found == mesh_by_path.end()) {
            continue;
        }
        renderer::Mesh* mesh = mesh_found->second;
        const SceneEntity& scene_entity = scene.entities[draw.entity];
        const SceneInstance& instance = world->instances()[draw.entity];
        // Cooking stores glTF model-space vertices, so the source node transform
        // still contributes when both the source model and a cooked product exist.
        const asset::Model* source_model = world->model(scene_entity.mesh);
        Mat4 model_transform = instance.transform;
        if (source_model != nullptr) {
            model_transform = instance.transform * source_model->transform;
        }
        AABB bounds = instance.bounds;
        if (!bounds.is_valid()) {
            const asset::CookedMesh& cooked_mesh = plan.meshes[draw.mesh].mesh;
            bounds = AABB::from_min_max(
                         Vec3{cooked_mesh.bounds_min.x, cooked_mesh.bounds_min.y, cooked_mesh.bounds_min.z},
                         Vec3{cooked_mesh.bounds_max.x, cooked_mesh.bounds_max.y, cooked_mesh.bounds_max.z})
                         .transformed(model_transform);
        }

        rhi::Texture* cooked_base = nullptr;
        if (const CookedMaterial* material = plan.material_for(draw.material); material != nullptr) {
            const auto found = texture_by_material.find(material->name);
            if (found != texture_by_material.end()) {
                cooked_base = found->second;
            }
        }

        const usize items_before = items.size();
        for (const u32 primitive : draw.primitives) {
            if (primitive >= mesh->submesh_count()) {
                continue;
            }
            const renderer::Submesh& range = mesh->submesh(primitive);
            const asset::Material* source =
                source_model != nullptr && range.material_index < source_model->materials.size()
                    ? &source_model->materials[range.material_index]
                    : nullptr;

            renderer::MaterialUniforms uniforms;
            uniforms.model = model_transform;
            uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
            uniforms.prev_model = uniforms.model;
            // Cooked products are mesh + texture only until material products
            // exist; scalar factors still come from the source glTF material.
            uniforms.base_color = {1.0f, 1.0f, 1.0f, 1.0f};
            uniforms.params = {0.0f, 0.55f, 1.0f, 1.0f};
            std::array<const rhi::Texture*, 4> textures = {white_srgb, flat_normal, default_orm,
                                                           black_emissive};
            if (source != nullptr) {
                uniforms.base_color = source->base_color;
                uniforms.emissive = Vec4(source->emissive * source->emissive_strength, 1.0f);
                uniforms.params = {source->metallic, source->roughness, source->normal_scale,
                                   source->occlusion_strength};
                uniforms.alpha_cutoff = source->alpha_cutoff;
            }
            if (cooked_base != nullptr) {
                textures[0] = cooked_base;
            } else if (source != nullptr) {
                textures[0] = texture_for(*source);
            }

            bool alpha_mask = false;
            if (const CookedMaterial* cooked_material = plan.material_for(draw.material);
                cooked_material != nullptr &&
                cooked_material->texture.alpha_mode == asset::TextureAlphaMode::Mask) {
                uniforms.flags |= renderer::MaterialFlagAlphaMask;
                uniforms.alpha_cutoff = static_cast<f32>(cooked_material->texture.alpha_cutoff) / 255.0f;
                alpha_mask = true;
            } else if (source != nullptr && (source->alpha_mode == asset::AlphaMode::Mask ||
                                             source->alpha_mode == asset::AlphaMode::Blend)) {
                uniforms.flags |= renderer::MaterialFlagAlphaMask;
                alpha_mask = true;
            }
            uniforms.flags |= renderer::MaterialFlagDoubleSided;

            GpuItem item;
            item.mesh = mesh;
            item.submesh = primitive;
            item.entity = draw.entity;
            item.dynamic = instance.dynamic;
            item.double_sided = true;
            item.front_face_clockwise = false;
            item.alpha_mask = alpha_mask;
            item.cast_shadow = true;
            item.bounds = bounds;
            if (!make_material(item, uniforms, textures)) {
                WHALE_LOG_WARN("game.render", "cooked material failed for '{}'", scene_entity.name);
                continue;
            }
            items.push_back(std::move(item));
            ++cooked_draws;
        }

        for (usize index = 0; index < cooked_item_start && items.size() > items_before; ++index) {
            if (!items[index].skinned && items[index].entity == draw.entity) {
                items[index].enabled = false;
            }
        }
    }

    WHALE_LOG_INFO("game.render",
                 "cooked generation {}: {} mesh upload(s), {} texture upload(s), {} draw item(s)",
                 plan.generation, mesh_by_path.size(), texture_by_material.size(), cooked_draws);
    return true;
}


// shader-library load, so the unmount broadcast is answered at the cooked-plan
// boundary. The observer runs from CookedContent::close() BEFORE the content
// backend is released, which is the only point where GPU uploads can still be
// retired against a live device. Source draws are left intact and are made
// visible again for every entity the retired plan covered.
void GameRenderer::Impl::on_cooked_lifecycle(const CookedLifecycleEvent& event) {
    if (event.kind == CookedLifecycleKind::Mount) {
        mounted_generation = event.generation;
        cooked_mounted = true;
        return;
    }

    cooked_mounted = false;
    // A queued plan from the unmounted generation must never reach render().
    if (pending_cooked != nullptr) {
        note_cooked_stale_plan();
        pending_cooked.reset();
    }

    const bool has_applied = cooked_draws != 0 || items.size() > cooked_item_start ||
                             !cooked_meshes.empty() || !cooked_textures.empty();
    if (has_applied) {
        const u64 drop_frame = uploader != nullptr && device != nullptr
                                   ? uploader->frame_boundary_drop_frame(device->frame_index())
                                   : 0;
        release_cooked(drop_frame);
        note_cooked_unmount_retirement();
    }
    cooked_generation = 0;
    cooked_item_start = items.size();
}

void GameRenderer::Impl::add_model_items(const std::string& key, const asset::Model& model, usize entity) {
    const renderer::Mesh* mesh = model_mesh(key, model);
    if (mesh == nullptr) {
        return;
    }
    const SceneDefinition& scene = world->scene();
    const SceneEntity& scene_entity = scene.entities[entity];
    const SceneInstance& instance = world->instances()[entity];

    std::vector<u32> primitives = scene_entity.primitives;
    if (primitives.empty()) {
        primitives.push_back(scene_entity.primitive);
    }
    for (const u32 primitive : primitives) {
        if (primitive >= mesh->submesh_count()) {
            continue;
        }
        const renderer::Submesh& range = mesh->submesh(primitive);
        const asset::Material* source =
            range.material_index < model.materials.size() ? &model.materials[range.material_index]
                                                          : nullptr;
        renderer::MaterialUniforms uniforms;
        uniforms.model = instance.transform * model.transform;
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.prev_model = uniforms.model;
        std::array<const rhi::Texture*, 4> textures = {white_srgb, flat_normal, default_orm,
                                                       black_emissive};
        if (source != nullptr) {
            uniforms.base_color = source->base_color;
            uniforms.emissive = Vec4(source->emissive * source->emissive_strength, 1.0f);
            uniforms.params = {source->metallic, source->roughness, source->normal_scale,
                               source->occlusion_strength};
            uniforms.alpha_cutoff = source->alpha_cutoff;
            textures[0] = texture_for(*source);
            if (source->alpha_mode == asset::AlphaMode::Mask ||
                source->alpha_mode == asset::AlphaMode::Blend) {
                uniforms.flags |= renderer::MaterialFlagAlphaMask;
            }
            if (source->emissive_texture.valid()) {
                asset::Image image;
                if (load_ref_image(source->emissive_texture, image) && image.valid()) {
                    rhi::TextureDesc desc;
                    desc.width = image.width;
                    desc.height = image.height;
                    desc.format = rhi::TextureFormat::Rgba8Srgb;
                    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
                    desc.name = "game_emissive";
                    if (rhi::Texture* emissive =
                            add_texture(desc, image.pixels.data(), image.pixels.size());
                        emissive != nullptr) {
                        textures[3] = emissive;
                        uniforms.flags |= renderer::MaterialFlagEmissive;
                    }
                }
            }
        }
        // glTF uses the standard counter-clockwise front face. The sample
        // renderers authored their demo geometry for the engine's flipped
        // convention, so scene glTF items opt into the glTF convention and
        // double-sided shading (the shader flips N on back faces).
        uniforms.flags |= renderer::MaterialFlagDoubleSided;

        GpuItem item;
        item.mesh = mesh;
        item.submesh = primitive;
        item.entity = entity;
        item.dynamic = instance.dynamic;
        item.double_sided = true;
        item.front_face_clockwise = false;
        item.alpha_mask = (uniforms.flags & renderer::MaterialFlagAlphaMask) != 0;
        item.cast_shadow = true;
        item.bounds = instance.bounds;
        if (!make_material(item, uniforms, textures)) {
            WHALE_LOG_WARN("game.render", "failed to create material for '{}'", scene_entity.name);
            continue;
        }
        items.push_back(std::move(item));
    }
}

void GameRenderer::Impl::add_procedural_items() {

    // exactly once before any cooked plan is applied. Subscribe to the paired
    // cooked lifecycle delegate here; with the gate off this is a no-op.
    subscribe_cooked_unmount();
    std::vector<renderer::MeshVertex> plane_vertices;
    std::vector<u32> plane_indices;
    build_plane(plane_vertices, plane_indices, 20.5f, 10.0f);
    std::vector<renderer::MeshVertex> box_vertices;
    std::vector<u32> box_indices;
    build_box(box_vertices, box_indices, 0.5f);
    std::vector<renderer::Submesh> plane_submeshes = {
        {0, static_cast<u32>(plane_indices.size()), 0}};
    std::vector<renderer::Submesh> box_submeshes = {
        {0, static_cast<u32>(box_indices.size()), 0}};
    const renderer::Mesh* plane =
        create_mesh(plane_vertices, plane_indices, plane_submeshes, "procedural_ground");
    const renderer::Mesh* box = create_mesh(box_vertices, box_indices, box_submeshes, "procedural_box");
    if (plane == nullptr || box == nullptr) {
        return;
    }

    const SceneDefinition& scene = world->scene();
    for (usize entity_index = 0; entity_index < scene.entities.size(); ++entity_index) {
        const SceneEntity& entity = scene.entities[entity_index];
        if (entity.mesh.empty() == false) {
            continue;
        }
        const SceneInstance& instance = world->instances()[entity_index];
        const renderer::Mesh* mesh =
            entity.procedural == ProceduralMesh::Ground ? plane
                                                        : (entity.procedural == ProceduralMesh::Box
                                                               ? box
                                                               : nullptr);
        if (mesh == nullptr) {
            continue;
        }
        renderer::MaterialUniforms uniforms;
        uniforms.model = instance.transform;
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.prev_model = uniforms.model;
        uniforms.base_color = entity.color;
        uniforms.params = {0.0f, 0.72f, 1.0f, 1.0f};
        uniforms.flags = 0;
        GpuItem item;
        item.mesh = mesh;
        item.submesh = 0;
        item.entity = entity_index;
        item.dynamic = entity.collider.motion == ColliderMotion::Dynamic;
        item.bounds = instance.bounds;
        if (!make_material(item, uniforms,
                           {white_srgb, flat_normal, default_orm, black_emissive})) {
            continue;
        }
        items.push_back(std::move(item));
    }
}

void GameRenderer::Impl::add_character_items() {
    // Boundary: cooked skeleton/skin/clip products do not exist yet, so both
    // skinned characters always come from the source character.gltf model. The
    // cooked plan deliberately never reaches this function.
    const asset::Model* model = world->character_model();
    if (model == nullptr) {
        return;
    }
    const renderer::Mesh* mesh = model_mesh("character", *model);
    if (mesh == nullptr) {
        return;
    }
    for (u32 submesh = 0; submesh < mesh->submesh_count(); ++submesh) {
        const renderer::Submesh& range = mesh->submesh(submesh);
        const asset::Material* source =
            range.material_index < model->materials.size() ? &model->materials[range.material_index]
                                                           : nullptr;
        for (int who = 0; who < 2; ++who) {
            renderer::MaterialUniforms uniforms;
            uniforms.model = who == 0 ? world->player_model() : world->npc_model();
            uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
            uniforms.prev_model = uniforms.model;
            std::array<const rhi::Texture*, 4> textures = {white_srgb, flat_normal, default_orm,
                                                           black_emissive};
            if (source != nullptr) {
                uniforms.base_color = source->base_color;
                uniforms.emissive = Vec4(source->emissive * source->emissive_strength, 1.0f);
                uniforms.params = {source->metallic, source->roughness, source->normal_scale,
                                   source->occlusion_strength};
                uniforms.alpha_cutoff = source->alpha_cutoff;
                textures[0] = texture_for(*source);
            }
            GpuItem item;
            item.mesh = mesh;
            item.submesh = submesh;
            item.entity = 0;
            item.skinned = true;
            item.npc = who == 1;
            item.double_sided = source != nullptr && source->double_sided;
            item.front_face_clockwise = true;
            item.bounds = AABB::from_center_extents(
                who == 0 ? world->player().position : world->npc().position,
                {1.0f, 1.2f, 1.0f});
            if (!make_material(item, uniforms, textures)) {
                continue;
            }
            items.push_back(std::move(item));
        }
    }
}


} // namespace whale::game
