#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/sprout/PointCloud.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace whale::sprout {

using NodeId = u32;
inline constexpr NodeId kInvalidNode = 0xffffffffu;
inline constexpr u32 kMaxNodeInputs = 4;
inline constexpr u32 kMaxSubgraphDepth = 6;

// Built-in node identities. The string ids used by the serialized format are
// defined in Nodes.cpp and never change once shipped.
enum class NodeKind : u32 {
    SurfaceSampler = 0,
    VolumeSampler,
    SplineSampler,
    GridSampler,
    PoissonDisk,
    DensityFilter,
    AttributeSelect,
    AttributeMath,
    BoundsFilter,
    SelfPrune,
    TransformJitter,
    StaticMeshSpawner,
    FoliageSpawner,
    Subgraph,
};

struct Param {
    enum class Type : u8 { Float = 0, Int, Bool, String, Vec3, Vec4, Vec3List };

    Type type = Type::Float;
    std::variant<f32, i32, bool, std::string, whale::Vec3, whale::Vec4, std::vector<whale::Vec3>> value;

    static Param make_float(f32 v) { Param p; p.type = Type::Float; p.value = v; return p; }
    static Param make_int(i32 v) { Param p; p.type = Type::Int; p.value = v; return p; }
    static Param make_bool(bool v) { Param p; p.type = Type::Bool; p.value = v; return p; }
    static Param make_string(std::string v) {
        Param p;
        p.type = Type::String;
        p.value = std::move(v);
        return p;
    }
    static Param make_vec3(whale::Vec3 v) { Param p; p.type = Type::Vec3; p.value = v; return p; }
    static Param make_vec4(whale::Vec4 v) { Param p; p.type = Type::Vec4; p.value = v; return p; }
    static Param make_vec3_list(std::vector<whale::Vec3> v) {
        Param p;
        p.type = Type::Vec3List;
        p.value = std::move(v);
        return p;
    }

    [[nodiscard]] bool is_float() const { return type == Type::Float; }
    [[nodiscard]] bool is_int() const { return type == Type::Int; }
    [[nodiscard]] f32 as_float(f32 fallback = 0.0f) const;
    [[nodiscard]] i32 as_int(i32 fallback = 0) const;
    [[nodiscard]] bool as_bool(bool fallback = false) const;
    [[nodiscard]] std::string as_string(std::string fallback = {}) const;
    [[nodiscard]] whale::Vec3 as_vec3(whale::Vec3 fallback = {}) const;
    [[nodiscard]] whale::Vec4 as_vec4(whale::Vec4 fallback = {}) const;
    [[nodiscard]] const std::vector<whale::Vec3>& as_vec3_list() const;
};

struct Node {
    NodeId id = kInvalidNode;
    NodeKind kind = NodeKind::GridSampler;
    std::string name;
    bool enabled = true;
 // One slot per input; kInvalidNode means unconnected. Built-in nodes use
 // slot 0 for their main input stream.
    std::vector<NodeId> inputs;

    std::map<std::string, Param> params;

    [[nodiscard]] const Param* find_param(const std::string& key) const;
    [[nodiscard]] Param* find_param(const std::string& key);
    [[nodiscard]] f32 param_float(const std::string& key, f32 fallback) const;
    [[nodiscard]] i32 param_int(const std::string& key, i32 fallback) const;
    [[nodiscard]] bool param_bool(const std::string& key, bool fallback) const;
    [[nodiscard]] std::string param_string(const std::string& key, std::string fallback) const;
    [[nodiscard]] whale::Vec3 param_vec3(const std::string& key, whale::Vec3 fallback) const;
    [[nodiscard]] whale::Vec4 param_vec4(const std::string& key, whale::Vec4 fallback) const;
    [[nodiscard]] std::vector<whale::Vec3> param_vec3_list(const std::string& key) const;
};

