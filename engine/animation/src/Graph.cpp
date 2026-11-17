#include "whale/animation/Graph.h"

#include "whale/animation/Events.h"
#include "whale/animation/Sampler.h"
#include "whale/animation/Sync.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale::anim {
namespace {

// A non-finite node play rate multiplies the node clock into a non-finite time and
// wrap_clip_time() fails closed on that by returning 0, which pinned the node to frame 0 for as
// long as it played (the same sink rule as Player::set_play_rate and MontageSlot::play).
[[nodiscard]] f32 sanitize_play_rate(f32 play_rate) {
    return std::isfinite(play_rate) ? play_rate : 1.0f;
}

} // namespace

void AnimationGraph::bind(const Skeleton* skeleton, const std::vector<Clip>* clips) {
    skeleton_ = skeleton;
    clips_ = clips;
    poses_.clear();
    poses_.resize(nodes_.size());
    if (skeleton_ != nullptr) {
        scratch_.reset_to_bind(*skeleton_);
        delta_scratch_.reset_to_bind(*skeleton_);
    }
    previous_time_ = 0.0f;
    evaluated_ = false;
    events_.clear();
    group_leaders_.clear();
}

const Clip* AnimationGraph::clip_at(u16 index) const noexcept {
    if (clips_ == nullptr || index >= clips_->size()) {
        return nullptr;
    }
    return &(*clips_)[index];
}

u16 AnimationGraph::add_clip(u16 clip, f32 play_rate, bool loop) {
    GraphNode node;
    node.type = GraphNodeType::Clip;
    node.clip = clip;
    node.play_rate = sanitize_play_rate(play_rate);
    node.loop = loop;
    nodes_.push_back(std::move(node));
    poses_.resize(nodes_.size());
    return static_cast<u16>(nodes_.size() - 1);
}

u16 AnimationGraph::add_sequence(std::span<const u16> clips, f32 play_rate, bool loop) {
    GraphNode node;
    node.type = GraphNodeType::Sequence;
    node.clips.assign(clips.begin(), clips.end());
    node.play_rate = sanitize_play_rate(play_rate);
    node.loop = loop;
    nodes_.push_back(std::move(node));
    poses_.resize(nodes_.size());
    return static_cast<u16>(nodes_.size() - 1);
}

u16 AnimationGraph::add_blend1d(std::span<const GraphBlendSample> samples, f32 position, f32 play_rate,
                                bool loop) {
    GraphNode node;
    node.type = GraphNodeType::Blend1D;
    node.samples.assign(samples.begin(), samples.end());
    std::stable_sort(
        node.samples.begin(), node.samples.end(),
        [](const GraphBlendSample& a, const GraphBlendSample& b) { return a.position < b.position; });
    node.position = position;
    node.play_rate = sanitize_play_rate(play_rate);
    node.loop = loop;
    nodes_.push_back(std::move(node));
    poses_.resize(nodes_.size());
    return static_cast<u16>(nodes_.size() - 1);
}

u16 AnimationGraph::add_external_pose() {
    GraphNode node;
    node.type = GraphNodeType::ExternalPose;
    nodes_.push_back(std::move(node));
    poses_.resize(nodes_.size());
    return static_cast<u16>(nodes_.size() - 1);
}

u16 AnimationGraph::add_blend2d(std::span<const GraphBlendSample2D> samples, f32 x, f32 y,
                                f32 play_rate, bool loop) {
    GraphNode node;
    node.type = GraphNodeType::Blend2D;
    node.samples2d.assign(samples.begin(), samples.end());
    node.position_x = x;
    node.position_y = y;
    node.play_rate = sanitize_play_rate(play_rate);
    node.loop = loop;
    nodes_.push_back(std::move(node));
    poses_.resize(nodes_.size());
    return static_cast<u16>(nodes_.size() - 1);
}

bool AnimationGraph::set_external_pose(u16 node, const Pose& pose) {
    if (node >= nodes_.size() || nodes_[node].type != GraphNodeType::ExternalPose) {
        return false;
    }
    nodes_[node].external = pose;
    return true;
}

