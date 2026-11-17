#pragma once

#include "whale/core/Config.h"
#include "whale/net/ForcedResimScheduler.h"
#include "whale/net/NetMovement.h"
#include "whale/physics/PhysicsTypes.h"
#include "whale/physics/PhysicsWorld.h"

#include <deque>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace whale::net {

// ---------------------------------------------------------------------------
// Motion boundary
//
// Prediction and authority must run the same movement math. The wire layer
// only knows this interface; the Jolt-backed implementation below calls
// PhysicsWorld::update_character once per command. Tests can substitute a
// purely synthetic motor, but the integration test uses Jolt because the M18
// gate is about the real character path.
// ---------------------------------------------------------------------------
class IPredictedMotor {
public:
    virtual ~IPredictedMotor() = default;

    // Advance exactly one command's worth of fixed steps.
    virtual void apply(const MoveCommand& command) = 0;

    [[nodiscard]] virtual physics::CharacterState state() const = 0;

    // Teleport the motor to an authoritative state (position, velocity, and
    // ground flags) before replaying pending commands.
    virtual void restore(const physics::CharacterState& state) = 0;

    [[nodiscard]] virtual f32 fixed_dt() const = 0;
};

class JoltPredictedMotor final : public IPredictedMotor {
public:
    JoltPredictedMotor(physics::PhysicsWorld& world, physics::CharacterHandle character,
                       f32 max_speed = 6.0f, f32 fixed_dt = 1.0f / 60.0f);

    void apply(const MoveCommand& command) override;
    [[nodiscard]] physics::CharacterState state() const override;
    void restore(const physics::CharacterState& state) override;
    [[nodiscard]] f32 fixed_dt() const override { return fixed_dt_; }

    [[nodiscard]] physics::CharacterHandle character() const noexcept { return character_; }
    void set_max_speed(f32 max_speed) noexcept { max_speed_ = max_speed; }

private:
    physics::PhysicsWorld& world_;
    physics::CharacterHandle character_;
    f32 max_speed_ = 6.0f;
    f32 fixed_dt_ = 1.0f / 60.0f;
    physics::CharacterState state_{};
};

// ---------------------------------------------------------------------------
// Client
// ---------------------------------------------------------------------------
struct PredictionConfig {
    // Snap thresholds from the M18 spec: 2 cm of translation or 0.5 degrees.
    f32 snap_position_m = 0.02f;
    f32 snap_angle_deg = 0.5f;

    // Visual offset is reduced to 1% over this window. Corrections at or above
    // max_smoothing_distance_m are teleports and are presented immediately.
    f32 smoothing_time_s = 0.1f;
    f32 max_smoothing_distance_m = 2.0f;

    u32 pending_limit = 64;
    u32 redundancy = 16;

    MoveConfig movement{};
};

struct PredictionClientStats {
    u64 commands_recorded = 0;
    u64 acks_accepted = 0;
    u64 acks_within_tolerance = 0;
    u64 corrections = 0;
    u64 duplicate_acks = 0;
    u64 stale_acks = 0;
    u64 unknown_sequence_acks = 0;
    u64 dropped_moves = 0;
    f32 last_error_m = 0.0f;
    f32 max_error_m = 0.0f;
    f32 last_angle_error_deg = 0.0f;
    f32 visual_offset_m = 0.0f;

    // Opt-in unconfirmed-replay telemetry. Every counter stays zero on the
    // default seq-only path.
    u64 replay_applications = 0;
    u64 replay_reuses = 0;
    u64 replay_retirements = 0;
    u64 late_action_retirements = 0;
    u64 state_frame_settles = 0;

    // Opt-in forced-resimulation telemetry,

    // simulate_corrections = true.
    u64 forced_resims = 0;           // scheduled frames that rewound + replayed
    u64 forced_resim_settled = 0;    // replays retired by a forced resim
    u64 forced_resim_deferred = 0;   // scheduled frames with nothing to replay

    // Opt-in timed-out correction landing telemetry,

    // enable_timeout_landing is called with enabled = true and
    // wait_for_capture = true.
    u64 timeout_deferred = 0;        // corrections with no capture able to serve them
    u64 timeout_landings = 0;        // landings performed, including live-slot ones
    u64 timeout_live_landings = 0;   // subset of timeout_landings with no resim
};

enum class ReconcileResult : u8 {
    Accepted = 0,
    Snapped,
    Duplicate,
    Stale,
    UnknownSequence,
};

struct PendingMove {
    MoveCommand command{};
    physics::CharacterState after{};


