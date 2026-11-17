#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/editor/AnimGraphDocument.h"
#include "test_framework.h"

#include <cmath>
#include <string>
#include <string_view>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

bool transform_near(const Transform& a, const Transform& b, f32 epsilon = 1.0e-5f) {
    return std::fabs(a.position.x - b.position.x) <= epsilon &&
           std::fabs(a.position.y - b.position.y) <= epsilon &&
           std::fabs(a.position.z - b.position.z) <= epsilon &&
           std::fabs(a.rotation.x - b.rotation.x) <= epsilon &&
           std::fabs(a.rotation.y - b.rotation.y) <= epsilon &&
           std::fabs(a.rotation.z - b.rotation.z) <= epsilon &&
           std::fabs(a.rotation.w - b.rotation.w) <= epsilon &&
           std::fabs(a.scale.x - b.scale.x) <= epsilon &&
           std::fabs(a.scale.y - b.scale.y) <= epsilon && std::fabs(a.scale.z - b.scale.z) <= epsilon;
}

bool pose_near(const anim::Pose& a, const anim::Pose& b, f32 epsilon = 1.0e-5f) {
    if (a.local.size() != b.local.size()) {
        return false;
    }
    for (usize index = 0; index < a.local.size(); ++index) {
        if (!transform_near(a.local[index], b.local[index], epsilon)) {
            return false;
        }
    }
    return true;
}

anim::Skeleton make_skeleton() {
    std::vector<anim::BoneDesc> descriptions(3);
    descriptions[0].name_hash = anim::hash_name("root");
    descriptions[1].name_hash = anim::hash_name("mid");
    descriptions[1].parent = 0;
    descriptions[1].bind_local.position = {0.0f, 1.0f, 0.0f};
    descriptions[2].name_hash = anim::hash_name("tip");
    descriptions[2].parent = 1;
    descriptions[2].bind_local.position = {0.0f, -0.5f, 0.0f};
    anim::Skeleton skeleton;
    CHECK(skeleton.build(descriptions));
    return skeleton;
}

anim::Clip make_clip(std::string name, anim::BoneIndex bone, f32 start, f32 end, f32 duration = 2.0f,
                     bool loop = true) {
    anim::Clip clip;
    clip.name = std::move(name);
    clip.duration = duration;
    clip.loop = loop;
    clip.root_bone = 0;
    anim::Track track;
    track.bone = bone;
    track.path = anim::TrackPath::Translation;
    track.interpolation = anim::Interpolation::Linear;
    track.times = {0.0f, duration};
    track.values = {Vec4{start, 0.0f, 0.0f, 0.0f}, Vec4{end, 0.0f, 0.0f, 0.0f}};
    clip.tracks.push_back(track);
    return clip;
}

bool has_error(const std::vector<AnimGraphDiagnostic>& diagnostics) {
    for (const AnimGraphDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == AnimGraphDiagnostic::Severity::Error) {
            return true;
        }
    }
    return false;
}

bool contains_message(const std::vector<AnimGraphDiagnostic>& diagnostics, std::string_view needle) {
    for (const AnimGraphDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.message.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

usize count_messages(const std::vector<AnimGraphDiagnostic>& diagnostics, std::string_view needle) {
    usize count = 0;
    for (const AnimGraphDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.message.find(needle) != std::string::npos) {
            ++count;
        }
    }
    return count;
}

} // namespace

