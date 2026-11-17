#pragma once

#include "whale/math/Vec.h"
#include "whale/renderer/ScreenSpace.h"
#include "whale/rhi/Device.h"

#include <cstdint>
#include <span>
#include <string>

namespace whale::pbr_sample {

struct SsrReadbackFrame {
    const whale::rhi::Texture* scene = nullptr;
    const whale::rhi::Texture* depth = nullptr;
    const whale::rhi::Texture* normals = nullptr;
    const whale::rhi::Texture* material = nullptr;
    const whale::rhi::Texture* velocity = nullptr;
    const whale::rhi::Texture* trace = nullptr;
    const whale::rhi::Texture* classification = nullptr;
    const whale::rhi::Texture* resolve_input = nullptr;
    const whale::rhi::Texture* history_read = nullptr;
    const whale::rhi::Texture* history_write = nullptr;
    const whale::rhi::Texture* reflection = nullptr;
    const whale::rhi::Buffer* hzb = nullptr;
    whale::renderer::SsrHzbLayout hzb_layout{};
    whale::u32 hzb_slot = 0;
    whale::u32 hzb_slot_count = 0;
    bool hzb_build_ready = false;
    bool hzb_trace_active = false;
    whale::u64 frame_index = 0;
    whale::u32 history_read_slot = 0;
    whale::u32 history_write_slot = 0;
    whale::Vec2 trace_jitter{};
    bool temporal = false;
    bool frame_reset = false;
    bool has_normals = false;
    bool has_material = false;
    bool normals_encoded = false;
};

struct SsrReadbackFrameEntry {
    whale::u64 frame_index = 0;
    std::string directory;
};

bool capture_ssr_readback(whale::rhi::Device& device, const std::filesystem::path& directory,
                          const whale::renderer::SsrSettings& settings,
                          const whale::renderer::ScreenSpaceView& view,
                          const SsrReadbackFrame& frame);
bool write_ssr_readback_index(const std::filesystem::path& directory,
                              std::span<const SsrReadbackFrameEntry> entries);

} // namespace whale::pbr_sample
