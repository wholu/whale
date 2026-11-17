#pragma once

#include "whale/audio/AudioBusGraph.h"
#include "whale/audio/AudioCommand.h"
#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioEvents.h"
#include "whale/audio/AudioHrtf.h"
#include "whale/audio/AudioTypes.h"
#include "whale/audio/LoudnessMonitor.h"
#include "whale/audio/SpscRing.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <vector>

namespace whale {

class AudioClip;
class StreamSource;

struct AudioMixerConfig {
    u32 sample_rate = kAudioSampleRate;
    u32 max_real_voices = static_cast<u32>(kAudioMaxRealVoices);
    u32 max_logical_voices = static_cast<u32>(kAudioMaxLogicalVoices);
    u32 max_block_frames = 2048;
    bool rear_lpf = false;
 // v2 opt-in: replace the single occlusion low-pass with a 3-band spectrum
 // (low/mid/high gains) so a wall muffles highs more than lows.
    bool occlusion_per_band = false;
 // v2 opt-in: one-pole smoothing time for master-send changes, in seconds.
 // 0 applies the new value immediately (the v1 path, bit-identical).
    f32 master_send_ramp_seconds = 0.0f;
};

// ---------------------------------------------------------------------------
// Pending-release slot guard.

//
// Rule: do not reuse a generator source slot until its release has run. the reference
// frees a source slot on the control thread and runs the real release on the
// render thread; a same-frame allocate could otherwise grab that slot and be
// clobbered by the stale release when it finally ran.
//
// Whale has NO game-thread/render-thread generator split, so the rule is
// modeled across submit() / drain_commands() / render_block(): submit() (and
// release_source()) is the game-thread side that marks the slot and queues
// the release, drain_commands() applies queued frees and allocates voices,
// and render_block()/process() is where the queued release runs and the
// pending state is cleared. The generator slot pool maps to AudioMixer's live
// logical-voice slots. the reference's `au.NumGeneratorSources` tuning hook has no
// analogue here; the pool size comes from the config `max_logical_voices`.
//
// The older helper-level port (`PendingReleaseSlotPool.h` plus
// `test_pending_release_slot_pool.cpp`) remains STANDALONE AND UNWIRED: no
// live call site ever used it. This is the live AudioMixer lifecycle
// integration, not a re-that helper.
//
// Opt-in PROCESS-WIDE switch, default OFF. The guard engages only while
// source pinning is enabled too, because the published pin table is the
// source-slot table being protected; with pinning off the gate is a no-op
// (byte-identical voice state and counters).
// HONEST DEVIATIONS: Whale's release_source() already clears its atomic pin
// on the calling thread (the existing pinning contract); the work queued to
// the render side is the slot free plus the pending-flag clearance and its
// accounting, not a second pointer clear. Completion is observed at the end
// of process(), after render_block(), rather than inside a reference-style generator
// render callback. No wire/save/callback ABI change; the gate-off path is
// byte-identical.
// ---------------------------------------------------------------------------

void set_audio_release_slot_guard(bool enabled) noexcept;
[[nodiscard]] bool audio_release_slot_guard_enabled() noexcept;

struct AudioReleaseSlotStats {
    u64 stale_reuse_skipped = 0;      // allocations that refused a pending slot
    u64 releases_completed = 0;       // queued slot releases run on the render side
    u64 duplicate_pins_prevented = 0; // old pins cleared before a restart re-published
};

[[nodiscard]] AudioReleaseSlotStats audio_release_slot_stats() noexcept;
void reset_audio_release_slot_stats() noexcept;

// Deterministic voice mixer. It owns voice policy, attenuation, panning,
// Doppler, bus/master gain, ramps, and soft clipping. miniaudio is not used
// here, so the same code renders to a real device, the null device, or a test
// buffer.
//
// Threading: submit is main-thread only; process is the audio callback.
// No allocation, lock, file I/O, or logging happens on the process() path.
class AudioMixer {
public:
    explicit AudioMixer(const AudioMixerConfig& config = {});
    ~AudioMixer() = default;
    AudioMixer(const AudioMixer&) = delete;
    AudioMixer& operator=(const AudioMixer&) = delete;

