#include "whale/audio/AudioMixer.h"

#include "whale/audio/AudioClip.h"
#include "whale/audio/StreamSource.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace whale {

namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kSilence = 1.0e-5f;
constexpr u32 kMaxCommandsPerBlock = 256;

// Pending-release slot guard.
// Process-wide opt-in switch and additive diagnostics; no mixer touches these
// when the switch is off. The per-slot state lives on the mixer instance.
std::atomic<bool> g_release_slot_guard{false};
std::atomic<u64> g_stale_reuse_skipped{0};
std::atomic<u64> g_releases_completed{0};
std::atomic<u64> g_duplicate_pins_prevented{0};

[[nodiscard]] f32 clamp_finite(f32 value, f32 low, f32 high) noexcept {
    if (!std::isfinite(value)) {
        return 0.0f;
    }
    return std::clamp(value, low, high);
}

[[nodiscard]] f32 voice_amplitude(const auto& voice) noexcept {
    return std::max(std::fabs(voice.current_left), std::fabs(voice.current_right));
}

} // namespace

void set_audio_release_slot_guard(bool enabled) noexcept {
    g_release_slot_guard.store(enabled, std::memory_order_release);
}

bool audio_release_slot_guard_enabled() noexcept {
    return g_release_slot_guard.load(std::memory_order_acquire);
}

AudioReleaseSlotStats audio_release_slot_stats() noexcept {
    AudioReleaseSlotStats stats;
    stats.stale_reuse_skipped = g_stale_reuse_skipped.load(std::memory_order_relaxed);
    stats.releases_completed = g_releases_completed.load(std::memory_order_relaxed);
    stats.duplicate_pins_prevented = g_duplicate_pins_prevented.load(std::memory_order_relaxed);
    return stats;
}

void reset_audio_release_slot_stats() noexcept {
    g_stale_reuse_skipped.store(0, std::memory_order_relaxed);
    g_releases_completed.store(0, std::memory_order_relaxed);
    g_duplicate_pins_prevented.store(0, std::memory_order_relaxed);
}

AudioStatsSnapshot AudioStats::snapshot() const noexcept {
    AudioStatsSnapshot values;
    values.logical_voices = logical_voices_.load(std::memory_order_relaxed);
    values.real_voices = real_voices_.load(std::memory_order_relaxed);
    values.virtual_voices = virtual_voices_.load(std::memory_order_relaxed);
    values.active_voices = active_voices_.load(std::memory_order_relaxed);
    values.underruns = underruns_.load(std::memory_order_relaxed);
    values.frames_rendered = frames_rendered_.load(std::memory_order_relaxed);
    values.callback_ms_last = callback_ms_last_.load(std::memory_order_relaxed);
    values.callback_ms_p50 = callback_ms_p50_.load(std::memory_order_relaxed);
    values.callback_ms_p99 = callback_ms_p99_.load(std::memory_order_relaxed);
    values.callback_ms_peak = callback_ms_peak_.load(std::memory_order_relaxed);
    for (u32 bus = 0; bus < kAudioBusCount; ++bus) {
        values.bus_peak_db[bus] = bus_peak_db_[bus].load(std::memory_order_relaxed);
        values.bus_gain[bus] = bus_gain_[bus].load(std::memory_order_relaxed);
    }
    values.dsp_ms_last = dsp_ms_last_.load(std::memory_order_relaxed);
    values.dsp_ms_peak = dsp_ms_peak_.load(std::memory_order_relaxed);
    values.effect_nodes = effect_nodes_.load(std::memory_order_relaxed);
    values.hrtf_voices = hrtf_voices_.load(std::memory_order_relaxed);
    values.resident_bytes = resident_bytes_.load(std::memory_order_relaxed);
    values.stream_bytes = stream_bytes_.load(std::memory_order_relaxed);
    values.device_sample_rate = device_sample_rate_.load(std::memory_order_relaxed);
    values.period_frames = period_frames_.load(std::memory_order_relaxed);
    values.device_lost = device_lost_.load(std::memory_order_acquire);
    return values;
}

void AudioStats::publish(const AudioStatsSnapshot& values) noexcept {
    logical_voices_.store(values.logical_voices, std::memory_order_relaxed);
    real_voices_.store(values.real_voices, std::memory_order_relaxed);
    virtual_voices_.store(values.virtual_voices, std::memory_order_relaxed);
    active_voices_.store(values.active_voices, std::memory_order_relaxed);
    underruns_.store(values.underruns, std::memory_order_relaxed);
    frames_rendered_.store(values.frames_rendered, std::memory_order_relaxed);
    callback_ms_last_.store(values.callback_ms_last, std::memory_order_relaxed);
    callback_ms_p50_.store(values.callback_ms_p50, std::memory_order_relaxed);
    callback_ms_p99_.store(values.callback_ms_p99, std::memory_order_relaxed);
    callback_ms_peak_.store(values.callback_ms_peak, std::memory_order_relaxed);
    for (u32 bus = 0; bus < kAudioBusCount; ++bus) {
        bus_peak_db_[bus].store(values.bus_peak_db[bus], std::memory_order_relaxed);
        bus_gain_[bus].store(values.bus_gain[bus], std::memory_order_relaxed);
    }
    dsp_ms_last_.store(values.dsp_ms_last, std::memory_order_relaxed);
    dsp_ms_peak_.store(values.dsp_ms_peak, std::memory_order_relaxed);
    effect_nodes_.store(values.effect_nodes, std::memory_order_relaxed);
    hrtf_voices_.store(values.hrtf_voices, std::memory_order_relaxed);
    resident_bytes_.store(values.resident_bytes, std::memory_order_relaxed);
    stream_bytes_.store(values.stream_bytes, std::memory_order_relaxed);
    device_sample_rate_.store(values.device_sample_rate, std::memory_order_relaxed);
    period_frames_.store(values.period_frames, std::memory_order_relaxed);
}

f32 db_to_linear(f32 db) noexcept {
    if (!std::isfinite(db)) {
        return 0.0f;
    }
    return std::pow(10.0f, db / 20.0f);
}

f32 linear_to_db(f32 linear) noexcept {
    if (!std::isfinite(linear) || linear <= 1.0e-6f) {
        return -120.0f;
    }
    return 20.0f * std::log10(linear);
}

f32 attenuation_gain(f32 distance, f32 ref_distance, f32 max_distance, f32 rolloff) noexcept {
    return attenuation_gain_curve(distance, ref_distance, max_distance, rolloff,
                                  AudioAttenuationCurve::Inverse);
}

f32 attenuation_gain_curve(f32 distance, f32 ref_distance, f32 max_distance, f32 rolloff,
                           AudioAttenuationCurve curve) noexcept {
    if (!std::isfinite(distance) || distance <= 0.0f) {
        return 1.0f;
    }
    const f32 ref = std::isfinite(ref_distance) && ref_distance > 0.0f ? ref_distance : 0.0f;
    if (distance <= ref) {
        return 1.0f;
    }
    const bool bounded = std::isfinite(max_distance) && max_distance > ref;
    if (bounded && distance >= max_distance) {
        return 0.0f;
    }
    if (!std::isfinite(rolloff) || rolloff <= 0.0f) {
        return 1.0f;
    }

    const f32 safe_ref = ref <= 0.0f ? 0.001f : ref;
    switch (curve) {
    case AudioAttenuationCurve::Linear: {
        if (!bounded) {
            return 1.0f;
        }
        const f32 t = (distance - safe_ref) / (max_distance - safe_ref);
        return std::clamp(1.0f - t, 0.0f, 1.0f);
    }
    case AudioAttenuationCurve::Logarithmic: {
        if (!bounded) {
            return 1.0f;
        }
        const f32 t = std::clamp((distance - safe_ref) / (max_distance - safe_ref), 0.0f, 1.0f);
        return std::clamp(1.0f - std::log10(1.0f + 9.0f * t), 0.0f, 1.0f);
    }
    case AudioAttenuationCurve::Custom: {
 // No authored data: degrade to the linear model rather than silence.
        if (!bounded) {
            return 1.0f;
        }
        const f32 t = std::clamp((distance - safe_ref) / (max_distance - safe_ref), 0.0f, 1.0f);
        return std::clamp(1.0f - t, 0.0f, 1.0f);
    }
    case AudioAttenuationCurve::Inverse:
    default:
        return safe_ref / (safe_ref + rolloff * (distance - safe_ref));
    }
}