u16 AnimationGraph::add_layered(u16 base, u16 layer, f32 alpha, std::span<const f32> mask) {
    if (base >= nodes_.size() || layer >= nodes_.size()) {
        return kInvalidGraphNode;
    }
    GraphNode node;
    node.type = GraphNodeType::Layered;
    node.base = base;
    node.layer = layer;
    node.alpha = alpha;
    node.mask.assign(mask.begin(), mask.end());
    nodes_.push_back(std::move(node));
    poses_.resize(nodes_.size());
    return static_cast<u16>(nodes_.size() - 1);
}

u16 AnimationGraph::add_additive(u16 base, u16 additive, f32 alpha) {
    if (base >= nodes_.size() || additive >= nodes_.size()) {
        return kInvalidGraphNode;
    }
    GraphNode node;
    node.type = GraphNodeType::Additive;
    node.base = base;
    node.layer = additive;
    node.alpha = alpha;
    nodes_.push_back(std::move(node));
    poses_.resize(nodes_.size());
    return static_cast<u16>(nodes_.size() - 1);
}

bool AnimationGraph::set_alpha(u16 node, f32 alpha) {
    if (node >= nodes_.size()) {
        return false;
    }
    nodes_[node].alpha = alpha;
    return true;
}

bool AnimationGraph::set_position(u16 node, f32 position) {
    if (node >= nodes_.size()) {
        return false;
    }
    nodes_[node].position = position;
    return true;
}

bool AnimationGraph::set_position2d(u16 node, f32 x, f32 y) {
    if (node >= nodes_.size()) {
        return false;
    }
    nodes_[node].position_x = x;
    nodes_[node].position_y = y;
    return true;
}

bool AnimationGraph::set_mask(u16 node, std::span<const f32> mask) {
    if (node >= nodes_.size()) {
        return false;
    }
    nodes_[node].mask.assign(mask.begin(), mask.end());
    return true;
}

// Additive setter for the opt-in stale-mask check,

// is only consulted by the BoneMask path, so `set_mask` alone is unchanged.
bool AnimationGraph::set_mask_bones(u16 node, u32 bone_count) {
    if (node >= nodes_.size()) {
        return false;
    }
    nodes_[node].mask_bones = bone_count;
    return true;
}

bool AnimationGraph::is_source_node(GraphNodeType type) const noexcept {
    return type == GraphNodeType::Clip || type == GraphNodeType::Sequence ||
           type == GraphNodeType::Blend1D || type == GraphNodeType::Blend2D;
}

bool AnimationGraph::set_sync_group(u16 node, u32 group, SyncMethod method) {
    if (node >= nodes_.size() || !is_source_node(nodes_[node].type)) {
        return false;
    }
    nodes_[node].sync_group = group;
    nodes_[node].sync_method = method;
    return true;
}

f32 AnimationGraph::total_sequence_duration(const GraphNode& node) const {
    f32 total = 0.0f;
    for (const u16 clip_index : node.clips) {
        const Clip* clip = clip_at(clip_index);
        if (clip != nullptr && clip->duration > 0.0f) {
            total += clip->duration;
        }
    }
    return total;
}

bool AnimationGraph::sequence_cursor(const GraphNode& node, f32 time, const Clip*& clip,
                                     f32& local_time) const {
    const f32 total = total_sequence_duration(node);
    if (!(total > 0.0f)) {
        return false;
    }

    f32 position = time * node.play_rate;
    if (node.loop) {
        position = std::fmod(position, total);
        if (position < 0.0f) {
            position += total;
        }
    } else {
        position = std::clamp(position, 0.0f, total);
    }

    usize last_valid = node.clips.size();
    for (usize index = 0; index < node.clips.size(); ++index) {
        const Clip* candidate = clip_at(node.clips[index]);
        if (candidate != nullptr && candidate->duration > 0.0f) {
            last_valid = index;
        }
    }
    if (last_valid == node.clips.size()) {
        return false;
    }

    for (usize index = 0; index < node.clips.size(); ++index) {
        const Clip* candidate = clip_at(node.clips[index]);
        if (candidate == nullptr || !(candidate->duration > 0.0f)) {
            continue;
        }
        if (position < candidate->duration || index == last_valid) {
            clip = candidate;
            local_time = std::clamp(position, 0.0f, candidate->duration);
            return true;
        }
        position -= candidate->duration;
    }
    return false;
}

