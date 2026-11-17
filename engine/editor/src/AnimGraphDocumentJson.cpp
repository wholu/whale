// AnimGraphDocumentJson.cpp - The JSON round-trip and the file save/load wrappers.
//
// Split out of engine/editor/src/AnimGraphDocument.cpp by the module-layout split
// lane. The definitions moved verbatim; the shared helpers now live in
// AnimGraphDocumentSupport.h.

#include "whale/editor/AnimGraphDocument.h"

#include "whale/animation/Sampler.h"
#include "whale/asset/Gltf.h"
#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <system_error>
#include <unordered_map>
#include <unordered_set>


#include "AnimGraphDocumentSupport.h"

namespace whale::editor {

std::string AnimGraphDocument::save_json() const {
    Json root = Json::make_object();
    root.set("format", Json::make_string(std::string(kFormatName)));
    root.set("version", Json::make_u64(kFormatVersion));
    root.set("name", Json::make_string(name_));
    root.set("source", Json::make_string(source_));
    root.set("next_id", Json::make_u64(next_id_));
    if (const u64 output = output_node(); output != 0) {
        root.set("output", Json::make_u64(output));
    } else {
        root.set("output", Json::make_null());
    }

    Json parameters = Json::make_array();
    for (const AnimParameter& parameter : parameters_) {
        Json item = Json::make_object();
        item.set("name", Json::make_string(parameter.name));
        item.set("type", Json::make_string(parameter_type_name(parameter.type)));
        item.set("default_float", Json::make_f32(parameter.default_float));
        item.set("default_bool", Json::make_bool(parameter.default_bool));
        parameters.push(std::move(item));
    }
    root.set("parameters", std::move(parameters));

    Json nodes = Json::make_array();
    for (const AnimGraphNode& node : nodes_) {
        Json item = Json::make_object();
        item.set("id", Json::make_u64(node.id));
        item.set("kind", Json::make_string(anim_node_kind_name(node.kind)));
        item.set("title", Json::make_string(node.title));
        item.set("x", Json::make_f32(node.x));
        item.set("y", Json::make_f32(node.y));
        switch (node.kind) {
        case AnimNodeKind::Clip:
            item.set("clip", Json::make_string(node.clip));
            item.set("play_rate", Json::make_f32(node.play_rate));
            item.set("loop", Json::make_bool(node.loop));
            break;
        case AnimNodeKind::Sequence: {
            Json clips = Json::make_array();
            for (const std::string& clip : node.clips) {
                clips.push(Json::make_string(clip));
            }
            item.set("clips", std::move(clips));
            item.set("play_rate", Json::make_f32(node.play_rate));
            item.set("loop", Json::make_bool(node.loop));
            break;
        }
        case AnimNodeKind::Blend1D: {
            Json samples = Json::make_array();
            for (const AnimBlendPoint& sample : node.samples) {
                Json pair = Json::make_object();
                pair.set("position", Json::make_f32(sample.position));
                pair.set("clip", Json::make_string(sample.clip));
                samples.push(std::move(pair));
            }
            item.set("samples", std::move(samples));
            item.set("position", Json::make_f32(node.position));
            item.set("play_rate", Json::make_f32(node.play_rate));
            item.set("loop", Json::make_bool(node.loop));
            break;
        }
        case AnimNodeKind::Layered: {
            Json mask = Json::make_array();
            for (const f32 weight : node.mask) {
                mask.push(Json::make_f32(weight));
            }
            item.set("alpha", Json::make_f32(node.alpha));
            item.set("mask", std::move(mask));
            break;
        }
        case AnimNodeKind::Additive:
            item.set("alpha", Json::make_f32(node.alpha));
            break;
        case AnimNodeKind::StateMachine: {
            Json states = Json::make_array();
            for (const AnimState& state : node.states) {
                Json value = Json::make_object();
                value.set("name", Json::make_string(state.name));
                value.set("clip", Json::make_string(state.clip));
                value.set("speed", Json::make_f32(state.speed));
                value.set("loop", Json::make_bool(state.loop));
                states.push(std::move(value));
            }
            item.set("states", std::move(states));
            Json transitions = Json::make_array();
            for (const AnimTransition& transition : node.transitions) {
                Json value = Json::make_object();
                value.set("from", Json::make_string(transition.from));
                value.set("to", Json::make_string(transition.to));
                Json conditions = Json::make_array();
                for (const AnimCondition& condition : transition.conditions) {
                    Json entry = Json::make_object();
                    entry.set("parameter", Json::make_string(condition.parameter));
                    entry.set("compare", Json::make_string(compare_name(condition.compare)));
                    entry.set("value", Json::make_f32(condition.value));
                    conditions.push(std::move(entry));
                }
                value.set("conditions", std::move(conditions));
                value.set("duration", Json::make_f32(transition.duration));
                value.set("priority", Json::make_u64(transition.priority));
                value.set("has_exit_time", Json::make_bool(transition.has_exit_time));
                value.set("exit_time", Json::make_f32(transition.exit_time));
                value.set("reset_target", Json::make_bool(transition.reset_target));
                value.set("consume_trigger", Json::make_bool(transition.consume_trigger));
                transitions.push(std::move(value));
            }
            item.set("transitions", std::move(transitions));
            item.set("default_state", Json::make_u64(node.default_state));
            break;
        }
        case AnimNodeKind::Output:
            break;
        }
        nodes.push(std::move(item));
    }
    root.set("nodes", std::move(nodes));

    Json edges = Json::make_array();
    for (const AnimGraphEdge& edge : edges_) {
        Json item = Json::make_object();
        item.set("from", Json::make_u64(edge.from));
        item.set("to", Json::make_u64(edge.to));
        item.set("to_pin", Json::make_string(edge.to_pin));
        edges.push(std::move(item));
    }
    root.set("edges", std::move(edges));

    std::string text;
    write_json(text, root, 0);
    text.push_back('\n');
    return text;
}

bool AnimGraphDocument::load_json(std::string_view text, AnimGraphDocument& out,
                                  std::string* error) {
    Json root;
    JsonParser parser(text);
    if (!parser.parse(root)) {
        if (error != nullptr) {
            *error = parser.error();
        }
        return false;
    }
    if (root.type != Json::Type::Object) {
        if (error != nullptr) {
            *error = "animation graph root is not an object";
        }
        return false;
    }
    if (json_string(root, "format") != kFormatName) {
        if (error != nullptr) {
            *error = "not an whale animation graph";
        }
        return false;
    }
    if (static_cast<u32>(json_u64(root, "version", 0)) != kFormatVersion) {
        if (error != nullptr) {
            *error = "unsupported animation graph version";
        }
        return false;
    }

    AnimGraphDocument document;
    document.name_ = json_string(root, "name", "Untitled");
    document.source_ = json_string(root, "source");
    document.next_id_ = json_u64(root, "next_id", 1);

    if (const Json* parameters = json_array(root, "parameters"); parameters != nullptr) {
        for (const Json& item : parameters->array) {
            if (item.type != Json::Type::Object) {
                continue;
            }
            AnimParameter parameter;
            parameter.name = json_string(item, "name");
            parameter.type = parameter_type_from_name(json_string(item, "type", "float"));
            parameter.default_float = json_f32(item, "default_float");
            parameter.default_bool = json_bool(item, "default_bool");
            document.parameters_.push_back(std::move(parameter));
        }
    }

    u64 maximum_id = 0;
    if (const Json* nodes = json_array(root, "nodes"); nodes != nullptr) {
        for (const Json& item : nodes->array) {
            if (item.type != Json::Type::Object) {
                continue;
            }
            const u64 id = json_u64(item, "id");
            AnimNodeKind kind = AnimNodeKind::Clip;
            if (id == 0 || !anim_node_kind_from_name(json_string(item, "kind"), kind)) {
                continue;
            }
            maximum_id = std::max(maximum_id, id);
            AnimGraphNode node;
            node.id = id;
            node.kind = kind;
            node.title = json_string(item, "title");
            node.x = json_f32(item, "x");
            node.y = json_f32(item, "y");
            switch (kind) {
            case AnimNodeKind::Clip:
                node.clip = json_string(item, "clip");
                node.play_rate = json_f32(item, "play_rate", 1.0f);
                node.loop = json_bool(item, "loop", true);
                break;
            case AnimNodeKind::Sequence:
                if (const Json* clips = json_array(item, "clips"); clips != nullptr) {
                    for (const Json& clip : clips->array) {
                        if (clip.type == Json::Type::String) {
                            node.clips.push_back(clip.string);
                        }
                    }
                }
                node.play_rate = json_f32(item, "play_rate", 1.0f);
                node.loop = json_bool(item, "loop", true);
                break;
            case AnimNodeKind::Blend1D:
                if (const Json* samples = json_array(item, "samples"); samples != nullptr) {
                    for (const Json& sample : samples->array) {
                        if (sample.type != Json::Type::Object) {
                            continue;
                        }
                        node.samples.push_back(
                            {json_f32(sample, "position"), json_string(sample, "clip")});
                    }
                }
                node.position = json_f32(item, "position");
                node.play_rate = json_f32(item, "play_rate", 1.0f);
                node.loop = json_bool(item, "loop", true);
                break;
            case AnimNodeKind::Layered:
                node.alpha = json_f32(item, "alpha", 1.0f);
                if (const Json* mask = json_array(item, "mask"); mask != nullptr) {
                    for (const Json& weight : mask->array) {
                        if (weight.type == Json::Type::Number) {
                            node.mask.push_back(static_cast<f32>(weight.number));
                        }
                    }
                }
                break;
            case AnimNodeKind::Additive:
                node.alpha = json_f32(item, "alpha", 1.0f);
                break;
            case AnimNodeKind::StateMachine:
                if (const Json* states = json_array(item, "states"); states != nullptr) {
                    for (const Json& state : states->array) {
                        if (state.type != Json::Type::Object) {
                            continue;
                        }
                        node.states.push_back({json_string(state, "name"),
                                               json_string(state, "clip"),
                                               json_f32(state, "speed", 1.0f),
                                               json_bool(state, "loop", true)});
                    }
                }
                if (const Json* transitions = json_array(item, "transitions");
                    transitions != nullptr) {
                    for (const Json& transition : transitions->array) {
                        if (transition.type != Json::Type::Object) {
                            continue;
                        }
                        AnimTransition value;
                        value.from = json_string(transition, "from");
                        value.to = json_string(transition, "to");
                        if (const Json* conditions = json_array(transition, "conditions");
                            conditions != nullptr) {
                            for (const Json& condition : conditions->array) {
                                if (condition.type != Json::Type::Object) {
                                    continue;
                                }
                                value.conditions.push_back(
                                    {json_string(condition, "parameter"),
                                     compare_from_name(json_string(condition, "compare", "equal")),
                                     json_f32(condition, "value")});
                            }
                        }
                        value.duration = json_f32(transition, "duration", 0.2f);
                        value.priority =
                            static_cast<u32>(json_u64(transition, "priority", 0));
                        value.has_exit_time = json_bool(transition, "has_exit_time", false);
                        value.exit_time = json_f32(transition, "exit_time");
                        value.reset_target = json_bool(transition, "reset_target", true);
                        value.consume_trigger = json_bool(transition, "consume_trigger", false);
                        node.transitions.push_back(std::move(value));
                    }
                }
                node.default_state =
                    static_cast<u16>(json_u64(item, "default_state", 0));
                break;
            case AnimNodeKind::Output:
                break;
            }
            document.nodes_.push_back(std::move(node));
        }
    }

    if (const Json* edges = json_array(root, "edges"); edges != nullptr) {
        for (const Json& item : edges->array) {
            if (item.type != Json::Type::Object) {
                continue;
            }
            AnimGraphEdge edge;
            edge.from = json_u64(item, "from");
            edge.to = json_u64(item, "to");
            edge.to_pin = json_string(item, "to_pin", "Pose");
            if (edge.from != 0 && edge.to != 0) {
                document.edges_.push_back(std::move(edge));
            }
        }
    }

    if (document.nodes_.empty()) {
        if (error != nullptr) {
            *error = "animation graph has no nodes";
        }
        return false;
    }
    if (document.output_node() == 0) {
        if (error != nullptr) {
            *error = "animation graph has no output node";
        }
        return false;
    }
    document.next_id_ = std::max(document.next_id_, maximum_id + 1);
    out = std::move(document);
    return true;
}

bool AnimGraphDocument::save(const std::filesystem::path& path, std::string* error) const {
    const std::string contents = save_json();
    return whale::core::write_file_atomic(
        path, std::span<const u8>(reinterpret_cast<const u8*>(contents.data()), contents.size()),
        error);
}

bool AnimGraphDocument::load(const std::filesystem::path& path, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path.string() + "'";
        }
        return false;
    }
    std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return load_json(contents, *this, error);
}

// The undo/redo restore is the same round trip as a file load: `snapshot()` wrote the JSON, so
// `restore()` parses it back into this document. Mirrors SceneDocument::restore, which has no
// extra reset step because the graph owns no registered extensions.
bool AnimGraphDocument::restore(std::string_view snapshot, std::string* error) {
    return load_json(snapshot, *this, error);
}

} // namespace whale::editor
