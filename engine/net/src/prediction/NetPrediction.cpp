#include "whale/net/NetPrediction.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace whale::net {

namespace {

constexpr f32 kLnOnePercent = 4.605170185988092f;
constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kDegreesPerRadian = 180.0f / kPi;

[[nodiscard]] f32 clamp_dt(f32 frame_dt) {
    if (!std::isfinite(frame_dt) || frame_dt <= 0.0f) {
        return 0.0f;
    }
    return std::min(frame_dt, 0.25f);
}

// Yaw of a pure-Y rotation. Motors overwrite CharacterState::rotation with the
// command's yaw on both peers, so this is exact for the states we compare.
[[nodiscard]] f32 yaw_of(const Quat& rotation) {
    f32 yaw = 2.0f * std::atan2(rotation.y, rotation.w) * kDegreesPerRadian;
    while (yaw > 180.0f) {
        yaw -= 360.0f;
    }
    while (yaw < -180.0f) {
        yaw += 360.0f;
    }
    return yaw;
}

} // namespace

// ---------------------------------------------------------------------------
// Jolt motor
// ---------------------------------------------------------------------------
JoltPredictedMotor::JoltPredictedMotor(physics::PhysicsWorld& world,
                                       physics::CharacterHandle character, f32 max_speed,
                                       f32 fixed_dt)
    : world_(world),
      character_(character),
      max_speed_(max_speed),
      fixed_dt_(fixed_dt > 0.0f ? fixed_dt : 1.0f / 60.0f),
      state_(world.get_character_state(character)) {}

void JoltPredictedMotor::apply(const MoveCommand& command) {
    const Vec3 direction = move_direction(command);
    const Vec3 desired = direction * max_speed_;

    // A jump is only meaningful from the ground. Both peers apply the same
    // rule, so an airborne jump bit never produces divergent motion.
    const bool jump = (command.buttons & kMoveButtonJump) != 0u && state_.on_ground;
    const u8 dt_ticks = command.dt_ticks == 0u ? 1u : command.dt_ticks;

    world_.update_character(character_, fixed_dt_ * static_cast<f32>(dt_ticks), desired, jump);
    state_ = world_.get_character_state(character_);
    state_.rotation = command_rotation(command);
}

physics::CharacterState JoltPredictedMotor::state() const { return state_; }

void JoltPredictedMotor::restore(const physics::CharacterState& state) {
    world_.set_character_position(character_, state.position, state.rotation);
    world_.set_character_velocity(character_, state.linear_velocity);
    state_ = state;
    // Re-read so flags and normals reflect the refreshed contacts while the
    // quantized position and rotation remain the authority's values.
    physics::CharacterState refreshed = world_.get_character_state(character_);
    refreshed.rotation = state.rotation;
    state_ = refreshed;
}

// ---------------------------------------------------------------------------
// Client
// ---------------------------------------------------------------------------
PredictionClient::PredictionClient(const PredictionConfig& config) : config_(config) {
    if (config_.pending_limit == 0u) {
        config_.pending_limit = 1u;
    }
    if (config_.redundancy == 0u) {
        config_.redundancy = 1u;
    }
}

std::optional<MoveCommand> PredictionClient::record_input(IPredictedMotor& motor,
                                                          const MoveInput& input) {
    return record_input(motor, input, 0u, false);
}

std::optional<MoveCommand> PredictionClient::record_input(IPredictedMotor& motor,
                                                          const MoveInput& input, u64 action_id,
                                                          bool replay_unconfirmed) {
    // Cached for the no-motor poll_forced_resim overload. Harmless on the
    // default path; only used once forced resimulation is opted in.
    forced_resim_motor_ = &motor;
    const std::optional<MoveCommand> command =
        make_move_command(next_seq_, input, config_.movement);
    if (!command.has_value()) {
        return std::nullopt;
    }

    if (pending_.size() >= config_.pending_limit) {
        // The acknowledgement path has fallen more than a second behind. Drop
        // the oldest prediction; the eventual authoritative state will include
        // the server's version of it, which surfaces as a full correction.
        if (pending_.front().command.replay_unconfirmed) {
            retire_replay_at(pending_.front().command.seq, false);
        }
        pending_.pop_front();
        ++stats_.dropped_moves;
    }

    MoveCommand stored = *command;
    stored.action_id = action_id;
    stored.replay_unconfirmed = replay_unconfirmed;
    motor.apply(stored);
    state_ = motor.state();
    PendingMove pending_move;
    pending_move.command = stored;
    pending_move.after = state_;
    pending_move.replay_unconfirmed = replay_unconfirmed;
    pending_move.action_id = action_id;
    pending_.push_back(pending_move);
    if (replay_unconfirmed) {
        active_replays_.push_back(ActiveReplay{stored.seq, action_id});
    }
    ++next_seq_;
    ++stats_.commands_recorded;
    return stored;
}

