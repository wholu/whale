#include "whale/animation/MotionDatabase.h"

#include "whale/animation/MotionQuery.h"
#include "whale/animation/Sampler.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <type_traits>

namespace whale::anim {
namespace {

constexpr u64 kSectionAlignment = 16;
constexpr u64 kFnvPrime = 1099511628211ull;

[[nodiscard]] constexpr u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

struct Hash128Local {
    u64 hi = 14695981039346656037ull;
    u64 lo = 0x9E3779B97F4A7C15ull;

    [[nodiscard]] constexpr bool operator==(const Hash128Local&) const = default;
};

void hash_bytes(Hash128Local& hash, const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    for (usize index = 0; index < size; ++index) {
        const u64 value = bytes[index];
        hash.lo ^= value;
        hash.lo *= kFnvPrime;
        hash.hi ^= value + 0x9E3779B97F4A7C15ull;
        hash.hi *= kFnvPrime;
        hash.hi ^= hash.lo >> 29;
    }
}

template <typename T>
void hash_value(Hash128Local& hash, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    hash_bytes(hash, &value, sizeof(T));
}

void hash_float(Hash128Local& hash, f32 value) {
    hash_value(hash, std::bit_cast<u32>(value));
}

[[nodiscard]] u64 hash_finish(const Hash128Local& hash) {
    return hash.hi ^ (hash.lo + 0x9E3779B97F4A7C15ull + (hash.hi << 6) + (hash.hi >> 2));
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] bool range_ok(u64 offset, u64 count, u64 element_size, u64 size) {
    if (offset > size) {
        return false;
    }
    const u64 available = size - offset;
    return element_size == 0 || count <= available / element_size;
}

[[nodiscard]] u32 clip_sample_count(const Clip& clip, u16 sample_rate) {
    const f32 rate = static_cast<f32>(sample_rate);
    const f32 duration = clip.duration > 0.0f ? clip.duration : 0.0f;
    const f32 exact = duration * rate;
    u32 count = 0;
    if (clip.loop) {
        count = static_cast<u32>(std::lround(exact));
        count = std::max(count, 1u);
    } else {
        count = static_cast<u32>(std::lround(exact)) + 1u;
        count = std::max(count, 2u);
    }
    return std::min(count, 65535u);
}

// A clip the sampler cannot index is rejected rather than baked into a dead
// asset.
//

// sampler can't index instead of asserting
// style, refuses an asset class its sampler
// cannot handle and reports it, so a database never carries an entry that can
// only assert later. Whale's failure mode is the silent one instead of an assert:
// a non-positive duration is clamped to zero inside clip_sample_count, so the
// bake emits a one-pose asset whose duration and speed are both zero. Such an
// asset can never be chosen again - its "jump" from the continuing pose is zero,
// so passes_filters rejects it - which makes it dead weight in the image and a
// misleading entry in the manifest. A clip shorter than one sample period has the
// same shape: its non-looping sample grid is forced to two entries and the second
// lands past the clip's own end.
//
// Returns an empty string when the clip is indexable, else the reason.
[[nodiscard]] std::string unindexable_clip_reason(const Clip& clip, u32 sample_count, f32 rate,
                                                 u32 clip_index) {
    const std::string label = clip.name.empty() ? ("clip #" + std::to_string(clip_index))
                                                : ("clip '" + clip.name + "'");
    if (!(clip.duration > 0.0f)) {
        return label + " has a non-positive duration and cannot be sampled";
    }
    if (!clip.loop) {
        // The grid's last entry must still land inside the clip.
        const f32 last_sample_time = static_cast<f32>(sample_count - 1u) / rate;
        if (last_sample_time > clip.duration + 1.0e-4f) {
            return label + " is shorter than one sample period at " + std::to_string(rate) + " Hz";
        }
    }
    return {};
}

void sample_globals(const Clip& clip, const Skeleton& skeleton, f32 time, Pose& pose,
                    Mat4* globals) {
    pose.reset_to_bind(skeleton);
    sample_clip(clip, time, pose);
    compose_global(pose, skeleton, std::span<Mat4>(globals, kMaxBones));
}

void collect_foot_data(const MotionSchema& schema, const Mat4* globals,
                       std::vector<Vec3>& positions) {
    positions.clear();
    for (const MotionFeatureSpec& feature : schema.features) {
        if (feature.kind != MotionFeatureKind::Foot) {
            continue;
        }
        Vec3 position{};
        if (feature.bone != kInvalidBone && feature.bone < kMaxBones) {
            position = {globals[feature.bone].m[12], globals[feature.bone].m[13],
                        globals[feature.bone].m[14]};
        }
        positions.push_back(position);
    }
}

void collect_trajectories(const Clip& clip, const Skeleton& skeleton, const MotionSchema& schema,
                          f32 time, std::vector<MotionTrajectoryPoint>& points) {
    points.clear();
    for (const MotionFeatureSpec& feature : schema.features) {
        if (feature.kind != MotionFeatureKind::Trajectory) {
            continue;
        }
        f32 future_time = time + feature.sample_offset;
        future_time = clip.loop ? wrap_clip_time(future_time, clip.duration, true)
                                : std::clamp(future_time, 0.0f, std::max(clip.duration, 0.0f));
        const Transform root = sample_root(clip, skeleton, future_time);
        points.push_back(MotionTrajectoryPoint{root.position, root.rotation.rotate(Vec3::unit_z())});
    }
}

[[nodiscard]] u32 clip_name_hash(const Clip& clip) {
    return clip.name.empty() ? 0u : hash_name(clip.name);
}

// Fixed-layout records for the .kmm image. Every field is explicit and padding
// is zeroed before writing, so the bytes never depend on stack contents.
struct MotionFeatureDisk {
    u8 kind = 0;
    u8 component_count = 0;
    u16 bone = kInvalidBone;
    f32 sample_offset = 0.0f;
    f32 user_weight = 1.0f;
    u16 dimension = 0;
    u16 reserved = 0;
};
struct MotionPoseDisk {
    u32 value_offset = 0;
    u16 asset = 0;
    u16 sample = 0;
    u32 flags = 0;
    f32 cost_addend = 0.0f;
    u32 reserved = 0;
};
struct MotionAssetDisk {
    u16 clip = kInvalidClip;
    u16 flags = 0;
    u32 first_pose = 0;
    u32 pose_count = 0;
    u32 name_hash = 0;
    f32 duration = 0.0f;
    f32 speed = 0.0f;
    u32 tag_mask = 0; // reserved (zero) in minor 0
};
struct MotionKdNodeDisk {
    u8 axis = 0;
    u8 is_leaf = 0;
    u16 count = 0;
    f32 split = 0.0f;
    u32 left = 0;
    u32 right = 0;
    u32 first = 0;
};
struct MotionDatabaseHeader {
    u32 magic = kMotionDatabaseMagic;
    u16 major = kMotionDatabaseMajor;
    u16 minor = kMotionDatabaseMinor;
    u16 header_size = 0;
    u16 reserved0 = 0;
    u32 flags = 0;
    u32 skeleton_hash = 0;
    u32 schema_hash = 0;
    u32 baker_hash = 0;
    u32 feature_count = 0;
    u32 dimension_count = 0;
    u32 weight_count = 0;
    u32 value_count = 0;
    u32 pose_count = 0;
    u32 asset_count = 0;
    u32 kd_node_count = 0;
    u32 kd_index_count = 0;
    u16 sample_rate = kMotionSampleRate;
    u16 reserved1 = 0;
    u64 feature_offset = 0;
    u64 weight_offset = 0;
    u64 value_offset = 0;
    u64 pose_offset = 0;
    u64 asset_offset = 0;
    u64 kd_node_offset = 0;
    u64 kd_index_offset = 0;
    u64 file_size = 0;
    u64 payload_hash = 0;
    u64 reserved2 = 0;
};

static_assert(std::is_trivially_copyable_v<MotionFeatureDisk>);
static_assert(std::is_trivially_copyable_v<MotionPoseDisk>);
static_assert(std::is_trivially_copyable_v<MotionAssetDisk>);
static_assert(std::is_trivially_copyable_v<MotionKdNodeDisk>);
static_assert(std::is_trivially_copyable_v<MotionDatabaseHeader>);

[[nodiscard]] u64 payload_hash(std::span<const u8> bytes) {
    constexpr usize hash_offset = offsetof(MotionDatabaseHeader, payload_hash);
    constexpr usize hash_size = sizeof(u64);
    const u8 zeros[hash_size] = {};
    Hash128Local hasher;
    hasher.hi = 14695981039346656037ull;
    hasher.lo = 0x9E3779B97F4A7C15ull;
    hash_bytes(hasher, bytes.data(), hash_offset);
    hash_bytes(hasher, zeros, hash_size);
    hash_bytes(hasher, bytes.data() + hash_offset + hash_size,
               bytes.size() - hash_offset - hash_size);
    return hash_finish(hasher);
}

} // namespace

const char* motion_tag_name(u32 bit) {
    static constexpr const char* kNames[kMotionTagBitCount] = {
        "idle", "walk", "run", "sprint", "turn", "crouch", "jump", "strafe", "mirror",
    };
    return bit < kMotionTagBitCount ? kNames[bit] : "";
}

u32 motion_tag_from_name(std::string_view name) {
    for (u32 bit = 0; bit < kMotionTagBitCount; ++bit) {
        if (name == motion_tag_name(bit)) {
            return 1u << bit;
        }
    }
    return 0;
}

std::string motion_tag_list(u32 mask) {
    std::string text;
    for (u32 bit = 0; bit < kMotionTagBitCount; ++bit) {
        if ((mask & (1u << bit)) == 0) {
            continue;
        }
        if (!text.empty()) {
            text.push_back('|');
        }
        text += motion_tag_name(bit);
    }
    return text.empty() ? std::string("none") : text;
}

bool MotionSchema::finalize() {
    u32 dimension = 0;
    for (MotionFeatureSpec& feature : features) {
        if (feature.component_count == 0 || feature.component_count > 32) {
            return false;
        }
        if (dimension + feature.component_count > 0xFFFFu) {
            return false;
        }
        feature.dimension = static_cast<u16>(dimension);
        dimension += feature.component_count;
    }
    dimension_count = dimension;
    feature_weight.assign(dimension, 0.0f);
    sum_weights = 0.0f;
    for (const MotionFeatureSpec& feature : features) {
        for (u32 component = 0; component < feature.component_count; ++component) {
            feature_weight[feature.dimension + component] = feature.user_weight;
            sum_weights += feature.user_weight;
        }
    }
    source_hash = motion_schema_hash(*this);
    return dimension != 0;
}

void MotionSchema::clear_normalization() {
    feature_weight.assign(dimension_count, 0.0f);
    sum_weights = 0.0f;
    for (const MotionFeatureSpec& feature : features) {
        for (u32 component = 0; component < feature.component_count; ++component) {
            feature_weight[feature.dimension + component] = feature.user_weight;
            sum_weights += feature.user_weight;
        }
    }
}

u32 motion_schema_hash(const MotionSchema& schema) {
    Hash128Local hash;
    hash_value(hash, schema.sample_rate);
    hash_value(hash, static_cast<u32>(schema.features.size()));
    for (const MotionFeatureSpec& feature : schema.features) {
        hash_value(hash, static_cast<u8>(feature.kind));
        hash_value(hash, feature.component_count);
        hash_value(hash, feature.bone);
        hash_float(hash, feature.sample_offset);
        hash_float(hash, feature.user_weight);
        hash_value(hash, feature.dimension);
    }
    return static_cast<u32>(hash_finish(hash));
}

u32 motion_skeleton_hash(const Skeleton& skeleton) {
    Hash128Local hash;
    hash_value(hash, static_cast<u32>(skeleton.bone_count()));
    for (const Bone& bone : skeleton.bones) {
        hash_value(hash, bone.parent);
        hash_value(hash, bone.name_hash);
        hash_float(hash, bone.bind_local.position.x);
        hash_float(hash, bone.bind_local.position.y);
        hash_float(hash, bone.bind_local.position.z);
        hash_float(hash, bone.bind_local.rotation.x);
        hash_float(hash, bone.bind_local.rotation.y);
        hash_float(hash, bone.bind_local.rotation.z);
        hash_float(hash, bone.bind_local.rotation.w);
        hash_float(hash, bone.bind_local.scale.x);
        hash_float(hash, bone.bind_local.scale.y);
        hash_float(hash, bone.bind_local.scale.z);
    }
    return static_cast<u32>(hash_finish(hash));
}

MotionSchema make_default_motion_schema(const Skeleton& skeleton) {
    MotionSchema schema;
    schema.sample_rate = kMotionSampleRate;

    constexpr f32 kTrajectoryOffsets[] = {0.0f, 0.25f, 0.5f, 1.0f};
    for (const f32 offset : kTrajectoryOffsets) {
        MotionFeatureSpec feature;
        feature.kind = MotionFeatureKind::Trajectory;
        feature.component_count = 4; // XY position + XY facing
        feature.sample_offset = offset;
        feature.user_weight = 1.0f;
        schema.features.push_back(feature);
    }

    constexpr const char* kPoseBones[] = {"pelvis", "head", "hand_l", "hand_r", "foot_l", "foot_r"};
    for (const char* name : kPoseBones) {
        MotionFeatureSpec feature;
        feature.kind = MotionFeatureKind::Pose;
        feature.component_count = 3;
        feature.bone = skeleton.find_bone(hash_name(name));
        // Rigs generated by the demo asset use "hips" for the pelvis. Treat it
        // as the same feature group so the default layout stays 46 dimensions.
        if (feature.bone == kInvalidBone && std::string_view(name) == "pelvis") {
            feature.bone = skeleton.find_bone(hash_name("hips"));
        }
        feature.user_weight = feature.bone == kInvalidBone ? 0.0f : 0.7f;
        schema.features.push_back(feature);
    }

    constexpr const char* kFootBones[] = {"foot_l", "foot_r"};
    for (const char* name : kFootBones) {
        MotionFeatureSpec feature;
        feature.kind = MotionFeatureKind::Foot;
        feature.component_count = 5; // XYZ position + XY velocity
        feature.bone = skeleton.find_bone(hash_name(name));
        feature.user_weight = feature.bone == kInvalidBone ? 0.0f : 1.2f;
        schema.features.push_back(feature);
    }

    MotionFeatureSpec velocity;
    velocity.kind = MotionFeatureKind::Velocity;
    velocity.component_count = 2; // root XY
    velocity.bone = skeleton.root();
    velocity.user_weight = 1.0f;
    schema.features.push_back(velocity);

    static_cast<void>(schema.finalize());
    return schema;
}

bool MotionDatabase::valid() const {
    if (schema.dimension_count == 0 || poses.empty() || assets.empty()) {
        return false;
    }
    if (values.size() % schema.dimension_count != 0) {
        return false;
    }
    if (schema.feature_weight.size() != schema.dimension_count) {
        return false;
    }
    for (const MotionPose& pose : poses) {
        if (pose.value_offset % schema.dimension_count != 0) {
            return false;
        }
        if (pose.value_offset + schema.dimension_count > values.size()) {
            return false;
        }
        if (pose.asset >= assets.size()) {
            return false;
        }
    }
    for (const MotionAsset& asset : assets) {
        if (asset.first_pose > poses.size() ||
            asset.pose_count > poses.size() - asset.first_pose) {
            return false;
        }
    }

    if (kd_nodes.empty()) {
        return kd_indices.empty();
    }
    if (kd_indices.empty()) {
        return false;
    }

    for (usize index = 0; index < kd_nodes.size(); ++index) {
        const MotionKdNode& node = kd_nodes[index];
        if (node.is_leaf != 0) {
            if (node.first > kd_indices.size() || node.count > kd_indices.size() - node.first) {
                return false;
            }
            continue;
        }
        if (node.axis >= schema.dimension_count || !std::isfinite(node.split) ||
            node.left >= kd_nodes.size() || node.right >= kd_nodes.size()) {
            return false;
        }
        if (node.left == node.right || node.left == index || node.right == index) {
            return false;
        }
    }
    for (const u32 pose : kd_indices) {
        if (pose >= poses.size()) {
            return false;
        }
    }

    // Reachability DFS. A shared child is rejected as a second parent, a back
    // edge is rejected as a cycle, and the depth cap bounds a degenerate chain.
    std::vector<u8> state(kd_nodes.size(), 0);
    struct Visit {
        u32 node = 0;
        u32 depth = 0;
        bool exit = false;
    };
    std::vector<Visit> stack;
    stack.push_back(Visit{0, 1, false});
    usize reached = 0;
    while (!stack.empty()) {
        const Visit visit = stack.back();
        stack.pop_back();
        if (visit.exit) {
            state[visit.node] = 2;
            continue;
        }
        if (state[visit.node] != 0) {
            return false;
        }
        state[visit.node] = 1;
        ++reached;
        stack.push_back(Visit{visit.node, visit.depth, true});
        const MotionKdNode& node = kd_nodes[visit.node];
        if (node.is_leaf != 0) {
            continue;
        }
        if (visit.depth >= kMaxMotionKdDepth) {
            return false;
        }
        stack.push_back(Visit{node.right, visit.depth + 1, false});
        stack.push_back(Visit{node.left, visit.depth + 1, false});
    }
    return reached == kd_nodes.size();
}

const f32* MotionDatabase::frame(u32 pose) const {
    if (pose >= poses.size()) {
        return nullptr;
    }
    const u32 offset = poses[pose].value_offset;
    if (offset + schema.dimension_count > values.size()) {
        return nullptr;
    }
    return values.data() + offset;
}

const MotionAsset* MotionDatabase::asset_for_pose(u32 pose, u16* sample) const {
    if (pose >= poses.size()) {
        return nullptr;
    }
    const MotionPose& entry = poses[pose];
    if (entry.asset >= assets.size()) {
        return nullptr;
    }
    if (sample != nullptr) {
        *sample = entry.sample;
    }
    return &assets[entry.asset];
}

MotionDatabase bake_motion_database(const Skeleton& skeleton, std::span<const Clip> clips,
                                    const MotionSchema& schema, const MotionBakeOptions& options,
                                    std::string* error) {
    MotionDatabase database;
    if (skeleton.empty()) {
        set_error(error, "motion bake needs a non-empty skeleton");
        return database;
    }
    if (clips.empty()) {
        set_error(error, "motion bake needs at least one clip");
        return database;
    }
    if (options.sample_rate == 0) {
        // Every sample time is sample_index / sample_rate; a zero rate turns
        // the whole bake into 0/0 and silently produces a degenerate database.
        set_error(error, "motion bake sample rate must be positive");
        return database;
    }

    database.schema = schema;
    database.schema.sample_rate = options.sample_rate;
    if (!database.schema.finalize()) {
        set_error(error, "motion schema is invalid");
        return database;
    }
    const u32 dimensions = database.schema.dimension_count;
    database.skeleton_hash = motion_skeleton_hash(skeleton);

    std::vector<u32> order(clips.size());
    for (u32 index = 0; index < order.size(); ++index) {
        order[index] = index;
    }
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        const u32 hash_a = clip_name_hash(clips[a]);
        const u32 hash_b = clip_name_hash(clips[b]);
        if (hash_a != hash_b) {
            return hash_a < hash_b;
        }
        if (clips[a].name != clips[b].name) {
            return clips[a].name < clips[b].name;
        }
        return a < b;
    });

    const f32 rate = static_cast<f32>(options.sample_rate);
    const f32 dt = rate > 0.0f ? 1.0f / rate : kMotionSampleTime;

    std::vector<f32> raw;
    std::vector<MotionPose> poses;
    std::vector<MotionAsset> assets;
    std::vector<Vec3> foot_positions;
    std::vector<Vec3> foot_velocities;
    std::vector<MotionTrajectoryPoint> trajectories;

    Pose pose;
    Pose other_pose;
    Mat4 globals[kMaxBones];
    Mat4 other_globals[kMaxBones];
    std::vector<f32> frame(dimensions, 0.0f);

    for (const u32 clip_index : order) {
        const Clip& clip = clips[clip_index];
        const u32 sample_count = clip_sample_count(clip, options.sample_rate);
        const std::string unindexable = unindexable_clip_reason(clip, sample_count, rate, clip_index);
        if (!unindexable.empty()) {
            set_error(error, "motion " + unindexable);
            return database;
        }
        const u32 first_pose = static_cast<u32>(poses.size());

        f32 speed_sum = 0.0f;
        for (u32 sample = 0; sample < sample_count; ++sample) {
            const f32 time = static_cast<f32>(sample) / rate;
            sample_globals(clip, skeleton, time, pose, globals);

            const Transform root = sample_root(clip, skeleton, time);
            const Vec3 root_position = root.position;
            const Quat root_rotation = root.rotation;

            const bool backward = !clip.loop && time + dt > clip.duration + 1.0e-6f;
            f32 other_time = backward ? std::max(0.0f, time - dt) : time + dt;
            if (clip.loop) {
                other_time = wrap_clip_time(other_time, clip.duration, true);
            } else {
                other_time = std::clamp(other_time, 0.0f, std::max(clip.duration, 0.0f));
            }
            sample_globals(clip, skeleton, other_time, other_pose, other_globals);

            const Vec3 root_other = sample_root(clip, skeleton, other_time).position;
            const Vec3 root_velocity = backward ? (root_position - root_other) / dt
                                                : (root_other - root_position) / dt;
            speed_sum += length(Vec2{root_velocity.x, root_velocity.z});

            collect_foot_data(database.schema, globals, foot_positions);
            foot_velocities.resize(foot_positions.size());
            u32 foot_index = 0;
            for (const MotionFeatureSpec& feature : database.schema.features) {
                if (feature.kind != MotionFeatureKind::Foot) {
                    continue;
                }
                const Vec3 current =
                    (feature.bone != kInvalidBone && feature.bone < kMaxBones)
                        ? Vec3{globals[feature.bone].m[12], globals[feature.bone].m[13],
                               globals[feature.bone].m[14]}
                        : Vec3{};
                const Vec3 next =
                    (feature.bone != kInvalidBone && feature.bone < kMaxBones)
                        ? Vec3{other_globals[feature.bone].m[12], other_globals[feature.bone].m[13],
                               other_globals[feature.bone].m[14]}
                        : Vec3{};
                foot_velocities[foot_index] = backward ? (current - next) / dt : (next - current) / dt;
                ++foot_index;
            }

            collect_trajectories(clip, skeleton, database.schema, time, trajectories);
            extract_motion_features(database.schema, skeleton, pose, root_position, root_rotation,
                                    root_velocity, foot_positions, foot_velocities, trajectories,
                                    frame);
            // A non-finite feature must stop the bake. It used to be written straight into the
            // image, where the textbook-mean normalization turned the whole dimension weight
            // into NaN and the dedup map compared NaN keys - an ordering that is not a strict
            // weak ordering, so std::map lookups are undefined behaviour. Measured on a clip
            // with one NaN keyframe: error was empty, valid() said yes, and every value and
            // weight in the 46-dimension layout was NaN.
            for (const f32 value : frame) {
                if (!std::isfinite(value)) {
                    set_error(error, "clip '" + clip.name + "' produced a non-finite feature frame at t=" +
                                         std::to_string(time));
                    return database;
                }
            }
            raw.insert(raw.end(), frame.begin(), frame.end());

            MotionPose entry;
            entry.asset = static_cast<u16>(assets.size());
            entry.sample = static_cast<u16>(sample);
            entry.flags = 0;
            if (clip.loop) {
                if (sample == 0) {
                    entry.flags |= kMotionFrameLoopStart;
                }
                if (sample + 1 == sample_count) {
                    entry.flags |= kMotionFrameLoopEnd;
                }
            }
            poses.push_back(entry);
        }

        MotionAsset asset;
        asset.clip = static_cast<u16>(clip_index);
        asset.first_pose = first_pose;
        asset.pose_count = sample_count;
        asset.looping = clip.loop;
        asset.name_hash = clip_name_hash(clip);
        asset.duration = clip.duration;
        asset.speed = sample_count > 0 ? speed_sum / static_cast<f32>(sample_count) : 0.0f;
        assets.push_back(asset);
    }

    const u32 frame_count = static_cast<u32>(poses.size());
    std::vector<f64> sum(dimensions, 0.0);
    std::vector<f64> sum_squares(dimensions, 0.0);
    for (u32 frame_index = 0; frame_index < frame_count; ++frame_index) {
        const f32* values = raw.data() + static_cast<usize>(frame_index) * dimensions;
        for (u32 dimension = 0; dimension < dimensions; ++dimension) {
            const f64 value = values[dimension];
            sum[dimension] += value;
            sum_squares[dimension] += value * value;
        }
    }

    std::vector<f32> weight(dimensions, 0.0f);
    f32 sum_weights = 0.0f;
    for (u32 dimension = 0; dimension < dimensions; ++dimension) {
        const f64 mean = sum[dimension] / static_cast<f64>(frame_count);
        f64 variance = sum_squares[dimension] / static_cast<f64>(frame_count) - mean * mean;
        variance = std::max(variance, 0.0);
        if (options.exclude_zero_variance && variance < options.variance_epsilon) {
            weight[dimension] = 0.0f;
        } else {
            const f32 user = database.schema.feature_weight[dimension];
            weight[dimension] =
                (user * user) / (static_cast<f32>(variance) + 1.0e-6f);
        }
        sum_weights += weight[dimension];
    }
    if (!(sum_weights > 0.0f)) {
        sum_weights = 1.0f;
    }
    database.schema.feature_weight = weight;
    database.schema.sum_weights = sum_weights;

    std::map<std::vector<f32>, u32> dedup;
    std::vector<f32> normalized(dimensions, 0.0f);
    for (u32 frame_index = 0; frame_index < frame_count; ++frame_index) {
        const f32* source = raw.data() + static_cast<usize>(frame_index) * dimensions;
        for (u32 dimension = 0; dimension < dimensions; ++dimension) {
            normalized[dimension] = source[dimension] * std::sqrt(weight[dimension]);
        }
        const auto existing = dedup.find(normalized);
        if (existing != dedup.end()) {
            poses[frame_index].value_offset = existing->second;
        } else {
            const u32 offset = static_cast<u32>(database.values.size());
            database.values.insert(database.values.end(), normalized.begin(), normalized.end());
            dedup.emplace(normalized, offset);
            poses[frame_index].value_offset = offset;
        }
    }

    database.poses = std::move(poses);
    database.assets = std::move(assets);

    Hash128Local baker;
    hash_value(baker, kMotionDatabaseMajor);
    hash_value(baker, kMotionDatabaseMinor);
    hash_value(baker, database.skeleton_hash);
    hash_value(baker, database.schema.source_hash);
    database.baker_hash = static_cast<u32>(hash_finish(baker));

    if (options.build_kd_tree) {
        build_motion_kd_tree(database, options.kd_leaf_size);
    }
    return database;
}

