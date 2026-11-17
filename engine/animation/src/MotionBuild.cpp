#include "whale/animation/MotionBuild.h"

#include "whale/animation/Pose.h"
#include "whale/animation/Sampler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <utility>

namespace whale::anim {
namespace {

constexpr const char* kMirrorSuffix = ".mirror";

struct GlobalTransform {
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

void compose_local_globals(const Pose& pose, const Skeleton& skeleton,
                           std::vector<GlobalTransform>& globals) {
    globals.assign(skeleton.bone_count(), GlobalTransform{});
    for (BoneIndex index = 0; index < skeleton.bone_count(); ++index) {
        const Transform& local = pose.local[index];
        const BoneIndex parent = skeleton.bone(index).parent;
        if (parent == kInvalidBone || parent >= index) {
            globals[index].position = local.position;
            globals[index].rotation = local.rotation;
            globals[index].scale = local.scale;
            continue;
        }
        const GlobalTransform& parent_global = globals[parent];
        globals[index].position =
            parent_global.position + parent_global.rotation.rotate(parent_global.scale * local.position);
        globals[index].rotation = (parent_global.rotation * local.rotation).normalized();
        globals[index].scale =
            Vec3{parent_global.scale.x * local.scale.x, parent_global.scale.y * local.scale.y,
                 parent_global.scale.z * local.scale.z};
    }
}

[[nodiscard]] GlobalTransform reflect_global(const GlobalTransform& value) {
    GlobalTransform reflected;
    reflected.position = {-value.position.x, value.position.y, value.position.z};
    // Reflection across the YZ plane maps rotation (x, y, z, w) to
    // (x, -y, -z, w); see the derivation in docs/mm-editor.md.
    reflected.rotation = {value.rotation.x, -value.rotation.y, -value.rotation.z, value.rotation.w};
    reflected.scale = value.scale;
    return reflected;
}

[[nodiscard]] bool scale_safe(const Vec3& scale) {
    return std::fabs(scale.x) > 1.0e-8f && std::fabs(scale.y) > 1.0e-8f &&
           std::fabs(scale.z) > 1.0e-8f;
}

[[nodiscard]] Transform local_from_global(const GlobalTransform& parent,
                                          const GlobalTransform& child) {
    Transform local;
    local.rotation = (parent.rotation.conjugate() * child.rotation).normalized();
    const Vec3 offset = child.position - parent.position;
    const Vec3 scale = scale_safe(parent.scale) ? parent.scale : Vec3::one();
    const Vec3 rotated = parent.rotation.conjugate().rotate(offset);
    // Vec3 has scalar division but no component-wise operator/; undo the parent
    // scale explicitly so non-uniform rigs round-trip.
    local.position = {rotated.x / scale.x, rotated.y / scale.y, rotated.z / scale.z};
    local.scale = {child.scale.x / scale.x, child.scale.y / scale.y, child.scale.z / scale.z};
    return local;
}

[[nodiscard]] u32 clip_key_count(const Clip& clip, f32 rate) {
    const f32 duration = std::max(clip.duration, 0.0f);
    const f32 exact = duration * rate;
    if (clip.loop) {
        return std::max(1u, static_cast<u32>(std::lround(exact)));
    }
    return std::max(2u, static_cast<u32>(std::lround(exact)) + 1u);
}

// Names in the expanded library have to stay unique: MotionAsset::name_hash is derived from
// the clip name, so two clips sharing one name make the manifest and every name-keyed lookup
// ambiguous. A source may already be called "walk#2" - duplicated DCC exports do exactly this -
// so a generated candidate has to avoid every source name, not only the ones handed out so
// far. The old version bumped a per-base counter and never re-checked the result, which turned
// sources (walk, walk, walk#2) into the names (walk, walk#2, walk#2).
[[nodiscard]] std::string unique_name(std::string base, u32 owner,
                                      const std::map<std::string, u32>& reserved,
                                      std::map<std::string, u32>& assigned) {
    if (base.empty()) {
        base = "clip";
    }
    const auto available = [&](const std::string& candidate) {
        if (assigned.find(candidate) != assigned.end()) {
            return false;
        }
        const auto found = reserved.find(candidate);
        // A name reserved by this very source is its own to keep.
        return found == reserved.end() || found->second == owner;
    };
    std::string candidate = base;
    for (u32 suffix = 2; !available(candidate); ++suffix) {
        candidate = base + std::format("#{}", suffix);
    }
    assigned.emplace(candidate, owner);
    return candidate;
}

[[nodiscard]] std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char character : text) {
        switch (character) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                out += std::format("\\u{:04x}", static_cast<u32>(character));
            } else {
                out.push_back(character);
            }
            break;
        }
    }
    return out;
}

