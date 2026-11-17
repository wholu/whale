#pragma once

#include "whale/visage/Face.h"
#include "whale/visage/FaceFrame.h"
#include "whale/visage/FaceLod.h"
#include "whale/visage/Morph.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::visage_demo {

// One draw of the face scene. The main loop groups opaque draws first and then
// the depth-sorted hair cards, which use an alpha-blended pipeline.
struct FaceDraw {
    renderer::Mesh* mesh = nullptr;
    u32 submesh = 0;
    renderer::Material* material = nullptr;
    bool skinned = false;
    bool depth_write = true;
    bool double_sided = false;
    // Scalp patch that must survive every hair LOD stride.
    bool always_visible = false;
    Vec3 sort_center{};
};

struct FaceBuildOptions {
    bool low_quality = false;
    bool debug_panel = true;
};

// Builds and drives the anime face. All geometry, textures, morph targets, and
// the expression set are authored here; no external asset or rig format is
// copied. The same class exposes the weights the debug panel renders.
class VisageScene {
public:
    VisageScene();
    ~VisageScene();

    VisageScene(const VisageScene&) = delete;
    VisageScene& operator=(const VisageScene&) = delete;

    [[nodiscard]] bool build(rhi::Device& device, const rhi::DescriptorSetLayout& material_layout,
                             const rhi::Sampler& sampler, const FaceBuildOptions& options);

    [[nodiscard]] bool set_expression(std::string_view name);
    [[nodiscard]] const anim::FaceExpression& expression() const { return rig_.expression(); }

    void set_time(f64 time);
    void set_seed(u32 seed) { rig_.set_seed(seed); }
    void set_low_quality(bool low);
    void set_debug_panel(bool enabled);
    // Camera-to-face distance used by the screen-error LOD rule.
    void set_view_distance(f32 distance);
    [[nodiscard]] bool low_quality() const { return low_quality_; }

    // Interactive slider support: a mask override for one shape. Clearing the
    // override falls back to the expression + procedural layers.
    void set_override(u8 shape, f32 weight);
    void clear_overrides();
    [[nodiscard]] bool has_override(u8 shape) const;

    // Re-evaluates the rig, applies morphs on the CPU, composes the palette, and
    // uploads the dynamic vertex stream + material uniforms. Call once per frame.
    void update(rhi::Device& device);

    // Back-to-front hair card order for the given camera position. Called after
    // update(); the result is stable for a fixed camera and weights.
    void sort_hair(const Vec3& camera_position);

    [[nodiscard]] std::span<const FaceDraw> opaque_draws() const { return opaque_draws_; }
    [[nodiscard]] std::span<const FaceDraw> hair_draws() const { return visible_hair_draws_; }
    [[nodiscard]] std::span<const FaceDraw> panel_draws() const { return panel_draws_; }
    [[nodiscard]] bool debug_panel() const { return debug_panel_; }
    [[nodiscard]] const anim::FaceWeights& weights() const { return rig_.weights(); }
    [[nodiscard]] const anim::ProceduralFaceState& state() const { return state_; }
    [[nodiscard]] const anim::MorphSet& morphs() const { return morphs_; }
    [[nodiscard]] const anim::Skeleton& skeleton() const { return skeleton_; }
    // Read-only frame diagnostics used by the debug panel and the headless log.
    [[nodiscard]] const anim::FaceLodDecision& lod_decision() const { return lod_decision_; }
    [[nodiscard]] const anim::FaceMorphFrameStats& morph_frame_stats() const {
        return morph_frame_stats_;
    }
    [[nodiscard]] const anim::MorphActiveSet& active_morphs() const { return active_morphs_; }
    [[nodiscard]] u32 active_morph_count() const { return static_cast<u32>(active_morphs_.targets.size()); }
    [[nodiscard]] u32 corrective_count() const { return static_cast<u32>(correctives_.correctives.size()); }
    [[nodiscard]] u32 face_triangle_count() const {
        return static_cast<u32>((indices_.size() + hair_indices_.size()) / 3);
    }
    [[nodiscard]] u32 hair_draw_count() const { return static_cast<u32>(visible_hair_draws_.size()); }

    // Panel geometry is in world space; the main loop can use these bounds for a
    // mouse ray test without knowing the layout constants.
    [[nodiscard]] Vec3 panel_center() const { return {panel_x_ + panel_width_ * 0.5f,
                                                      panel_y_ + panel_height_ * 0.5f, panel_z_}; }
    [[nodiscard]] f32 panel_width() const { return panel_width_; }
    [[nodiscard]] f32 panel_height() const { return panel_height_; }

private:
    struct VertexGroup {
        u32 first = 0;
        u32 count = 0;
    };

