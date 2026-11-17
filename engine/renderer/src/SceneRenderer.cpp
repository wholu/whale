#include "whale/renderer/SceneRenderer.h"

namespace whale::renderer {

SceneRenderer::SceneRenderer(rhi::Device& device) : device_(&device) {}

FrameGraph& SceneRenderer::begin_frame(f32 render_scale) {
    // A graph per frame: the pass list changes with the frame (which cascades re-render, which tiles are
    // stale, which features are on), so the adopted graph is a snapshot of one frame's decisions.
    building_ = std::make_unique<FrameGraph>(*device_);
    building_->set_render_scale(render_scale);
    return *building_;
}

FrameGraph* SceneRenderer::commit_frame() {
    if (building_ == nullptr) {
        return adopted_.get();
    }
    if (adopted_ != nullptr) {
        // The previous graph's textures may still be referenced by the submission that is in flight, so the
        // retirement waits. This is the sequence the sample used to spell out in its frame loop.
        device_->wait_idle();
        adopted_.reset();
    }
    adopted_ = std::move(building_);
    return adopted_.get();
}

void SceneRenderer::execute(rhi::CommandList& commands) {
    if (adopted_ != nullptr) {
        adopted_->execute(commands);
    }
}

void SceneRenderer::reset() {
    building_.reset();
    adopted_.reset();
}

} // namespace whale::renderer
