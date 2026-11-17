#pragma once

#include "whale/visage/Morph.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace whale::anim {

// Facial expression set for the Visage lane.
//
// The registry is deliberately data-only: it names and groups the shapes that
// an imported morph set provides. A missing target is a content error, not a
// runtime failure; the rig still evaluates because weights are name-hashed and
// resolved lazily by the renderer/demo.
//
// 48 shapes across 8 regions (brow, eyelid, cheek, jaw, lip, tongue, nose,
// ear). This is an original anime-oriented set with its own names and layout,
// not a clone of any vendor rig, DNA file, or ARKit naming table.

enum class FaceRegion : u8 {
    Brow,
    Eyelid,
    Cheek,
    Jaw,
    Lip,
    Tongue,
    Nose,
    Ear,
    Count,
};

inline constexpr usize kFaceRegionCount = static_cast<usize>(FaceRegion::Count);
inline constexpr usize kFaceShapeCount = 48;
inline constexpr u8 kInvalidFaceShape = 0xFFu;

struct FaceShape {
    std::string_view name;
    FaceRegion region;
    // Authored neutral offset, reserved for rigs that need a non-zero resting
    // shape. The demo rig keeps every offset at zero and lets the procedural
    // blink/breath layers supply the idle motion.
    f32 neutral = 0.0f;
};

constexpr std::array<FaceShape, kFaceShapeCount> kFaceShapes = {{
    // Brow (6)
    {"brow_inner_up_L", FaceRegion::Brow, 0.0f},
    {"brow_inner_up_R", FaceRegion::Brow, 0.0f},
    {"brow_outer_up_L", FaceRegion::Brow, 0.0f},
    {"brow_outer_up_R", FaceRegion::Brow, 0.0f},
    {"brow_down_L", FaceRegion::Brow, 0.0f},
    {"brow_down_R", FaceRegion::Brow, 0.0f},
    // Eyelid (6)
    {"eyelid_upper_close_L", FaceRegion::Eyelid, 0.0f},
    {"eyelid_upper_close_R", FaceRegion::Eyelid, 0.0f},
    {"eyelid_lower_up_L", FaceRegion::Eyelid, 0.0f},
    {"eyelid_lower_up_R", FaceRegion::Eyelid, 0.0f},
    {"eyelid_squint_L", FaceRegion::Eyelid, 0.0f},
    {"eyelid_squint_R", FaceRegion::Eyelid, 0.0f},
    // Cheek (6)
    {"cheek_puff_L", FaceRegion::Cheek, 0.0f},
    {"cheek_puff_R", FaceRegion::Cheek, 0.0f},
    {"cheek_suck_L", FaceRegion::Cheek, 0.0f},
    {"cheek_suck_R", FaceRegion::Cheek, 0.0f},
    {"cheek_raise_L", FaceRegion::Cheek, 0.0f},
    {"cheek_raise_R", FaceRegion::Cheek, 0.0f},
    // Jaw (6)
    {"jaw_open", FaceRegion::Jaw, 0.0f},
    {"jaw_forward", FaceRegion::Jaw, 0.0f},
    {"jaw_back", FaceRegion::Jaw, 0.0f},
    {"jaw_left", FaceRegion::Jaw, 0.0f},
    {"jaw_right", FaceRegion::Jaw, 0.0f},
    {"jaw_clench", FaceRegion::Jaw, 0.0f},
    // Lip (6)
    {"lip_upper_up", FaceRegion::Lip, 0.0f},
    {"lip_upper_down", FaceRegion::Lip, 0.0f},
    {"lip_lower_down", FaceRegion::Lip, 0.0f},
    {"lip_lower_up", FaceRegion::Lip, 0.0f},
    {"lip_corner_pull_L", FaceRegion::Lip, 0.0f},
    {"lip_corner_pull_R", FaceRegion::Lip, 0.0f},
    // Tongue (6)
    {"tongue_forward", FaceRegion::Tongue, 0.0f},
    {"tongue_back", FaceRegion::Tongue, 0.0f},
    {"tongue_left", FaceRegion::Tongue, 0.0f},
    {"tongue_right", FaceRegion::Tongue, 0.0f},
    {"tongue_roll", FaceRegion::Tongue, 0.0f},
    {"tongue_tip_up", FaceRegion::Tongue, 0.0f},
    // Nose (6)
    {"nose_sneer_L", FaceRegion::Nose, 0.0f},
    {"nose_sneer_R", FaceRegion::Nose, 0.0f},
    {"nose_wrinkle", FaceRegion::Nose, 0.0f},
    {"nose_flare_L", FaceRegion::Nose, 0.0f},
    {"nose_flare_R", FaceRegion::Nose, 0.0f},
    {"nose_down", FaceRegion::Nose, 0.0f},
    // Ear (6)
    {"ear_up_L", FaceRegion::Ear, 0.0f},
    {"ear_up_R", FaceRegion::Ear, 0.0f},
    {"ear_back_L", FaceRegion::Ear, 0.0f},
    {"ear_back_R", FaceRegion::Ear, 0.0f},
    {"ear_out_L", FaceRegion::Ear, 0.0f},
    {"ear_out_R", FaceRegion::Ear, 0.0f},
}};