    [[nodiscard]] bool submit(const AudioCommand& command) noexcept;
    bool play(u64 source, const AudioClip& clip, const AudioPlayParams& params,
              StreamSource* stream = nullptr) noexcept;
    bool stop(u64 source) noexcept;
    bool pause(u64 source, bool paused) noexcept;
    bool seek(u64 source, u32 frame) noexcept;
    bool set_gain(u64 source, f32 gain_db) noexcept;
    bool set_pitch(u64 source, f32 pitch) noexcept;
    bool set_loop(u64 source, bool loop) noexcept;
    bool set_transform(u64 source, const Vec3& position, const Vec3& velocity) noexcept;
    bool set_bus(u64 source, AudioBus bus) noexcept;
    bool set_bus_gain(AudioBus bus, f32 linear_gain) noexcept;
    bool set_bus_mute(AudioBus bus, bool mute) noexcept;
    bool set_bus_solo(AudioBus bus, bool solo) noexcept;
    bool set_bus_send(u32 bus, u32 target_bus, f32 level) noexcept;
    bool set_voice_send(u64 source, f32 level) noexcept;
    bool set_occlusion(u64 source, f32 occlusion) noexcept;
    bool set_low_pass(u64 source, f32 hz) noexcept;
    bool set_attenuation(u64 source, const AudioPlayParams& params) noexcept;
    bool set_hrtf(u64 source, bool enabled) noexcept;
 // Global reverb-zone send. Voices use max(authored send, zone send), so a
 // zone can add ambience without discarding per-voice throws.
    bool set_reverb_zone_send(f32 level) noexcept;
 // Audio-thread reverb return parameters. No allocation; applies to the
 // internal Freeverb return on the next command drain.
    bool set_reverb_params(const AudioDspParams& params) noexcept;
 // Global multiplier over every send, including per-voice and per-bus paths.
 // 1 is neutral; 0 disables all wet paths without changing authored values.
    bool set_master_send(f32 level) noexcept;
    [[nodiscard]] f32 master_send() const noexcept { return master_send_.load(std::memory_order_relaxed); }
    [[nodiscard]] f32 reverb_zone_send() const noexcept { return zone_send_.load(std::memory_order_relaxed); }
 // Smoothed send value used by the last render_block. Test/debug:
 // the audio callback owns this state, so call after process() returns.
    [[nodiscard]] f32 master_send_smoothed() const noexcept { return master_send_smoothed_; }
    bool set_master_gain(f32 linear_gain) noexcept;
    bool set_listener(const AudioListener& listener) noexcept;
    bool retire_clip(const AudioClip& clip) noexcept;

 // Main-thread bus graph configuration. Must not run concurrently with
 // process(); call before starting the device or after stopping it. The
 // returned reference is stable for the mixer's lifetime.
    [[nodiscard]] bool configure_bus_effect(u32 bus, u32 slot, AudioDspNode&& node) noexcept;
    [[nodiscard]] AudioBusGraph& bus_graph() noexcept { return bus_graph_; }
    [[nodiscard]] const AudioBusGraph& bus_graph() const noexcept { return bus_graph_; }

 // Drains commands, computes voice targets, renders interleaved stereo f32,
 // applies the master soft clip, and publishes stats. Returns false only for
 // a null output with a non-zero frame count.
    bool process(f32* interleaved, u32 frames);

 // Opt-in source pinning.
 // When enabled, process() snapshots every voice's published clip/stream
 // into a stack-local array after command drain and before rendering, so a
 // concurrent release_source() cannot null the pointer mid-block. Atomics
 // only: no lock is added to the hardware callback path. Default OFF leaves
 // the render path byte-identical. HONEST LIMIT (the reference's own caveat): this
 // narrows the race but does not fully close it - a pinned pointer is still
 // a raw pointer and cannot extend the lifetime of an object freed elsewhere.
    void enable_source_pinning(bool enabled) noexcept;
    [[nodiscard]] bool source_pinning_enabled() const noexcept {
        return source_pinning_enabled_.load(std::memory_order_acquire);
    }
 // Main-thread/test release of a source: clears its published pointers and
 // posts exactly ONE VoiceEnded event. An in-flight block keeps the snapshot
 // it already took; later blocks see no published source. Returns false when
 // pinning is off or the source has no live voice.
    bool release_source(u64 source) noexcept;

 // Deterministic interleaving hook for tests: called once from process(),
 // after the pin snapshot and before rendering, with the given source.
    using SourceReleaseProbe = void (*)(AudioMixer&, u64);
    void set_source_release_probe(SourceReleaseProbe probe, u64 source) noexcept;

 // Diagnostics (additive only; no output change).
    [[nodiscard]] u64 processed_blocks() const noexcept { return processed_blocks_; }
    [[nodiscard]] u64 source_releases() const noexcept { return source_releases_; }