    // replay_unconfirmed keeps an unconfirmed action re-applying in every
    // resimulation that starts before its frame; action_id (0 = none) lets a
    // late confirmation retire exactly this action. last_replay_seq records the
    // frame on which the replay last applied so a second resim of that SAME
    // frame reuses the cached result instead of stacking another application.
    bool replay_unconfirmed = false;
    u64 action_id = 0;
    u32 last_replay_seq = 0;
};

// ---------------------------------------------------------------------------
// Opt-in timed-out correction landing,

// client's current frame cannot be applied where it was asked: its target frame
// may already be outside the pending ring. These rules decide whether it lands
// in history (rewind + resim) or in the live slot (immediate, no resim).
// Nothing here runs until the config is opted in.
// ---------------------------------------------------------------------------
struct TimeoutLandingConfig {
    // Master switch. Off by default; every counter and all behavior are inert
    // while false, exactly as on the pre-feature path.
    bool enabled = false;

    // When false, the earlier/v1 landing is kept for A/B comparison: the new
    // poll is inert and the caller's existing correction path stays in charge.
    bool wait_for_capture = true;
};

// One timed-out correction. Frames are plain u32 counters that share the
// pending ring's seq numbering (one recorded command per simulated frame).
struct TimeoutCorrection {
    // Frame below the live slot where the correction was asked. A correction
    // asked there must wait for a capture strictly past this baseline.
    u32 baseline_frame = 0;

    // Newest frame the correction covers. Coverage reaching the live head uses
    // the head capture and resims that frame; coverage below the head rewinds
    // to the landing capture and replays the moves after it.
    u32 coverage_head_frame = 0;

    // Authoritative pose to land. It is the rewind base at the landing frame;
    // for head coverage the head command is re-applied on top of it.
    physics::CharacterState state{};

    // Set when the source's last predicted write has left the history ring.
    // Such a correction has no capture to rewind to and lands live.
    bool last_write_left_history = false;
};

class PredictionClient {
public:
    explicit PredictionClient(const PredictionConfig& config = {});

    PredictionClient(const PredictionClient&) = delete;
    PredictionClient& operator=(const PredictionClient&) = delete;
    PredictionClient(PredictionClient&&) = default;
    PredictionClient& operator=(PredictionClient&&) = default;

    // Quantize, simulate locally, and retain the result until acknowledged.
    // Returns nullopt when the input is non-finite or destructively invalid.
    [[nodiscard]] std::optional<MoveCommand> record_input(IPredictedMotor& motor,
                                                          const MoveInput& input);

    // Opt-in variant: a non-zero `action_id` makes the action confirmable by id
    // and `replay_unconfirmed` marks it for re-application across resims until
    // it is confirmed or settled. Both default to the legacy seq-only path.
    [[nodiscard]] std::optional<MoveCommand> record_input(IPredictedMotor& motor,
                                                          const MoveInput& input,
                                                          u64 action_id,
                                                          bool replay_unconfirmed);

    // Opt-in forced resimulation, in Whale
    // style). Latency alone never enables: `config.simulate_corrections` is the
    // only switch. The default path is untouched while this is off.
    void enable_forced_resim(const ForcedResimConfig& config = {});
    void disable_forced_resim() noexcept;
    // Signals a rewind restart to the scheduler: the next valid poll fires once
    // and re-bases timing (new generation).
    void note_forced_resim_restart() noexcept;
    [[nodiscard]] bool forced_resim_enabled() const noexcept;
    [[nodiscard]] const ForcedResimScheduler& forced_resim() const noexcept { return forced_resim_; }

    // On a scheduled frame the motor is rewound to the predicted state at the
    // rewind target and unconfirmed predictions are replayed through the shared
    // replay_pending path; last_replay_seq reuse prevents double-application.
    // Returns true when a resim was actually performed.
    bool poll_forced_resim(IPredictedMotor& motor, u32 current_frame, f32 step_seconds,
                           u32 dispatch_gap_steps);
    // Convenience overload using the motor last seen by record_input.
    bool poll_forced_resim(u32 current_frame, f32 step_seconds, u32 dispatch_gap_steps);

    // Opt-in timed-out correction landing,
    // ). `config.enabled` is the only switch; latency or the mere
    // presence of corrections never enables it. With wait_for_capture = false
    // the poll is inert, preserving the earlier/v1 landing for comparison.
    void enable_timeout_landing(const TimeoutLandingConfig& config = {});
    void disable_timeout_landing() noexcept;
    [[nodiscard]] bool timeout_landing_enabled() const noexcept;
    [[nodiscard]] const TimeoutLandingConfig& timeout_landing_config() const noexcept {
        return timeout_landing_;
    }

    // Resolves the supplied timed-out corrections for this frame. Returns true
    // when at least one correction landed. Deferred corrections change no
    // motor state, presentation, or replay bookkeeping. Deterministic: the
    // decision depends only on `current_frame`, the pending ring, and the
    // corrections passed in.
    [[nodiscard]] bool poll_timeout_landings(
        IPredictedMotor& motor, u32 current_frame,
        std::span<const TimeoutCorrection> corrections);

