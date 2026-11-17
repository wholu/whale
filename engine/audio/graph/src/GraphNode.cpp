#include "whale/audio/graph/GraphNode.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale::sgraph {

const char* graph_port_type_name(GraphPortType type) noexcept {
    switch (type) {
    case GraphPortType::Audio:
        return "audio";
    case GraphPortType::Control:
        return "control";
    case GraphPortType::Trigger:
        return "trigger";
    }
    return "unknown";
}

f32 graph_sanitize(f32 value) noexcept {
    if (!std::isfinite(value)) {
        return 0.0f;
    }
    return std::fabs(value) < 1.0e-20f ? 0.0f : value;
}

f32 graph_clamp_finite(f32 value, f32 low, f32 high) noexcept {
    if (!std::isfinite(value)) {
        return low;
    }
    if (low > high) {
        return low;
    }
    return std::clamp(value, low, high);
}

void GraphRng::reset(u64 seed) noexcept {
    state_ = seed == 0 ? 0x9E3779B97F4A7C15ull : seed;
}

u64 GraphRng::next_u64() noexcept {
    // splitmix64. Fixed, portable, and independent of the standard library.
    u64 z = (state_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27u)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31u);
}

f32 GraphRng::next_unit() noexcept {
    const u64 bits = next_u64() >> 40u;
    return static_cast<f32>(bits) * (2.0f / 16777216.0f) - 1.0f;
}

bool GraphNodeRegistry::add(const GraphNodeDesc& desc) {
    if (desc.type == nullptr || desc.type[0] == '\0' || desc.factory == nullptr) {
        return false;
    }
    if (find(desc.type) != nullptr) {
        return false;
    }
    if (desc.input_count > kGraphMaxPorts || desc.output_count > kGraphMaxPorts) {
        return false;
    }
    nodes_.push_back(&desc);
    return true;
}

const GraphNodeDesc* GraphNodeRegistry::find(std::string_view type) const noexcept {
    for (const GraphNodeDesc* desc : nodes_) {
        if (desc != nullptr && type == desc->type) {
            return desc;
        }
    }
    return nullptr;
}

} // namespace whale::sgraph
