#include "whale/editor/MotionEditor.h"

#include "whale/asset/Gltf.h"
#include "whale/animation/Sampler.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace whale::editor {
namespace {

constexpr f32 kPreviewMaxSpeed = 6.0f;
constexpr f32 kPreviewFovY = 0.9f; // ~51.6 degrees

[[nodiscard]] std::string lower(std::string_view text) {
    std::string out(text);
    for (char& character : out) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return out;
}

[[nodiscard]] bool contains(std::string_view text, std::string_view needle) {
    return text.find(needle) != std::string_view::npos;
}

[[nodiscard]] u32 infer_tag_mask(std::string_view clip_name) {
    const std::string name = lower(clip_name);
    if (contains(name, "idle")) {
        return anim::kMotionTagIdle;
    }
    if (contains(name, "sprint")) {
        return anim::kMotionTagSprint;
    }
    if (contains(name, "run") || contains(name, "jog")) {
        return anim::kMotionTagRun;
    }
    if (contains(name, "walk")) {
        return anim::kMotionTagWalk;
    }
    if (contains(name, "strafe")) {
        return anim::kMotionTagStrafe;
    }
    if (contains(name, "turn")) {
        return anim::kMotionTagTurn;
    }
    if (contains(name, "crouch")) {
        return anim::kMotionTagCrouch;
    }
    if (contains(name, "jump")) {
        return anim::kMotionTagJump;
    }
    return 0;
}

[[nodiscard]] bool mirror_default_for(std::string_view clip_name) {
    const u32 tags = infer_tag_mask(clip_name);
    return (tags & (anim::kMotionTagWalk | anim::kMotionTagRun | anim::kMotionTagSprint |
                    anim::kMotionTagStrafe | anim::kMotionTagTurn)) != 0;
}

[[nodiscard]] std::string trim(std::string_view text) {
    usize first = 0;
    while (first < text.size() &&
           std::isspace(static_cast<unsigned char>(text[first])) != 0) {
        ++first;
    }
    usize last = text.size();
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1])) != 0) {
        --last;
    }
    return std::string(text.substr(first, last - first));
}

[[nodiscard]] bool parse_float(std::string_view text, f32& out) {
    const std::string value = trim(text);
    if (value.empty()) {
        return false;
    }
    char* end = nullptr;
    const f32 parsed = std::strtof(value.c_str(), &end);
    if (end == nullptr || *end != '\0' || !std::isfinite(parsed)) {
        return false;
    }
    out = parsed;
    return true;
}

[[nodiscard]] bool parse_u32(std::string_view text, u32& out) {
    const std::string value = trim(text);
    if (value.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(value.c_str(), &end, 0);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    out = static_cast<u32>(parsed);
    return true;
}

[[nodiscard]] bool parse_bool(std::string_view text, bool& out) {
    const std::string value = trim(text);
    if (value == "1" || value == "true" || value == "True") {
        out = true;
        return true;
    }
    if (value == "0" || value == "false" || value == "False") {
        out = false;
        return true;
    }
    return false;
}

[[nodiscard]] const char* backend_name(anim::MotionSearchBackend backend) {
    return backend == anim::MotionSearchBackend::KdTree ? "kd" : "brute";
}

[[nodiscard]] f32 motion_length(const Vec3& value) {
    return std::sqrt(value.x * value.x + value.z * value.z);
}

[[nodiscard]] anim::Clip make_root_scaled_clip(const anim::Clip& source, std::string name,
                                               f32 x_scale, f32 z_scale, bool swap_xz) {
    anim::Clip clip = source;
    clip.name = std::move(name);
    bool found = false;
    for (anim::Track& track : clip.tracks) {
        if (track.bone != source.root_bone || track.path != anim::TrackPath::Translation) {
            continue;
        }
        for (Vec4& value : track.values) {
            const f32 x = value.x;
            const f32 z = value.z;
            if (swap_xz) {
                value.x = z * x_scale;
                value.z = 0.0f;
            } else {
                value.x = x * x_scale;
                value.z = z * z_scale;
            }
        }
        found = true;
    }
    if (!found) {
        anim::Track track;
        track.bone = source.root_bone;
        track.path = anim::TrackPath::Translation;
        track.interpolation = anim::Interpolation::Linear;
        track.times = {0.0f, source.duration};
        track.values = {Vec4{0.0f, 0.0f, 0.0f, 0.0f},
                        Vec4{0.0f, 0.0f, 0.0f, 0.0f}};
        clip.tracks.push_back(track);
    }
    return clip;
}

[[nodiscard]] anim::Clip make_turn_clip(const anim::Clip& source, std::string name, f32 yaw_radians) {
    anim::Clip clip = source;
    clip.name = std::move(name);
    for (const anim::Track& track : clip.tracks) {
        if (track.bone == source.root_bone && track.path == anim::TrackPath::Rotation) {
            return clip;
        }
    }
    anim::Track track;
    track.bone = source.root_bone;
    track.path = anim::TrackPath::Rotation;
    track.interpolation = anim::Interpolation::Linear;
    track.times = {0.0f, source.duration};
    const Quat start = Quat::identity();
    const Quat end = Quat::from_axis_angle(Vec3::unit_y(), yaw_radians);
    track.values = {Vec4{start.x, start.y, start.z, start.w},
                    Vec4{end.x, end.y, end.z, end.w}};
    clip.tracks.push_back(track);
    return clip;
}

[[nodiscard]] bool clip_name_hash_matches(const anim::Clip& clip, const anim::MotionAsset& asset) {
    return anim::hash_name(clip.name) == asset.name_hash;
}

// analogue: classify a loaded image BEFORE any preview binding
// (the expanded clip library / mirror map) is touched. Pure and non-mutating:
// unsatisfiable sources are counted and skipped, never waited on or rebuilt.
struct ReloadClassification {
    MotionReloadFailureReason reason = MotionReloadFailureReason::None;
    std::vector<bool> allowed_assets;
    u32 skipped_assets = 0;
    u32 skipped_libraries = 0;
};

[[nodiscard]] ReloadClassification classify_reload_source(
    const MotionEditorSession& session, const anim::MotionDatabase& loaded) {
    using Reason = MotionReloadFailureReason;
    ReloadClassification out;

    // An empty or foreign skeleton cannot satisfy any sequence in this image.
    const u32 session_skeleton_hash = anim::motion_skeleton_hash(session.skeleton());
    if (session.skeleton().empty() || loaded.skeleton_hash == 0 ||
        loaded.skeleton_hash != session_skeleton_hash) {
        out.reason = Reason::UnsatisfiableSkeleton;
        return out;
    }

    // Candidate expanded libraries, in the v1 binding order. Each is a source;
    // only the first one satisfying every usable asset is allowed to initialize
    // the preview. Empty libraries are skipped without consuming that slot.
    const std::vector<const std::vector<anim::Clip>*> libraries = {
        &session.build_result().clips, &session.playback_clips(), &session.source_clips()};

    out.allowed_assets.assign(loaded.assets.size(), false);
    for (usize index = 0; index < loaded.assets.size(); ++index) {
        const anim::MotionAsset& asset = loaded.assets[index];
        for (const std::vector<anim::Clip>* library : libraries) {
            if (library->empty() || asset.clip >= library->size()) {
                continue;
            }
            if (clip_name_hash_matches((*library)[asset.clip], asset)) {
                out.allowed_assets[index] = true;
                break;
            }
        }
        if (!out.allowed_assets[index]) {
            ++out.skipped_assets;
        }
    }
    if (!loaded.assets.empty() && out.skipped_assets == loaded.assets.size()) {
        out.reason = Reason::MissingClip;
        return out;
    }

    usize first_satisfiable = libraries.size();
    for (usize candidate = 0; candidate < libraries.size(); ++candidate) {
        const std::vector<anim::Clip>& library = *libraries[candidate];
        bool matches_all = !library.empty();
        for (usize index = 0; index < loaded.assets.size() && matches_all; ++index) {
            if (!out.allowed_assets[index]) {
                continue; // a skipped sequence never blocks satisfaction
            }
            const anim::MotionAsset& asset = loaded.assets[index];
            if (asset.clip >= library.size() ||
                !clip_name_hash_matches(library[asset.clip], asset)) {
                matches_all = false;
            }
        }
        if (matches_all) {
            first_satisfiable = candidate;
            break;
        }
        ++out.skipped_libraries;
    }
    if (first_satisfiable == libraries.size()) {
        out.reason = Reason::MissingClip;
    }
    return out;
}

void note_reload_terminal_failure(MotionReloadFailureReason reason, std::string* error) {
    motion_reload_guard_detail::failures_counter().fetch_add(1, std::memory_order_relaxed);
    motion_reload_guard_detail::last_failure_reason() = reason;
    if (error != nullptr) {
        *error = std::string(motion_reload_failure_name(reason)) + ": " + *error;
    }
    if (motion_reload_guard_detail::observer() != nullptr) {
        motion_reload_guard_detail::observer()(reason);
    }
}

void hash_bytes(u64& hash, const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    for (usize index = 0; index < size; ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ull;
    }
}

} // namespace

