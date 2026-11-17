#pragma once

#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/net/NetBandwidth.h"
#include "whale/net/NetBitStream.h"
#include "whale/net/NetConfig.h"
#include "whale/net/NetDirtySlots.h"
#include "whale/net/NetDormancy.h"
#include "whale/net/NetInterest.h"
#include "whale/net/NetPriority.h"
#include "whale/net/NetSendRate.h"
#include "whale/net/NetTypes.h"

#include <array>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace whale::net {

inline constexpr f32 kPositionQuantum = 1.0f / 1024.0f;
inline constexpr f32 kRotationQuantum = 1.0f / 32767.0f;
inline constexpr f32 kVelocityQuantum = 1.0f / 256.0f;
inline constexpr f32 kHealthQuantum = 1.0f / 65535.0f;

namespace detail {

// Quantized wire form. Comparing these values (never floats) is what prevents
// last-bit float drift from producing endless corrections.
struct QuantizedEntity {
    i32 position[3] = {0, 0, 0};
    i16 rotation[4] = {0, 0, 0, 32767};
    i32 scale[3] = {1024, 1024, 1024};
    i16 velocity[3] = {0, 0, 0}; // 1/256 m/s
    u16 health = 65535;          // 0..65535 maps to 0..1
    u8 state = 0;                // gameplay state machine / animation state
    u32 user_state = 0;

    friend bool operator==(const QuantizedEntity& lhs, const QuantizedEntity& rhs) {
        for (u32 index = 0; index < 3; ++index) {
            if (lhs.position[index] != rhs.position[index] || lhs.scale[index] != rhs.scale[index] ||
                lhs.velocity[index] != rhs.velocity[index]) {
                return false;
            }
        }
        for (u32 index = 0; index < 4; ++index) {
            if (lhs.rotation[index] != rhs.rotation[index]) {
                return false;
            }
        }
        return lhs.health == rhs.health && lhs.state == rhs.state && lhs.user_state == rhs.user_state;
    }
};

} // namespace detail

// The N0 replication payload is a fixed game-facing record. Components and a
// schema-driven field table land in N2; the wire identity is already NetId.
struct NetEntityState {
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};
    Vec3 velocity{};
    f32 health = 1.0f; // clamped to [0, 1] on encode
    u8 state = 0;      // gameplay/ability state; user_state carries the wider word
    u32 archetype = 0;
    u32 owner = 0;
    u32 user_state = 0;
};

struct ReplicatedEntity {
    NetId id{};
    NetEntityState state{};
};

// Monotonic per-session allocator: slots are never reused until the 20-bit
// space wraps, at which point the generation advances.
class NetIdAllocator {
public:
    [[nodiscard]] NetId allocate();
    [[nodiscard]] u32 allocated_count() const noexcept { return allocated_; }

private:
    u32 next_slot_ = 1;
    u32 generation_ = 1;
    u32 allocated_ = 0;
};

enum class EntityDeltaField : u8 {
    None = 0,
    Position = 1u << 0,
    Rotation = 1u << 1,
    Scale = 1u << 2,
    UserState = 1u << 3,
    Velocity = 1u << 4,
    Health = 1u << 5,
    State = 1u << 6,
};

inline constexpr u8 kAllEntityDeltaFields =
    static_cast<u8>(EntityDeltaField::Position) | static_cast<u8>(EntityDeltaField::Rotation) |
    static_cast<u8>(EntityDeltaField::Scale) | static_cast<u8>(EntityDeltaField::UserState) |
    static_cast<u8>(EntityDeltaField::Velocity) | static_cast<u8>(EntityDeltaField::Health) |
    static_cast<u8>(EntityDeltaField::State);

// Team interest is caller-provided: the server never infers teams from the
// archetype or owner. Entities with team 0 are neutral and remain visible in
// every mode; owned and always-relevant entities always bypass the filter.
enum class TeamRelevance : u8 {
    All = 0,
    SameTeam,
    DifferentTeam,
};