bool AnimationGraph::blend_neighbours(const GraphNode& node, u16& lower, u16& upper, f32& alpha) const {
    if (node.samples.empty()) {
        return false;
    }
    if (node.samples.size() == 1 || node.position <= node.samples.front().position) {
        lower = node.samples.front().clip;
        upper = lower;
        alpha = 0.0f;
        return true;
    }
    if (node.position >= node.samples.back().position) {
        lower = node.samples.back().clip;
        upper = lower;
        alpha = 0.0f;
        return true;
    }

    const auto next =
        std::upper_bound(node.samples.begin(), node.samples.end(), node.position,
                         [](f32 value, const GraphBlendSample& sample) { return value < sample.position; });
    const usize upper_index = static_cast<usize>(next - node.samples.begin());
    const usize lower_index = upper_index == 0 ? 0 : upper_index - 1;
    const f32 span = node.samples[upper_index].position - node.samples[lower_index].position;
    lower = node.samples[lower_index].clip;
    upper = node.samples[upper_index].clip;
    alpha = span > 1.0e-8f
                ? std::clamp((node.position - node.samples[lower_index].position) / span, 0.0f, 1.0f)
                : 0.0f;
    return true;
}

bool AnimationGraph::blend2d_weights(const GraphNode& node,
                                     std::vector<WeightedBlendSample>& weights) const {
    weights.clear();
    if (node.samples2d.empty()) {
        return false;
    }
    BlendSpace2D space;
    for (const GraphBlendSample2D& sample : node.samples2d) {
        space.add(sample.x, sample.y, sample.clip);
    }
    space.evaluate(node.position_x, node.position_y, weights);
    return !weights.empty();
}

AnimationGraph::SyncSource AnimationGraph::sync_source(const GraphNode& node, f32 time) const {
    switch (node.type) {
    case GraphNodeType::Clip: {
        const Clip* clip = clip_at(node.clip);
        if (clip == nullptr) {
            return {};
        }
        const f32 local = clip->duration > 0.0f
                              ? wrap_clip_time(time * node.play_rate, clip->duration, node.loop)
                              : 0.0f;
        return {clip, local};
    }
    case GraphNodeType::Sequence: {
        const Clip* clip = nullptr;
        f32 local = 0.0f;
        if (!sequence_cursor(node, time, clip, local)) {
            return {};
        }
        return {clip, local};
    }
    case GraphNodeType::Blend1D: {
        u16 lower = kInvalidClip;
        u16 upper = kInvalidClip;
        f32 alpha = 0.0f;
        if (!blend_neighbours(node, lower, upper, alpha)) {
            return {};
        }
        const Clip* clip = clip_at(lower);
        if (clip == nullptr) {
            return {};
        }
        const f32 local = clip->duration > 0.0f
                              ? wrap_clip_time(time * node.play_rate, clip->duration, node.loop)
                              : 0.0f;
        return {clip, local};
    }
    case GraphNodeType::Blend2D: {
        std::vector<WeightedBlendSample> weights;
        if (!blend2d_weights(node, weights)) {
            return {};
        }
        const Clip* clip = clip_at(weights.front().clip);
        if (clip == nullptr) {
            return {};
        }
        const f32 local = clip->duration > 0.0f
                              ? wrap_clip_time(time * node.play_rate, clip->duration, node.loop)
                              : 0.0f;
        return {clip, local};
    }
    case GraphNodeType::Layered:
    case GraphNodeType::Additive:
    case GraphNodeType::ExternalPose:
        return {};
    }
    return {};
}

void AnimationGraph::build_group_leaders(f32 time) {
    group_leaders_.clear();
    for (usize index = 0; index < nodes_.size(); ++index) {
        const GraphNode& node = nodes_[index];
        if (node.sync_group == 0 || !is_source_node(node.type) || group_leader(node.sync_group) != nullptr) {
            continue;
        }
        const SyncSource source = sync_source(node, time);
        if (source.clip == nullptr) {
            continue;
        }
        group_leaders_.push_back({node.sync_group, static_cast<u16>(index), source});
    }
}

const AnimationGraph::GroupLeader* AnimationGraph::group_leader(u32 group) const {
    for (const GroupLeader& leader : group_leaders_) {
        if (leader.group == group) {
            return &leader;
        }
    }
    return nullptr;
}

