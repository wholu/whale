#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"
#include "whale/scene/Entity.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::editor {

struct EditorMeshInfo {
    std::string name;
    std::unique_ptr<renderer::Mesh> mesh;
    AABB bounds{};
};

class EditorScene {
public:
    EditorScene();
    ~EditorScene();

    EditorScene(const EditorScene&) = delete;
    EditorScene& operator=(const EditorScene&) = delete;

    [[nodiscard]] bool initialize(rhi::Device& device, Scene& scene,
                                  const std::filesystem::path& asset_root);
    void destroy();

    [[nodiscard]] rhi::Device& device() const { return *device_; }
    [[nodiscard]] const rhi::DescriptorSetLayout& material_layout() const { return *material_layout_; }
    [[nodiscard]] const rhi::Sampler& material_sampler() const { return *material_sampler_; }

    [[nodiscard]] Entity create_entity(std::string name, const Vec3& position, u32 mesh_index,
                                       const Vec4& color);
    void delete_entity(Entity entity);
    // Loads a glTF and spawns one entity for its first mesh. Reuses an already loaded
    // mesh when the same path is dropped twice.
    [[nodiscard]] Entity spawn_gltf(const std::filesystem::path& path, const Vec3& position);

    void sync();
    // Rewrites per-entity material uniforms from world transforms and editor components.
    // Call once per rendered frame after TransformSystem::resolve_dirty().
    void update();

    [[nodiscard]] u32 mesh_count() const { return static_cast<u32>(meshes_.size()); }
    [[nodiscard]] const char* mesh_name(u32 index) const;
    [[nodiscard]] renderer::Mesh* mesh(u32 index) const;
    [[nodiscard]] const AABB& mesh_bounds(u32 index) const;
    [[nodiscard]] renderer::Material* material(Entity entity) const;

    struct DrawItem {
        Entity entity = kInvalidEntity;
        u32 mesh = 0;
        renderer::Material* material = nullptr;
        AABB bounds{};
    };
    [[nodiscard]] const std::vector<DrawItem>& draw_items() const { return draw_items_; }
    [[nodiscard]] u32 draw_call_count() const;

private:
    struct EntityGpu {
        // Two material instances (per frame in flight) so a host write for frame N never
        // races a GPU read of the same UBO in frame N-1.
        std::array<std::unique_ptr<renderer::Material>, 2> materials;
        Mat4 previous_model = Mat4::identity();
        const rhi::Texture* albedo = nullptr;
    };

    [[nodiscard]] bool add_primitive_meshes();
    [[nodiscard]] rhi::Texture* add_texture(const rhi::TextureDesc& desc, const void* pixels = nullptr,
                                            u64 size = 0);
    [[nodiscard]] rhi::Texture* solid(rhi::TextureFormat format, std::array<u8, 4> rgba,
                                      const char* name);
    [[nodiscard]] renderer::Material* ensure_material(Entity entity, usize slot);
    [[nodiscard]] u32 add_model_mesh(const std::filesystem::path& path, std::string* error);
    [[nodiscard]] Entity create_entity_internal(std::string name, const Vec3& position, u32 mesh_index,
                                                const Vec4& color, const rhi::Texture* albedo);

    rhi::Device* device_ = nullptr;
    Scene* scene_ = nullptr;
    std::filesystem::path asset_root_;

    std::unique_ptr<rhi::DescriptorSetLayout> material_layout_;
    std::unique_ptr<rhi::Sampler> material_sampler_;
    std::vector<std::unique_ptr<rhi::Texture>> textures_;
    rhi::Texture* white_srgb_ = nullptr;
    rhi::Texture* flat_normal_ = nullptr;
    rhi::Texture* default_orm_ = nullptr;
    rhi::Texture* black_emissive_ = nullptr;

    std::vector<EditorMeshInfo> meshes_;
    std::unordered_map<Entity, EntityGpu> gpu_;
    std::unordered_map<std::string, u32> loaded_models_;
    std::vector<DrawItem> draw_items_;
};

} // namespace whale::editor