// Priority ordering is primary; the round-robin cursor rotates entities with an
// equal priority score so a tied group cannot starve behind a fixed NetId order.
struct ReplicationScheduleSettings {
    bool round_robin = true;
 // Rotate the tied head by this many positions per snapshot. Values below one
 // are treated as one.
    u32 round_robin_step = 1;
};

// Server-side per-client baseline and dirty tracking. Snapshot deltas are
// always computed against the newest tick this client *acknowledged*, never the
// last tick sent, so one lost snapshot self-heals on the next build.
class ReplicationServer {
public:
    explicit ReplicationServer(u32 schema_hash = 0, usize max_payload = kDefaultSnapshotPayload);

    [[nodiscard]] NetId spawn(const NetEntityState& state);
    [[nodiscard]] bool update(NetId id, const NetEntityState& state);
    [[nodiscard]] bool despawn(NetId id);
    void mark_dirty(NetId id);

 // ---- opt-in slot dirty collection --------------------
 //
 // Default off: no slots
 // are assigned, no marks are posted, and dirty_/snapshot sizing are
 // byte-for-byte unchanged. When on, marks are collected once per client
 // before the existing global dirty union; the union itself is untouched.
 // The full the reference mailbox/inbox, transaction replay and multi-owner push-model
 // semantics are NOT ported: only the generation-safe per-client collect
 // subset lives here.
    void set_slot_dirty_tracking(bool enabled) noexcept { slot_tracking_ = enabled; }
    [[nodiscard]] bool slot_dirty_tracking() const noexcept { return slot_tracking_; }
    [[nodiscard]] u64 stale_mark_rejections() const noexcept;
    [[nodiscard]] u64 locked_mark_rejections() const noexcept;
    [[nodiscard]] u64 collected_marks() const noexcept;
    [[nodiscard]] u64 lost_marks() const noexcept;

    [[nodiscard]] bool contains(NetId id) const;
    [[nodiscard]] const NetEntityState* find(NetId id) const;
    [[nodiscard]] usize entity_count() const noexcept { return entities_.size(); }

    void add_client(u32 client_id);
    void remove_client(u32 client_id);
    [[nodiscard]] bool has_client(u32 client_id) const;
    [[nodiscard]] u32 acked_tick(u32 client_id) const;
    [[nodiscard]] u32 baseline_entity_count(u32 client_id, u32 tick) const;

 // Encodes at most one snapshot per returned chunk. Records are never split
 // across chunks. An empty snapshot is still sent so acks can advance.
    [[nodiscard]] std::vector<std::vector<u8>> build_snapshot(u32 client_id, u32 tick);
    void acknowledge(u32 client_id, u32 tick);

    [[nodiscard]] u32 schema_hash() const noexcept { return schema_hash_; }

 // ---- N2: interest, priority, dormancy, bandwidth ----------------------
 //
 // Defaults reproduce the N0 behaviour exactly: no viewpoint filters, every
 // entity awake, unlimited bandwidth. A session opts into N2 by configuring
 // interest and a byte budget.

    void configure_interest(const InterestSettings& settings);
 // Line-of-sight screening for the interest query. The probe is a lambda over
 // the caller's world (engine/net has no physics dependency). Passed through to
 // `InterestGrid::query` verbatim; a null probe keeps the exact current
 // behaviour.
    void set_interest_occlusion(InterestOcclusion occlusion);
 // v2: caller-supplied potentially-visible set. Returning false removes the
 // entity before distance/team/occlusion work; a null set keeps v1 behavior.
 // Useful for a portal/PVS system owned by the scene layer.
    using InterestPvs = std::function<bool(NetId)>;
    void set_client_pvs(u32 client_id, InterestPvs pvs);
    [[nodiscard]] bool has_client_pvs(u32 client_id) const;
 // Per-client send-rate LOD. Enabled and disabled per session so an existing
 // deployment keeps byte-for-byte output until it opts in.
    void set_send_rate(const SendRateSettings& settings);
    [[nodiscard]] const SendRateSettings& send_rate_settings() const noexcept { return send_rate_; }
    [[nodiscard]] const InterestSettings& interest_settings() const noexcept { return interest_; }
 // A viewpoint is normally the client's owned character. Without one, no
 // distance or cone culling is applied (used by the N0 tests).
 // v2: per-client interest radius scale, clamped to [0.1, 4]. Affects only
 // that client's distance culling (both the query and the single-entity gate).
    bool set_client_interest_scale(u32 client_id, f32 scale);
    [[nodiscard]] f32 client_interest_scale(u32 client_id) const;
    void set_client_viewpoint(u32 client_id, Vec3 position, Vec3 forward = Vec3(0.0f, 0.0f, 1.0f));
    void clear_client_viewpoint(u32 client_id);
    [[nodiscard]] bool has_client_viewpoint(u32 client_id) const;
 // Maps a connection id to the player id stored in NetEntityState::owner.
    void set_client_player(u32 client_id, u32 player_id);