std::vector<MotionCostPreset> default_motion_presets() {
    std::vector<MotionCostPreset> presets;
    MotionCostPreset balanced;
    balanced.name = "Balanced";
    presets.push_back(balanced);

    MotionCostPreset foot;
    foot.name = "Foot Focus";
    foot.foot_weight = 2.5f;
    foot.pose_weight = 0.5f;
    presets.push_back(foot);

    MotionCostPreset trajectory;
    trajectory.name = "Trajectory Heavy";
    trajectory.trajectory_weight = 2.5f;
    trajectory.pose_weight = 0.5f;
    presets.push_back(trajectory);

    MotionCostPreset responsive;
    responsive.name = "Responsive Turn";
    responsive.continuing_bias = 0.01f;
    responsive.reselect_history = 0.1f;
    responsive.jump_threshold = 0.15f;
    responsive.max_speed_error = 3.0f;
    responsive.backend = anim::MotionSearchBackend::BruteForce;
    presets.push_back(responsive);
    return presets;
}

std::string encode_motion_preset(const MotionCostPreset& preset) {
    std::string out;
    out += "version=1\n";
    out += "name=" + preset.name + "\n";
    out += std::format("trajectory_weight={:.6f}\n", static_cast<f64>(preset.trajectory_weight));
    out += std::format("pose_weight={:.6f}\n", static_cast<f64>(preset.pose_weight));
    out += std::format("foot_weight={:.6f}\n", static_cast<f64>(preset.foot_weight));
    out += std::format("velocity_weight={:.6f}\n", static_cast<f64>(preset.velocity_weight));
    out += std::format("trajectory_enabled={}\n", preset.trajectory_enabled ? 1 : 0);
    out += std::format("pose_enabled={}\n", preset.pose_enabled ? 1 : 0);
    out += std::format("foot_enabled={}\n", preset.foot_enabled ? 1 : 0);
    out += std::format("velocity_enabled={}\n", preset.velocity_enabled ? 1 : 0);
    out += std::format("continuing_bias={:.6f}\n", static_cast<f64>(preset.continuing_bias));
    out += std::format("max_speed_error={:.6f}\n", static_cast<f64>(preset.max_speed_error));
    out += std::format("jump_threshold={:.6f}\n", static_cast<f64>(preset.jump_threshold));
    out += std::format("reselect_history={:.6f}\n", static_cast<f64>(preset.reselect_history));
    out += std::format("blend_time={:.6f}\n", static_cast<f64>(preset.blend_time));
    out += std::format("min_play_rate={:.6f}\n", static_cast<f64>(preset.min_play_rate));
    out += std::format("max_play_rate={:.6f}\n", static_cast<f64>(preset.max_play_rate));
    out += std::format("search_interval={}\n", preset.search_interval);
    out += std::format("required_tags={}\n", preset.required_tags);
    out += std::format("excluded_tags={}\n", preset.excluded_tags);
    out += std::string("backend=") + backend_name(preset.backend) + "\n";
    return out;
}