TEST_CASE(editor_anim_graph_compile_matches_runtime) {
    const anim::Skeleton skeleton = make_skeleton();
    const std::vector<anim::Clip> clips = {make_clip("idle", 0, 0.0f, 2.0f),
                                           make_clip("walk", 2, 0.0f, 4.0f)};

    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 idle = document.add_node(AnimNodeKind::Clip, 0.0f, 0.0f);
    document.find_node(idle)->clip = "idle";
    const u64 walk = document.add_node(AnimNodeKind::Clip, 0.0f, 100.0f);
    document.find_node(walk)->clip = "walk";
    const u64 blend = document.add_node(AnimNodeKind::Blend1D, 200.0f, 0.0f);
    document.find_node(blend)->samples = {{0.0f, "idle"}, {1.0f, "walk"}};
    document.find_node(blend)->position = 0.5f;
    const u64 layered = document.add_node(AnimNodeKind::Layered, 400.0f, 0.0f);
    document.find_node(layered)->alpha = 0.5f;
    document.find_node(layered)->mask = {1.0f, 1.0f, 0.0f};
    const u64 additive = document.add_node(AnimNodeKind::Additive, 600.0f, 0.0f);
    document.find_node(additive)->alpha = 0.5f;
    const u64 output = document.output_node();

    REQUIRE(document.connect(blend, layered, "Base"));
    REQUIRE(document.connect(walk, layered, "Layer"));
    REQUIRE(document.connect(layered, additive, "Base"));
    REQUIRE(document.connect(idle, additive, "Additive"));
    REQUIRE(document.connect(additive, output, "Pose"));

    CHECK(document.validate(&clips, &skeleton).empty());

    const AnimCompiledGraph compiled = compile_anim_graph(document, skeleton, clips);
    REQUIRE(compiled.ok());
    CHECK(!has_error(compiled.diagnostics()));
    CHECK(compiled.order().size() == 6);
    CHECK(compiled.runtime_node(output) != anim::kInvalidGraphNode);
    CHECK(compiled.runtime_node(blend) != anim::kInvalidGraphNode);

    anim::AnimationGraph expected;
    expected.bind(&skeleton, &clips);
    const u16 expected_idle = expected.add_clip(0);
    const u16 expected_walk = expected.add_clip(1);
    const anim::GraphBlendSample samples[] = {{0.0f, 0}, {1.0f, 1}};
    const u16 expected_blend =
        expected.add_blend1d(std::span<const anim::GraphBlendSample>(samples, 2), 0.5f);
    const f32 mask[] = {1.0f, 1.0f, 0.0f};
    const u16 expected_layered =
        expected.add_layered(expected_blend, expected_walk, 0.5f, std::span<const f32>(mask, 3));
    (void)expected.add_additive(expected_layered, expected_idle, 0.5f);
    (void)expected_idle;

    anim::Pose expected_pose;
    expected.evaluate(0.75f, expected_pose);
    AnimCompiledGraph evaluated = compiled;
    anim::Pose actual_pose;
    REQUIRE(evaluated.evaluate(0.75f, 0.0f, actual_pose));
    CHECK(pose_near(expected_pose, actual_pose, 1.0e-5f));

    CHECK(evaluated.node_pose(blend) != nullptr);
    CHECK(evaluated.node_pose(additive) != nullptr);
}

TEST_CASE(editor_anim_graph_serialization_round_trip) {
    const anim::Skeleton skeleton = make_skeleton();
    const std::vector<anim::Clip> clips = {make_clip("idle", 0, 0.0f, 2.0f),
                                           make_clip("walk", 2, 0.0f, 4.0f)};

    AnimGraphDocument document = AnimGraphDocument::make_empty();
    document.set_name("Locomotion");
    document.set_source("assets/character.gltf");
    AnimParameter speed;
    speed.name = "speed";
    speed.type = anim::ParameterType::Float;
    document.parameters().push_back(speed);
    AnimParameter grounded;
    grounded.name = "grounded";
    grounded.type = anim::ParameterType::Bool;
    grounded.default_bool = true;
    document.parameters().push_back(grounded);

    const u64 idle = document.add_node(AnimNodeKind::Clip, 10.0f, 20.0f);
    document.find_node(idle)->clip = "idle";
    const u64 walk = document.add_node(AnimNodeKind::Clip, 10.0f, 140.0f);
    document.find_node(walk)->clip = "walk";
    const u64 sequence = document.add_node(AnimNodeKind::Sequence, 190.0f, 250.0f);
    document.find_node(sequence)->clips = {"idle", "walk"};
    const u64 blend = document.add_node(AnimNodeKind::Blend1D, 190.0f, 10.0f);
    document.find_node(blend)->samples = {{0.0f, "idle"}, {1.5f, "walk"}};
    document.find_node(blend)->position = 0.75f;
    const u64 layered = document.add_node(AnimNodeKind::Layered, 380.0f, 10.0f);
    document.find_node(layered)->alpha = 0.35f;
    document.find_node(layered)->mask = {0.0f, 1.0f, 1.0f};
    const u64 additive = document.add_node(AnimNodeKind::Additive, 560.0f, 10.0f);
    document.find_node(additive)->alpha = 0.25f;
    const u64 machine = document.add_node(AnimNodeKind::StateMachine, 380.0f, 260.0f);
    AnimGraphNode* machine_node = document.find_node(machine);
    machine_node->states = {{"Idle", "idle", 1.0f, true}, {"Run", "walk", 1.25f, false}};
    machine_node->default_state = 1;
    AnimTransition transition;
    transition.from = "Idle";
    transition.to = "Run";
    transition.duration = 0.15f;
    transition.priority = 3;
    transition.conditions.push_back({"speed", anim::CompareOp::GreaterEqual, 1.0f});
    transition.has_exit_time = true;
    transition.exit_time = 0.5f;
    transition.consume_trigger = true;
    machine_node->transitions.push_back(transition);

    const u64 output = document.output_node();
    REQUIRE(document.connect(blend, layered, "Base"));
    REQUIRE(document.connect(walk, layered, "Layer"));
    REQUIRE(document.connect(layered, additive, "Base"));
    REQUIRE(document.connect(sequence, additive, "Additive"));
    REQUIRE(document.connect(additive, output, "Pose"));

    const std::string first = document.save_json();
    AnimGraphDocument loaded;
    std::string error;
    REQUIRE(AnimGraphDocument::load_json(first, loaded, &error));
    const std::string second = loaded.save_json();
    CHECK(first == second);
    CHECK(loaded.name() == "Locomotion");
    CHECK(loaded.source() == "assets/character.gltf");
    CHECK(loaded.nodes().size() == document.nodes().size());
    CHECK(loaded.parameters().size() == 2);
    CHECK(loaded.parameters()[1].type == anim::ParameterType::Bool);
    const AnimGraphNode* loaded_machine = loaded.find_node(machine);
    REQUIRE(loaded_machine != nullptr);
    CHECK(loaded_machine->states.size() == 2);
    CHECK(loaded_machine->default_state == 1);
    REQUIRE(loaded_machine->transitions.size() == 1);
    CHECK(loaded_machine->transitions[0].conditions.size() == 1);
    CHECK(loaded_machine->transitions[0].priority == 3);
    CHECK(loaded_machine->transitions[0].has_exit_time);
    CHECK_NEAR(loaded_machine->transitions[0].exit_time, 0.5f, 1.0e-6f);

    // The state machine is not wired to the output; that is a warning, not an error.
    const std::vector<AnimGraphDiagnostic> diagnostics = loaded.validate(&clips, &skeleton);
    CHECK(!has_error(diagnostics));
}