bool AudioAttenuationCurveData::add_point(f32 x, f32 gain) noexcept {
    if (count >= kAudioMaxAttenuationPoints || !std::isfinite(x) || !std::isfinite(gain)) {
        return false;
    }
    if (x < 0.0f || x > 1.0f) {
        return false;
    }
    const AudioAttenuationPoint point{std::clamp(x, 0.0f, 1.0f), std::clamp(gain, 0.0f, 1.0f)};
    usize index = count;
    while (index > 0 && points[index - 1].x > point.x) {
        points[index] = points[index - 1];
        --index;
    }
    points[index] = point;
    ++count;
    return true;
}

f32 AudioAttenuationCurveData::evaluate_normalized(f32 x) const noexcept {
    if (count == 0) {
        return 1.0f;
    }
    if (!std::isfinite(x)) {
        x = 0.0f;
    }
    if (x <= points[0].x) {
        return points[0].gain;
    }
    if (x >= points[count - 1].x) {
        return points[count - 1].gain;
    }
    for (u32 index = 1; index < count; ++index) {
        if (x <= points[index].x) {
            const AudioAttenuationPoint& a = points[index - 1];
            const AudioAttenuationPoint& b = points[index];
            const f32 span = b.x - a.x;
            if (span <= 1.0e-8f) {
                return b.gain;
            }
            const f32 t = (x - a.x) / span;
            return std::clamp(a.gain + (b.gain - a.gain) * t, 0.0f, 1.0f);
        }
    }
    return points[count - 1].gain;
}

f32 AudioAttenuationCurveData::evaluate(f32 distance, f32 ref_distance, f32 max_distance) const noexcept {
    if (!std::isfinite(distance) || distance <= 0.0f) {
        return evaluate_normalized(0.0f);
    }
    const f32 ref = std::isfinite(ref_distance) && ref_distance > 0.0f ? ref_distance : 0.0f;
    if (distance <= ref) {
        return evaluate_normalized(0.0f);
    }
    if (!std::isfinite(max_distance) || max_distance <= ref) {
        return evaluate_normalized(0.0f);
    }
    const f32 t = std::clamp((distance - ref) / (max_distance - ref), 0.0f, 1.0f);
    return evaluate_normalized(t);
}

f32 attenuation_gain_curve_data(f32 distance, f32 ref_distance, f32 max_distance, f32 rolloff,
                                AudioAttenuationCurve curve, const AudioAttenuationCurveData* data) noexcept {
    if (curve == AudioAttenuationCurve::Custom && data != nullptr) {
        return data->evaluate(distance, ref_distance, max_distance);
    }
    return attenuation_gain_curve(distance, ref_distance, max_distance, rolloff, curve);
}

f32 occlusion_cutoff_hz(f32 occlusion) noexcept {
    const f32 factor = clamp_finite(occlusion, 0.0f, 1.0f);
 // 20 kHz fully open, about 700 Hz when fully occluded.
    return 20000.0f * std::pow(0.035f, factor);
}

void equal_power_pan(f32 azimuth, f32& out_left, f32& out_right) noexcept {
    if (!std::isfinite(azimuth)) {
        azimuth = 0.0f;
    }
    const f32 angle = kPi * 0.25f + azimuth * 0.5f;
    out_left = std::cos(angle);
    out_right = std::sin(angle);
}

f32 source_azimuth(const Vec3& listener_forward, const Vec3& listener_right,
                   const Vec3& direction_to_source) noexcept {
    const Vec3 forward = normalize(listener_forward);
    const Vec3 right = normalize(listener_right);
    const f32 side = dot(direction_to_source, right);
    const f32 front = dot(direction_to_source, forward);
    if (std::fabs(side) < 1.0e-7f && std::fabs(front) < 1.0e-7f) {
        return 0.0f;
    }
 // Rear sources have no elevation cue in M15. Folding |front| keeps them in
 // the equal-power domain instead of producing negative gains behind the
 // listener.
    return std::atan2(side, std::fabs(front));
}

f32 doppler_rate(f32 relative_radial_velocity, f32 pitch) noexcept {
    f32 safe_pitch = std::isfinite(pitch) && pitch > 0.0f ? pitch : 1.0f;
    f32 velocity = std::isfinite(relative_radial_velocity) ? relative_radial_velocity : 0.0f;
 // Keep the denominator away from the singularity; the final rate clamp is
 // the authoritative guard.
    velocity = std::clamp(velocity, -300.0f, 300.0f);
    const f32 rate = kAudioSpeedOfSound / (kAudioSpeedOfSound + velocity);
    return std::clamp(rate, 0.5f, 2.0f) * safe_pitch;
}

f32 soft_clip(f32 sample) noexcept {
    if (!std::isfinite(sample)) {
        return 0.0f;
    }
    if (sample <= -1.0f) {
        return -2.0f / 3.0f;
    }
    if (sample >= 1.0f) {
        return 2.0f / 3.0f;
    }
 // Slope 1 at zero, bounded and monotonic over the whole input range.
    return sample - sample * sample * sample / 3.0f;
}

f32 flush_denormal(f32 sample) noexcept {
    if (!std::isfinite(sample)) {
        return 0.0f;
    }
    return std::fabs(sample) < 1.0e-20f ? 0.0f : sample;
}

AudioMixer::AudioMixer(const AudioMixerConfig& config)
    : config_(config), bus_graph_(config.sample_rate == 0 ? kAudioSampleRate : config.sample_rate,
                                  std::clamp(config.max_block_frames, 16u, 8192u)) {
    config_.sample_rate = config_.sample_rate == 0 ? kAudioSampleRate : config_.sample_rate;
    config_.max_logical_voices =
        std::clamp(config_.max_logical_voices, 1u, static_cast<u32>(kAudioMaxLogicalVoices));
    config_.max_real_voices = std::clamp(config_.max_real_voices, 1u, config_.max_logical_voices);
    config_.max_block_frames = std::clamp(config_.max_block_frames, 16u, 8192u);
    config_.master_send_ramp_seconds = clamp_finite(config_.master_send_ramp_seconds, 0.0f, 10.0f);
    for (u32 slot = 0; slot < kAudioMaxLogicalVoices; ++slot) {
        voices_[slot].slot = slot;
 // New additive state; a gate-off mixer never reads either array.
        release_slots_[slot].pending.store(0, std::memory_order_relaxed);
        release_slots_[slot].source.store(kInvalidAudioSourceId, std::memory_order_relaxed);
    }
    listener_.forward = Vec3{0.0f, 0.0f, -1.0f};
    listener_.up = Vec3{0.0f, 1.0f, 0.0f};
    stats_.publish(AudioStatsSnapshot{});
}

bool AudioMixer::submit(const AudioCommand& command) noexcept {
    if (!commands_.push(command)) {
        ++dropped_commands_;
        return false;
    }
    return true;
}

bool AudioMixer::play(u64 source, const AudioClip& clip, const AudioPlayParams& params,
                      StreamSource* stream) noexcept {
    return submit(AudioCommand::play(source, clip, params, stream));
}

