#pragma once

#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioTypes.h"
#include "whale/audio/LoudnessMonitor.h"
#include "whale/physics/PhysicsTypes.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/Scene.h"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace whale {

// Completion notification for one registered source id. The signature mirrors
// ActiveSoundCompletion: `failed_to_start` is set when the engine tried
// and failed to start the sound. Whale's mixer only emits VoiceEnded for voices
// that did start, so the flag is false for every event today.
using AudioCompletionDelegate = std::function<void(AudioSourceId id, bool failed_to_start)>;

// Top bit of the u64 source-id space. ECS ids are packed u32 entities and are
// therefore always below it; componentless sounds use the high-bit namespace.
inline constexpr AudioSourceId kComponentlessAudioIdBase = 0x8000'0000'0000'0000ull;

// Unique, non-zero id for playback with no AudioSourceComponent. The underlying
// counter is monotonic and guarded by a process-wide mutex, so this is safe to
// call from any thread.
[[nodiscard]] AudioSourceId create_componentless_audio_id();

// True for ids in the reserved high-bit namespace. These never have a
// SourceRuntime, so event handling must not truncate them into an Entity.
[[nodiscard]] inline bool is_componentless_audio_id(AudioSourceId id) noexcept {
    return id >= kComponentlessAudioIdBase;
}

class StreamSource;

namespace physics {
class PhysicsWorld;
}

struct AudioOcclusionTraceSettings {
    bool enabled = false;
    f32 max_distance = 100.0f;
    physics::LayerMask mask = physics::kDefaultQueryMask;
    bool include_sensors = false;
};

// Bridges authored ECS components and the realtime mixer. It runs in
// PostPhysics after transforms resolve, snapshots positions/velocities, pushes
// fixed-size commands, and drains events back into component state.
//
// The system owns no GPU or platform state and is safe to use with the null
// device in tests.
class AudioSystem {
public:
    AudioSystem(AudioMixer& mixer, AudioClipStore& clips);
    ~AudioSystem();
    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    void update(Scene& scene);

    // For a non-ECS camera. Overridden by an active AudioListenerComponent.
    void set_listener(const Vec3& position, const Vec3& forward, const Vec3& up,
                      const Vec3& velocity = {});
    void set_fixed_dt(f32 fixed_dt) noexcept;

    void drain_events();
    [[nodiscard]] AudioStatsSnapshot stats() const noexcept { return mixer_.stats().snapshot(); }

    // Opt-in loudness monitoring.

    // constraint as the mixer's bus-graph configuration). The killswitch is
    // off by default: until enabled the
    // mixer does no loudness DSP, allocates nothing and emits no blocks.
    // poll_loudness_stats drains any completed 100 ms blocks from the mixer's
    // lock-free ring, folds them into the game-thread accumulators, and
    // returns a snapshot. Calling it while disabled is a cheap no-op.
    void enable_loudness_monitor(const LoudnessConfig& config = {}) noexcept;
    void disable_loudness_monitor() noexcept;
    [[nodiscard]] bool loudness_monitor_enabled() const noexcept {
        return mixer_.loudness_monitor_enabled();
    }
    [[nodiscard]] LoudnessStats poll_loudness_stats() noexcept;

    // Opt-in completion reporting. Both functions are game-th
    // register returns a non-zero token identifying this registration instance,
    // or 0 when `id` is reserved (0), already registered, or the delegate is
    // empty. unregister returns false when `id` had no registration.
    [[nodiscard]] u64 register_on_sound_complete(AudioSourceId id, AudioCompletionDelegate delegate);
    bool unregister_on_sound_complete(AudioSourceId id) noexcept;
    [[nodiscard]] usize completion_registrations() const noexcept {
        return completion_registry_.size();
    }

    // Occlusion traces. Passing a world enables listener-to-source ray tests on
    // the next update; the world must outlive the system and be queried between
    // physics steps (AudioSystem runs in PostPhysics).
    void set_occlusion_world(physics::PhysicsWorld* world) noexcept { occlusion_world_ = world; }
    void set_occlusion_trace_settings(const AudioOcclusionTraceSettings& settings) noexcept {
        occlusion_settings_ = settings;
    }
    [[nodiscard]] const AudioOcclusionTraceSettings& occlusion_trace_settings() const noexcept {
        return occlusion_settings_;
    }
    [[nodiscard]] u32 occlusion_traces_last_update() const noexcept { return traces_last_update_; }
    [[nodiscard]] u32 occluded_sources_last_update() const noexcept { return occluded_last_update_; }
    [[nodiscard]] f32 source_occlusion(Entity entity) const noexcept;

    // Highest-priority reverb volume currently containing the listener.
    [[nodiscard]] Entity active_reverb_zone() const noexcept { return active_reverb_zone_; }
    [[nodiscard]] f32 reverb_zone_send() const noexcept { return zone_send_; }

    // Call after the device has stopped. Joins decoder threads and clears the
    // entity side table; the mixer must not be rendering.
    void shutdown();

