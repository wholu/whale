#pragma once

#include "whale/audio/AudioTypes.h"

#include <memory>

namespace whale {

class AudioMixer;

// ---------------------------------------------------------------------------
// Render-thread generation guard,

//
// Whale has no reference-style render-thread object: the miniaudio data callback IS
// the audio render thread analogue. A device swap that times out can leave an
// old callback in flight while the new device is already started. This opt-in
// process-wide generation lets a stale callback be refused before it touches
// the mixer or any device state.
//
// Default OFF: no generation check and no behavioral change; the callback
// calls mixer_.process() exactly as before. Counters are additive diagnostics
// only and never affect the rendered bytes.
//
// HONEST LIMIT (mirrors the reference's own): this NARROWS the race, it does not fully
// close it. The generation check is not atomic with the whole render, and the
// pinning in AudioMixer only keeps a local pointer snapshot valid - it cannot
// extend the lifetime of an object another thread is freeing.
// ---------------------------------------------------------------------------

// Turns the guard on/off. Toggling does not itself change the live generation.
void set_audio_render_generation_guard(bool enabled) noexcept;
[[nodiscard]] bool audio_render_generation_guard_enabled() noexcept;

struct AudioRenderGenerationStats {
    u64 bumps = 0;                   // generation increments (start / restart)
    u64 stale_callbacks = 0;         // callbacks refused as stale
    u64 accepted_callbacks = 0;      // callbacks that rendered
    u64 last_captured_generation = 0;// generation captured by the last device start
};

[[nodiscard]] u64 audio_render_generation() noexcept;
[[nodiscard]] AudioRenderGenerationStats audio_render_generation_stats() noexcept;
// Clears the counters only; the live generation keeps increasing.
void reset_audio_render_generation_stats() noexcept;

// Test-only deterministic drive of the SAME guarded callback body as the real
// miniaudio data callback, with an explicit captured generation and no device.
// The miniaudio callback signature is unchanged. Returns true only when the
// callback was accepted and rendered.
bool audio_render_generation_test_drive(AudioMixer& mixer, f32* interleaved, u32 frames,
                                        u64 captured_generation) noexcept;

// ---------------------------------------------------------------------------
// Device health watchdog.
//
// ("Add an audio output watchdog
// that monitors the mixer render callback for stalls, silent output, and device
// loss, reporting failures through a single ... event with the failure reason")
// watches the mixer's render
// callback; Whale's analogue is the guarded render path above, which already
// counts accepted / stale callbacks. This adds the three failure shapes that
// counter cannot see, latched into one reported reason so a caller (or a test)
// reads one outcome rather than three independent booleans:
//
// * STALL - the render callback stopped advancing (the audio thread is
// wedged or the device never calls back) while the watchdog is
// polled from the game thread.
// * SILENT - the callback ran and returned all-zero output (starvation:
// the loop succeeds but the mix is empty).
// * DEVICE_LOST- the device reported a loss (consume_device_lost()).
//
// Off by default and counters-only, like the generation guard: nothing in the
// render path changes until a caller turns it on, and every accessor is a
// diagnostic read.
// ---------------------------------------------------------------------------
enum class AudioDeviceHealthReason : u32 {
    Healthy = 0,
    Stall = 1,
    SilentOutput = 2,
    DeviceLost = 3,
};

struct AudioDeviceHealthStats {
 // Latched reason: the first failure seen since the last reset wins, matching
 // the reference's single-event shape.
    AudioDeviceHealthReason reason = AudioDeviceHealthReason::Healthy;
    u64 render_heartbeats = 0;  // accepted callbacks since reset (the stall clock)
    u64 polls = 0;              // poll_audio_device_health() calls since reset
    u64 stalls = 0;             // polls that observed no heartbeat advance
    u64 silent_blocks = 0;      // accepted callbacks that rendered all zeros
    u64 device_losses = 0;      // observed device losses
    u64 silent_frames = 0;      // total all-zero frames seen
    u64 nonzero_frames = 0;     // total frames with at least one non-zero sample
};

void set_audio_device_health_watchdog(bool enabled) noexcept;
[[nodiscard]] bool audio_device_health_watchdog_enabled() noexcept;

// Reports the latched reason and advances the stall clock. Called from the game
// thread (or a test); the render callback advances the heartbeat it looks at.
[[nodiscard]] AudioDeviceHealthReason poll_audio_device_health() noexcept;
[[nodiscard]] AudioDeviceHealthStats audio_device_health_stats() noexcept;
// Clears the counters AND the latched reason.
void reset_audio_device_health_stats() noexcept;

// Feeds the watchdog from a render path that already knows its outcome: an
// accepted (or refused) callback and, when it rendered, whether the block was
// all-zero and how many frames it covered. Called by the guarded render path and
// by the null device's offline render, so the watchdog sees exactly the renders
// the mixer produced.
void report_audio_device_health(bool accepted, bool rendered_silence, u32 frames) noexcept;

// Marks a device loss for the watchdog (the device paths call this when they
// observe one, and NullAudioDevice::simulate_device_loss does too).
void report_audio_device_loss() noexcept;

struct AudioDeviceConfig {
    u32 sample_rate = kAudioSampleRate;
    u32 channels = kAudioChannels;
    u32 period_frames = 480; // 10 ms
    u32 periods = 3;         // ~30 ms nominal latency
    bool null_backend = false;
    bool allow_null_fallback = true;
 // Optional miniaudio backend name: wasapi, coreaudio, pulseaudio, alsa,
 // jack, sndio, oss, winmm, dsound, null. Empty/NULL means automatic
 // selection in miniaudio's priority order. Unknown names log a warning and
 // fall back to automatic selection rather than failing startup.
    const char* backend = nullptr;
};

// Device boundary. The mixer renders interleaved float32 stereo at the
// canonical rate; miniaudio converts to the endpoint rate when they differ.
class IAudioDevice {
public:
    virtual ~IAudioDevice() = default;

