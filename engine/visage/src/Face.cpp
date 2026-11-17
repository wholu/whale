#include "whale/visage/Face.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace whale::anim {
namespace {

constexpr f32 kPi32 = 3.14159265358979323846f;

[[nodiscard]] f32 saturate(f32 value) {
    return std::min(std::max(value, 0.0f), 1.0f);
}

[[nodiscard]] f32 smoothstep01(f32 value) {
    const f32 t = saturate(value);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] Vec2 lerp(Vec2 a, Vec2 b, f32 alpha) {
    return {a.x + (b.x - a.x) * alpha, a.y + (b.y - a.y) * alpha};
}

[[nodiscard]] f32 wrap_time(f64 time, f64 duration) {
    if (duration <= 0.0) {
        return 0.0f;
    }
    f64 wrapped = std::fmod(time, duration);
    if (wrapped < 0.0) {
        wrapped += duration;
    }
    return static_cast<f32>(wrapped);
}

// A single blink pulse with a short hold. Returns 0 outside the pulse window.
[[nodiscard]] f32 blink_pulse(f32 local_time, const BlinkParams& params) {
    if (local_time < 0.0f) {
        return 0.0f;
    }
    const f32 close_end = params.close_time;
    if (local_time < close_end) {
        return smoothstep01(local_time / std::max(params.close_time, 1.0e-4f));
    }
    const f32 hold_end = close_end + params.hold_time;
    if (local_time < hold_end) {
        return 1.0f;
    }
    const f32 open_end = hold_end + params.open_time;
    if (local_time < open_end) {
        return 1.0f - smoothstep01((local_time - hold_end) / std::max(params.open_time, 1.0e-4f));
    }
    return 0.0f;
}

[[nodiscard]] constexpr u8 phoneme_shape(Phoneme phoneme, u32 slot) {
    // Four slots per phoneme (jaw / lip upper / lip lower / tongue or cheek).
    switch (phoneme) {
    case Phoneme::A:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_lower_down")
                                      : (slot == 2 ? face_shape_index("lip_upper_up")
                                                   : kInvalidFaceShape));
    case Phoneme::E:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_corner_pull_L")
                                      : (slot == 2 ? face_shape_index("lip_upper_up")
                                                   : kInvalidFaceShape));
    case Phoneme::I:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_corner_pull_R")
                                      : (slot == 2 ? face_shape_index("lip_upper_up")
                                                   : kInvalidFaceShape));
    case Phoneme::O:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_upper_down")
                                      : (slot == 2 ? face_shape_index("lip_lower_up")
                                                   : kInvalidFaceShape));
    case Phoneme::U:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_upper_down")
                                      : (slot == 2 ? face_shape_index("lip_lower_up")
                                                   : kInvalidFaceShape));
    case Phoneme::M:
        return slot == 0 ? kInvalidFaceShape
                         : (slot == 1 ? face_shape_index("lip_upper_down")
                                      : (slot == 2 ? face_shape_index("lip_lower_up")
                                                   : kInvalidFaceShape));
    case Phoneme::F:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_upper_down")
                                      : (slot == 2 ? face_shape_index("lip_lower_up")
                                                   : kInvalidFaceShape));
    case Phoneme::L:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("tongue_tip_up")
                                      : (slot == 2 ? face_shape_index("lip_lower_down")
                                                   : kInvalidFaceShape));
    case Phoneme::W:
        return slot == 0 ? kInvalidFaceShape
                         : (slot == 1 ? face_shape_index("lip_upper_down")
                                      : (slot == 2 ? face_shape_index("lip_lower_up")
                                                   : kInvalidFaceShape));
    case Phoneme::N:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_upper_down")
                                      : (slot == 2 ? face_shape_index("lip_lower_up")
                                                   : face_shape_index("tongue_tip_up")));
    case Phoneme::R:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_corner_pull_L")
                                      : (slot == 2 ? face_shape_index("lip_corner_pull_R")
                                                   : face_shape_index("tongue_roll")));
    case Phoneme::T:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_upper_down")
                                      : (slot == 2 ? face_shape_index("lip_lower_up")
                                                   : face_shape_index("tongue_tip_up")));
    case Phoneme::H:
        return slot == 0 ? face_shape_index("jaw_open")
                         : (slot == 1 ? face_shape_index("lip_lower_down")
                                      : (slot == 2 ? face_shape_index("lip_upper_up")
                                                   : face_shape_index("tongue_back")));
    default:
        return kInvalidFaceShape;
    }
}

