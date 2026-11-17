#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::anim {

// MM0 data. A database is a set of 30 Hz feature frames extracted from clips.
// Frames are already normalized (x' = x * sqrt(w)) so the query cost is a plain
// squared difference divided by the schema's weight sum.
inline constexpr u32 kMotionDatabaseMagic = 0x314D4D4Bu; // "KMM1"
inline constexpr u16 kMotionDatabaseMajor = 1;
// Minor 1 adds per-asset tag masks (previously a reserved zero field). Minor 0
// images still parse: their reserved field is zero, which means "untagged".
inline constexpr u16 kMotionDatabaseMinor = 1;
inline constexpr u16 kMotionSampleRate = 30;
inline constexpr f32 kMotionSampleTime = 1.0f / static_cast<f32>(kMotionSampleRate);
inline constexpr u32 kMotionMaxHistory = 32;
inline constexpr f32 kMotionBlendTime = 0.2f;
inline constexpr f32 kMotionDefaultBias = 0.05f;
inline constexpr f32 kMotionDefaultMaxSpeedError = 2.0f;
inline constexpr f32 kMotionDefaultReselect = 0.3f;
inline constexpr f32 kMotionDefaultJump = 0.3f;
inline constexpr f32 kMotionDefaultMinPlayRate = 0.75f;
inline constexpr f32 kMotionDefaultMaxPlayRate = 1.25f;
inline constexpr u32 kInvalidMotionPose = 0xFFFFFFFFu;

enum class MotionFeatureKind : u8 {
    Trajectory = 0,
    Pose = 1,
    Foot = 2,
    Velocity = 3,
};

enum MotionFrameFlags : u32 {
    kMotionFrameLoopStart = 1u << 0,
    kMotionFrameLoopEnd = 1u << 1,
    kMotionFrameBlockTransition = 1u << 2,
};

// Editor-authored clip tags. They are stored as a bit mask on every baked asset
// so search can require or exclude groups without a second side table. The
// mirror bit is added by the bake for generated mirror variants.
enum MotionTag : u32 {
    kMotionTagIdle = 1u << 0,
    kMotionTagWalk = 1u << 1,
    kMotionTagRun = 1u << 2,
    kMotionTagSprint = 1u << 3,
    kMotionTagTurn = 1u << 4,
    kMotionTagCrouch = 1u << 5,
    kMotionTagJump = 1u << 6,
    kMotionTagStrafe = 1u << 7,
    kMotionTagMirror = 1u << 8,
};

inline constexpr u32 kMotionTagBitCount = 9;
inline constexpr u32 kMotionTagAll = (1u << kMotionTagBitCount) - 1u;

[[nodiscard]] const char* motion_tag_name(u32 bit); // 0..kMotionTagBitCount-1, else ""
[[nodiscard]] u32 motion_tag_from_name(std::string_view name); // single bit, 0 when unknown
[[nodiscard]] std::string motion_tag_list(u32 mask); // "idle|walk", "none"

// One contiguous feature group. `dimension` is assigned by MotionSchema::finalize.
// `sample_offset` is the future time for trajectory groups and zero elsewhere.
struct MotionFeatureSpec {
    MotionFeatureKind kind = MotionFeatureKind::Trajectory;
    u8 component_count = 0;
    u16 bone = kInvalidBone;
    f32 sample_offset = 0.0f;
    f32 user_weight = 1.0f;
    u16 dimension = 0;
};

// A feature layout plus the baked per-dimension normalization weights. The
// weights are zero for dimensions whose baked variance is effectively zero, so
// constant channels never contribute to the search.
struct MotionSchema {
    u16 sample_rate = kMotionSampleRate;
    std::vector<MotionFeatureSpec> features;
    std::vector<f32> feature_weight;
    u32 dimension_count = 0;
    f32 sum_weights = 0.0f;
    u32 source_hash = 0;

    // Assigns dimensions in declaration order and validates counts. Returns
    // false when a group has an unsupported component count or would exceed
    // 65535 dimensions.
    [[nodiscard]] bool finalize();

    // Drops baked normalization so a new bake can fill it.
    void clear_normalization();
};

