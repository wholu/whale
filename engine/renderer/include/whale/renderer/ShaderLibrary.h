#pragma once

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "whale/core/Config.h"
#include "whale/rhi/Device.h"

namespace whale::renderer {

struct ShaderLibraryDesc {
    std::filesystem::path vertex_path;
    // Optional skinned vertex module selected by ShaderPermutationSkinned.
    std::filesystem::path skinned_vertex_path;
    std::filesystem::path fragment_directory;
    // Fragment module stem. The default PBR library is "pbr"; a virtual-
    // textured copy is built as "pbr_vtex" with VIRTUAL_TEXTURE=1.
    std::string fragment_prefix = "pbr";
    // v2 opt-in, fall through to later named shader
    // libraries). Extra fragment prefixes tried in order when the primary
    // module for a permutation is absent. Empty keeps the v1 single-library
    // lookup byte-identical.
    std::vector<std::string> fragment_prefix_fallbacks{};
    std::span<const rhi::VertexAttribute> attributes;
    // Optional skinned attribute list (locations 0-5). Empty reuses attributes.
    std::span<const rhi::VertexAttribute> skinned_attributes;
    // Optional instanced vertex module (pbr_instanced.vert.spv, INSTANCED=1). It reads the model matrix
    // from per-instance vertex attributes, which is how one indirect draw carries a different transform
    // per item: the model table is bound at vertex buffer binding 1 and firstInstance selects the row.
    std::filesystem::path instanced_vertex_path;
    // Per-instance attributes (locations 6-9, a mat4 in four vec4s). Required when the instanced module is
    // present.
    std::span<const rhi::VertexAttribute> instance_attributes;
    u32 instance_stride = 0;
    std::span<const rhi::DescriptorSetLayout* const> set_layouts;
    u32 vertex_stride = 0;
    // Push constant bytes visible to both stages (page geometry vertex stage uses
    // one uvec4 for the geometry slot stride and index count).
    u32 push_constant_size = 0;
};

// PBR pipeline permutations. Fragment modules are precompiled per key
// (pbr.<permutation>.frag.spv); the cache key additionally includes attachment formats and
// raster state so offscreen and backbuffer pipelines never collide.
class ShaderLibrary {
public:
    explicit ShaderLibrary(rhi::Device& device);
    ~ShaderLibrary();

    ShaderLibrary(const ShaderLibrary&) = delete;
    ShaderLibrary& operator=(const ShaderLibrary&) = delete;
    ShaderLibrary(ShaderLibrary&&) = delete;
    ShaderLibrary& operator=(ShaderLibrary&&) = delete;

    [[nodiscard]] bool load(const ShaderLibraryDesc& desc);

    // Resolves a fragment module by trying `prefix` then each fallback in
    // order; returns the first existing candidate, or the primary path when
    // none exist (so the caller's error names the expected module).
    [[nodiscard]] static inline std::filesystem::path resolve_fragment_path(
        const std::filesystem::path& directory, std::string_view prefix,
        std::span<const std::string> fallbacks, u32 permutation) {
        const std::string suffix = "." + std::to_string(permutation) + ".frag.spv";
        const auto candidate = directory / (std::string(prefix) + suffix);
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
        for (const std::string& fallback : fallbacks) {
            const auto path = directory / (fallback + suffix);
            if (std::filesystem::exists(path)) {
                return path;
            }
        }
        return candidate;
    }

    // Re-reads SPIR-V and drops cached pipelines. The caller must wait for the device to idle
    // before calling this (pipelines may still be referenced by in-flight frames).
    [[nodiscard]] bool reload();
    [[nodiscard]] bool reload_if_changed();

    // `instanced` selects the instanced vertex module (see
    // ShaderLibraryDesc::instanced_vertex_path) and returns nullptr when the library has none.
    [[nodiscard]] rhi::Pipeline* get(u32 permutation, bool use_swapchain_format = true,
                                     rhi::TextureFormat color_format = rhi::TextureFormat::Bgra8Srgb,
                                     bool depth_attachment = true, bool depth_test = true,
                                     bool depth_write = true, bool cull_back_faces = true,
                                     bool front_face_clockwise = true,
                                     bool velocity_attachment = false, bool instanced = false);

    void clear();
    // Number of distinct shader-key values: 4 base fragment bits, the skinned bit and the four
    // lobe bits (2^9 = 512). Fragment modules themselves are 32 (16 base + 16 lobe families).
    [[nodiscard]] u32 permutation_count() const { return 512; }

private:
    struct Module {
        std::vector<u8> code;
        std::filesystem::file_time_type modified{};
    };

    [[nodiscard]] bool read_modules(bool initial);
    [[nodiscard]] const std::vector<u8>& fragment_code(u32 permutation) const;
    [[nodiscard]] std::filesystem::path fragment_path(u32 permutation) const;

    rhi::Device& device_;
    ShaderLibraryDesc desc_{};
    std::vector<rhi::VertexAttribute> attributes_;
    std::vector<rhi::VertexAttribute> skinned_attributes_;
    std::vector<rhi::VertexAttribute> instance_attributes_;
    std::vector<const rhi::DescriptorSetLayout*> set_layouts_;
    Module vertex_;
    Module skinned_vertex_;
    Module instanced_vertex_;
    std::vector<Module> fragments_;
    std::unordered_map<u64, std::unique_ptr<rhi::Pipeline>> cache_;
    bool loaded_ = false;
};

} // namespace whale::renderer