bool parse_motion_preset(std::string_view text, MotionCostPreset& preset, std::string* error) {
    MotionCostPreset parsed = preset;
    std::string line;
    usize cursor = 0;
    while (cursor <= text.size()) {
        const usize end = text.find('\n', cursor);
        line = trim(text.substr(cursor, end == std::string_view::npos ? text.size() - cursor
                                                                      : end - cursor));
        cursor = end == std::string_view::npos ? text.size() + 1 : end + 1;
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const usize equals = line.find('=');
        if (equals == std::string::npos) {
            if (error != nullptr) {
                *error = "preset line has no '=': " + line;
            }
            return false;
        }
        const std::string key = trim(std::string_view(line).substr(0, equals));
        const std::string value = trim(std::string_view(line).substr(equals + 1));
        bool ok = true;
        if (key == "name") {
            parsed.name = value;
        } else if (key == "trajectory_weight") {
            ok = parse_float(value, parsed.trajectory_weight);
        } else if (key == "pose_weight") {
            ok = parse_float(value, parsed.pose_weight);
        } else if (key == "foot_weight") {
            ok = parse_float(value, parsed.foot_weight);
        } else if (key == "velocity_weight") {
            ok = parse_float(value, parsed.velocity_weight);
        } else if (key == "trajectory_enabled") {
            ok = parse_bool(value, parsed.trajectory_enabled);
        } else if (key == "pose_enabled") {
            ok = parse_bool(value, parsed.pose_enabled);
        } else if (key == "foot_enabled") {
            ok = parse_bool(value, parsed.foot_enabled);
        } else if (key == "velocity_enabled") {
            ok = parse_bool(value, parsed.velocity_enabled);
        } else if (key == "continuing_bias") {
            ok = parse_float(value, parsed.continuing_bias);
        } else if (key == "max_speed_error") {
            ok = parse_float(value, parsed.max_speed_error);
        } else if (key == "jump_threshold") {
            ok = parse_float(value, parsed.jump_threshold);
        } else if (key == "reselect_history") {
            ok = parse_float(value, parsed.reselect_history);
        } else if (key == "blend_time") {
            ok = parse_float(value, parsed.blend_time);
        } else if (key == "min_play_rate") {
            ok = parse_float(value, parsed.min_play_rate);
        } else if (key == "max_play_rate") {
            ok = parse_float(value, parsed.max_play_rate);
        } else if (key == "search_interval") {
            ok = parse_u32(value, parsed.search_interval);
        } else if (key == "required_tags") {
            ok = parse_u32(value, parsed.required_tags);
        } else if (key == "excluded_tags") {
            ok = parse_u32(value, parsed.excluded_tags);
        } else if (key == "backend") {
            if (value == "kd" || value == "kdtree" || value == "KDTree") {
                parsed.backend = anim::MotionSearchBackend::KdTree;
            } else if (value == "brute" || value == "bruteforce" || value == "BruteForce") {
                parsed.backend = anim::MotionSearchBackend::BruteForce;
            } else {
                ok = false;
            }
        } else {
            continue; // forward-compatible: ignore unknown keys
        }
        if (!ok) {
            if (error != nullptr) {
                *error = "invalid preset value for '" + key + "': " + value;
            }
            return false;
        }
    }
    parsed.min_play_rate = std::max(parsed.min_play_rate, 0.01f);
    parsed.max_play_rate = std::max(parsed.max_play_rate, parsed.min_play_rate);
    preset = std::move(parsed);
    return true;
}

bool save_motion_preset(const std::filesystem::path& path, const MotionCostPreset& preset,
                        std::string* error) {
    if (!path.parent_path().empty()) {
        std::error_code directory_error;
        std::filesystem::create_directories(path.parent_path(), directory_error);
        if (directory_error) {
            if (error != nullptr) {
                *error = "failed to create preset directory: " + path.parent_path().string();
            }
            return false;
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "failed to open preset for writing: " + path.string();
        }
        return false;
    }
    const std::string text = encode_motion_preset(preset);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) {
        if (error != nullptr) {
            *error = "failed to write preset: " + path.string();
        }
        return false;
    }
    return true;
}

bool load_motion_preset(const std::filesystem::path& path, MotionCostPreset& preset,
                        std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "failed to open preset: " + path.string();
        }
        return false;
    }
    std::ostringstream stream;
    stream << file.rdbuf();
    return parse_motion_preset(stream.str(), preset, error);
}

bool load_motion_library_from_gltf(const std::filesystem::path& path, anim::Skeleton& skeleton,
                                   std::vector<anim::Clip>& clips,
                                   std::vector<MotionClipRow>& rows, std::string* error) {
    asset::Model model;
    if (!asset::load_gltf(path, model, error)) {
        return false;
    }
    if (model.skeleton.empty()) {
        if (error != nullptr) {
            *error = "motion library source has no skeleton: " + path.string();
        }
        return false;
    }
    if (model.animations.empty()) {
        if (error != nullptr) {
            *error = "motion library source has no animation clips: " + path.string();
        }
        return false;
    }
    skeleton = model.skeleton;
    clips = model.animations;
    rows.clear();
    rows.reserve(clips.size());
    for (const anim::Clip& clip : clips) {
        MotionClipRow row;
        row.name = clip.name;
        row.path = path.string() + "#" + clip.name;
        row.tag_mask = infer_tag_mask(clip.name);
        row.mirror_variant = mirror_default_for(clip.name);
        row.block_transition = false;
        row.looping = clip.loop;
        row.duration = clip.duration;
        rows.push_back(std::move(row));
    }
    return true;
}

bool load_motion_demo_library(const std::filesystem::path& path, anim::Skeleton& skeleton,
                              std::vector<anim::Clip>& clips, std::vector<MotionClipRow>& rows,
                              std::string* error) {
    anim::Skeleton base_skeleton;
    std::vector<anim::Clip> base_clips;
    std::vector<MotionClipRow> base_rows;
    if (!load_motion_library_from_gltf(path, base_skeleton, base_clips, base_rows, error)) {
        return false;
    }

    const anim::Clip* idle = nullptr;
    const anim::Clip* walk = nullptr;
    for (const anim::Clip& clip : base_clips) {
        const std::string name = lower(clip.name);
        if (idle == nullptr && contains(name, "idle")) {
            idle = &clip;
        }
        if (walk == nullptr && contains(name, "walk")) {
            walk = &clip;
        }
    }
    if (idle == nullptr) {
        idle = &base_clips.front();
    }
    if (walk == nullptr) {
        walk = &base_clips.back();
    }

    clips.clear();
    rows.clear();
    const auto add = [&](anim::Clip clip, u32 tags, bool mirror) {
        MotionClipRow row;
        row.name = clip.name;
        row.path = path.string() + "#" + clip.name;
        row.tag_mask = tags;
        row.mirror_variant = mirror;
        row.looping = clip.loop;
        row.duration = clip.duration;
        rows.push_back(std::move(row));
        clips.push_back(std::move(clip));
    };

    anim::Clip idle_clip = *idle;
    idle_clip.name = "idle";
    add(idle_clip, anim::kMotionTagIdle, false);

    anim::Clip walk_clip = *walk;
    walk_clip.name = "walk";
    add(walk_clip, anim::kMotionTagWalk, true);

    add(make_root_scaled_clip(*walk, "walk_slow", 1.0f, 0.6f, false), anim::kMotionTagWalk, true);
    add(make_root_scaled_clip(*walk, "run", 1.0f, 1.8f, false), anim::kMotionTagRun, true);
    add(make_root_scaled_clip(*walk, "strafe", 1.0f, 1.0f, true), anim::kMotionTagStrafe, true);
    add(make_turn_clip(*idle, "turn", kHalfPi), anim::kMotionTagTurn, true);

    skeleton = std::move(base_skeleton);
    return true;
}

