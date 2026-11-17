#pragma once

#include "whale/core/Config.h"

#include <string>

namespace whale::sgraph {

// Cadence v1 limits. Cadence is this project's typed audio graph; the public
// header root is `whale/audio/graph`. Blocks are deliberately small so a graph
// can be rendered inside a mixer callback without a heap allocation.
inline constexpr u32 kGraphChannels = 2;
inline constexpr u32 kGraphMaxBlockFrames = 128;
inline constexpr u32 kGraphMaxNodes = 128;
inline constexpr u32 kGraphMaxParameters = 32;
inline constexpr u32 kGraphMaxPorts = 8;
inline constexpr u32 kGraphMaxVoices = 64;
inline constexpr u32 kGraphMaxEdges = 512;
inline constexpr u32 kGraphInvalidIndex = 0xFFFFFFFFu;

// Port kinds. Audio ports carry a stereo interleaved float block; control
// ports carry one scalar per block; trigger ports carry a single event with a
// frame offset inside the block.
enum class GraphPortType : u8 {
    Audio = 0,
    Control,
    Trigger,
};

[[nodiscard]] const char* graph_port_type_name(GraphPortType type) noexcept;

// One event per block per trigger port. `frame` is clamped to the block by the
// consumer. A node that needs several events per block has to split the block
// itself; v1 keeps one event so the execution plan stays fixed.
struct GraphTriggerEvent {
    u8 active = 0;
    u32 frame = 0;
};

struct GraphParameterInfo {
    f32 min_value = 0.0f;
    f32 max_value = 1.0f;
};

[[nodiscard]] f32 graph_sanitize(f32 value) noexcept;
[[nodiscard]] f32 graph_clamp_finite(f32 value, f32 low, f32 high) noexcept;

// Deterministic 64-bit generator used by noise, random and sample variation
// nodes. The sequence is independent of block boundaries.
class GraphRng {
public:
    explicit GraphRng(u64 seed = 0x9E3779B97F4A7C15ull) noexcept { reset(seed); }

    void reset(u64 seed) noexcept;
    [[nodiscard]] u64 next_u64() noexcept;
    [[nodiscard]] f32 next_unit() noexcept; // [-1, 1)
    [[nodiscard]] u64 state() const noexcept { return state_; }

private:
    u64 state_ = 0x9E3779B97F4A7C15ull;
};

} // namespace whale::sgraph