    void set_always_relevant(NetId id, bool value);
    void set_hidden(NetId id, bool value);
    [[nodiscard]] bool is_hidden(NetId id) const;
    void set_gameplay_priority(NetId id, i32 value);
    void set_priority_weights(const PriorityWeights& weights);
    void set_bandwidth_budget(BandwidthSettings settings);

 // ---- distribution-state bandwidth port ----------------------------
 // Gameplay is the default
 // so existing sessions keep the full nominal budget. IdleGameplay selects
 // BandwidthSettings::idle_proportion when that value is finite and >= 0.
 // State and the recomputed cap live on this server instance only, so two
 // ReplicationServer objects are isolated from each other.
    enum class DistributionState : u8 { Gameplay = 0, IdleGameplay = 1 };
    void set_distribution_gameplay_state(DistributionState state);
    [[nodiscard]] DistributionState distribution_gameplay_state() const noexcept {
        return distribution_state_;
    }
 // Effective bytes_per_second after the active proportion was applied.
    [[nodiscard]] u32 applied_bandwidth_cap() const noexcept { return applied_cap_; }

 // Pass-through to the existing BandwidthBudget observer. Reused so the
 // recomputed allotment reaches clients without any new wire message.
    using EnforcementObserver = BandwidthBudget::EnforcementObserver;
    void set_bandwidth_enforcement_observer(EnforcementObserver observer, void* user = nullptr) noexcept {
        bandwidth_.set_enforcement_observer(observer, user);
    }
    [[nodiscard]] EnforcementObserver bandwidth_enforcement_observer() const noexcept {
        return bandwidth_.enforcement_observer();
    }

 // Caller-provided team interest. set_client_team maps a connection to a
 // team id; set_entity_team maps a NetId. The default All mode accepts every
 // entity, so existing sessions are unchanged until they opt in.
    void set_team_relevance(TeamRelevance mode);
    [[nodiscard]] TeamRelevance team_relevance() const noexcept { return team_relevance_; }
    void set_client_team(u32 client_id, u32 team_id);
    void set_entity_team(NetId id, u32 team_id);

 // Priority + round-robin scheduling. The default rotates equal-priority
 // candidates by one position per snapshot.
    void set_schedule_settings(const ReplicationScheduleSettings& settings);
    [[nodiscard]] const ReplicationScheduleSettings& schedule_settings() const noexcept { return schedule_; }
    [[nodiscard]] const BandwidthSettings& bandwidth_settings() const noexcept {
        return bandwidth_.settings();
    }
 // Applies dormancy transitions and rebuilds the shared XZ grid. Call once
 // per simulation tick before building any client's snapshot.
    void begin_tick(u32 tick);

    void set_dormant(NetId id, bool dormant, u32 tick = 0);
    void set_physics_sleeping(NetId id, bool sleeping, u32 tick = 0);
    void set_gameplay_active(NetId id, bool active, u32 tick = 0);
    [[nodiscard]] DormancyState dormancy_state(NetId id) const;

 // Reliable wake retry: returns one payload per call while clients have not
 // acked. Send on lane 0. A client that never knew the entity gets no wake;
 // it will receive a spawn once relevant.
    [[nodiscard]] std::vector<std::vector<u8>> build_wake_messages(u32 client_id, u32 tick);
    void acknowledge_wake(u32 client_id, NetId id);
    [[nodiscard]] bool client_knows(u32 client_id, NetId id) const;

