#pragma once

#include "whale/audio/AudioTypes.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <array>

namespace whale {

inline constexpr u32 kAudioMaxOccluders = 32;

// Caller-supplied occluder primitive. The spatial layer never includes the
// renderer or physics headers; scene code copies the relevant primitives into
// this list before calling update().
enum class AudioOccluderShape : u8 {
    Sphere = 0,
    Box,
};

// Transmission presets for an occluder primitive. A preset defines the
// high-frequency loss per meter of traversed material and the broadband level
// loss per meter of the same material. The values run from light to dense.
enum class AudioOccluderMaterial : u8 {
    Generic = 0,
    Fabric,
    Wood,
    Concrete,
    Glass,
    Metal,
};

// Per-material transmission values, both in dB lost per meter of traversed
// thickness. `hf_loss_db_per_meter` feeds the optical depth that drives the
// low-pass cutoff; `level_loss_db_per_meter` is the broadband level loss of
// the same traversal. Both are per meter so a stack of occluders adds up: a
// light wall in front of a heavy wall attenuates more than the heavy wall
// alone, never less.
struct AudioOccluderMaterialInfo {
    f32 hf_loss_db_per_meter = 0.0f;
    f32 level_loss_db_per_meter = 0.0f;
};

struct AudioOccluder {
    AudioOccluderShape shape = AudioOccluderShape::Sphere;
    Vec3 center{};
    Vec3 half_extents{0.5f, 0.5f, 0.5f}; // Box only, each component >= 0
    // v2: box orientation in world space. Identity keeps the v1 axis-aligned
    // traversal byte-identical; a non-identity value rotates the listener ->
    // source segment into box-local space before the slab test.
    Quat rotation = Quat::identity();
    f32 radius = 0.5f; // Sphere only, >= 0
    AudioOccluderMaterial material = AudioOccluderMaterial::Generic;
    // Explicit high-frequency loss per meter of traversed material. A
    // negative value selects the material preset; zero makes the primitive
    // transparent to high frequencies only.
    f32 attenuation_db_per_meter = -1.0f;
    // Explicit broadband level loss per meter of traversed material. A
    // negative value selects the material preset; zero makes the primitive
    // transparent to broadband only. A primitive is acoustically transparent
    // when both overrides are zero.
    f32 level_loss_db_per_meter = -1.0f;
    bool enabled = true;
};

// Distance/air/occlusion tuning for one source. All times are seconds.
struct AudioSpatialConfig {
    f32 ref_distance = 1.0f;
    f32 max_distance = 30.0f;
    f32 rolloff = 1.0f;
    AudioAttenuationCurve curve = AudioAttenuationCurve::Inverse;

    // Exponential air absorption: cutoff = 20 kHz * exp(-(d - ref) / distance)
    // below the clamp. Larger values are clearer at range.
    f32 air_absorption_distance = 120.0f;
    f32 air_absorption_min_hz = 1500.0f;

    // Occlusion smoothing. The attack is faster than the release so a blocker
    // appearing in front of a source muffles quickly and clears more gently.
    f32 occlusion_attack_seconds = 0.04f;
    f32 occlusion_release_seconds = 0.18f;
    f32 occlusion_gain_db = -9.0f;

    // Optical depth reference in dB of accumulated high-frequency loss. The
    // raw occlusion factor reaches 1 - 1/e at this depth.
    f32 occlusion_depth_reference_db = 2.0f;
    // Lower clamp for the derived occlusion low-pass cutoff.
    f32 occlusion_min_cutoff_hz = 200.0f;
    // Level-loss smoothing. The broadband loss follows its own attack/release
    // so a material appearing or leaving the path cannot step the gain.
    f32 occlusion_level_attack_seconds = 0.04f;
    f32 occlusion_level_release_seconds = 0.18f;

    bool enable_air_absorption = true;
    bool enable_occlusion = true;
};

// Result of one listener-relative update. Gains are linear, angles are radians
// and cutoffs are Hz. `low_pass_hz` is the minimum of the air and occlusion
// cutoffs, ready for a one-pole low-pass.
struct AudioSpatialState {
    f32 distance = 0.0f;
    f32 azimuth = 0.0f;
    f32 gain = 1.0f;
    f32 gain_db = 0.0f;
    f32 left_gain = 0.70710678f;
    f32 right_gain = 0.70710678f;
    f32 air_cutoff_hz = 20000.0f;
    f32 occlusion = 0.0f;
    f32 occlusion_cutoff_hz = 20000.0f;
    f32 low_pass_hz = 20000.0f;
    f32 doppler_rate = 1.0f;
    // Aggregated optical depth of the current geometry in dB of high
    // frequency loss, before smoothing.
    f32 occlusion_depth_db = 0.0f;
    // Smoothed broadband level loss of the occluder stack in dB, after its
    // own attack/release smoothing. It is subtracted from the occlusion gain,
    // so it can never step when an occluder appears or disappears.
    f32 occlusion_level_loss_db = 0.0f;
    // Occlusion-only gain in dB, already scaled by the smoothed factor.
    f32 occlusion_gain_db = 0.0f;
    bool occluded = false;
};

// Deterministic, allocation-free spatial source. The type is not internally synchronised:
// call update() and read state() from one thread, or publish the value returned by update()
// through the caller's own lock-free handoff before an audio callback reads it. The caller
// owns the occluder array; set_occluders() copies the enabled primitives into a fixed array
// so later edits cannot change the list a reader is walking.
class AudioSpatialSource {
public:
    AudioSpatialSource() = default;
    explicit AudioSpatialSource(const AudioSpatialConfig& config) noexcept { set_config(config); }