MotionEditorSession::MotionEditorSession() {
    preset_ = default_motion_presets().front();
    options_ = anim::MotionSearchOptions{};
}

MotionEditorSession::~MotionEditorSession() = default;

void MotionEditorSession::clear() {
    skeleton_ = anim::Skeleton{};
    clips_.clear();
    rows_.clear();
    playback_clips_.clear();
    schema_ = anim::MotionSchema{};
    database_ = anim::MotionDatabase{};
    build_ = anim::MotionBuildResult{};
    preset_ = default_motion_presets().front();
    dirty_ = true;
    bake_ms_ = 0.0;
    database_path_.clear();
    database_write_time_ = {};
    live_reload_ = false;
    top_count_ = 8;
    preview_camera_ = MotionPreviewCamera{};
    player_ = anim::Player{};
    preview_ready_ = false;
    paused_ = true;
    intent_ = anim::MotionIntent{};
    selection_ = anim::MotionSearchResult{};
    history_.clear();
    previous_pose_ = anim::Pose{};
    have_previous_pose_ = false;
    clock_ = 0.0f;
    throttle_ = 0;
    preview_yaw_ = 0.0f;
    preview_root_ = {};
    debug_ = MotionDebugView{};
    candidates_.clear();
    stats_ = anim::MotionSearchStats{};
}

void MotionEditorSession::set_library(anim::Skeleton skeleton, std::vector<anim::Clip> clips,
                                      std::vector<MotionClipRow> rows) {
    skeleton_ = std::move(skeleton);
    clips_ = std::move(clips);
    rows_ = std::move(rows);
    if (rows_.size() < clips_.size()) {
        rows_.resize(clips_.size());
    }
    playback_clips_ = clips_;
    database_ = anim::MotionDatabase{};
    build_ = anim::MotionBuildResult{};
    dirty_ = true;
    preview_ready_ = false;
    database_path_.clear();
    selection_ = anim::MotionSearchResult{};
    history_.clear();
    have_previous_pose_ = false;
    clock_ = 0.0f;
    preview_root_ = {};
    preview_yaw_ = 0.0f;
    debug_ = MotionDebugView{};
    schema_ = make_default_motion_schema(skeleton_);
}

bool MotionEditorSession::load_demo(const std::filesystem::path& gltf_path, std::string* error) {
    anim::Skeleton skeleton;
    std::vector<anim::Clip> clips;
    std::vector<MotionClipRow> rows;
    if (!load_motion_demo_library(gltf_path, skeleton, clips, rows, error)) {
        return false;
    }
    set_library(std::move(skeleton), std::move(clips), std::move(rows));
    return true;
}

bool MotionEditorSession::load_gltf(const std::filesystem::path& gltf_path, std::string* error) {
    anim::Skeleton skeleton;
    std::vector<anim::Clip> clips;
    std::vector<MotionClipRow> rows;
    if (!load_motion_library_from_gltf(gltf_path, skeleton, clips, rows, error)) {
        return false;
    }
    set_library(std::move(skeleton), std::move(clips), std::move(rows));
    return true;
}

void MotionEditorSession::set_preset(const MotionCostPreset& preset) noexcept {
    preset_ = preset;
    preset_.min_play_rate = std::max(preset_.min_play_rate, 0.01f);
    preset_.max_play_rate = std::max(preset_.max_play_rate, preset_.min_play_rate);
    dirty_ = true;
}

void MotionEditorSession::rebuild_schema_from_preset() {
    schema_ = make_default_motion_schema(skeleton_);
    for (anim::MotionFeatureSpec& feature : schema_.features) {
        f32 weight = 0.0f;
        switch (feature.kind) {
        case anim::MotionFeatureKind::Trajectory:
            weight = preset_.trajectory_enabled ? preset_.trajectory_weight : 0.0f;
            break;
        case anim::MotionFeatureKind::Pose:
            weight = preset_.pose_enabled ? preset_.pose_weight : 0.0f;
            break;
        case anim::MotionFeatureKind::Foot:
            weight = preset_.foot_enabled ? preset_.foot_weight : 0.0f;
            break;
        case anim::MotionFeatureKind::Velocity:
            weight = preset_.velocity_enabled ? preset_.velocity_weight : 0.0f;
            break;
        }
        if (feature.bone == anim::kInvalidBone && feature.kind != anim::MotionFeatureKind::Trajectory) {
            weight = 0.0f;
        }
        feature.user_weight = weight;
    }
    static_cast<void>(schema_.finalize());
}

anim::MotionSchema MotionEditorSession::schema_for_preset(const MotionCostPreset& preset) const {
    anim::MotionSchema schema = make_default_motion_schema(skeleton_);
    for (anim::MotionFeatureSpec& feature : schema.features) {
        f32 weight = 0.0f;
        switch (feature.kind) {
        case anim::MotionFeatureKind::Trajectory:
            weight = preset.trajectory_enabled ? preset.trajectory_weight : 0.0f;
            break;
        case anim::MotionFeatureKind::Pose:
            weight = preset.pose_enabled ? preset.pose_weight : 0.0f;
            break;
        case anim::MotionFeatureKind::Foot:
            weight = preset.foot_enabled ? preset.foot_weight : 0.0f;
            break;
        case anim::MotionFeatureKind::Velocity:
            weight = preset.velocity_enabled ? preset.velocity_weight : 0.0f;
            break;
        }
        if (feature.bone == anim::kInvalidBone && feature.kind != anim::MotionFeatureKind::Trajectory) {
            weight = 0.0f;
        }
        feature.user_weight = weight;
    }
    static_cast<void>(schema.finalize());
    return schema;
}

