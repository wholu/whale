#include "whale/audio/AudioSystem.h"

#include "whale/audio/AudioEvents.h"
#include "whale/audio/StreamSource.h"
#include "whale/core/Log.h"
#include "whale/physics/PhysicsWorld.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/TransformSystem.h"
#include "whale/scene/View.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <utility>

namespace whale {

namespace {

[[nodiscard]] Vec3 matrix_position(const Mat4& matrix) noexcept {
    return Vec3{matrix.m[12], matrix.m[13], matrix.m[14]};
}

[[nodiscard]] Vec3 matrix_forward(const Mat4& matrix) noexcept {
    // Local +Z is column 2; the engine's forward is -Z.
    Vec3 forward = normalize(Vec3{-matrix.m[8], -matrix.m[9], -matrix.m[10]});
    if (length_squared(forward) < 1.0e-8f) {
        return Vec3{0.0f, 0.0f, -1.0f};
    }
    return forward;
}

[[nodiscard]] Vec3 matrix_up(const Mat4& matrix) noexcept {
    Vec3 up = normalize(Vec3{matrix.m[4], matrix.m[5], matrix.m[6]});
    if (length_squared(up) < 1.0e-8f) {
        return Vec3{0.0f, 1.0f, 0.0f};
    }
    return up;
}

[[nodiscard]] bool nearly_equal(const Vec3& a, const Vec3& b) noexcept {
    return length_squared(a - b) <= 1.0e-8f;
}

[[nodiscard]] Vec3 entity_velocity(const Registry& registry, Entity entity, const Vec3& current,
                                   const Vec3& previous, bool has_previous, f32 fixed_dt) noexcept {
    if (fixed_dt <= 0.0f) {
        return Vec3{};
    }
    const RigidBodyComponent* body = registry.try_get<RigidBodyComponent>(entity);
    if (body != nullptr) {
        return (body->curr_position - body->prev_position) / fixed_dt;
    }
    if (!has_previous) {
        return Vec3{};
    }
    return (current - previous) / fixed_dt;
}

[[nodiscard]] AudioPlayParams play_params(const AudioSourceComponent& source, f32 occlusion) noexcept {
    AudioPlayParams params;
    params.bus = source.bus;
    params.gain_db = source.gain_db;
    params.pitch = source.pitch;
    params.ref_distance = source.ref_distance;
    params.max_distance = source.max_distance;
    params.rolloff = source.rolloff;
    params.start_offset = source.start_offset;
    params.loop = source.loop;
    params.spatial = source.spatial;
    params.hrtf = source.hrtf;
    params.occlusion = occlusion;
    return params;
}

[[nodiscard]] f32 smoothstep01(f32 value) noexcept {
    const f32 t = std::clamp(value, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] bool same_reverb_shape(const AudioDspParams& a, const AudioDspParams& b) noexcept {
    return a.room_size == b.room_size && a.damping == b.damping && a.width == b.width &&
           a.wet == b.wet && a.dry == b.dry;
}

} // namespace

AudioSourceId create_componentless_audio_id() {
    static std::mutex counter_mutex;
    static u64 counter = 0;
    std::lock_guard<std::mutex> lock(counter_mutex);
    // Reaching 2^64 allocations is unreachable in practice; the base still
    // keeps every id non-zero and disjoint from packed u32 ECS entities.
    return kComponentlessAudioIdBase + counter++;
}

AudioSystem::AudioSystem(AudioMixer& mixer, AudioClipStore& clips) : mixer_(mixer), clips_(clips) {}

AudioSystem::~AudioSystem() = default;

void AudioSystem::enable_loudness_monitor(const LoudnessConfig& config) noexcept {
    loudness_accumulator_.configure(config);
    mixer_.enable_loudness_monitor(config);
}

void AudioSystem::disable_loudness_monitor() noexcept {
    mixer_.disable_loudness_monitor();
    loudness_accumulator_.reset();
}

LoudnessStats AudioSystem::poll_loudness_stats() noexcept {
    if (!mixer_.loudness_monitor_enabled()) {
        return loudness_accumulator_.stats();
    }
    LoudnessBlockEvent blocks[64];
    const usize count = mixer_.drain_loudness_blocks(blocks, 64);
    const u64 current_instance = mixer_.loudness_instance_id();
    for (usize i = 0; i < count; ++i) {
        // Blocks from a previous device instance are stale after re-init;
        // dropping them here prevents double counting.
        if (blocks[i].instance_id == current_instance) {
            loudness_accumulator_.push(blocks[i]);
        }
    }
    return loudness_accumulator_.stats();
}

u64 AudioSystem::register_on_sound_complete(AudioSourceId id, AudioCompletionDelegate delegate) {
    if (id == kInvalidAudioSourceId || !delegate ||
        completion_registry_.find(id) != completion_registry_.end()) {
        return 0;
    }
    const u64 token = next_completion_token_++;
    auto slot = std::make_shared<CompletionSlot>();
    slot->token = token;
    slot->delegate = std::move(delegate);
    completion_registry_.emplace(id, std::move(slot));
    return token;
}

bool AudioSystem::unregister_on_sound_complete(AudioSourceId id) noexcept {
    return completion_registry_.erase(id) != 0;
}

AudioSystem::CompletionSlotPtr AudioSystem::snapshot_completion(AudioSourceId id) const {
    const auto iterator = completion_registry_.find(id);
    return iterator == completion_registry_.end() ? CompletionSlotPtr{} : iterator->second;
}

void AudioSystem::deliver_completion(const PendingCompletion& pending) {
    if (!pending.slot) {
        return;
    }
    // Identity is checked by instance (shared_ptr address) and token, not by id
    // alone: a callback that unregisters/re-registers the same id must not make
    // an older snapshot deliver a stale completion.
    const auto iterator = completion_registry_.find(pending.id);
    if (iterator == completion_registry_.end() || iterator->second != pending.slot ||
        iterator->second->token != pending.token) {
        return;
    }
    // Copy before invoking. The callback may erase this entry or register new
    // ids (rehashing the map); neither can dangle the snapshot or this call.
    AudioCompletionDelegate delegate = iterator->second->delegate;
    delegate(pending.id, pending.failed_to_start);
}

void AudioSystem::deliver_pending_for(Entity entity) {
    for (usize index = 0; index < pending_completions_.size();) {
        PendingCompletion& entry = pending_completions_[index];
        if (!entry.wait_for_component_write || entry.entity != entity) {
            ++index;
            continue;
        }
        PendingCompletion pending = std::move(entry);
        pending_completions_.erase(pending_completions_.begin() +
                                   static_cast<std::ptrdiff_t>(index));
        deliver_completion(pending);
    }
}

void AudioSystem::deliver_all_pending() {
    while (!pending_completions_.empty()) {
        PendingCompletion pending = std::move(pending_completions_.front());
        pending_completions_.erase(pending_completions_.begin());
        deliver_completion(pending);
    }
}

void AudioSystem::set_fixed_dt(f32 fixed_dt) noexcept {
    fixed_dt_ = fixed_dt > 0.0f ? fixed_dt : 1.0f / 60.0f;
}

void AudioSystem::set_listener(const Vec3& position, const Vec3& forward, const Vec3& up,
                               const Vec3& velocity) {
    external_listener_.position = position;
    external_listener_.forward = normalize(forward);
    if (length_squared(external_listener_.forward) < 1.0e-8f) {
        external_listener_.forward = Vec3{0.0f, 0.0f, -1.0f};
    }
    external_listener_.up = normalize(up);
    if (length_squared(external_listener_.up) < 1.0e-8f) {
        external_listener_.up = Vec3{0.0f, 1.0f, 0.0f};
    }
    external_listener_.velocity = velocity;
    external_listener_.gain_db = 0.0f;
    has_external_listener_ = true;
    last_listener_ = external_listener_;
    listener_initialized_ = true;
    (void)mixer_.set_listener(external_listener_);
}

void AudioSystem::update(Scene& scene) {
    mixer_.set_memory_usage(static_cast<u32>(clips_.resident_bytes()),
                            static_cast<u32>(clips_.stream_bytes()));
    drain_events();

    Registry& registry = scene.registry();

    // World matrices are the authored, resolved values. Resolving here keeps
    // the system correct when it is registered without a separate transform
    // pass and is cheap when nothing is dirty.
    scene.transforms().resolve_dirty();

    // ---- Listener selection -------------------------------------------------
    Entity listener_entity = kInvalidEntity;
    i32 listener_priority = 0;
    View<TypeList<AudioListenerComponent, TransformComponent>, TypeList<>> listeners =
        registry.view<AudioListenerComponent, TransformComponent>();
    for (Entity entity : listeners) {
        const AudioListenerComponent& component = registry.get<AudioListenerComponent>(entity);
        if (!component.active) {
            continue;
        }
        if (listener_entity == kInvalidEntity || component.priority > listener_priority ||
            (component.priority == listener_priority && entity < listener_entity)) {
            listener_entity = entity;
            listener_priority = component.priority;
        }
    }

    if (listener_entity != kInvalidEntity) {
        const AudioListenerComponent& component = registry.get<AudioListenerComponent>(listener_entity);
        const TransformComponent& transform = registry.get<TransformComponent>(listener_entity);
        AudioListener listener;
        listener.position = matrix_position(transform.world_matrix);
        listener.forward = matrix_forward(transform.world_matrix);
        listener.up = matrix_up(transform.world_matrix);
        listener.gain_db = component.gain_db;
        const bool have_previous_listener = has_ecs_listener_ && listener_initialized_;
        listener.velocity = entity_velocity(registry, listener_entity, listener.position,
                                            last_listener_.position, have_previous_listener, fixed_dt_);
        const bool changed = !has_ecs_listener_ || !listener_initialized_ ||
                             !nearly_equal(listener.position, last_listener_.position) ||
                             !nearly_equal(listener.forward, last_listener_.forward) ||
                             !nearly_equal(listener.up, last_listener_.up) ||
                             !nearly_equal(listener.velocity, last_listener_.velocity) ||
                             listener.gain_db != last_listener_.gain_db;
        if (changed) {
            (void)mixer_.set_listener(listener);
        }
        last_listener_ = listener;
        has_ecs_listener_ = true;
        listener_initialized_ = true;
    } else if (has_ecs_listener_) {
        // The ECS listener disappeared. Fall back to the external listener or
        // the mixer default.
        has_ecs_listener_ = false;
        if (has_external_listener_) {
            last_listener_ = external_listener_;
            (void)mixer_.set_listener(external_listener_);
        }
    }

    const Vec3 listener_position =
        listener_initialized_ ? last_listener_.position : Vec3{0.0f, 0.0f, 0.0f};

    // ---- Sources ------------------------------------------------------------
    View<TypeList<AudioSourceComponent, TransformComponent>, TypeList<>> sources =
        registry.view<AudioSourceComponent, TransformComponent>();
    for (Entity entity : sources) {
        AudioSourceComponent& source = registry.get<AudioSourceComponent>(entity);
        const TransformComponent& transform = registry.get<TransformComponent>(entity);

        auto [iterator, inserted] = runtime_.try_emplace(entity);
        SourceRuntime& runtime = iterator->second;
        const u64 source_id = audio_source_id(entity);
        if (inserted) {
            runtime.entity = entity;
        }

        if (runtime.uri != source.clip_uri) {
            if (runtime.playing || runtime.stop_pending) {
                if (!runtime.stop_pending) {
                    (void)mixer_.stop(source_id);
                    runtime.playing = false;
                    runtime.stop_pending = true;
                }
                // Do not release the old stream until VoiceEnded; the mixer may
                // still be fading the voice that reads it.
                continue;
            }
            release_stream(runtime);
            runtime.uri = source.clip_uri;
            runtime.clip = nullptr;
            runtime.load_attempted = false;
            runtime.missing_logged = false;
            runtime.started = false;
            runtime.voice = kInvalidAudioVoice;
            source.state = AudioState::Stopped;
        }

        if (runtime.clip == nullptr && !runtime.uri.empty() && !runtime.load_attempted) {
            runtime.load_attempted = true;
            std::expected<AudioClip*, AudioError> loaded = clips_.load(runtime.uri);
            if (!loaded) {
                if (!runtime.missing_logged) {
                    runtime.missing_logged = true;
                    WHALE_LOG_WARN("audio.system", "cannot bind clip '{}': {}", runtime.uri,
                                 audio_error_name(loaded.error()));
                }
            } else {
                runtime.clip = *loaded;
            }
        }

        const Vec3 position = matrix_position(transform.world_matrix);
        const bool had_previous = runtime.has_position;
        const Vec3 velocity =
            entity_velocity(registry, entity, position, runtime.position, had_previous, fixed_dt_);
        runtime.has_position = true;

        if (runtime.ended) {
            runtime.ended = false;
            if (!runtime.orphaned) {
                source.state = AudioState::Stopped;
                // Opt-in completion lands immediately after the component-side
                // write, so observers always see Stopped, never Playing.
                deliver_pending_for(entity);
            }
        }

        const bool want_play = runtime.clip != nullptr &&
                               (source.state == AudioState::Playing ||
                                (source.play_on_awake && !runtime.started));

        if (want_play && !runtime.playing) {
            bool stream_ready = true;
            if (runtime.clip->is_stream() && runtime.stream == nullptr) {
                stream_ready = acquire_stream(runtime);
            }
            if (stream_ready) {
                runtime.position = position;
                runtime.velocity = velocity;
                (void)mixer_.submit(AudioCommand::set_transform(source_id, AudioTransform{position, velocity}));
                const bool submitted = mixer_.play(source_id, *runtime.clip,
                                                   play_params(source, runtime.occlusion),
                                                   runtime.stream.get());
                // A dropped play command (command ring full) must not look like
                // a playing voice: no VoiceStarted would ever arrive, the source
                // would be stuck "Playing" in silence, and its stream slot would
                // never be released. Leave the runtime untouched so the next
                // update resubmits.
                if (submitted) {
                    runtime.playing = true;
                    runtime.paused = false;
                    runtime.stop_pending = false;
                    runtime.ended = false;
                    runtime.started = true;
                    runtime.voice = kInvalidAudioVoice;
                    runtime.gain_db = source.gain_db;
                    runtime.pitch = source.pitch;
                    runtime.ref_distance = source.ref_distance;
                    runtime.max_distance = source.max_distance;
                    runtime.rolloff = source.rolloff;
                    runtime.loop = source.loop;
                    runtime.spatial = source.spatial;
                    runtime.bus = source.bus;
                    if (source.state != AudioState::Playing) {
                        source.state = AudioState::Playing;
                    }
                }
            }
        } else if (runtime.playing) {
            if (source.state == AudioState::Stopped) {
                (void)mixer_.stop(source_id);
                runtime.playing = false;
                runtime.paused = false;
                runtime.stop_pending = true;
            } else if (source.state == AudioState::Paused && !runtime.paused) {
                (void)mixer_.pause(source_id, true);
                runtime.paused = true;
            } else if (source.state == AudioState::Playing && runtime.paused) {
                (void)mixer_.pause(source_id, false);
                runtime.paused = false;
            }

            if (runtime.playing) {
                if (source.gain_db != runtime.gain_db) {
                    (void)mixer_.set_gain(source_id, source.gain_db);
                    runtime.gain_db = source.gain_db;
                }
                if (source.pitch != runtime.pitch) {
                    (void)mixer_.set_pitch(source_id, source.pitch);
                    runtime.pitch = source.pitch;
                }
                if (source.loop != runtime.loop) {
                    (void)mixer_.set_loop(source_id, source.loop);
                    runtime.loop = source.loop;
                }
                if (source.bus != runtime.bus) {
                    (void)mixer_.submit(AudioCommand::set_source_bus(source_id, source.bus));
                    runtime.bus = source.bus;
                }
                if (source.spatial != runtime.spatial) {
                    (void)mixer_.submit(AudioCommand::set_spatial(source_id, source.spatial));
                    runtime.spatial = source.spatial;
                }
                if (!nearly_equal(position, runtime.position) || !nearly_equal(velocity, runtime.velocity)) {
                    (void)mixer_.submit(
                        AudioCommand::set_transform(source_id, AudioTransform{position, velocity}));
                }
            }
        }

        runtime.position = position;
        runtime.velocity = velocity;

        source.voice = runtime.playing ? runtime.voice : kInvalidAudioVoice;
        if (runtime.playing) {
            source.state = runtime.paused ? AudioState::Paused : AudioState::Playing;
        } else if (source.state != AudioState::Stopped) {
            source.state = AudioState::Stopped;
        }
    }

    update_occlusion(scene, listener_position);
    update_reverb_zone(scene, listener_position);
    cleanup_orphans(scene);
    // Defensive flush: a source whose runtime vanished between the snapshot in
    // drain_events and this source pass has no component write to follow.
    deliver_all_pending();
}

void AudioSystem::update_occlusion(Scene& scene, const Vec3& listener_position) {
    traces_last_update_ = 0;
    occluded_last_update_ = 0;
    if (occlusion_world_ == nullptr || !occlusion_settings_.enabled) {
        return;
    }

    Vec3 up = normalize(last_listener_.up);
    if (length_squared(up) < 1.0e-8f) {
        up = Vec3{0.0f, 1.0f, 0.0f};
    }

    for (auto& [entity, runtime] : runtime_) {
        if (!runtime.has_position || !runtime.spatial) {
            continue;
        }
        if (!scene.registry().valid(entity) ||
            !scene.registry().has<AudioSourceComponent>(entity)) {
            continue;
        }

        const auto set_occlusion = [&](f32 value) {
            runtime.occlusion = value;
            if (runtime.playing &&
                std::fabs(runtime.occlusion - runtime.applied_occlusion) > 1.0e-4f) {
                (void)mixer_.set_occlusion(audio_source_id(entity), runtime.occlusion);
                runtime.applied_occlusion = runtime.occlusion;
            }
        };

        const Vec3 delta = runtime.position - listener_position;
        const f32 distance_to_source = length(delta);
        if (distance_to_source <= 1.0e-4f ||
            distance_to_source > occlusion_settings_.max_distance) {
            set_occlusion(0.0f);
            continue;
        }
        const Vec3 direction = delta / distance_to_source;
        Vec3 right = normalize(cross(direction, up));
        if (length_squared(right) < 1.0e-8f) {
            right = Vec3{1.0f, 0.0f, 0.0f};
        }

        physics::QueryFilter filter;
        filter.mask = occlusion_settings_.mask;
        filter.include_sensors = occlusion_settings_.include_sensors;
        filter.ignore_user_data = static_cast<u64>(entity);

        // Head-width traces: centre plus both shoulders. Three rays avoid
        // single-pixel blockers and give a soft 0, 1/3, 2/3, 1 occlusion value.
        constexpr f32 kShoulderOffset = 0.15f;
        const f32 offsets[3] = {0.0f, kShoulderOffset, -kShoulderOffset};
        u32 blocked = 0;
        for (f32 offset : offsets) {
            physics::RayHit hit;
            const Vec3 origin = listener_position + right * offset;
            if (occlusion_world_->raycast(origin, direction, distance_to_source - 0.01f, filter,
                                          hit)) {
                ++blocked;
            }
            ++traces_last_update_;
        }
        runtime.occlusion = static_cast<f32>(blocked) / 3.0f;
        if (runtime.occlusion > 0.0f) {
            ++occluded_last_update_;
        }
        set_occlusion(runtime.occlusion);
    }
}

f32 AudioSystem::source_occlusion(Entity entity) const noexcept {
    const auto iterator = runtime_.find(entity);
    return iterator == runtime_.end() ? 0.0f : iterator->second.occlusion;
}

void AudioSystem::apply_zone_reverb(const AudioReverbZoneComponent& zone, f32 factor) {
    AudioDspParams params;
    params.room_size = std::clamp(zone.room_size, 0.0f, 1.0f);
    params.damping = std::clamp(zone.damping, 0.0f, 1.0f);
    params.width = std::clamp(zone.width, 0.0f, 1.0f);
    params.wet = 1.0f;
    params.dry = 0.0f;
    (void)factor;
    if (!zone_params_valid_ || !same_reverb_shape(params, zone_params_)) {
        (void)mixer_.set_reverb_params(params);
        zone_params_ = params;
        zone_params_valid_ = true;
    }
}

void AudioSystem::update_reverb_zone(Scene& scene, const Vec3& listener_position) {
    Entity selected = kInvalidEntity;
    i32 best_priority = 0;
    f32 best_factor = 0.0f;
    AudioReverbZoneComponent best_zone{};

    View<TypeList<AudioReverbZoneComponent, TransformComponent>, TypeList<>> zones =
        scene.registry().view<AudioReverbZoneComponent, TransformComponent>();
    for (Entity entity : zones) {
        const AudioReverbZoneComponent& zone = scene.registry().get<AudioReverbZoneComponent>(entity);
        if (!zone.enabled) {
            continue;
        }
        const TransformComponent& transform = scene.registry().get<TransformComponent>(entity);
        const Vec3 local = listener_position - matrix_position(transform.world_matrix);

        f32 factor = 0.0f;
        if (zone.shape == AudioReverbZoneShape::Box) {
            const f32 hx = std::max(std::fabs(zone.half_extents.x), 0.001f);
            const f32 hy = std::max(std::fabs(zone.half_extents.y), 0.001f);
            const f32 hz = std::max(std::fabs(zone.half_extents.z), 0.001f);
            const f32 normalized = std::max(
                {std::fabs(local.x) / hx, std::fabs(local.y) / hy, std::fabs(local.z) / hz});
            if (normalized > 1.0f) {
                continue;
            }
            const f32 fade = std::max(zone.inner_fade, 0.001f);
            factor = smoothstep01((1.0f - normalized) / fade);
        } else {
            const f32 radius = std::max(zone.radius, 0.001f);
            const f32 distance_to_center = length(local);
            if (distance_to_center > radius) {
                continue;
            }
            const f32 fade = std::max(zone.inner_fade * radius, 0.001f);
            factor = smoothstep01((radius - distance_to_center) / fade);
        }

        const bool wins = selected == kInvalidEntity || zone.priority > best_priority ||
                          (zone.priority == best_priority && entity < selected);
        if (wins) {
            selected = entity;
            best_priority = zone.priority;
            best_factor = factor;
            best_zone = zone;
        }
    }

    if (selected == kInvalidEntity) {
        if (active_reverb_zone_ != kInvalidEntity || zone_send_ != 0.0f) {
            (void)mixer_.set_reverb_zone_send(0.0f);
            zone_send_ = 0.0f;
            active_reverb_zone_ = kInvalidEntity;
        }
        return;
    }

    const f32 send = std::clamp(best_zone.send_level, 0.0f, 4.0f) * best_factor;
    if (selected != active_reverb_zone_ || std::fabs(send - zone_send_) > 1.0e-4f) {
        (void)mixer_.set_reverb_zone_send(send);
        zone_send_ = send;
    }
    apply_zone_reverb(best_zone, best_factor);
    active_reverb_zone_ = selected;
}

void AudioSystem::cleanup_orphans(Scene& scene) {
    for (auto iterator = runtime_.begin(); iterator != runtime_.end();) {
        SourceRuntime& runtime = iterator->second;
        const Entity entity = iterator->first;
        const bool alive = scene.registry().valid(entity) && scene.registry().has<AudioSourceComponent>(entity);
        if (alive && !runtime.orphaned) {
            ++iterator;
            continue;
        }

        runtime.orphaned = true;
        if (runtime.playing && !alive) {
            (void)mixer_.stop(audio_source_id(entity));
            runtime.playing = false;
            runtime.stop_pending = true;
        }
        if (!runtime.playing && !runtime.stop_pending) {
            iterator = runtime_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

void AudioSystem::release_stream(SourceRuntime& runtime) {
    runtime.stream.reset();
}

bool AudioSystem::acquire_stream(SourceRuntime& runtime) {
    if (runtime.clip == nullptr || !runtime.clip->is_stream()) {
        return false;
    }
    if (active_streams() >= kAudioMaxStreams) {
        WHALE_LOG_WARN("audio.system", "no free stream slot; '{}' stays virtual", runtime.clip->path());
        return false;
    }
    auto stream = std::make_unique<StreamSource>();

    // real host. Install the current process-wide opt-in (default OFF) on the
    // stream BEFORE open()/start(), so every stream created here inherits the
    // same policy and the gate-off path stays byte-identical.
    const bool deferred_policy = stream_deferred_seek_policy_enabled();
    stream->set_deferred_seek_policy(deferred_policy);
    deferred_seek_policy_installed_ = deferred_policy;
    if (!stream->open(*runtime.clip)) {
        WHALE_LOG_WARN("audio.system", "cannot open stream '{}'", runtime.clip->path());
        return false;
    }
    stream->start();
    if (deferred_policy) {
        ++deferred_seek_streams_installed_;
    }
    runtime.stream = std::move(stream);
    return true;
}

usize AudioSystem::active_streams() const noexcept {
    usize count = 0;
    for (const auto& [entity, runtime] : runtime_) {
        (void)entity;
        if (runtime.stream != nullptr) {
            ++count;
        }
    }
    return count;
}

void AudioSystem::drain_events() {
    AudioEvent event;
    u32 processed = 0;
    bool discard_rest = false;
    while (processed < 1024 && mixer_.poll_event(event)) {
        ++processed;
        switch (event.type) {
        case AudioEventType::VoiceStarted: {
            // A componentless id truncates to a u32 that may equal a live ECS
            // entity; it has no SourceRuntime and must never touch one.
            if (!is_componentless_audio_id(event.source)) {
                auto iterator = runtime_.find(static_cast<Entity>(event.source));
                if (iterator != runtime_.end()) {
                    iterator->second.voice = event.voice;
                    iterator->second.playing = true;
                    iterator->second.stop_pending = false;
                    iterator->second.ended = false;
                }
            }
            break;
        }
        case AudioEventType::VoiceEnded: {
            // Snapshot the delegate before the runtime is mutated or erased.
            // Holding a shared_ptr keeps the slot alive if the callback later
            // unregisters it or rehashes the registry.
            PendingCompletion pending;
            pending.id = event.source;
            pending.failed_to_start = false;
            pending.slot = snapshot_completion(pending.id);
            if (pending.slot) {
                pending.token = pending.slot->token;
            }

            if (!is_componentless_audio_id(pending.id)) {
                auto iterator = runtime_.find(static_cast<Entity>(pending.id));
                if (iterator != runtime_.end()) {
                    pending.entity = iterator->first;
                    pending.wait_for_component_write = !iterator->second.orphaned;
                    iterator->second.playing = false;
                    iterator->second.paused = false;
                    iterator->second.voice = kInvalidAudioVoice;
                    iterator->second.stop_pending = false;
                    iterator->second.ended = true;
                    release_stream(iterator->second);
                    if (iterator->second.orphaned) {
                        runtime_.erase(iterator);
                        pending.wait_for_component_write = false;
                    }
                }
            }

            if (pending.slot) {
                if (pending.wait_for_component_write) {
                    pending_completions_.push_back(std::move(pending));
                } else {
                    deliver_completion(pending);
                }
            }
            break;
        }
        case AudioEventType::Underrun: {
            ++underrun_events_;
            const u64 second = mixer_.frames_rendered() / kAudioSampleRate;
            static thread_local u64 last_log_second = ~0ull;
            if (second != last_log_second) {
                last_log_second = second;
                WHALE_LOG_WARN("audio.system", "stream underrun (total {})", underrun_events_);
            }
            break;
        }
        case AudioEventType::ClipRetired:
            break;
        case AudioEventType::DeviceLost:
            WHALE_LOG_WARN("audio.system", "audio device lost; waiting for main-thread rebuild");
            if (!completion_registry_.empty()) {
                // A lost device must not replay an undelivered completion after
                // it is rebuilt. Registrations survive so callers need not
                // re-register, but the snapshot queue and queued mixer events
                // belong to the dead device.
                pending_completions_.clear();
                discard_rest = true;
            }
            break;
        case AudioEventType::Stats:
            break;
        }
        if (discard_rest) {
            AudioEvent ignored;
            while (mixer_.poll_event(ignored)) {
            }
            break;
        }
    }
}

void AudioSystem::shutdown() {
    for (auto& [entity, runtime] : runtime_) {
        (void)entity;
        runtime.stream.reset();
        runtime.playing = false;
        runtime.voice = kInvalidAudioVoice;
    }
    runtime_.clear();

    // Deterministic teardown of the opt-in registry. Drop snapshots that have
    // not been delivered yet and discard the mixer's queued events: otherwise a
    // restarted device would drain a stale VoiceEnded and fire a second
    // completion for the same request. Gated on the opt-in so the off path is
    // exactly the pre-port behavior.
    const bool had_opt_in = !completion_registry_.empty() || !pending_completions_.empty();
    pending_completions_.clear();
    completion_registry_.clear();
    if (had_opt_in) {
        AudioEvent ignored;
        while (mixer_.poll_event(ignored)) {
        }
    }
}

void register_audio_system(Scene& scene, AudioSystem& system) {
    SystemDesc desc;
    desc.name = "AudioSystem";
    desc.stage = SystemStage::PostPhysics;
    desc.access.read<TransformComponent, AudioListenerComponent, AudioReverbZoneComponent,
                     RigidBodyComponent>()
        .write<AudioSourceComponent>();
    desc.run = [&system](SystemContext& context) { system.update(context.scene); };
    desc.has_work = [] { return true; };
    scene.scheduler().add_system(std::move(desc));
}

} // namespace whale
