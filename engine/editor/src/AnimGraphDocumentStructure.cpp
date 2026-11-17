// AnimGraphDocumentStructure.cpp - The document's node and connection bookkeeping.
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

AnimGraphDocument AnimGraphDocument::make_empty() {
    AnimGraphDocument document;
    (void)document.add_node(AnimNodeKind::Output, 420.0f, 160.0f);
    return document;
}

void AnimGraphDocument::clear() {
    name_ = "Untitled";
    source_.clear();
    next_id_ = 1;
    nodes_.clear();
    edges_.clear();
    parameters_.clear();
    (void)add_node(AnimNodeKind::Output, 420.0f, 160.0f);
}

usize AnimGraphDocument::node_index(u64 id) const noexcept {
    for (usize index = 0; index < nodes_.size(); ++index) {
        if (nodes_[index].id == id) {
            return index;
        }
    }
    return nodes_.size();
}

u64 AnimGraphDocument::output_node() const noexcept {
    for (const AnimGraphNode& node : nodes_) {
        if (node.kind == AnimNodeKind::Output) {
            return node.id;
        }
    }
    return 0;
}

AnimGraphNode* AnimGraphDocument::find_node(u64 id) noexcept {
    const usize index = node_index(id);
    return index < nodes_.size() ? &nodes_[index] : nullptr;
}

const AnimGraphNode* AnimGraphDocument::find_node(u64 id) const noexcept {
    const usize index = node_index(id);
    return index < nodes_.size() ? &nodes_[index] : nullptr;
}

u64 AnimGraphDocument::add_node(AnimNodeKind kind, f32 x, f32 y) {
    if (kind == AnimNodeKind::Output) {
        if (const u64 existing = output_node(); existing != 0) {
            return existing;
        }
    }
    AnimGraphNode node;
    node.id = next_id_++;
    node.kind = kind;
    node.x = x;
    node.y = y;
    switch (kind) {
    case AnimNodeKind::Clip:
        node.play_rate = 1.0f;
        node.loop = true;
        break;
    case AnimNodeKind::Sequence:
        node.play_rate = 1.0f;
        node.loop = true;
        break;
    case AnimNodeKind::Blend1D:
        node.play_rate = 1.0f;
        node.loop = true;
        node.position = 0.0f;
        break;
    case AnimNodeKind::Layered:
        node.alpha = 1.0f;
        break;
    case AnimNodeKind::Additive:
        node.alpha = 1.0f;
        break;
    case AnimNodeKind::StateMachine:
        node.states.push_back({"Idle", std::string{}, 1.0f, true});
        node.default_state = 0;
        break;
    case AnimNodeKind::Output:
        break;
    }
    nodes_.push_back(std::move(node));
    return nodes_.back().id;
}

bool AnimGraphDocument::remove_node(u64 id) {
    const usize index = node_index(id);
    if (index >= nodes_.size() || nodes_[index].kind == AnimNodeKind::Output) {
        return false;
    }
    nodes_.erase(nodes_.begin() + static_cast<isize>(index));
    std::erase_if(edges_, [id](const AnimGraphEdge& edge) { return edge.from == id || edge.to == id; });
    return true;
}

const AnimGraphEdge* AnimGraphDocument::input_edge(u64 to, std::string_view to_pin) const noexcept {
    for (const AnimGraphEdge& edge : edges_) {
        if (edge.to == to && edge.to_pin == to_pin) {
            return &edge;
        }
    }
    return nullptr;
}

u64 AnimGraphDocument::input_source(u64 to, std::string_view to_pin) const noexcept {
    const AnimGraphEdge* edge = input_edge(to, to_pin);
    return edge != nullptr ? edge->from : 0;
}

bool AnimGraphDocument::is_valid_pin(std::string_view to_pin, AnimNodeKind kind) {
    for (const AnimPinInfo& pin : anim_node_pins(kind)) {
        if (pin.input && to_pin == pin.name) {
            return true;
        }
    }
    return false;
}