TEST_CASE(editor_anim_graph_rejects_cycles_and_replaces_inputs) {
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 first = document.add_node(AnimNodeKind::Layered, 0.0f, 0.0f);
    const u64 second = document.add_node(AnimNodeKind::Layered, 200.0f, 0.0f);
    const u64 clip_a = document.add_node(AnimNodeKind::Clip, 0.0f, 200.0f);
    const u64 clip_b = document.add_node(AnimNodeKind::Clip, 0.0f, 300.0f);

    CHECK(document.connect(second, first, "Base"));
    CHECK(document.connect(second, first, "Layer"));
    std::string reason;
    CHECK(!document.can_connect(first, second, "Base", &reason));
    CHECK(reason.find("cycle") != std::string::npos);
    CHECK(!document.connect(first, second, "Base"));
    CHECK(document.input_source(first, "Base") == second);

    // A second wire to the same input replaces the first.
    CHECK(document.connect(clip_a, first, "Layer"));
    CHECK(document.input_source(first, "Layer") == clip_a);
    CHECK(document.connect(clip_b, first, "Layer"));
    CHECK(document.input_source(first, "Layer") == clip_b);

    // Removing a node removes every incident edge.
    CHECK(document.remove_node(second));
    CHECK(document.input_edge(first, "Base") == nullptr);
    CHECK(document.find_node(second) == nullptr);
    CHECK(!document.remove_node(document.output_node()));
}

TEST_CASE(editor_anim_graph_validation_reports_structural_errors) {
    const anim::Skeleton skeleton = make_skeleton();
    const std::vector<anim::Clip> clips = {make_clip("idle", 0, 0.0f, 2.0f)};

    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 output = document.output_node();
    const u64 clip = document.add_node(AnimNodeKind::Clip, 0.0f, 0.0f);
    document.find_node(clip)->clip = "missing_clip";
    const u64 layered = document.add_node(AnimNodeKind::Layered, 200.0f, 0.0f);
    REQUIRE(document.connect(clip, layered, "Base"));
    REQUIRE(document.connect(layered, output, "Pose"));

    const std::vector<AnimGraphDiagnostic> diagnostics = document.validate(&clips, &skeleton);
    CHECK(has_error(diagnostics));
    CHECK(contains_message(diagnostics, "unknown clip"));
    CHECK(contains_message(diagnostics, "Layer"));

    const AnimCompiledGraph compiled = compile_anim_graph(document, skeleton, clips);
    CHECK(!compiled.ok());
    CHECK(has_error(compiled.diagnostics()));

    document.find_node(clip)->clip = "idle";
    // The unknown-clip error is gone, but the Layer input is still missing.
    CHECK(!contains_message(document.validate(&clips, &skeleton), "unknown clip"));
    CHECK(contains_message(document.validate(&clips, &skeleton), "Layer"));
    const AnimCompiledGraph fixed = compile_anim_graph(document, skeleton, clips);
    CHECK(!fixed.ok());
    CHECK(contains_message(fixed.diagnostics(), "Layer"));

    REQUIRE(document.connect(clip, layered, "Layer"));
    CHECK(!has_error(document.validate(&clips, &skeleton)));
    const AnimCompiledGraph complete = compile_anim_graph(document, skeleton, clips);
    CHECK(complete.ok());
}