[[nodiscard]] constexpr f32 phoneme_gain(Phoneme phoneme, u32 slot) {
    switch (phoneme) {
    case Phoneme::A:
        return slot == 0 ? 0.50f : (slot == 1 ? 0.42f : (slot == 2 ? 0.18f : 0.0f));
    case Phoneme::E:
        return slot == 0 ? 0.26f : (slot == 1 ? 0.30f : (slot == 2 ? 0.14f : 0.0f));
    case Phoneme::I:
        return slot == 0 ? 0.14f : (slot == 1 ? 0.34f : (slot == 2 ? 0.12f : 0.0f));
    case Phoneme::O:
        return slot == 0 ? 0.40f : (slot == 1 ? 0.38f : (slot == 2 ? 0.36f : 0.0f));
    case Phoneme::U:
        return slot == 0 ? 0.20f : (slot == 1 ? 0.46f : (slot == 2 ? 0.44f : 0.0f));
    case Phoneme::M:
        return slot == 1 ? 0.62f : (slot == 2 ? 0.62f : 0.0f);
    case Phoneme::F:
        return slot == 0 ? 0.06f : (slot == 1 ? 0.28f : (slot == 2 ? 0.28f : 0.0f));
    case Phoneme::L:
        return slot == 0 ? 0.20f : (slot == 1 ? 0.48f : (slot == 2 ? 0.22f : 0.0f));
    case Phoneme::W:
        return slot == 1 ? 0.44f : (slot == 2 ? 0.44f : 0.0f);
    case Phoneme::N:
        return slot == 0 ? 0.10f : (slot == 1 ? 0.10f : (slot == 2 ? 0.10f : 0.34f));
    case Phoneme::R:
        return slot == 0 ? 0.16f : (slot == 1 ? 0.16f : (slot == 2 ? 0.16f : 0.30f));
    case Phoneme::T:
        return slot == 0 ? 0.08f : (slot == 1 ? 0.12f : (slot == 2 ? 0.12f : 0.46f));
    case Phoneme::H:
        return slot == 0 ? 0.24f : (slot == 1 ? 0.10f : (slot == 2 ? 0.08f : 0.12f));
    default:
        return 0.0f;
    }
}

} // namespace

const FaceShape* find_face_shape(std::string_view name) {
    const u8 index = face_shape_index(name);
    return index == kInvalidFaceShape ? nullptr : &kFaceShapes[index];
}

const FaceShape* find_face_shape(u8 index) {
    return index < kFaceShapes.size() ? &kFaceShapes[index] : nullptr;
}

const char* face_region_name(FaceRegion region) {
    switch (region) {
    case FaceRegion::Brow:
        return "brow";
    case FaceRegion::Eyelid:
        return "eyelid";
    case FaceRegion::Cheek:
        return "cheek";
    case FaceRegion::Jaw:
        return "jaw";
    case FaceRegion::Lip:
        return "lip";
    case FaceRegion::Tongue:
        return "tongue";
    case FaceRegion::Nose:
        return "nose";
    case FaceRegion::Ear:
        return "ear";
    default:
        return "unknown";
    }
}

Vec3 face_region_color(FaceRegion region) {
    switch (region) {
    case FaceRegion::Brow:
        return {0.92f, 0.62f, 0.35f};
    case FaceRegion::Eyelid:
        return {0.45f, 0.72f, 0.95f};
    case FaceRegion::Cheek:
        return {0.95f, 0.48f, 0.55f};
    case FaceRegion::Jaw:
        return {0.55f, 0.85f, 0.50f};
    case FaceRegion::Lip:
        return {0.95f, 0.45f, 0.75f};
    case FaceRegion::Tongue:
        return {0.85f, 0.35f, 0.40f};
    case FaceRegion::Nose:
        return {0.85f, 0.78f, 0.35f};
    case FaceRegion::Ear:
        return {0.55f, 0.55f, 0.90f};
    default:
        return {0.8f, 0.8f, 0.8f};
    }
}

