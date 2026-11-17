// The animated character rig. Setup is one pass: cook the mesh, build the state machine, prime the
// pose so the first frame already has a valid palette, and bind the optional foot solver.

#include "PbrCharacterDemo.h"

#include "PbrSampleUtils.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <chrono>
#include <span>
#include <string>

namespace whale::pbr_sample {

bool setup_character(const CharacterSceneInputs& inputs, CharacterDemo& demo) {
    if (!asset::load_gltf(inputs.paths.directory / "character.gltf", demo.model, nullptr) ||
        !demo.model.skinned || demo.model.animations.empty()) {
        WHALE_LOG_WARN("app", "skinned character asset is missing or invalid");
        return false;
    }

    std::vector<renderer::MeshVertex> vertices;
    vertices.reserve(demo.model.vertices.size());
    AABB local_bounds;
    for (const asset::MeshVertex& source : demo.model.vertices) {
        vertices.push_back(
            {source.position, source.normal, source.uv, source.tangent, source.joints, source.weights});
        local_bounds.expand(source.position);
    }
    std::vector<renderer::Submesh> submeshes;
    submeshes.reserve(demo.model.submeshes.size());
    for (const asset::Submesh& source : demo.model.submeshes) {
        submeshes.push_back({source.first_index, source.index_count, source.material_index});
    }
    renderer::Mesh* character_mesh =
        inputs.builder.add_mesh(inputs.device, vertices, demo.model.indices, submeshes);
    // Bind-pose stream for the compute skin cache. MeshVertex and GpuSkinVertex
    // share the 80-byte record layout, but the cache stores joints as integers.
    if (inputs.options.gpu_skin && character_mesh != nullptr) {
        demo.skin_vertices.reserve(vertices.size());
        for (const renderer::MeshVertex& source : vertices) {
            renderer::GpuSkinVertex skin;
            skin.position = Vec4(source.position, 1.0f);
            skin.normal = Vec4(source.normal, 0.0f);
            skin.tangent = source.tangent;
            const auto joint = [](f32 value) { return static_cast<u32>(std::max(0.0f, value) + 0.5f); };
            skin.joints = {joint(source.joints.x), joint(source.joints.y), joint(source.joints.z),
                           joint(source.joints.w)};
            skin.weights = source.weights;
            demo.skin_vertices.push_back(skin);
        }
        renderer::GpuSkinCacheDesc skin_desc;
        skin_desc.vertices = std::span<const renderer::GpuSkinVertex>(demo.skin_vertices);
        skin_desc.instance_capacity = inputs.device.frames_in_flight();
        const std::vector<u8> skin_compute =
            pbr_sample::read_binary_file(inputs.paths.shaders / "gpu_skin_cache.comp.spv");
        skin_desc.compute_spirv = skin_compute;
        skin_desc.allow_cpu_fallback = true;
        if (demo.skin_cache.create(inputs.device, skin_desc)) {
            demo.gpu_skin_active = true;
        } else {
            WHALE_LOG_WARN("app", "GPU skin cache could not be created; keeping the palette path");
        }
    }
    const Mat4 placement = inputs.courtyard_scene ? Mat4::translation({0.0f, 0.0f, 8.5f})
                                                  : Mat4::translation({3.2f, 0.0f, 8.2f});
    // Bind-pose bounds expanded for a conservative animated cull volume.
    const AABB character_bounds = [&]() {
        const AABB placed = local_bounds.transformed(placement);
        return AABB::from_min_max(placed.min - Vec3(0.5f), placed.max + Vec3(0.5f));
    }();
    if (character_mesh != nullptr) {
        for (u32 submesh_index = 0; submesh_index < character_mesh->submesh_count(); ++submesh_index) {
            const renderer::Submesh& range = character_mesh->submesh(submesh_index);
            const asset::Material* source = range.material_index < demo.model.materials.size()
                                                ? &demo.model.materials[range.material_index]
                                                : nullptr;
            renderer::MaterialUniforms uniforms;
            uniforms.model = placement;
            uniforms.normal_matrix = renderer::normal_matrix(placement);
            uniforms.prev_model = placement;
            if (source != nullptr) {
                uniforms.base_color = source->base_color;
                uniforms.emissive = Vec4(source->emissive * source->emissive_strength, 1.0f);
                uniforms.params = {source->metallic, source->roughness, source->normal_scale,
                                   source->occlusion_strength};
                uniforms.alpha_cutoff = source->alpha_cutoff;
            }
            if (inputs.options.toon) {
                // Warm skin tint on the character body; the sub-flag only switches code
                // inside the TOON permutation. The M10 asset's neutral base color is
                // replaced with a warmer stylized albedo for the demo.
                uniforms.base_color = {0.98f, 0.62f, 0.42f, 1.0f};
                uniforms.flags |= renderer::MaterialFlagSkin;
                uniforms.toon_skin_tint = {1.00f, 0.78f, 0.72f, 0.60f};
            }
            renderer::MaterialTextures textures;
            textures.base_color = inputs.textures.white_srgb;
            textures.normal = inputs.textures.flat_normal;
            textures.orm = inputs.textures.default_orm;
            textures.emissive = inputs.textures.black_emissive;
            if (auto* material =
                    inputs.builder.add_material(inputs.material_context, uniforms, textures, false)) {
                demo.materials.push_back(material);
                inputs.draw_items.push_back({character_mesh, submesh_index, material, false, false, true,
                                             true, character_bounds, true});
                inputs.draw_items.back().model = uniforms.model;
                inputs.draw_items.back().strata =
                    inputs.make_strata(vertices, demo.model.indices, submeshes, true);
                if (demo.gpu_skin_active) {
                    inputs.draw_items.back().skin_cache = &demo.skin_cache;
                }
                ++demo.submesh_count;
            }
        }
    }

    // Toon-only hair cap: a squashed sphere above the character head exercises the
    // anisotropic two-lobe highlight and the hair material flag. The sphere's longitudinal
    // tangents give the highlight a strand direction to run along.
    if (inputs.options.toon) {
        renderer::MaterialUniforms hair{};
        hair.model = Mat4::translation({0.0f, 1.80f, 8.5f}) * Mat4::scale({0.44f, 0.30f, 0.44f});
        hair.normal_matrix = renderer::normal_matrix(hair.model);
        hair.prev_model = hair.model;
        hair.base_color = {0.10f, 0.07f, 0.13f, 1.0f};
        hair.params = {0.0f, 0.32f, 1.0f, 1.0f};
        hair.flags = renderer::MaterialFlagHair;
        renderer::MaterialTextures textures;
        textures.base_color = inputs.textures.white_srgb;
        textures.normal = inputs.textures.flat_normal;
        textures.orm = inputs.textures.default_orm;
        textures.emissive = inputs.textures.black_emissive;
        if (auto* material = inputs.builder.add_material(inputs.material_context, hair, textures, false)) {
            inputs.draw_items.push_back(
                {&inputs.sphere_mesh, 0, material, false, false, true, true,
                 AABB::from_center_extents({0.0f, 1.80f, 8.5f}, {0.25f, 0.20f, 0.25f})});
            inputs.draw_items.back().model = hair.model;
            inputs.draw_items.back().strata = inputs.make_strata(
                inputs.sphere_vertices, inputs.sphere_indices, inputs.single_submesh, false);
        }
    }

    // Find the clips by name; the generator writes idle_loop and walk_loop.
    u16 idle_clip = 0;
    u16 walk_clip = 0;
    for (usize index = 0; index < demo.model.animations.size(); ++index) {
        if (demo.model.animations[index].name.find("idle") != std::string::npos) {
            idle_clip = static_cast<u16>(index);
        } else if (demo.model.animations[index].name.find("walk") != std::string::npos) {
            walk_clip = static_cast<u16>(index);
        }
    }

    demo.state_machine.states = {{anim::hash_name("idle"), idle_clip, 1.0f, true},
                                 {anim::hash_name("walk"), walk_clip, 1.0f, true}};
    anim::Transition to_walk;
    to_walk.from = 0;
    to_walk.to = 1;
    to_walk.duration = 0.25f;
    to_walk.conditions.push_back({demo.moving_hash, anim::CompareOp::Equal, 1.0f});
    anim::Transition to_idle;
    to_idle.from = 1;
    to_idle.to = 0;
    to_idle.duration = 0.25f;
    to_idle.conditions.push_back({demo.moving_hash, anim::CompareOp::Equal, 0.0f});
    demo.state_machine.transitions = {to_walk, to_idle};
    demo.state_machine.default_state = 1;
    demo.parameters.set_bool(demo.moving_hash, true);
    demo.player.bind(&demo.model.skeleton, &demo.model.animations);
    demo.player.set_root_motion_enabled(false);
    if (inputs.options.anim_foot) {
        demo.foot_ready = demo.foot_placement.bind(demo.model.skeleton);
        if (!demo.foot_ready) {
            WHALE_LOG_WARN("app", "--anim-foot: character has no leg chain");
        }
    }
    if (inputs.options.anim_foot_trace && demo.foot_ready) {
        // The ground lives in the character model space: the floor plane
        // and the 18 cm step under the left foot.
        anim::Pose bind;
        bind.reset_to_bind(demo.model.skeleton);
        Mat4 bind_globals[anim::kMaxBones];
        anim::compose_global(bind, demo.model.skeleton,
                             std::span<Mat4>(bind_globals, demo.model.skeleton.bone_count()));
        const anim::BoneIndex left_foot = demo.model.skeleton.find_bone(anim::hash_name("foot_l"));
        Vec3 step_center{0.0f, 0.09f, 0.0f};
        if (left_foot != anim::kInvalidBone) {
            step_center = Vec3{bind_globals[left_foot].m[12], 0.09f, bind_globals[left_foot].m[14]};
        }
        demo.foot_ground.add_plane(Vec3{0.0f, 0.0f, 0.0f}, Vec3::unit_y(), 0xFFFFFFFFu);
        demo.foot_ground.add_box(step_center, Vec3{0.35f, 0.09f, 0.35f}, 0xFFFFFFFFu);
        demo.foot_query.user = &demo.foot_ground;
        demo.foot_query.trace = &anim::FootGroundField::trace_field;
        demo.foot_query.collision_mask = 0xFFFFFFFFu;
        demo.foot_query.trace_distance = 0.60f;
        demo.foot_query.max_slope_degrees = 55.0f;
        WHALE_LOG_INFO("app", "--anim-foot-trace: ground field with {} primitive(s)",
                       demo.foot_ground.primitive_count());
    }

    // Prime the pose so the first frame already has a valid palette.
    anim::update_state_machine(demo.state_machine, demo.state_runtime, demo.parameters, demo.player, 0.0f);
    demo.player.update(0.0f);
    anim::compose_palette(demo.player.pose(), demo.model.skeleton, false, demo.palette);
    demo.previous_palette = demo.palette;
    for (renderer::Material* material : demo.materials) {
        (void)material->update_palette(demo.palette);
        if (inputs.options.strata_prev_palette) {
            (void)material->update_prev_palette(demo.previous_palette);
        }
    }
    demo.ready = true;
    WHALE_LOG_INFO("app", "skinned character: {} bones, {} clip(s)", demo.model.skeleton.bone_count(),
                   demo.model.animations.size());
    if (demo.gpu_skin_active) {
        WHALE_LOG_INFO("app",
                       "gpu-skin: {} path, {} vertices cached, {} frame slot(s), {} submesh "
                       "draw(s)/pass; shadow and forward read the same cache",
                       demo.skin_cache.uses_cpu_fallback() ? "CPU-fallback" : "compute",
                       demo.skin_cache.vertex_count(), demo.skin_cache.instance_capacity(),
                       demo.submesh_count);
    }
    return true;
}

void update_character(const CharacterFrameInputs& inputs, CharacterDemo& character,
                      CharacterFrameResult& out) {
    if (inputs.moving_key && !character.moving_previous) {
        character.moving = !character.moving;
        WHALE_LOG_INFO("app", "character {}", character.moving ? "walking" : "idle");
    }
    character.moving_previous = inputs.moving_key;

    if (inputs.pause_key && !character.paused_previous) {
        character.paused = !character.paused;
        character.player.set_paused(character.paused);
        WHALE_LOG_INFO("app", "animation {}", character.paused ? "paused" : "playing");
    }
    character.paused_previous = inputs.pause_key;

    if (inputs.interactive && inputs.slower_key) {
        character.speed = std::max(0.1f, character.speed - inputs.delta_time * 0.8f);
    }
    if (inputs.interactive && inputs.faster_key) {
        character.speed = std::min(4.0f, character.speed + inputs.delta_time * 0.8f);
    }

    // Animation runs on the fixed step, never the frame delta.
    if (inputs.options.deterministic) {
        // One step per rendered frame, independent of wall-clock time or accumulator
        // rounding, so both captures see exactly the same pose on the same frame index.
        character.parameters.set_bool(character.moving_hash, character.moving);
        anim::update_state_machine(character.state_machine, character.state_runtime, character.parameters,
                                   character.player, inputs.fixed_step);
        character.player.set_speed(character.speed);
        character.player.update(inputs.fixed_step);
    } else {
        character.accumulator += inputs.delta_time;
        u32 animation_steps = 0;
        while (character.accumulator >= inputs.fixed_step && animation_steps < 4) {
            character.parameters.set_bool(character.moving_hash, character.moving);
            anim::update_state_machine(character.state_machine, character.state_runtime, character.parameters,
                                       character.player, inputs.fixed_step);
            character.player.set_speed(character.speed);
            character.player.update(inputs.fixed_step);
            character.accumulator -= inputs.fixed_step;
            ++animation_steps;
        }
        if (animation_steps == 4) {
            character.accumulator = 0.0f;
        }
    }

    // Optional deterministic post-player demos. The player pose stays
    // untouched; a copy feeds the palette so the same frame index always
    // produces the same result.
    anim::Pose character_posed;
    const anim::Pose* render_pose = &character.player.pose();
    if (inputs.options.anim_ik || (inputs.options.anim_foot && character.foot_ready)) {
        character_posed = character.player.pose();
        Mat4 globals[anim::kMaxBones];
        anim::compose_global(character_posed, character.model.skeleton,
                             std::span<Mat4>(globals, character.model.skeleton.bone_count()));
        if (inputs.options.anim_ik) {
            const anim::BoneIndex upper = character.model.skeleton.find_bone(anim::hash_name("upper_arm_l"));
            const anim::BoneIndex lower = character.model.skeleton.find_bone(anim::hash_name("lower_arm_l"));
            const anim::BoneIndex hand = character.model.skeleton.find_bone(anim::hash_name("hand_l"));
            if (upper != anim::kInvalidBone && lower != anim::kInvalidBone && hand != anim::kInvalidBone) {
                const Vec3 shoulder{globals[upper].m[12], globals[upper].m[13], globals[upper].m[14]};
                anim::HandIkSettings hand_ik;
                hand_ik.target = shoulder + Vec3{0.0f, 0.28f, 0.24f};
                hand_ik.pole = shoulder + Vec3{0.7f, 0.0f, 0.0f};
                (void)anim::solve_hand_ik(character_posed, character.model.skeleton, upper, lower, hand,
                                          hand_ik);
            }
        }
        if (inputs.options.anim_foot && character.foot_ready) {
            anim::FootGroundSample left;
            anim::FootGroundSample right;
            const anim::BoneIndex left_foot = character.model.skeleton.find_bone(anim::hash_name("foot_l"));
            const anim::BoneIndex right_foot = character.model.skeleton.find_bone(anim::hash_name("foot_r"));
            if (left_foot != anim::kInvalidBone && right_foot != anim::kInvalidBone) {
                anim::compose_global(character_posed, character.model.skeleton,
                                     std::span<Mat4>(globals, character.model.skeleton.bone_count()));
                anim::FootPlacementSettings foot_settings;
                foot_settings.sole_height = 0.12f;
                foot_settings.max_step_up = 0.20f;
                foot_settings.max_step_down = 0.20f;
                if (inputs.options.anim_foot_trace) {
                    // The traced path owns the ground: the tracker
                    // traces both feet and keeps the plant lock.
                    const anim::FootPlantResult plants = character.foot_tracker.update(
                        character.foot_placement, character_posed, character.foot_query, inputs.fixed_step);
                    left = plants.left;
                    right = plants.right;
                    if (!character.foot_phase_logged ||
                        plants.left_state.phase != character.foot_phase_left ||
                        plants.right_state.phase != character.foot_phase_right) {
                        character.foot_phase_left = plants.left_state.phase;
                        character.foot_phase_right = plants.right_state.phase;
                        character.foot_phase_logged = true;
                        WHALE_LOG_INFO("app", "foot plant: left={} right={} traced {}/2 planted {}/2",
                                       foot_phase_name(plants.left_state.phase),
                                       foot_phase_name(plants.right_state.phase), plants.traced_feet,
                                       plants.planted_feet);
                    }
                } else {
                    left.hit = true;
                    left.point = {globals[left_foot].m[12], 0.18f, globals[left_foot].m[14]};
                    left.normal = Vec3::unit_y();
                    right.hit = true;
                    right.point = {globals[right_foot].m[12], 0.0f, globals[right_foot].m[14]};
                    right.normal = Vec3::unit_y();
                }
                const anim::FootPlacementReport report =
                    character.foot_placement.solve(character_posed, left, right, foot_settings);
                if (report.finite) {
                    character_posed = report.pose;
                }
            }
        }
        render_pose = &character_posed;
    }

    character.previous_palette = character.palette;
    anim::compose_palette(*render_pose, character.model.skeleton, false, character.palette);
    // The cache path does not read the material palette UBO, so skip the
    // per-material upload and time the cache palette upload after
    // begin_frame() (the slot fence has retired by then).
    if (!character.gpu_skin_active) {
        const auto skin_upload_start = std::chrono::steady_clock::now();
        for (renderer::Material* material : character.materials) {
            (void)material->update_palette(character.palette);
            if (inputs.options.strata_prev_palette) {
                (void)material->update_prev_palette(character.previous_palette);
            }
        }
        out.palette_upload_ms +=
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - skin_upload_start)
                .count();
    }
}

} // namespace whale::pbr_sample