ReconcileResult PredictionClient::receive_ack(IPredictedMotor& motor, const MoveAck& ack) {

    // A server-applied-late confirmation can arrive with a seq outside the
    // pending window (or as an otherwise duplicate/stale ack), so frame-based
    // matching alone would miss it.
    if (ack.action_id != 0u) {
        retire_replay_by_action(ack.action_id);
    }

    // A forced authority reset is applied even when seq has not advanced.
    // Repeated resets for the same sequence are duplicates, so a lost-then-
    // repeated ack cannot cause an oscillation of corrections.
    if (ack.reset) {
        if (have_reset_ && ack.seq == last_reset_seq_) {
            ++stats_.duplicate_acks;
            return ReconcileResult::Duplicate;
        }
        ++stats_.acks_accepted;
        ++stats_.corrections;
        const physics::CharacterState old_state = motor.state();
        const f32 position_error = distance(old_state.position, ack.state.position);
        stats_.last_error_m = position_error;
        stats_.last_angle_error_deg =
            std::fabs(shortest_angle_deg(yaw_of(old_state.rotation), yaw_of(ack.state.rotation)));
        stats_.max_error_m = std::max(stats_.max_error_m, position_error);

        apply_smoothing(old_state.position, ack.state);
        motor.restore(ack.state);
        last_authoritative_state_ = ack.state;
        // Replay every move the authority has not simulated yet, in order, so
        // the client returns to "now" with its own inputs applied on the server
        // state. Opt-in replays re-apply here too while they remain unconfirmed.
        const auto first = std::find_if(pending_.begin(), pending_.end(),
                                        [&](const PendingMove& move) {
                                            return move.command.seq > ack.seq;
                                        });
        replay_pending(motor, first, ack.seq);
        trim_through(ack.seq);
        state_ = motor.state();
        last_acked_seq_ = std::max(last_acked_seq_, ack.seq);
        latest_state_seq_ = std::max(latest_state_seq_, ack.seq);
        settle_replays(latest_state_seq_);
        last_reset_seq_ = ack.seq;
        have_reset_ = true;
        return ReconcileResult::Snapped;
    }

    if (ack.seq == 0u) {
        ++stats_.stale_acks;
        return ReconcileResult::Stale;
    }
    if (ack.seq <= last_acked_seq_) {
        ++stats_.duplicate_acks;
        return ReconcileResult::Duplicate;
    }
    if (!pending_.empty() && ack.seq < pending_.front().command.seq) {
        // The authority moved past commands this client already trimmed (for
        // example after a reconnect). There is nothing to compare.
        ++stats_.stale_acks;
        last_acked_seq_ = ack.seq;
        return ReconcileResult::Stale;
    }

    auto entry = std::find_if(pending_.begin(), pending_.end(), [&](const PendingMove& move) {
        return move.command.seq == ack.seq;
    });
    if (entry == pending_.end()) {
        ++stats_.unknown_sequence_acks;
        return ReconcileResult::UnknownSequence;
    }

    const f32 position_error = distance(entry->after.position, ack.state.position);
    const f32 angle_error =
        std::fabs(shortest_angle_deg(yaw_of(entry->after.rotation), yaw_of(ack.state.rotation)));
    stats_.last_error_m = position_error;
    stats_.last_angle_error_deg = angle_error;
    stats_.max_error_m = std::max(stats_.max_error_m, position_error);

    const bool snap = position_error > config_.snap_position_m ||
                      angle_error > config_.snap_angle_deg;
    last_acked_seq_ = ack.seq;
    latest_state_seq_ = std::max(latest_state_seq_, ack.seq);

    if (!snap) {
        ++stats_.acks_accepted;
        ++stats_.acks_within_tolerance;
        last_authoritative_state_ = ack.state;
        trim_through(ack.seq);
        settle_replays(latest_state_seq_);
        return ReconcileResult::Accepted;
    }

    ++stats_.acks_accepted;
    ++stats_.corrections;

    const physics::CharacterState old_state = motor.state();
    apply_smoothing(old_state.position, ack.state);

    motor.restore(ack.state);
    last_authoritative_state_ = ack.state;
    // Replay every move the authority has not simulated yet, in order, so the
    // client returns to "now" with its own inputs applied on the server state.
    replay_pending(motor, entry + 1, ack.seq);
    trim_through(ack.seq);
    state_ = motor.state();
    settle_replays(latest_state_seq_);
    return ReconcileResult::Snapped;
}

