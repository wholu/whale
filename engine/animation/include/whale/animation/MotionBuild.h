#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/MotionDatabase.h"
#include "whale/animation/Skeleton.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::anim {

// Authoring-side bake pipeline.
//
// `bake_motion_database` remains the low-level sampler. This layer adds the
// things an editor needs around it: per-clip tags, mirrored variants, an
// expanded playback clip library (database clip indices point into it), and a
// deterministic manifest that records provenance and the exact build inputs.
//
// Everything here is deterministic: sources are sorted by clip name, then path,
// then mirror flag, and the manifest is written with fixed field order and fixed
// number formatting. Timings are returned separately and never enter the
// manifest or any hash.

struct MotionMirrorMap {
    // bone[i] is the mirrored counterpart of bone i. Unpaired bones map to
    // themselves. Root and centre bones normally map to themselves.
    std::vector<BoneIndex> bone;
    u32 paired_count = 0;

    [[nodiscard]] u16 partner(u16 bone_index) const {
        return bone_index < bone.size() ? bone[bone_index] : bone_index;
    }
};

// Detects left/right bone pairs from conventional suffixes ("_l"/"_r",
// ".l"/".r", "_left"/"_right", "left_"/"right_") and common rig base names.
// The skeleton stores only 32-bit name hashes, so detection probes a curated
// list of conventional names instead of parsing strings at runtime.
[[nodiscard]] MotionMirrorMap build_motion_mirror_map(const Skeleton& skeleton);

// Builds a clip on the same skeleton whose global pose is the reflection of the
// source across the YZ plane with left/right bones swapped. The result is
// resampled at kMotionSampleRate so the bake sees exactly the mirrored poses;
// looping clips get a closing key equal to their first key. Events and sync
// markers are copied verbatim: they carry a time and a name hash, no bone
// reference, and the mirror keeps the source timeline.
[[nodiscard]] bool mirror_motion_clip(const Clip& source, const Skeleton& skeleton,
                                      const MotionMirrorMap& map, Clip& out,
                                      std::string* error = nullptr);

struct MotionClipSource {
    const Clip* clip = nullptr;
    // Source asset path or label for the manifest. Not used for baking.
    std::string path;
    u32 tag_mask = 0;
    bool mirror = false; // also bake the mirrored variant of this clip
    bool block_transition = false;
};

struct MotionManifestGroup {
    std::string kind;
    u32 dimensions = 0;
    f32 user_weight = 0.0f;
    f32 normalization_weight = 0.0f;
};

struct MotionManifestAsset {
    std::string name;
    std::string path;
    u32 tag_mask = 0;
    bool mirrored = false;
    bool looping = true;
    bool block_transition = false;
    f32 duration = 0.0f;
    f32 speed = 0.0f;
    u32 first_pose = 0;
    u32 pose_count = 0;
    u32 name_hash = 0;
    u16 clip = kInvalidClip;
};

struct MotionBuildManifest {
    u32 format_version = 1;
    u16 sample_rate = kMotionSampleRate;
    u32 skeleton_hash = 0;
    u32 schema_hash = 0;
    u32 baker_hash = 0;
    u64 database_hash = 0;
    u32 dimension_count = 0;
    u32 pose_count = 0;
    u32 asset_count = 0;
    u32 unique_value_count = 0;
    u32 mirrored_asset_count = 0;
    f32 sum_weights = 0.0f;
    bool kd_tree = false;
    std::vector<MotionManifestGroup> groups;
    std::vector<MotionManifestAsset> assets;
};

struct MotionBuildResult {
    bool ok = false;
    std::string error;
    MotionDatabase database;
    // Playback library used by the database. Its size is the union of source
    // clips and generated mirror variants; MotionAsset::clip indexes into it.
    std::vector<Clip> clips;
    MotionBuildManifest manifest;
    std::string manifest_text;
    double bake_ms = 0.0;
};

// Sorts sources deterministically, generates mirror variants, samples at the
// requested rate, bakes, applies tags/transition flags, and produces the
// manifest. The returned database is byte-for-byte reproducible from the same
// inputs.
[[nodiscard]] MotionBuildResult bake_motion_database_from_sources(
    const Skeleton& skeleton, std::span<const MotionClipSource> sources, const MotionSchema& schema,
    const MotionBakeOptions& options = {}, bool write_manifest = true);

// Deterministic JSON (fixed key order, 6 decimal places, LF newlines). Paths
// are JSON-escaped but never resolved, so the manifest does not depend on the
// working directory.
[[nodiscard]] std::string encode_motion_manifest(const MotionBuildManifest& manifest);
[[nodiscard]] bool save_motion_manifest(const std::filesystem::path& path,
                                        const MotionBuildManifest& manifest,
                                        std::string* error = nullptr);

// Default companion path: "<database>.manifest.json".
[[nodiscard]] std::filesystem::path motion_manifest_path(const std::filesystem::path& database);

} // namespace whale::anim
