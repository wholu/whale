#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Transform.h"

#include <span>
#include <string>
#include <string_view>

namespace whale::anim {

using BoneIndex = u16;

inline constexpr BoneIndex kInvalidBone = 0xFFFFu;
inline constexpr u16 kMaxBones = 128;
inline constexpr u16 kMaxInfluences = 4;

// Stable 32-bit FNV-1a hash of a bone, clip, parameter, or event name.
[[nodiscard]] u32 hash_name(std::string_view name);

// One skeleton bone. `index` order is topological: parent < index for every
// non-root bone, so a single forward pass composes globals and the palette.
struct Bone {
    BoneIndex parent = kInvalidBone;
    BoneIndex first_child = kInvalidBone;
    BoneIndex next_sibling = kInvalidBone;
    u32 name_hash = 0;
    Transform bind_local{};
    Mat4 inverse_bind = Mat4::identity();
};

// Build input. Set `has_bind_global` when the source (glTF inverse bind
// matrices) supplies a model-space rest transform; `bind_local` is then
// derived instead of trusted.
struct BoneDesc {
    u32 name_hash = 0;
    BoneIndex parent = kInvalidBone;
    Transform bind_local{};
    Mat4 bind_global = Mat4::identity();
    bool has_bind_global = false;
    // Optional source text. The hash is still the identity used at runtime;
    // the text is retained only so normalized retargeting can compare names
    // after case/separator/namespace folding. Empty means "hash only".
    std::string name;
};

// Immutable skeleton description. `active_bones` is the LOD cut and is full in
// M10; a cut must remap or clamp joint influences and is therefore reserved.
class Skeleton {
public:
    // Requires one root and a parent-first ordering. Returns false and leaves
    // the skeleton empty for cyclic hierarchies, duplicate names, non-finite
    // transforms, singular bind matrices, or more than kMaxBones bones.
    [[nodiscard]] bool build(std::span<const BoneDesc> bones);

    [[nodiscard]] usize bone_count() const noexcept { return bones.size(); }
    [[nodiscard]] bool empty() const noexcept { return bones.empty(); }
    [[nodiscard]] BoneIndex root() const noexcept { return root_; }
    [[nodiscard]] u16 active_bones() const noexcept { return active_bones_; }
    [[nodiscard]] u16 max_influences() const noexcept { return max_influences_; }
    void set_active_bones(u16 count) noexcept {
        active_bones_ = count < bones.size() ? count : static_cast<u16>(bones.size());
    }

    [[nodiscard]] BoneIndex find_bone(u32 name_hash) const noexcept;
    [[nodiscard]] const Bone& bone(BoneIndex index) const { return bones[index]; }

    // Empty when the build input supplied only a hash.
    [[nodiscard]] std::string_view bone_name(BoneIndex index) const noexcept {
        return index < names_.size() ? std::string_view(names_[index]) : std::string_view{};
    }

    Array<Bone> bones;
    Array<Mat4> bind_global;

private:
    Array<std::string> names_;
    BoneIndex root_ = kInvalidBone;
    u16 active_bones_ = 0;
    u16 max_influences_ = kMaxInfluences;
};

} // namespace whale::anim
