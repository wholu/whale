#include "whale/renderer/ShaderLibrary.h"

#include <fstream>
#include <string>

#include "whale/core/Log.h"
#include "whale/renderer/Material.h"

namespace whale::renderer {
namespace {

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

std::filesystem::file_time_type modification_time(const std::filesystem::path& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    return error ? std::filesystem::file_time_type{} : time;
}

} // namespace

ShaderLibrary::ShaderLibrary(rhi::Device& device) : device_(device) {}
ShaderLibrary::~ShaderLibrary() = default;


std::filesystem::path ShaderLibrary::fragment_path(u32 permutation) const {
    return resolve_fragment_path(desc_.fragment_directory, desc_.fragment_prefix,
                                 desc_.fragment_prefix_fallbacks, permutation);
}

bool ShaderLibrary::read_modules(bool initial) {
    Module vertex;
    vertex.modified = modification_time(desc_.vertex_path);
    vertex.code = read_binary_file(desc_.vertex_path);
    if (vertex.code.empty()) {
        WHALE_LOG_ERROR("shader", "failed to read '{}'", desc_.vertex_path.string());
        return false;
    }

    Module instanced_vertex;
    if (!desc_.instanced_vertex_path.empty()) {
        instanced_vertex.modified = modification_time(desc_.instanced_vertex_path);
        instanced_vertex.code = read_binary_file(desc_.instanced_vertex_path);
        if (instanced_vertex.code.empty()) {
            WHALE_LOG_ERROR("shader", "failed to read '{}'", desc_.instanced_vertex_path.string());
            return false;
        }
    }

    Module skinned_vertex;
    if (!desc_.skinned_vertex_path.empty()) {
        skinned_vertex.modified = modification_time(desc_.skinned_vertex_path);
        skinned_vertex.code = read_binary_file(desc_.skinned_vertex_path);
        if (skinned_vertex.code.empty()) {
            WHALE_LOG_ERROR("shader", "failed to read '{}'", desc_.skinned_vertex_path.string());
            return false;
        }
    }

    // 0-15 are the pre-lane base permutations. 16-31 repeat them with MATERIAL_LOBES enabled;
    // the four lobe feature bits collapse into that one family so the module count stays 32.
    std::vector<Module> fragments(32);
    bool changed = initial || vertex.modified != vertex_.modified ||
                   skinned_vertex.modified != skinned_vertex_.modified;
    for (u32 permutation = 0; permutation < 32; ++permutation) {
        const std::filesystem::path path = fragment_path(permutation);
        Module& module = fragments[permutation];
        module.modified = modification_time(path);
        module.code = read_binary_file(path);
        if (module.code.empty()) {
            WHALE_LOG_ERROR("shader", "failed to read '{}'", path.string());
            return false;
        }
        if (permutation < fragments_.size() && module.modified != fragments_[permutation].modified) {
            changed = true;
        }
    }

    vertex_ = std::move(vertex);
    skinned_vertex_ = std::move(skinned_vertex);
    instanced_vertex_ = std::move(instanced_vertex);
    fragments_ = std::move(fragments);
    loaded_ = true;
    return changed;
}

bool ShaderLibrary::load(const ShaderLibraryDesc& desc) {
    desc_ = desc;
    attributes_.assign(desc.attributes.begin(), desc.attributes.end());
    skinned_attributes_.assign(desc.skinned_attributes.begin(), desc.skinned_attributes.end());
    if (skinned_attributes_.empty()) {
        skinned_attributes_ = attributes_;
    }
    instance_attributes_.assign(desc.instance_attributes.begin(), desc.instance_attributes.end());
    set_layouts_.assign(desc.set_layouts.begin(), desc.set_layouts.end());
    cache_.clear();
    return read_modules(true);
}

bool ShaderLibrary::reload() {
    const bool changed = read_modules(!loaded_);
    if (!changed) {
        return false;
    }
    cache_.clear();
    WHALE_LOG_INFO("shader", "PBR shader modules reloaded");
    return true;
}

bool ShaderLibrary::reload_if_changed() {
    if (!loaded_) {
        return false;
    }
    return reload();
}

const std::vector<u8>& ShaderLibrary::fragment_code(u32 permutation) const {
    WHALE_ASSERT(permutation < fragments_.size(), "Invalid shader permutation");
    return fragments_[permutation % fragments_.size()].code;
}

rhi::Pipeline* ShaderLibrary::get(u32 permutation, bool use_swapchain_format,
                                  rhi::TextureFormat color_format, bool depth_attachment,
                                  bool depth_test, bool depth_write, bool cull_back_faces,
                                  bool front_face_clockwise, bool velocity_attachment,
                                  bool instanced) {
    if (!loaded_) {
        return nullptr;
    }
    if (instanced && (instanced_vertex_.code.empty() || instance_attributes_.empty())) {
        return nullptr;
    }
    const u32 shader_key = permutation & 511u;
    const bool skinned = (shader_key & ShaderPermutationSkinned) != 0;
    const u32 base_permutation = shader_key & 15u;
    const bool lobes = (shader_key & kShaderPermutationLobeMask) != 0u;
    const u32 fragment_permutation = base_permutation + (lobes ? 16u : 0u);
    if (skinned && skinned_vertex_.code.empty()) {
        WHALE_LOG_ERROR("shader", "skinned pipeline requested without a skinned vertex module");
        return nullptr;
    }
    const u64 format_bits = static_cast<u64>(use_swapchain_format ? 0u : static_cast<u32>(color_format) + 1u);
    const u64 key = static_cast<u64>(shader_key) | (format_bits << 8) |
                    (static_cast<u64>(depth_attachment) << 16) |
                    (static_cast<u64>(depth_test) << 17) | (static_cast<u64>(depth_write) << 18) |
                    (static_cast<u64>(cull_back_faces) << 19) |
                    (static_cast<u64>(front_face_clockwise) << 20) |
                    (static_cast<u64>(velocity_attachment) << 21) |
                    (static_cast<u64>(instanced) << 22);

    const auto existing = cache_.find(key);
    if (existing != cache_.end()) {
        return existing->second.get();
    }

    WHALE_LOG_DEBUG("shader", "creating PBR pipeline with {} descriptor set layouts",
                  set_layouts_.size());
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv =
        instanced ? instanced_vertex_.code : (skinned ? skinned_vertex_.code : vertex_.code);
    const std::vector<u8>& fragment = fragment_code(fragment_permutation);
    pipeline_desc.fragment_spirv = fragment;
    pipeline_desc.attributes = skinned ? std::span<const rhi::VertexAttribute>(skinned_attributes_)
                                       : std::span<const rhi::VertexAttribute>(attributes_);
    if (instanced) {
        pipeline_desc.instance_attributes =
            std::span<const rhi::VertexAttribute>(instance_attributes_);
        pipeline_desc.instance_stride = desc_.instance_stride;
    }
    pipeline_desc.descriptor_layouts = set_layouts_;
    pipeline_desc.vertex_stride = desc_.vertex_stride;
    pipeline_desc.push_constant_size = desc_.push_constant_size;
    pipeline_desc.depth_test = depth_test;
    pipeline_desc.depth_write = depth_write;
    pipeline_desc.cull_back_faces = cull_back_faces;
    pipeline_desc.use_swapchain_format = use_swapchain_format;
    pipeline_desc.color_format = color_format;
    pipeline_desc.depth_attachment = depth_attachment;
    pipeline_desc.front_face_clockwise = front_face_clockwise;
    pipeline_desc.color_attachment_count = velocity_attachment ? 2u : 1u;
    pipeline_desc.color_format1 = rhi::TextureFormat::Rg16Float;
    // Named so a validation message can say which material permutation failed.
    pipeline_desc.debug_name = instanced ? "pbr_material_instanced"
                               : skinned ? "pbr_material_skinned"
                                         : "pbr_material";

    auto pipeline = device_.create_pipeline(pipeline_desc);
    if (!pipeline) {
        WHALE_LOG_ERROR("shader", "failed to create PBR pipeline (permutation {}, skinned={})", shader_key,
                      skinned);
        return nullptr;
    }
    rhi::Pipeline* result = pipeline.get();
    cache_.emplace(key, std::move(pipeline));
    return result;
}

void ShaderLibrary::clear() {
    cache_.clear();
}

} // namespace whale::renderer