bool AudioMixer::stop(u64 source) noexcept {
    return submit(AudioCommand::stop(source));
}
bool AudioMixer::pause(u64 source, bool paused) noexcept {
    return submit(AudioCommand::pause(source, paused));
}
bool AudioMixer::seek(u64 source, u32 frame) noexcept {
    return submit(AudioCommand::seek(source, frame));
}
bool AudioMixer::set_gain(u64 source, f32 gain_db) noexcept {
    return submit(AudioCommand::set_gain(source, gain_db));
}
bool AudioMixer::set_pitch(u64 source, f32 pitch) noexcept {
    return submit(AudioCommand::set_pitch(source, pitch));
}
bool AudioMixer::set_loop(u64 source, bool loop) noexcept {
    return submit(AudioCommand::set_loop(source, loop));
}
bool AudioMixer::set_transform(u64 source, const Vec3& position, const Vec3& velocity) noexcept {
    return submit(AudioCommand::set_transform(source, AudioTransform{position, velocity}));
}
bool AudioMixer::set_bus(u64 source, AudioBus bus) noexcept {
    return submit(AudioCommand::set_source_bus(source, bus));
}
bool AudioMixer::set_bus_gain(AudioBus bus, f32 linear_gain) noexcept {
    return submit(AudioCommand::set_bus_gain(bus, linear_gain));
}
bool AudioMixer::set_bus_mute(AudioBus bus, bool mute) noexcept {
    return submit(AudioCommand::set_bus_mute(bus, mute));
}
bool AudioMixer::set_bus_solo(AudioBus bus, bool solo) noexcept {
    return submit(AudioCommand::set_bus_solo(bus, solo));
}
bool AudioMixer::set_bus_send(u32 bus, u32 target_bus, f32 level) noexcept {
    return submit(AudioCommand::set_bus_send(bus, target_bus, level));
}
bool AudioMixer::set_voice_send(u64 source, f32 level) noexcept {
    return submit(AudioCommand::set_voice_send(source, level));
}
bool AudioMixer::set_occlusion(u64 source, f32 occlusion) noexcept {
    return submit(AudioCommand::set_occlusion(source, occlusion));
}
bool AudioMixer::set_low_pass(u64 source, f32 hz) noexcept {
    return submit(AudioCommand::set_low_pass(source, hz));
}
bool AudioMixer::set_attenuation(u64 source, const AudioPlayParams& params) noexcept {
    return submit(AudioCommand::set_attenuation(source, params));
}
bool AudioMixer::set_hrtf(u64 source, bool enabled) noexcept {
    return submit(AudioCommand::set_hrtf(source, enabled));
}
bool AudioMixer::set_reverb_zone_send(f32 level) noexcept {
    if (!std::isfinite(level)) {
        level = 0.0f;
    }
    zone_send_.store(std::clamp(level, 0.0f, 4.0f), std::memory_order_relaxed);
    return true;
}
bool AudioMixer::set_reverb_params(const AudioDspParams& params) noexcept {
    return submit(AudioCommand::set_reverb_params(params));
}
bool AudioMixer::set_master_send(f32 level) noexcept {
    return submit(AudioCommand::set_master_send(level));
}
bool AudioMixer::set_master_gain(f32 linear_gain) noexcept {
    return submit(AudioCommand::set_master_gain(linear_gain));
}
bool AudioMixer::set_listener(const AudioListener& listener) noexcept {
    return submit(AudioCommand::set_listener(listener));
}
bool AudioMixer::retire_clip(const AudioClip& clip) noexcept {
    return submit(AudioCommand::retire_clip(clip));
}

void AudioMixer::enable_source_pinning(bool enabled) noexcept {
    if (enabled) {
 // Publish voices that were started before the gate was turned on.
 // Default-off callers never touch the pin array.
        for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
            source_pins_[slot].source.store(voices_[slot].source, std::memory_order_release);
            source_pins_[slot].clip.store(voices_[slot].clip, std::memory_order_release);
            source_pins_[slot].stream.store(voices_[slot].stream, std::memory_order_release);
        }
    }
    source_pinning_enabled_.store(enabled, std::memory_order_release);
}

bool AudioMixer::release_source(u64 source) noexcept {
    if (!source_pinning_enabled_.load(std::memory_order_acquire)) {
        return false;
    }
    const bool guard = release_slot_guard_active();
 // Match through the atomic pin table only - no read of voice state on the
 // releasing side, so the handoff stays atomics-only.
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        if (source_pins_[slot].source.load(std::memory_order_acquire) != source) {
            continue;
        }
        if (guard) {
 // Reserve the slot BEFORE unpublishing it: a same-frame allocate
 // must never grab a slot whose release has not run yet.
            mark_release_pending(static_cast<u32>(slot), source);
        }
 // Clear the published view only. The current block already pinned its
 // own snapshot and keeps rendering; later blocks see no source.
        source_pins_[slot].source.store(kInvalidAudioSourceId, std::memory_order_release);
        source_pins_[slot].clip.store(nullptr, std::memory_order_release);
        source_pins_[slot].stream.store(nullptr, std::memory_order_release);
        if (guard) {
 // Queue the actual slot free to the render path. It is drained
 // before commands on the next process(), while the pending flag
 // keeps allocate_voice() away from this slot until that render
 // has completed.
            (void)pending_slot_releases_.push(PendingSlotRelease{static_cast<u32>(slot), source});
        }
        ++source_releases_;
        emit(AudioEvent::voice_ended(static_cast<u32>(slot), source));
        return true;
    }
    return false;
}

void AudioMixer::set_source_release_probe(SourceReleaseProbe probe, u64 source) noexcept {
    release_probe_source_.store(source, std::memory_order_release);
    release_probe_.store(probe, std::memory_order_release);
}

bool AudioMixer::release_slot_guard_active() const noexcept {
 // Pinning publishes the source slots this rule protects. Without pinning
 // there is no published slot to reserve, so the gate is a complete no-op.
    return audio_release_slot_guard_enabled() && source_pinning_enabled_.load(std::memory_order_acquire);
}

void AudioMixer::mark_release_pending(u32 slot, u64 source) noexcept {
    if (slot >= kAudioMaxLogicalVoices) {
        return;
    }
 // Publish the owner first so the render side always sees a matching pair.
    release_slots_[slot].source.store(source, std::memory_order_release);
    release_slots_[slot].pending.store(1, std::memory_order_release);
}

u32 AudioMixer::clear_published_source_pins(u64 source) noexcept {
    u32 cleared = 0;
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        if (source_pins_[slot].source.load(std::memory_order_acquire) != source) {
            continue;
        }
        source_pins_[slot].source.store(kInvalidAudioSourceId, std::memory_order_release);
        source_pins_[slot].clip.store(nullptr, std::memory_order_release);
        source_pins_[slot].stream.store(nullptr, std::memory_order_release);
        ++cleared;
    }
    return cleared;
}

void AudioMixer::drain_slot_release_queue() noexcept {
    PendingSlotRelease release;
    while (pending_slot_releases_.pop(release)) {
        if (release.slot >= config_.max_logical_voices) {
            continue;
        }
        Voice& voice = voices_[release.slot];
 // Only free the slot the release was queued for. A different source
 // here would mean the gate was toggled mid-flight; the stale release
 // must not reset that new allocation.
        if (voice.state != VoiceState::Free && voice.source == release.source) {
            free_voice(voice, false);
        }
    }
}

void AudioMixer::complete_slot_releases() noexcept {
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        if (release_slots_[slot].pending.load(std::memory_order_acquire) == 0) {
            continue;
        }
 // The queued free must have run (slot is Free again) before the render
 // may clear the reservation. A different source in the slot means the
 // gate was toggled mid-flight: the stale release can no longer apply,
 // so retire the pending flag without disturbing that new voice.
        const Voice& voice = voices_[slot];
        if (voice.state != VoiceState::Free &&
            release_slots_[slot].source.load(std::memory_order_acquire) == voice.source) {
            continue;
        }
        release_slots_[slot].pending.store(0, std::memory_order_release);
        release_slots_[slot].source.store(kInvalidAudioSourceId, std::memory_order_release);
        g_releases_completed.fetch_add(1, std::memory_order_relaxed);
    }
}

bool AudioMixer::configure_bus_effect(u32 bus, u32 slot, AudioDspNode&& node) noexcept {
    return bus_graph_.configure_effect(bus, slot, std::move(node));
}

void AudioMixer::set_device_info(u32 sample_rate, u32 period_frames) noexcept {
    const u32 rate = sample_rate == 0 ? kAudioSampleRate : sample_rate;
    if (rate != config_.sample_rate) {
        (void)bus_graph_.set_sample_rate(rate);
        for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
            voices_[slot].hrtf_state.prepare(rate);
        }
    }
    config_.sample_rate = rate;
    device_period_frames_ = period_frames == 0 ? 480u : period_frames;

 // Loudness tap must survive device re-init. Bumping the instance id makes
 // any in-flight blocks from the old rate stale (the game-thread
 // accumulator drops them), and resetting the meter discards the partial
 // block so no samples are counted twice.
    if (loudness_monitor_enabled_.load(std::memory_order_relaxed)) {
        const u64 id = ++loudness_instance_id_;
        loudness_monitor_.reset(rate, id);
    }
}

void AudioMixer::enable_loudness_monitor(const LoudnessConfig& config) noexcept {
    LoudnessConfig safe = config;
 // The master write is always interleaved stereo; never let a caller's
 // channel count make the tap read past the render buffer.
    safe.channels = kAudioChannels;
    const u64 id = ++loudness_instance_id_;
    loudness_monitor_.configure(safe, config_.sample_rate, id);
    loudness_monitor_enabled_.store(true, std::memory_order_release);
}

void AudioMixer::disable_loudness_monitor() noexcept {
    loudness_monitor_enabled_.store(false, std::memory_order_release);
    loudness_monitor_.disable();
}