bool MotionEditorSession::bake(const anim::MotionBakeOptions& options, std::string* error) {
    if (skeleton_.empty()) {
        if (error != nullptr) {
            *error = "no skeleton loaded";
        }
        return false;
    }
    if (clips_.empty()) {
        if (error != nullptr) {
            *error = "no clips loaded";
        }
        return false;
    }
    rebuild_schema_from_preset();

    std::vector<anim::MotionClipSource> sources;
    sources.reserve(clips_.size());
    for (usize index = 0; index < clips_.size(); ++index) {
        MotionClipRow row;
        if (index < rows_.size()) {
            row = rows_[index];
        }
        anim::MotionClipSource source;
        source.clip = &clips_[index];
        source.path = row.path.empty() ? clips_[index].name : row.path;
        source.tag_mask = row.tag_mask;
        source.mirror = row.mirror_variant;
        source.block_transition = row.block_transition;
        sources.push_back(std::move(source));
    }

    anim::MotionBakeOptions bake_options = options;
    bake_options.build_kd_tree = true;
    build_ = anim::bake_motion_database_from_sources(skeleton_, sources, schema_, bake_options, true);
    if (!build_.ok) {
        if (error != nullptr) {
            *error = build_.error;
        }
        dirty_ = true;
        return false;
    }
    database_ = build_.database;
    playback_clips_ = build_.clips;
    schema_ = database_.schema;
    bake_ms_ = build_.bake_ms;
    dirty_ = false;
    selection_ = anim::MotionSearchResult{};
    history_.clear();
    have_previous_pose_ = false;
    clock_ = 0.0f;
    preview_root_ = {};
    preview_yaw_ = 0.0f;
    debug_ = MotionDebugView{};
    if (!refresh_preview_binding(error)) {
        return false;
    }
    return true;
}

bool MotionEditorSession::save_bake(const std::filesystem::path& directory,
                                    const std::string& stem, std::string* error) {
    if (!database_.valid()) {
        if (error != nullptr) {
            *error = "cannot save an unbaked database";
        }
        return false;
    }
    std::error_code directory_error;
    std::filesystem::create_directories(directory, directory_error);
    if (directory_error) {
        if (error != nullptr) {
            *error = "failed to create bake directory: " + directory.string();
        }
        return false;
    }
    const std::string file_stem = stem.empty() ? "motion" : stem;
    const std::filesystem::path database_path = directory / (file_stem + ".kmm");
    if (!anim::save_motion_database(database_path, database_, error)) {
        return false;
    }
    if (!build_.manifest_text.empty() &&
        !anim::save_motion_manifest(anim::motion_manifest_path(database_path), build_.manifest,
                                    error)) {
        return false;
    }
    database_path_ = database_path;
    std::error_code time_error;
    database_write_time_ = std::filesystem::last_write_time(database_path_, time_error);
    if (time_error) {
        database_write_time_ = {};
    }
    return true;
}

bool MotionEditorSession::load_database(const std::filesystem::path& path, std::string* error) {
    anim::MotionDatabase loaded;
    if (!anim::load_motion_database(path, loaded, error)) {
        if (motion_reload_guard_enabled()) {
            note_reload_terminal_failure(MotionReloadFailureReason::MalformedDatabase, error);
        }
        return false;
    }

    const bool guarded = motion_reload_guard_enabled();
    const std::vector<bool>* satisfiable = nullptr;
    std::vector<bool> allowed_assets;
    if (guarded) {
        // Classify before waiting/building anything: a skeletonless or missing
        // sequence is skipped here and never retried on a later tick.
        const ReloadClassification classification = classify_reload_source(*this, loaded);
        if (classification.reason != MotionReloadFailureReason::None) {
            if (classification.reason == MotionReloadFailureReason::UnsatisfiableSkeleton &&
                error != nullptr) {
                *error = "database skeleton does not match the loaded clip library";
            } else if (classification.reason == MotionReloadFailureReason::MissingClip &&
                       error != nullptr) {
                *error = "no clip library matches the database asset names";
            }
            note_reload_terminal_failure(classification.reason, error);
            return false;
        }
        motion_reload_guard_detail::skipped_counter().fetch_add(
            classification.skipped_assets + classification.skipped_libraries,
            std::memory_order_relaxed);
        allowed_assets = classification.allowed_assets;
        satisfiable = &allowed_assets;
    } else if (!skeleton_.empty() && loaded.skeleton_hash != anim::motion_skeleton_hash(skeleton_)) {
        // v1 error text and behavior stay byte-identical when the gate is OFF.
        if (error != nullptr) {
            *error = "database skeleton does not match the loaded clip library";
        }
        return false;
    }

    const f32 retained_clock = clock_;
    const f32 retained_yaw = preview_yaw_;
    const Vec3 retained_root = preview_root_;
    const bool retained_paused = paused_;
    const f32 retained_trajectory = trajectory_scale_;
    const anim::MotionSearchResult retained_selection = selection_;
    const u16 retained_player_clip = player_.current_clip();
    const f32 retained_player_time = player_.current_time();
    const f32 retained_player_speed = player_.speed();
    const f32 retained_player_scale = player_.time_scale();
    const bool had_preview = preview_ready_;

    database_ = std::move(loaded);
    schema_ = database_.schema;
    database_path_ = path;
    std::error_code time_error;
    database_write_time_ = std::filesystem::last_write_time(path, time_error);
    if (time_error) {
        database_write_time_ = {};
    }
    dirty_ = false;
    build_ = anim::MotionBuildResult{};
    build_.database = database_;
    build_.manifest.skeleton_hash = database_.skeleton_hash;
    build_.manifest.schema_hash = database_.schema.source_hash;
    build_.manifest.baker_hash = database_.baker_hash;
    build_.manifest.database_hash = anim::motion_database_hash(database_);
    build_.manifest.sample_rate = database_.schema.sample_rate;
    build_.manifest.dimension_count = database_.schema.dimension_count;
    build_.manifest.pose_count = database_.pose_count();
    build_.manifest.asset_count = static_cast<u32>(database_.assets.size());
    build_.manifest.unique_value_count =
        static_cast<u32>(database_.values.size() / database_.schema.dimension_count);
    build_.manifest.sum_weights = database_.schema.sum_weights;

    selection_ = retained_selection;
    if (selection_.valid && selection_.pose >= database_.poses.size()) {
        selection_ = anim::MotionSearchResult{};
    }
    history_.clear();
    have_previous_pose_ = false;
    clock_ = retained_clock;
    preview_yaw_ = retained_yaw;
    preview_root_ = retained_root;
    paused_ = retained_paused;
    trajectory_scale_ = retained_trajectory;
    intent_.trajectory_scale = trajectory_scale_;
    debug_ = MotionDebugView{};
    if (selection_.valid) {
        debug_.chosen_pose = selection_.pose;
        debug_.chosen_clip = selection_.clip;
        debug_.chosen_sample = selection_.sample;
        debug_.play_rate = selection_.play_rate;
        if (selection_.asset < database_.assets.size()) {
            const anim::MotionAsset& asset = database_.assets[selection_.asset];
            if (asset.clip < playback_clips_.size()) {
                debug_.chosen_clip_name = playback_clips_[asset.clip].name;
            }
        }
    }

    if (!refresh_preview_binding(error, satisfiable)) {
        // Documented .kmm-only inspection path: a database without a matching
        // clip library still loads (gate OFF, or an explicit classification that
        // left the preview disabled); search and the overlay work, but the
        // animated preview stays disabled. Never a hard failure here.
        preview_ready_ = false;
        if (error != nullptr) {
            error->clear();
        }
        return true;
    }
    if (guarded) {
        // The first satisfiable source owns the expanded library / mirror map;
        // skipped sources neither initialized nor consumed that slot.
        motion_reload_guard_detail::lazy_counter().fetch_add(1, std::memory_order_relaxed);
    }
    // A live reload must not rewind the preview: re-seek the player to the clock
    // it held before the image was replaced when the clip is still present.
    if (retained_player_clip < playback_clips_.size()) {
        player_.play_at(retained_player_clip, retained_player_time, 0.0f);
        player_.evaluate();
        player_.set_speed(retained_player_speed);
        player_.set_time_scale(retained_player_scale);
        previous_pose_ = player_.pre_rig_pose();
        have_previous_pose_ = true;
    }
    debug_.valid = true;
    static_cast<void>(had_preview);
    return true;
}