    // Apply an authoritative state. When the stored prediction at `ack.seq` is
    // outside the snap threshold the motor is rewound and every pending move is
    // replayed; otherwise only the pending ring is trimmed.
    [[nodiscard]] ReconcileResult receive_ack(IPredictedMotor& motor, const MoveAck& ack);

    // Decay the presentation offset by fixed_dt. Call once per rendered frame.
    void update_presentation(f32 frame_dt);

    // Oldest unacknowledged commands, in sequence order, capped at
    // `redundancy`. Sending the oldest window lets the authority fill its
    // sequence gap; sending only the newest window can leave a permanent hole
    // when the pending ring grows past the redundancy cap.
    [[nodiscard]] std::vector<MoveCommand> commands_for_redundancy() const;

    [[nodiscard]] physics::CharacterState state() const noexcept { return state_; }
    [[nodiscard]] Vec3 present_position() const noexcept { return state_.position + visual_offset_; }
    [[nodiscard]] f32 present_yaw_deg() const noexcept;
    [[nodiscard]] Vec3 visual_offset() const noexcept { return visual_offset_; }
    [[nodiscard]] f32 visual_yaw_offset_deg() const noexcept { return visual_yaw_offset_deg_; }

    [[nodiscard]] u32 next_seq() const noexcept { return next_seq_; }
    [[nodiscard]] u32 last_acked_seq() const noexcept { return last_acked_seq_; }
    [[nodiscard]] u32 last_reset_seq() const noexcept { return last_reset_seq_; }
    [[nodiscard]] usize pending_count() const noexcept { return pending_.size(); }
    [[nodiscard]] const std::deque<PendingMove>& pending() const noexcept { return pending_; }
    [[nodiscard]] const PredictionClientStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const PredictionConfig& config() const noexcept { return config_; }

    // Opt-in replay introspection (empty on the default seq-only path).
    [[nodiscard]] u32 active_replay_count() const noexcept {
        return static_cast<u32>(active_replays_.size());
    }
    [[nodiscard]] bool has_active_replay(u64 action_id) const noexcept;

    // Test/introspection helper: predicted state captured for a sequence that
    // is still pending.
    [[nodiscard]] const physics::CharacterState* predicted_at(u32 seq) const;

    void reset();

private:
    void trim_through(u32 seq);
    void apply_smoothing(const Vec3& old_position, const physics::CharacterState& corrected);

    // Opt-in replay machinery.
    void replay_pending(IPredictedMotor& motor, std::deque<PendingMove>::iterator first, u32 frame);
    void retire_replay_at(u32 seq, bool by_action);
    void retire_replay_by_action(u64 action_id);
    void settle_replays(u32 state_seq, bool forced = false);

    // Opt-in timed-out landing internals,
    // ). They are only reached from poll_timeout_landings.
    [[nodiscard]] bool land_timeout_correction(IPredictedMotor& motor, u32 current_frame,
                                               const TimeoutCorrection& correction);
    void land_timeout_live(IPredictedMotor& motor, const physics::CharacterState& corrected);

    struct ActiveReplay {
        u32 seq = 0;
        u64 action_id = 0;
    };

    PredictionConfig config_{};
    std::deque<PendingMove> pending_{};
    physics::CharacterState state_{};
    Vec3 visual_offset_{};
    f32 visual_yaw_offset_deg_ = 0.0f;
    u32 next_seq_ = 1;
    u32 last_acked_seq_ = 0;
    u32 last_reset_seq_ = 0;
    bool have_reset_ = false;
    PredictionClientStats stats_{};
    std::vector<ActiveReplay> active_replays_{};
    u32 latest_state_seq_ = 0;

    // Opt-in forced-resimulation state.
    ForcedResimScheduler forced_resim_{};
    IPredictedMotor* forced_resim_motor_ = nullptr; // cached by record_input
    // Base state to rewind to when the rewind target predates the pending ring.
    physics::CharacterState last_authoritative_state_{};

    // Opt-in timed-out landing state.
    TimeoutLandingConfig timeout_landing_{};
};

// ---------------------------------------------------------------------------
// Server
// ---------------------------------------------------------------------------
struct PredictionServerConfig {
    f32 max_speed = 6.0f;
    f32 fixed_dt = 1.0f / 60.0f;
    u8 max_dt_ticks = 4;

    // Commands may arrive in a burst after packet loss. The server catches up
    // at bounded speed instead of consuming an unbounded queue in one tick.
    u32 max_commands_per_tick = 2;
    u32 target_backlog = 2;
    u32 queue_limit = 64;
    f32 command_budget_per_second = 90.0f;
    f32 command_burst = 6.0f;