usize AudioMixer::drain_loudness_blocks(LoudnessBlockEvent* events, usize capacity) noexcept {
    return loudness_monitor_.drain(events, capacity);
}

void AudioMixer::drain_commands() noexcept {
    if (release_slot_guard_active()) {
 // Run queued slot releases BEFORE applying this block's commands, so
 // an allocate in the same drain sees the slot but must skip it while
 // release_pending is set. Gate off: no queue read at all.
        drain_slot_release_queue();
    }
    AudioCommand command;
    u32 count = 0;
    while (count < kMaxCommandsPerBlock && commands_.pop(command)) {
        apply_command(command);
        ++count;
    }
}

AudioMixer::Voice* AudioMixer::find_voice(u64 source) noexcept {
    if (source == kInvalidAudioSourceId) {
        return nullptr;
    }
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        Voice& voice = voices_[slot];
        if (voice.state != VoiceState::Free && voice.source == source) {
            return &voice;
        }
    }
    return nullptr;
}

AudioMixer::Voice& AudioMixer::allocate_voice(u64 source) noexcept {
    const bool guard = release_slot_guard_active();
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        if (guard && release_slots_[slot].pending.load(std::memory_order_acquire) != 0) {
 // never hand out a slot whose release is queued.
            g_stale_reuse_skipped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (voices_[slot].state == VoiceState::Free) {
            Voice& voice = voices_[slot];
            const u32 slot_index = voice.slot;
            voice = Voice{};
            voice.slot = slot_index;
            voice.source = source;
            return voice;
        }
    }

 // Steal the quietest, lowest-priority, farthest voice. Stopping and paused
 // voices are preferred victims because the audible damage is smallest.
    usize victim = 0;
    for (usize slot = 1; slot < config_.max_logical_voices; ++slot) {
        const Voice& candidate = voices_[slot];
        const Voice& current = voices_[victim];
        const bool candidate_stopping =
            candidate.state == VoiceState::Stopping || candidate.state == VoiceState::Paused;
        const bool current_stopping =
            current.state == VoiceState::Stopping || current.state == VoiceState::Paused;
        if (candidate_stopping != current_stopping) {
            if (candidate_stopping) {
                victim = slot;
            }
            continue;
        }
        if (candidate.priority != current.priority) {
            if (candidate.priority < current.priority) {
                victim = slot;
            }
            continue;
        }
        const f32 candidate_gain = voice_amplitude(candidate);
        const f32 current_gain = voice_amplitude(current);
        if (std::fabs(candidate_gain - current_gain) > 1.0e-6f) {
            if (candidate_gain < current_gain) {
                victim = slot;
            }
            continue;
        }
        if (candidate.distance > current.distance) {
            victim = slot;
        }
    }

    Voice& voice = voices_[victim];
    if (voice.state != VoiceState::Free) {
        emit(AudioEvent::voice_ended(voice.slot, voice.source));
    }
    const u32 slot_index = voice.slot;
    voice = Voice{};
    voice.slot = slot_index;
    voice.source = source;
    return voice;
}

void AudioMixer::free_voice(Voice& voice, bool post_event) noexcept {
    if (post_event && voice.state != VoiceState::Free) {
        emit(AudioEvent::voice_ended(voice.slot, voice.source));
    }
    const u32 slot = voice.slot;
    if (source_pinning_enabled_.load(std::memory_order_relaxed)) {
        source_pins_[slot].source.store(kInvalidAudioSourceId, std::memory_order_release);
        source_pins_[slot].clip.store(nullptr, std::memory_order_release);
        source_pins_[slot].stream.store(nullptr, std::memory_order_release);
    }
    voice = Voice{};
    voice.slot = slot;
    voice.current_left = 0.0f;
    voice.current_right = 0.0f;
}

void AudioMixer::start_voice(const AudioCommand& command) noexcept {
    if (command.clip == nullptr || !command.clip->valid()) {
        return;
    }

    Voice* existing = find_voice(command.source);
    if (existing != nullptr) {
        emit(AudioEvent::voice_ended(existing->slot, existing->source));
        if (release_slot_guard_active()) {
 // Duplicate-pin hole: the replayed source still had its OLD pin
 // published. If allocate_voice picks a different free slot (e.g.
 // a lower one), publishing the new pin would leave two pins for
 // one source; a later release_source() would clear only the first
 // and a second one would post a duplicate voice_ended/double
 // source_releases_. Clear all old pins BEFORE publishing the new
 // one, then reserve the old slot and free it here (this restart
 // already runs on the render side, so no queue hop is needed).
            const u32 old_slot = existing->slot;
            const u32 cleared = clear_published_source_pins(command.source);
            if (cleared > 0) {
                g_duplicate_pins_prevented.fetch_add(cleared, std::memory_order_relaxed);
            }
            mark_release_pending(old_slot, existing->source);
            free_voice(*existing, false);
        } else {
            existing->state = VoiceState::Free;
            existing->real = false;
        }
    }

    Voice& voice = allocate_voice(command.source);
    voice.clip = command.clip;
    voice.stream = command.stream;
    if (source_pinning_enabled_.load(std::memory_order_relaxed)) {
 // Publish the source for the next guarded render snapshot.
        source_pins_[voice.slot].source.store(command.source, std::memory_order_release);
        source_pins_[voice.slot].clip.store(voice.clip, std::memory_order_release);
        source_pins_[voice.slot].stream.store(voice.stream, std::memory_order_release);
    }
    voice.state = VoiceState::Playing;
    voice.bus = static_cast<u8>(static_cast<u8>(command.params.bus) < kAudioBusCount ? command.params.bus
                                                                                     : AudioBus::SFX);
    voice.gain_db = clamp_finite(command.params.gain_db, -96.0f, 24.0f);
    voice.pitch = clamp_finite(command.params.pitch, 0.25f, 4.0f);
    if (voice.pitch <= 0.0f) {
        voice.pitch = 1.0f;
    }
    voice.ref_distance = command.params.ref_distance;
    voice.max_distance = command.params.max_distance;
    voice.rolloff = command.params.rolloff;
    voice.loop = command.params.loop;
    voice.spatial = command.params.spatial;
    voice.priority = command.params.priority;
    voice.send_level = clamp_finite(command.params.send_level, 0.0f, 4.0f);
    voice.occlusion = clamp_finite(command.params.occlusion, 0.0f, 1.0f);
    voice.low_pass_hz = std::isfinite(command.params.low_pass_hz)
                            ? std::clamp(command.params.low_pass_hz, 20.0f, 20000.0f)
                            : 20000.0f;
    voice.hrtf = command.params.hrtf;
    voice.hrtf_active = false;
    voice.hrtf_state.prepare(config_.sample_rate);
    voice.curve = command.params.curve;
    voice.attenuation_curve = command.params.attenuation_curve;
    voice.cursor = static_cast<f64>(std::max(0.0f, command.params.start_offset)) *
                   static_cast<f64>(command.clip->sample_rate());
    const f64 frame_limit = static_cast<f64>(command.clip->frames());
    if (frame_limit > 0.0 && voice.cursor >= frame_limit) {
        voice.cursor = voice.loop ? static_cast<f64>(command.clip->loop_begin_frame()) : 0.0;
    }
    if (voice.stream != nullptr && voice.cursor > 0.0) {
        voice.stream->request_seek(static_cast<u64>(voice.cursor));
    }
    voice.current_left = 0.0f;
    voice.current_right = 0.0f;
    voice.fade_remaining = static_cast<f32>(kAudioFadeFrames);

    u32 real_count = 0;
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        if (voices_[slot].real) {
            ++real_count;
        }
    }
    if (real_count < config_.max_real_voices) {
        voice.real = true;
    } else {
 // No free real slot: virtualize the least valuable audible voice. The
 // source stays alive as a logical voice and can be promoted when a
 // slot frees. Logical slots are only removed when the 128-slot pool is
 // itself exhausted.
        Voice* victim = nullptr;
        for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
            Voice& candidate = voices_[slot];
            if (!candidate.real || candidate.state != VoiceState::Playing) {
                continue;
            }
            if (victim == nullptr || candidate.priority < victim->priority ||
                (candidate.priority == victim->priority &&
                 voice_amplitude(candidate) < voice_amplitude(*victim))) {
                victim = &candidate;
            }
        }
        if (victim != nullptr) {
            victim->real = false;
            victim->current_left = 0.0f;
            victim->current_right = 0.0f;
            victim->last_left = 0.0f;
            victim->last_right = 0.0f;
        }
    }

    emit(AudioEvent::voice_started(voice.slot, voice.source));
}