TEST_CASE(editor_anim_graph_state_machine_preview_transitions) {
    const anim::Skeleton skeleton = make_skeleton();
    const std::vector<anim::Clip> clips = {make_clip("idle", 0, 0.0f, 0.0f, 1.0f),
                                           make_clip("run", 0, 10.0f, 10.0f, 1.0f)};

    AnimGraphDocument document = AnimGraphDocument::make_empty();
    AnimParameter speed;
    speed.name = "speed";
    speed.type = anim::ParameterType::Float;
    document.parameters().push_back(speed);
    const u64 machine = document.add_node(AnimNodeKind::StateMachine, 0.0f, 0.0f);
    AnimGraphNode* node = document.find_node(machine);
    node->states = {{"Idle", "idle", 1.0f, true}, {"Run", "run", 1.0f, true}};
    node->default_state = 0;
    AnimTransition transition;
    transition.from = "Idle";
    transition.to = "Run";
    transition.duration = 0.0f;
    transition.conditions.push_back({"speed", anim::CompareOp::GreaterEqual, 1.0f});
    node->transitions.push_back(transition);
    REQUIRE(document.connect(machine, document.output_node(), "Pose"));

    AnimGraphPreview preview;
    preview.set_source_model(skeleton, clips);
    REQUIRE(preview.has_source());
    std::string error;
    REQUIRE(preview.compile(document, &error));
    REQUIRE(preview.compiled());

    anim::Pose pose;
    REQUIRE(preview.advance(0.016f, pose));
    CHECK_NEAR(pose.local[0].position.x, 0.0f, 1.0e-5f);
    REQUIRE(preview.compiled_graph().state_machines().size() == 1);
    CHECK(preview.compiled_graph().state_machines()[0].runtime.current == 0);

    preview.set_float("speed", 2.0f);
    REQUIRE(preview.advance(0.016f, pose));
    CHECK_NEAR(pose.local[0].position.x, 10.0f, 1.0e-5f);
    CHECK(preview.compiled_graph().state_machines()[0].runtime.current == 1);
}

TEST_CASE(editor_anim_graph_preview_keeps_last_good_compile) {
    const anim::Skeleton skeleton = make_skeleton();
    const std::vector<anim::Clip> clips = {make_clip("idle", 0, 0.0f, 2.0f)};

    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 clip = document.add_node(AnimNodeKind::Clip, 0.0f, 0.0f);
    document.find_node(clip)->clip = "idle";
    REQUIRE(document.connect(clip, document.output_node(), "Pose"));

    AnimGraphPreview preview;
    preview.set_source_model(skeleton, clips);
    std::string error;
    REQUIRE(preview.compile(document, &error));
    const usize compiled_nodes = preview.compiled_graph().graph().node_count();

    document.find_node(clip)->clip = "missing";
    CHECK(!preview.compile(document, &error));
    CHECK(!error.empty());
    CHECK(has_error(preview.diagnostics()));
    CHECK(preview.compiled());
    CHECK(preview.compiled_graph().graph().node_count() == compiled_nodes);

    anim::Pose pose;
    CHECK(preview.advance(0.0f, pose));
}

// --- Opt-in "one pose output feeds one pose input" validation -----------------
// Ported read-only from and in Whale
// style. The gate is default OFF, so these tests also pin the v1 behavior.