    virtual bool start() = 0;
    virtual void stop() = 0;
    [[nodiscard]] virtual bool running() const noexcept = 0;

 // Deterministic render path used by CI and by tests. It bypasses the OS
 // endpoint and advances the mixer by exactly `frames` frames.
    virtual bool render_offline(f32* interleaved, u32 frames) = 0;

    [[nodiscard]] virtual u32 sample_rate() const noexcept = 0;
    [[nodiscard]] virtual u32 period_frames() const noexcept = 0;
    [[nodiscard]] virtual f32 latency_seconds() const noexcept = 0;
    [[nodiscard]] virtual const char* backend_name() const noexcept = 0;

 // Notifications are collapsed into one atomic flag. The main thread polls
 // this and rebuilds the device; the callback never reopens anything.
    [[nodiscard]] virtual bool consume_device_lost() noexcept = 0;
    virtual bool restart() = 0;
};

// No thread, no hardware. `render_offline` advances a simulated clock and
// produces bit-identical output for identical command sequences.
class NullAudioDevice final : public IAudioDevice {
public:
    NullAudioDevice(AudioMixer& mixer, const AudioDeviceConfig& config);
    ~NullAudioDevice() override = default;

    bool start() override;
    void stop() override;
    [[nodiscard]] bool running() const noexcept override { return running_; }
    bool render_offline(f32* interleaved, u32 frames) override;

    [[nodiscard]] u32 sample_rate() const noexcept override { return config_.sample_rate; }
    [[nodiscard]] u32 period_frames() const noexcept override { return config_.period_frames; }
    [[nodiscard]] f32 latency_seconds() const noexcept override;
    [[nodiscard]] const char* backend_name() const noexcept override { return "null"; }
    [[nodiscard]] bool consume_device_lost() noexcept override;
    bool restart() override;

 // CI uses this to exercise the loss/rebuild state machine without
 // unplugging hardware.
    void simulate_device_loss() noexcept;
    [[nodiscard]] u64 rendered_frames() const noexcept { return rendered_frames_; }

private:
    AudioMixer& mixer_;
    AudioDeviceConfig config_;
    bool running_ = false;
    u64 rendered_frames_ = 0;
    bool device_lost_ = false;
};

[[nodiscard]] std::unique_ptr<IAudioDevice> create_null_audio_device(AudioMixer& mixer,
                                                                     const AudioDeviceConfig& config = {});
// Chooses miniaudio unless `null_backend` is set. On hardware failure the
// configured fallback creates a null device so a headless run still progresses.
[[nodiscard]] std::unique_ptr<IAudioDevice> create_audio_device(AudioMixer& mixer,
                                                                const AudioDeviceConfig& config = {});

} // namespace whale