void PredictionClient::update_presentation(f32 frame_dt) {
    const f32 dt = clamp_dt(frame_dt);
    if (dt <= 0.0f) {
        stats_.visual_offset_m = length(visual_offset_);
        return;
    }
    const f32 smoothing = std::max(config_.smoothing_time_s, 1.0e-3f);
    const f32 tau = smoothing / kLnOnePercent;
    const f32 decay = std::exp(-dt / tau);
    visual_offset_ *= decay;
    visual_yaw_offset_deg_ *= decay;
    if (length(visual_offset_) < 1.0e-3f) {
        visual_offset_ = Vec3{};
    }
    if (std::fabs(visual_yaw_offset_deg_) < 0.05f) {
        visual_yaw_offset_deg_ = 0.0f;
    }
    stats_.visual_offset_m = length(visual_offset_);
}

std::vector<MoveCommand> PredictionClient::commands_for_redundancy() const {
    std::vector<MoveCommand> commands;
    const usize count = std::min<usize>(static_cast<usize>(config_.redundancy), pending_.size());
    commands.reserve(count);
    // Send the OLDEST unacknowledged commands. The authority can only advance
    // from its last processed sequence, so retransmitting only the newest
    // window would leave a permanent hole when the pending ring grows past
    // `redundancy` after a long loss burst.
    for (usize index = 0; index < count; ++index) {
        commands.push_back(pending_[index].command);
    }
    return commands;
}

f32 PredictionClient::present_yaw_deg() const noexcept {
    return yaw_of(state_.rotation) + visual_yaw_offset_deg_;
}