 // Main-thread event drain. AudioEvent is POD.
    bool poll_event(AudioEvent& event) noexcept;
    usize drain_events(AudioEvent* events, usize capacity) noexcept;

    void set_device_info(u32 sample_rate, u32 period_frames) noexcept;

 // Opt-in loudness monitoring.
 // Default off: the render path does no DSP, no ring pushes and no
 // allocation until enable_loudness_monitor is called. Like the bus graph
 // configuration, call enable/disable while the device is stopped.
    void enable_loudness_monitor(const LoudnessConfig& config = {}) noexcept;
    void disable_loudness_monitor() noexcept;
    [[nodiscard]] bool loudness_monitor_enabled() const noexcept {
        return loudness_monitor_enabled_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u64 loudness_instance_id() const noexcept {
        return loudness_instance_id_.load(std::memory_order_relaxed);
    }
 // Game-thread drain of completed 100 ms blocks.
    usize drain_loudness_blocks(LoudnessBlockEvent* events, usize capacity) noexcept;

    void set_memory_usage(u32 resident_bytes, u32 stream_bytes) noexcept {
        resident_bytes_.store(resident_bytes, std::memory_order_relaxed);
        stream_bytes_.store(stream_bytes, std::memory_order_relaxed);
    }
    void set_rear_lpf(bool enabled) noexcept { config_.rear_lpf = enabled; }
    void set_occlusion_per_band(bool enabled) noexcept { config_.occlusion_per_band = enabled; }

    [[nodiscard]] const AudioStats& stats() const noexcept { return stats_; }
    [[nodiscard]] AudioStats& stats() noexcept { return stats_; }
    [[nodiscard]] const AudioMixerConfig& config() const noexcept { return config_; }
    [[nodiscard]] u64 frames_rendered() const noexcept { return frame_clock_; }
    [[nodiscard]] u32 dropped_commands() const noexcept { return dropped_commands_; }
    [[nodiscard]] f32 master_gain() const noexcept { return master_gain_.load(std::memory_order_relaxed); }

private:
    enum class VoiceState : u8 {
        Free = 0,
        Playing,
        Pausing,
        Paused,
        Stopping,
    };

 // Published (cross-thread) view of a voice's source. The render thread
 // copies these atomics into a plain stack snapshot once per process().
    struct SourcePin {
        std::atomic<u64> source{kInvalidAudioSourceId};
        std::atomic<const AudioClip*> clip{nullptr};
        std::atomic<StreamSource*> stream{nullptr};
    };
    struct PinnedSource {
        const AudioClip* clip = nullptr;
        StreamSource* stream = nullptr;
    };

 // Game-thread -> render-path release record. The slot is freed when this
 // is drained; the pending flag is cleared only after the render completes.
    struct PendingSlotRelease {
        u32 slot = 0;
        u64 source = kInvalidAudioSourceId;
    };
 // Per-logical-slot pending state, indexed by Voice::slot. Atomics because
 // release_source() marks a slot on the game thread.
    struct ReleaseSlot {
        std::atomic<u8> pending{0};
        std::atomic<u64> source{kInvalidAudioSourceId};
    };

    struct Voice {
        VoiceState state = VoiceState::Free;
        bool real = false;
        bool loop = false;
        bool spatial = true;
        bool doppler = true;
        bool underrun_reported = false;
        u8 bus = 0;
        u8 pad0 = 0;
        u16 pad1 = 0;
        u32 slot = 0;
        u32 priority = 0;
        u64 source = kInvalidAudioSourceId;
        const AudioClip* clip = nullptr;
        StreamSource* stream = nullptr;
        AudioTransform transform{};
        f64 cursor = 0.0;
        f64 step = 1.0;
        f32 gain_db = 0.0f;
        f32 pitch = 1.0f;
        f32 ref_distance = 1.0f;
        f32 max_distance = 30.0f;
        f32 rolloff = 1.0f;
        f32 distance = 0.0f;
        f32 send_level = 0.0f;
        f32 occlusion = 0.0f;
        f32 low_pass_hz = 20000.0f;
        f32 hrtf_azimuth = 0.0f;
        f32 hrtf_elevation = 0.0f;
        bool hrtf = false;
        bool hrtf_active = false;
        AudioAttenuationCurve curve = AudioAttenuationCurve::Inverse;
        const AudioAttenuationCurveData* attenuation_curve = nullptr;
        f32 current_left = 0.0f;
        f32 current_right = 0.0f;
        f32 target_left = 0.0f;
        f32 target_right = 0.0f;
        f32 step_left = 0.0f;
        f32 step_right = 0.0f;
        f32 fade_remaining = 0.0f;
        f32 lpf_coeff = 1.0f;
        f32 lpf_left = 0.0f;
        f32 lpf_right = 0.0f;
        f32 band1_left = 0.0f;
        f32 band1_right = 0.0f;
        f32 band2_left = 0.0f;
        f32 band2_right = 0.0f;
        f32 band1_coeff = 0.0f;
        f32 band2_coeff = 0.0f;
        f32 band_low_gain = 1.0f;
        f32 band_mid_gain = 1.0f;
        f32 band_high_gain = 1.0f;
        f32 last_left = 0.0f;
        f32 last_right = 0.0f;
        AudioHrtfLite hrtf_state{};
    };

    void drain_commands() noexcept;
    void apply_command(const AudioCommand& command) noexcept;
    void start_voice(const AudioCommand& command) noexcept;
    Voice* find_voice(u64 source) noexcept;
    Voice& allocate_voice(u64 source) noexcept;
    void free_voice(Voice& voice, bool post_event) noexcept;
 // Release-slot guard helpers. All no-op unless the process-wide gate and
 // source pinning are both enabled.
    [[nodiscard]] bool release_slot_guard_active() const noexcept;
    void mark_release_pending(u32 slot, u64 source) noexcept;
    u32 clear_published_source_pins(u64 source) noexcept;
    void drain_slot_release_queue() noexcept;
    void complete_slot_releases() noexcept;
    void rebalance_real_voices() noexcept;
    void update_targets() noexcept;
 // `pins` is a stack snapshot owned by process(); nullptr means the legacy
 // (guard-off) path that reads voice.clip / voice.stream directly.
    void render_block(f32* interleaved, u32 frames, const PinnedSource* pins) noexcept;
    void publish_stats(f32 callback_ms, f32 dsp_ms) noexcept;
    void emit(AudioEvent event) noexcept;

    AudioMixerConfig config_;
    std::array<Voice, kAudioMaxLogicalVoices> voices_{};
    AudioBusGraph bus_graph_;
    AudioListener listener_{};
    std::atomic<f32> master_gain_{1.0f};
    std::atomic<f32> zone_send_{0.0f};
    std::atomic<f32> master_send_{1.0f};
 // Audio-thread-only smoothed mirror of master_send_. Starts at the default
 // send (1.0) so the first block with a ramp enabled does not fade in from 0.
    f32 master_send_smoothed_ = 1.0f;

    SpscRing<AudioCommand, 512> commands_;
    SpscRing<AudioEvent, 256> events_;
    AudioStats stats_;
    std::array<f32, 128> callback_ms_history_{};
    usize callback_ms_index_ = 0;
    usize callback_ms_count_ = 0;
    std::array<f32, kAudioBusCount> block_peak_{};
    f32 callback_ms_peak_ = 0.0f;
    f32 dsp_ms_peak_ = 0.0f;
    f32 dsp_ms_accum_ = 0.0f;
    u32 effect_nodes_ = 0;
    u64 frame_clock_ = 0;

 // Opt-in master-output loudness tap. All state is inline (no heap), and
 // the render-thread branch is gated by the atomic killswitch.
    LoudnessBlockMeter loudness_monitor_;
    std::atomic<bool> loudness_monitor_enabled_{false};
    std::atomic<u64> loudness_instance_id_{0};

    u32 dropped_commands_ = 0;
    u32 underrun_total_ = 0;
    u32 device_period_frames_ = 480;
    std::atomic<u32> resident_bytes_{0};
    std::atomic<u32> stream_bytes_{0};
    const AudioClip* retire_pending_ = nullptr;

 // Opt-in pinning state. Publish happens at voice start/free; the render
 // path takes one stack snapshot per process() and never locks.
    std::array<SourcePin, kAudioMaxLogicalVoices> source_pins_{};
    std::atomic<bool> source_pinning_enabled_{false};
    std::atomic<SourceReleaseProbe> release_probe_{nullptr};
 // Release-slot guard state. The queue is SPSC: game thread produces in
 // release_source(), the render path consumes in drain_commands().
    std::array<ReleaseSlot, kAudioMaxLogicalVoices> release_slots_{};
    SpscRing<PendingSlotRelease, kAudioMaxLogicalVoices> pending_slot_releases_;
    std::atomic<u64> release_probe_source_{kInvalidAudioSourceId};
    u64 processed_blocks_ = 0;
    u64 source_releases_ = 0;
};

} // namespace whale