void AudioMixer::apply_command(const AudioCommand& command) noexcept {
    switch (command.type) {
    case AudioCommandType::Play:
        start_voice(command);
        break;
    case AudioCommandType::Stop: {
        if (Voice* voice = find_voice(command.source)) {
            voice->state = VoiceState::Stopping;
            voice->fade_remaining = static_cast<f32>(kAudioFadeFrames);
        }
        break;
    }
    case AudioCommandType::Pause:
        if (Voice* voice = find_voice(command.source)) {
            voice->state = VoiceState::Pausing;
            voice->fade_remaining = static_cast<f32>(kAudioFadeFrames);
        }
        break;
    case AudioCommandType::Resume:
        if (Voice* voice = find_voice(command.source)) {
            voice->state = VoiceState::Playing;
            voice->fade_remaining = static_cast<f32>(kAudioFadeFrames);
            if (voice->stream != nullptr) {
                voice->stream->request_seek(static_cast<u64>(voice->cursor));
            }
        }
        break;
    case AudioCommandType::Seek:
        if (Voice* voice = find_voice(command.source)) {
            f64 target = static_cast<f64>(command.frame);
            if (voice->clip != nullptr && voice->clip->frames() > 0) {
                target = std::min(target, static_cast<f64>(voice->clip->frames() - 1u));
            }
            voice->cursor = std::max(0.0, target);
            if (voice->stream != nullptr) {
                voice->stream->request_seek(static_cast<u64>(voice->cursor));
            }
        }
        break;
    case AudioCommandType::SetGain:
        if (Voice* voice = find_voice(command.source)) {
            voice->gain_db = clamp_finite(command.value, -96.0f, 24.0f);
        }
        break;
    case AudioCommandType::SetPitch:
        if (Voice* voice = find_voice(command.source)) {
            const f32 pitch = clamp_finite(command.value, 0.25f, 4.0f);
            voice->pitch = pitch <= 0.0f ? 1.0f : pitch;
        }
        break;
    case AudioCommandType::SetLoop:
        if (Voice* voice = find_voice(command.source)) {
            voice->loop = command.flag;
        }
        break;
    case AudioCommandType::SetBusGain:
        if (command.bus < kAudioBusCount) {
            (void)bus_graph_.set_bus_gain(audio_bus_graph_index(static_cast<AudioBus>(command.bus)),
                                          clamp_finite(command.value, 0.0f, 4.0f));
        }
        break;
    case AudioCommandType::SetBusMute:
        if (command.bus < kAudioBusCount) {
            (void)bus_graph_.set_bus_mute(audio_bus_graph_index(static_cast<AudioBus>(command.bus)),
                                          command.flag);
        }
        break;
    case AudioCommandType::SetBusSolo:
        if (command.bus < kAudioBusCount) {
            (void)bus_graph_.set_bus_solo(audio_bus_graph_index(static_cast<AudioBus>(command.bus)),
                                          command.flag);
        }
        break;
    case AudioCommandType::SetBusSend:
        (void)bus_graph_.set_bus_send(command.bus, command.frame, command.value);
        break;
    case AudioCommandType::SetVoiceSend:
        if (Voice* voice = find_voice(command.source)) {
            voice->send_level = clamp_finite(command.value, 0.0f, 4.0f);
        }
        break;
    case AudioCommandType::SetOcclusion:
        if (Voice* voice = find_voice(command.source)) {
            voice->occlusion = clamp_finite(command.value, 0.0f, 1.0f);
        }
        break;
    case AudioCommandType::SetLowPass:
        if (Voice* voice = find_voice(command.source)) {
            voice->low_pass_hz =
                std::isfinite(command.value) ? std::clamp(command.value, 20.0f, 20000.0f) : 20000.0f;
        }
        break;
    case AudioCommandType::SetAttenuation:
        if (Voice* voice = find_voice(command.source)) {
            voice->ref_distance = command.params.ref_distance;
            voice->max_distance = command.params.max_distance;
            voice->rolloff = command.params.rolloff;
            voice->curve = command.params.curve;
            voice->attenuation_curve = command.params.attenuation_curve;
        }
        break;
    case AudioCommandType::SetHrtf:
        if (Voice* voice = find_voice(command.source)) {
            voice->hrtf = command.flag;
            if (!voice->hrtf) {
                voice->hrtf_active = false;
                voice->hrtf_state.reset();
            }
        }
        break;
    case AudioCommandType::SetReverbParams:
        (void)bus_graph_.set_effect_params(kAudioBusGraphReverbReturn, 0, command.dsp_params);
        break;
    case AudioCommandType::SetBus:
        if (Voice* voice = find_voice(command.source)) {
            voice->bus = command.bus < kAudioBusCount ? command.bus : static_cast<u8>(AudioBus::SFX);
        }
        break;
    case AudioCommandType::SetSpatial:
        if (Voice* voice = find_voice(command.source)) {
            voice->spatial = command.flag;
        }
        break;
    case AudioCommandType::SetMasterGain: {
        const f32 gain = clamp_finite(command.value, 0.0f, 4.0f);
        master_gain_.store(gain, std::memory_order_relaxed);
        (void)bus_graph_.set_bus_gain(kAudioBusGraphMaster, gain);
        break;
    }
    case AudioCommandType::SetMasterSend: {
        const f32 level = clamp_finite(command.value, 0.0f, 4.0f);
        master_send_.store(level, std::memory_order_relaxed);
 // With a ramp enabled the smoothed value is published per block in
 // render_block; applying the raw target here would defeat it.
        if (config_.master_send_ramp_seconds <= 0.0f) {
            bus_graph_.set_send_scale(level);
        }
        break;
    }
    case AudioCommandType::SetListener:
        listener_ = command.listener;
        if (!std::isfinite(listener_.gain_db)) {
            listener_.gain_db = 0.0f;
        }
        break;
    case AudioCommandType::SetSourceTransform:
        if (Voice* voice = find_voice(command.source)) {
            voice->transform = command.transform;
        }
        break;
    case AudioCommandType::RetireClip:
        if (command.clip != nullptr) {
            for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
                Voice& voice = voices_[slot];
                if (voice.state != VoiceState::Free && voice.clip == command.clip) {
                    voice.state = VoiceState::Stopping;
                    voice.fade_remaining = static_cast<f32>(kAudioFadeFrames);
                }
            }
            retire_pending_ = command.clip;
        }
        break;
    }
}