    MoveConfig movement() const {
        MoveConfig config;
        config.max_speed = max_speed;
        config.fixed_dt = fixed_dt;
        config.max_dt_ticks = max_dt_ticks;
        return config;
    }
};

struct PredictionServerStats {
    u64 bundles_received = 0;
    u64 bundles_malformed = 0;
    u64 commands_received = 0;
    u64 commands_accepted = 0;
    u64 duplicate_commands = 0;
    u64 rejected_commands = 0;
    u64 rejected_jumps = 0;
    u64 rate_limited_bundles = 0;
    u64 gap_skips = 0;
    u32 max_queue_depth = 0;
    MoveRejectReason last_reject = MoveRejectReason::None;

    // Opt-in server late-proposal telemetry (zero on the legacy path).
    u64 late_proposals_deferred = 0;
};

class PredictionServer {
public:
    explicit PredictionServer(const PredictionServerConfig& config = {});

    PredictionServer(const PredictionServer&) = delete;
    PredictionServer& operator=(const PredictionServer&) = delete;

    // Registers the one entity this player is allowed to drive and seeds the
    // acknowledgement state that the client reconciles against.
    [[nodiscard]] bool add_player(u32 player_id, const physics::CharacterState& initial_state,
                                  u64 now_us);
    void remove_player(u32 player_id);
    [[nodiscard]] bool has_player(u32 player_id) const;

    // Decodes and queues one redundancy bundle. Per-command duplicates are
    // ignored; malformed payloads, unknown players, and out-of-window sequence
    // numbers are rejected and counted.
    [[nodiscard]] MoveRejectReason receive_bundle(u32 player_id, std::span<const u8> payload,
                                                  u64 now_us);

    // Opt-in counterpart that decodes per-action metadata. A confirmation for a
    // frame the authority already simulated is deferred to the next simulated
    // frame (its seq is rewritten) instead of being dropped as a duplicate.
    [[nodiscard]] MoveRejectReason receive_bundle_extended(u32 player_id,
                                                           std::span<const u8> payload,
                                                           u64 now_us);

    // Applies queued commands for this player in sequence order and captures
    // the authoritative state after each one. Returns the number applied.
    u32 step(u32 player_id, IPredictedMotor& motor, u64 now_us);

    // Encodes the newest applied command and its state. `now_us` is the
    // simulation clock; it is echoed for the client's clock estimator.
    [[nodiscard]] std::vector<u8> build_ack(u32 player_id, u64 server_time_us);

    // Opt-in ack carrying the action id of the last applied proposal. Emits
    // byte-identical output to build_ack when no action id is pending.
    [[nodiscard]] std::vector<u8> build_ack_extended(u32 player_id, u64 server_time_us);

    // Records a forced authority state (teleport, respawn, admin correction)
    // that is not the result of a client command. The caller must also teleport
    // the motor it owns. Acks repeat the reset flag until the next command is
    // processed so a lost ack cannot hide the teleport.
    void force_state(u32 player_id, const physics::CharacterState& state);

    [[nodiscard]] u32 acked_seq(u32 player_id) const;
    [[nodiscard]] u32 queued(u32 player_id) const;
    [[nodiscard]] const physics::CharacterState* ack_state(u32 player_id) const;
    [[nodiscard]] MoveRejectReason last_reject(u32 player_id) const;

    [[nodiscard]] const PredictionServerStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const PredictionServerConfig& config() const noexcept { return config_; }

private:
    struct PlayerChannel {
        std::map<u32, MoveCommand> queue;
        u32 last_processed = 0;
        u32 ack_seq = 0;
        physics::CharacterState ack_state{};
        bool ack_reset = false;
        u32 reset_until_seq = 0;
        f32 step_budget = 0.0f;
        f32 receive_budget = 0.0f;
        u64 last_step_us = 0;
        u64 last_receive_us = 0;
        bool initialized = false;
        u64 rate_limited = 0;
        // Opt-in action ids keyed by the seq they were queued under.
        std::map<u32, u64> action_ids{};
        u64 ack_action_id = 0;
    };

    [[nodiscard]] PlayerChannel* channel(u32 player_id);
    [[nodiscard]] const PlayerChannel* channel(u32 player_id) const;
    void refill(PlayerChannel& channel, u64 now_us);
    void reject(MoveRejectReason reason);
    MoveRejectReason accept_commands(u32 player_id, std::vector<MoveCommand>& commands,
                                     u64 now_us);

    PredictionServerConfig config_{};
    std::map<u32, PlayerChannel> players_{};
    PredictionServerStats stats_{};
};

} // namespace whale::net