f32 FaceWeights::get(std::string_view name) const {
    const u8 index = face_shape_index(name);
    return index == kInvalidFaceShape ? 0.0f : values[index];
}

void FaceWeights::set(std::string_view name, f32 weight) {
    const u8 index = face_shape_index(name);
    if (index != kInvalidFaceShape) {
        values[index] = std::isfinite(weight) ? std::min(std::max(weight, 0.0f), 1.0f) : 0.0f;
    }
}

void FaceWeights::add(std::string_view name, f32 weight) {
    const u8 index = face_shape_index(name);
    if (index != kInvalidFaceShape) {
        values[index] = std::min(std::max(values[index] + (std::isfinite(weight) ? weight : 0.0f), 0.0f),
                                 1.0f);
    }
}

void FaceWeights::clear() {
    values.fill(0.0f);
}

const FaceExpression* find_face_expression(std::string_view name) {
    for (const FaceExpression& expression : kFaceExpressions) {
        if (expression.name == name) {
            return &expression;
        }
    }
    return nullptr;
}

const FaceExpression* face_expression_default() {
    return &kFaceExpressions[0];
}

void apply_face_expression(const FaceExpression& expression, FaceWeights& out) {
    for (const FaceKey& key : expression.keys) {
        if (key.shape < kFaceShapeCount) {
            out.values[key.shape] = std::min(std::max(out.values[key.shape] + key.weight, 0.0f), 1.0f);
        }
    }
}