// The default locomotion layout from the motion-matching spec: four trajectory
// samples (position + facing, 16 dims), six character-space bone positions (18),
// two feet (position + velocity, 10), and root velocity (2). It sums to 46
// dimensions; see docs/motion-matching.md for the count discrepancy in the
// source table. Missing bones are kept as zero-weight groups so the baked layout
// stays stable across skeletons.
[[nodiscard]] MotionSchema make_default_motion_schema(const Skeleton& skeleton);

// Stable hash of the feature layout and user weights (not baked variance).
[[nodiscard]] u32 motion_schema_hash(const MotionSchema& schema);
[[nodiscard]] u32 motion_skeleton_hash(const Skeleton& skeleton);

struct MotionPose {
    u32 value_offset = 0; // index into MotionDatabase::values
    u16 asset = 0;
    u16 sample = 0;
    u32 flags = 0;
    f32 cost_addend = 0.0f;
};

struct MotionAsset {
    u16 clip = kInvalidClip;
    u32 first_pose = 0;
    u32 pose_count = 0;
    bool looping = true;
    bool block_transition = false;
    u32 name_hash = 0;
    f32 duration = 0.0f;
    f32 speed = 0.0f; // mean horizontal root speed, m/s
    // Bit mask of MotionTag values. Zero for untagged assets and for minor 0
    // databases, which had this field reserved.
    u32 tag_mask = 0;
};

// Leaf 16 median-split tree. Leaves store an index range into kd_indices;
// internals store the split axis/value and child node indices.
inline constexpr u32 kMaxMotionKdDepth = 128;

struct MotionKdNode {
    u8 axis = 0;
    u8 is_leaf = 0;
    u16 count = 0;
    f32 split = 0.0f;
    u32 left = 0;
    u32 right = 0;
    u32 first = 0;
};

struct MotionDatabase {
    MotionSchema schema;
    u32 skeleton_hash = 0;
    u32 baker_hash = 0;
    std::vector<f32> values; // deduplicated normalized frames, stride dimension_count
    std::vector<MotionPose> poses;
    std::vector<MotionAsset> assets;
    std::vector<MotionKdNode> kd_nodes;
    std::vector<u32> kd_indices;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] u32 pose_count() const { return static_cast<u32>(poses.size()); }
    [[nodiscard]] const f32* frame(u32 pose) const;
    [[nodiscard]] const MotionAsset* asset_for_pose(u32 pose, u16* sample = nullptr) const;
};

struct MotionBakeOptions {
    u16 sample_rate = kMotionSampleRate;
    bool exclude_zero_variance = true;
    f32 variance_epsilon = 1.0e-8f;
    bool build_kd_tree = true;
    u32 kd_leaf_size = 16;
};

// Samples clips at the schema rate, removes root translation/yaw per frame,
// derives velocity by finite difference, accumulates variance, normalizes, and
// deduplicates identical frames. Assets are ordered by (name hash, name), and
// frames follow asset order, so the same inputs always produce the same bytes.
[[nodiscard]] MotionDatabase bake_motion_database(const Skeleton& skeleton, std::span<const Clip> clips,
                                                   const MotionSchema& schema,
                                                   const MotionBakeOptions& options = {},
                                                   std::string* error = nullptr);

// Builds (or rebuilds) the deterministic KD-tree. `MotionKdNode::axis` and
// `MotionKdNode::count` are 8 and 16 bits wide, so splitting only considers the
// first 256 dimensions (wider schemas still search their tail through the leaf
// linear scan) and leaf_size is clamped to 65535.
void build_motion_kd_tree(MotionDatabase& database, u32 leaf_size = 16);

// Content hash used by the baked-and-loaded equality test. Covers the skeleton,
// schema layout, normalization, frame data, assets, and tree topology.
[[nodiscard]] u64 motion_database_hash(const MotionDatabase& database);

// Deterministic .kmm v1 image: fixed section order, zero padding, FNV-1a 128
// payload hash over the header (with the hash zeroed) and every section.
[[nodiscard]] std::vector<u8> encode_motion_database(const MotionDatabase& database,
                                                     std::string* error = nullptr);
[[nodiscard]] bool parse_motion_database(std::span<const u8> bytes, MotionDatabase& database,
                                         std::string* error = nullptr);
[[nodiscard]] bool save_motion_database(const std::filesystem::path& path,
                                        const MotionDatabase& database, std::string* error = nullptr);
[[nodiscard]] bool load_motion_database(const std::filesystem::path& path, MotionDatabase& database,
                                        std::string* error = nullptr);

} // namespace whale::anim