 // Relevancy output for one client, exposed for tests and diagnostics.
    [[nodiscard]] std::vector<NetId> relevant_entities(u32 client_id) const;
 // Records actually selected into the most recent snapshot, in priority
 // selection order (before the ascending-NetId wire sort). This is the
 // deterministic drop/rotation trace used by the scheduling tests.
    [[nodiscard]] std::vector<NetId> last_sent_ids(u32 client_id) const;
    [[nodiscard]] u32 last_sent_record_count(u32 client_id) const;
    [[nodiscard]] u32 bytes_sent_this_tick(u32 client_id) const;
    [[nodiscard]] u64 bytes_sent_total(u32 client_id) const;
 // How the last snapshot's candidates landed after the send-rate gate: bucket
 // counts and how many updates were suppressed because their turn had not come.
    [[nodiscard]] SendRateCounters send_rate_counters(u32 client_id) const;
    [[nodiscard]] const DormancyTracker& dormancy() const noexcept { return dormancy_; }

private:
    using QuantizedEntity = detail::QuantizedEntity;

    struct SnapshotRecord {
        NetId id{};
        u8 kind = 0; // 0 = spawn, 1 = update, 2 = despawn
        u8 mask = 0;
        NetEntityState state{};
        QuantizedEntity quantized{};
    };

    struct ClientState {
        u32 acked_tick = 0xFFFFFFFFu;
        std::set<NetId> dirty;
        std::array<std::map<NetId, QuantizedEntity>, kBaselineRingSize> ring;
        std::array<u32, kBaselineRingSize> ring_tick{};

 // N2 per-client view and scheduling state.
        std::set<NetId> known;
        std::map<NetId, u32> last_sent_tick;
        std::map<NetId, u32> full_sent_tick;
 // Spawn-only identity fields. An update record cannot carry them, so a
 // change forces a fresh spawn record for that client.
        std::map<NetId, u32> sent_archetype;
        std::map<NetId, u32> sent_owner;
        Vec3 viewpoint{};
        Vec3 forward{0.0f, 0.0f, 1.0f};
        bool has_viewpoint = false;
        u32 player_id = 0;
        u32 team_id = 0;
        u32 round_robin_cursor = 0;
        u32 bytes_this_tick = 0;
        u64 bytes_total = 0;
        u32 last_record_count = 0;
        std::vector<NetId> last_sent_ids;
        u32 last_build_tick = 0xFFFFFFFFu;
        SendRateCounters send_rate_counters{};
 // Per-client multiplier on the interest radius. 1.0 keeps the session's
 // shared radius; a smaller value gives a per-view LOD without changing
 // the settings used by other clients.
        f32 interest_scale = 1.0f;
        InterestPvs pvs{};
    };

    [[nodiscard]] const std::map<NetId, QuantizedEntity>* baseline_for(const ClientState& client) const;
    void store_baseline(ClientState& client, u32 tick, std::span<const SnapshotRecord> sent = {});
    void recompute_dirty(ClientState& client);

    [[nodiscard]] InterestView view_for(const ClientState& client) const;
    [[nodiscard]] bool team_relevant(const ClientState& client, NetId id) const;
    [[nodiscard]] bool entity_relevant(const ClientState& client, NetId id,
                                       const NetEntityState& state) const;
    [[nodiscard]] std::vector<NetId> gather_relevant(const ClientState& client) const;
    void wake_entity(NetId id, u32 tick);

 // port: recompute the incoming cap from the active
 // distribution state and push the new allotment through configure().
    void apply_bandwidth_cap();

    std::map<NetId, NetEntityState> entities_;
    std::set<NetId> dirty_;

 // path never allocates a slot, posts a mark, or changes snapshot sizing.
    NetDirtySlots dirty_slots_;
    bool slot_tracking_ = false;
    std::map<u32, ClientState> clients_;
    NetIdAllocator allocator_;
    u32 schema_hash_ = 0;
    usize max_payload_ = kDefaultSnapshotPayload;