// A CPU surface available to SurfaceSampler/GridSampler. Height, normal and
// splat callbacks are optional; a pure triangle mesh is sampled by vertical
// ray tests instead. Bounds are world-space.
struct Surface {
    std::string name;
    AABB bounds{};
    std::vector<whale::Vec3> vertices;
    std::vector<u32> indices;
    std::function<f32(f32, f32)> height_at;
    std::function<whale::Vec3(f32, f32)> normal_at;
    std::function<whale::Vec4(f32, f32)> splat_at;

    [[nodiscard]] bool valid() const { return bounds.is_valid(); }
};

// A graph value is either a point stream (samplers/filters) or spawned
// instances (spawners/subgraphs). Typed inputs keep point nodes from silently
// accepting instances.
using NodeValue = std::variant<PointCloud, InstanceSet>;

class Graph;

[[nodiscard]] const PointCloud* value_points(const NodeValue& value);
[[nodiscard]] PointCloud* value_points(NodeValue& value);
[[nodiscard]] const InstanceSet* value_instances(const NodeValue& value);
[[nodiscard]] InstanceSet* value_instances(NodeValue& value);

// Immutable input environment for one execution. Seeds are combined with node
// and element coordinates; `cell_bounds` is set when the streaming runtime asks
// the graph for one cell.
struct ExecutionContext {
    u64 seed = 1337;
    u32 worker_count = 1;
    u32 max_points = 2000000;
    u32 max_instances = 500000;
    u32 subgraph_depth = 0;
    bool align_to_normal = true;
    std::optional<AABB> cell_bounds;
    std::map<std::string, Surface> surfaces;
    std::map<std::string, std::vector<whale::Vec3>> splines;
    std::map<std::string, std::shared_ptr<const Graph>> subgraphs;
};

// ---- Opt-in finite/capped sampling guard (process-wide, default OFF) --------
//

// behavior; no code was copied. excludes
// non-finite triangles at sample time and caps rejection loops so sampling can
// neither accept NaN geometry nor spin/allocate without bound. Whale has no
// triangles, TRange or octree; the equivalent checks here apply to candidate
// point coordinates and to bounded conflict probes in the samplers.
// `ExecutionContext::max_points` is the analogue of the reference's clamped NumSamples.
//
// The switch is deliberately out-of-band: it is NOT part of ExecutionContext,
// Parameter, cached keys or the serialized graph. Gate OFF is byte-identical
// to v1 (no note() call executes, every counter stays zero). Counters are
// process-wide relaxed atomics; `reset_sprout_finite_guard_stats()` makes each
// test invocation independent.
struct SproutFiniteGuardStats {
    u64 excluded_non_finite = 0;
    u64 capped_loops = 0;
    u64 rejected_before_allocate = 0;
    u64 peak_bytes = 0;
};

namespace finite_guard_detail {

inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}

inline std::atomic<u64>& excluded_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

inline std::atomic<u64>& capped_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

inline std::atomic<u64>& rejected_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

inline std::atomic<u64>& peak_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

} // namespace finite_guard_detail

inline void set_sprout_finite_guard_enabled(bool enabled) noexcept {
    finite_guard_detail::gate().store(enabled, std::memory_order_relaxed);
}

[[nodiscard]] inline bool sprout_finite_guard_enabled() noexcept {
    return finite_guard_detail::gate().load(std::memory_order_relaxed);
}

inline void note_sprout_non_finite_excluded() noexcept {
    if (sprout_finite_guard_enabled()) {
        finite_guard_detail::excluded_counter().fetch_add(1, std::memory_order_relaxed);
    }
}

inline void note_sprout_loop_capped() noexcept {
    if (sprout_finite_guard_enabled()) {
        finite_guard_detail::capped_counter().fetch_add(1, std::memory_order_relaxed);
    }
}

inline void note_sprout_rejected_before_allocate() noexcept {
    if (sprout_finite_guard_enabled()) {
        finite_guard_detail::rejected_counter().fetch_add(1, std::memory_order_relaxed);
    }
}

