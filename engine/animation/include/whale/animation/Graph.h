#pragma once

#include "whale/animation/Blend2D.h"
#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"

#include <span>
#include <vector>

namespace whale::anim {

inline constexpr u16 kInvalidGraphNode = 0xFFFFu;

enum class GraphNodeType : u8 {
    Clip,
    Sequence,
    Blend1D,
    Blend2D,
    Layered,
    Additive,
    // Externally written source pose. The editor compiler uses this for a state
    // machine node, whose active pose is produced by a Player with its own clock.
    ExternalPose,
};

// One sample on a 1D axis. Positions are sorted when the node is added.
struct GraphBlendSample {
    f32 position = 0.0f;
    u16 clip = 0;
};

// One sample on the 2D locomotion plane.
struct GraphBlendSample2D {
    f32 x = 0.0f;
    f32 y = 0.0f;
    u16 clip = 0;
};

// Immutable graph node description. Node indices are topological: every input
// refers to an earlier node, so a single forward pass evaluates the graph and
// the result is independent of allocation or hash order.
struct GraphNode {
    GraphNodeType type = GraphNodeType::Clip;

    // Clip node.
    u16 clip = kInvalidClip;

    // Sequence/Blend1D clip lists. Sequence concatenates clips in declaration
    // order; Blend1D keeps its own `samples` and ignores `clips`.
    std::vector<u16> clips;
    std::vector<GraphBlendSample> samples;
    std::vector<GraphBlendSample2D> samples2d;

    // Layered/Additive inputs. `base` is the pose below, `layer` is the pose
    // blended or added on top.
    u16 base = kInvalidGraphNode;
    u16 layer = kInvalidGraphNode;

    // Layered per-bone mask (missing entries = 1) and layer alpha.
    std::vector<f32> mask;
    f32 alpha = 1.0f;
    // Bone count the mask was authored against. 0 means "not tracked", which
    // keeps the v1 span path; a nonzero value enables the opt-in BoneMask stale
    // check in the evaluator.
    u32 mask_bones = 0;

    // Blend1D axis position and Blend2D plane position.
    f32 position = 0.0f;
    f32 position_x = 0.0f;
    f32 position_y = 0.0f;

    f32 play_rate = 1.0f;
    bool loop = true;

    // ExternalPose node payload. The owner calls set_pose() before evaluate().
    Pose external;

    // Sync group. Zero means ungrouped. The first source node carrying a group
    // is its leader (lowest node index); later members follow the leader's
    // clip-local time using `sync_method`.
    u32 sync_group = 0;
    SyncMethod sync_method = SyncMethod::Marker;
};

// Deterministic animation composition graph. It owns no renderer, asset, or
// scene state: bind a skeleton and clip library, build nodes in topological
// order, and call evaluate() with a monotonic graph time. Source nodes emit
// events after the final pose is composed; the queue is sorted by
// (time, node index, declaration index) so dispatch order is stable.
class AnimationGraph {
public:
    void bind(const Skeleton* skeleton, const std::vector<Clip>* clips);

    // Source nodes ---------------------------------------------------------
    u16 add_clip(u16 clip, f32 play_rate = 1.0f, bool loop = true);
    u16 add_sequence(std::span<const u16> clips, f32 play_rate = 1.0f, bool loop = true);
    u16 add_blend1d(std::span<const GraphBlendSample> samples, f32 position, f32 play_rate = 1.0f,
                    bool loop = true);
    u16 add_blend2d(std::span<const GraphBlendSample2D> samples, f32 x, f32 y, f32 play_rate = 1.0f,
                    bool loop = true);

    // External pose source. The pose is written by the caller before evaluate();
    // an unset or size-mismatched pose evaluates to the bind pose.
    u16 add_external_pose();
    bool set_external_pose(u16 node, const Pose& pose);

    // Composition nodes ----------------------------------------------------
    u16 add_layered(u16 base, u16 layer, f32 alpha, std::span<const f32> mask);
    // The additive input is an absolute pose; the node converts it to a local
    // delta relative to the skeleton bind pose before applying `alpha`.
    u16 add_additive(u16 base, u16 additive, f32 alpha);