[[nodiscard]] std::string number(f32 value) {
    if (!std::isfinite(value)) {
        return "0.000000";
    }
    return std::format("{:.6f}", static_cast<f64>(value));
}

[[nodiscard]] std::string kind_name(MotionFeatureKind kind) {
    switch (kind) {
    case MotionFeatureKind::Trajectory:
        return "trajectory";
    case MotionFeatureKind::Pose:
        return "pose";
    case MotionFeatureKind::Foot:
        return "foot";
    case MotionFeatureKind::Velocity:
        return "velocity";
    }
    return "unknown";
}

[[nodiscard]] const char* pattern_left(u32 pattern) {
    static constexpr const char* kLeft[] = {"_l", ".l", "_left", "left_", "Left"};
    return pattern < std::size(kLeft) ? kLeft[pattern] : "";
}

[[nodiscard]] const char* pattern_right(u32 pattern) {
    static constexpr const char* kRight[] = {"_r", ".r", "_right", "right_", "Right"};
    return pattern < std::size(kRight) ? kRight[pattern] : "";
}

} // namespace

MotionMirrorMap build_motion_mirror_map(const Skeleton& skeleton) {
    MotionMirrorMap map;
    map.bone.resize(skeleton.bone_count());
    for (BoneIndex index = 0; index < skeleton.bone_count(); ++index) {
        map.bone[index] = index;
    }
    if (skeleton.empty()) {
        return map;
    }

    // The skeleton keeps only hashes. Probe conventional rig names rather than
    // serializing names back into the animation module.
    static constexpr const char* kBases[] = {
        "root",      "pelvis",   "hips",      "spine",     "spine1",    "spine2",
        "chest",     "neck",     "head",      "hand",      "foot",      "thigh",
        "calf",      "shin",     "upper_arm", "lower_arm", "forearm",   "upperarm",
        "lowerarm",  "shoulder", "clavicle",  "toe",       "ball",      "ankle",
        "knee",      "leg",      "arm",       "finger",    "thumb",     "eye",
    };

    for (BoneIndex index = 0; index < skeleton.bone_count(); ++index) {
        if (map.bone[index] != index) {
            continue;
        }
        const u32 bone_hash = skeleton.bone(index).name_hash;
        bool paired = false;
        for (const char* base : kBases) {
            for (u32 pattern = 0; pattern < 5 && !paired; ++pattern) {
                const std::string left = std::string(base) + pattern_left(pattern);
                if (hash_name(left) != bone_hash) {
                    continue;
                }
                const BoneIndex other = skeleton.find_bone(hash_name(std::string(base) + pattern_right(pattern)));
                if (other != kInvalidBone && other != index) {
                    map.bone[index] = other;
                    map.bone[other] = index;
                    ++map.paired_count;
                    paired = true;
                }
            }
            if (paired) {
                break;
            }
        }
    }
    return map;
}