bool MotionEditorSession::reload_database(std::string* error) {
    if (database_path_.empty()) {
        if (error != nullptr) {
            *error = "no database path set";
        }
        return false;
    }
    return load_database(database_path_, error);
}

bool MotionEditorSession::poll_live_reload(std::string* error) {
    if (!live_reload_ || database_path_.empty()) {
        return false;
    }
    std::error_code time_error;
    const auto stamp = std::filesystem::last_write_time(database_path_, time_error);
    if (time_error || stamp == database_write_time_) {
        return false;
    }
    if (database_write_time_ == std::filesystem::file_time_type{}) {
        // We never established a baseline (timestamp unsupported); adopt this
        // one instead of reloading every frame.
        database_write_time_ = stamp;
        return false;
    }
    const bool guarded = motion_reload_guard_enabled();
    if (guarded) {
        // An impossible image (same path, stamp and skeleton) is latched: report
        // once, then stay silent instead of retrying the reload every frame.
        const auto& latched = motion_reload_guard_detail::latch();
        const u32 skeleton_hash = anim::motion_skeleton_hash(skeleton_);
        if (latched.active && latched.path == database_path_ && latched.stamp == stamp &&
            latched.skeleton_hash == skeleton_hash) {
            motion_reload_guard_detail::avoided_counter().fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        // A genuinely newer stamp or a matching skeleton drops the latch and
        // earns exactly one fresh reload attempt (which resets history/preview).
        if (latched.active && latched.path == database_path_) {
            motion_reload_guard_detail::latch() = motion_reload_guard_detail::LatchState{};
        }
    }
    if (!reload_database(error)) {
        if (guarded) {
            auto& latched = motion_reload_guard_detail::latch();
            latched.active = true;
            latched.path = database_path_;
            latched.stamp = stamp;
            latched.skeleton_hash = anim::motion_skeleton_hash(skeleton_);
            latched.reason = motion_reload_guard_detail::last_failure_reason();
        }
        return false;
    }
    if (guarded) {
        motion_reload_guard_detail::latch() = motion_reload_guard_detail::LatchState{};
        motion_reload_guard_detail::last_failure_reason() = MotionReloadFailureReason::None;
    }
    return true;
}

bool MotionEditorSession::save_preset(const std::filesystem::path& path, std::string* error) const {
    return save_motion_preset(path, preset_, error);
}

bool MotionEditorSession::load_preset(const std::filesystem::path& path, std::string* error) {
    MotionCostPreset loaded = preset_;
    if (!load_motion_preset(path, loaded, error)) {
        return false;
    }
    set_preset(loaded);
    return true;
}

bool MotionEditorSession::prepare_preview(std::string* error) {
    return refresh_preview_binding(error);
}

bool MotionEditorSession::refresh_preview_binding(std::string* error,
                                                  const std::vector<bool>* satisfiable) {
    preview_ready_ = false;
    if (skeleton_.empty() || !database_.valid()) {
        if (error != nullptr) {
            *error = "preview needs a skeleton and a valid database";
        }
        return false;
    }

    const std::vector<anim::Clip>* library = nullptr;
    const auto library_matches = [&](const std::vector<anim::Clip>& candidate) {
        if (candidate.empty()) {
            return false;
        }
        bool any_satisfiable = false;
        for (usize index = 0; index < database_.assets.size(); ++index) {
            if (satisfiable != nullptr) {
                if (index >= satisfiable->size() || !(*satisfiable)[index]) {
                    continue; // skipped source: never blocks or consumes the slot
                }
            }
            any_satisfiable = true;
            const anim::MotionAsset& asset = database_.assets[index];
            if (asset.clip >= candidate.size() ||
                !clip_name_hash_matches(candidate[asset.clip], asset)) {
                return false;
            }
        }
        return satisfiable == nullptr || any_satisfiable || database_.assets.empty();
    };
    if (library_matches(build_.clips)) {
        library = &build_.clips;
    } else if (library_matches(playback_clips_)) {
        // Live reload reuses the expanded library from the bake that produced
        // this session's image, including generated mirror variants.
        library = &playback_clips_;
    } else if (library_matches(clips_)) {
        library = &clips_;
    }
    if (library == nullptr) {
        if (error != nullptr) {
            *error = "no clip library matches the database asset names";
        }
        return false;
    }

    playback_clips_ = *library;
    player_.bind(&skeleton_, &playback_clips_);
    player_.set_speed(1.0f);
    player_.set_time_scale(1.0f);
    player_.set_paused(false);

    u16 start_clip = anim::kInvalidClip;
    f32 start_time = 0.0f;
    if (selection_.valid && selection_.clip < playback_clips_.size()) {
        start_clip = selection_.clip;
        start_time = selection_.time;
    } else if (!database_.assets.empty()) {
        usize first = 0;
        if (satisfiable != nullptr) {
            while (first < database_.assets.size() &&
                   (first >= satisfiable->size() || !(*satisfiable)[first])) {
                ++first;
            }
        }
        if (first < database_.assets.size()) {
            start_clip = database_.assets[first].clip;
        }
    }
    if (start_clip < playback_clips_.size()) {
        player_.play_at(start_clip, start_time, 0.0f);
        player_.evaluate();
    }
    previous_pose_ = player_.pre_rig_pose();
    have_previous_pose_ = !skeleton_.empty();
    query_ = anim::MotionQuery{};
    candidates_.clear();
    stats_ = anim::MotionSearchStats{};
    preview_ready_ = true;
    refresh_prediction();
    return true;
}

void MotionEditorSession::reset_preview() {
    selection_ = anim::MotionSearchResult{};
    history_.clear();
    have_previous_pose_ = false;
    clock_ = 0.0f;
    preview_root_ = {};
    preview_yaw_ = 0.0f;
    intent_ = anim::MotionIntent{};
    paused_ = true;
    if (database_.valid()) {
        static_cast<void>(refresh_preview_binding(nullptr));
    }
}

void MotionEditorSession::set_trajectory_scale(f32 scale) noexcept {
    trajectory_scale_ = std::clamp(scale, 0.1f, 3.0f);
    intent_.trajectory_scale = trajectory_scale_;
    refresh_prediction();
}

void MotionEditorSession::set_top_candidates(u32 count) noexcept {
    top_count_ = std::clamp(count, 1u, 64u);
}

bool MotionEditorSession::scrub(u16 clip, f32 time) {
    if (!preview_ready_ || clip >= playback_clips_.size()) {
        return false;
    }
    const anim::Clip& selected = playback_clips_[clip];
    const f32 length = std::max(selected.duration, 0.0f);
    f32 local_time = time;
    if (selected.loop && length > 0.0f) {
        local_time = std::fmod(time, length);
        if (local_time < 0.0f) {
            local_time += length;
        }
    } else {
        local_time = std::clamp(time, 0.0f, length);
    }
    player_.play_at(clip, local_time, 0.0f);
    player_.evaluate();
    previous_pose_ = player_.pre_rig_pose();
    have_previous_pose_ = true;
    selection_ = anim::MotionSearchResult{};
    candidates_.clear();
    stats_ = anim::MotionSearchStats{};
    debug_ = MotionDebugView{};
    refresh_prediction();
    debug_.valid = true;
    return true;
}

void MotionEditorSession::orbit_preview(f32 delta_yaw, f32 delta_pitch) noexcept {
    preview_camera_.yaw += delta_yaw;
    preview_camera_.pitch = std::clamp(preview_camera_.pitch + delta_pitch, -0.35f, 1.35f);
}

void MotionEditorSession::zoom_preview(f32 delta) noexcept {
    preview_camera_.distance = std::clamp(preview_camera_.distance + delta, 0.8f, 24.0f);
}

void MotionEditorSession::pan_preview(f32 right, f32 up) noexcept {
    const f32 cosine = std::cos(preview_camera_.yaw);
    const f32 sine = std::sin(preview_camera_.yaw);
    preview_camera_.target.x += cosine * right - sine * up;
    preview_camera_.target.z += -sine * right - cosine * up;
    preview_camera_.target.y = std::clamp(preview_camera_.target.y + up * 0.25f, 0.0f, 4.0f);
}

void MotionEditorSession::reset_preview_camera() noexcept {
    preview_camera_ = MotionPreviewCamera{};
}

bool MotionEditorSession::project_preview(const Vec3& world, f32 aspect, Vec2& out) const {
    const MotionPreviewCamera& camera = preview_camera_;
    const f32 cosine_pitch = std::cos(camera.pitch);
    const Vec3 offset{std::sin(camera.yaw) * cosine_pitch, std::sin(camera.pitch),
                            std::cos(camera.yaw) * cosine_pitch};
    const Vec3 eye = camera.target + offset * camera.distance;
    const Vec3 forward = normalize(camera.target - eye);
    const Vec3 right = normalize(cross(forward, Vec3::unit_y()));
    const Vec3 up = cross(right, forward);
    const Vec3 view = world - eye;
    const f32 depth = dot(view, forward);
    if (depth <= 0.05f) {
        return false;
    }
    const f32 safe_aspect = aspect > 0.01f ? aspect : 1.0f;
    const f32 tangent = std::tan(kPreviewFovY * 0.5f);
    const f32 ndc_x = dot(view, right) / (depth * tangent * safe_aspect);
    const f32 ndc_y = dot(view, up) / (depth * tangent);
    out = {0.5f + 0.5f * ndc_x, 0.5f - 0.5f * ndc_y};
    return true;
}

void MotionEditorSession::step() {
    const bool was_paused = paused_;
    paused_ = false;
    advance(step_dt_);
    paused_ = was_paused;
}

void MotionEditorSession::advance(f32 dt) {
    if (!database_.valid() || skeleton_.empty() || paused_ || !(dt > 0.0f)) {
        return;
    }

    // When the clip library cannot supply the baked assets the animated preview
    // is disabled, but the overlay/search still runs from a bind pose. That is
    // the .kmm-only inspection path used by --mm-db.
    anim::Pose bind_pose;
    const anim::Pose* query_pose = nullptr;
    if (preview_ready_ && player_.pose().local.size() >= skeleton_.bone_count()) {
        query_pose = &player_.pre_rig_pose();
    } else {
        bind_pose.reset_to_bind(skeleton_);
        query_pose = &bind_pose;
    }
    if (!anim::build_motion_query(database_, skeleton_, *query_pose, intent_, query_,
                                  have_previous_pose_ ? &previous_pose_ : nullptr, dt)) {
        return;
    }
    query_.continuing_pose = selection_.valid ? selection_.pose : anim::kInvalidMotionPose;

    options_ = anim::MotionSearchOptions{};
    options_.continuing_bias = preset_.continuing_bias;
    options_.max_speed_error = preset_.max_speed_error;
    options_.jump_threshold = preset_.jump_threshold;
    options_.reselect_history = preset_.reselect_history;
    options_.min_play_rate = preset_.min_play_rate;
    options_.max_play_rate = preset_.max_play_rate;
    options_.required_tags = preset_.required_tags;
    options_.excluded_tags = preset_.excluded_tags;
    options_.continuing_pose = query_.continuing_pose;
    options_.now = clock_;
    options_.history = &history_;

    bool should_search = !selection_.valid;
    if (selection_.valid && preset_.search_interval != 0 && throttle_ == 0) {
        should_search = true;
    }

    if (should_search) {
        candidates_.clear();
        const auto search_start = std::chrono::steady_clock::now();
        static_cast<void>(anim::search_motion_database_ranked(
            database_, query_, options_, top_count_, candidates_, &stats_, preset_.backend));
        debug_.search_ms = static_cast<f32>(
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - search_start)
                .count());
        if (!candidates_.empty()) {
            const anim::MotionSearchResult& result = candidates_.front();
            const bool changed = !selection_.valid || result.pose != selection_.pose;
            if (changed) {
                selection_ = result;
                if (preview_ready_) {
                    player_.set_speed(selection_.play_rate);
                    player_.play_at(result.clip, result.time, preset_.blend_time);
                }
                history_.push_back(
                    anim::MotionHistoryEntry{result.asset, result.sample, clock_});
                if (history_.size() > anim::kMotionMaxHistory) {
                    history_.erase(history_.begin());
                }
            } else {
                selection_.cost = result.cost;
            }
        }
    }

    if (preset_.search_interval > 0) {
        throttle_ = (throttle_ + 1) % preset_.search_interval;
    } else {
        throttle_ = 0;
    }

    previous_pose_ = *query_pose;
    have_previous_pose_ = true;
    clock_ += dt;

    Vec3 velocity = intent_.desired_velocity;
    const f32 speed = motion_length(velocity);
    if (speed > kPreviewMaxSpeed && speed > 0.0f) {
        velocity = velocity * (kPreviewMaxSpeed / speed);
    }
    preview_root_ += velocity * dt;
    preview_yaw_ += std::clamp(intent_.desired_yaw_rate, -intent_.max_turn_rate,
                               intent_.max_turn_rate) *
                    dt;

    if (preview_ready_) {
        player_.update(dt);
    }
    capture_debug(query_, false, 0.0f);
}