TEST_CASE(editor_anim_graph_single_consumer_v1_parity) {
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    REQUIRE(!document.single_consumer_validation());
    const u64 clip = document.add_node(AnimNodeKind::Clip, 0.0f, 0.0f);
    document.find_node(clip)->clip = "idle";
    const u64 layered = document.add_node(AnimNodeKind::Layered, 200.0f, 0.0f);
    const u64 additive = document.add_node(AnimNodeKind::Additive, 400.0f, 0.0f);

    CHECK(document.connect(clip, layered, "Base"));
    CHECK(document.connect(clip, additive, "Additive"));
    CHECK(document.edges().size() == 2);
    CHECK(document.input_source(layered, "Base") == clip);
    CHECK(document.input_source(additive, "Additive") == clip);

    // Fan-out from one source is not a diagnostic on the legacy path.
    CHECK(count_messages(document.validate(), "already feeds") == 0);
}

TEST_CASE(editor_anim_graph_single_consumer_refusal_leaves_graph_untouched) {
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 clip = document.add_node(AnimNodeKind::Clip, 0.0f, 0.0f);
    document.find_node(clip)->clip = "idle";
    const u64 layered = document.add_node(AnimNodeKind::Layered, 200.0f, 0.0f);
    const u64 additive = document.add_node(AnimNodeKind::Additive, 400.0f, 0.0f);
    const u64 output = document.output_node();
    REQUIRE(document.connect(clip, layered, "Base"));
    REQUIRE(document.connect(clip, additive, "Additive"));
    const std::string before = document.snapshot();

    document.set_single_consumer_validation(true);
    REQUIRE(document.single_consumer_validation());
    std::string reason;
    CHECK(!document.can_connect(clip, output, "Pose", &reason));
    CHECK(reason.find("already feeds") != std::string::npos);
    // The first consumer's node and pin are named in the reason.
    CHECK(reason.find(std::to_string(layered)) != std::string::npos);
    CHECK(reason.find("Base") != std::string::npos);

    CHECK(!document.connect(clip, output, "Pose"));
    CHECK(document.edges().size() == 2);
    CHECK(document.input_source(layered, "Base") == clip);
    CHECK(document.input_source(additive, "Additive") == clip);
    CHECK(document.snapshot() == before);
    document.set_single_consumer_validation(false);
}

TEST_CASE(editor_anim_graph_single_consumer_loaded_document_diagnostic) {
    // load_json appends edges directly and never calls connect(), so this is the
    // wire a hand-authored or restored document can reach.
    constexpr std::string_view json = R"json({
  "format": "whale-anim-graph",
  "version": 1,
  "name": "Loaded",
  "source": "",
  "next_id": 5,
  "output": 1,
  "parameters": [],
  "nodes": [
    {"id": 1, "kind": "output", "title": "", "x": 420, "y": 160},
    {"id": 2, "kind": "clip", "title": "", "x": 0, "y": 0, "clip": "idle", "play_rate": 1, "loop": true},
    {"id": 3, "kind": "layered", "title": "", "x": 200, "y": 0, "alpha": 1, "mask": []}
  ],
  "edges": [
    {"from": 2, "to": 3, "to_pin": "Base"},
    {"from": 2, "to": 3, "to_pin": "Layer"},
    {"from": 3, "to": 1, "to_pin": "Pose"}
  ]
})json";

    AnimGraphDocument loaded;
    std::string error;
    REQUIRE(AnimGraphDocument::load_json(json, loaded, &error));
    REQUIRE(loaded.edges().size() == 3);

    const std::vector<AnimGraphDiagnostic> off = loaded.validate();
    CHECK(count_messages(off, "already feeds") == 0);

    // The switch is not serialized; opt in after the load (restore() takes the
    // same path) and revalidate.
    loaded.set_single_consumer_validation(true);
    const std::vector<AnimGraphDiagnostic> on = loaded.validate();
    CHECK(on.size() == off.size() + 1);
    CHECK(count_messages(on, "already feeds") == 1);

    const AnimGraphDiagnostic* fanout = nullptr;
    for (const AnimGraphDiagnostic& diagnostic : on) {
        if (diagnostic.message.find("already feeds") != std::string::npos) {
            CHECK(fanout == nullptr); // exactly one diagnostic for this source
            fanout = &diagnostic;
        }
    }
    REQUIRE(fanout != nullptr);
    CHECK(fanout->severity == AnimGraphDiagnostic::Severity::Error);
    CHECK(fanout->node == 2);
    CHECK(fanout->pin == "Pose");
    CHECK(fanout->message.find("Base") != std::string::npos);

    loaded.set_single_consumer_validation(false);
    CHECK(count_messages(loaded.validate(), "already feeds") == 0);
}