bool mirror_motion_clip(const Clip& source, const Skeleton& skeleton, const MotionMirrorMap& map,
                        Clip& out, std::string* error) {
    if (skeleton.empty()) {
        if (error != nullptr) {
            *error = "cannot mirror a clip without a skeleton";
        }
        return false;
    }
    if (map.bone.size() != skeleton.bone_count()) {
        if (error != nullptr) {
            *error = "mirror map does not match the skeleton";
        }
        return false;
    }

    constexpr f32 kRate = static_cast<f32>(kMotionSampleRate);
    const f32 duration = std::max(source.duration, 0.0f);
    const u32 samples = clip_key_count(source, kRate);
    const u32 keys = source.loop ? samples + 1u : samples;

    out = source;
    out.tracks.clear();
    // Events and sync markers are a time plus a name hash - neither refers to a bone - and the
    // mirror keeps the source's timeline, so both stay valid verbatim. Clearing them dropped
    // every gameplay notify (footsteps, sounds, damage) and every sync marker from the mirrored
    // variant, which is the one a motion-matching database plays half the time.
    out.duration = duration;
    out.root_bone = map.partner(source.root_bone);

    std::vector<Transform> keyed(static_cast<usize>(keys) * skeleton.bone_count());
    Pose pose;
    pose.reset_to_bind(skeleton);
    std::vector<GlobalTransform> globals;
    std::vector<GlobalTransform> reflected(skeleton.bone_count());

    for (u32 key = 0; key < keys; ++key) {
        f32 time = static_cast<f32>(key) / kRate;
        if (source.loop && key == samples) {
            time = 0.0f;
        }
        time = source.loop ? wrap_clip_time(time, duration, true) : std::clamp(time, 0.0f, duration);
        pose.reset_to_bind(skeleton);
        sample_clip(source, time, pose);
        compose_local_globals(pose, skeleton, globals);

        for (BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
            const BoneIndex target = map.partner(bone);
            reflected[target] = reflect_global(globals[bone]);
        }
        for (BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
            const BoneIndex parent = skeleton.bone(bone).parent;
            Transform local;
            if (parent == kInvalidBone || parent >= bone || !scale_safe(reflected[parent].scale)) {
                local = Transform{reflected[bone].position, reflected[bone].rotation,
                                  reflected[bone].scale};
            } else {
                local = local_from_global(reflected[parent], reflected[bone]);
            }
            keyed[static_cast<usize>(key) * skeleton.bone_count() + bone] = local;
        }
    }

    const f32 last_time = source.loop ? duration : duration;
    for (BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
        const bool moved = [&]() {
            for (u32 key = 0; key < keys; ++key) {
                const Transform& value = keyed[static_cast<usize>(key) * skeleton.bone_count() + bone];
                const Transform& bind = skeleton.bone(bone).bind_local;
                if (value.position.x != bind.position.x || value.position.y != bind.position.y ||
                    value.position.z != bind.position.z || value.rotation.x != bind.rotation.x ||
                    value.rotation.y != bind.rotation.y || value.rotation.z != bind.rotation.z ||
                    value.rotation.w != bind.rotation.w || value.scale.x != bind.scale.x ||
                    value.scale.y != bind.scale.y || value.scale.z != bind.scale.z) {
                    return true;
                }
            }
            return false;
        }();
        if (!moved) {
            continue;
        }

        Track position;
        position.bone = bone;
        position.path = TrackPath::Translation;
        position.interpolation = Interpolation::Linear;
        Track rotation;
        rotation.bone = bone;
        rotation.path = TrackPath::Rotation;
        rotation.interpolation = Interpolation::Linear;
        Track scale;
        scale.bone = bone;
        scale.path = TrackPath::Scale;
        scale.interpolation = Interpolation::Linear;
        position.times.reserve(keys);
        rotation.times.reserve(keys);
        scale.times.reserve(keys);
        for (u32 key = 0; key < keys; ++key) {
            const f32 time = key < samples ? static_cast<f32>(key) / kRate : last_time;
            const Transform& value = keyed[static_cast<usize>(key) * skeleton.bone_count() + bone];
            position.times.push_back(time);
            position.values.push_back(Vec4{value.position, 0.0f});
            rotation.times.push_back(time);
            rotation.values.push_back(Vec4{value.rotation.x, value.rotation.y, value.rotation.z,
                                           value.rotation.w});
            scale.times.push_back(time);
            scale.values.push_back(Vec4{value.scale, 0.0f});
        }
        out.tracks.push_back(std::move(position));
        out.tracks.push_back(std::move(rotation));
        out.tracks.push_back(std::move(scale));
    }
    return true;
}