void build_motion_kd_tree(MotionDatabase& database, u32 leaf_size) {
    database.kd_nodes.clear();
    database.kd_indices.clear();
    if (!database.valid()) {
        return;
    }

    const u32 dimensions = database.schema.dimension_count;
    const u32 count = database.pose_count();
    // MotionKdNode::axis is a u8, so a schema wider than 256 dimensions cannot name its
    // widest axis: truncating it mod 256 split the tree on an unrelated dimension and valid()
    // still accepted the image (measured on a 300 dimension schema whose widest axis was 280:
    // the root reported axis 24). Splitting is limited to the dimensions the field can name;
    // the remaining ones still contribute through a leaf's linear scan.
    const u32 axis_count = std::min<u32>(dimensions, 256u);
    // MotionKdNode::count is a u16: a bigger leaf reports only its low 16 bits, which leaves
    // most of a large database unreachable in the tree while valid() still passes (measured:
    // 70000 poses in one leaf reported count 4464).
    const u32 leaf = std::min(std::max(leaf_size, 1u), 65535u);
    database.kd_indices.resize(count);
    for (u32 index = 0; index < count; ++index) {
        database.kd_indices[index] = index;
    }

    const auto value_at = [&](u32 pose, u32 dimension) -> f32 {
        return database.frame(pose)[dimension];
    };

    std::function<u32(u32, u32)> build = [&](u32 first, u32 length) -> u32 {
        MotionKdNode node;
        if (length <= leaf) {
            node.is_leaf = 1;
            node.count = static_cast<u16>(length);
            node.first = first;
            database.kd_nodes.push_back(node);
            return static_cast<u32>(database.kd_nodes.size() - 1);
        }

        u32 best_axis = 0;
        f32 best_spread = -1.0f;
        for (u32 axis = 0; axis < axis_count; ++axis) {
            f32 minimum = value_at(database.kd_indices[first], axis);
            f32 maximum = minimum;
            for (u32 index = first + 1; index < first + length; ++index) {
                const f32 value = value_at(database.kd_indices[index], axis);
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
            }
            const f32 spread = maximum - minimum;
            if (spread > best_spread) {
                best_spread = spread;
                best_axis = axis;
            }
        }
        if (!(best_spread > 0.0f)) {
            if (length <= 65535u) {
                node.is_leaf = 1;
                node.count = static_cast<u16>(length);
                node.first = first;
                database.kd_nodes.push_back(node);
                return static_cast<u32>(database.kd_nodes.size() - 1);
            }
            // Every dimension is constant, so no axis orders this range - but a leaf cannot
            // hold more than 65535 poses and the low bits of the count would leave the rest
            // out of the tree entirely. Split the range in place instead; the index order is
            // already deterministic (measured: 70000 constant poses in one leaf reported
            // count 4464 and 65536 of them became unreachable while valid() still passed).
            best_axis = 0;
        }

        std::stable_sort(database.kd_indices.begin() + first,
                         database.kd_indices.begin() + first + length,
                         [&](u32 a, u32 b) {
                             const f32 value_a = value_at(a, best_axis);
                             const f32 value_b = value_at(b, best_axis);
                             if (value_a != value_b) {
                                 return value_a < value_b;
                             }
                             return a < b;
                         });

        const u32 middle = length / 2;
        const f32 split = value_at(database.kd_indices[first + middle], best_axis);
        node.axis = static_cast<u8>(best_axis);
        node.split = split;
        database.kd_nodes.push_back(node);
        const u32 node_index = static_cast<u32>(database.kd_nodes.size() - 1);
        const u32 left = build(first, middle);
        const u32 right = build(first + middle, length - middle);
        database.kd_nodes[node_index].left = left;
        database.kd_nodes[node_index].right = right;
        return node_index;
    };

    if (count != 0) {
        static_cast<void>(build(0, count));
    }
}

