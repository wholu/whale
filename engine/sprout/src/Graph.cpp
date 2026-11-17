#include "whale/sprout/Graph.h"

#include "whale/sprout/Nodes.h"
#include "whale/sprout/Rng.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <set>

namespace whale::sprout {
namespace {

u64 hash_float_bits(f32 value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return mix64(static_cast<u64>(bits) ^ 0xA5A5D3C1ull);
}

u64 hash_bounds(const std::optional<AABB>& bounds) {
    if (!bounds.has_value()) {
        return 0x1B0D5ull;
    }
    // One slot per component, no XOR pairing: an XOR of two component hashes is
    // order-blind, so two bounds that differ only by which of a paired components
    // holds which value collided, and a component paired with itself cancelled the

    // of XOR" for a pipeline-state signature),

    u64 hash = combine_seed(hash_float_bits(bounds->min.x), hash_float_bits(bounds->min.y),
                            hash_float_bits(bounds->min.z));
    hash = combine_seed(hash, hash_float_bits(bounds->max.x), hash_float_bits(bounds->max.y),
                        hash_float_bits(bounds->max.z));
    return hash;
}

} // namespace

f32 Param::as_float(f32 fallback) const {
    if (type == Type::Float) {
        return std::get<f32>(value);
    }
    if (type == Type::Int) {
        return static_cast<f32>(std::get<i32>(value));
    }
    if (type == Type::Bool) {
        return std::get<bool>(value) ? 1.0f : 0.0f;
    }
    return fallback;
}

i32 Param::as_int(i32 fallback) const {
    if (type == Type::Int) {
        return std::get<i32>(value);
    }
    if (type == Type::Float) {
        return static_cast<i32>(std::get<f32>(value));
    }
    if (type == Type::Bool) {
        return std::get<bool>(value) ? 1 : 0;
    }
    return fallback;
}

bool Param::as_bool(bool fallback) const {
    if (type == Type::Bool) {
        return std::get<bool>(value);
    }
    if (type == Type::Int) {
        return std::get<i32>(value) != 0;
    }
    if (type == Type::Float) {
        return std::get<f32>(value) != 0.0f;
    }
    return fallback;
}

std::string Param::as_string(std::string fallback) const {
    if (type == Type::String) {
        return std::get<std::string>(value);
    }
    return fallback;
}

whale::Vec3 Param::as_vec3(whale::Vec3 fallback) const {
    if (type == Type::Vec3) {
        return std::get<whale::Vec3>(value);
    }
    return fallback;
}

whale::Vec4 Param::as_vec4(whale::Vec4 fallback) const {
    if (type == Type::Vec4) {
        return std::get<whale::Vec4>(value);
    }
    return fallback;
}

const std::vector<whale::Vec3>& Param::as_vec3_list() const {
    static const std::vector<whale::Vec3> empty;
    if (type == Type::Vec3List) {
        return std::get<std::vector<whale::Vec3>>(value);
    }
    return empty;
}

const Param* Node::find_param(const std::string& key) const {
    auto it = params.find(key);
    return it == params.end() ? nullptr : &it->second;
}

Param* Node::find_param(const std::string& key) {
    auto it = params.find(key);
    return it == params.end() ? nullptr : &it->second;
}

f32 Node::param_float(const std::string& key, f32 fallback) const {
    const Param* param = find_param(key);
    return param == nullptr ? fallback : param->as_float(fallback);
}

i32 Node::param_int(const std::string& key, i32 fallback) const {
    const Param* param = find_param(key);
    return param == nullptr ? fallback : param->as_int(fallback);
}

bool Node::param_bool(const std::string& key, bool fallback) const {
    const Param* param = find_param(key);
    return param == nullptr ? fallback : param->as_bool(fallback);
}

std::string Node::param_string(const std::string& key, std::string fallback) const {
    const Param* param = find_param(key);
    return param == nullptr ? fallback : param->as_string(std::move(fallback));
}

whale::Vec3 Node::param_vec3(const std::string& key, whale::Vec3 fallback) const {
    const Param* param = find_param(key);
    return param == nullptr ? fallback : param->as_vec3(fallback);
}

whale::Vec4 Node::param_vec4(const std::string& key, whale::Vec4 fallback) const {
    const Param* param = find_param(key);
    return param == nullptr ? fallback : param->as_vec4(fallback);
}

std::vector<whale::Vec3> Node::param_vec3_list(const std::string& key) const {
    const Param* param = find_param(key);
    return param == nullptr ? std::vector<whale::Vec3>{} : param->as_vec3_list();
}

const PointCloud* value_points(const NodeValue& value) {
    return std::get_if<PointCloud>(&value);
}

PointCloud* value_points(NodeValue& value) {
    return std::get_if<PointCloud>(&value);
}

const InstanceSet* value_instances(const NodeValue& value) {
    return std::get_if<InstanceSet>(&value);
}

InstanceSet* value_instances(NodeValue& value) {
    return std::get_if<InstanceSet>(&value);
}

NodeId Graph::add_node(NodeKind kind, std::string name) {
    Node node;
    node.id = 0;
    for (const Node& existing : nodes) {
        node.id = std::max(node.id, existing.id + 1u);
    }
    node.kind = kind;
    node.name = name.empty() ? std::string(node_id(kind)) : std::move(name);
    const NodeInfo* info = node_info(kind);
    node.inputs.assign(info != nullptr ? info->input_slots : 1u, kInvalidNode);
    node.params = default_params(kind);
    nodes.push_back(std::move(node));
    return nodes.back().id;
}

bool Graph::remove_node(NodeId id) {
    const auto it = std::find_if(nodes.begin(), nodes.end(), [id](const Node& node) {
        return node.id == id;
    });
    if (it == nodes.end()) {
        return false;
    }
    nodes.erase(it);
    for (Node& node : nodes) {
        for (NodeId& input : node.inputs) {
            if (input == id) {
                input = kInvalidNode;
            }
        }
    }
    if (output == id) {
        output = nodes.empty() ? kInvalidNode : nodes.back().id;
    }
    return true;
}

Node* Graph::find_node(NodeId id) {
    for (Node& node : nodes) {
        if (node.id == id) {
            return &node;
        }
    }
    return nullptr;
}

const Node* Graph::find_node(NodeId id) const {
    for (const Node& node : nodes) {
        if (node.id == id) {
            return &node;
        }
    }
    return nullptr;
}

bool Graph::connect(NodeId from, NodeId to, u32 slot, std::string* error) {
    Node* target = find_node(to);
    if (target == nullptr || find_node(from) == nullptr) {
        if (error != nullptr) {
            *error = "connect: unknown node";
        }
        return false;
    }
    if (from == to) {
        if (error != nullptr) {
            *error = "connect: a node cannot feed itself";
        }
        return false;
    }
    if (slot >= target->inputs.size() || slot >= kMaxNodeInputs) {
        if (error != nullptr) {
            *error = "connect: input slot out of range";
        }
        return false;
    }
    target->inputs[slot] = from;
    return true;
}

bool Graph::disconnect(NodeId to, u32 slot) {
    Node* target = find_node(to);
    if (target == nullptr || slot >= target->inputs.size()) {
        return false;
    }
    target->inputs[slot] = kInvalidNode;
    return true;
}

bool Graph::validate(std::string* error) const {
    std::set<NodeId> ids;
    for (const Node& node : nodes) {
        if (!ids.insert(node.id).second) {
            if (error != nullptr) {
                *error = "duplicate node id";
            }
            return false;
        }
        if (node.inputs.size() > kMaxNodeInputs) {
            if (error != nullptr) {
                *error = "node has too many inputs";
            }
            return false;
        }
        for (NodeId input : node.inputs) {
            if (input != kInvalidNode && !ids.count(input) && find_node(input) == nullptr) {
                if (error != nullptr) {
                    *error = "node input references a missing node";
                }
                return false;
            }
        }
    }
    if (output == kInvalidNode) {
        if (error != nullptr) {
            *error = "graph has no output node";
        }
        return false;
    }
    if (find_node(output) == nullptr) {
        if (error != nullptr) {
            *error = "graph output node does not exist";
        }
        return false;
    }
    if (!find_node(output)->enabled) {
        if (error != nullptr) {
            *error = "graph output node is disabled";
        }
        return false;
    }

    // Colouring DFS: 1 = on the current stack, 2 = finished.
    std::map<NodeId, u8> colour;
    std::function<bool(NodeId)> visit = [&](NodeId id) -> bool {
        u8& state = colour[id];
        if (state == 1) {
            if (error != nullptr) {
                *error = "graph contains a cycle";
            }
            return false;
        }
        if (state == 2) {
            return true;
        }
        state = 1;
        const Node* node = find_node(id);
        if (node != nullptr) {
            for (NodeId input : node->inputs) {
                if (input != kInvalidNode && !visit(input)) {
                    return false;
                }
            }
        }
        state = 2;
        return true;
    };
    for (const Node& node : nodes) {
        if (!visit(node.id)) {
            return false;
        }
    }
    // Make sure a dangling input discovered before `ids` was complete is found.
    for (const Node& node : nodes) {
        for (NodeId input : node.inputs) {
            if (input != kInvalidNode && find_node(input) == nullptr) {
                if (error != nullptr) {
                    *error = "node input references a missing node";
                }
                return false;
            }
        }
    }
    return true;
}

std::vector<NodeId> Graph::topological_order(std::string* error) const {
    std::map<NodeId, u32> pending;
    for (const Node& node : nodes) {
        u32 count = 0;
        for (NodeId input : node.inputs) {
            if (input != kInvalidNode && find_node(input) != nullptr) {
                ++count;
            }
        }
        pending[node.id] = count;
    }

    std::vector<NodeId> order;
    order.reserve(nodes.size());
    while (order.size() < nodes.size()) {
        NodeId next = kInvalidNode;
        for (const Node& node : nodes) {
            if (pending[node.id] == 0 && next == kInvalidNode) {
                next = node.id;
            }
        }
        if (next == kInvalidNode) {
            if (error != nullptr) {
                *error = "graph contains a cycle";
            }
            return {};
        }
        order.push_back(next);
        pending[next] = 0xffffffffu;
        for (const Node& node : nodes) {
            if (node.id == next) {
                continue;
            }
            for (NodeId input : node.inputs) {
                if (input == next && pending[node.id] != 0xffffffffu) {
                    --pending[node.id];
                }
            }
        }
    }
    return order;
}

u64 param_hash(const Param& param) {
    u64 hash = mix64(static_cast<u64>(param.type) + 0x51ED270B5ull);
    switch (param.type) {
    case Param::Type::Float:
        hash = combine_seed(hash, hash_float_bits(std::get<f32>(param.value)), 1);
        break;
    case Param::Type::Int:
        hash = combine_seed(hash, static_cast<u64>(std::get<i32>(param.value)), 2);
        break;
    case Param::Type::Bool:
        hash = combine_seed(hash, std::get<bool>(param.value) ? 1ull : 0ull, 3);
        break;
    case Param::Type::String: {
        u64 text = 0xCBF29CE484222325ull;
        for (char character : std::get<std::string>(param.value)) {
            text = (text ^ static_cast<u8>(character)) * 0x100000001B3ull;
        }
        hash = combine_seed(hash, text, 4);
        break;
    }
    case Param::Type::Vec3: {
        const Vec3 value = std::get<Vec3>(param.value);
        hash = combine_seed(hash, hash_float_bits(value.x), hash_float_bits(value.y),
                            hash_float_bits(value.z));
        break;
    }
    case Param::Type::Vec4: {
        // Four slots, one per component: pairing two of them with an XOR made the
        // key order-blind and made a pair of equal components cancel to zero, so
        // two different colours collided,

        // running hash, so w is folded in a second call with its own salt.
        const Vec4 value = std::get<Vec4>(param.value);
        hash = combine_seed(hash, hash_float_bits(value.x), hash_float_bits(value.y),
                            hash_float_bits(value.z));
        hash = combine_seed(hash, hash_float_bits(value.w), 0x56454334ull, 0u);
        break;
    }
    case Param::Type::Vec3List: {
        u64 list = 0xB5AD4ECEDA1CE2A9ull;
        for (const Vec3& value : std::get<std::vector<Vec3>>(param.value)) {
            list = combine_seed(list, hash_float_bits(value.x), hash_float_bits(value.y),
                                hash_float_bits(value.z));
        }
        hash = combine_seed(hash, list, 5);
        break;
    }
    }
    return hash;
}

u64 node_param_hash(const Node& node) {
    u64 hash = combine_seed(static_cast<u64>(node.kind), static_cast<u64>(node.id),
                            node.enabled ? 1ull : 0ull);
    for (const auto& [name, param] : node.params) {
        hash = combine_seed(hash, param_hash(param), 0x504152414Dull);
        u64 text = 0xCBF29CE484222325ull;
        for (char character : name) {
            text = (text ^ static_cast<u8>(character)) * 0x100000001B3ull;
        }
        hash = combine_seed(hash, text, 0x4E414D45ull);
    }
    return hash;
}

u64 Graph::content_hash() const {
    u64 hash = 0x47524150485F5631ull;
    for (const Node& node : nodes) {
        u64 structural = node_param_hash(node);
        for (NodeId input : node.inputs) {
            structural = combine_seed(structural, input == kInvalidNode ? 0xFFFFFFFFull : input, 0x494E);
        }
        hash = combine_seed(hash, structural);
    }
    hash = combine_seed(hash, output, 0x4F5554);
    return hash;
}

void Graph::build_demo_forest() {
    nodes.clear();
    const NodeId sampler = add_node(NodeKind::SurfaceSampler, "forest surface");
    find_node(sampler)->params["surface"] = Param::make_string("terrain");
    find_node(sampler)->params["spacing"] = Param::make_float(6.5f);
    find_node(sampler)->params["jitter"] = Param::make_float(0.85f);

    const NodeId slope = add_node(NodeKind::AttributeSelect, "walkable slope");
    find_node(slope)->params["attribute"] = Param::make_string("slope");
    find_node(slope)->params["min"] = Param::make_float(0.72f);
    find_node(slope)->params["max"] = Param::make_float(1.0f);

    const NodeId density = add_node(NodeKind::DensityFilter, "forest density");
    find_node(density)->params["lower"] = Param::make_float(0.24f);
    find_node(density)->params["upper"] = Param::make_float(1.0f);

    const NodeId poisson = add_node(NodeKind::PoissonDisk, "minimum spacing");
    find_node(poisson)->params["min_distance"] = Param::make_float(3.2f);

    const NodeId jitter = add_node(NodeKind::TransformJitter, "scale and yaw");
    find_node(jitter)->params["scale_min"] = Param::make_float(0.85f);
    find_node(jitter)->params["scale_max"] = Param::make_float(1.6f);
    find_node(jitter)->params["rotation_max"] = Param::make_vec3(Vec3{0.0f, 6.2831853f, 0.0f});
    find_node(jitter)->params["offset_max"] = Param::make_vec3(Vec3{0.4f, 0.0f, 0.4f});

    const NodeId spawner = add_node(NodeKind::FoliageSpawner, "forest instances");
    find_node(spawner)->params["mesh"] = Param::make_int(1);
    find_node(spawner)->params["material"] = Param::make_int(0);
    find_node(spawner)->params["variant_count"] = Param::make_int(3);
    find_node(spawner)->params["max_distance"] = Param::make_float(420.0f);

    connect(sampler, slope);
    connect(slope, density);
    connect(density, poisson);
    connect(poisson, jitter);
    connect(jitter, spawner);
    output = spawner;
}

GraphExecutor::GraphExecutor(ExecutionContext context) : context_(std::move(context)) {}

void GraphExecutor::clear_cache() {
    cache_.clear();
}

void GraphExecutor::set_context(ExecutionContext context) {
    context_ = std::move(context);
}

ExecutionResult GraphExecutor::execute(const Graph& graph, NodeId output) {
    ExecutionResult result;
    const auto start = std::chrono::steady_clock::now();
    std::string error;
    if (!graph.validate(&error)) {
        result.error = std::move(error);
        return result;
    }
    const NodeId target = output == kInvalidNode ? graph.output : output;
    if (graph.find_node(target) == nullptr) {
        result.error = "execute: output node does not exist";
        return result;
    }

    current_graph_hash_ = graph.content_hash();
    stats_ = {};
    const u64 cell_hash = hash_bounds(context_.cell_bounds);

    std::map<NodeId, u64> keys;
    std::function<const NodeValue&(NodeId)> evaluate = [&](NodeId id) -> const NodeValue& {
        const Node* node = graph.find_node(id);
        if (node == nullptr || !node->enabled) {
            // Parent nodes still read this id's cache entry. Store a deterministic
            // empty value and key so a disabled or missing input can never expose
            // a stale value from an earlier execution.
            u64 empty_key = combine_seed(current_graph_hash_, context_.seed, cell_hash, id);
            empty_key = node == nullptr
                            ? combine_seed(empty_key, 0x4E554C4Cull, 0x454D5054ull)
                            : combine_seed(empty_key, node_param_hash(*node), 0x44495341ull);
            CacheEntry& entry = cache_[id];
            entry.key = empty_key;
            entry.value = PointCloud{};
            keys[id] = empty_key;
            return entry.value;
        }

        std::vector<NodeId> input_ids;
        for (NodeId input : node->inputs) {
            input_ids.push_back(input);
            if (input != kInvalidNode) {
                (void)evaluate(input);
            }
        }

        u64 key = combine_seed(current_graph_hash_, context_.seed, cell_hash, id);
        key = combine_seed(key, node_param_hash(*node), 0x4E4F4445ull);
        for (usize index = 0; index < input_ids.size(); ++index) {
            const u64 input_key =
                input_ids[index] == kInvalidNode ? 0x4E554C4Cull : keys[input_ids[index]];
            key = combine_seed(key, input_key, index + 1);
        }

        auto cached = cache_.find(id);
        if (cached != cache_.end() && cached->second.key == key) {
            ++stats_.cache_hits;
            keys[id] = key;
            return cached->second.value;
        }

        std::vector<NodeValue> inputs;
        inputs.reserve(input_ids.size());
        for (NodeId input : input_ids) {
            if (input == kInvalidNode) {
                inputs.emplace_back(PointCloud{});
            } else {
                inputs.push_back(cache_[input].value);
            }
        }

        NodeValue produced{PointCloud{}};
        std::string node_error;
        if (!execute_node(graph, *node, inputs, context_, produced, &node_error)) {
            if (result.error.empty()) {
                result.error = node->name + ": " + node_error;
            }
            produced = PointCloud{};
        }
        ++stats_.nodes_executed;
        cache_[id] = CacheEntry{key, std::move(produced)};
        keys[id] = key;
        return cache_[id].value;
    };

    const NodeValue& value = evaluate(target);
    result.ok = result.error.empty();
    result.value = value;
    if (const PointCloud* points = value_points(value)) {
        stats_.points_generated = points->size();
    }
    if (const InstanceSet* instances = value_instances(value)) {
        stats_.instances_generated = instances->size();
    }
    result.stats = stats_;
    result.stats.milliseconds =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count() * 1000.0;
    return result;
}

} // namespace whale::sprout
