#pragma once

#include "whale/sprout/Graph.h"

#include <string>
#include <string_view>
#include <vector>

namespace whale::sprout {

struct ParamInfo {
    const char* name = "";
    Param::Type type = Param::Type::Float;
    Param default_value{};
    const char* description = "";
};

struct NodeInfo {
    NodeKind kind = NodeKind::GridSampler;
    const char* id = "";
    const char* label = "";
    const char* category = "";
    u32 input_slots = 1;
    std::vector<ParamInfo> params;
};

[[nodiscard]] const std::vector<NodeInfo>& node_infos();
[[nodiscard]] const NodeInfo* node_info(NodeKind kind);
[[nodiscard]] const NodeInfo* node_info(std::string_view id);
[[nodiscard]] NodeKind node_kind_from_id(std::string_view id, bool* found = nullptr);
[[nodiscard]] std::string_view node_id(NodeKind kind);

// Creates the parameter map declared by the node schema. Loaders and the editor
// call this before applying overrides so every node has a complete schema.
[[nodiscard]] std::map<std::string, Param> default_params(NodeKind kind);

// Executes one node. `inputs` is dense and parallel to Node::inputs; missing
// slots contain an empty PointCloud. Returns false and fills `error` for
// invalid parameters or when a required surface/spline/subgraph is absent.
bool execute_node(const Graph& graph, const Node& node, const std::vector<NodeValue>& inputs,
                  ExecutionContext& context, NodeValue& out, std::string* error);

// Shared surface helpers, exposed for tests and the host adapters.
[[nodiscard]] bool surface_contains(const Surface& surface, f32 x, f32 z);
[[nodiscard]] bool surface_height(const Surface& surface, f32 x, f32 z, f32& height,
                                  Vec3* normal = nullptr);
[[nodiscard]] f32 surface_slope(const Surface& surface, f32 x, f32 z);


// 045b77de19c67466ae29d178a1137c185f1bc2ce (GridSampleGrassComponent.cpp,
// lines 3346-3356, 3360+, 3456-3459
//
// These are pure helpers used by the SurfaceSampler's opt-in clearance mask.
// The default sample path never calls them, so existing graphs keep their exact
// output unless the surface sampler sets exclusion_enabled = true.
[[nodiscard]] f32 grass_cut_strength(f32 gap, f32 max_gap, f32 fade_start);
[[nodiscard]] bool grass_outline_visible(const std::vector<Vec3>& points);
[[nodiscard]] std::vector<Vec3> grass_scale_outline(const std::vector<Vec3>& points,
                                                    f32 strength);
[[nodiscard]] u64 grass_exclusion_key(const std::vector<Vec3>& points, f32 min_z,
                                      f32 max_gap, f32 fade_start);

// Single-entry cache for exclusion answers. A new publish replaces the previous
// footprint, so storage stays bounded while unchanged footprints (same key) keep
// their last answer. Exposed so tests can verify keying and boundedness.
class GrassExclusionCache {
public:
    struct Answer {
        bool convex = true;
        f32 min_z = 0.0f;
    };

    [[nodiscard]] bool empty() const { return !valid_; }
    [[nodiscard]] usize size() const { return valid_ ? 1u : 0u; }
    [[nodiscard]] u64 hits() const { return hits_; }
    [[nodiscard]] u64 misses() const { return misses_; }
    [[nodiscard]] u64 publishes() const { return publishes_; }
    [[nodiscard]] u64 key() const { return key_; }

    [[nodiscard]] const Answer* find(u64 key) {
        if (valid_ && key_ == key) {
            ++hits_;
            return &answer_;
        }
        ++misses_;
        return nullptr;
    }

    const Answer& publish(u64 key, Answer answer) {
        key_ = key;
        answer_ = answer;
        valid_ = true;
        ++publishes_;
        return answer_;
    }

    void clear() {
        valid_ = false;
        key_ = 0;
        answer_ = Answer{};
    }

private:
    bool valid_ = false;
    u64 key_ = 0;
    Answer answer_{};
    u64 hits_ = 0;
    u64 misses_ = 0;
    u64 publishes_ = 0;
};

// Deterministic value-noise terrain used by the editor preview, samples, and
// tests. It is intentionally not the renderer's landscape so the Sprout module
// keeps building in the headless configuration.
[[nodiscard]] Surface make_demo_terrain_surface(f32 size = 1024.0f, u64 seed = 1337,
                                                f32 height_scale = 12.0f);

} // namespace whale::sprout