u64 motion_database_hash(const MotionDatabase& database) {
    Hash128Local hash;
    hash_value(hash, database.skeleton_hash);
    hash_value(hash, database.baker_hash);
    hash_value(hash, database.schema.source_hash);
    hash_value(hash, database.schema.dimension_count);
    hash_value(hash, database.schema.sample_rate);
    for (const MotionFeatureSpec& feature : database.schema.features) {
        hash_value(hash, static_cast<u8>(feature.kind));
        hash_value(hash, feature.component_count);
        hash_value(hash, feature.bone);
        hash_float(hash, feature.sample_offset);
        hash_float(hash, feature.user_weight);
        hash_value(hash, feature.dimension);
    }
    for (const f32 weight : database.schema.feature_weight) {
        hash_float(hash, weight);
    }
    for (const f32 value : database.values) {
        hash_float(hash, value);
    }
    for (const MotionPose& pose : database.poses) {
        hash_value(hash, pose.value_offset);
        hash_value(hash, pose.asset);
        hash_value(hash, pose.sample);
        hash_value(hash, pose.flags);
        hash_float(hash, pose.cost_addend);
    }
    for (const MotionAsset& asset : database.assets) {
        hash_value(hash, asset.clip);
        hash_value(hash, asset.first_pose);
        hash_value(hash, asset.pose_count);
        hash_value(hash, static_cast<u8>(asset.looping));
        hash_value(hash, static_cast<u8>(asset.block_transition));
        hash_value(hash, asset.name_hash);
        hash_float(hash, asset.duration);
        hash_float(hash, asset.speed);
        hash_value(hash, asset.tag_mask);
    }
    for (const MotionKdNode& node : database.kd_nodes) {
        hash_value(hash, node.axis);
        hash_value(hash, node.is_leaf);
        hash_value(hash, node.count);
        hash_float(hash, node.split);
        hash_value(hash, node.left);
        hash_value(hash, node.right);
        hash_value(hash, node.first);
    }
    for (const u32 index : database.kd_indices) {
        hash_value(hash, index);
    }
    return hash_finish(hash);
}