f32 AnimationGraph::source_local_time(const Clip& target, const SyncSource& leader,
                                      SyncMethod method) const {
    if (leader.clip == nullptr || !(target.duration > 0.0f)) {
        return 0.0f;
    }
    if (method == SyncMethod::Normalized) {
        const f32 phase = normalized_phase(*leader.clip, leader.time);
        return wrap_clip_time(phase * target.duration, target.duration, target.loop);
    }
    return sync_clip_time(*leader.clip, leader.time, target, SyncMethod::Marker);
}

void AnimationGraph::sample_clip_node(u16 clip_index, f32 time, f32 play_rate, bool loop,
                                      const SyncSource* leader, SyncMethod method, Pose& out) const {
    out.reset_to_bind(*skeleton_);
    const Clip* clip = clip_at(clip_index);
    if (clip == nullptr) {
        return;
    }
    f32 local = 0.0f;
    if (leader != nullptr) {
        local = source_local_time(*clip, *leader, method);
    } else if (clip->duration > 0.0f) {
        local = wrap_clip_time(time * play_rate, clip->duration, loop);
    }
    sample_clip(*clip, local, out);
}

void AnimationGraph::sample_blend1d(const GraphNode& node, f32 time, const SyncSource* leader,
                                    SyncMethod method, Pose& out) {
    out.reset_to_bind(*skeleton_);
    u16 lower = kInvalidClip;
    u16 upper = kInvalidClip;
    f32 alpha = 0.0f;
    if (!blend_neighbours(node, lower, upper, alpha)) {
        return;
    }

    // FAnimNode_BlendStack_Standalone::InternalBlendTo when a UBlendSpace sample
    // has no animation assigned
    // skips a blend sample with no animation
    // instead of reading through it. Whale's graph is guarded, so the symptom is
    // not a crash but a silent corruption: an unassigned neighbour leaves this
    // node's output on the bind pose and the alpha then lerps that bind pose
    // against the assigned neighbour. An unassigned sample therefore steers no
    // weight at all: the assigned neighbour is used on its own, and only a blend
    // with no assigned sample at all falls back to the bind pose.
    if (clip_at(lower) == nullptr) {
        lower = upper;
        upper = lower;
        alpha = 0.0f;
    } else if (clip_at(upper) == nullptr) {
        upper = lower;
        alpha = 0.0f;
    }
    sample_clip_node(lower, time, node.play_rate, node.loop, leader, method, out);
    if (alpha <= 0.0f || lower == upper) {
        return;
    }
    sample_clip_node(upper, time, node.play_rate, node.loop, leader, method, scratch_);
    blend_pose(out, scratch_, alpha, out);
}

void AnimationGraph::sample_blend2d(const GraphNode& node, f32 time, const SyncSource* leader,
                                    SyncMethod method, Pose& out) {
    out.reset_to_bind(*skeleton_);
    std::vector<WeightedBlendSample> weights;
    if (!blend2d_weights(node, weights)) {
        return;
    }
    f32 total = 0.0f;
    for (const WeightedBlendSample& entry : weights) {
        const Clip* clip = clip_at(entry.clip);
        if (clip == nullptr) {
            continue;
        }
        f32 local = 0.0f;
        if (leader != nullptr) {
            local = source_local_time(*clip, *leader, method);
        } else if (clip->duration > 0.0f) {
            local = wrap_clip_time(time * node.play_rate, clip->duration, node.loop);
        }
        scratch_.reset_to_bind(*skeleton_);
        sample_clip(*clip, local, scratch_);
        if (!(total > 0.0f)) {
            out = scratch_;
            total = entry.weight;
            continue;
        }
        const f32 alpha = entry.weight / (total + entry.weight);
        blend_pose(out, scratch_, alpha, out);
        total += entry.weight;
    }
}

