#pragma once

#include "whale/animation/Graph.h"
#include "whale/animation/Player.h"
#include "whale/animation/StateMachine.h"
#include "whale/core/Config.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whale::editor {

// A1 animation graph authoring model.
//
// The document is the editor-side graph: stable u64 node IDs, canvas positions,
// typed pins, and inline clip/transition authoring data. Compilation lowers it to
// the existing runtime (`whale::anim::AnimationGraph` plus `StateMachine`/`Player`
// for state-machine nodes); the compiler never introduces a second evaluator.
//
// Edges carry only pose wires. Clips and blend samples are referenced by name so
// a document survives a source reimport that changes clip array order.

enum class AnimNodeKind : u8 {
    Clip,
    Sequence,
    Blend1D,
    Layered,
    Additive,
    StateMachine,
    Output,
};

enum class AnimPinType : u8 {
    Pose,
};

struct AnimPinInfo {
    const char* name = "";
    AnimPinType type = AnimPinType::Pose;
    bool input = true;
};

[[nodiscard]] const char* anim_node_kind_name(AnimNodeKind kind);
[[nodiscard]] bool anim_node_kind_from_name(std::string_view name, AnimNodeKind& out);
[[nodiscard]] std::span<const AnimPinInfo> anim_node_pins(AnimNodeKind kind);
// The pin every composition node writes. All nodes use "Pose".
[[nodiscard]] const char* anim_output_pin_name();
[[nodiscard]] const char* anim_default_title(AnimNodeKind kind);

struct AnimBlendPoint {
    f32 position = 0.0f;
    std::string clip;
};

struct AnimCondition {
    std::string parameter;
    anim::CompareOp compare = anim::CompareOp::GreaterEqual;
    f32 value = 0.0f;
};

struct AnimTransition {
    std::string from;
    std::string to;
    std::vector<AnimCondition> conditions;
    f32 duration = 0.2f;
    u32 priority = 0;
    bool has_exit_time = false;
    f32 exit_time = 0.0f;
    bool reset_target = true;
    bool consume_trigger = false;
};

struct AnimState {
    std::string name;
    std::string clip;
    f32 speed = 1.0f;
    bool loop = true;
};

struct AnimParameter {
    std::string name;
    anim::ParameterType type = anim::ParameterType::Float;
    f32 default_float = 0.0f;
    bool default_bool = false;
};

struct AnimGraphNode {
    u64 id = 0;
    AnimNodeKind kind = AnimNodeKind::Clip;
    std::string title;
    f32 x = 0.0f;
    f32 y = 0.0f;

 // Clip / StateMachine state source.
    std::string clip;
    f32 play_rate = 1.0f;
    bool loop = true;

 // Sequence source list.
    std::vector<std::string> clips;

 // Blend1D samples and live axis position.
    std::vector<AnimBlendPoint> samples;
    f32 position = 0.0f;

 // Layered / Additive.
    f32 alpha = 1.0f;
 // Empty means "all bones at 1". Sizes other than the skeleton bone count are
 // reported by the compiler; short masks fall back to 1.
    std::vector<f32> mask;

 // StateMachine.
    std::vector<AnimState> states;
    std::vector<AnimTransition> transitions;
    u16 default_state = 0;

    [[nodiscard]] std::string display_title() const;
};

// One directed pose wire. `to_pin` names the destination input ("Base", "Layer",
// or "Pose" for the output node). From pins are always the node's "Pose" output.
struct AnimGraphEdge {
    u64 from = 0;
    u64 to = 0;
    std::string to_pin;
};

struct AnimGraphDiagnostic {
    enum class Severity : u8 {
        Error,
        Warning,
    };

    Severity severity = Severity::Error;
    u64 node = 0;
    std::string pin;
    std::string message;
};

class AnimGraphDocument {
public:
 // Fresh document with only the root Output node.
    static AnimGraphDocument make_empty();

    void clear();

    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    void set_name(std::string name) { name_ = std::move(name); }

 // Source glTF used to resolve clip names and to drive the preview.
    [[nodiscard]] const std::string& source() const noexcept { return source_; }
    void set_source(std::string source) { source_ = std::move(source); }

    [[nodiscard]] const std::vector<AnimGraphNode>& nodes() const noexcept { return nodes_; }
    [[nodiscard]] std::vector<AnimGraphNode>& nodes() noexcept { return nodes_; }
    [[nodiscard]] const std::vector<AnimGraphEdge>& edges() const noexcept { return edges_; }
    [[nodiscard]] const std::vector<AnimParameter>& parameters() const noexcept { return parameters_; }
    [[nodiscard]] std::vector<AnimParameter>& parameters() noexcept { return parameters_; }

    [[nodiscard]] u64 next_id() const noexcept { return next_id_; }
    [[nodiscard]] u64 output_node() const noexcept;