[[nodiscard]] constexpr u8 face_shape_index(std::string_view name) {
    for (usize index = 0; index < kFaceShapes.size(); ++index) {
        if (kFaceShapes[index].name == name) {
            return static_cast<u8>(index);
        }
    }
    return kInvalidFaceShape;
}

[[nodiscard]] const FaceShape* find_face_shape(std::string_view name);
[[nodiscard]] const FaceShape* find_face_shape(u8 index);
[[nodiscard]] const char* face_region_name(FaceRegion region);
[[nodiscard]] Vec3 face_region_color(FaceRegion region);

// Dense per-shape weight vector in registry order. This is the CPU-side
// contract the demo's slider panel and the morph resolver use.
struct FaceWeights {
    std::array<f32, kFaceShapeCount> values{};

    [[nodiscard]] f32& operator[](usize index) { return values[index]; }
    [[nodiscard]] f32 operator[](usize index) const { return values[index]; }
    [[nodiscard]] f32 get(std::string_view name) const;
    void set(std::string_view name, f32 weight);
    void add(std::string_view name, f32 weight);
    void clear();
};

struct FaceKey {
    u8 shape = kInvalidFaceShape;
    f32 weight = 0.0f;
};

struct FaceExpression {
    std::string_view name;
    std::span<const FaceKey> keys;
    // Region of the expression for the demo header/colour.
    FaceRegion region = FaceRegion::Brow;
};

// Expression presets. Keys are additive inside a preset and clamped once.
// `neutral` is empty; the others layer on top of it.
inline constexpr FaceKey kSmileKeys[] = {
    {face_shape_index("lip_corner_pull_L"), 0.85f},
    {face_shape_index("lip_corner_pull_R"), 0.85f},
    {face_shape_index("cheek_raise_L"), 0.45f},
    {face_shape_index("cheek_raise_R"), 0.45f},
    {face_shape_index("eyelid_lower_up_L"), 0.35f},
    {face_shape_index("eyelid_lower_up_R"), 0.35f},
    {face_shape_index("lip_upper_up"), 0.15f},
};
inline constexpr FaceKey kAngryKeys[] = {
    {face_shape_index("brow_down_L"), 0.85f},
    {face_shape_index("brow_down_R"), 0.85f},
    {face_shape_index("eyelid_squint_L"), 0.55f},
    {face_shape_index("eyelid_squint_R"), 0.55f},
    {face_shape_index("jaw_clench"), 0.55f},
    {face_shape_index("nose_sneer_L"), 0.35f},
    {face_shape_index("nose_sneer_R"), 0.35f},
    {face_shape_index("lip_lower_up"), 0.25f},
};
inline constexpr FaceKey kSadKeys[] = {
    {face_shape_index("brow_inner_up_L"), 0.85f},
    {face_shape_index("brow_inner_up_R"), 0.85f},
    {face_shape_index("brow_outer_up_L"), 0.20f},
    {face_shape_index("brow_outer_up_R"), 0.20f},
    {face_shape_index("lip_lower_down"), 0.35f},
    {face_shape_index("jaw_open"), 0.10f},
    {face_shape_index("eyelid_lower_up_L"), 0.25f},
    {face_shape_index("eyelid_lower_up_R"), 0.25f},
};
inline constexpr FaceKey kSurpriseKeys[] = {
    {face_shape_index("brow_inner_up_L"), 0.80f},
    {face_shape_index("brow_inner_up_R"), 0.80f},
    {face_shape_index("brow_outer_up_L"), 0.80f},
    {face_shape_index("brow_outer_up_R"), 0.80f},
    {face_shape_index("jaw_open"), 0.70f},
    {face_shape_index("lip_upper_up"), 0.40f},
    {face_shape_index("lip_lower_down"), 0.55f},
    {face_shape_index("nose_flare_L"), 0.25f},
    {face_shape_index("nose_flare_R"), 0.25f},
};
inline constexpr FaceKey kDisgustKeys[] = {
    {face_shape_index("nose_sneer_L"), 0.90f},
    {face_shape_index("nose_sneer_R"), 0.70f},
    {face_shape_index("nose_wrinkle"), 0.60f},
    {face_shape_index("brow_down_L"), 0.45f},
    {face_shape_index("brow_down_R"), 0.45f},
    {face_shape_index("lip_upper_up"), 0.50f},
    {face_shape_index("jaw_open"), 0.10f},
};
inline constexpr FaceKey kJoyKeys[] = {
    {face_shape_index("lip_corner_pull_L"), 0.90f},
    {face_shape_index("lip_corner_pull_R"), 0.90f},
    {face_shape_index("cheek_raise_L"), 0.55f},
    {face_shape_index("cheek_raise_R"), 0.55f},
    {face_shape_index("eyelid_squint_L"), 0.35f},
    {face_shape_index("eyelid_squint_R"), 0.35f},
    {face_shape_index("cheek_puff_L"), 0.20f},
    {face_shape_index("cheek_puff_R"), 0.20f},
};
inline constexpr FaceKey kFocusKeys[] = {
    {face_shape_index("brow_down_L"), 0.40f},
    {face_shape_index("brow_down_R"), 0.40f},
    {face_shape_index("eyelid_squint_L"), 0.40f},
    {face_shape_index("eyelid_squint_R"), 0.40f},
    {face_shape_index("jaw_clench"), 0.30f},
    {face_shape_index("lip_upper_down"), 0.20f},
    {face_shape_index("lip_lower_up"), 0.20f},
};
inline constexpr FaceKey kWinkKeys[] = {
    {face_shape_index("eyelid_upper_close_L"), 1.00f},
    {face_shape_index("eyelid_lower_up_L"), 0.65f},
    {face_shape_index("lip_corner_pull_R"), 0.35f},
    {face_shape_index("cheek_raise_R"), 0.20f},
};
inline constexpr FaceKey kKissKeys[] = {
    {face_shape_index("lip_upper_down"), 0.65f},
    {face_shape_index("lip_lower_up"), 0.65f},
    {face_shape_index("lip_corner_pull_L"), 0.25f},
    {face_shape_index("lip_corner_pull_R"), 0.25f},
    {face_shape_index("jaw_open"), 0.08f},
};
inline constexpr FaceKey kSmirkKeys[] = {
    {face_shape_index("lip_corner_pull_L"), 0.70f},
    {face_shape_index("cheek_raise_L"), 0.30f},
    {face_shape_index("eyelid_squint_L"), 0.18f},
    {face_shape_index("brow_outer_up_L"), 0.12f},
};