    void build_face_geometry();
    void build_hair_cards();
    void build_morph_targets();
    void build_panel_geometry();
    void build_materials(rhi::Device& device, const rhi::DescriptorSetLayout& material_layout,
                         const rhi::Sampler& sampler);
    void regenerate_panel_texture(rhi::Device& device);
    void upload_geometry(rhi::Device& device);
    void update_panel_fill();

    rhi::Device* device_ = nullptr;
    FaceBuildOptions options_{};

    std::vector<std::unique_ptr<renderer::Mesh>> meshes_;
    std::vector<std::unique_ptr<renderer::Material>> materials_;
    std::vector<std::unique_ptr<rhi::Texture>> textures_;
    std::vector<renderer::MaterialUniforms> material_uniforms_;

    // Face mesh (skin, eyes, mouth, tongue, ears) and its morph data.
    std::vector<renderer::MeshVertex> base_vertices_;
    std::vector<renderer::MeshVertex> work_vertices_;
    std::vector<renderer::Submesh> submeshes_;
    std::vector<u32> indices_;
    renderer::Mesh* face_mesh_ = nullptr;
    anim::MorphSet morphs_;
    std::array<i32, anim::kFaceShapeCount> shape_target_{};
    std::vector<anim::MorphVertex> morph_base_;
    std::vector<anim::MorphVertex> morph_work_;
    std::vector<f32> morph_weights_;
    std::vector<f32> morph_corrected_;
    anim::MorphApplyStats morph_stats_{};
    anim::FaceMorphFrameStats morph_frame_stats_{};
    VertexGroup head_group_;
    VertexGroup eye_left_group_;
    VertexGroup eye_right_group_;
    VertexGroup mouth_group_;
    VertexGroup tongue_group_;
    VertexGroup teeth_group_;
    VertexGroup lip_group_;
    VertexGroup ear_left_group_;
    VertexGroup ear_right_group_;
    u32 mouth_vertex_count_ = 0;

    // Corrective shapes and the bounded per-frame active set.
    anim::MorphCorrectiveSet correctives_;
    anim::MorphActiveSet active_morphs_;
    anim::MorphActiveBudget morph_budget_{};
    anim::FaceLodModel lod_model_ = anim::default_face_lod_model();
    anim::FaceLodState lod_state_{};
    anim::FaceLodDecision lod_decision_{};
    f32 face_bounds_radius_ = 0.175f;
    u32 active_morph_count_ = 0;

    // Skeleton and pose.
    anim::Skeleton skeleton_;
    anim::Pose pose_;
    std::vector<Mat4> palette_;
    anim::BoneIndex head_bone_ = anim::kInvalidBone;
    anim::BoneIndex eye_left_bone_ = anim::kInvalidBone;
    anim::BoneIndex eye_right_bone_ = anim::kInvalidBone;
    Vec3 eye_left_center_{};
    Vec3 eye_right_center_{};

    // Hair cards (one submesh per card so the main loop can sort them).
    renderer::Mesh* hair_mesh_ = nullptr;
    std::vector<renderer::MeshVertex> hair_vertices_;
    std::vector<u32> hair_indices_;
    std::vector<renderer::Submesh> hair_submeshes_;
    std::vector<FaceDraw> hair_draws_;

    // Debug panel.
    renderer::Mesh* panel_mesh_ = nullptr;
    renderer::Mesh* panel_fill_mesh_ = nullptr;
    rhi::Texture* panel_texture_ = nullptr;
    std::vector<u8> panel_pixels_;
    std::vector<renderer::MeshVertex> panel_vertices_;
    std::vector<u32> panel_indices_;
    std::vector<renderer::MeshVertex> fill_vertices_;
    std::vector<u32> fill_indices_;
    std::vector<u8> panel_texture_key_;
    bool panel_dirty_ = true;
    f32 panel_x_ = 0.13f;
    f32 panel_y_ = -0.21f;
    f32 panel_z_ = 0.030f;
    f32 panel_width_ = 0.44f;
    f32 panel_height_ = 0.42f;

    std::vector<FaceDraw> opaque_draws_;
    std::vector<FaceDraw> panel_draws_;
    // Hair cards that survive the current LOD stride, in back-to-front order.
    std::vector<FaceDraw> visible_hair_draws_;

    anim::FaceRig rig_;
    anim::LipFlapTrack lip_track_;
    anim::ProceduralFaceState state_{};
    bool low_quality_ = false;
    bool debug_panel_ = true;
    f32 view_distance_ = 0.75f;
    f64 time_ = 0.0;
};

} // namespace whale::visage_demo
