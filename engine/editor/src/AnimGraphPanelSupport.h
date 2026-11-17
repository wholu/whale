#pragma once

// Shared helpers for the animation-graph panel translation units, split out of
// engine/editor/src/AnimGraphPanel.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The anonymous-namespace
// helper block moved here verbatim, still inside `namespace whale::editor`, with its
// definitions marked `inline`.

// The panel-facing helpers below need ImGui/EditorContext. The pure drag-snap
// decision helpers near the top of this header do not, so a headless test can
// define WHALE_ANIM_GRAPH_SNAP_ONLY before including this header and get only
// those pure helpers (the test build has no ImGui/UI include path).
#ifndef WHALE_ANIM_GRAPH_SNAP_ONLY
#include "whale/editor/EditorContext.h"
#endif

#include "whale/animation/Pose.h"
#include "whale/core/Log.h"
#include "whale/editor/AnimGraphDocument.h"

#ifndef WHALE_ANIM_GRAPH_SNAP_ONLY
#include "imgui.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whale::editor {

// One shared opt-in gate (inline => a single instance across the panel's
// translation units); default OFF keeps the legacy, unsnapped drag path.
inline bool& anim_node_snap_gate() noexcept {
    static bool enabled = false;
    return enabled;
}
inline void set_anim_node_snap_enabled(bool enabled) noexcept { anim_node_snap_gate() = enabled; }
inline bool anim_node_snap_enabled() noexcept { return anim_node_snap_gate(); }