TEST_CASE(editor_anim_graph_single_consumer_kill_switch_and_distinct_triples) {
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 clip = document.add_node(AnimNodeKind::Clip, 0.0f, 0.0f);
    document.find_node(clip)->clip = "idle";
    const u64 layered = document.add_node(AnimNodeKind::Layered, 200.0f, 0.0f);
    const u64 additive = document.add_node(AnimNodeKind::Additive, 400.0f, 0.0f);
    const u64 output = document.output_node();
    REQUIRE(document.connect(clip, layered, "Base"));
    REQUIRE(document.connect(clip, additive, "Additive"));

    document.set_single_consumer_validation(true);
    std::string reason;
    CHECK(!document.can_connect(clip, output, "Pose", &reason));
    CHECK(reason.find("already feeds") != std::string::npos);

    // Kill switch: with the gate off the third wire is accepted.
    document.set_single_consumer_validation(false);
    CHECK(document.connect(clip, output, "Pose"));
    CHECK(document.edges().size() == 3);
    CHECK(document.input_source(output, "Pose") == clip);

    // Re-entry: toggling back on resumes the refusal.
    document.set_single_consumer_validation(true);
    CHECK(!document.can_connect(clip, output, "Pose", &reason));
    CHECK(reason.find("already feeds") != std::string::npos);

    // A fresh source may still bind a distinct (from, to, to_pin) triple.
    const u64 walk = document.add_node(AnimNodeKind::Clip, 0.0f, 300.0f);
    document.find_node(walk)->clip = "walk";
    CHECK(document.connect(walk, layered, "Base"));
    CHECK(document.input_source(layered, "Base") == walk);
    CHECK(document.connect(walk, layered, "Base")); // same triple: no-op replacement
    // But that source cannot also feed a second input while the gate is on.
    CHECK(!document.can_connect(walk, additive, "Additive", &reason));
    CHECK(reason.find("already feeds") != std::string::npos);

    document.set_single_consumer_validation(false);
}

TEST_CASE(editor_anim_graph_single_consumer_output_singleton_parity) {
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 output = document.output_node();
    REQUIRE(output != 0);
    const usize nodes_before = document.nodes().size();

    const u64 again_off = document.add_node(AnimNodeKind::Output, 10.0f, 10.0f);
    CHECK(again_off == output);
    CHECK(document.nodes().size() == nodes_before);

    document.set_single_consumer_validation(true);
    const u64 again_on = document.add_node(AnimNodeKind::Output, 20.0f, 20.0f);
    CHECK(again_on == output);
    CHECK(document.nodes().size() == nodes_before);
    document.set_single_consumer_validation(false);
}

// --- Opt-in pin-aligned node drag snap ------------

// pins the v1 (unsnapped) drag path. The test target links no ImGui/UI headers,
// so the support header is included in pure mode and the tests use the pure
// pin-offset helpers (`pin_graph_position` itself returns an ImVec2 and lives
// behind the panel's ImGui dependency).
#define WHALE_ANIM_GRAPH_SNAP_ONLY
// Supplies the inline `anim_node_pins` definition used by the pure snap helper.
// It has no ImGui dependency, unlike the panel-facing part of the support header.
#include "AnimGraphDocumentSupport.h"
#include "AnimGraphPanelSupport.h"
#undef WHALE_ANIM_GRAPH_SNAP_ONLY

namespace {

struct SnapGateGuard {
    bool previous = false;

    explicit SnapGateGuard(bool enabled)
        : previous(anim_node_snap_enabled()) {
        set_anim_node_snap_enabled(enabled);
    }
    ~SnapGateGuard() { set_anim_node_snap_enabled(previous); }
};

} // namespace