void AnimationGraph::evaluate(f32 time, Pose& out) {
    if (skeleton_ == nullptr) {
        return;
    }
    if (nodes_.empty()) {
        out.reset_to_bind(*skeleton_);
        previous_time_ = time;
        evaluated_ = true;
        return;
    }
    if (poses_.size() != nodes_.size()) {
        poses_.resize(nodes_.size());
    }
    if (scratch_.local.size() != skeleton_->bone_count()) {
        scratch_.reset_to_bind(*skeleton_);
    }
    if (delta_scratch_.local.size() != skeleton_->bone_count()) {
        delta_scratch_.reset_to_bind(*skeleton_);
    }

    build_group_leaders(time);

    for (usize index = 0; index < nodes_.size(); ++index) {
        const GraphNode& node = nodes_[index];
        Pose& pose = poses_[index];
        if (pose.local.size() != skeleton_->bone_count()) {
            pose.reset_to_bind(*skeleton_);
        }

        const GroupLeader* leader = node.sync_group != 0 ? group_leader(node.sync_group) : nullptr;
        const bool follower = leader != nullptr && static_cast<usize>(leader->node) != index;
        const SyncSource* source = follower ? &leader->source : nullptr;

        switch (node.type) {
        case GraphNodeType::Clip:
            sample_clip_node(node.clip, time, node.play_rate, node.loop, source, node.sync_method, pose);
            break;
        case GraphNodeType::Sequence: {
            const Clip* clip = nullptr;
            f32 local_time = 0.0f;
            pose.reset_to_bind(*skeleton_);
            if (sequence_cursor(node, time, clip, local_time)) {
                if (follower && source != nullptr) {
                    local_time = source_local_time(*clip, *source, node.sync_method);
                }
                sample_clip(*clip, local_time, pose);
            }
            break;
        }
        case GraphNodeType::Blend1D:
            sample_blend1d(node, time, source, node.sync_method, pose);
            break;
        case GraphNodeType::Blend2D:
            sample_blend2d(node, time, source, node.sync_method, pose);
            break;
        case GraphNodeType::Layered:
            if (node.base < index && node.layer < index) {
                // A tracked mask goes through the BoneMask path so the opt-in
                // stale-mask guard can refuse a mask authored for another
                // skeleton; an untracked one keeps the v1 span path exactly.
                if (node.mask_bones != 0u) {
                    const BoneMask mask{node.mask, node.mask_bones};
                    blend_pose_masked(poses_[node.base], poses_[node.layer], node.alpha, mask,
                                      pose);
                } else {
                    blend_pose_masked(poses_[node.base], poses_[node.layer], node.alpha, node.mask,
                                      pose);
                }
            } else {
                pose.reset_to_bind(*skeleton_);
            }
            break;
        case GraphNodeType::Additive:
            if (node.base < index && node.layer < index) {
                make_additive(poses_[node.layer], *skeleton_, delta_scratch_);
                apply_additive(poses_[node.base], delta_scratch_, node.alpha, pose);
            } else {
                pose.reset_to_bind(*skeleton_);
            }
            break;
        case GraphNodeType::ExternalPose:
            if (node.external.local.size() == skeleton_->bone_count()) {
                pose = node.external;
            } else {
                pose.reset_to_bind(*skeleton_);
            }
            break;
        }
    }

    out = poses_.back();

    events_.clear();
    if (evaluated_) {
        mark_reachable(reachable_);
        collect_source_events(previous_time_, time, reachable_);
    }
    sort_events(events_);
    previous_time_ = time;
    evaluated_ = true;
}

void AnimationGraph::mark_reachable(std::vector<u8>& reachable) const {
    reachable.assign(nodes_.size(), 0);
    if (nodes_.empty()) {
        return;
    }
    // Node indices are topological, so walking the composition edges backwards from the
    // output reaches exactly the nodes whose poses are blended into it.
    std::vector<u16> stack;
    stack.push_back(static_cast<u16>(nodes_.size() - 1));
    while (!stack.empty()) {
        const u16 index = stack.back();
        stack.pop_back();
        if (index >= nodes_.size() || reachable[index] != 0) {
            continue;
        }
        reachable[index] = 1;
        const GraphNode& node = nodes_[index];
        if (node.type == GraphNodeType::Layered || node.type == GraphNodeType::Additive) {
            if (node.base < index) {
                stack.push_back(node.base);
            }
            if (node.layer < index) {
                stack.push_back(node.layer);
            }
        }
    }
}