    [[nodiscard]] usize tracked_sources() const noexcept { return runtime_.size(); }
    [[nodiscard]] AudioMixer& mixer() noexcept { return mixer_; }
    [[nodiscard]] AudioClipStore& clips() noexcept { return clips_; }

    // host installation: acquire_stream is where the shipped
    // update path copies the process-wide deferred-seek policy onto a new
    // stream. These counters expose that installation (default OFF leaves both
    // at zero); they do not change mixer, wire, or save behavior.
    [[nodiscard]] u64 deferred_seek_streams_installed() const noexcept {
        return deferred_seek_streams_installed_;
    }
    [[nodiscard]] bool deferred_seek_policy_installed() const noexcept {
        return deferred_seek_policy_installed_;
    }

private:
    struct SourceRuntime {
        Entity entity = kInvalidEntity;
        std::string uri;
        const AudioClip* clip = nullptr;
        bool load_attempted = false;
        bool missing_logged = false;
        bool started = false;
        bool playing = false;
        bool paused = false;
        bool orphaned = false;
        bool stop_pending = false;
        bool ended = false;
        bool has_position = false;
        u32 voice = kInvalidAudioVoice;
        Vec3 position{};
        Vec3 velocity{};
        f32 gain_db = 0.0f;
        f32 pitch = 1.0f;
        f32 ref_distance = 1.0f;
        f32 max_distance = 30.0f;
        f32 rolloff = 1.0f;
        f32 occlusion = 0.0f;
        f32 applied_occlusion = 0.0f;
        bool loop = false;
        bool spatial = true;
        AudioBus bus = AudioBus::SFX;
        std::unique_ptr<StreamSource> stream;
    };

    // One registration instance. Held by shared_ptr so a completion snapshot
    // survives an unregister/re-register (and the rehash it can cause) inside a
    // callback. The token distinguishes two registrations of the same id.
    struct CompletionSlot {
        u64 token = 0;
        AudioCompletionDelegate delegate;
    };
    using CompletionSlotPtr = std::shared_ptr<CompletionSlot>;

    struct PendingCompletion {
        AudioSourceId id = kInvalidAudioSourceId;
        bool failed_to_start = false;
        CompletionSlotPtr slot;
        u64 token = 0;
        Entity entity = kInvalidEntity;
        // Live ECS sources write AudioSourceComponent::state later in update();
        // the completion is delivered right after that write. Componentless and
        // orphaned ids have no component write and are delivered immediately.
        bool wait_for_component_write = false;
    };

    [[nodiscard]] CompletionSlotPtr snapshot_completion(AudioSourceId id) const;
    void deliver_completion(const PendingCompletion& pending);
    void deliver_pending_for(Entity entity);
    void deliver_all_pending();

    void cleanup_orphans(Scene& scene);
    void release_stream(SourceRuntime& runtime);
    [[nodiscard]] bool acquire_stream(SourceRuntime& runtime);
    [[nodiscard]] usize active_streams() const noexcept;
    void update_occlusion(Scene& scene, const Vec3& listener_position);
    void update_reverb_zone(Scene& scene, const Vec3& listener_position);
    void apply_zone_reverb(const AudioReverbZoneComponent& zone, f32 factor);

    AudioMixer& mixer_;
    AudioClipStore& clips_;
    std::unordered_map<Entity, SourceRuntime> runtime_;

    // Opt-in completion registry and the per-frame snapshot queue. Empty and
    // untouched unless a caller registers a delegate, so the default path is
    // byte-for-byte the pre-port behavior.
    std::unordered_map<AudioSourceId, CompletionSlotPtr> completion_registry_;
    u64 next_completion_token_ = 1;
    std::vector<PendingCompletion> pending_completions_;

    // Opt-in loudness accumulators. Inline state (no heap); untouched while
    // the killswitch is off, so the default path stays byte-for-byte v1.
    LoudnessAccumulator loudness_accumulator_;

    AudioListener external_listener_{};
    AudioListener last_listener_{};
    bool has_external_listener_ = false;
    bool has_ecs_listener_ = false;
    bool listener_initialized_ = false;
    f32 fixed_dt_ = 1.0f / 60.0f;
    u32 underrun_events_ = 0;
    u64 deferred_seek_streams_installed_ = 0;
    bool deferred_seek_policy_installed_ = false;

    physics::PhysicsWorld* occlusion_world_ = nullptr;
    AudioOcclusionTraceSettings occlusion_settings_{};
    u32 traces_last_update_ = 0;
    u32 occluded_last_update_ = 0;

    Entity active_reverb_zone_ = kInvalidEntity;
    f32 zone_send_ = 0.0f;
    AudioDspParams zone_params_{};
    bool zone_params_valid_ = false;
};

// Registers AudioSystem in SystemStage::PostPhysics. Reads transforms,
// listener/source components, and rigid-body state; writes only the source
// component's runtime fields and its own side table.
void register_audio_system(Scene& scene, AudioSystem& system);

[[nodiscard]] inline u64 audio_source_id(Entity entity) noexcept { return static_cast<u64>(entity); }

} // namespace whale