MotionBuildResult bake_motion_database_from_sources(const Skeleton& skeleton,
                                                    std::span<const MotionClipSource> sources,
                                                    const MotionSchema& schema,
                                                    const MotionBakeOptions& options,
                                                    bool write_manifest) {
    const auto start = std::chrono::steady_clock::now();
    MotionBuildResult result;
    if (skeleton.empty()) {
        result.error = "motion bake needs a non-empty skeleton";
        return result;
    }
    if (sources.empty()) {
        result.error = "motion bake needs at least one clip source";
        return result;
    }
    for (const MotionClipSource& source : sources) {
        if (source.clip == nullptr) {
            result.error = "motion clip source has a null clip";
            return result;
        }
    }

    std::vector<u32> order(sources.size());
    for (u32 index = 0; index < sources.size(); ++index) {
        order[index] = index;
    }
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        if (sources[a].clip->name != sources[b].clip->name) {
            return sources[a].clip->name < sources[b].clip->name;
        }
        if (sources[a].path != sources[b].path) {
            return sources[a].path < sources[b].path;
        }
        if (sources[a].mirror != sources[b].mirror) {
            return !sources[a].mirror;
        }
        return a < b;
    });

    const MotionMirrorMap mirror_map = build_motion_mirror_map(skeleton);
    std::map<std::string, u32> used_names;
    struct ExpandedMeta {
        u32 source = 0;
        bool mirrored = false;
    };
    std::vector<ExpandedMeta> meta;
    result.clips.reserve(sources.size() * 2);
    meta.reserve(sources.size() * 2);

    // Every source name is reserved before anything is renamed, so a generated "walk#2" can
    // never steal a name another source already owns.
    std::map<std::string, u32> reserved_names;
    for (u32 index = 0; index < sources.size(); ++index) {
        if (!sources[index].clip->name.empty()) {
            reserved_names.emplace(sources[index].clip->name, index);
        }
    }

    for (const u32 source_index : order) {
        const MotionClipSource& source = sources[source_index];
        Clip clip = *source.clip;
        clip.name = unique_name(clip.name, source_index, reserved_names, used_names);
        result.clips.push_back(std::move(clip));
        meta.push_back(ExpandedMeta{source_index, false});

        if (source.mirror) {
            Clip mirrored;
            std::string error;
            if (!mirror_motion_clip(*source.clip, skeleton, mirror_map, mirrored, &error)) {
                result.error = "mirror bake failed for '" + source.clip->name + "': " + error;
                return result;
            }
            mirrored.name =
                unique_name(source.clip->name + kMirrorSuffix, source_index, reserved_names, used_names);
            result.clips.push_back(std::move(mirrored));
            meta.push_back(ExpandedMeta{source_index, true});
        }
    }

    std::string bake_error;
    result.database = bake_motion_database(skeleton, result.clips, schema, options, &bake_error);
    if (!result.database.valid()) {
        result.error = bake_error.empty() ? "motion bake failed" : bake_error;
        return result;
    }

    for (MotionAsset& asset : result.database.assets) {
        if (asset.clip >= meta.size()) {
            result.error = "baked asset references an unknown clip";
            return result;
        }
        const ExpandedMeta& expanded = meta[asset.clip];
        const MotionClipSource& source = sources[expanded.source];
        asset.tag_mask = source.tag_mask | (expanded.mirrored ? kMotionTagMirror : 0u);
        asset.block_transition = source.block_transition;
    }

    result.manifest.format_version = 1;
    result.manifest.sample_rate = result.database.schema.sample_rate;
    result.manifest.skeleton_hash = result.database.skeleton_hash;
    result.manifest.schema_hash = result.database.schema.source_hash;
    result.manifest.baker_hash = result.database.baker_hash;
    result.manifest.database_hash = motion_database_hash(result.database);
    result.manifest.dimension_count = result.database.schema.dimension_count;
    result.manifest.pose_count = result.database.pose_count();
    result.manifest.asset_count = static_cast<u32>(result.database.assets.size());
    result.manifest.unique_value_count =
        static_cast<u32>(result.database.values.size() / result.database.schema.dimension_count);
    result.manifest.sum_weights = result.database.schema.sum_weights;
    result.manifest.kd_tree = !result.database.kd_nodes.empty();

    // Merge feature groups of the same kind in declaration order.
    for (const MotionFeatureSpec& feature : result.database.schema.features) {
        const std::string kind = kind_name(feature.kind);
        auto found = std::find_if(result.manifest.groups.begin(), result.manifest.groups.end(),
                                  [&](const MotionManifestGroup& group) { return group.kind == kind; });
        if (found == result.manifest.groups.end()) {
            result.manifest.groups.push_back(MotionManifestGroup{kind, 0, 0.0f, 0.0f});
            found = result.manifest.groups.end() - 1;
        }
        found->dimensions += feature.component_count;
        found->user_weight += feature.user_weight * static_cast<f32>(feature.component_count);
        f32 normalization = 0.0f;
        for (u32 component = 0; component < feature.component_count; ++component) {
            normalization += result.database.schema.feature_weight[feature.dimension + component];
        }
        found->normalization_weight += normalization;
    }

    result.manifest.assets.reserve(result.database.assets.size());
    for (const MotionAsset& asset : result.database.assets) {
        const ExpandedMeta& expanded = meta[asset.clip];
        const MotionClipSource& source = sources[expanded.source];
        MotionManifestAsset entry;
        entry.name = result.clips[asset.clip].name;
        entry.path = source.path;
        entry.tag_mask = asset.tag_mask;
        entry.mirrored = expanded.mirrored;
        entry.looping = asset.looping;
        entry.block_transition = asset.block_transition;
        entry.duration = asset.duration;
        entry.speed = asset.speed;
        entry.first_pose = asset.first_pose;
        entry.pose_count = asset.pose_count;
        entry.name_hash = asset.name_hash;
        entry.clip = asset.clip;
        result.manifest.assets.push_back(std::move(entry));
        if (expanded.mirrored) {
            ++result.manifest.mirrored_asset_count;
        }
    }

    if (write_manifest) {
        result.manifest_text = encode_motion_manifest(result.manifest);
    }
    result.ok = true;
    result.bake_ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
    return result;
}