void AudioMixer::update_targets() noexcept {
    const Vec3 forward = normalize(listener_.forward);
    Vec3 right = normalize(cross(forward, listener_.up));
    if (length_squared(right) < 1.0e-8f) {
        right = Vec3{1.0f, 0.0f, 0.0f};
    }
    const f32 listener_gain = db_to_linear(listener_.gain_db);
    const f32 device_rate = static_cast<f32>(config_.sample_rate);

    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        Voice& voice = voices_[slot];
        if (voice.state == VoiceState::Free) {
            continue;
        }
        if (voice.clip == nullptr) {
            voice.state = VoiceState::Stopping;
            if (voice.target_left != 0.0f || voice.target_right != 0.0f) {
                voice.target_left = 0.0f;
                voice.target_right = 0.0f;
                voice.fade_remaining = static_cast<f32>(kAudioFadeFrames);
                voice.step_left = -voice.current_left / static_cast<f32>(kAudioFadeFrames);
                voice.step_right = -voice.current_right / static_cast<f32>(kAudioFadeFrames);
            }
            continue;
        }

 // Bus gain, mute/solo, sends, effects, and the master fader live in the
 // bus graph. Voice targets only carry source gain, distance, and pan.
        const f32 base_gain = db_to_linear(voice.gain_db) * listener_gain;
        const bool spatial_mono = voice.spatial && voice.clip->channels() == 1;
        f32 attenuation = 1.0f;
        f32 pan_left = 0.70710678f;
        f32 pan_right = 0.70710678f;
        f32 rear = 0.0f;
        f32 ratio = device_rate > 0.0f ? static_cast<f32>(voice.clip->sample_rate()) / device_rate : 1.0f;

        if (spatial_mono) {
            const Vec3 delta = voice.transform.position - listener_.position;
            voice.distance = length(delta);
            Vec3 direction = voice.distance > 1.0e-5f ? delta / voice.distance : forward;
            direction = normalize(direction);
            if (length_squared(direction) < 1.0e-8f) {
                direction = forward;
            }

            attenuation = attenuation_gain_curve_data(voice.distance, voice.ref_distance, voice.max_distance,
                                                      voice.rolloff, voice.curve, voice.attenuation_curve);
 // The custom model holds its authored value at and past max_distance,
 // matching the reference; only the closed-form models are forced silent.
            if (voice.curve != AudioAttenuationCurve::Custom && voice.distance >= voice.max_distance &&
                voice.max_distance > voice.ref_distance) {
                attenuation = 0.0f;
            }
            if (voice.hrtf) {
                const f32 side = dot(direction, right);
                const f32 front = dot(direction, forward);
                voice.hrtf_azimuth = std::atan2(side, front);
                voice.hrtf_elevation = std::asin(std::clamp(direction.y, -1.0f, 1.0f));
                voice.hrtf_active = true;
 // HRTF applies its own interaural level difference.
                pan_left = 1.0f;
                pan_right = 1.0f;
            } else {
                voice.hrtf_active = false;
                equal_power_pan(source_azimuth(forward, right, direction), pan_left, pan_right);
            }
            const f32 radial = dot(voice.transform.velocity - listener_.velocity, direction);
            ratio *= doppler_rate(radial, voice.pitch);
            rear = std::clamp(-dot(direction, forward), 0.0f, 1.0f);
            f32 cutoff = std::clamp(voice.low_pass_hz, 20.0f, 20000.0f);
            if (config_.rear_lpf) {
                cutoff = std::min(cutoff, 20000.0f - 17000.0f * rear);
            }
            if (voice.occlusion > 0.0f) {
                cutoff = std::min(cutoff, occlusion_cutoff_hz(voice.occlusion));
            }
            voice.band1_coeff = 0.0f;
            voice.band2_coeff = 0.0f;
            voice.band_low_gain = 1.0f;
            voice.band_mid_gain = 1.0f;
            voice.band_high_gain = 1.0f;
            if (config_.occlusion_per_band && voice.occlusion > 0.0f) {
                const f32 depth = std::clamp(voice.occlusion, 0.0f, 1.0f);
                voice.band1_coeff =
                    std::clamp(1.0f - std::exp(-2.0f * kPi * 500.0f / device_rate), 0.0f, 1.0f);
                voice.band2_coeff =
                    std::clamp(1.0f - std::exp(-2.0f * kPi * 4000.0f / device_rate), 0.0f, 1.0f);
                voice.band_mid_gain = 1.0f - 0.35f * depth;
                voice.band_high_gain = 1.0f - 0.75f * depth;
            }
            if (cutoff < 19999.0f) {
                voice.lpf_coeff = 1.0f - std::exp(-2.0f * kPi * cutoff / device_rate);
                voice.lpf_coeff = std::clamp(voice.lpf_coeff, 0.0f, 1.0f);
            } else {
                voice.lpf_coeff = 1.0f;
            }
        } else {
            voice.distance = 0.0f;
            const f32 cutoff = std::clamp(voice.low_pass_hz, 20.0f, 20000.0f);
            if (cutoff < 19999.0f) {
                voice.lpf_coeff = 1.0f - std::exp(-2.0f * kPi * cutoff / device_rate);
                voice.lpf_coeff = std::clamp(voice.lpf_coeff, 0.0f, 1.0f);
            } else {
                voice.lpf_coeff = 1.0f;
            }
            voice.hrtf_active = false;
            ratio *= voice.pitch;
        }

        voice.step = static_cast<f64>(ratio);
        f32 target_left = base_gain * attenuation * pan_left;
        f32 target_right = base_gain * attenuation * pan_right;
        if (!spatial_mono) {
 // 2D mono keeps the same -3 dB per-channel level as a centered
 // 3D source. Stereo assets already carry their channel balance.
            const f32 scale = voice.clip->channels() == 1 ? 0.70710678f : 1.0f;
            target_left = base_gain * scale;
            target_right = base_gain * scale;
        }

        if (voice.state != VoiceState::Playing) {
            target_left = 0.0f;
            target_right = 0.0f;
        } else if (!voice.loop && voice.clip->frames() > 0) {
            const f64 remaining = static_cast<f64>(voice.clip->frames()) - voice.cursor;
            if (remaining <= static_cast<f64>(kAudioFadeFrames)) {
 // At or inside the tail: pull the target to zero so the fade
 // lands on silence instead of clipping the last frame.
                target_left = 0.0f;
                target_right = 0.0f;
            }
        } else if (!voice.loop && voice.stream != nullptr && voice.stream->finished()) {
 // A stream at EOF - including the length-less streams whose probed
 // length is zero, which the frame check above can never catch - is
 // done: pull the gain to zero so the EOF free in render_block can
 // fire instead of holding the last sample forever.
            target_left = 0.0f;
            target_right = 0.0f;
        }

        const f32 new_left = std::max(0.0f, clamp_finite(target_left, 0.0f, 8.0f));
        const f32 new_right = std::max(0.0f, clamp_finite(target_right, 0.0f, 8.0f));
 // Retarget only on an actual change: resetting the fade window on every
 // process() call meant a fade never completed on a device period
 // smaller than the window, and the step kept recomputing from scratch.
        if (new_left != voice.target_left || new_right != voice.target_right) {
            voice.target_left = new_left;
            voice.target_right = new_right;
            voice.fade_remaining = static_cast<f32>(kAudioFadeFrames);
            voice.step_left = (voice.target_left - voice.current_left) / static_cast<f32>(kAudioFadeFrames);
            voice.step_right =
                (voice.target_right - voice.current_right) / static_cast<f32>(kAudioFadeFrames);
        } else if (voice.fade_remaining <= 0.0f) {
            voice.current_left = voice.target_left;
            voice.current_right = voice.target_right;
        }
    }

 // Release real slots held by silent, paused, or finished voices. This runs
 // before promotion so a single pass can fill every free slot.
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        Voice& voice = voices_[slot];
        if (!voice.real) {
            continue;
        }
        if (voice.state == VoiceState::Paused) {
            voice.real = false;
            voice.current_left = 0.0f;
            voice.current_right = 0.0f;
            continue;
        }
        if (voice.state == VoiceState::Playing && voice.target_left <= 0.0f && voice.target_right <= 0.0f &&
            voice_amplitude(voice) <= kSilence) {
            voice.real = false;
            voice.current_left = 0.0f;
            voice.current_right = 0.0f;
        }
    }

    rebalance_real_voices();
}

void AudioMixer::rebalance_real_voices() noexcept {
    u32 real_count = 0;
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        if (voices_[slot].real) {
            ++real_count;
        }
    }
    if (real_count >= config_.max_real_voices) {
        return;
    }

    std::array<u32, kAudioMaxLogicalVoices> candidates{};
    usize candidate_count = 0;
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        const Voice& voice = voices_[slot];
        if (voice.real || voice.state != VoiceState::Playing) {
            continue;
        }
        if (voice.target_left <= 0.0f && voice.target_right <= 0.0f) {
            continue;
        }
        candidates[candidate_count++] = static_cast<u32>(slot);
    }

 // Insertion sort: bounded, deterministic, and allocation-free.
    for (usize i = 1; i < candidate_count; ++i) {
        const u32 value = candidates[i];
        usize j = i;
        while (j > 0) {
            const Voice& a = voices_[candidates[j - 1]];
            const Voice& b = voices_[value];
            const f32 a_gain = std::max(a.target_left, a.target_right);
            const f32 b_gain = std::max(b.target_left, b.target_right);
            bool b_first = false;
            if (b.priority != a.priority) {
                b_first = b.priority > a.priority;
            } else if (std::fabs(b_gain - a_gain) > 1.0e-7f) {
                b_first = b_gain > a_gain;
            } else if (std::fabs(b.distance - a.distance) > 1.0e-6f) {
                b_first = b.distance < a.distance;
            } else {
                b_first = b.slot < a.slot;
            }
            if (!b_first) {
                break;
            }
            candidates[j] = candidates[j - 1];
            --j;
        }
        candidates[j] = value;
    }

    for (usize index = 0; index < candidate_count && real_count < config_.max_real_voices; ++index) {
        Voice& voice = voices_[candidates[index]];
        voice.real = true;
        voice.current_left = 0.0f;
        voice.current_right = 0.0f;
        voice.fade_remaining = static_cast<f32>(kAudioFadeFrames);
        ++real_count;
    }
}