f32 face_hash01(u32 seed, u32 counter) {
    // SplitMix32 finalizer. The constants are the standard avalanche mix, not
    // an engine-specific table; the exact sequence is part of the facial rig's
    // determinism contract and is tested.
    u32 value = seed + counter * 0x9E3779B9u;
    value ^= value >> 16;
    value *= 0x7FEB352Du;
    value ^= value >> 15;
    value *= 0x846CA68Bu;
    value ^= value >> 16;
    return static_cast<f32>(value & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

f32 blink_weight(f64 time, const BlinkParams& params, u32 seed, u32 side) {
    const f32 delay = side == 0 ? 0.0f : std::max(params.right_delay, 0.0f);
    f64 local_time = time + static_cast<f64>(delay);
    if (local_time < 0.0) {
        local_time = 0.0;
    }

    // Eight blinking slots make the interval jitter deterministic without
    // storing state. The slot durations sum to one loop period.
    constexpr u32 kSlots = 8;
    f32 intervals[kSlots]{};
    f32 period = 0.0f;
    for (u32 slot = 0; slot < kSlots; ++slot) {
        intervals[slot] = std::max(params.base_interval +
                                       params.interval_jitter * (face_hash01(seed, slot) * 2.0f - 1.0f),
                                   0.35f);
        period += intervals[slot];
    }
    const f32 loop_time = wrap_time(local_time, static_cast<f64>(period));

    f32 cursor = 0.0f;
    for (u32 slot = 0; slot < kSlots; ++slot) {
        if (loop_time < cursor + intervals[slot]) {
            const f32 local = loop_time - cursor;
            f32 weight = blink_pulse(local, params);
            const f32 first_duration =
                params.close_time + params.hold_time + params.open_time;
            if (face_hash01(seed, 101u + slot) < params.double_chance) {
                const f32 second = local - (first_duration + params.double_gap);
                weight = std::max(weight, blink_pulse(second, params));
            }
            const f32 gain = side == 0 ? params.left_gain : params.right_gain;
            return saturate(weight * gain);
        }
        cursor += intervals[slot];
    }
    return 0.0f;
}

Vec2 saccade_gaze(f64 time, const SaccadeParams& params, u32 seed) {
    const f32 interval = std::max(params.interval, 0.05f);
    if (time <= 0.0) {
        return {0.0f, 0.0f};
    }
    const u32 step = static_cast<u32>(time / static_cast<f64>(interval));
    const f32 local = static_cast<f32>(time - static_cast<f64>(step) * interval);
    const f32 ease = smoothstep01(local / std::max(params.transition, 1.0e-4f));

    const auto target = [&](u32 index) {
        const f32 yaw = (face_hash01(seed, index * 2u + 1u) * 2.0f - 1.0f) * params.yaw_amplitude;
        const f32 pitch =
            (face_hash01(seed, index * 2u + 2u) * 2.0f - 1.0f) * params.pitch_amplitude;
        return Vec2{yaw, pitch};
    };
    const Vec2 previous = target(step == 0 ? 0u : step - 1u);
    const Vec2 next = target(step + 1u);
    return lerp(previous, next, ease);
}

f32 breath_phase(f64 time, const BreathParams& params) {
    const f32 period = std::max(params.period, 0.1f);
    return 0.5f - 0.5f * std::cos(2.0f * kPi32 * static_cast<f32>(time) / period);
}

LipFlapTrack make_demo_lip_flap_track() {
    LipFlapTrack track;
    track.loop = true;
    const Phoneme sequence[] = {Phoneme::E, Phoneme::L, Phoneme::N, Phoneme::A,
                                Phoneme::R, Phoneme::U, Phoneme::M, Phoneme::E,
                                Phoneme::T, Phoneme::A, Phoneme::H, Phoneme::U};
    const f32 durations[] = {0.10f, 0.08f, 0.08f, 0.12f, 0.08f, 0.10f, 0.12f, 0.08f, 0.07f, 0.12f,
                             0.08f, 0.10f};
    f32 cursor = 0.04f;
    for (usize index = 0; index < std::size(sequence); ++index) {
        const f32 gap = index == 0 ? 0.0f : 0.035f;
        cursor += gap;
        track.events.push_back({cursor, durations[index], sequence[index]});
        cursor += durations[index];
    }
    track.duration = cursor + 0.12f;
    return track;
}

void sample_lip_flap(const LipFlapTrack& track, f64 time, FaceWeights& out, f32 gain) {
    if (track.events.empty() || track.duration <= 0.0f) {
        return;
    }
    // A non-looping track is a one-shot: sample at the real elapsed time
    // (clamped inside the clip). Using zero here pinned every frame to the
    // first phoneme and made non-looping lip flaps static.
    const f32 local = track.loop
                          ? wrap_time(time, static_cast<f64>(track.duration))
                          : static_cast<f32>(
                                std::clamp(time, 0.0, static_cast<f64>(track.duration)));
    const f32 fade = 0.035f;
    for (const PhonemeEvent& event : track.events) {
        const f32 end = event.start + std::max(event.duration, 0.0f);
        f32 amount = 0.0f;
        if (local >= event.start && local <= end) {
            const f32 in = smoothstep01((local - event.start) / std::max(fade, 1.0e-4f));
            const f32 out = smoothstep01((end - local) / std::max(fade, 1.0e-4f));
            amount = std::min(in, out);
        } else if (!track.loop && local > end) {
            continue;
        }
        if (amount <= 0.0f) {
            continue;
        }
        for (u32 slot = 0; slot < 4; ++slot) {
            const u8 shape = phoneme_shape(event.phoneme, slot);
            if (shape != kInvalidFaceShape) {
                const f32 weight = phoneme_gain(event.phoneme, slot) * amount * gain;
                out.values[shape] = std::min(std::max(out.values[shape] + weight, 0.0f), 1.0f);
            }
        }
    }
}

ProceduralFaceState evaluate_procedural_face(f64 time, const ProceduralFaceParams& params, u32 seed,
                                             const LipFlapTrack* lip_track) {
    ProceduralFaceState state;
    state.left_blink = blink_weight(time, params.blink, seed, 0);
    state.right_blink = blink_weight(time, params.blink, seed, 1);
    state.gaze = saccade_gaze(time, params.saccade, seed);
    state.breath = breath_phase(time, params.breath);
    if (lip_track != nullptr) {
        sample_lip_flap(*lip_track, time, state.lip, params.lip_gain);
    }
    return state;
}

void apply_procedural_face(const ProceduralFaceState& state, const ProceduralFaceParams& params,
                           FaceWeights& out) {
    const auto add = [&](u8 shape, f32 weight) {
        if (shape < kFaceShapeCount) {
            out.values[shape] = std::min(std::max(out.values[shape] + weight, 0.0f), 1.0f);
        }
    };

    // Blink is split between the upper lid (primary) and the lower lid (a
    // smaller counter-motion) so a closed eye reads as a lid meeting, not a
    // shrinking eyeball.
    add(face_shape_index("eyelid_upper_close_L"), state.left_blink);
    add(face_shape_index("eyelid_lower_up_L"), state.left_blink * 0.55f);
    add(face_shape_index("eyelid_upper_close_R"), state.right_blink);
    add(face_shape_index("eyelid_lower_up_R"), state.right_blink * 0.55f);

    add(face_shape_index("nose_flare_L"), state.breath * params.breath.nose_gain);
    add(face_shape_index("nose_flare_R"), state.breath * params.breath.nose_gain);
    add(face_shape_index("cheek_raise_L"), state.breath * params.breath.cheek_gain);
    add(face_shape_index("cheek_raise_R"), state.breath * params.breath.cheek_gain);
    add(face_shape_index("jaw_open"), state.breath * params.breath.jaw_gain);

    for (usize index = 0; index < kFaceShapeCount; ++index) {
        add(static_cast<u8>(index), state.lip.values[index]);
    }
}

void evaluate_face_rig(const FaceRigInput& input, FaceWeights& out) {
    out.clear();
    const FaceExpression* expression = input.expression != nullptr ? input.expression
                                                                   : face_expression_default();
    apply_face_expression(*expression, out);

    ProceduralFaceParams default_params;
    const ProceduralFaceParams& params = input.procedural != nullptr ? *input.procedural : default_params;
    const ProceduralFaceState state =
        evaluate_procedural_face(input.time, params, input.seed, input.lip_track);
    apply_procedural_face(state, params, out);

    for (usize index = 0; index < kFaceShapeCount; ++index) {
        if (index < input.override_mask.size() && input.override_mask[index] != 0 &&
            index < input.overrides.size() && std::isfinite(input.overrides[index])) {
            out.values[index] = std::min(std::max(input.overrides[index], 0.0f), 1.0f);
        }
    }
    for (f32& value : out.values) {
        value = std::isfinite(value) ? std::min(std::max(value, 0.0f), 1.0f) : 0.0f;
    }
}

FaceRig::FaceRig() : expression_(face_expression_default()) {}

void FaceRig::set_expression(const FaceExpression& expression) {
    expression_ = &expression;
}

bool FaceRig::set_expression(std::string_view name) {
    const FaceExpression* expression = find_face_expression(name);
    if (expression == nullptr) {
        return false;
    }
    expression_ = expression;
    return true;
}

void FaceRig::set_override(std::string_view shape, f32 weight) {
    const u8 index = face_shape_index(shape);
    if (index != kInvalidFaceShape) {
        set_override(index, weight);
    }
}

void FaceRig::set_override(u8 shape, f32 weight) {
    if (shape >= kFaceShapeCount) {
        return;
    }
    overrides_[shape] = std::isfinite(weight) ? std::min(std::max(weight, 0.0f), 1.0f) : 0.0f;
    override_mask_[shape] = 1;
}

void FaceRig::clear_override(std::string_view shape) {
    const u8 index = face_shape_index(shape);
    if (index != kInvalidFaceShape) {
        override_mask_[index] = 0;
    }
}

void FaceRig::clear_overrides() {
    override_mask_.fill(0);
    overrides_.fill(0.0f);
}

bool FaceRig::has_override(u8 shape) const {
    return shape < kFaceShapeCount && override_mask_[shape] != 0;
}

void FaceRig::evaluate() {
    FaceRigInput input;
    input.expression = expression_;
    input.overrides = std::span<const f32>(overrides_);
    input.override_mask = std::span<const u8>(override_mask_);
    input.time = time_;
    input.seed = seed_;
    input.procedural = &params_;
    input.lip_track = lip_track_;
    evaluate_face_rig(input, weights_);
    state_ = evaluate_procedural_face(time_, params_, seed_, lip_track_);
}

} // namespace whale::anim