std::string encode_motion_manifest(const MotionBuildManifest& manifest) {
    std::string out;
    out += "{\n";
    out += std::format("  \"format_version\": {},\n", manifest.format_version);
    out += std::format("  \"sample_rate\": {},\n", manifest.sample_rate);
    out += std::format("  \"skeleton_hash\": \"{:#010x}\",\n", manifest.skeleton_hash);
    out += std::format("  \"schema_hash\": \"{:#010x}\",\n", manifest.schema_hash);
    out += std::format("  \"baker_hash\": \"{:#010x}\",\n", manifest.baker_hash);
    out += std::format("  \"database_hash\": \"{:#018x}\",\n", manifest.database_hash);
    out += std::format("  \"dimension_count\": {},\n", manifest.dimension_count);
    out += std::format("  \"pose_count\": {},\n", manifest.pose_count);
    out += std::format("  \"asset_count\": {},\n", manifest.asset_count);
    out += std::format("  \"unique_value_count\": {},\n", manifest.unique_value_count);
    out += std::format("  \"mirrored_asset_count\": {},\n", manifest.mirrored_asset_count);
    out += std::format("  \"sum_weights\": {},\n", number(manifest.sum_weights));
    out += std::format("  \"kd_tree\": {},\n", manifest.kd_tree ? "true" : "false");

    out += "  \"groups\": [\n";
    for (usize index = 0; index < manifest.groups.size(); ++index) {
        const MotionManifestGroup& group = manifest.groups[index];
        out += "    {";
        out += std::format("\"kind\": \"{}\", \"dimensions\": {}, \"user_weight\": {}, "
                           "\"normalization_weight\": {}",
                           json_escape(group.kind), group.dimensions, number(group.user_weight),
                           number(group.normalization_weight));
        out += "}";
        out += index + 1 == manifest.groups.size() ? "\n" : ",\n";
    }
    out += "  ],\n";

    out += "  \"assets\": [\n";
    for (usize index = 0; index < manifest.assets.size(); ++index) {
        const MotionManifestAsset& asset = manifest.assets[index];
        out += "    {";
        out += std::format(
            "\"name\": \"{}\", \"path\": \"{}\", \"clip\": {}, \"name_hash\": \"{:#010x}\", "
            "\"tags\": \"{}\", \"tag_mask\": {}, \"mirrored\": {}, \"looping\": {}, "
            "\"block_transition\": {}, \"duration\": {}, \"speed\": {}, \"first_pose\": {}, "
            "\"pose_count\": {}",
            json_escape(asset.name), json_escape(asset.path), asset.clip, asset.name_hash,
            motion_tag_list(asset.tag_mask), asset.tag_mask, asset.mirrored ? "true" : "false",
            asset.looping ? "true" : "false", asset.block_transition ? "true" : "false",
            number(asset.duration), number(asset.speed), asset.first_pose, asset.pose_count);
        out += "}";
        out += index + 1 == manifest.assets.size() ? "\n" : ",\n";
    }
    out += "  ]\n";
    out += "}\n";
    return out;
}

bool save_motion_manifest(const std::filesystem::path& path, const MotionBuildManifest& manifest,
                          std::string* error) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "failed to open motion manifest for writing: " + path.string();
        }
        return false;
    }
    const std::string text = encode_motion_manifest(manifest);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) {
        if (error != nullptr) {
            *error = "failed to write motion manifest: " + path.string();
        }
        return false;
    }
    return true;
}

std::filesystem::path motion_manifest_path(const std::filesystem::path& database) {
    return std::filesystem::path(database.string() + ".manifest.json");
}

} // namespace whale::anim
