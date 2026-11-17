#pragma once

#include "whale/core/Config.h"
#include "whale/game/CookedContent.h"

#include <filesystem>
#include <memory>
#include <string>

namespace whale {
namespace renderer {
class Camera;
class Profiler;
}
namespace rhi {
class CommandList;
class Device;
} // namespace rhi
} // namespace whale

namespace whale::game {

class GameWorld;
struct MosaicDrawPlan;

// Courtyard renderer built on the existing FrameGraph/renderer stack: cascaded
// shadows, IBL, MRT HDR/velocity, bloom, tonemap into the swapchain, and the
// skinned character passes. It owns only scene bindings and never a second RHI
// or render graph implementation.
class GameRenderer {
public:
    GameRenderer();
    ~GameRenderer();

    GameRenderer(const GameRenderer&) = delete;
    GameRenderer& operator=(const GameRenderer&) = delete;

    [[nodiscard]] bool initialize(rhi::Device& device, const std::filesystem::path& shader_directory,
                                  const GameWorld& world, const CookedScenePlan* cooked = nullptr,
                                  std::string* error = nullptr);
    void destroy();

    // Queues a new cooked generation. render() applies it after Device::begin_frame()
    // and after retire_for_frame(), then retires the previous GPU objects with a
    // two-frame drop delay. Source draws for newly cooked entities are disabled.
    void queue_cooked_plan(std::shared_ptr<const CookedScenePlan> plan);
    void clear_cooked_plan();

    // Uploads frame uniforms and records the scene graph. Rebuilds the graph
    // when the swapchain size changes. `mosaic` is the streamed-cell instance
    // plan for this frame; nullptr keeps the pre-Mosaic behaviour (no streamed
    // draws) and the GameWorld scene renders unchanged.
    [[nodiscard]] bool render(rhi::CommandList& commands, const renderer::Camera& camera,
                              const MosaicDrawPlan* mosaic = nullptr);

    // Optional per-pass timing. The pointer must outlive the renderer. Pass nullptr
    // to detach. The profiler is invoked by the frame graph, not by this class.
    void set_profiler(renderer::Profiler* profiler);

    // Cascaded shadow range in metres. The courtyard default (70 m) is far too
    // short for 256 m streamed cells; the Mosaic session widens it.
    void set_shadow_distance(f32 distance_m);

    [[nodiscard]] u32 draw_calls() const noexcept;
    [[nodiscard]] u32 live_passes() const noexcept;
    [[nodiscard]] u32 draw_item_count() const noexcept;
    [[nodiscard]] u32 cooked_draw_count() const noexcept;
    [[nodiscard]] u64 cooked_generation() const noexcept;
    [[nodiscard]] usize pending_retirements() const noexcept;
    // Streamed Mosaic draw statistics for the last rendered frame.
    [[nodiscard]] u32 mosaic_draw_count() const noexcept;
    [[nodiscard]] u32 mosaic_instance_count() const noexcept;
    [[nodiscard]] u32 mosaic_bucket_count() const noexcept;
    [[nodiscard]] u32 mosaic_shadow_caster_count() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::game