 // N2 state. Interest grid is rebuilt once per tick; hidden/always metadata
 // is sparse so the common case stays cheap.
    InterestSettings interest_{};
    InterestGrid interest_grid_;
    InterestOcclusion interest_occlusion_;
    SendRateSettings send_rate_{};
    std::map<NetId, bool> hidden_;
    std::map<NetId, bool> always_relevant_;
    std::map<NetId, i32> gameplay_priority_;
    std::map<NetId, u32> entity_team_;
    TeamRelevance team_relevance_ = TeamRelevance::All;
    ReplicationScheduleSettings schedule_{};
    DormancyTracker dormancy_;
    PriorityWeights weights_{};
    BandwidthBudget bandwidth_{};

 // port state. Kept on the server instance (not global)
 // so per-client sessions cannot leak proportions into one another. Whale
 // is single-threaded, so the state-change latch is a plain bool: no atomics
 // or critical section are needed.
    BandwidthSettings bandwidth_settings_{};
    DistributionState distribution_state_ = DistributionState::Gameplay;
    bool distribution_state_changed_ = false;
    u32 applied_cap_ = 0;
    bool grid_dirty_ = true;
};

// Client-side chunk assembly and apply. Structural changes are applied directly
// in N0; the CommandBuffer bridge lands with scene-bound replication in N2.
class ReplicationClient {
public:
    explicit ReplicationClient(u32 schema_hash = 0);

 // Returns true when this call completed and applied a snapshot. `ack_tick`
 // is the tick to send back to the server.
    [[nodiscard]] bool receive_snapshot(std::span<const u8> payload, u32& ack_tick);

    [[nodiscard]] const NetEntityState* find(NetId id) const;
    [[nodiscard]] const ReplicatedEntity* find_replicated(NetId id) const;
    [[nodiscard]] std::vector<ReplicatedEntity> entities() const;
    [[nodiscard]] usize entity_count() const noexcept { return entities_.size(); }
    [[nodiscard]] u32 last_applied_tick() const noexcept { return last_applied_tick_; }
    [[nodiscard]] u64 snapshots_applied() const noexcept { return snapshots_applied_; }
    [[nodiscard]] u64 snapshots_rejected() const noexcept { return snapshots_rejected_; }
 // Consecutive stale/out-of-window snapshots counted once per tick (not per chunk).
    [[nodiscard]] u32 stale_rejections() const noexcept { return stale_rejections_; }
    [[nodiscard]] u64 unknown_entities() const noexcept { return unknown_entities_; }
    [[nodiscard]] u64 bytes_applied() const noexcept { return bytes_applied_; }

    void reset();

private:
    struct PendingSnapshot {
        u32 baseline_tick = 0;
        u16 chunk_count = 0;
        std::vector<u8> received;
        std::vector<std::vector<u8>> chunks;
    };

 // Atomic snapshot apply without copying the whole entity map. Each mutation
 // records the previous value of just the record it touches; a failed chunk
 // is undone by replaying this log in reverse.
    struct EntityUndo {
        NetId id{};
        bool existed = false;
        ReplicatedEntity previous{};
    };

    void record_undo(NetId id);
    void revert_snapshot();
    bool apply_chunk(std::span<const u8> chunk, u32 tick);

    std::map<NetId, ReplicatedEntity> entities_;
    std::vector<EntityUndo> undo_log_;
    std::map<u32, PendingSnapshot> pending_;
    u32 schema_hash_ = 0;
    u32 last_applied_tick_ = 0xFFFFFFFFu;
    u64 snapshots_applied_ = 0;
    u64 snapshots_rejected_ = 0;
    u64 unknown_entities_ = 0;
    u64 bytes_applied_ = 0;
 // Consecutive snapshots rejected because they were stale or outside the future
 // window. After kResyncRejections the next one is adopted as a fresh baseline.
    u32 stale_rejections_ = 0;
};

[[nodiscard]] std::vector<u8> encode_snapshot_ack(u32 tick);
[[nodiscard]] bool decode_snapshot_ack(std::span<const u8> payload, u32& tick);
[[nodiscard]] std::vector<u8> encode_resync_request(u32 last_applied_tick);
[[nodiscard]] bool decode_resync_request(std::span<const u8> payload, u32& last_applied_tick);

} // namespace whale::net