namespace {


constexpr f32 kNodeWidth = 168.0f;
constexpr f32 kNodeHeader = 24.0f;
constexpr f32 kPinSpacing = 18.0f;
constexpr f32 kNodePadding = 8.0f;
constexpr f32 kPinRadius = 4.0f;
constexpr usize kUndoLimit = 64;

// --- Opt-in pin-aligned node drag snap --------------------------------------

// their pins line up with linked pins

// selection, no comment nodes and no culled-widget state; the pin geometry here
// is kNodeWidth/kNodeHeader/kPinSpacing and the grid step is the panel's 32
// instead of the reference's GridSnapSize. The gate defaults OFF, so v1 drag positions are
// byte-identical. No wire/ABI/serialized-format change (only float positions).
//
// These helpers are deliberately free-standing and ImGui-free so they can be
// exercised headlessly. All view pan/zoom inputs are accepted to keep the
// decision signature aligned with the panel's view state; Whale's absent
// comment/culling state is represented as absent candidates below.

struct AnimNodeSnapStats {
    usize candidates = 0;
    usize pin_alignments = 0;
    usize grid_fallbacks = 0;
    usize skipped = 0;
};

struct AnimNodeSnapResult {
    f32 x = 0.0f;
    f32 y = 0.0f;
    AnimNodeSnapStats stats;
};

// Pure pin geometry; `pin_graph_position` (ImVec2) below is built on these.
[[nodiscard]] inline usize anim_pin_row(const AnimGraphNode& node, const AnimPinInfo& pin) {
    usize row = 0;
    for (const AnimPinInfo& candidate : anim_node_pins(node.kind)) {
        if (candidate.input == pin.input) {
            if (std::strcmp(candidate.name, pin.name) == 0) {
                break;
            }
            ++row;
        }
    }
    return row;
}

[[nodiscard]] inline f32 anim_pin_offset_x(const AnimPinInfo& pin) {
    return pin.input ? 0.0f : kNodeWidth;
}

[[nodiscard]] inline f32 anim_pin_offset_y(const AnimGraphNode& node, const AnimPinInfo& pin) {
    return kNodeHeader + (static_cast<f32>(anim_pin_row(node, pin)) + 0.5f) * kPinSpacing;
}

// X is always grid-snapped. Y aligns to a linked pin's Y within half a grid
// cell of the unsnapped Y (target rounded to whole units), nearest candidate
// wins, otherwise Y falls back to the grid. Candidates come only from the
// dragged node's pins. With the gate OFF the input coordinates are returned
// unchanged and every stat is zero.
[[nodiscard]] inline AnimNodeSnapResult snap_dragged_node_position(
    f32 unsnapped_x, f32 unsnapped_y, const AnimGraphNode& dragged,
    const AnimGraphDocument& document, u64 selected_node, f32 grid_step,
    f32 view_pan_x, f32 view_pan_y, f32 view_zoom) {
    (void)view_pan_x; // no widget culling / comment nodes in Whale
    (void)view_pan_y;
    (void)view_zoom;
    AnimNodeSnapResult result{unsnapped_x, unsnapped_y, {}};
    if (!anim_node_snap_enabled() || !(grid_step > 0.0f)) {
        return result;
    }
    const auto snap_grid = [grid_step](f32 value) { return std::round(value / grid_step) * grid_step; };
    const f32 half_cell = grid_step * 0.5f;
    result.x = snap_grid(unsnapped_x);

    bool aligned = false;
    f32 best_y = 0.0f;
    f32 best_delta = 0.0f;
    for (const AnimPinInfo& pin : anim_node_pins(dragged.kind)) {
        bool produced_candidate = false;
        for (const AnimGraphEdge& edge : document.edges()) {
            u64 other_id = 0;
            bool matched = false;
            if (pin.input && edge.to == dragged.id && edge.to_pin == pin.name) {
                other_id = edge.from;
                matched = true;
            } else if (!pin.input && edge.from == dragged.id) {
                other_id = edge.to;
                matched = true;
            }
            if (!matched || other_id == 0) {
                continue;
            }
 // A link into the co-moving selection cannot anchor a snap. Whale's
 // single selection is the dragged node, so this rejects a linked
 // node that is itself the selected node.
            if (other_id == selected_node) {
                ++result.stats.skipped;
                continue;
            }
            const AnimGraphNode* other = document.find_node(other_id);
            if (other == nullptr) { // hidden / invalid / off-screen => absent candidate
                ++result.stats.skipped;
                continue;
            }
            const AnimPinInfo* other_pin = nullptr;
            for (const AnimPinInfo& candidate : anim_node_pins(other->kind)) {
                if (pin.input ? !candidate.input : candidate.input) {
                    if (!pin.input && edge.to_pin != candidate.name) {
                        continue;
                    }
                    other_pin = &candidate;
                    break;
                }
            }
            if (other_pin == nullptr) { // invalid pin => absent candidate
                ++result.stats.skipped;
                continue;
            }
            produced_candidate = true;
            ++result.stats.candidates;
            const f32 linked_pin_y = other->y + anim_pin_offset_y(*other, *other_pin);
            const f32 target_y = std::round(linked_pin_y - anim_pin_offset_y(dragged, pin));
            const f32 delta = std::fabs(unsnapped_y - target_y);
            if (delta < half_cell) {
                ++result.stats.pin_alignments;
                if (!aligned || delta < best_delta) {
                    aligned = true;
                    best_y = target_y;
                    best_delta = delta;
                }
            }
        }
        if (!produced_candidate) {
            ++result.stats.skipped; // hidden/off-screen pin analogue
        }
    }
    if (aligned) {
        result.y = best_y;
    } else {
        result.y = snap_grid(unsnapped_y);
        ++result.stats.grid_fallbacks;
    }
    return result;
}

#ifndef WHALE_ANIM_GRAPH_SNAP_ONLY

struct PinHit {
    bool valid = false;
    u64 node = 0;
    bool output = false;
    std::string pin;
};

struct NodeHit {
    bool valid = false;
    u64 node = 0;
    bool header = false;
};

[[nodiscard]] inline ImVec2 node_size(const AnimGraphNode& node) {
    usize inputs = 0;
    usize outputs = 0;
    for (const AnimPinInfo& pin : anim_node_pins(node.kind)) {
        if (pin.input) {
            ++inputs;
        } else {
            ++outputs;
        }
    }
    usize rows = std::max(inputs, outputs);
    if (rows == 0) {
        rows = 1;
    }
    return {kNodeWidth, kNodeHeader + static_cast<f32>(rows) * kPinSpacing + kNodePadding};
}

[[nodiscard]] inline ImVec2 pin_graph_position(const AnimGraphNode& node, const AnimPinInfo& pin) {
    return {node.x + anim_pin_offset_x(pin), node.y + anim_pin_offset_y(node, pin)};
}

[[nodiscard]] inline ImU32 node_color(AnimNodeKind kind) {
    switch (kind) {
    case AnimNodeKind::Clip:
        return IM_COL32(58, 104, 74, 255);
    case AnimNodeKind::Sequence:
        return IM_COL32(64, 96, 120, 255);
    case AnimNodeKind::Blend1D:
        return IM_COL32(72, 84, 126, 255);
    case AnimNodeKind::Layered:
        return IM_COL32(92, 72, 112, 255);
    case AnimNodeKind::Additive:
        return IM_COL32(112, 82, 62, 255);
    case AnimNodeKind::StateMachine:
        return IM_COL32(94, 64, 120, 255);
    case AnimNodeKind::Output:
        return IM_COL32(120, 100, 54, 255);
    }
    return IM_COL32(64, 64, 72, 255);
}

[[nodiscard]] inline ImU32 pin_color(bool input) {
    return input ? IM_COL32(120, 200, 150, 255) : IM_COL32(200, 176, 100, 255);
}

[[nodiscard]] inline PinHit hit_pin(const AnimGraphDocument& document, const ImVec2& mouse,
                             const ImVec2& origin, const ImVec2& pan, f32 zoom) {
    const std::vector<AnimGraphNode>& nodes = document.nodes();
    for (usize reverse = nodes.size(); reverse > 0; --reverse) {
        const AnimGraphNode& node = nodes[reverse - 1];
        for (const AnimPinInfo& pin : anim_node_pins(node.kind)) {
            const ImVec2 graph = pin_graph_position(node, pin);
            const ImVec2 screen{origin.x + pan.x + graph.x * zoom, origin.y + pan.y + graph.y * zoom};
            const f32 dx = mouse.x - screen.x;
            const f32 dy = mouse.y - screen.y;
            const f32 radius = kPinRadius * zoom + 5.0f;
            if (dx * dx + dy * dy <= radius * radius) {
                return {true, node.id, !pin.input, pin.name};
            }
        }
    }
    return {};
}

[[nodiscard]] inline NodeHit hit_node(const AnimGraphDocument& document, const ImVec2& mouse,
                               const ImVec2& origin, const ImVec2& pan, f32 zoom) {
    const std::vector<AnimGraphNode>& nodes = document.nodes();
    for (usize reverse = nodes.size(); reverse > 0; --reverse) {
        const AnimGraphNode& node = nodes[reverse - 1];
        const ImVec2 size = node_size(node);
        const f32 left = origin.x + pan.x + node.x * zoom;
        const f32 top = origin.y + pan.y + node.y * zoom;
        const f32 right = left + size.x * zoom;
        const f32 bottom = top + size.y * zoom;
        if (mouse.x >= left && mouse.x <= right && mouse.y >= top && mouse.y <= bottom) {
            return {true, node.id, mouse.y <= top + kNodeHeader * zoom};
        }
    }
    return {};
}

[[nodiscard]] inline f32 preview_length(const AnimGraphPreview& preview) {
    f32 length = 2.0f;
    for (const anim::Clip& clip : preview.clips()) {
        length = std::max(length, clip.duration);
    }
    return length;
}

[[nodiscard]] inline std::filesystem::path resolve_source(const EditorContext& context,
                                                   const std::string& source) {
    if (source.empty()) {
        return {};
    }
    std::filesystem::path path(source);
    if (path.is_absolute()) {
        return path;
    }
    std::error_code error;
    const std::filesystem::path rooted = context.assets.root() / path;
    if (!context.assets.root().empty() && std::filesystem::exists(rooted, error)) {
        return rooted;
    }
    return path;
}

[[nodiscard]] inline std::string stored_source(const EditorContext& context,
                                        const std::filesystem::path& path) {
    if (context.assets.root().empty()) {
        return path.generic_string();
    }
    std::error_code error;
    const std::filesystem::path relative = std::filesystem::relative(path, context.assets.root(), error);
    if (!error && !relative.empty() && relative.generic_string().rfind("..", 0) != 0) {
        return relative.generic_string();
    }
    return path.generic_string();
}

#endif // WHALE_ANIM_GRAPH_SNAP_ONLY

} // namespace

} // namespace whale::editor