TEST_CASE(editor_anim_graph_drag_snap_gate_off_parity) {
    CHECK(!anim_node_snap_enabled()); // default OFF
    const SnapGateGuard off(false);
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 clip = document.add_node(AnimNodeKind::Clip, 0.0f, 0.0f);
    const AnimGraphNode* node = document.find_node(clip);
    REQUIRE(node != nullptr);

    const AnimNodeSnapResult result = snap_dragged_node_position(
        137.3f, 89.6f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(result.x, 137.3f, 1.0e-6f);
    CHECK_NEAR(result.y, 89.6f, 1.0e-6f);
    CHECK(result.stats.candidates == 0);
    CHECK(result.stats.pin_alignments == 0);
    CHECK(result.stats.grid_fallbacks == 0);
    CHECK(result.stats.skipped == 0);
}

TEST_CASE(editor_anim_graph_drag_snap_aligns_linked_pin) {
    const SnapGateGuard on(true);
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    // Source output pin Y = 167 + 33 = 200. Dragged row-0 "Base" pin offset is
    // 33, so the aligned target Y is 167 (unsnapped 170 is 3 away, < 16).
    const u64 source = document.add_node(AnimNodeKind::Clip, 0.0f, 167.0f);
    const u64 dragged = document.add_node(AnimNodeKind::Layered, 0.0f, 170.0f);
    REQUIRE(document.connect(source, dragged, "Base"));
    const AnimGraphNode* node = document.find_node(dragged);
    REQUIRE(node != nullptr);

    // Pure counterpart of pin_graph_position(): both row-0 pins sit 33 below
    // their node's top (kNodeHeader 24 + half of kPinSpacing 18).
    const AnimPinInfo source_pin = anim_node_pins(AnimNodeKind::Clip)[0];
    const AnimPinInfo base_pin = anim_node_pins(AnimNodeKind::Layered)[0];
    CHECK_NEAR(anim_pin_offset_y(*document.find_node(source), source_pin), 33.0f, 1.0e-6f);
    CHECK_NEAR(anim_pin_offset_y(*node, base_pin), 33.0f, 1.0e-6f);

    const AnimNodeSnapResult result = snap_dragged_node_position(
        137.3f, 170.0f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(result.x, 128.0f, 1.0e-6f); // 137.3 -> grid 128
    CHECK_NEAR(result.y, 167.0f, 1.0e-6f);
    CHECK(result.stats.candidates == 1);
    CHECK(result.stats.pin_alignments == 1);
    CHECK(result.stats.grid_fallbacks == 0);
}

TEST_CASE(editor_anim_graph_drag_snap_threshold_and_grid_fallback) {
    const SnapGateGuard on(true);
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 source = document.add_node(AnimNodeKind::Clip, 0.0f, 167.0f);
    const u64 dragged = document.add_node(AnimNodeKind::Layered, 0.0f, 170.0f);
    REQUIRE(document.connect(source, dragged, "Base"));
    const AnimGraphNode* node = document.find_node(dragged);
    REQUIRE(node != nullptr);

    // Exactly half a grid cell (|183 - 167| == 16) does not align; grid Y 192.
    const AnimNodeSnapResult outside = snap_dragged_node_position(
        137.3f, 183.0f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(outside.y, 192.0f, 1.0e-6f);
    CHECK(outside.stats.pin_alignments == 0);
    CHECK(outside.stats.grid_fallbacks == 1);

    // Just inside the threshold (|182.9 - 167| == 15.9) aligns instead.
    const AnimNodeSnapResult inside = snap_dragged_node_position(
        137.3f, 182.9f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(inside.y, 167.0f, 1.0e-6f);
    CHECK(inside.stats.pin_alignments == 1);
    CHECK(inside.stats.grid_fallbacks == 0); // stats are per call, not cumulative
}

TEST_CASE(editor_anim_graph_drag_snap_nearest_candidate_wins) {
    const SnapGateGuard on(true);
    // The dragged node's row-0 output pin links into two Layered inputs, giving
    // two candidates with whole-unit targets 167 (delta 5) and 197 (delta 25).
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 near = document.add_node(AnimNodeKind::Layered, 0.0f, 167.0f);
    const u64 far = document.add_node(AnimNodeKind::Layered, 0.0f, 197.0f);
    const u64 moved = document.add_node(AnimNodeKind::Clip, 0.0f, 172.0f);
    REQUIRE(document.connect(moved, near, "Base"));
    REQUIRE(document.connect(moved, far, "Base"));
    const AnimGraphNode* node = document.find_node(moved);
    REQUIRE(node != nullptr);

    const AnimNodeSnapResult result = snap_dragged_node_position(
        137.3f, 172.0f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(result.y, 167.0f, 1.0e-6f); // delta 5 beats delta 25
    CHECK(result.stats.candidates == 2);
    CHECK(result.stats.pin_alignments == 1);
}

TEST_CASE(editor_anim_graph_drag_snap_filters_selected_and_absent_pins) {
    const SnapGateGuard on(true);
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 selected = document.add_node(AnimNodeKind::Layered, 0.0f, 167.0f);
    const u64 dragged = document.add_node(AnimNodeKind::Layered, 0.0f, 200.0f);
    REQUIRE(document.connect(dragged, selected, "Base"));
    const AnimGraphNode* node = document.find_node(dragged);
    REQUIRE(node != nullptr);

    // The only link goes into the selected (co-moving) node; the "Layer" pin
    // has no link (absent candidate). Neither can anchor the snap.
    const AnimNodeSnapResult result = snap_dragged_node_position(
        137.3f, 172.0f, *node, document, selected, 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK(result.stats.candidates == 0);
    CHECK(result.stats.pin_alignments == 0);
    CHECK(result.stats.skipped >= 1);
    CHECK(result.stats.grid_fallbacks == 1);
    CHECK_NEAR(result.x, 128.0f, 1.0e-6f);
    CHECK_NEAR(result.y, 160.0f, 1.0e-6f); // round(172 / 32) = 5 -> 160
}

TEST_CASE(editor_anim_graph_drag_snap_whole_unit_and_idempotent) {
    const SnapGateGuard on(true);
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 source = document.add_node(AnimNodeKind::Clip, 0.0f, 167.7f);
    const u64 dragged = document.add_node(AnimNodeKind::Layered, 0.0f, 170.0f);
    REQUIRE(document.connect(source, dragged, "Base"));
    const AnimGraphNode* node = document.find_node(dragged);
    REQUIRE(node != nullptr);

    // 167.7 + 33 = 200.7 linked pin Y; target = round(200.7 - 33) = 168 exactly.
    const AnimNodeSnapResult first = snap_dragged_node_position(
        137.3f, 170.0f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(first.y, 168.0f, 1.0e-6f);
    const AnimNodeSnapResult again = snap_dragged_node_position(
        137.3f, 170.0f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(again.x, first.x, 1.0e-6f);
    CHECK_NEAR(again.y, first.y, 1.0e-6f);
    document.move_node(dragged, first.x, first.y);
    const AnimNodeSnapResult after_move = snap_dragged_node_position(
        137.3f, 170.0f, *document.find_node(dragged), document, document.output_node(), 32.0f,
        0.0f, 0.0f, 1.0f);
    CHECK_NEAR(after_move.x, first.x, 1.0e-6f);
    CHECK_NEAR(after_move.y, first.y, 1.0e-6f);
}

TEST_CASE(editor_anim_graph_drag_snap_round_trip_and_compile) {
    const anim::Skeleton skeleton = make_skeleton();
    const std::vector<anim::Clip> clips = {make_clip("idle", 0, 0.0f, 2.0f)};
    const SnapGateGuard on(true);
    AnimGraphDocument document = AnimGraphDocument::make_empty();
    const u64 source = document.add_node(AnimNodeKind::Clip, 0.0f, 167.0f);
    document.find_node(source)->clip = "idle";
    const u64 layer_clip = document.add_node(AnimNodeKind::Clip, 0.0f, 300.0f);
    document.find_node(layer_clip)->clip = "idle";
    const u64 dragged = document.add_node(AnimNodeKind::Layered, 137.3f, 170.0f);
    REQUIRE(document.connect(source, dragged, "Base"));
    REQUIRE(document.connect(layer_clip, dragged, "Layer"));
    REQUIRE(document.connect(dragged, document.output_node(), "Pose"));
    const AnimGraphNode* node = document.find_node(dragged);
    REQUIRE(node != nullptr);

    const AnimNodeSnapResult snapped = snap_dragged_node_position(
        137.3f, 170.0f, *node, document, document.output_node(), 32.0f, 0.0f, 0.0f, 1.0f);
    CHECK_NEAR(snapped.x, 128.0f, 1.0e-6f);
    CHECK_NEAR(snapped.y, 167.0f, 1.0e-6f);
    document.move_node(dragged, snapped.x, snapped.y);

    const std::string json = document.save_json();
    AnimGraphDocument loaded;
    std::string error;
    REQUIRE(AnimGraphDocument::load_json(json, loaded, &error));
    const AnimGraphNode* restored = loaded.find_node(dragged);
    REQUIRE(restored != nullptr);
    CHECK_NEAR(restored->x, snapped.x, 1.0e-6f);
    CHECK_NEAR(restored->y, snapped.y, 1.0e-6f);
    const AnimCompiledGraph compiled = compile_anim_graph(loaded, skeleton, clips);
    CHECK(compiled.ok());
    CHECK(std::none_of(compiled.diagnostics().begin(), compiled.diagnostics().end(),
                       [](const AnimGraphDiagnostic& diagnostic) {
                           return diagnostic.severity == AnimGraphDiagnostic::Severity::Error;
                       }));
}