void AudioMixer::render_block(f32* interleaved, u32 frames, const PinnedSource* pins) noexcept {
    bus_graph_.begin_block(frames);
    const f32 zone_send = zone_send_.load(std::memory_order_relaxed);
    const f32 target_master_send = master_send_.load(std::memory_order_relaxed);
    const f32 ramp_seconds = config_.master_send_ramp_seconds;
    const f32 ramp_coefficient =
        ramp_seconds > 0.0f ? 1.0f - std::exp(-1.0f / (ramp_seconds * static_cast<f32>(config_.sample_rate)))
                            : 1.0f;
 // Every voice steps the same sequence, so each keeps a private copy of the
 // running value and the shared mirror advances once per frame below. With
 // no ramp the target applies to this very block, exactly like v1.
    f32 smoothed_send = ramp_seconds > 0.0f ? master_send_smoothed_ : target_master_send;

    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        Voice& voice = voices_[slot];
        if (!voice.real || voice.state == VoiceState::Free || voice.state == VoiceState::Paused) {
            continue;
        }
 // Pin: the guard off path reads the audio-thread-owned voice fields
 // exactly as before; the guarded path uses a stack snapshot taken by
 // process() after command drain, so a concurrent release cannot null
 // the pointer mid-block.
        const PinnedSource* pinned = pins != nullptr ? &pins[slot] : nullptr;
        const AudioClip* clip = pinned != nullptr ? pinned->clip : voice.clip;
        if (clip == nullptr) {
            continue;
        }
        StreamSource* stream = pinned != nullptr ? pinned->stream : voice.stream;
        if (voice.hrtf_active) {
            voice.hrtf_state.set_direction(voice.hrtf_azimuth, voice.hrtf_elevation);
        }

        const u64 total_frames = clip->frames();
        const u64 loop_begin = clip->loop_begin_frame();
        const u64 loop_end = clip->loop_end_frame() == 0 ? total_frames : clip->loop_end_frame();
        const u64 active_end = voice.loop ? loop_end : total_frames;
        const u32 graph_bus =
            audio_bus_graph_index(static_cast<AudioBus>(voice.bus < kAudioBusCount ? voice.bus : 0));
        f32* bus = bus_graph_.input(graph_bus);
        if (bus == nullptr) {
            continue;
        }
        const u32 send_bus = bus_graph_.bus_send_target(graph_bus);
        f32* send = send_bus < kAudioBusGraphCount ? bus_graph_.input(send_bus) : nullptr;
        const f32 send_scale = std::max(voice.send_level, zone_send);
        f32 voice_smoothed_send = smoothed_send;
        bool underrun = false;
        bool ended = false;

        for (u32 frame = 0; frame < frames; ++frame) {
            if (ramp_seconds > 0.0f) {
                voice_smoothed_send += (target_master_send - voice_smoothed_send) * ramp_coefficient;
            }
            const f32 send_level = send_scale * voice_smoothed_send;
            f32 sample_left = 0.0f;
            f32 sample_right = 0.0f;
            bool stream_seek_pending = false;

            if (stream != nullptr) {
                if (!stream->seek_complete()) {
 // The producer applies the seek chunk-granularly and owns
 // the decoder. Freeze the cursor until it has published the
 // new write index, otherwise read_frame_ would run ahead of
 // the ring the producer is refilling.
                    stream_seek_pending = true;
                    sample_left = voice.last_left;
                    sample_right = voice.last_right;
                } else {
                    const f64 position = std::max(0.0, voice.cursor);
                    const u64 first = static_cast<u64>(position);
                    const f32 fraction = static_cast<f32>(position - static_cast<f64>(first));
                    f32 l0 = 0.0f;
                    f32 r0 = 0.0f;
                    f32 l1 = 0.0f;
                    f32 r1 = 0.0f;
                    const bool ok0 = stream->peek(first, l0, r0);
                    const bool ok1 = stream->peek(first + 1, l1, r1);
                    if (ok0) {
                        if (!ok1) {
                            l1 = l0;
                            r1 = r0;
                        }
                        sample_left = l0 + (l1 - l0) * fraction;
                        sample_right = r0 + (r1 - r0) * fraction;
                    } else if (stream->finished()) {
                        ended = true;
                        sample_left = voice.last_left;
                        sample_right = voice.last_right;
                    } else {
                        underrun = true;
                        sample_left = 0.0f;
                        sample_right = 0.0f;
                    }
                }
                if (!voice.loop && total_frames > 0 && voice.cursor >= static_cast<f64>(total_frames)) {
                    ended = true;
                }
            } else {
                if (voice.cursor >= static_cast<f64>(active_end)) {
                    if (voice.loop && loop_end > loop_begin + 1u) {
                        const f64 span = static_cast<f64>(loop_end - loop_begin);
                        voice.cursor = static_cast<f64>(loop_begin) +
                                       std::fmod(voice.cursor - static_cast<f64>(loop_end), span);
                    } else {
                        ended = true;
                    }
                }
                if (!ended) {
                    const u64 first = static_cast<u64>(voice.cursor);
                    const f32 fraction = static_cast<f32>(voice.cursor - static_cast<f64>(first));
                    u64 second = first + 1u;
                    if (second >= total_frames) {
                        second = voice.loop ? loop_begin : first;
                    } else if (voice.loop && second >= loop_end) {
                        second = loop_begin;
                    }
                    f32 l0 = 0.0f;
                    f32 r0 = 0.0f;
                    f32 l1 = 0.0f;
                    f32 r1 = 0.0f;
                    if (clip->read_frame(first, l0, r0)) {
                        (void)clip->read_frame(second, l1, r1);
                        sample_left = l0 + (l1 - l0) * fraction;
                        sample_right = r0 + (r1 - r0) * fraction;
                    } else {
                        ended = true;
                    }
                }
                if (ended) {
                    sample_left = voice.last_left;
                    sample_right = voice.last_right;
                }
            }

            if (voice.lpf_coeff < 0.99999f) {
                voice.lpf_left += voice.lpf_coeff * (sample_left - voice.lpf_left);
                voice.lpf_right += voice.lpf_coeff * (sample_right - voice.lpf_right);
                sample_left = voice.lpf_left;
                sample_right = voice.lpf_right;
            }
            if (voice.band1_coeff > 0.0f) {
                voice.band1_left += voice.band1_coeff * (sample_left - voice.band1_left);
                voice.band1_right += voice.band1_coeff * (sample_right - voice.band1_right);
                voice.band2_left += voice.band2_coeff * (sample_left - voice.band2_left);
                voice.band2_right += voice.band2_coeff * (sample_right - voice.band2_right);
                const f32 low_left = voice.band1_left;
                const f32 low_right = voice.band1_right;
                const f32 mid_left = voice.band2_left - low_left;
                const f32 mid_right = voice.band2_right - low_right;
                const f32 high_left = sample_left - voice.band2_left;
                const f32 high_right = sample_right - voice.band2_right;
                sample_left = low_left * voice.band_low_gain + mid_left * voice.band_mid_gain +
                              high_left * voice.band_high_gain;
                sample_right = low_right * voice.band_low_gain + mid_right * voice.band_mid_gain +
                               high_right * voice.band_high_gain;
            }
            if (voice.hrtf_active) {
                f32 hrtf_left = 0.0f;
                f32 hrtf_right = 0.0f;
                voice.hrtf_state.process_sample(sample_left, hrtf_left, hrtf_right);
                sample_left = hrtf_left;
                sample_right = hrtf_right;
            }
            if (!ended) {
                voice.last_left = sample_left;
                voice.last_right = sample_right;
            }

            const usize out = static_cast<usize>(frame) * kAudioChannels;
            const f32 out_left = sample_left * voice.current_left;
            const f32 out_right = sample_right * voice.current_right;
            bus[out] += out_left;
            bus[out + 1] += out_right;
            if (send != nullptr && send_level > 0.0f) {
                send[out] += out_left * send_level;
                send[out + 1] += out_right * send_level;
            }

            voice.current_left += voice.step_left;
            voice.current_right += voice.step_right;
            if (voice.fade_remaining > 1.0f) {
                voice.fade_remaining -= 1.0f;
            } else {
                voice.fade_remaining = 0.0f;
                voice.current_left = voice.target_left;
                voice.current_right = voice.target_right;
            }
            if (!stream_seek_pending) {
                voice.cursor += voice.step;
            }
            if (ended && voice.current_left <= kSilence && voice.current_right <= kSilence) {
                break;
            }
        }

        if (stream != nullptr) {
            stream->set_read_frame(static_cast<u64>(std::max(0.0, voice.cursor)));
        }
        if (underrun && !voice.underrun_reported) {
            voice.underrun_reported = true;
            ++underrun_total_;
            emit(AudioEvent::underrun(voice.slot, voice.source));
        } else if (!underrun) {
            voice.underrun_reported = false;
        }

        const f32 amplitude = voice_amplitude(voice);
        if (voice.state == VoiceState::Pausing && amplitude <= kSilence) {
            voice.state = VoiceState::Paused;
            voice.real = false;
        } else if (voice.state == VoiceState::Stopping && amplitude <= kSilence) {
            free_voice(voice, true);
        } else if (voice.state == VoiceState::Playing && ended && amplitude <= kSilence) {
            free_voice(voice, true);
        }
    }

    if (ramp_seconds > 0.0f) {
        for (u32 frame = 0; frame < frames; ++frame) {
            smoothed_send += (target_master_send - smoothed_send) * ramp_coefficient;
        }
    } else {
        smoothed_send = target_master_send;
    }
    master_send_smoothed_ = smoothed_send;
    if (ramp_seconds > 0.0f) {
        bus_graph_.set_send_scale(smoothed_send);
    }

    const auto dsp_start = std::chrono::steady_clock::now();
    bus_graph_.process(frames);
    dsp_ms_accum_ +=
        std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - dsp_start).count();
    effect_nodes_ = bus_graph_.effect_nodes_active();

 // Per-bus peaks are measured after the bus fader and effects, before the
 // signal enters its parent. The master bus is reported separately by the
 // soft-clipped output.
    for (u32 bus = 0; bus < kAudioBusCount; ++bus) {
        const f32 peak = bus_graph_.last_peak(audio_bus_graph_index(static_cast<AudioBus>(bus)));
        block_peak_[bus] = std::max(block_peak_[bus], peak);
    }

    const f32* master = bus_graph_.output();
    const usize sample_count = static_cast<usize>(frames) * kAudioChannels;
    for (usize index = 0; index < sample_count; ++index) {
        interleaved[index] = flush_denormal(soft_clip(master[index]));
    }

 // Opt-in CPU-only tap on the final master write. `master` is the raw
 // pre-clip signal (for clipped / non-finite flags); `interleaved` is the
 // final output that reaches the device (for loudness and true peak).
 // With the killswitch off this is a single acquire atomic load.
    if (loudness_monitor_enabled_.load(std::memory_order_acquire)) {
        loudness_monitor_.tap(master, interleaved, frames);
    }
}