    [[nodiscard]] AnimGraphNode* find_node(u64 id) noexcept;
    [[nodiscard]] const AnimGraphNode* find_node(u64 id) const noexcept;

 // Creates a node with a fresh stable ID and kind-appropriate defaults. Adding a
 // second Output returns the existing root instead of creating a duplicate.
    u64 add_node(AnimNodeKind kind, f32 x, f32 y);
 // Removes the node and every incident edge. The Output node is not removable.
    bool remove_node(u64 id);

 // Connects a pose output to an input pin. The previous edge on the target input
 // is replaced. Returns false when the connection would create a cycle, the
 // pins do not exist, or the nodes are not pose producers/consumers.
    bool connect(u64 from, u64 to, std::string_view to_pin);
    bool disconnect_input(u64 to, std::string_view to_pin);
    bool disconnect(u64 from, u64 to, std::string_view to_pin);
    [[nodiscard]] const AnimGraphEdge* input_edge(u64 to, std::string_view to_pin) const noexcept;
    [[nodiscard]] u64 input_source(u64 to, std::string_view to_pin) const noexcept;

    void move_node(u64 id, f32 x, f32 y);

 // Returns the first error for a would-be connection without changing the graph.
    [[nodiscard]] bool can_connect(u64 from, u64 to, std::string_view to_pin,
                                   std::string* reason = nullptr) const;

    [[nodiscard]] std::vector<AnimGraphDiagnostic> validate(
        const std::vector<anim::Clip>* clips = nullptr,
        const anim::Skeleton* skeleton = nullptr) const;

 // Opt-in "one pose output feeds at most one pose input" validation.
 //

 // same pose output
 // no the reference code or fixtures were copied. Whale has no separate state-graph document,
 // so that commit's singleton-graph-kind rule reduces to the existing
 // add_node(Output) singleton; transition conditions are structured data, so the
 // malformed-literal rule has no host here. Only the single-consumer rule is ported.
 //
 // Default OFF: connect() keeps replacing a wire on a target input and every
 // existing document/test stays byte-for-byte v1. The switch is editor-only state
 // and is not serialized, so save_json/load_json/snapshot stay byte-stable.
    void set_single_consumer_validation(bool enabled) noexcept {
        single_consumer_validation_ = enabled;
    }
    [[nodiscard]] bool single_consumer_validation() const noexcept {
        return single_consumer_validation_;
    }

 // Versioned, diffable JSON. Numbers are written with round-trip precision and
 // arrays keep document order so a save/load round trip is byte stable.
    [[nodiscard]] std::string save_json() const;
    [[nodiscard]] static bool load_json(std::string_view text, AnimGraphDocument& out,
                                        std::string* error = nullptr);
    [[nodiscard]] bool save(const std::filesystem::path& path, std::string* error = nullptr) const;
    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);

 // Cheap snapshot used by the editor's local graph undo.
    [[nodiscard]] std::string snapshot() const { return save_json(); }
    bool restore(std::string_view snapshot, std::string* error = nullptr);

    [[nodiscard]] static bool is_valid_pin(std::string_view to_pin, AnimNodeKind kind);
    [[nodiscard]] static bool has_pose_output(AnimNodeKind kind);

private:
    [[nodiscard]] usize node_index(u64 id) const noexcept;
    [[nodiscard]] bool reaches(u64 from, u64 target) const;

    std::string name_ = "Untitled";
    std::string source_;
    u64 next_id_ = 1;
    std::vector<AnimGraphNode> nodes_;
    std::vector<AnimGraphEdge> edges_;
    std::vector<AnimParameter> parameters_;
    bool single_consumer_validation_ = false;
};

// A state-machine authoring node lowered to the runtime. The Player owns the
// clip clock and cross-fade; the graph node receives the resulting pose.
struct AnimCompiledStateMachine {
    u64 node = 0;
    u16 graph_node = anim::kInvalidGraphNode;
    anim::StateMachine machine;
    anim::Player player;
    anim::StateMachineRuntime runtime;
};

