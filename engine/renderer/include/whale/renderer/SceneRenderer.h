#pragma once

// Frame renderer (architecture step 3c).
//
// `SceneRenderer` owns the frame graph's lifetime, which is the last piece of state the sample used to own
// itself. It does not build passes, decide culling or know about shadows: the caller describes the frame by
// adding passes to the graph it hands out, and the renderer only decides *when* a graph is retired.
//
// The lifetime rule is the whole class:
//  * `begin_frame()` builds a fresh graph for the frame being recorded. A previous graph is still owned
//    while the GPU may be reading it, so it is retired explicitly through `commit_frame()`, not by the
//    destructor.
//  * `commit_frame()` retires the previous graph (waiting for the device first, because its textures are
//    still in flight) and adopts the new one. That is exactly the sequence the sample used to spell out
//    inline; keeping it in one place is what stops a future pass from retiring a graph mid-frame.
//  * `execute()` runs the adopted graph. Recording must have finished; there is no partial execution.

#include "whale/core/Config.h"
#include "whale/renderer/FrameGraph.h"

#include <memory>

namespace whale::renderer {

class SceneRenderer {
public:
    explicit SceneRenderer(rhi::Device& device);
    ~SceneRenderer() = default;

    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    // Starts recording. Returns the graph the caller adds passes to; it is not the adopted graph until
    // `commit_frame()`, so an early return in the builder leaves the previous frame intact.
    [[nodiscard]] FrameGraph& begin_frame(f32 render_scale);

    // The graph being built, or the adopted one between `commit_frame()` and the next `begin_frame()`.
    [[nodiscard]] FrameGraph* graph() { return building_ != nullptr ? building_.get() : adopted_.get(); }
    [[nodiscard]] const FrameGraph* graph() const {
        return building_ != nullptr ? building_.get() : adopted_.get();
    }

    // Retires the previous graph and adopts the one from `begin_frame()`. Returns the adopted graph.
    [[nodiscard]] FrameGraph* commit_frame();

    // Runs the adopted graph. A frame that was never committed executes nothing.
    void execute(rhi::CommandList& commands);

    // Drops both graphs. The device must still be alive: graph-owned textures are released here.
    void reset();

    [[nodiscard]] bool has_graph() const { return graph() != nullptr; }

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<FrameGraph> building_;
    std::unique_ptr<FrameGraph> adopted_;
};

} // namespace whale::renderer