inline constexpr std::array<FaceExpression, 11> kFaceExpressions = {{
    {"neutral", {}, FaceRegion::Brow},
    {"smile", std::span<const FaceKey>(kSmileKeys), FaceRegion::Lip},
    {"angry", std::span<const FaceKey>(kAngryKeys), FaceRegion::Brow},
    {"sad", std::span<const FaceKey>(kSadKeys), FaceRegion::Brow},
    {"surprise", std::span<const FaceKey>(kSurpriseKeys), FaceRegion::Eyelid},
    {"disgust", std::span<const FaceKey>(kDisgustKeys), FaceRegion::Nose},
    {"joy", std::span<const FaceKey>(kJoyKeys), FaceRegion::Cheek},
    {"focus", std::span<const FaceKey>(kFocusKeys), FaceRegion::Brow},
    {"wink", std::span<const FaceKey>(kWinkKeys), FaceRegion::Eyelid},
    {"kiss", std::span<const FaceKey>(kKissKeys), FaceRegion::Lip},
    {"smirk", std::span<const FaceKey>(kSmirkKeys), FaceRegion::Lip},
}};

[[nodiscard]] const FaceExpression* find_face_expression(std::string_view name);
[[nodiscard]] const FaceExpression* face_expression_default();

// Adds a preset to `out` (clamped) without clearing it first.
void apply_face_expression(const FaceExpression& expression, FaceWeights& out);

// ---------------------------------------------------------------------------
// Procedural layers
// ---------------------------------------------------------------------------

// Deterministic hash -> [0, 1). Used by blink intervals and saccade targets;
// the same (seed, counter) always yields the same value on every platform.
[[nodiscard]] f32 face_hash01(u32 seed, u32 counter);

struct BlinkParams {
    f32 base_interval = 3.60f;
    f32 interval_jitter = 1.40f;
    f32 close_time = 0.055f;
    f32 hold_time = 0.025f;
    f32 open_time = 0.120f;
    f32 double_chance = 0.18f;
    f32 double_gap = 0.22f;
    f32 left_gain = 1.00f;
    f32 right_gain = 0.96f;
    f32 right_delay = 0.018f;
};

// Blink column for one eye in [0, 1]. `side` selects the left (0) or right (1)
// eye. The function recomputes from time every call; it is never stateful.
[[nodiscard]] f32 blink_weight(f64 time, const BlinkParams& params, u32 seed, u32 side);

