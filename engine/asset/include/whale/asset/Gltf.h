#pragma once

#include "whale/animation/Clip.h"
#include "whale/visage/Morph.h"
#include "whale/animation/Skeleton.h"
#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// CPU-side glTF mesh vertex. The tangent is vec4 (xyz + handedness); the loader reads
// TANGENT when present and derives one from positions/UVs otherwise. Joints index the
// imported skeleton (not the glTF node array); weights are normalized and at most four.
struct MeshVertex {
    Vec3 position;
    Vec3 normal;
    Vec2 uv;
    Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    Vec4 joints{0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 weights{1.0f, 0.0f, 0.0f, 0.0f};
};

static_assert(sizeof(MeshVertex) == 80, "MeshVertex must match the 80-byte skinning layout");

struct Submesh {
    u32 first_index = 0;
    u32 index_count = 0;
    u32 material_index = 0;
};

// One glTF image reference, either an external URI or bytes embedded in a buffer view.
struct TextureRef {
    std::filesystem::path path;
    std::vector<u8> bytes;
    std::string mime;
    [[nodiscard]] bool valid() const { return !path.empty() || !bytes.empty(); }
};

enum class AlphaMode : u8 {
    Opaque,
    Mask,
    Blend,
};

struct Material {
    Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    f32 emissive_strength = 1.0f;
    f32 metallic = 1.0f;
    f32 roughness = 1.0f;
    f32 normal_scale = 1.0f;
    f32 occlusion_strength = 1.0f;
    f32 alpha_cutoff = 0.5f;
    AlphaMode alpha_mode = AlphaMode::Opaque;
    bool double_sided = false;

    TextureRef base_color_texture;
    TextureRef metallic_roughness_texture;
    TextureRef normal_texture;
    TextureRef occlusion_texture;
    TextureRef emissive_texture;
};

// glTF node that contributed a joint or a connecting ancestor. Kept so runtime
// callers can attach props or trigger events by node.
struct NodeBinding {
    u32 node_index = 0;
    u32 name_hash = 0;
    anim::BoneIndex bone = anim::kInvalidBone;
};

struct Model {
    std::vector<MeshVertex> vertices;
    std::vector<u32> indices;
    std::vector<Submesh> submeshes;
    std::vector<Material> materials;

    // World transform of the first node that references the mesh. glTF and the engine both use
    // right-handed, Y-up, column-major matrices, so the node matrix is copied directly. Skinned
    // meshes set this to identity because the palette carries the model-space transform.
    Mat4 transform = Mat4::identity();

    // Skinning and animation. `skeleton` is empty for static models.
    bool skinned = false;
    anim::Skeleton skeleton;
    std::vector<anim::Clip> animations;
    std::vector<NodeBinding> nodes;
    // Blend shapes imported from glTF primitive targets. Deltas are stored in
    // model space (concatenated across primitives) and are applied before
    // skinning. `morph_weights` holds the authored defaults (mesh/node weights).
    anim::MorphSet morphs;
    std::vector<f32> morph_weights;

    [[nodiscard]] bool has_morphs() const { return !morphs.empty(); }

    [[nodiscard]] bool valid() const { return !vertices.empty() && !indices.empty(); }
};

// Hard limits applied while a glTF is imported. Every budget is checked before
// memory is reserved; a malformed file is rejected rather than partially
// imported. Raise these only for trusted, exceptionally large content.
struct GltfLimits {
    u64 max_vertex_bytes = 256ull * 1024ull * 1024ull;
    u64 max_index_bytes = 256ull * 1024ull * 1024ull;
    u64 max_image_bytes = 256ull * 1024ull * 1024ull;
    u64 max_total_texture_bytes = 256ull * 1024ull * 1024ull;
    u64 max_animation_keys = 1ull << 20;
    u32 max_node_depth = 512;
    u32 max_nodes = 1u << 20;
    // Morph targets are stored as position/normal/tangent float3 deltas.
    u32 max_morph_targets = anim::kMorphMaxTargets;
    u64 max_morph_bytes = 256ull * 1024ull * 1024ull;
};

// Loads a glTF 2.0 file and its .bin buffers. Supports POSITION, NORMAL, TEXCOORD_0, 32-bit
// (or smaller) indices, one mesh referenced by one node, the metallic-roughness base color
// factors/texture, and skinned meshes with JOINTS_0/WEIGHTS_0, inverse bind matrices, and
// STEP/LINEAR/CUBICSPLINE animation channels. Images stored in buffers are returned as encoded
// bytes. cgltf_validate plus an explicit accessor/view/image bounds pass run before any
// geometry is copied, and external image URIs must stay inside the glTF directory.
bool load_gltf(const std::filesystem::path& path, Model& model, std::string* error = nullptr,
               const GltfLimits& limits = {});

// Loads a self-contained glTF/GLB image already in memory. Embedded buffers work;
// external .bin/image URIs are rejected because there is no trusted base directory.
// Intended for importers, tests, and fuzz harnesses.
bool load_gltf_memory(std::span<const u8> bytes, Model& model, std::string* error = nullptr,
                      const GltfLimits& limits = {});

} // namespace whale::asset