bool AnimGraphDocument::has_pose_output(AnimNodeKind kind) {
    return kind != AnimNodeKind::Output;
}

bool AnimGraphDocument::reaches(u64 from, u64 target) const {
    if (from == target) {
        return true;
    }
    std::unordered_set<u64> visited;
    std::vector<u64> stack{from};
    while (!stack.empty()) {
        const u64 current = stack.back();
        stack.pop_back();
        if (!visited.insert(current).second) {
            continue;
        }
        for (const AnimGraphEdge& edge : edges_) {
            if (edge.from != current) {
                continue;
            }
            if (edge.to == target) {
                return true;
            }
            stack.push_back(edge.to);
        }
    }
    return false;
}

bool AnimGraphDocument::can_connect(u64 from, u64 to, std::string_view to_pin,
                                    std::string* reason) const {
    const AnimGraphNode* source = find_node(from);
    const AnimGraphNode* target = find_node(to);
    if (source == nullptr || target == nullptr) {
        if (reason != nullptr) {
            *reason = "node does not exist";
        }
        return false;
    }
    if (!has_pose_output(source->kind)) {
        if (reason != nullptr) {
            *reason = "source node has no pose output";
        }
        return false;
    }
    if (!is_valid_pin(to_pin, target->kind)) {
        if (reason != nullptr) {
            *reason = "target node has no '" + std::string(to_pin) + "' input";
        }
        return false;
    }
    if (from == to) {
        if (reason != nullptr) {
            *reason = "a node cannot consume its own pose";
        }
        return false;
    }
    // Adding from -> to closes a cycle when `to` is already upstream of `from`.
    if (reaches(to, from)) {
        if (reason != nullptr) {
            *reason = "connection would create a cycle";
        }
        return false;
    }
    // Opt-in single-consumer rule: a pose output may feed only one input.
    // A re-bind of the very same (from, to, to_pin) triple is a no-op replacement,
    // not a second bind, so it stays legal. Nothing is mutated here.
    if (single_consumer_validation_) {
        for (const AnimGraphEdge& edge : edges_) {
            if (edge.from != from || (edge.to == to && edge.to_pin == to_pin)) {
                continue;
            }
            if (reason != nullptr) {
                const AnimGraphNode* consumer = find_node(edge.to);
                const std::string consumer_name = consumer != nullptr
                                                      ? consumer->display_title()
                                                      : std::to_string(edge.to);
                *reason = "pose output of node " + std::to_string(from) +
                          " already feeds input '" + edge.to_pin + "' of node " +
                          std::to_string(edge.to) + " ('" + consumer_name + "')";
            }
            return false;
        }
    }
    return true;
}

bool AnimGraphDocument::connect(u64 from, u64 to, std::string_view to_pin) {
    // can_connect owns the whole refusal decision, including the opt-in
    // single-consumer guard above; a false result returns before any edge is erased
    // or appended, so a refused second bind leaves the graph untouched.
    if (!can_connect(from, to, to_pin, nullptr)) {
        return false;
    }
    std::erase_if(edges_, [to, to_pin](const AnimGraphEdge& edge) {
        return edge.to == to && edge.to_pin == to_pin;
    });
    edges_.push_back({from, to, std::string(to_pin)});
    return true;
}

bool AnimGraphDocument::disconnect_input(u64 to, std::string_view to_pin) {
    return std::erase_if(edges_, [to, to_pin](const AnimGraphEdge& edge) {
               return edge.to == to && edge.to_pin == to_pin;
           }) > 0;
}

bool AnimGraphDocument::disconnect(u64 from, u64 to, std::string_view to_pin) {
    return std::erase_if(edges_, [from, to, to_pin](const AnimGraphEdge& edge) {
               return edge.from == from && edge.to == to && edge.to_pin == to_pin;
           }) > 0;
}

void AnimGraphDocument::move_node(u64 id, f32 x, f32 y) {
    if (AnimGraphNode* node = find_node(id); node != nullptr) {
        node->x = x;
        node->y = y;
    }
}

} // namespace whale::editor
