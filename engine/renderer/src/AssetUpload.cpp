#include "whale/renderer/AssetUpload.h"

#include "whale/core/Log.h"
#include "whale/rhi/ImplicitWriteTracker.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace whale::renderer {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

static_assert(sizeof(asset::MeshVertex) == sizeof(MeshVertex),
              "cooked and renderer vertices must share the 80-byte layout");
static_assert(offsetof(asset::MeshVertex, position) == offsetof(MeshVertex, position));
static_assert(offsetof(asset::MeshVertex, normal) == offsetof(MeshVertex, normal));
static_assert(offsetof(asset::MeshVertex, uv) == offsetof(MeshVertex, uv));
static_assert(offsetof(asset::MeshVertex, tangent) == offsetof(MeshVertex, tangent));
static_assert(offsetof(asset::MeshVertex, joints) == offsetof(MeshVertex, joints));
static_assert(offsetof(asset::MeshVertex, weights) == offsetof(MeshVertex, weights));

} // namespace

rhi::TextureFormat texture_format_for(asset::TextureFormat format, bool srgb) {
    switch (format) {
    case asset::TextureFormat::Rgba8:
        return srgb ? rhi::TextureFormat::Rgba8Srgb : rhi::TextureFormat::Rgba8Unorm;
    case asset::TextureFormat::Bc7:
        return srgb ? rhi::TextureFormat::Bc7Srgb : rhi::TextureFormat::Bc7Unorm;
    case asset::TextureFormat::Bc5:
        return rhi::TextureFormat::Bc5Unorm;
    case asset::TextureFormat::Astc4x4:
        return srgb ? rhi::TextureFormat::Astc4x4Srgb : rhi::TextureFormat::Astc4x4Unorm;
    case asset::TextureFormat::Astc6x6:
        return srgb ? rhi::TextureFormat::Astc6x6Srgb : rhi::TextureFormat::Astc6x6Unorm;
    }
    return rhi::TextureFormat::Rgba8Unorm;
}

bool cooked_texture_supported(const rhi::Device& device, const asset::CookedTexture& texture,
                              std::string_view name, std::string* error) {
    if (!asset::texture_format_is_valid(texture.format) || texture.mips.empty()) {
        set_error(error, "cooked texture '" + std::string(name) + "' has no valid format or mips");
        return false;
    }
    if (texture.width == 0 || texture.height == 0) {
        set_error(error, "cooked texture '" + std::string(name) + "' has zero dimensions");
        return false;
    }

    const rhi::TextureFormat format = texture_format_for(texture.format, texture.srgb());
    if (!device.texture_format_supported(format)) {
        set_error(error, "cooked texture '" + std::string(name) + "' format '" +
                             asset::texture_format_name(texture.format) +
                             (texture.srgb() ? " (srgb)" : " (linear)") +
                             "' is not supported by the physical device");
        return false;
    }

    if (texture.mips.size() > asset::kCookedTextureMaxMips) {
        set_error(error, "cooked texture '" + std::string(name) + "' has too many mips");
        return false;
    }

    for (usize index = 0; index < texture.mips.size(); ++index) {
        const asset::CookedTextureMip& mip = texture.mips[index];
        const u32 expected_width = std::max(1u, texture.width >> static_cast<u32>(index));
        const u32 expected_height = std::max(1u, texture.height >> static_cast<u32>(index));
        const u64 expected_pitch = asset::texture_row_pitch(texture.format, mip.width);
        u64 expected_size = 0;
        if (!asset::texture_mip_size(texture.format, mip.width, mip.height, expected_size)) {
            set_error(error, "cooked texture '" + std::string(name) + "' mip " + std::to_string(index) +
                                 " has an invalid layout");
            return false;
        }
        if (mip.width != expected_width || mip.height != expected_height || mip.row_pitch != expected_pitch ||
            mip.bytes.size() != expected_size) {
            set_error(error, "cooked texture '" + std::string(name) + "' mip " + std::to_string(index) +
                                 " disagrees with its mip chain");
            return false;
        }
    }
    return true;
}

std::unique_ptr<rhi::Texture> upload_cooked_texture(rhi::Device& device, const asset::CookedTexture& texture,
                                                    std::string_view name, std::string* error) {
    if (!cooked_texture_supported(device, texture, name, error)) {
        WHALE_LOG_ERROR("renderer", "{}", error != nullptr ? *error : "cooked texture upload failed");
        return nullptr;
    }

    const std::string name_text(name);
    rhi::TextureDesc desc;
    desc.width = texture.width;
    desc.height = texture.height;
    desc.format = texture_format_for(texture.format, texture.srgb());
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.mip_levels = static_cast<u32>(texture.mips.size());
    desc.name = name_text.c_str();

    std::unique_ptr<rhi::Texture> result = device.create_texture(desc);
    if (!result) {
        const std::string message =
            "failed to create cooked texture '" + name_text + "' as " + rhi::texture_format_name(desc.format);
        set_error(error, message);
        WHALE_LOG_ERROR("renderer", "{}", message);
        return nullptr;
    }

    std::vector<rhi::TextureUploadMip> uploads;
    uploads.reserve(texture.mips.size());
    for (const asset::CookedTextureMip& mip : texture.mips) {
        uploads.push_back(
            rhi::TextureUploadMip{mip.bytes.data(), mip.bytes.size(), mip.width, mip.height, mip.row_pitch});
    }

    if (!device.upload_texture(*result, uploads)) {
        const std::string message = "failed to upload cooked texture '" + name_text + "'";
        set_error(error, message);
        WHALE_LOG_ERROR("renderer", "{}", message);
        return nullptr;
    }
    return result;
}

