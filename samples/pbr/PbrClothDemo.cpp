// C1 cloth cape. The cape is simulated in character model space: its top row is pinned to the
// spine/hips palette and the deformed vertices are uploaded into the existing skinned draw path with an
// identity palette. The synchronous and asynchronous frame paths live together so the demo geometry
// cannot drift between them.

#include "PbrClothDemo.h"

#include "whale/cloth/Cloth.h"
#include "whale/cloth/ClothCharacter.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <span>

namespace whale::pbr_sample {

// Defined below; setup does not need it, the frame paths do.
void set_cloth_proxies(ClothDemo& cloth, const std::vector<Mat4>& palette);

namespace {

// Uploads the solver's current (possibly one frame old) state into the dynamic
// cape mesh and, when enabled, the debug overlay. Shared by the synchronous
// and asynchronous frame paths so the demo geometry stays identical.
void upload_cloth_mesh(ClothDemo& cloth, const Array<Vec3>& cloth_positions, const Array<Vec3>& cloth_normals,
                       Vec3 view, Vec3 fallback_side) {
    if (!cloth.ready || cloth.mesh == nullptr || cloth_positions.size() != cloth.vertices.size()) {
        return;
    }
    for (usize i = 0; i < cloth.vertices.size(); ++i) {
        cloth.vertices[i].position = cloth_positions[i];
        cloth.vertices[i].normal = cloth_normals[i];
    }
    (void)cloth.mesh->update_vertices(cloth.vertices);

    if (cloth.debug_mesh == nullptr) {
        return;
    }
    usize cursor = 0;
    for (const ClothDebugLine& line : cloth.debug_lines) {
        const Vec3 p0 = cloth_positions[line.a] + line.offset_a;
        const Vec3 p1 = cloth_positions[line.b] + line.offset_b;
        const Vec3 delta = p1 - p0;
        Vec3 side = cross(delta, view);
        side = length_squared(side) > 1.0e-12f ? normalize(side) : fallback_side;
        const f32 half_width = 0.0045f;
        const Vec3 quad[6] = {p0 - side * half_width, p0 + side * half_width, p1 + side * half_width,
                              p0 - side * half_width, p1 + side * half_width, p1 - side * half_width};
        for (u32 corner = 0; corner < 6; ++corner) {
            renderer::MeshVertex& vertex = cloth.debug_vertices[cursor++];
            vertex.position = quad[corner];
            vertex.normal = view;
            vertex.uv = {0.0f, 0.0f};
            vertex.tangent = {1.0f, 0.0f, 0.0f, 1.0f};
            vertex.joints = {0.0f, 0.0f, 0.0f, 0.0f};
            vertex.weights = {1.0f, 0.0f, 0.0f, 0.0f};
        }
    }
    (void)cloth.debug_mesh->update_vertices(cloth.debug_vertices);
};

} // namespace

bool setup_cloth(const ClothSceneInputs& inputs, ClothDemo& cloth) {
    if (!inputs.options.cloth || !inputs.character.ready) {
        return false;
    }
    const anim::BoneIndex spine = inputs.character.model.skeleton.find_bone(anim::hash_name("spine"));
    const anim::BoneIndex hips = inputs.character.model.skeleton.find_bone(anim::hash_name("hips"));
    const anim::BoneIndex head = inputs.character.model.skeleton.find_bone(anim::hash_name("head"));
    if (spine == anim::kInvalidBone || hips == anim::kInvalidBone || head == anim::kInvalidBone) {
        WHALE_LOG_WARN("app", "cloth: character rig is missing spine/hips/head bones");
    } else {
        cloth.spine_joint = spine;
        cloth.hips_joint = hips;
        cloth.head_joint = head;
        cloth.placement = inputs.courtyard_scene ? Mat4::translation({0.0f, 0.0f, 8.5f})
                                                 : Mat4::translation({3.2f, 0.0f, 8.2f});

        cloth::CapeDesc cape_desc;
        cape_desc.columns = 100;
        cape_desc.rows = 50;
        cape_desc.width = 0.95f;
        cape_desc.length = 1.30f;
        cape_desc.top_center = {0.0f, 1.56f, -0.18f};
        cape_desc.pinned_rows = 1;
        cape_desc.upper_joint = cloth.spine_joint;
        cape_desc.lower_joint = cloth.hips_joint;
        cape_desc.blend_rows = 7.0f;

        cloth::ClothParams cloth_params;
        cloth_params.wind = inputs.options.cloth_wind;
        cloth_params.wind_drag = 1.15f;
        cloth_params.damping = 0.18f;
        cloth_params.shear_compliance = 0.00001f;
        cloth_params.bend_compliance = 0.0015f;
        cloth_params.anim_drive_stiffness = 14.0f;
        cloth_params.substeps = 3;
        cloth_params.iterations = 5;

        const cloth::ClothDesc cape = cloth::make_cape(cape_desc);
        renderer::GpuClothSolverDesc cloth_desc;
        cloth_desc.mesh = cape;
        cloth_desc.params = cloth_params;
        cloth_desc.shader_directory = inputs.paths.shaders;
        cloth_desc.enable_gpu = true;
        cloth_desc.frame_slots = inputs.device.frames_in_flight();
        std::string cloth_error;
        if (cloth.solver.create(&inputs.device, cloth_desc, &cloth_error)) {
            cloth::Cloth& cloth_sim = cloth.solver.cloth();
            cloth.gpu = cloth.solver.gpu_available();
            cloth.async = cloth.gpu && !inputs.options.cloth_sync;
            cloth.vertices.resize(cape.rest_positions.size());
            AABB cape_bounds;
            for (usize i = 0; i < cloth.vertices.size(); ++i) {
                renderer::MeshVertex& vertex = cloth.vertices[i];
                vertex.position = cape.rest_positions[i];
                vertex.normal = cloth_sim.normals()[i];
                vertex.uv = cape.uvs[i];
                vertex.joints = {0.0f, 0.0f, 0.0f, 0.0f};
                vertex.weights = {1.0f, 0.0f, 0.0f, 0.0f};
                cape_bounds.expand(cape.rest_positions[i]);
            }
            const AABB placed_bounds = [&]() {
                const AABB placed = cape_bounds.transformed(cloth.placement);
                return AABB::from_min_max(placed.min - Vec3(0.5f), placed.max + Vec3(0.5f));
            }();

            std::vector<renderer::Submesh> cape_submesh = {{0, static_cast<u32>(cape.indices.size()), 0}};
            auto mesh = std::make_unique<renderer::Mesh>();
            if (mesh->create_dynamic(inputs.device, cloth.vertices, cape.indices, cape_submesh)) {
                cloth.mesh = &inputs.builder.keep(std::move(mesh));

                renderer::MaterialUniforms cape_uniforms;
                cape_uniforms.model = cloth.placement;
                cape_uniforms.normal_matrix = renderer::normal_matrix(cloth.placement);
                cape_uniforms.prev_model = cloth.placement;
                cape_uniforms.base_color = {0.46f, 0.045f, 0.075f, 1.0f};
                cape_uniforms.params = {0.0f, 0.62f, 1.0f, 1.0f};
                cape_uniforms.flags |= renderer::MaterialFlagDoubleSided;
                if (inputs.options.toon) {
                    cape_uniforms.flags |= renderer::MaterialFlagToon;
                    cape_uniforms.toon_params = {0.90f, 0.02f, 0.20f, 24.0f};
                }
                renderer::MaterialTextures cape_textures;
                cape_textures.base_color = inputs.textures.white_srgb;
                cape_textures.normal = inputs.textures.flat_normal;
                cape_textures.orm = inputs.textures.default_orm;
                cape_textures.emissive = inputs.textures.black_emissive;
                if (auto* material = inputs.builder.add_material(inputs.material_context, cape_uniforms,
                                                                 cape_textures, true)) {
                    inputs.draw_items.push_back(
                        {cloth.mesh, 0, material, true, false, true, true, placed_bounds, true});
                    inputs.draw_items.back().model = cloth.placement;
                }

                if (inputs.options.cloth_debug) {
                    // Debug overlay: sampled constraints plus every pin, drawn as
                    // thin camera-facing quads through the same dynamic mesh path.
                    cloth.debug_lines.reserve(cloth_sim.constraints().size() / 16 + 512);
                    for (usize c = 0; c < cloth_sim.constraints().size(); c += 16) {
                        const cloth::Constraint& constraint = cloth_sim.constraints()[c];
                        cloth.debug_lines.push_back({constraint.a, constraint.b, Vec3{}, Vec3{}});
                    }
                    for (usize i = 0; i < cloth_sim.positions().size(); ++i) {
                        if (cloth_sim.pins()[i] == 0 || i % 10 != 0) {
                            continue;
                        }
                        const u32 vertex = static_cast<u32>(i);
                        cloth.debug_lines.push_back(
                            {vertex, vertex, {-0.025f, 0.0f, 0.0f}, {0.025f, 0.0f, 0.0f}});
                        cloth.debug_lines.push_back(
                            {vertex, vertex, {0.0f, -0.025f, 0.0f}, {0.0f, 0.025f, 0.0f}});
                        cloth.debug_lines.push_back(
                            {vertex, vertex, {0.0f, 0.0f, -0.025f}, {0.0f, 0.0f, 0.025f}});
                    }
                    cloth.debug_vertices.resize(cloth.debug_lines.size() * 6);
                    auto debug_mesh = std::make_unique<renderer::Mesh>();
                    std::vector<u32> debug_indices(cloth.debug_vertices.size());
                    for (u32 i = 0; i < debug_indices.size(); ++i) {
                        debug_indices[i] = i;
                    }
                    if (debug_mesh->create_dynamic(
                            inputs.device, cloth.debug_vertices, debug_indices,
                            std::vector<renderer::Submesh>{{0, static_cast<u32>(debug_indices.size()), 0}})) {
                        cloth.debug_mesh = &inputs.builder.keep(std::move(debug_mesh));

                        renderer::MaterialUniforms debug_uniforms;
                        debug_uniforms.model = cloth.placement;
                        debug_uniforms.normal_matrix = renderer::normal_matrix(cloth.placement);
                        debug_uniforms.prev_model = cloth.placement;
                        debug_uniforms.base_color = {0.0f, 0.0f, 0.0f, 1.0f};
                        debug_uniforms.emissive = {4.0f, 3.0f, 0.5f, 1.0f};
                        debug_uniforms.params = {0.0f, 1.0f, 1.0f, 1.0f};
                        debug_uniforms.flags = renderer::MaterialFlagDoubleSided |
                                               renderer::MaterialFlagEmissive |
                                               renderer::MaterialFlagNoShadow;
                        renderer::MaterialTextures debug_textures;
                        debug_textures.base_color = inputs.textures.white_srgb;
                        debug_textures.normal = inputs.textures.flat_normal;
                        debug_textures.orm = inputs.textures.default_orm;
                        debug_textures.emissive = inputs.textures.black_emissive;
                        if (auto* material = inputs.builder.add_material(
                                inputs.material_context, debug_uniforms, debug_textures, true)) {
                            inputs.draw_items.push_back({cloth.debug_mesh, 0, material, true, false, false,
                                                         false, placed_bounds, false});
                            inputs.draw_items.back().model = cloth.placement;
                        }
                    }
                    WHALE_LOG_INFO("app", "cloth debug: {} constraints ({} edge, {} shear, {} bend), {} pins",
                                   cloth_sim.constraints().size(), cloth_sim.stats().edge_constraints,
                                   cloth_sim.stats().shear_constraints, cloth_sim.stats().bend_constraints,
                                   cloth_sim.stats().pinned_vertices);
                }

                cloth.ready = cloth.mesh != nullptr;
                WHALE_LOG_INFO("app",
                               "cloth cape: {} vertices, {} constraints, wind ({:.2f}, {:.2f}, {:.2f})",
                               cloth_sim.vertex_count(), cloth_sim.constraints().size(),
                               static_cast<f64>(inputs.options.cloth_wind.x),
                               static_cast<f64>(inputs.options.cloth_wind.y),
                               static_cast<f64>(inputs.options.cloth_wind.z));
                if (cloth.gpu) {
                    WHALE_LOG_INFO("app", "cloth: {} path, {} frame slot(s)",
                                   cloth.async ? "asynchronous" : "synchronous", cloth.solver.frame_slots());
                } else {
                    WHALE_LOG_INFO("app", "cloth: CPU path ({})", cloth.solver.error());
                }
            }
        }
    }
    return cloth.ready;
}

// Builds the animated collision proxies from the current character palette.
void set_cloth_proxies(ClothDemo& cloth, const std::vector<Mat4>& palette) {
    std::array<cloth::Collider, 2> proxies{};
    u32 proxy_count = 0;
    cloth::Collider torso;
    if (cloth::make_character_capsule(palette, cloth.hips_joint, {0.0f, 0.0f, 0.0f}, cloth.head_joint,
                                      {0.0f, 0.0f, 0.0f}, 0.155f, torso)) {
        proxies[proxy_count++] = torso;
    }
    cloth::Collider floor;
    floor.kind = cloth::ColliderKind::Plane;
    floor.normal = {0.0f, 1.0f, 0.0f};
    floor.offset = 0.0f;
    proxies[proxy_count++] = floor;
    cloth.solver.set_colliders(std::span<const cloth::Collider>(proxies.data(), proxy_count));
};

void step_cloth(const ClothFrameInputs& inputs, ClothDemo& cloth) {
    set_cloth_proxies(cloth, inputs.palette);
    cloth.solver.set_goal(inputs.palette);
    cloth.dt = (inputs.options.deterministic || inputs.options.headless)
                   ? inputs.fixed_step
                   : std::min(inputs.delta_time, 1.0f / 30.0f);
    cloth.solver.step(cloth.dt);
    cloth.total_ms += static_cast<f64>(cloth.solver.last_step_ms());
    ++cloth.frames;
    cloth.max_stretch = std::max(cloth.max_stretch, cloth.solver.stats().max_stretch);
    cloth.max_speed = std::max(cloth.max_speed, cloth.solver.stats().max_speed);
    cloth.resets = cloth.solver.stats().resets;
    upload_cloth_mesh(cloth, cloth.solver.positions(), cloth.solver.normals(), inputs.view_dir,
                      inputs.fallback_side);
}

void record_cloth(const ClothFrameInputs& inputs, ClothDemo& cloth) {
    // The device slot fence was waited on by begin_frame(), so this
    // slot's goal/collider buffers are free; record() writes them and
    // appends the cloth compute to the frame's own command list.
    const u32 cloth_slot = static_cast<u32>(inputs.frame_number % cloth.solver.frame_slots());
    const u64 resolved_before = cloth.solver.resolved_frame();
    cloth.solver.begin_frame(cloth_slot);
    set_cloth_proxies(cloth, inputs.palette);
    cloth.solver.set_goal(inputs.palette);
    cloth.dt = (inputs.options.deterministic || inputs.options.headless)
                   ? inputs.fixed_step
                   : std::min(inputs.delta_time, 1.0f / 30.0f);
    if (!cloth.solver.record(*inputs.commands, cloth_slot, cloth.dt)) {
        if (cloth.record_failures++ == 0) {
            WHALE_LOG_WARN("app", "cloth: async record failed ({}); keeping the last resolved state",
                           cloth.solver.error());
        }
    }
    // A frame that did not resolve repeats the previous state, so it must not be charged resolve time.
    const f32 resolve_ms =
        cloth.solver.resolved_frame() != resolved_before ? cloth.solver.last_resolve_ms() : 0.0f;
    cloth.total_ms += static_cast<f64>(cloth.solver.last_record_ms() + resolve_ms);
    ++cloth.frames;
    cloth.max_stretch = std::max(cloth.max_stretch, cloth.solver.stats().max_stretch);
    cloth.max_speed = std::max(cloth.max_speed, cloth.solver.stats().max_speed);
    cloth.resets = cloth.solver.stats().resets;
    upload_cloth_mesh(cloth, cloth.solver.positions(), cloth.solver.normals(), inputs.view_dir,
                      inputs.fallback_side);
}

} // namespace whale::pbr_sample