    void set_config(const AudioSpatialConfig& config) noexcept;
    [[nodiscard]] const AudioSpatialConfig& config() const noexcept { return config_; }

    void set_listener(const AudioListener& listener) noexcept;
    [[nodiscard]] const AudioListener& listener() const noexcept { return listener_; }

    void set_position(const Vec3& position) noexcept;
    void set_velocity(const Vec3& velocity) noexcept;
    [[nodiscard]] const Vec3& position() const noexcept { return position_; }
    [[nodiscard]] const Vec3& velocity() const noexcept { return velocity_; }

    // Copies up to kAudioMaxOccluders enabled primitives. Passing nullptr or a
    // zero count clears the list.
    void set_occluders(const AudioOccluder* occluders, u32 count) noexcept;
    void clear_occluders() noexcept { occluder_count_ = 0; }
    [[nodiscard]] u32 occluder_count() const noexcept { return occluder_count_; }

    // Advances occlusion smoothing and recomputes every derived value.
    // delta_seconds is clamped to [0, 0.25]; zero keeps the current occlusion
    // except that an empty occluder list resets it (nothing to occlude with once
    // the list is cleared, even without a time step).
    [[nodiscard]] AudioSpatialState update(f32 delta_seconds) noexcept;
    [[nodiscard]] const AudioSpatialState& state() const noexcept { return state_; }

    // Ray/segment helpers, exposed for deterministic tests and editor previews.
    [[nodiscard]] static bool segment_hits_sphere(const Vec3& a, const Vec3& b, const Vec3& center,
                                                  f32 radius) noexcept;
    [[nodiscard]] static bool segment_hits_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                               const Vec3& half_extents) noexcept;

    // Traversal thickness of a segment through a primitive, in meters. A miss
    // and a grazing contact both return zero; the boolean helpers above keep
    // their original hit/no-hit meaning.
    [[nodiscard]] static f32 segment_thickness_sphere(const Vec3& a, const Vec3& b, const Vec3& center,
                                                      f32 radius) noexcept;
    [[nodiscard]] static f32 segment_thickness_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                                   const Vec3& half_extents) noexcept;
    // v2: oriented box helpers. The segment is rotated into the box's local
    // frame and the axis-aligned helpers above are reused.
    [[nodiscard]] static bool segment_hits_oriented_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                                        const Vec3& half_extents,
                                                        const Quat& rotation) noexcept;
    [[nodiscard]] static f32 segment_thickness_oriented_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                                            const Vec3& half_extents,
                                                            const Quat& rotation) noexcept;

    // Transmission values of a material preset. An unknown preset falls back
    // to `AudioOccluderMaterial::Generic`. A caller-installed override (below)
    // takes precedence over the built-in un-calibrated table.
    [[nodiscard]] static AudioOccluderMaterialInfo
    occluder_material_info(AudioOccluderMaterial material) noexcept;

    // v2: calibration hooks for the built-in preset table. Callers with measured
    // material data can replace a preset's loss values; non-finite or negative
    // values are rejected. Overrides are process-wide setup state — install them
    // before the audio callback starts, never from inside it. An unknown preset
    // is rejected. `reset_occluder_material_overrides()` restores all defaults.
    [[nodiscard]] static bool set_occluder_material_info(AudioOccluderMaterial material,
                                                         AudioOccluderMaterialInfo info) noexcept;
    [[nodiscard]] static bool occluder_material_overridden(AudioOccluderMaterial material) noexcept;
    static void reset_occluder_material_overrides() noexcept;

private:
    // Result of the geometric pass over the current occluder list.
    // `depth_db` is the aggregated optical depth before smoothing;
    // `level_loss_db` is the aggregated broadband loss before smoothing.
    struct OcclusionAccumulation {
        f32 depth_db = 0.0f;
        f32 level_loss_db = 0.0f;
        bool hit = false;
    };

    [[nodiscard]] OcclusionAccumulation accumulate_occlusion(const Vec3& listener_position,
                                                             const Vec3& source_position) const noexcept;

    AudioSpatialConfig config_{};
    AudioListener listener_{};
    Vec3 position_{};
    Vec3 velocity_{};
    std::array<AudioOccluder, kAudioMaxOccluders> occluders_{};
    u32 occluder_count_ = 0;
    f32 occlusion_ = 0.0f;
    f32 level_loss_db_ = 0.0f;
    AudioSpatialState state_{};
};

} // namespace whale