    // Runtime parameters ---------------------------------------------------
    bool set_alpha(u16 node, f32 alpha);
    bool set_position(u16 node, f32 position);
    bool set_position2d(u16 node, f32 x, f32 y);
    bool set_mask(u16 node, std::span<const f32> mask);
// Records the bone count the mask was authored against. A nonzero value makes
// the evaluator use the BoneMask path; 0 (the default) keeps the v1 span path
// byte-identical.
bool set_mask_bones(u16 node, u32 bone_count);

    // Joins a source node to a sync group. `group` 0 clears membership. The
    // first node in the group becomes the leader. Returns false for an invalid
    // node or a non-source node.
    bool set_sync_group(u16 node, u32 group, SyncMethod method = SyncMethod::Marker);

    // Evaluates every node in index order and writes the last node's pose to
    // `out`. Events from source nodes are queued for take_events().
    void evaluate(f32 time, Pose& out);

    [[nodiscard]] const std::vector<AnimEvent>& events() const noexcept { return events_; }
    [[nodiscard]] std::vector<AnimEvent> take_events();
    void clear_events() noexcept { events_.clear(); }

    [[nodiscard]] bool ready() const noexcept { return skeleton_ != nullptr && clips_ != nullptr; }
    [[nodiscard]] usize node_count() const noexcept { return nodes_.size(); }
    [[nodiscard]] const GraphNode& node(u16 index) const { return nodes_[index]; }
    // Pose produced by `index` in the most recent evaluate() call. Null before the
    // first evaluation. Used by editor debug views to preview a sub-node.
    [[nodiscard]] const Pose* node_pose(u16 index) const noexcept;
    [[nodiscard]] const Skeleton* skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] const std::vector<Clip>* clips() const noexcept { return clips_; }

private:
    struct SyncSource {
        const Clip* clip = nullptr;
        f32 time = 0.0f;
    };
    struct GroupLeader {
        u32 group = 0;
        u16 node = kInvalidGraphNode;
        SyncSource source;
    };

    [[nodiscard]] const Clip* clip_at(u16 index) const noexcept;
    [[nodiscard]] f32 total_sequence_duration(const GraphNode& node) const;
    [[nodiscard]] bool sequence_cursor(const GraphNode& node, f32 time, const Clip*& clip,
                                       f32& local_time) const;
    [[nodiscard]] bool blend_neighbours(const GraphNode& node, u16& lower, u16& upper, f32& alpha) const;
    [[nodiscard]] bool blend2d_weights(const GraphNode& node,
                                       std::vector<WeightedBlendSample>& weights) const;
    [[nodiscard]] bool is_source_node(GraphNodeType type) const noexcept;
    [[nodiscard]] SyncSource sync_source(const GraphNode& node, f32 time) const;
    void build_group_leaders(f32 time);
    [[nodiscard]] const GroupLeader* group_leader(u32 group) const;
    [[nodiscard]] f32 source_local_time(const Clip& target, const SyncSource& leader,
                                        SyncMethod method) const;

    void sample_clip_node(u16 clip, f32 time, f32 play_rate, bool loop, const SyncSource* leader,
                          SyncMethod method, Pose& out) const;
    void sample_blend1d(const GraphNode& node, f32 time, const SyncSource* leader, SyncMethod method,
                        Pose& out);
    void sample_blend2d(const GraphNode& node, f32 time, const SyncSource* leader, SyncMethod method,
                        Pose& out);
    // Marks every node whose pose can reach the output (the last node). Only those nodes
    // may emit: a source node that no Layered/Additive path references contributes nothing
    // to the final pose, so its notifies must not fire.
    void mark_reachable(std::vector<u8>& reachable) const;
    void collect_source_events(f32 previous_time, f32 current_time,
                               const std::vector<u8>& reachable);

    const Skeleton* skeleton_ = nullptr;
    const std::vector<Clip>* clips_ = nullptr;
    std::vector<GraphNode> nodes_;
    std::vector<Pose> poses_;
    std::vector<GroupLeader> group_leaders_;
    Pose scratch_;
    Pose delta_scratch_;
    std::vector<u8> reachable_;
    std::vector<AnimEvent> events_;
    f32 previous_time_ = 0.0f;
    bool evaluated_ = false;
};

} // namespace whale::anim