// High-water mark only: published once per bounded pre-flight estimate, not a
// live heap probe. A CAS loop keeps it monotonic without a saturating fetch_max.
inline void note_sprout_peak_bytes(u64 bytes) noexcept {
    if (!sprout_finite_guard_enabled()) {
        return;
    }
    u64 observed = finite_guard_detail::peak_counter().load(std::memory_order_relaxed);
    while (bytes > observed &&
           !finite_guard_detail::peak_counter().compare_exchange_weak(
               observed, bytes, std::memory_order_relaxed)) {
    }
}

[[nodiscard]] inline SproutFiniteGuardStats sprout_finite_guard_stats() noexcept {
    return SproutFiniteGuardStats{
        finite_guard_detail::excluded_counter().load(std::memory_order_relaxed),
        finite_guard_detail::capped_counter().load(std::memory_order_relaxed),
        finite_guard_detail::rejected_counter().load(std::memory_order_relaxed),
        finite_guard_detail::peak_counter().load(std::memory_order_relaxed),
    };
}

inline void reset_sprout_finite_guard_stats() noexcept {
    finite_guard_detail::excluded_counter().store(0, std::memory_order_relaxed);
    finite_guard_detail::capped_counter().store(0, std::memory_order_relaxed);
    finite_guard_detail::rejected_counter().store(0, std::memory_order_relaxed);
    finite_guard_detail::peak_counter().store(0, std::memory_order_relaxed);
}

class Graph {
public:
    static constexpr u32 kFormatVersion = 1;

    std::vector<Node> nodes;
    NodeId output = kInvalidNode;

    [[nodiscard]] NodeId add_node(NodeKind kind, std::string name = {});
    bool remove_node(NodeId id);
    [[nodiscard]] Node* find_node(NodeId id);
    [[nodiscard]] const Node* find_node(NodeId id) const;

 // Wires `from` into input slot `slot` of `to`. Rejects missing nodes,
 // self-connections and out-of-range slots. Cycles are rejected by validate().
    bool connect(NodeId from, NodeId to, u32 slot = 0, std::string* error = nullptr);
    bool disconnect(NodeId to, u32 slot = 0);

 // Detects cycles, dangling inputs, disabled-node edges and a missing output.
    [[nodiscard]] bool validate(std::string* error = nullptr) const;

 // Deterministic topological order (lowest id first among ready nodes).
    [[nodiscard]] std::vector<NodeId> topological_order(std::string* error = nullptr) const;

 // Hash of structure and parameters. Node names and disabled state are
 // included so enabling a node invalidates cached downstream values.
    [[nodiscard]] u64 content_hash() const;

 // Starts a small demo graph whose output is a static-mesh spawner.
    void build_demo_forest();
};

struct ExecutionStats {
    u64 nodes_executed = 0;
    u64 cache_hits = 0;
    u64 points_generated = 0;
    u64 instances_generated = 0;
    f64 milliseconds = 0.0;
};

struct ExecutionResult {
    bool ok = false;
    std::string error;
    NodeValue value;
    ExecutionStats stats{};
};

// Executes a graph with a per-node result cache. The cache key includes the
// graph content hash, the seed tuple, the cell bounds and the upstream keys, so
// editing any parameter or changing the streaming cell invalidates exactly the
// affected nodes.
class GraphExecutor {
public:
    explicit GraphExecutor(ExecutionContext context);

    ExecutionResult execute(const Graph& graph, NodeId output = kInvalidNode);
    void clear_cache();

    [[nodiscard]] const ExecutionContext& context() const { return context_; }
    void set_context(ExecutionContext context);

private:
    struct CacheEntry {
        u64 key = 0;
        NodeValue value;
    };

    ExecutionContext context_;
    std::map<NodeId, CacheEntry> cache_;
    std::vector<NodeId> stack_;
    u64 current_graph_hash_ = 0;
    ExecutionStats stats_{};
};

// Hashes a param by type and value. Public so the editor can build cache keys
// for its own preview state.
[[nodiscard]] u64 param_hash(const Param& param);
[[nodiscard]] u64 node_param_hash(const Node& node);

} // namespace whale::sprout