void MotionEditorSession::refresh_prediction() {
    debug_.predicted.clear();
    debug_.root_position = preview_root_;
    debug_.root_yaw = preview_yaw_;
    Vec3 desired = intent_.desired_velocity;
    const f32 speed = motion_length(desired);
    if (speed > kPreviewMaxSpeed && speed > 0.0f) {
        desired = desired * (kPreviewMaxSpeed / speed);
    }
    debug_.speed = speed;
    if (schema_.features.empty()) {
        constexpr f32 kOffsets[] = {0.0f, 0.25f, 0.5f, 1.0f};
        for (const f32 offset : kOffsets) {
            anim::MotionTrajectoryPoint point;
            point.position = preview_root_ + desired * offset;
            const f32 yaw = preview_yaw_ + intent_.desired_yaw_rate * offset;
            point.facing = {std::sin(yaw), 0.0f, std::cos(yaw)};
            debug_.predicted.push_back(point);
        }
        return;
    }
    for (const anim::MotionFeatureSpec& feature : schema_.features) {
        if (feature.kind != anim::MotionFeatureKind::Trajectory) {
            continue;
        }
        const f32 offset = feature.sample_offset * trajectory_scale_;
        anim::MotionTrajectoryPoint point;
        point.position = preview_root_ + desired * offset;
        const f32 yaw = preview_yaw_ + intent_.desired_yaw_rate * offset;
        point.facing = {std::sin(yaw), 0.0f, std::cos(yaw)};
        debug_.predicted.push_back(point);
    }
}