std::vector<u8> encode_motion_database(const MotionDatabase& database, std::string* error) {
    std::vector<u8> empty;
    if (!database.valid()) {
        set_error(error, "cannot encode an invalid motion database");
        return empty;
    }
    if (database.schema.features.size() > 0xFFFFFFFFu) {
        set_error(error, "too many motion features");
        return empty;
    }

    MotionDatabaseHeader header;
    header = {};
    header.magic = kMotionDatabaseMagic;
    header.major = kMotionDatabaseMajor;
    header.minor = kMotionDatabaseMinor;
    header.header_size = static_cast<u16>(sizeof(MotionDatabaseHeader));
    header.skeleton_hash = database.skeleton_hash;
    header.schema_hash = database.schema.source_hash;
    header.baker_hash = database.baker_hash;
    header.feature_count = static_cast<u32>(database.schema.features.size());
    header.dimension_count = database.schema.dimension_count;
    header.weight_count = static_cast<u32>(database.schema.feature_weight.size());
    header.value_count = static_cast<u32>(database.values.size());
    header.pose_count = static_cast<u32>(database.poses.size());
    header.asset_count = static_cast<u32>(database.assets.size());
    header.kd_node_count = static_cast<u32>(database.kd_nodes.size());
    header.kd_index_count = static_cast<u32>(database.kd_indices.size());
    header.sample_rate = database.schema.sample_rate;

    u64 offset = sizeof(MotionDatabaseHeader);
    header.feature_offset = align_up(offset, kSectionAlignment);
    offset = header.feature_offset + header.feature_count * sizeof(MotionFeatureDisk);
    header.weight_offset = align_up(offset, kSectionAlignment);
    offset = header.weight_offset + header.weight_count * sizeof(f32);
    header.value_offset = align_up(offset, kSectionAlignment);
    offset = header.value_offset + static_cast<u64>(header.value_count) * sizeof(f32);
    header.pose_offset = align_up(offset, kSectionAlignment);
    offset = header.pose_offset + static_cast<u64>(header.pose_count) * sizeof(MotionPoseDisk);
    header.asset_offset = align_up(offset, kSectionAlignment);
    offset = header.asset_offset + static_cast<u64>(header.asset_count) * sizeof(MotionAssetDisk);
    header.kd_node_offset = align_up(offset, kSectionAlignment);
    offset = header.kd_node_offset + static_cast<u64>(header.kd_node_count) * sizeof(MotionKdNodeDisk);
    header.kd_index_offset = align_up(offset, kSectionAlignment);
    offset = header.kd_index_offset + static_cast<u64>(header.kd_index_count) * sizeof(u32);
    header.file_size = offset;

    std::vector<u8> bytes(static_cast<usize>(offset), 0);
    const auto write_at = [&](u64 at, const void* source, usize size) {
        std::memcpy(bytes.data() + static_cast<usize>(at), source, size);
    };

    std::vector<MotionFeatureDisk> features(header.feature_count);
    for (usize index = 0; index < features.size(); ++index) {
        MotionFeatureDisk disk;
        disk = {};
        const MotionFeatureSpec& source = database.schema.features[index];
        disk.kind = static_cast<u8>(source.kind);
        disk.component_count = source.component_count;
        disk.bone = source.bone;
        disk.sample_offset = source.sample_offset;
        disk.user_weight = source.user_weight;
        disk.dimension = source.dimension;
        features[index] = disk;
    }
    if (!features.empty()) {
        write_at(header.feature_offset, features.data(), features.size() * sizeof(MotionFeatureDisk));
    }
    if (!database.schema.feature_weight.empty()) {
        write_at(header.weight_offset, database.schema.feature_weight.data(),
                 database.schema.feature_weight.size() * sizeof(f32));
    }
    if (!database.values.empty()) {
        write_at(header.value_offset, database.values.data(), database.values.size() * sizeof(f32));
    }

    std::vector<MotionPoseDisk> poses(header.pose_count);
    for (usize index = 0; index < poses.size(); ++index) {
        MotionPoseDisk disk;
        disk = {};
        const MotionPose& source = database.poses[index];
        disk.value_offset = source.value_offset;
        disk.asset = source.asset;
        disk.sample = source.sample;
        disk.flags = source.flags;
        disk.cost_addend = source.cost_addend;
        poses[index] = disk;
    }
    if (!poses.empty()) {
        write_at(header.pose_offset, poses.data(), poses.size() * sizeof(MotionPoseDisk));
    }

    std::vector<MotionAssetDisk> assets(header.asset_count);
    for (usize index = 0; index < assets.size(); ++index) {
        MotionAssetDisk disk;
        disk = {};
        const MotionAsset& source = database.assets[index];
        disk.clip = source.clip;
        disk.flags = static_cast<u16>((source.looping ? 1u : 0u) | (source.block_transition ? 2u : 0u));
        disk.first_pose = source.first_pose;
        disk.pose_count = source.pose_count;
        disk.name_hash = source.name_hash;
        disk.duration = source.duration;
        disk.speed = source.speed;
        disk.tag_mask = source.tag_mask;
        assets[index] = disk;
    }
    if (!assets.empty()) {
        write_at(header.asset_offset, assets.data(), assets.size() * sizeof(MotionAssetDisk));
    }

    std::vector<MotionKdNodeDisk> nodes(header.kd_node_count);
    for (usize index = 0; index < nodes.size(); ++index) {
        MotionKdNodeDisk disk;
        disk = {};
        const MotionKdNode& source = database.kd_nodes[index];
        disk.axis = source.axis;
        disk.is_leaf = source.is_leaf;
        disk.count = source.count;
        disk.split = source.split;
        disk.left = source.left;
        disk.right = source.right;
        disk.first = source.first;
        nodes[index] = disk;
    }
    if (!nodes.empty()) {
        write_at(header.kd_node_offset, nodes.data(), nodes.size() * sizeof(MotionKdNodeDisk));
    }
    if (!database.kd_indices.empty()) {
        write_at(header.kd_index_offset, database.kd_indices.data(),
                 database.kd_indices.size() * sizeof(u32));
    }

    header.payload_hash = 0;
    write_at(0, &header, sizeof(header));
    header.payload_hash = payload_hash(bytes);
    write_at(0, &header, sizeof(header));
    return bytes;
}