void AudioMixer::publish_stats(f32 callback_ms, f32 dsp_ms) noexcept {
    callback_ms_history_[callback_ms_index_] = callback_ms;
    callback_ms_index_ = (callback_ms_index_ + 1u) % callback_ms_history_.size();
    if (callback_ms_count_ < callback_ms_history_.size()) {
        ++callback_ms_count_;
    }

    std::array<f32, 128> sorted = callback_ms_history_;
    if (callback_ms_count_ > 0) {
        std::sort(sorted.begin(), sorted.begin() + static_cast<isize>(callback_ms_count_));
    }
    const f32 p50 =
        callback_ms_count_ == 0 ? 0.0f : sorted[std::min(callback_ms_count_ - 1u, callback_ms_count_ / 2u)];
    const f32 p99 = callback_ms_count_ == 0
                        ? 0.0f
                        : sorted[std::min(callback_ms_count_ - 1u, callback_ms_count_ * 99u / 100u)];

    AudioStatsSnapshot snapshot;
    snapshot.underruns = underrun_total_;
    snapshot.frames_rendered = frame_clock_;
    snapshot.callback_ms_last = callback_ms;
    snapshot.callback_ms_p50 = p50;
    snapshot.callback_ms_p99 = p99;
    callback_ms_peak_ = std::max(callback_ms_peak_, callback_ms);
    snapshot.callback_ms_peak = callback_ms_peak_;
    snapshot.dsp_ms_last = dsp_ms;
    dsp_ms_peak_ = std::max(dsp_ms_peak_, dsp_ms);
    snapshot.dsp_ms_peak = dsp_ms_peak_;
    snapshot.effect_nodes = effect_nodes_;
    snapshot.resident_bytes = resident_bytes_.load(std::memory_order_relaxed);
    snapshot.stream_bytes = stream_bytes_.load(std::memory_order_relaxed);
    snapshot.device_sample_rate = config_.sample_rate;
    snapshot.period_frames = device_period_frames_;

    u32 logical = 0;
    u32 real = 0;
    u32 active = 0;
    u32 hrtf = 0;
    for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
        const Voice& voice = voices_[slot];
        if (voice.state == VoiceState::Free) {
            continue;
        }
        ++logical;
        if (voice.real) {
            ++real;
            if (voice.state == VoiceState::Playing) {
                ++active;
            }
            if (voice.hrtf_active) {
                ++hrtf;
            }
        }
    }
    snapshot.logical_voices = logical;
    snapshot.real_voices = real;
    snapshot.virtual_voices = logical >= real ? logical - real : 0;
    snapshot.active_voices = active;
    snapshot.hrtf_voices = hrtf;
    for (u32 bus = 0; bus < kAudioBusCount; ++bus) {
        const u32 graph_bus = audio_bus_graph_index(static_cast<AudioBus>(bus));
        snapshot.bus_peak_db[bus] = linear_to_db(block_peak_[bus]);
        snapshot.bus_gain[bus] = bus_graph_.effective_gain(graph_bus);
    }
    snapshot.device_lost = stats_.device_lost();
    stats_.publish(snapshot);
    emit(AudioEvent::stats_event(snapshot));
}

bool AudioMixer::process(f32* interleaved, u32 frames) {
    if (interleaved == nullptr && frames > 0) {
        return false;
    }
    const auto start = std::chrono::steady_clock::now();
    drain_commands();
    ++processed_blocks_;

 // Pin after command drain (so voices started by this block are visible)
 // and before any rendering. Stack-local, no allocation and no lock.
    std::array<PinnedSource, kAudioMaxLogicalVoices> local_pins{};
    const bool pinning = source_pinning_enabled_.load(std::memory_order_acquire);
    if (pinning) {
        for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
            local_pins[slot].clip = source_pins_[slot].clip.load(std::memory_order_acquire);
            local_pins[slot].stream = source_pins_[slot].stream.load(std::memory_order_acquire);
        }
 // Deterministic test-only interleaving: release happens after the
 // snapshot, while the render below still uses the pinned pointers.
        const SourceReleaseProbe probe = release_probe_.load(std::memory_order_acquire);
        if (probe != nullptr) {
            probe(*this, release_probe_source_.load(std::memory_order_acquire));
        }
    }

    update_targets();
    block_peak_.fill(0.0f);
    dsp_ms_accum_ = 0.0f;

    u32 offset = 0;
    while (offset < frames) {
        const u32 block = std::min(frames - offset, config_.max_block_frames);
        render_block(interleaved + static_cast<usize>(offset) * kAudioChannels, block,
                     pinning ? local_pins.data() : nullptr);
        offset += block;
        frame_clock_ += block;
    }

    if (release_slot_guard_active()) {
 // render_block() has finished; the queued free ran in drain_commands().
 // Only now may a pending slot be cleared and counted as complete.
        complete_slot_releases();
    }

    if (retire_pending_ != nullptr) {
        bool referenced = false;
        for (usize slot = 0; slot < config_.max_logical_voices; ++slot) {
            if (voices_[slot].state != VoiceState::Free && voices_[slot].clip == retire_pending_) {
                referenced = true;
                break;
            }
        }
        if (!referenced) {
            emit(AudioEvent::clip_retired(*retire_pending_));
            retire_pending_ = nullptr;
        }
    }

    const f32 elapsed_ms =
        std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - start).count();
    publish_stats(elapsed_ms, dsp_ms_accum_);
    return true;
}

void AudioMixer::emit(AudioEvent event) noexcept {
    (void)events_.push(event);
}

bool AudioMixer::poll_event(AudioEvent& event) noexcept {
    return events_.pop(event);
}

usize AudioMixer::drain_events(AudioEvent* events, usize capacity) noexcept {
    if (events == nullptr) {
        return 0;
    }
    usize count = 0;
    while (count < capacity && events_.pop(events[count])) {
        ++count;
    }
    return count;
}

} // namespace whale