void MotionEditorSession::capture_debug(const anim::MotionQuery& query, bool continuing,
                                        f32 pose_cost) {
    debug_.valid = database_.valid() && !skeleton_.empty();
    debug_.candidate_count = stats_.candidate_count;
    debug_.considered = stats_.considered;
    debug_.filtered = stats_.filtered;
    debug_.continuing = continuing;
    debug_.pose_cost = pose_cost;
    debug_.chosen_pose = selection_.pose;
    debug_.chosen_clip = selection_.clip;
    debug_.chosen_sample = selection_.sample;
    debug_.play_rate = selection_.play_rate;
    debug_.chosen_clip_name.clear();
    if (selection_.valid && selection_.asset < database_.assets.size()) {
        const anim::MotionAsset& asset = database_.assets[selection_.asset];
        if (asset.clip < playback_clips_.size()) {
            debug_.chosen_clip_name = playback_clips_[asset.clip].name;
        }
    }
    if (selection_.valid) {
        debug_.pose_cost = anim::motion_frame_cost(database_, query, selection_.pose);
    }
    debug_.top.clear();
    for (const anim::MotionSearchResult& result : candidates_) {
        MotionCandidateView view;
        view.pose = result.pose;
        view.clip = result.clip;
        view.sample = result.sample;
        view.cost = result.cost;
        view.play_rate = result.play_rate;
        if (result.asset < database_.assets.size()) {
            const anim::MotionAsset& asset = database_.assets[result.asset];
            view.tag_mask = asset.tag_mask;
            if (asset.clip < playback_clips_.size()) {
                view.clip_name = playback_clips_[asset.clip].name;
            }
        }
        debug_.top.push_back(std::move(view));
    }
    refresh_prediction();
}

u64 MotionEditorSession::state_hash() const {
    u64 hash = 14695981039346656037ull;
    hash_bytes(hash, &selection_.pose, sizeof(selection_.pose));
    hash_bytes(hash, &selection_.sample, sizeof(selection_.sample));
    hash_bytes(hash, &clock_, sizeof(clock_));
    hash_bytes(hash, &preview_yaw_, sizeof(preview_yaw_));
    hash_bytes(hash, &preview_root_, sizeof(preview_root_));
    for (const Transform& transform : player_.pose().local) {
        hash_bytes(hash, &transform.position, sizeof(transform.position));
        hash_bytes(hash, &transform.rotation, sizeof(transform.rotation));
    }
    return hash;
}

MotionPlaybackResult MotionEditorSession::run_playback(
    u32 steps, const std::function<anim::MotionIntent(u32)>& script) {
    MotionPlaybackResult result;
    reset_preview();
    paused_ = false;
    result.frame_hashes.reserve(steps);
    for (u32 step = 0; step < steps; ++step) {
        if (script) {
            intent_ = script(step);
        }
        advance(step_dt_);
        result.frame_hashes.push_back(state_hash());
    }
    result.frames = steps;
    result.final_hash = state_hash();
    paused_ = true;
    return result;
}

} // namespace whale::editor