void AnimationGraph::collect_source_events(f32 previous_time, f32 current_time,
                                           const std::vector<u8>& reachable) {
    std::vector<AnimEvent> node_events;
    for (usize index = 0; index < nodes_.size(); ++index) {
        // A source node that nothing blends into the output is not playing, so its notifies
        // must not fire. Measured before this guard: a graph with a dead clip branch and a
        // live one delivered both branches' notifies on the same update.
        if (index >= reachable.size() || reachable[index] == 0) {
            continue;
        }
        const GraphNode& node = nodes_[index];
        // Sync followers do not emit notifies; the group leader owns them.
        if (node.sync_group != 0) {
            const GroupLeader* leader = group_leader(node.sync_group);
            if (leader != nullptr && static_cast<usize>(leader->node) != index) {
                continue;
            }
        }
        node_events.clear();
        switch (node.type) {
        case GraphNodeType::Clip: {
            const Clip* clip = clip_at(node.clip);
            if (clip == nullptr) {
                break;
            }
            const f32 duration = clip->duration;
            if (!(duration > 0.0f)) {
                break;
            }
            const f32 previous_local = wrap_clip_time(previous_time * node.play_rate, duration, node.loop);
            const f32 current_local = wrap_clip_time(current_time * node.play_rate, duration, node.loop);
            whale::anim::append_events(*clip, previous_local, current_local, node_events);
            break;
        }
        case GraphNodeType::Sequence: {
            const Clip* previous_clip = nullptr;
            const Clip* current_clip = nullptr;
            f32 previous_local = 0.0f;
            f32 current_local = 0.0f;
            if (!sequence_cursor(node, previous_time, previous_clip, previous_local) ||
                !sequence_cursor(node, current_time, current_clip, current_local)) {
                break;
            }
            if (previous_clip == current_clip && current_local >= previous_local) {
                whale::anim::append_events(*current_clip, previous_local, current_local, node_events);
            } else if (previous_clip == current_clip) {
                whale::anim::append_events(*previous_clip, previous_local, previous_clip->duration,
                                         node_events);
                whale::anim::append_events(*current_clip, 0.0f, current_local, node_events);
            } else {
                whale::anim::append_events(*previous_clip, previous_local, previous_clip->duration,
                                         node_events);
                whale::anim::append_events(*current_clip, -1.0f, current_local, node_events);
            }
            break;
        }
        case GraphNodeType::Blend1D: {
            u16 lower = kInvalidClip;
            u16 upper = kInvalidClip;
            f32 alpha = 0.0f;
            if (!blend_neighbours(node, lower, upper, alpha)) {
                break;
            }
            const Clip* lower_clip = clip_at(lower);
            if (lower_clip == nullptr || !(lower_clip->duration > 0.0f)) {
                break;
            }
            const f32 previous_local =
                wrap_clip_time(previous_time * node.play_rate, lower_clip->duration, node.loop);
            const f32 current_local =
                wrap_clip_time(current_time * node.play_rate, lower_clip->duration, node.loop);
            whale::anim::append_events(*lower_clip, previous_local, current_local, node_events);
            if (alpha > 0.0f && upper != lower) {
                const Clip* upper_clip = clip_at(upper);
                if (upper_clip != nullptr && upper_clip->duration > 0.0f) {
                    const f32 previous_upper =
                        wrap_clip_time(previous_time * node.play_rate, upper_clip->duration, node.loop);
                    const f32 current_upper =
                        wrap_clip_time(current_time * node.play_rate, upper_clip->duration, node.loop);
                    whale::anim::append_events(*upper_clip, previous_upper, current_upper, node_events);
                }
            }
            break;
        }
        case GraphNodeType::Blend2D: {
            std::vector<WeightedBlendSample> weights;
            if (!blend2d_weights(node, weights)) {
                break;
            }
            for (const WeightedBlendSample& entry : weights) {
                const Clip* clip = clip_at(entry.clip);
                if (clip == nullptr || !(clip->duration > 0.0f)) {
                    continue;
                }
                const f32 previous_local =
                    wrap_clip_time(previous_time * node.play_rate, clip->duration, node.loop);
                const f32 current_local =
                    wrap_clip_time(current_time * node.play_rate, clip->duration, node.loop);
                whale::anim::append_events(*clip, previous_local, current_local, node_events);
            }
            break;
        }
        case GraphNodeType::Layered:
        case GraphNodeType::Additive:
        case GraphNodeType::ExternalPose:
            break;
        }
        events_.insert(events_.end(), node_events.begin(), node_events.end());
    }
}

std::vector<AnimEvent> AnimationGraph::take_events() {
    std::vector<AnimEvent> result = std::move(events_);
    events_.clear();
    return result;
}

const Pose* AnimationGraph::node_pose(u16 index) const noexcept {
    if (!evaluated_ || index >= poses_.size()) {
        return nullptr;
    }
    return &poses_[index];
}

} // namespace whale::anim