// Result of compiling an authoring graph. `ok` is false when any error
// diagnostic exists; the caller keeps its previous compiled graph in that case.
class AnimCompiledGraph {
public:
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] const std::vector<AnimGraphDiagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }
    [[nodiscard]] const std::vector<u64>& order() const noexcept { return order_; }
    [[nodiscard]] u16 runtime_node(u64 authoring_id) const noexcept;
    [[nodiscard]] const anim::AnimationGraph& graph() const noexcept { return graph_; }
    [[nodiscard]] anim::AnimationGraph& graph() noexcept { return graph_; }
    [[nodiscard]] const std::vector<AnimCompiledStateMachine>& state_machines() const noexcept {
        return state_machines_;
    }
    [[nodiscard]] std::vector<AnimCompiledStateMachine>& state_machines() noexcept {
        return state_machines_;
    }
    [[nodiscard]] const std::vector<AnimParameter>& parameter_defaults() const noexcept {
        return parameter_defaults_;
    }
    [[nodiscard]] anim::ParameterSet& parameters() noexcept { return parameters_; }
    [[nodiscard]] const anim::ParameterSet& parameters() const noexcept { return parameters_; }
    [[nodiscard]] const anim::Skeleton* skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] const std::vector<anim::Clip>* clips() const noexcept { return clips_; }

 // Binds the runtime to a source. Resets state machines and re-seeds parameters
 // from the document defaults.
    bool bind(const anim::Skeleton* skeleton, const std::vector<anim::Clip>* clips);

 // Advances state machines by `dt`, injects their poses, then evaluates the
 // graph at absolute `graph_time`. Paused previews pass dt = 0.
    bool evaluate(f32 graph_time, f32 dt, anim::Pose& out);

    [[nodiscard]] const anim::Pose* node_pose(u64 authoring_id) const noexcept;

private:
    friend AnimCompiledGraph compile_anim_graph(const AnimGraphDocument&, const anim::Skeleton&,
                                                const std::vector<anim::Clip>&);

    bool ok_ = false;
    anim::AnimationGraph graph_;
    std::vector<AnimCompiledStateMachine> state_machines_;
    std::vector<AnimParameter> parameter_defaults_;
    anim::ParameterSet parameters_;
    std::vector<std::pair<u64, u16>> node_indices_;
    std::vector<u64> order_;
    std::vector<AnimGraphDiagnostic> diagnostics_;
    const anim::Skeleton* skeleton_ = nullptr;
    const std::vector<anim::Clip>* clips_ = nullptr;
};

[[nodiscard]] AnimCompiledGraph compile_anim_graph(const AnimGraphDocument& document,
                                                   const anim::Skeleton& skeleton,
                                                   const std::vector<anim::Clip>& clips);

// Editor-side live preview: source loading, compile-with-last-good, playback clock,
// and live parameters. No ImGui or GPU state so it runs in headless tests.
class AnimGraphPreview {
public:
    [[nodiscard]] bool load_source(const std::filesystem::path& path, std::string* error = nullptr);
 // Test/integration entry point when an animation model already exists.
    void set_source_model(anim::Skeleton skeleton, std::vector<anim::Clip> clips);
    [[nodiscard]] bool has_source() const noexcept { return !skeleton_.empty(); }
    [[nodiscard]] const std::string& source_path() const noexcept { return source_path_; }
    [[nodiscard]] const anim::Skeleton& skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] const std::vector<anim::Clip>& clips() const noexcept { return clips_; }
    [[nodiscard]] const std::vector<std::string>& clip_names() const noexcept { return clip_names_; }

 // Recompiles the document. On error the previous compiled graph is retained
 // (last-good behaviour) and the new diagnostics are returned.
    bool compile(const AnimGraphDocument& document, std::string* error = nullptr);
    [[nodiscard]] bool compiled() const noexcept { return compiled_valid_; }
    [[nodiscard]] const AnimCompiledGraph& compiled_graph() const noexcept { return compiled_; }
    [[nodiscard]] const std::vector<AnimGraphDiagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }

    void set_playing(bool playing) noexcept { playing_ = playing; }
    [[nodiscard]] bool playing() const noexcept { return playing_; }
    void set_time_scale(f32 scale) noexcept { time_scale_ = scale; }
    [[nodiscard]] f32 time_scale() const noexcept { return time_scale_; }
    void set_time(f32 time) noexcept { time_ = time < 0.0f ? 0.0f : time; }
    [[nodiscard]] f32 time() const noexcept { return time_; }
    void reset_time() noexcept { time_ = 0.0f; }

 // Advances the clock when playing and evaluates. Returns false when no valid
 // compile or source is available.
    bool advance(f32 real_dt, anim::Pose& out);

    [[nodiscard]] anim::ParameterSet& parameters() { return compiled_.parameters(); }
    void set_float(std::string_view parameter, f32 value);
    void set_bool(std::string_view parameter, bool value);
    void set_trigger(std::string_view parameter);

private:
    void rebuild_clip_names();

    anim::Skeleton skeleton_;
    std::vector<anim::Clip> clips_;
    std::vector<std::string> clip_names_;
    std::string source_path_;
    AnimCompiledGraph compiled_;
    std::vector<AnimGraphDiagnostic> diagnostics_;
    bool compiled_valid_ = false;
    bool playing_ = true;
    f32 time_scale_ = 1.0f;
    f32 time_ = 0.0f;
};

} // namespace whale::editor