bool parse_motion_database(std::span<const u8> bytes, MotionDatabase& database, std::string* error) {
    database = MotionDatabase{};
    if (bytes.size() < sizeof(MotionDatabaseHeader)) {
        set_error(error, "motion database is smaller than its header");
        return false;
    }

    MotionDatabaseHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.magic != kMotionDatabaseMagic) {
        set_error(error, "motion database magic mismatch");
        return false;
    }
    if (header.major != kMotionDatabaseMajor) {
        set_error(error, "unsupported motion database major version " +
                             std::to_string(header.major));
        return false;
    }
    if (header.minor > kMotionDatabaseMinor) {
        set_error(error, "unsupported motion database minor version " +
                             std::to_string(header.minor));
        return false;
    }
    if (header.header_size != sizeof(MotionDatabaseHeader)) {
        set_error(error, "motion database header size mismatch");
        return false;
    }
    if (header.file_size != bytes.size()) {
        set_error(error, "motion database file size mismatch");
        return false;
    }
    if (header.dimension_count == 0 || header.feature_count == 0 || header.pose_count == 0 ||
        header.asset_count == 0) {
        set_error(error, "motion database has no usable data");
        return false;
    }
    if (header.weight_count != header.dimension_count ||
        header.value_count % header.dimension_count != 0) {
        set_error(error, "motion database layout is inconsistent");
        return false;
    }

    const auto section = [&](u64 offset, u64 count, u64 element_size, const char* name) -> bool {
        if (offset % kSectionAlignment != 0 || offset < sizeof(MotionDatabaseHeader)) {
            set_error(error, std::string("motion database ") + name + " offset is invalid");
            return false;
        }
        if (!range_ok(offset, count, element_size, header.file_size)) {
            set_error(error, std::string("motion database ") + name + " section is truncated");
            return false;
        }
        return true;
    };

    if (!section(header.feature_offset, header.feature_count, sizeof(MotionFeatureDisk), "feature") ||
        !section(header.weight_offset, header.weight_count, sizeof(f32), "weight") ||
        !section(header.value_offset, header.value_count, sizeof(f32), "value") ||
        !section(header.pose_offset, header.pose_count, sizeof(MotionPoseDisk), "pose") ||
        !section(header.asset_offset, header.asset_count, sizeof(MotionAssetDisk), "asset")) {
        return false;
    }
    if (header.kd_node_count != 0 &&
        !section(header.kd_node_offset, header.kd_node_count, sizeof(MotionKdNodeDisk), "kd node")) {
        return false;
    }
    if (header.kd_index_count != 0 &&
        !section(header.kd_index_offset, header.kd_index_count, sizeof(u32), "kd index")) {
        return false;
    }

    if (header.payload_hash != payload_hash(bytes)) {
        set_error(error, "motion database payload hash mismatch");
        return false;
    }

    database.skeleton_hash = header.skeleton_hash;
    database.baker_hash = header.baker_hash;
    database.schema.sample_rate = header.sample_rate;
    if (database.schema.sample_rate == 0) {
        set_error(error, "motion database sample rate is zero");
        return false;
    }

    std::vector<MotionFeatureDisk> features(header.feature_count);
    std::memcpy(features.data(), bytes.data() + header.feature_offset,
                features.size() * sizeof(MotionFeatureDisk));
    database.schema.features.resize(features.size());
    u32 dimension = 0;
    for (usize index = 0; index < features.size(); ++index) {
        const MotionFeatureDisk& source = features[index];
        MotionFeatureSpec& target = database.schema.features[index];
        if (source.kind > static_cast<u8>(MotionFeatureKind::Velocity) ||
            source.component_count == 0) {
            set_error(error, "motion database feature is invalid");
            return false;
        }
        target.kind = static_cast<MotionFeatureKind>(source.kind);
        target.component_count = source.component_count;
        target.bone = source.bone;
        target.sample_offset = source.sample_offset;
        target.user_weight = source.user_weight;
        target.dimension = source.dimension;
        if (target.dimension != dimension) {
            set_error(error, "motion database feature dimensions are not contiguous");
            return false;
        }
        dimension += target.component_count;
    }
    if (dimension != header.dimension_count) {
        set_error(error, "motion database feature count does not match its layout");
        return false;
    }
    database.schema.dimension_count = dimension;
    database.schema.source_hash = motion_schema_hash(database.schema);

    database.schema.feature_weight.resize(header.weight_count);
    std::memcpy(database.schema.feature_weight.data(), bytes.data() + header.weight_offset,
                database.schema.feature_weight.size() * sizeof(f32));
    database.schema.sum_weights = 0.0f;
    for (const f32 weight : database.schema.feature_weight) {
        if (!std::isfinite(weight) || weight < 0.0f) {
            set_error(error, "motion database weight is invalid");
            return false;
        }
        database.schema.sum_weights += weight;
    }
    if (!(database.schema.sum_weights > 0.0f)) {
        database.schema.sum_weights = 1.0f;
    }

    database.values.resize(header.value_count);
    std::memcpy(database.values.data(), bytes.data() + header.value_offset,
                database.values.size() * sizeof(f32));

    std::vector<MotionPoseDisk> poses(header.pose_count);
    std::memcpy(poses.data(), bytes.data() + header.pose_offset, poses.size() * sizeof(MotionPoseDisk));
    database.poses.resize(poses.size());
    for (usize index = 0; index < poses.size(); ++index) {
        const MotionPoseDisk& source = poses[index];
        if (source.asset >= header.asset_count || source.value_offset % dimension != 0 ||
            static_cast<u64>(source.value_offset) + dimension > header.value_count) {
            set_error(error, "motion database pose is out of range");
            return false;
        }
        database.poses[index] = MotionPose{source.value_offset, source.asset, source.sample,
                                           source.flags, source.cost_addend};
    }

    std::vector<MotionAssetDisk> assets(header.asset_count);
    std::memcpy(assets.data(), bytes.data() + header.asset_offset,
                assets.size() * sizeof(MotionAssetDisk));
    database.assets.resize(assets.size());
    for (usize index = 0; index < assets.size(); ++index) {
        const MotionAssetDisk& source = assets[index];
        if (source.first_pose > header.pose_count ||
            source.pose_count > header.pose_count - source.first_pose ||
            !std::isfinite(source.duration) || !std::isfinite(source.speed)) {
            set_error(error, "motion database asset is out of range");
            return false;
        }
        MotionAsset& target = database.assets[index];
        target.clip = source.clip;
        target.first_pose = source.first_pose;
        target.pose_count = source.pose_count;
        target.looping = (source.flags & 1u) != 0;
        target.block_transition = (source.flags & 2u) != 0;
        target.name_hash = source.name_hash;
        target.duration = source.duration;
        target.speed = source.speed;
        target.tag_mask = source.tag_mask;
    }

    if (header.kd_node_count != 0) {
        std::vector<MotionKdNodeDisk> nodes(header.kd_node_count);
        std::memcpy(nodes.data(), bytes.data() + header.kd_node_offset,
                    nodes.size() * sizeof(MotionKdNodeDisk));
        database.kd_nodes.resize(nodes.size());
        for (usize index = 0; index < nodes.size(); ++index) {
            const MotionKdNodeDisk& source = nodes[index];
            if (source.axis >= dimension && !source.is_leaf) {
                set_error(error, "motion database kd axis is out of range");
                return false;
            }
            if (source.is_leaf && (source.first > header.kd_index_count ||
                                   source.count > header.kd_index_count - source.first)) {
                set_error(error, "motion database kd leaf is out of range");
                return false;
            }
            if (!source.is_leaf &&
                (source.left >= nodes.size() || source.right >= nodes.size())) {
                set_error(error, "motion database kd child is out of range");
                return false;
            }
            database.kd_nodes[index] =
                MotionKdNode{source.axis, source.is_leaf, source.count, source.split, source.left,
                             source.right, source.first};
        }
        database.kd_indices.resize(header.kd_index_count);
        std::memcpy(database.kd_indices.data(), bytes.data() + header.kd_index_offset,
                    database.kd_indices.size() * sizeof(u32));
        for (const u32 pose : database.kd_indices) {
            if (pose >= header.pose_count) {
                set_error(error, "motion database kd index is out of range");
                return false;
            }
        }
    }

    if (!database.valid()) {
        set_error(error, "motion database failed validation");
        database = MotionDatabase{};
        return false;
    }
    return true;
}

bool save_motion_database(const std::filesystem::path& path, const MotionDatabase& database,
                          std::string* error) {
    const std::vector<u8> bytes = encode_motion_database(database, error);
    if (bytes.empty()) {
        return false;
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        set_error(error, "failed to open motion database for writing: " + path.string());
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        set_error(error, "failed to write motion database: " + path.string());
        return false;
    }
    return true;
}

bool load_motion_database(const std::filesystem::path& path, MotionDatabase& database,
                          std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open motion database: " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to size motion database: " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read motion database: " + path.string());
            return false;
        }
    }
    return parse_motion_database(bytes, database, error);
}

} // namespace whale::anim