std::unique_ptr<Mesh> upload_cooked_mesh(rhi::Device& device, const asset::CookedMesh& mesh,
                                         std::string_view name, std::string* error) {
    if (!mesh.valid()) {
        set_error(error, "cooked mesh '" + std::string(name) + "' has no geometry");
        return nullptr;
    }

    // Cooked v2 meshes append decimated LODs to the same arrays. Until the
    // renderer has a per-LOD draw path (G3 HLOD handoff), upload only LOD0 so
    // GPU memory matches what is actually drawn. All LODs remain available in
    // the cooked image for that handoff.
    usize vertex_count = mesh.vertices.size();
    usize index_count = mesh.indices.size();
    usize submesh_count = mesh.submeshes.size();
    if (!mesh.lods.empty()) {
        vertex_count = mesh.lods.front().vertex_count;
        index_count = mesh.lods.front().index_count;
        submesh_count = mesh.lods.front().submesh_count;
    }
    const std::span<const MeshVertex> vertices(reinterpret_cast<const MeshVertex*>(mesh.vertices.data()),
                                               vertex_count);
    const std::span<const u32> indices(mesh.indices.data(), index_count);
    std::vector<Submesh> submeshes;
    submeshes.reserve(submesh_count);
    for (usize index = 0; index < submesh_count; ++index) {
        const asset::CookedSubmesh& source = mesh.submeshes[index];
        submeshes.push_back(Submesh{source.first_index, source.index_count, source.material_index});
    }

    std::vector<Meshlet> meshlet_records;
    MeshletData meshlet_data;
    const MeshletData* meshlet_pointer = nullptr;
    if (!mesh.meshlets.empty()) {
        meshlet_records.reserve(mesh.meshlets.size());
        for (const asset::CookedMeshlet& source : mesh.meshlets) {
            Meshlet target;
            target.vertex_offset = source.vertex_offset;
            target.triangle_offset = source.triangle_offset;
            target.vertex_count = source.vertex_count;
            target.triangle_count = source.triangle_count;
            target.bounds_center =
                Vec3{source.bounds_center[0], source.bounds_center[1], source.bounds_center[2]};
            target.bounds_radius = source.bounds_radius;
            target.cone_axis = source.cone_axis;
            target.cone_cutoff = source.cone_cutoff;
            target.reserved = source.reserved;
            meshlet_records.push_back(target);
        }
        meshlet_data.meshlets = meshlet_records;
        meshlet_data.vertices = mesh.meshlet_vertices;
        meshlet_data.triangles = mesh.meshlet_triangles;
        meshlet_pointer = &meshlet_data;
    }

    auto result = std::make_unique<Mesh>();
    if (!result->create(device, vertices, indices, submeshes, meshlet_pointer)) {
        set_error(error, "failed to create GPU buffers for cooked mesh '" + std::string(name) + "'");
        return nullptr;
    }
    return result;
}

AssetUploader::AssetUploader(rhi::Device& device) : device_(device) {}
AssetUploader::~AssetUploader() = default;

std::unique_ptr<rhi::Texture> AssetUploader::upload_texture(const asset::CookedTexture& texture,
                                                            std::string_view name, std::string* error) {
    std::unique_ptr<rhi::Texture> result = upload_cooked_texture(device_, texture, name, error);
    if (result && device_.validation_enabled()) {
        // Device::upload_texture already recorded the implicit write per mip on the Upload pipe.
        // Attach the cooked asset name so a diagnostic names the texture, without recording a
        // second write (which would otherwise produce a duplicate diagnostic).
        rhi::ImplicitWriteTracker& tracker = device_.implicit_write_tracker();
        const u64 texture_id = rhi::implicit_texture_id(*result);
        const std::string label = "AssetUploader::upload_texture:" + std::string(name);
        for (u32 mip = 0; mip < result->mip_levels(); ++mip) {
            tracker.relabel_last_write(texture_id, rhi::ImplicitSubresource::mip_level(mip), label,
                                       rhi::ImplicitWritePipe::Upload);
        }
    }
    return result;
}

std::unique_ptr<Mesh> AssetUploader::upload_mesh(const asset::CookedMesh& mesh, std::string_view name,
                                                 std::string* error) {
    return upload_cooked_mesh(device_, mesh, name, error);
}

void AssetUploader::retire_texture(std::unique_ptr<rhi::Texture> texture, u64 drop_frame) {
    if (texture) {
        retired_.push_back(RetiredResource{drop_frame, std::move(texture), nullptr, nullptr});
    }
}

void AssetUploader::retire_mesh(std::unique_ptr<Mesh> mesh, u64 drop_frame) {
    if (mesh) {
        retired_.push_back(RetiredResource{drop_frame, nullptr, std::move(mesh), nullptr});
    }
}

void AssetUploader::retire_material(std::unique_ptr<Material> material, u64 drop_frame) {
    if (material) {
        retired_.push_back(RetiredResource{drop_frame, nullptr, nullptr, std::move(material)});
    }
}

void AssetUploader::retire_for_frame(u64 frame_index) {
    std::erase_if(retired_, [frame_index](const RetiredResource& resource) {
        return resource.drop_frame <= frame_index;
    });
}

void AssetUploader::retire_all() {
    retired_.clear();
}

} // namespace whale::renderer