const physics::CharacterState* PredictionClient::predicted_at(u32 seq) const {
    for (const PendingMove& move : pending_) {
        if (move.command.seq == seq) {
            return &move.after;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Opt-in unconfirmed replay, in Whale
// style). All of this is inert while no action opts in.
// ---------------------------------------------------------------------------
void PredictionClient::replay_pending(IPredictedMotor& motor,
                                      std::deque<PendingMove>::iterator first, u32 frame) {
    for (auto replay = first; replay != pending_.end(); ++replay) {
        if (!replay->command.replay_unconfirmed) {
            motor.apply(replay->command);
            replay->after = motor.state();
            continue;
        }
        // An action that already applied on this exact frame is reused from
        // its cached result. Re-applying it would stack a duplicate; a resim
        // that starts on a DIFFERENT frame does apply it again.
        if (replay->last_replay_seq == frame) {
            motor.restore(replay->after);
            ++stats_.replay_reuses;
            continue;
        }
        motor.apply(replay->command);
        replay->after = motor.state();
        replay->last_replay_seq = frame;
        ++stats_.replay_applications;
    }
}

bool PredictionClient::has_active_replay(u64 action_id) const noexcept {
    return std::any_of(active_replays_.begin(), active_replays_.end(),
                       [&](const ActiveReplay& replay) { return replay.action_id == action_id; });
}

void PredictionClient::retire_replay_at(u32 seq, bool by_action) {
    const auto found = std::find_if(active_replays_.begin(), active_replays_.end(),
                                    [&](const ActiveReplay& replay) { return replay.seq == seq; });
    if (found == active_replays_.end()) {
        return;
    }
    active_replays_.erase(found);
    for (PendingMove& pending : pending_) {
        if (pending.command.seq == seq) {
            pending.command.replay_unconfirmed = false;
            break;
        }
    }
    ++stats_.replay_retirements;
    if (by_action) {
        ++stats_.late_action_retirements;
    }
}

void PredictionClient::retire_replay_by_action(u64 action_id) {
    if (action_id == 0u) {
        return;
    }
    const auto found =
        std::find_if(active_replays_.begin(), active_replays_.end(),
                     [&](const ActiveReplay& replay) { return replay.action_id == action_id; });
    if (found == active_replays_.end()) {
        return;
    }
    retire_replay_at(found->seq, true);
}

void PredictionClient::settle_replays(u32 state_seq, bool forced) {
    // State-frame settling: a server state newer than the prediction frame
    // (latest received state frame - 1) retires unconfirmed replays even without
    // an explicit confirmation. Always runs after acks are consumed.
    if (state_seq == 0u) {
        return;
    }
    const u32 settled_through = state_seq - 1u;
    std::vector<u32> to_retire;
    for (const ActiveReplay& replay : active_replays_) {
        if (replay.seq <= settled_through) {
            to_retire.push_back(replay.seq);
        }
    }
    for (u32 seq : to_retire) {
        retire_replay_at(seq, false);
        ++stats_.state_frame_settles;
        if (forced) {
            ++stats_.forced_resim_settled;
        }
    }
}

// ---------------------------------------------------------------------------
// Opt-in forced resimulation, in Whale
// style). The replay itself is NOT reimplemented here: the same replay_pending
// used by receive_ack is reused so last_replay_seq dedup stays authoritative.
// ---------------------------------------------------------------------------
void PredictionClient::enable_forced_resim(const ForcedResimConfig& config) {
    forced_resim_.enable(config);
}

void PredictionClient::disable_forced_resim() noexcept { forced_resim_.disable(); }

void PredictionClient::note_forced_resim_restart() noexcept {
    forced_resim_.note_rewind_restart();
}

bool PredictionClient::forced_resim_enabled() const noexcept { return forced_resim_.enabled(); }

bool PredictionClient::poll_forced_resim(u32 current_frame, f32 step_seconds,
                                         u32 dispatch_gap_steps) {
    if (forced_resim_motor_ == nullptr) {
        return false;
    }
    return poll_forced_resim(*forced_resim_motor_, current_frame, step_seconds,
                             dispatch_gap_steps);
}

bool PredictionClient::poll_forced_resim(IPredictedMotor& motor, u32 current_frame,
                                         f32 step_seconds, u32 dispatch_gap_steps) {
    forced_resim_motor_ = &motor;
    if (!forced_resim_.enabled()) {
        return false;
    }
    const u32 target =
        forced_resim_.poll(current_frame, step_seconds, dispatch_gap_steps);
    if (target == ForcedResimScheduler::kInvalidFrame) {
        return false;
    }

    const auto first = std::find_if(pending_.begin(), pending_.end(),
                                    [&](const PendingMove& move) {
                                        return move.command.seq > target;
                                    });
    if (first == pending_.end()) {
        // Nothing unconfirmed remains beyond the rewind target. Defer instead
        // of rewinding to a state with no work to replay.
        ++stats_.forced_resim_deferred;
        return false;
    }

    // Rewind to the predicted state at the target frame; if the target predates
    // the pending ring, fall back to the last authoritative state.
    const physics::CharacterState* at = predicted_at(target);
    motor.restore(at != nullptr ? *at : last_authoritative_state_);

    // Shared replay path: an action already applied on `target` is restored
    // from its cached result (replay_reuses) rather than stacked again.
    replay_pending(motor, first, target);
    state_ = motor.state();
    ++stats_.forced_resims;

    settle_replays(target, true);
    return true;
}

// ---------------------------------------------------------------------------
// Opt-in timed-out correction landing,
// ). Nothing in this block touches record_input,
// receive_ack, settle_replays, replay_pending, or update_presentation: the
// existing paths stay byte-identical while the opt-in is off, and the shared
// replay below is reused rather than reimplemented.
// ---------------------------------------------------------------------------
void PredictionClient::enable_timeout_landing(const TimeoutLandingConfig& config) {
    timeout_landing_ = config;
}

void PredictionClient::disable_timeout_landing() noexcept {
    timeout_landing_ = TimeoutLandingConfig{};
}

bool PredictionClient::timeout_landing_enabled() const noexcept {
    return timeout_landing_.enabled && timeout_landing_.wait_for_capture;
}

bool PredictionClient::poll_timeout_landings(
    IPredictedMotor& motor, u32 current_frame,
    std::span<const TimeoutCorrection> corrections) {
    // wait_for_capture = false is the v1 comparison killswitch: leave the
    // caller's earlier landing path in charge and count nothing.
    if (!timeout_landing_enabled() || corrections.empty()) {
        return false;
    }
    bool landed = false;
    for (const TimeoutCorrection& correction : corrections) {
        if (land_timeout_correction(motor, current_frame, correction)) {
            landed = true;
        }
    }
    return landed;
}

void PredictionClient::land_timeout_live(IPredictedMotor& motor,
                                         const physics::CharacterState& corrected) {

    // every frame must not stack visual offsets toward a snap, so show the
    // authoritative pose at once and drop the source's render offset instead
    // of smoothing on top of a frame that was never replayed.
    motor.restore(corrected);
    state_ = corrected;
    last_authoritative_state_ = corrected;
    visual_offset_ = Vec3{};
    visual_yaw_offset_deg_ = 0.0f;
    stats_.visual_offset_m = 0.0f;
    ++stats_.timeout_landings;
    ++stats_.timeout_live_landings;
}

bool PredictionClient::land_timeout_correction(IPredictedMotor& motor, u32 current_frame,
                                               const TimeoutCorrection& correction) {
    if (pending_.empty()) {
        // No capture can serve the correction and there is no live slot to
        // rewind from. Defer: no landing, no state change, no replay retirement.
        ++stats_.timeout_deferred;
        return false;
    }

    // pending.front().command.seq is the oldest restorable sequence; the ring
    // is seq-ordered, so back() is the live head capture.
    const u32 oldest = pending_.front().command.seq;
    const u32 head = pending_.back().command.seq;

    // Source's last predicted write left the history: landing at a later
    // capture would replay work the source never saw. Only the live slot is
    // honest for this correction.
    if (correction.last_write_left_history) {
        land_timeout_live(motor, correction.state);
        return true;
    }

    // Fully aged-out coverage has no capture in the ring to rewind to.
    if (correction.coverage_head_frame < oldest) {
        land_timeout_live(motor, correction.state);
        return true;
    }

    // A correction asked below the live slot waits for a capture past its
    // baseline. With none available it defers rather than snapping blindly.
    if (correction.baseline_frame < current_frame) {
        const bool capture_past_baseline =
            std::any_of(pending_.begin(), pending_.end(), [&](const PendingMove& move) {
                return move.command.seq > correction.baseline_frame;
            });
        if (!capture_past_baseline) {
            ++stats_.timeout_deferred;
            return false;
        }
    }

    // Land at the oldest capture at or past the coverage head, clamped to the
    // head. Coverage at the head resims that frame; interior coverage rewinds
    // to its capture and replays the moves after it.
    auto landing = std::find_if(pending_.begin(), pending_.end(), [&](const PendingMove& move) {
        return move.command.seq >= correction.coverage_head_frame;
    });
    if (landing == pending_.end()) {
        landing = std::prev(pending_.end());
    }
    const u32 landing_seq = landing->command.seq;
    const bool head_coverage = landing_seq == head;

    // PendingMove::after is the captured state: rewrite it with the corrected
    // pose, then reuse replay_pending so last_replay_seq dedup and active
    // replays stay authoritative. Nothing is retired by a landing.
    motor.restore(correction.state);
    landing->after = correction.state;
    last_authoritative_state_ = correction.state;
    const auto first = head_coverage ? landing : std::next(landing);
    replay_pending(motor, first, landing_seq);
    state_ = motor.state();
    ++stats_.timeout_landings;
    return true;
}

void PredictionClient::reset() {
    pending_.clear();
    state_ = physics::CharacterState{};
    visual_offset_ = Vec3{};
    visual_yaw_offset_deg_ = 0.0f;
    next_seq_ = 1;
    last_acked_seq_ = 0;
    last_reset_seq_ = 0;
    have_reset_ = false;
    active_replays_.clear();
    latest_state_seq_ = 0;
    // Forced-resim enable bit survives a client reset, but its runtime state
    // (EMA, frame base, generation) is re-seeded on the next valid poll.
    forced_resim_.reset_runtime_state();
    forced_resim_motor_ = nullptr;
    last_authoritative_state_ = physics::CharacterState{};
    stats_ = PredictionClientStats{};
}

void PredictionClient::trim_through(u32 seq) {
    while (!pending_.empty() && pending_.front().command.seq <= seq) {
        pending_.pop_front();
    }
}

void PredictionClient::apply_smoothing(const Vec3& old_position,
                                       const physics::CharacterState& corrected) {
    const Vec3 old_present = old_position + visual_offset_;
    Vec3 offset = old_present - corrected.position;
    if (length(offset) > config_.max_smoothing_distance_m) {
        // A teleport is not visually smoothable without turning the presenter
        // into a bullet; present the authoritative state immediately.
        offset = Vec3{};
    }
    const f32 old_present_yaw = yaw_of(state_.rotation) + visual_yaw_offset_deg_;
    f32 yaw_offset = shortest_angle_deg(old_present_yaw, yaw_of(corrected.rotation));
    if (std::fabs(yaw_offset) > 180.0f) {
        yaw_offset = 0.0f;
    }
    visual_offset_ = offset;
    visual_yaw_offset_deg_ = yaw_offset;
    stats_.visual_offset_m = length(visual_offset_);
}

// ---------------------------------------------------------------------------
// Server
// ---------------------------------------------------------------------------
PredictionServer::PredictionServer(const PredictionServerConfig& config) : config_(config) {
    if (config_.fixed_dt <= 0.0f) {
        config_.fixed_dt = 1.0f / 60.0f;
    }
    if (config_.max_commands_per_tick == 0u) {
        config_.max_commands_per_tick = 1u;
    }
    if (config_.queue_limit == 0u) {
        config_.queue_limit = 1u;
    }
}

bool PredictionServer::add_player(u32 player_id, const physics::CharacterState& initial_state,
                                  u64 now_us) {
    if (player_id == 0u || players_.contains(player_id)) {
        return false;
    }
    PlayerChannel channel;
    channel.ack_state = initial_state;
    channel.initialized = true;
    channel.last_step_us = now_us;
    channel.last_receive_us = now_us;
    channel.step_budget = 1.0f;
    channel.receive_budget = config_.command_burst;
    players_.emplace(player_id, std::move(channel));
    return true;
}

void PredictionServer::remove_player(u32 player_id) { players_.erase(player_id); }

bool PredictionServer::has_player(u32 player_id) const { return players_.contains(player_id); }

void PredictionServer::refill(PlayerChannel& channel, u64 now_us) {
    const u64 step_elapsed = now_us >= channel.last_step_us ? now_us - channel.last_step_us : 0u;
    const f32 step_seconds = std::min(static_cast<f32>(step_elapsed) / 1'000'000.0f, 0.25f);
    const f32 step_rate = static_cast<f32>(config_.max_commands_per_tick) / config_.fixed_dt;
    channel.step_budget =
        std::min(config_.command_burst, channel.step_budget + step_rate * step_seconds);
    channel.last_step_us = now_us;

    const u64 receive_elapsed =
        now_us >= channel.last_receive_us ? now_us - channel.last_receive_us : 0u;
    const f32 receive_seconds = std::min(static_cast<f32>(receive_elapsed) / 1'000'000.0f, 0.25f);
    channel.receive_budget = std::min(
        config_.command_burst, channel.receive_budget + config_.command_budget_per_second *
                                                          receive_seconds);
    channel.last_receive_us = now_us;
}

void PredictionServer::reject(MoveRejectReason reason) {
    stats_.last_reject = reason;
}

MoveRejectReason PredictionServer::receive_bundle(u32 player_id, std::span<const u8> payload,
                                                  u64 now_us) {
    PlayerChannel* player = channel(player_id);
    if (player == nullptr) {
        ++stats_.rejected_commands;
        reject(MoveRejectReason::UnknownPlayer);
        return MoveRejectReason::UnknownPlayer;
    }

    ++stats_.bundles_received;
    std::vector<MoveCommand> commands;
    if (!decode_move_bundle(payload, commands)) {
        ++stats_.bundles_malformed;
        ++stats_.rejected_commands;
        reject(MoveRejectReason::MalformedBundle);
        return MoveRejectReason::MalformedBundle;
    }
    return accept_commands(player_id, commands, now_us);
}

MoveRejectReason PredictionServer::receive_bundle_extended(u32 player_id,
                                                           std::span<const u8> payload,
                                                           u64 now_us) {
    PlayerChannel* player = channel(player_id);
    if (player == nullptr) {
        ++stats_.rejected_commands;
        reject(MoveRejectReason::UnknownPlayer);
        return MoveRejectReason::UnknownPlayer;
    }

    ++stats_.bundles_received;
    std::vector<MoveCommand> commands;
    if (!decode_move_bundle_extended(payload, commands)) {
        ++stats_.bundles_malformed;
        ++stats_.rejected_commands;
        reject(MoveRejectReason::MalformedBundle);
        return MoveRejectReason::MalformedBundle;
    }
    return accept_commands(player_id, commands, now_us);
}

MoveRejectReason PredictionServer::accept_commands(u32 player_id,
                                                   std::vector<MoveCommand>& commands,
                                                   u64 now_us) {
    PlayerChannel* player = channel(player_id);
    if (player == nullptr) {
        ++stats_.rejected_commands;
        reject(MoveRejectReason::UnknownPlayer);
        return MoveRejectReason::UnknownPlayer;
    }
    refill(*player, now_us);

    // Count only commands that are new and not yet queued. Redundancy is not
    // a rate violation.
    u32 new_commands = 0;
    for (const MoveCommand& command : commands) {
        if (command.seq > player->last_processed && !player->queue.contains(command.seq)) {
            ++new_commands;
        }
    }
    // A bundle that fills the next contiguous sequence window is loss
    // recovery, not abuse. Queued commands may already cover part of the
    // window, and an acked command can make the bundle start above
    // last_processed+1 (the client trimmed it), so check the union of the queue
    // and the bundle instead of requiring the bundle to start at the head.
    const auto is_recovery = [&]() {
        u32 expected = player->last_processed + 1u;
        for (const MoveCommand& command : commands) {
            while (expected < command.seq && player->queue.contains(expected)) {
                ++expected;
            }
            if (command.seq < expected) {
                continue; // duplicate of an already queued command
            }
            if (command.seq != expected) {
                return false;
            }
            ++expected;
        }
        return expected > player->last_processed + 1u;
    };
    const bool recovery = !commands.empty() && is_recovery();
    if (!recovery && static_cast<f32>(new_commands) > player->receive_budget) {
        // Do not drain the bucket on a rejection. Zeroing it here would make
        // every following bundle fail the same test, turning one loss burst
        // into a permanent input stall. The bucket keeps refilling and the
        // next affordable bundle is accepted.
        ++stats_.rate_limited_bundles;
        ++player->rate_limited;
        ++stats_.rejected_commands;
        reject(MoveRejectReason::RateLimited);
        return MoveRejectReason::RateLimited;
    }
    if (static_cast<f32>(new_commands) <= player->receive_budget) {
        player->receive_budget -= static_cast<f32>(new_commands);
    } else {
        // Only a recovery bundle can reach here; it is intentionally allowed
        // to drain the remaining burst without going negative.
        player->receive_budget = 0.0f;
    }

    const MoveConfig movement = config_.movement();
    MoveRejectReason result = MoveRejectReason::None;
    for (const MoveCommand& command : commands) {
        ++stats_.commands_received;
        if (command.seq <= player->last_processed) {

            // authority already simulated this frame. Defer the proposal to the
            // next simulated frame and rewrite the frame the client applies on
            // instead of silently dropping it as a duplicate.
            const u32 rewritten = player->last_processed + 1u;
            if (command.action_id != 0u && !player->queue.contains(rewritten) &&
                player->queue.size() < config_.queue_limit) {
                MoveCommand deferred = command;
                deferred.seq = rewritten;
                player->queue.emplace(rewritten, deferred);
                player->action_ids[rewritten] = command.action_id;
                ++stats_.late_proposals_deferred;
                ++stats_.commands_accepted;
                stats_.max_queue_depth =
                    std::max(stats_.max_queue_depth, static_cast<u32>(player->queue.size()));
            } else {
                ++stats_.duplicate_commands;
            }
            continue;
        }
        if (player->queue.contains(command.seq)) {
            ++stats_.duplicate_commands;
            continue;
        }
        if (command.seq > player->last_processed + config_.queue_limit) {
            ++stats_.rejected_commands;
            result = MoveRejectReason::BadSequence;
            reject(result);
            continue;
        }
        // Ground state is checked when the command is simulated; everything
        // else is static and can be rejected on arrival.
        const MoveRejectReason static_reason =
            validate_move_command(command, movement, true);
        if (static_reason != MoveRejectReason::None) {
            ++stats_.rejected_commands;
            result = static_reason;
            reject(result);
            continue;
        }
        if (player->queue.size() >= config_.queue_limit) {
            ++stats_.rejected_commands;
            result = MoveRejectReason::QueueFull;
            reject(result);
            continue;
        }
        player->queue.emplace(command.seq, command);
        if (command.action_id != 0u) {
            player->action_ids[command.seq] = command.action_id;
        }
        ++stats_.commands_accepted;
        stats_.max_queue_depth =
            std::max(stats_.max_queue_depth, static_cast<u32>(player->queue.size()));
    }
    return result;
}

u32 PredictionServer::step(u32 player_id, IPredictedMotor& motor, u64 now_us) {
    PlayerChannel* player = channel(player_id);
    if (player == nullptr) {
        return 0u;
    }
    refill(*player, now_us);

    u32 allowed = 1u;
    if (player->queue.size() > config_.target_backlog) {
        allowed = config_.max_commands_per_tick;
    }

    const MoveConfig movement = config_.movement();
    u32 processed = 0;
    while (processed < allowed && player->step_budget >= 1.0f && !player->queue.empty()) {
        const auto first = player->queue.begin();
        // Never simulate out of order. Redundancy is expected to fill the gap;
        // a permanently missing command is a reconnect/resync problem (N3).
        if (first->first != player->last_processed + 1u) {
            break;
        }
        MoveCommand command = first->second;
        player->queue.erase(first);
        player->step_budget -= 1.0f;

        // Opt-in: retain the confirmed action id so an extended ack can retire
        // the client's prediction by id even if its frame was rewritten or the
        // client's pending window has moved on.
        const auto action = player->action_ids.find(command.seq);
        player->ack_action_id = action != player->action_ids.end() ? action->second : 0u;
        if (action != player->action_ids.end()) {
            player->action_ids.erase(action);
        }

        const MoveRejectReason reason =
            validate_move_command(command, movement, motor.state().on_ground);
        if (reason == MoveRejectReason::JumpNotGrounded) {
            // Reject the jump edge but keep the horizontal move; both peers
            // simulated the same horizontal command.
            command.buttons &= static_cast<u16>(~kMoveButtonJump);
            ++stats_.rejected_jumps;
            reject(reason);
        } else if (reason != MoveRejectReason::None) {
            ++stats_.rejected_commands;
            reject(reason);
            player->last_processed = command.seq;
            player->ack_seq = command.seq;
            player->ack_state = motor.state();
            if (player->ack_reset && player->last_processed >= player->reset_until_seq) {
                player->ack_reset = false;
            }
            ++processed;
            continue;
        }

        motor.apply(command);
        player->last_processed = command.seq;
        player->ack_seq = command.seq;
        player->ack_state = motor.state();
        if (player->ack_reset && player->last_processed >= player->reset_until_seq) {
            player->ack_reset = false;
        }
        ++processed;
    }
    return processed;
}

std::vector<u8> PredictionServer::build_ack(u32 player_id, u64 server_time_us) {
    PlayerChannel* player = channel(player_id);
    if (player == nullptr || !player->initialized) {
        return {};
    }
    MoveAck ack;
    ack.seq = player->ack_seq;
    ack.server_time_us = server_time_us;
    ack.reset = player->ack_reset;
    ack.state = player->ack_state;
    return encode_move_ack(ack);
}

std::vector<u8> PredictionServer::build_ack_extended(u32 player_id, u64 server_time_us) {
    PlayerChannel* player = channel(player_id);
    if (player == nullptr || !player->initialized) {
        return {};
    }
    MoveAck ack;
    ack.seq = player->ack_seq;
    ack.server_time_us = server_time_us;
    ack.reset = player->ack_reset;
    ack.state = player->ack_state;
    ack.action_id = player->ack_action_id;
    return encode_move_ack_extended(ack);
}

void PredictionServer::force_state(u32 player_id, const physics::CharacterState& state) {
    PlayerChannel* player = channel(player_id);
    if (player == nullptr) {
        return;
    }
    player->ack_state = state;
    player->ack_reset = true;
    // Keep repeating the reset in acks until a command after the teleport is
    // processed; a lost reset ack still reaches the client.
    player->reset_until_seq = player->last_processed + 1u;
}

u32 PredictionServer::acked_seq(u32 player_id) const {
    const PlayerChannel* player = channel(player_id);
    return player != nullptr ? player->ack_seq : 0u;
}

u32 PredictionServer::queued(u32 player_id) const {
    const PlayerChannel* player = channel(player_id);
    return player != nullptr ? static_cast<u32>(player->queue.size()) : 0u;
}

const physics::CharacterState* PredictionServer::ack_state(u32 player_id) const {
    const PlayerChannel* player = channel(player_id);
    return player != nullptr ? &player->ack_state : nullptr;
}

MoveRejectReason PredictionServer::last_reject(u32 player_id) const {
    const PlayerChannel* player = channel(player_id);
    return player != nullptr ? stats_.last_reject : MoveRejectReason::UnknownPlayer;
}

PredictionServer::PlayerChannel* PredictionServer::channel(u32 player_id) {
    const auto found = players_.find(player_id);
    return found != players_.end() ? &found->second : nullptr;
}

const PredictionServer::PlayerChannel* PredictionServer::channel(u32 player_id) const {
    const auto found = players_.find(player_id);
    return found != players_.end() ? &found->second : nullptr;
}

} // namespace whale::net
