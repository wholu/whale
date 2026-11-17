#pragma once

#include "whale/asset/AssetBlob.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale::renderer {

// Pure mapping from the cooked texture header to the RHI format. sRGB selects
// the hardware SRGB decode for colour data; normal/ORM products stay linear.
[[nodiscard]] rhi::TextureFormat texture_format_for(asset::TextureFormat format, bool srgb);

// Validates the format against the physical device and the mip chain against
// the .ktex invariants. Writes a specific, path-tagged error on failure.
[[nodiscard]] bool cooked_texture_supported(const rhi::Device& device, const asset::CookedTexture& texture,
                                            std::string_view name, std::string* error = nullptr);

// Uploads every mip level with tightly packed rows. Returns nullptr and logs a
// clear error when the device lacks the format or the image cannot be created.
[[nodiscard]] std::unique_ptr<rhi::Texture> upload_cooked_texture(rhi::Device& device,
                                                                  const asset::CookedTexture& texture,
                                                                  std::string_view name,
                                                                  std::string* error = nullptr);

// Converts the cooked 80-byte vertices, 32-bit indices, submeshes, and optional
// meshlet arrays into the existing Mesh buffers.
[[nodiscard]] std::unique_ptr<Mesh> upload_cooked_mesh(rhi::Device& device, const asset::CookedMesh& mesh,
                                                       std::string_view name, std::string* error = nullptr);

// Owning uploader with frame-boundary retirement.
//
// Replacing a mesh, texture, or material moves the old GPU object into a retire
// queue tagged with a drop frame. The caller drains the queue with
// retire_for_frame() at the start of a later frame, after Device::begin_frame()
// has waited on that slot's fence. This keeps the old descriptor sets and
// buffers alive for every command buffer that may still be executing.
class AssetUploader {
public:
    explicit AssetUploader(rhi::Device& device);
    ~AssetUploader();

    AssetUploader(const AssetUploader&) = delete;
    AssetUploader& operator=(const AssetUploader&) = delete;

    [[nodiscard]] rhi::Device& device() const { return device_; }

    [[nodiscard]] std::unique_ptr<rhi::Texture>
    upload_texture(const asset::CookedTexture& texture, std::string_view name, std::string* error = nullptr);
    [[nodiscard]] std::unique_ptr<Mesh> upload_mesh(const asset::CookedMesh& mesh, std::string_view name,
                                                    std::string* error = nullptr);

    // Drop frame must be at least the frame that last used the resource + the
    // number of frames in flight. FrameBoundary() computes a safe default.
    void retire_texture(std::unique_ptr<rhi::Texture> texture, u64 drop_frame);
    void retire_mesh(std::unique_ptr<Mesh> mesh, u64 drop_frame);
    void retire_material(std::unique_ptr<Material> material, u64 drop_frame);

    // Releases every queued object whose drop frame is <= frame_index. Call
    // after Device::begin_frame() so that slot's previous submission is done.
    void retire_for_frame(u64 frame_index);
    void retire_all();

    [[nodiscard]] usize pending_retirements() const { return retired_.size(); }
    static constexpr u64 kRetireDelay = 2;
    [[nodiscard]] u64 frame_boundary_drop_frame(u64 current_frame) const {
        return current_frame + kRetireDelay;
    }

private:
    struct RetiredResource {
        u64 drop_frame = 0;
        std::unique_ptr<rhi::Texture> texture;
        std::unique_ptr<Mesh> mesh;
        std::unique_ptr<Material> material;
    };

    rhi::Device& device_;
    std::vector<RetiredResource> retired_;
};

} // namespace whale::renderer
