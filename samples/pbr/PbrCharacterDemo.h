#pragma once

// The animated character: rig state, foot placement, and the palette the forward and shadow passes
// both consume. Setup lives here; the frame loop still drives it, so the struct is the single place
// that knows which of these fields survive across frames.

#include "PbrOptions.h"
#include "PbrSceneBuilder.h"
#include "PbrSceneContent.h"
#include "PbrSceneTypes.h"
#include "whale/animation/FootPlacement.h"
#include "whale/animation/Player.h"
#include "whale/animation/Pose.h"
#include "whale/animation/StateMachine.h"
#include "whale/asset/Gltf.h"
#include "whale/renderer/GpuSkinCache.h"

#include <vector>

namespace whale::pbr_sample {

// Everything the character owns between frames. Grouping it keeps the "who mutates this" question
// answerable: the frame loop writes the driven fields, setup writes the rest once.
struct CharacterDemo {
    asset::Model model;
    anim::Player player;
    anim::StateMachine state_machine;
    anim::StateMachineRuntime state_runtime;
    anim::ParameterSet parameters;
    std::vector<renderer::Material*> materials;
    // Refreshed every frame from the player pose, so both the forward pass and the shadow pass see
    // the same bones.
    std::vector<Mat4> palette = std::vector<Mat4>(anim::kMaxBones, Mat4::identity());
    // v2: previous frame's palette for the Strata page velocity permutation.
    std::vector<Mat4> previous_palette = std::vector<Mat4>(anim::kMaxBones, Mat4::identity());
    std::vector<renderer::GpuSkinVertex> skin_vertices;
    renderer::GpuSkinCache skin_cache;
    bool gpu_skin_active = false;
    u32 submesh_count = 0;
    bool ready = false;
    bool paused = false;
    bool moving = true;
    bool moving_previous = true;
    bool paused_previous = false;
    f32 speed = 1.0f;
    anim::FootPlacement foot_placement;
    bool foot_ready = false;
    // Traced foot ground: the analytic field carries the floor and the step, the tracker keeps the
    // plant lock.
    anim::FootGroundField foot_ground;
    anim::FootGroundQuery foot_query;
    anim::FootPlantTracker foot_tracker;
    anim::FootPlantPhase foot_phase_left = anim::FootPlantPhase::Unplanted;
    anim::FootPlantPhase foot_phase_right = anim::FootPlantPhase::Unplanted;
    bool foot_phase_logged = false;
    u32 moving_hash = anim::hash_name("moving");
    // Sub-step remainder carried across frames so a long frame cannot lose animation time.
    f32 accumulator = 0.0f;
};

struct CharacterSceneInputs {
    rhi::Device& device;
    const AssetPaths& paths;
    const Options& options;
    // The courtyard moves the character next to the arcade so the cloth and the step stay visible.
    bool courtyard_scene = false;
    SceneBuilder& builder;
    const MaterialContext& material_context;
    const ContentTextures& textures;
    // Rigid meshes carry all-zero joints, so the cooked product still needs the importer's skinned
    // hint; this factory carries it.
    const StrataHintFactory& make_strata;
    std::vector<DrawItem>& draw_items;
    // Hair cap for the toon permutation: a squashed sphere whose longitudinal tangents give the
    // anisotropic highlight a strand direction to run along.
    renderer::Mesh& sphere_mesh;
    const std::vector<renderer::MeshVertex>& sphere_vertices;
    const std::vector<u32>& sphere_indices;
    const std::vector<renderer::Submesh>& single_submesh;
};

struct CharacterFrameInputs {
    const Options& options;
    // Keys are sampled by the caller so this file never depends on the platform window.
    bool interactive = false;
    bool moving_key = false;
    bool pause_key = false;
    bool slower_key = false;
    bool faster_key = false;
    f32 delta_time = 0.0f;
    f32 fixed_step = 1.0f / 60.0f;
};

struct CharacterFrameResult {
    // The palette upload loop lives here, so the timings are measured here and reported out.
    f64 palette_upload_ms = 0.0;
    u32 upload_frames = 0;
};

// Drives one frame: state machine, fixed-step player, the optional IK/foot demos, and the palette both
// the forward and the shadow pass read.
void update_character(const CharacterFrameInputs& inputs, CharacterDemo& character,
                      CharacterFrameResult& out);

// False when the asset is missing or carries no skin or no clips; the caller keeps running without a
// character, exactly as the inline guard did.
[[nodiscard]] bool setup_character(const CharacterSceneInputs& inputs, CharacterDemo& demo);

} // namespace whale::pbr_sample