struct SaccadeParams {
    f32 interval = 0.52f;
    f32 transition = 0.055f;
    f32 yaw_amplitude = 0.16f;
    f32 pitch_amplitude = 0.10f;
};

// Deterministic gaze in radians (yaw, pitch). Targets are hashed per interval
// and eased across `transition` seconds.
[[nodiscard]] Vec2 saccade_gaze(f64 time, const SaccadeParams& params, u32 seed);

struct BreathParams {
    f32 period = 4.2f;
    f32 nose_gain = 0.10f;
    f32 cheek_gain = 0.06f;
    f32 jaw_gain = 0.03f;
};

[[nodiscard]] f32 breath_phase(f64 time, const BreathParams& params);

enum class Phoneme : u8 {
    Silence,
    A,
    E,
    I,
    O,
    U,
    M,
    F,
    L,
    W,
    N,
    R,
    T,
    H,
    Count,
};

struct PhonemeEvent {
    f32 start = 0.0f;
    f32 duration = 0.08f;
    Phoneme phoneme = Phoneme::Silence;
};

struct LipFlapTrack {
    std::vector<PhonemeEvent> events;
    f32 duration = 0.0f;
    bool loop = true;
};

// A tiny deterministic phoneme track used by the demo and tests. The words are
// placeholders; only the timing and viseme sequence matter.
[[nodiscard]] LipFlapTrack make_demo_lip_flap_track();

// Samples a viseme track into `out` (adds weights, clamped 0..1). Events
// cross-fade over 35 ms so a fast track does not click.
void sample_lip_flap(const LipFlapTrack& track, f64 time, FaceWeights& out, f32 gain = 1.0f);

struct ProceduralFaceParams {
    BlinkParams blink{};
    SaccadeParams saccade{};
    BreathParams breath{};
    f32 lip_gain = 0.85f;
};

struct ProceduralFaceState {
    f32 left_blink = 0.0f;
    f32 right_blink = 0.0f;
    Vec2 gaze{};
    f32 breath = 0.0f;
    FaceWeights lip{};
};

[[nodiscard]] ProceduralFaceState evaluate_procedural_face(
    f64 time, const ProceduralFaceParams& params, u32 seed, const LipFlapTrack* lip_track = nullptr);

// Adds the procedural layers to `out`: blink/breath are additive, lip-flap is
// additive but limited to lip/tongue/jaw shapes. Call after the base preset.
void apply_procedural_face(const ProceduralFaceState& state, const ProceduralFaceParams& params,
                           FaceWeights& out);

// ---------------------------------------------------------------------------
// Rig
// ---------------------------------------------------------------------------

// Evaluates one frame from immutable inputs. Order is fixed so results are
// deterministic and independent of hash/allocation order:
//   1. expression preset (additive keys, clamped)
//   2. procedural blink / breath / lip-flap (additive)
//   3. user overrides (replace that shape's weight)
//   4. final clamp to [0, 1]
struct FaceRigInput {
    const FaceExpression* expression = nullptr;
    std::span<const f32> overrides = {};
    // 0 = no override for that shape; 1 = replace with `override_values[i]`.
    std::span<const u8> override_mask = {};
    f64 time = 0.0;
    u32 seed = 0;
    const ProceduralFaceParams* procedural = nullptr;
    const LipFlapTrack* lip_track = nullptr;
};

void evaluate_face_rig(const FaceRigInput& input, FaceWeights& out);

class FaceRig {
public:
    FaceRig();

    void set_expression(const FaceExpression& expression);
    [[nodiscard]] bool set_expression(std::string_view name);
    [[nodiscard]] const FaceExpression& expression() const { return *expression_; }

    void set_override(std::string_view shape, f32 weight);
    void set_override(u8 shape, f32 weight);
    void clear_override(std::string_view shape);
    void clear_overrides();
    [[nodiscard]] bool has_override(u8 shape) const;

    void set_time(f64 time) { time_ = time; }
    void set_seed(u32 seed) { seed_ = seed; }
    void set_lip_track(const LipFlapTrack* track) { lip_track_ = track; }
    void set_procedural_params(const ProceduralFaceParams& params) { params_ = params; }

    void evaluate();
    [[nodiscard]] const FaceWeights& weights() const { return weights_; }
    [[nodiscard]] const ProceduralFaceState& state() const { return state_; }

private:
    const FaceExpression* expression_ = nullptr;
    std::array<f32, kFaceShapeCount> overrides_{};
    std::array<u8, kFaceShapeCount> override_mask_{};
    ProceduralFaceParams params_{};
    const LipFlapTrack* lip_track_ = nullptr;
    f64 time_ = 0.0;
    u32 seed_ = 0;
    FaceWeights weights_{};
    ProceduralFaceState state_{};
};

} // namespace whale::anim
