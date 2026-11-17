#include "PbrDemoScenes.h"

#include "whale/core/Log.h"

#include <cmath>
#include <limits>

namespace whale::pbr_sample {

GhostSweep append_ghost_sweep(const DemoSceneContext& context) {
    GhostSweep ghost;
    ghost.active = context.options.rivet_ghost || context.options.rivet_thin;
    ghost.thin = context.options.rivet_thin;
    ghost.scale = ghost.thin ? Vec3{0.03f, 0.9f, 0.03f} : Vec3{0.55f, 0.55f, 0.22f};
    constexpr f32 kGhostSpeed = 0.075f; // metres per frame, ~10 px/frame at 720p
    // The thin rod moves ~1 internal pixel per frame so a radius-1/2 gather can reach its
    // previous surface; the box keeps the original 10 px/frame.
    ghost.speed = ghost.thin ? 0.015f : kGhostSpeed;
    if (!ghost.active) {
        return ghost;
    }
    ghost.uniforms.model = Mat4::translation({ghost.x, 1.45f, 7.0f}) * Mat4::scale(ghost.scale);
    ghost.uniforms.normal_matrix = renderer::normal_matrix(ghost.uniforms.model);
    ghost.uniforms.prev_model = ghost.uniforms.model;
    ghost.uniforms.base_color = {1.0f, 0.05f, 0.03f, 1.0f};
    ghost.uniforms.emissive = Vec4(3.0f, 0.04f, 0.02f, 1.0f);
    ghost.uniforms.params = {0.0f, 0.65f, 1.0f, 1.0f};
    ghost.uniforms.flags = renderer::MaterialFlagEmissive | renderer::MaterialFlagOcclusion;
    renderer::MaterialTextures textures;
    textures.base_color = context.textures.white_srgb;
    textures.normal = context.textures.flat_normal;
    textures.orm = context.textures.default_orm;
    textures.emissive = context.textures.black_emissive;
    ghost.material = context.builder.add_material(context.material_context, ghost.uniforms, textures, false);
    if (ghost.material == nullptr) {
        ghost.active = false;
        return ghost;
    }
    // Bounds cover the whole sweep so frustum culling never drops the object.
    context.items.push_back({&context.meshes.box, 0, ghost.material, false, false, true, true,
                             AABB::from_min_max({-2.9f, 0.8f, 6.6f}, {2.9f, 2.1f, 7.4f})});
    context.items.back().model = ghost.uniforms.model;
    if (context.strata) {
        context.items.back().strata = context.strata(context.meshes.box_vertices, context.meshes.box_indices,
                                                     context.meshes.box_submeshes);
    }
    ghost.draw_index = static_cast<u32>(context.items.size() - 1);
    return ghost;
}

StrataHzbDemo append_strata_hzb_demo(const DemoSceneContext& context) {
    StrataHzbDemo demo;
    if (!context.options.strata_hzb_demo || !context.strata_enabled) {
        return demo;
    }
    renderer::MaterialUniforms wall_uniforms;
    wall_uniforms.model = Mat4::translation({-1.7f, 1.6f, 8.5f}) * Mat4::scale({2.7f, 2.0f, 0.2f});
    wall_uniforms.normal_matrix = renderer::normal_matrix(wall_uniforms.model);
    wall_uniforms.base_color = {0.16f, 0.18f, 0.24f, 1.0f};
    wall_uniforms.params = {0.0f, 0.62f, 1.0f, 1.0f};
    wall_uniforms.flags = renderer::MaterialFlagOcclusion;
    renderer::MaterialTextures wall_textures;
    wall_textures.base_color = context.textures.white_srgb;
    wall_textures.normal = context.textures.flat_normal;
    wall_textures.orm = context.textures.default_orm;
    wall_textures.emissive = context.textures.black_emissive;
    for (usize slot = 0; slot < demo.wall_materials.size(); ++slot) {
        demo.wall_materials[slot] =
            context.builder.add_material(context.material_context, wall_uniforms, wall_textures, false);
    }
    if (demo.wall_materials[0] == nullptr) {
        return demo;
    }
    // Bounds cover the whole sweep so the wall itself is never frustum-culled.
    context.items.push_back({&context.meshes.box, 0, demo.wall_materials[0], false, false, true, true,
                             AABB::from_min_max({-3.6f, 0.2f, 8.3f}, {4.2f, 3.0f, 8.7f})});
    context.items.back().model = wall_uniforms.model;
    demo.wall_item = static_cast<u32>(context.items.size() - 1);
    demo.wall_uniforms = wall_uniforms;
    demo.active = true;
    // Nine columns x three rows behind the wall. The left columns were covered at the
    // previous frame and are newly visible now; the right ones stay covered, so the census
    // keeps a non-zero "still rejected" count.
    u32 target_count = 0;
    for (u32 row = 0; row < 3u; ++row) {
        for (u32 column = 0; column < 9u; ++column) {
            const f32 x = 0.34f + static_cast<f32>(column) * 0.18f;
            const f32 y = 1.05f + static_cast<f32>(row) * 0.45f;
            renderer::MaterialUniforms uniforms;
            uniforms.model = Mat4::translation({x, y, 5.5f}) * Mat4::scale({0.12f, 0.12f, 0.12f});
            uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
            uniforms.base_color = {0.94f, 0.55f, 0.16f, 1.0f};
            uniforms.params = {0.0f, 0.5f, 1.0f, 1.0f};
            uniforms.flags = renderer::MaterialFlagOcclusion;
            renderer::MaterialTextures textures;
            textures.base_color = context.textures.white_srgb;
            textures.normal = context.textures.flat_normal;
            textures.orm = context.textures.default_orm;
            textures.emissive = context.textures.black_emissive;
            if (auto* material =
                    context.builder.add_material(context.material_context, uniforms, textures, false)) {
                context.items.push_back({&context.meshes.box, 0, material, false, false, true, true,
                                         AABB::from_center_extents({x, y, 5.5f}, {0.14f, 0.14f, 0.1f})});
                context.items.back().model = uniforms.model;
                if (context.strata) {
                    context.items.back().strata =
                        context.strata(context.meshes.box_vertices, context.meshes.box_indices,
                                       context.meshes.box_submeshes);
                }
                ++target_count;
            }
        }
    }
    WHALE_LOG_INFO("strata", "HZB repair demo: moving wall + {} target boxes", target_count);
    return demo;
}

void append_color_chart(const DemoSceneContext& context) {
    const std::span<const renderer::color::ColorChartPatch> patches = renderer::color::color_chart_patches();
    u32 chart_added = 0;
    for (u32 index = 0; index < renderer::color::kColorChartPatchCount; ++index) {
        const u32 column = index % 6u;
        const u32 row = index / 6u;
        const f32 x = (static_cast<f32>(column) - 2.5f) * kColorChartSpacing;
        const f32 y = (1.5f - static_cast<f32>(row)) * kColorChartSpacing;

        renderer::MaterialUniforms uniforms;
        uniforms.model = Mat4::translation({x, y, 0.0f});
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.base_color = {0.0f, 0.0f, 0.0f, 1.0f};
        uniforms.emissive = Vec4(patches[index].linear, 1.0f);
        uniforms.params = {0.0f, 1.0f, 1.0f, 1.0f};
        uniforms.flags = renderer::MaterialFlagEmissive | renderer::MaterialFlagDoubleSided;
        renderer::MaterialTextures textures;
        textures.base_color = context.textures.white_srgb;
        textures.normal = context.textures.flat_normal;
        textures.orm = context.textures.default_orm;
        textures.emissive = context.textures.white_srgb;
        if (auto* material =
                context.builder.add_material(context.material_context, uniforms, textures, true)) {
            context.items.push_back(
                {&context.meshes.chart, 0, material, true, false, false, false,
                 AABB::from_center_extents(
                     {x, y, 0.0f}, {kColorChartPatchSize * 0.5f, kColorChartPatchSize * 0.5f, 0.01f})});
            context.items.back().model = uniforms.model;
            ++chart_added;
        }
    }
    WHALE_LOG_INFO("app", "colour chart: {}/{} patches drawn", chart_added,
                   renderer::color::kColorChartPatchCount);
}

// The M14 courtyard: one draw per glTF submesh. `courtyard_look` keeps the hero look-dev
// response corrections; with it the ground slab is also excluded as a caster.
void append_courtyard(const DemoSceneContext& context, bool courtyard_look) {
    asset::Model courtyard_model;
    std::string error;
    if (asset::load_gltf(context.paths.directory / "demo" / "courtyard.gltf", courtyard_model, &error)) {
        std::vector<renderer::MeshVertex> vertices;
        vertices.reserve(courtyard_model.vertices.size());
        for (const asset::MeshVertex& source : courtyard_model.vertices) {
            vertices.push_back(
                {source.position, source.normal, source.uv, source.tangent, source.joints, source.weights});
        }
        if (courtyard_look) {
            // The demo glTF authors the stone floor and brick walls with their face
            // normals pointing away from the courtyard interior (the floor top points
            // down and the wall inner faces point out). The accent trim is authored
            // correctly, so flip only the two stone materials. Fixing this here keeps the
            // read-only asset untouched and leaves the toon scene byte-identical.
            std::vector<bool> flip_normal(vertices.size(), false);
            for (const asset::Submesh& submesh : courtyard_model.submeshes) {
                if (submesh.material_index > 1u) {
                    continue;
                }
                for (u32 index = 0; index < submesh.index_count; ++index) {
                    const u32 vertex_index = courtyard_model.indices[submesh.first_index + index];
                    if (vertex_index < flip_normal.size()) {
                        flip_normal[vertex_index] = true;
                    }
                }
            }
            for (usize index = 0; index < vertices.size(); ++index) {
                if (flip_normal[index]) {
                    vertices[index].normal = -vertices[index].normal;
                }
            }
        }
        std::vector<renderer::Submesh> submeshes;
        submeshes.reserve(courtyard_model.submeshes.size());
        for (const asset::Submesh& source : courtyard_model.submeshes) {
            submeshes.push_back({source.first_index, source.index_count, source.material_index});
        }
        // Per-submesh bounds: the Glint probe trace uses one box per draw, so sharing the
        // whole-model bounds would make every wall/prop look like the same huge box.
        std::vector<AABB> submesh_bounds(submeshes.size());
        const Mat4 submesh_placement = courtyard_model.transform;
        for (usize submesh_index = 0; submesh_index < submeshes.size(); ++submesh_index) {
            const renderer::Submesh& range = submeshes[submesh_index];
            AABB bounds;
            for (u32 index = 0; index < range.index_count; ++index) {
                const u32 vertex_index = courtyard_model.indices[range.first_index + index];
                if (vertex_index < courtyard_model.vertices.size()) {
                    bounds.expand(courtyard_model.vertices[vertex_index].position);
                }
            }
            submesh_bounds[submesh_index] = bounds.transformed(submesh_placement);
        }
        renderer::Mesh* courtyard_mesh =
            context.builder.add_mesh(context.device, vertices, courtyard_model.indices, submeshes);
        if (courtyard_mesh != nullptr) {
            const Mat4 placement = courtyard_model.transform;
            for (u32 submesh_index = 0; submesh_index < courtyard_mesh->submesh_count(); ++submesh_index) {
                const renderer::Submesh& range = courtyard_mesh->submesh(submesh_index);
                const asset::Material* source = range.material_index < courtyard_model.materials.size()
                                                    ? &courtyard_model.materials[range.material_index]
                                                    : nullptr;
                renderer::MaterialUniforms uniforms;
                uniforms.model = placement;
                uniforms.normal_matrix = renderer::normal_matrix(placement);
                uniforms.prev_model = placement;
                renderer::MaterialTextures textures;
                textures.base_color = context.textures.white_srgb;
                textures.normal = context.textures.flat_normal;
                textures.orm = context.textures.default_orm;
                textures.emissive = context.textures.black_emissive;
                bool double_sided = false;
                if (source != nullptr) {
                    uniforms.base_color = source->base_color;
                    uniforms.emissive = Vec4(source->emissive * source->emissive_strength, 1.0f);
                    uniforms.params = {source->metallic, source->roughness, source->normal_scale,
                                       source->occlusion_strength};
                    if (courtyard_look) {
                        // Look-dev guard for the hero courtyard: the asset is authored as
                        // non-metal stone (metallic 0/0.05), but a near-metal dark material
                        // would read as flat black under the sky IBL. Keep the base-color
                        // texture and replace only an implausible metallic response.
                        const f32 albedo_luminance = 0.2126f * source->base_color.x +
                                                     0.7152f * source->base_color.y +
                                                     0.0722f * source->base_color.z;
                        const bool dark_metal = source->metallic > 0.5f && albedo_luminance < 0.35f;
                        if (dark_metal) {
                            uniforms.base_color = Vec4(0.78f, 0.74f, 0.67f, source->base_color.w);
                        }
                        uniforms.params.x = dark_metal ? 0.0f : std::min(source->metallic, 0.05f);
                        uniforms.params.y = std::clamp(source->roughness, 0.55f, 0.75f);
                    }
                    uniforms.alpha_cutoff = source->alpha_cutoff;
                    double_sided = source->double_sided;
                    if (double_sided) {
                        uniforms.flags |= renderer::MaterialFlagDoubleSided;
                    }
                    if (source->alpha_mode == asset::AlphaMode::Mask) {
                        uniforms.flags |= renderer::MaterialFlagAlphaMask;
                    }
                    asset::Image image;
                    if (load_ref_image(source->base_color_texture, image) && image.valid()) {
                        if (auto* texture =
                                make_image_texture(context.device, context.texture_store, image,
                                                   rhi::TextureFormat::Rgba8Srgb, "courtyard_base")) {
                            textures.base_color = texture;
                        }
                    }
                }
                if (auto* material = context.builder.add_material(context.material_context, uniforms,
                                                                  textures, double_sided)) {
                    // The PBR courtyard uses the ground slab as a receiver only; letting
                    // the 40 m plane write the shadow map adds self-shadow acne. The toon
                    // path keeps every caster to preserve its output.
                    const bool cast_shadow = !courtyard_look || submesh_index != 0;
                    context.items.push_back({courtyard_mesh, submesh_index, material, double_sided, false,
                                             cast_shadow, true, submesh_bounds[submesh_index]});
                    context.items.back().albedo =
                        Vec3(uniforms.base_color.x, uniforms.base_color.y, uniforms.base_color.z);
                    context.items.back().model = uniforms.model;
                    // One culler per submesh: the cluster cut filters by material index, and a
                    // shared instance would only keep the last material's clusters.
                    context.items.back().strata = context.strata_hint(vertices, courtyard_model.indices,
                                                                      submeshes, courtyard_model.skinned);
                }
            }
            WHALE_LOG_INFO("app", "courtyard: {} submesh(es), {} triangles", courtyard_mesh->submesh_count(),
                           courtyard_model.indices.size() / 3);
        }
    } else {
        WHALE_LOG_WARN("app", "failed to load '{}': {}",
                       (context.paths.directory / "demo" / "courtyard.gltf").string(), error);
    }
}

// The Lamina-lite studio: neutral floor plus four layered spheres. The layered records land in
// `library`; the caller uploads it once for the deferred lighting pass.
void append_lamina_scene(const DemoSceneContext& context, renderer::LayeredMaterialLibrary& library) {
    renderer::MaterialUniforms floor_uniforms;
    floor_uniforms.model = Mat4::identity();
    floor_uniforms.normal_matrix = renderer::normal_matrix(floor_uniforms.model);
    floor_uniforms.base_color = {0.20f, 0.21f, 0.23f, 1.0f};
    floor_uniforms.params = {0.0f, 0.62f, 1.0f, 1.0f};
    floor_uniforms.flags = renderer::MaterialFlagOcclusion;
    renderer::MaterialTextures floor_textures;
    floor_textures.base_color = context.textures.white_srgb;
    floor_textures.normal = context.textures.flat_normal;
    floor_textures.orm = context.textures.default_orm;
    floor_textures.emissive = context.textures.black_emissive;
    if (auto* material =
            context.builder.add_material(context.material_context, floor_uniforms, floor_textures, false)) {
        context.items.push_back({&context.meshes.plane, 0, material, false, false, true, true,
                                 AABB::from_min_max({-30.0f, -0.01f, -30.0f}, {30.0f, 0.01f, 30.0f})});
        context.items.back().model = floor_uniforms.model;
        context.items.back().albedo = Vec3(0.20f, 0.21f, 0.23f);
    }

    const auto add_layered_sphere = [&](const Vec3& position, f32 radius,
                                        const renderer::LayeredMaterial& layered) {
        const u32 id = library.add(layered);
        if (id == 0) {
            WHALE_LOG_WARN("app", "layered material library is full; sphere at ({}, {}, {}) skipped",
                           position.x, position.y, position.z);
            return;
        }
        const Mat4 model = Mat4::translation(position) * Mat4::scale(Vec3(radius, radius, radius));
        renderer::MaterialUniforms uniforms;
        uniforms.model = model;
        uniforms.normal_matrix = renderer::normal_matrix(model);
        uniforms.prev_model = model;
        uniforms.base_color = Vec4(layered.slabs[0].base_color, 1.0f);
        uniforms.params = {layered.slabs[0].metallic, layered.slabs[0].roughness, 1.0f, 1.0f};
        uniforms.flags = renderer::MaterialFlagOcclusion;
        if (layered.coverage_mask) {
            uniforms.flags |= renderer::MaterialFlagLayeredCoverageMask;
        }
        uniforms.layered_index = static_cast<f32>(id);
        renderer::MaterialTextures textures;
        textures.base_color = context.textures.white_srgb;
        textures.normal = context.textures.flat_normal;
        textures.orm = context.textures.default_orm;
        textures.emissive = context.textures.black_emissive;
        if (auto* material =
                context.builder.add_material(context.material_context, uniforms, textures, false)) {
            context.items.push_back({&context.meshes.sphere, 0, material, false, false, true, true,
                                     AABB::from_center_extents(position, Vec3(radius * 0.55f))});
            context.items.back().model = uniforms.model;
            context.items.back().albedo = layered.slabs[0].base_color;
        }
    };

    const u32 closure_limit = std::clamp(context.options.lamina_layers, 1u, 4u);
    u32 authored_closures = 0;
    const auto add_closure_sphere = [&](const Vec3& position, f32 radius,
                                        material::ClosureMaterial closure_material) {
        closure_material.closure_count = std::min(closure_material.closure_count, closure_limit);
        authored_closures += closure_material.closure_count;
        const u32 id = library.add(closure_material);
        if (id == 0) {
            WHALE_LOG_WARN("app", "closure material library is full; sphere at ({}, {}, {}) skipped",
                           position.x, position.y, position.z);
            return;
        }
        const Mat4 model = Mat4::translation(position) * Mat4::scale(Vec3(radius, radius, radius));
        renderer::MaterialUniforms uniforms;
        uniforms.model = model;
        uniforms.normal_matrix = renderer::normal_matrix(model);
        uniforms.prev_model = model;
        uniforms.base_color = Vec4(closure_material.closures[0].base_color, 1.0f);
        uniforms.params = {closure_material.closures[0].metallic, closure_material.closures[0].roughness,
                           1.0f, 1.0f};
        uniforms.flags = renderer::MaterialFlagOcclusion;
        if (closure_material.coverage_mask) {
            uniforms.flags |= renderer::MaterialFlagLayeredCoverageMask;
        }
        uniforms.layered_index = static_cast<f32>(id);
        renderer::MaterialTextures textures;
        textures.base_color = context.textures.white_srgb;
        textures.normal = context.textures.flat_normal;
        textures.orm = context.textures.default_orm;
        textures.emissive = context.textures.black_emissive;
        if (auto* material =
                context.builder.add_material(context.material_context, uniforms, textures, false)) {
            context.items.push_back({&context.meshes.sphere, 0, material, false, false, true, true,
                                     AABB::from_center_extents(position, Vec3(radius * 0.55f))});
            context.items.back().model = uniforms.model;
            context.items.back().albedo = closure_material.closures[0].base_color;
        }
    };

    if (context.options.lamina_closures) {
        // Closure form: four spheres whose materials are up to four weighted BSDF closures.
        // `--lamina-layers N` clips the authored sets so the capture can report the cost of
        // the 1..4 closure cases from the same scene.
        {
            // Opaque metal: diffuse base + gold specular + clearcoat + custom sheen.
            material::ClosureMaterial material;
            material.closure_count = 4;
            material.closures[0].type = material::ClosureType::Diffuse;
            material.closures[0].weight = 0.15f;
            material.closures[0].base_color = {0.45f, 0.10f, 0.07f};
            material.closures[0].roughness = 0.55f;
            material.closures[1].type = material::ClosureType::Specular;
            material.closures[1].weight = 0.55f;
            material.closures[1].base_color = {0.95f, 0.72f, 0.30f};
            material.closures[1].metallic = 1.0f;
            material.closures[1].roughness = 0.20f;
            material.closures[2].type = material::ClosureType::Clearcoat;
            material.closures[2].weight = 0.20f;
            material.closures[2].ior = 1.5f;
            material.closures[2].roughness = 0.06f;
            material.closures[3].type = material::ClosureType::Custom;
            material.closures[3].weight = 0.10f;
            material.closures[3].f0 = {0.35f, 0.18f, 0.06f};
            material.closures[3].roughness = 0.40f;
            add_closure_sphere({-3.30f, 1.00f, 0.0f}, 0.75f, material);
        }
        {
            // Thin dielectric: transmission + dielectric specular + clearcoat.
            material::ClosureMaterial material;
            material.closure_count = 3;
            material.closures[0].type = material::ClosureType::Transmission;
            material.closures[0].weight = 0.60f;
            material.closures[0].base_color = {0.38f, 0.72f, 0.92f};
            material.closures[0].ior = 1.45f;
            material.closures[0].thickness = 0.18f;
            material.closures[0].roughness = 0.18f;
            material.closures[1].type = material::ClosureType::Specular;
            material.closures[1].weight = 0.30f;
            material.closures[1].base_color = {0.88f, 0.92f, 0.98f};
            material.closures[1].metallic = 0.0f;
            material.closures[1].ior = 1.45f;
            material.closures[1].roughness = 0.04f;
            material.closures[2].type = material::ClosureType::Clearcoat;
            material.closures[2].weight = 0.10f;
            material.closures[2].ior = 1.5f;
            material.closures[2].roughness = 0.08f;
            add_closure_sphere({-1.10f, 1.00f, 0.0f}, 0.75f, material);
        }
        {
            // Spatial coverage mask: the GBuffer alpha masks every closure above the base.
            material::ClosureMaterial material;
            material.closure_count = 3;
            material.coverage_mask = true;
            material.closures[0].type = material::ClosureType::Diffuse;
            material.closures[0].weight = 0.55f;
            material.closures[0].base_color = {0.15f, 0.18f, 0.22f};
            material.closures[0].roughness = 0.50f;
            material.closures[1].type = material::ClosureType::Specular;
            material.closures[1].weight = 0.30f;
            material.closures[1].base_color = {0.85f, 0.35f, 0.12f};
            material.closures[1].metallic = 0.85f;
            material.closures[1].roughness = 0.22f;
            material.closures[1].layer_mask = 1.0f;
            material.closures[2].type = material::ClosureType::Clearcoat;
            material.closures[2].weight = 0.15f;
            material.closures[2].ior = 1.5f;
            material.closures[2].layer_mask = 1.0f;
            add_closure_sphere({1.10f, 1.00f, 0.0f}, 0.75f, material);
        }
        {
            // Custom fabric: diffuse + authored-F0 custom lobe + coat.
            material::ClosureMaterial material;
            material.closure_count = 3;
            material.closures[0].type = material::ClosureType::Diffuse;
            material.closures[0].weight = 0.50f;
            material.closures[0].base_color = {0.62f, 0.14f, 0.16f};
            material.closures[0].roughness = 0.70f;
            material.closures[1].type = material::ClosureType::Custom;
            material.closures[1].weight = 0.35f;
            material.closures[1].f0 = {0.22f, 0.12f, 0.10f};
            material.closures[1].roughness = 0.85f;
            material.closures[2].type = material::ClosureType::Clearcoat;
            material.closures[2].weight = 0.15f;
            material.closures[2].ior = 1.5f;
            material.closures[2].roughness = 0.35f;
            add_closure_sphere({3.30f, 1.00f, 0.0f}, 0.75f, material);
        }
        WHALE_LOG_INFO("app", "lamina closures: {} material(s), {} authored closure(s), limit {}",
                       library.count(), authored_closures, closure_limit);
    } else {
        {
            // 3 layers: metal base, gold mid layer, clear dielectric coat.
            renderer::LayeredMaterial material;
            material.slab_count = 3;
            material.slabs[0].base_color = {0.55f, 0.12f, 0.08f};
            material.slabs[0].metallic = 1.0f;
            material.slabs[0].roughness = 0.28f;
            material.slabs[1].base_color = {0.95f, 0.72f, 0.30f};
            material.slabs[1].metallic = 1.0f;
            material.slabs[1].roughness = 0.15f;
            material.slabs[1].coverage = 0.65f;
            material.slabs[1].blend = renderer::SlabBlendMode::LinearBlend;
            material.slabs[2].base_color = {0.90f, 0.95f, 1.00f};
            material.slabs[2].metallic = 0.0f;
            material.slabs[2].roughness = 0.05f;
            material.slabs[2].coverage = 0.45f;
            material.slabs[2].blend = renderer::SlabBlendMode::LinearBlend;
            add_layered_sphere({-3.30f, 1.00f, 0.0f}, 0.75f, material);
        }
        {
            // Thin film: 420 nm dielectric film over a dark metal.
            renderer::LayeredMaterial material;
            material.slab_count = 2;
            material.slabs[0].base_color = {0.08f, 0.09f, 0.12f};
            material.slabs[0].metallic = 1.0f;
            material.slabs[0].roughness = 0.18f;
            material.slabs[1].base_color = {1.0f, 1.0f, 1.0f};
            material.slabs[1].coverage = 1.0f;
            material.slabs[1].roughness = 0.06f;
            material.slabs[1].thin_film_nm = 420.0f;
            material.slabs[1].thin_film_ior = 1.45f;
            material.slabs[1].blend = renderer::SlabBlendMode::ThinFilm;
            add_layered_sphere({-1.10f, 1.00f, 0.0f}, 0.75f, material);
        }
        {
            // Coverage mask: a copper coat with a 3x3 checker mask from the GBuffer alpha.
            renderer::LayeredMaterial material;
            material.slab_count = 2;
            material.coverage_mask = true;
            material.slabs[0].base_color = {0.15f, 0.18f, 0.22f};
            material.slabs[0].metallic = 0.20f;
            material.slabs[0].roughness = 0.50f;
            material.slabs[1].base_color = {0.85f, 0.35f, 0.12f};
            material.slabs[1].metallic = 0.80f;
            material.slabs[1].roughness = 0.22f;
            material.slabs[1].coverage = 1.0f;
            material.slabs[1].blend = renderer::SlabBlendMode::LinearBlend;
            add_layered_sphere({1.10f, 1.00f, 0.0f}, 0.75f, material);
        }
        {
            // Additive fuzz stack: warm emissive layer plus a red cloth sheen.
            renderer::LayeredMaterial material;
            material.slab_count = 3;
            material.slabs[0].base_color = {0.20f, 0.25f, 0.32f};
            material.slabs[0].metallic = 0.10f;
            material.slabs[0].roughness = 0.45f;
            material.slabs[1].base_color = {0.95f, 0.55f, 0.20f};
            material.slabs[1].metallic = 0.60f;
            material.slabs[1].roughness = 0.30f;
            material.slabs[1].coverage = 0.60f;
            material.slabs[1].emissive = {0.02f, 0.01f, 0.0f};
            material.slabs[1].blend = renderer::SlabBlendMode::Add;
            material.slabs[2].base_color = {0.90f, 0.20f, 0.25f};
            material.slabs[2].roughness = 0.70f;
            material.slabs[2].coverage = 0.50f;
            material.slabs[2].fuzz = 0.80f;
            material.slabs[2].fuzz_color = {0.95f, 0.75f, 0.70f};
            material.slabs[2].fuzz_roughness = 0.75f;
            material.slabs[2].blend = renderer::SlabBlendMode::Add;
            add_layered_sphere({3.30f, 1.00f, 0.0f}, 0.75f, material);
        }
    }
    WHALE_LOG_INFO("app", "lamina: {} layered material(s)", library.count());
}

// The optional 1M-triangle Strata stress mesh (708^2 * 2 triangles).
void append_strata_stress_mesh(const DemoSceneContext& context, const rhi::Texture* checker) {
    constexpr u32 kResolution = 708; // 708^2 * 2 = 1,002,528 triangles
    constexpr f32 kHalfExtent = 10.0f;
    std::vector<renderer::MeshVertex> vertices;
    std::vector<u32> indices;
    vertices.reserve(static_cast<usize>(kResolution + 1) * (kResolution + 1));
    indices.reserve(static_cast<usize>(kResolution) * kResolution * 6);
    const f32 step = (2.0f * kHalfExtent) / static_cast<f32>(kResolution);
    for (u32 z = 0; z <= kResolution; ++z) {
        for (u32 x = 0; x <= kResolution; ++x) {
            renderer::MeshVertex vertex;
            vertex.position = {-kHalfExtent + static_cast<f32>(x) * step, 0.02f,
                               -kHalfExtent + static_cast<f32>(z) * step};
            vertex.normal = {0.0f, 1.0f, 0.0f};
            vertex.uv = {static_cast<f32>(x) / kResolution, static_cast<f32>(z) / kResolution};
            vertices.push_back(vertex);
        }
    }
    const u32 stride = kResolution + 1;
    for (u32 z = 0; z < kResolution; ++z) {
        for (u32 x = 0; x < kResolution; ++x) {
            const u32 v0 = z * stride + x;
            const u32 v1 = v0 + 1;
            const u32 v2 = v0 + stride;
            const u32 v3 = v2 + 1;
            indices.insert(indices.end(), {v0, v2, v1, v1, v2, v3});
        }
    }
    const std::vector<renderer::Submesh> synthetic_submesh = {{0, static_cast<u32>(indices.size()), 0}};
    if (renderer::Mesh* synthetic_mesh =
            context.builder.add_mesh(context.device, vertices, indices, synthetic_submesh)) {
        renderer::MaterialUniforms uniforms;
        uniforms.model = Mat4::identity();
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.base_color = {0.72f, 0.74f, 0.78f, 1.0f};
        uniforms.params = {0.0f, 0.72f, 1.0f, 1.0f};
        renderer::MaterialTextures textures;
        textures.base_color = checker != nullptr ? checker : context.textures.white_srgb;
        textures.normal = context.textures.flat_normal;
        textures.orm = context.textures.default_orm;
        textures.emissive = context.textures.black_emissive;
        if (auto* material =
                context.builder.add_material(context.material_context, uniforms, textures, false)) {
            context.items.push_back(
                {synthetic_mesh, 0, material, false, false, true, true,
                 AABB::from_min_max({-kHalfExtent, -0.1f, -kHalfExtent}, {kHalfExtent, 0.1f, kHalfExtent})});
            context.items.back().model = uniforms.model;
            context.items.back().strata = context.strata(vertices, indices, synthetic_submesh);
            WHALE_LOG_INFO(
                "app", "Strata synthetic mesh: {} triangles, {} clusters", indices.size() / 3,
                context.items.back().strata != nullptr ? context.items.back().strata->cluster_count() : 0u);
        }
    }
}

void update_ghost_sweep(GhostSweep& ghost, u64 rendered_frames, std::vector<DrawItem>& items) {
    if (!ghost.active || ghost.material == nullptr) {
        return;
    }
    // Constant-speed triangle sweep across the camera. prev_model carries the
    // previous position, so the velocity buffer is exact for the moving box.
    constexpr f32 kGhostTravel = 2.2f; // half-width of the sweep
    ghost.previous_x = ghost.x;
    const f32 travel = std::fmod(static_cast<f32>(rendered_frames) * ghost.speed, kGhostTravel * 2.0f);
    ghost.x = -kGhostTravel + (travel <= kGhostTravel ? travel : 2.0f * kGhostTravel - travel);
    const Mat4 scale = Mat4::scale(ghost.scale);
    ghost.uniforms.model = Mat4::translation({ghost.x, 1.45f, 7.0f}) * scale;
    ghost.uniforms.normal_matrix = renderer::normal_matrix(ghost.uniforms.model);
    // The thin rod deliberately reports zero velocity (thin-geometry velocity
    // dropout): reprojection lands on the background it just left, so only a
    // dilated previous surface can recover its history. The box keeps exact
    // velocity so the existing ghost gate is unchanged.
    ghost.uniforms.prev_model =
        ghost.thin ? ghost.uniforms.model : Mat4::translation({ghost.previous_x, 1.45f, 7.0f}) * scale;
    (void)ghost.material->update(ghost.uniforms);
    if (ghost.draw_index >= items.size()) {
        return;
    }
    DrawItem& item = items[ghost.draw_index];
    item.model = ghost.uniforms.model;
    item.bounds = AABB::from_center_extents({ghost.x, 1.45f, 7.0f}, {0.8f, 0.8f, 0.5f});
}

void update_strata_hzb_demo(StrataHzbDemo& demo, u64 rendered_frames, const rhi::Device& device,
                            std::vector<DrawItem>& items) {
    if (!demo.active) {
        return;
    }
    renderer::Material* wall_material = demo.wall_materials[device.frame_index() % device.frames_in_flight()];
    if (wall_material == nullptr || demo.wall_item >= items.size()) {
        return;
    }
    // Deterministic sweep: 0.5 units per rendered frame. At f=7 the wall's left
    // edge is at x=0.18; at f=8 it is at x=0.68, so the boxes in between are the
    // exactly-newly-visible set the repair pass has to restore.
    const f32 wall_x = -1.7f + 0.5f * static_cast<f32>(rendered_frames);
    const Mat4 wall_model = Mat4::translation({wall_x, 1.6f, 8.5f}) * Mat4::scale({2.7f, 2.0f, 0.2f});
    demo.wall_uniforms.model = wall_model;
    demo.wall_uniforms.normal_matrix = renderer::normal_matrix(wall_model);
    demo.wall_uniforms.prev_model =
        Mat4::translation({demo.previous_wall_x, 1.6f, 8.5f}) * Mat4::scale({2.7f, 2.0f, 0.2f});
    (void)wall_material->update(demo.wall_uniforms);
    items[demo.wall_item].material = wall_material;
    items[demo.wall_item].model = wall_model;
    demo.previous_wall_x = wall_x;
}

} // namespace whale::pbr_sample
