#pragma once

#include "whale/audio/graph/GraphProgram.h"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale {
class AudioClip;
}

namespace whale::sgraph {

struct GraphSampleBinding {
    std::string uri;
    const AudioClip* clip = nullptr;
};

// Main-thread sample name table. A graph node names its clip with a URI; the
// runtime resolves it when a voice is created, never on the audio thread.
class GraphSampleLibrary {
public:
    void set(std::string uri, const AudioClip* clip);
    void clear() noexcept { entries_.clear(); }
    [[nodiscard]] const AudioClip* find(std::string_view uri) const noexcept;
    [[nodiscard]] usize size() const noexcept { return entries_.size(); }

private:
    std::vector<GraphSampleBinding> entries_;
};

// One playing graph. The instance owns its node states and scratch buffers;
// the audio thread only calls render(), which is allocation-free. Parameter
// targets are atomics so the game thread can update a live voice without a
// lock or a queue entry.
class GraphInstance {
public:
    GraphInstance(const GraphProgram& program, u32 max_block_frames,
                  const GraphSampleLibrary& samples, u64 seed);
    ~GraphInstance();

    GraphInstance(const GraphInstance&) = delete;
    GraphInstance& operator=(const GraphInstance&) = delete;

    [[nodiscard]] bool set_parameter(std::string_view name, f32 value) noexcept;
    [[nodiscard]] bool set_parameter(u32 index, f32 value) noexcept;
    [[nodiscard]] f32 parameter(std::string_view name) const noexcept;
    [[nodiscard]] f32 parameter(u32 index) const noexcept;

    void reset(u64 seed);

    // Stereo interleaved output. `frames` may exceed max_block_frames; the
    // instance chunks internally.
    void render(f32* interleaved, u32 frames) noexcept;

    [[nodiscard]] const GraphProgram& program() const noexcept { return *program_; }
    // The exact raw program this voice captured at construction. A hot reload
    // retires that program with one reference per capturing instance; the
    // runtime keeps it alive until this voice drains through collect().
    [[nodiscard]] const GraphProgram* program_ptr() const noexcept { return program_; }
    [[nodiscard]] u64 frames_rendered() const noexcept { return frames_rendered_; }
    [[nodiscard]] f32 last_peak() const noexcept { return last_peak_; }
    [[nodiscard]] u64 seed() const noexcept { return seed_; }

private:
    void render_block(f32* interleaved, u32 frames) noexcept;
    void update_parameter_curves(u32 frames) noexcept;

    // Non-owning capture. The runtime owns the compiled program and, under the
    // graph-program-retirement gate, keeps this exact object alive until the
    // voice is drained by collect(); do not dereference after that point.
    const GraphProgram* program_ = nullptr;
    u32 max_block_frames_ = kGraphMaxBlockFrames;

    std::vector<std::unique_ptr<GraphNodeState>> states_;
    std::vector<const AudioClip*> samples_;

    std::vector<f32> audio_;
    std::vector<f32> control_in_;
    std::vector<f32> control_out_;
    std::vector<GraphTriggerEvent> trigger_in_;
    std::vector<GraphTriggerEvent> trigger_out_;

    std::vector<f32> param_curve_;
    std::vector<f32> param_current_;
    std::vector<GraphParameterInfo> param_info_;
    std::array<std::atomic<f32>, kGraphMaxParameters> param_targets_{};

    u64 seed_ = 1;
    u64 frames_rendered_ = 0;
    f32 last_peak_ = 0.0f;
    bool first_block_ = true;
};

} // namespace whale::sgraph
