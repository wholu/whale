#include "whale/editor/EditorScene.h"

#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/core/Log.h"
#include "whale/editor/AssetDatabase.h"
#include "whale/editor/AssetRecovery.h"
#include "whale/editor/EditorComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace whale::editor {
namespace {

renderer::MeshVertex make_vertex(const Vec3& position, const Vec3& normal, const Vec2& uv,
                                 const Vec4& tangent = {1.0f, 0.0f, 0.0f, 1.0f}) {
    return {position, normal, uv, tangent, {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
}

void build_plane(std::vector<renderer::MeshVertex>& vertices, std::vector<u32>& indices,
                 f32 half_extent) {
    const Vec3 normal{0.0f, 1.0f, 0.0f};
    const Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    vertices.push_back(make_vertex({-half_extent, 0.0f, -half_extent}, normal, {0.0f, 0.0f}, tangent));
    vertices.push_back(make_vertex({half_extent, 0.0f, -half_extent}, normal, {1.0f, 0.0f}, tangent));
    vertices.push_back(make_vertex({half_extent, 0.0f, half_extent}, normal, {1.0f, 1.0f}, tangent));
    vertices.push_back(make_vertex({-half_extent, 0.0f, half_extent}, normal, {0.0f, 1.0f}, tangent));
    // Clockwise when viewed from above, matching the negative-height viewport convention.
    indices = {0, 2, 3, 0, 1, 2};
}

void build_box(std::vector<renderer::MeshVertex>& vertices, std::vector<u32>& indices, f32 half_extent) {
    const f32 h = half_extent;
    struct Face {
        Vec3 normal;
        Vec3 corners[4];
    };
    const Face faces[6] = {
        {{0, 0, 1}, {{-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h}}},
        {{0, 0, -1}, {{h, -h, -h}, {-h, -h, -h}, {-h, h, -h}, {h, h, -h}}},
        {{1, 0, 0}, {{h, -h, h}, {h, -h, -h}, {h, h, -h}, {h, h, h}}},
        {{-1, 0, 0}, {{-h, -h, -h}, {-h, -h, h}, {-h, h, h}, {-h, h, -h}}},
        {{0, 1, 0}, {{-h, h, h}, {h, h, h}, {h, h, -h}, {-h, h, -h}}},
        {{0, -1, 0}, {{-h, -h, -h}, {h, -h, -h}, {h, -h, h}, {-h, -h, h}}},
    };
    for (const Face& face : faces) {
        const u32 base = static_cast<u32>(vertices.size());
        for (u32 corner = 0; corner < 4; ++corner) {
            const f32 u = (corner == 1 || corner == 2) ? 1.0f : 0.0f;
            const f32 v = corner >= 2 ? 1.0f : 0.0f;
            vertices.push_back(make_vertex(face.corners[corner], face.normal, {u, v}));
        }
        indices.insert(indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
    }
}

void build_uv_sphere(std::vector<renderer::MeshVertex>& vertices, std::vector<u32>& indices,
                     u32 segments, u32 rings, f32 radius) {
    for (u32 ring = 0; ring <= rings; ++ring) {
        const f32 v = static_cast<f32>(ring) / static_cast<f32>(rings);
        const f32 phi = v * 3.14159265358979323846f;
        for (u32 segment = 0; segment <= segments; ++segment) {
            const f32 u = static_cast<f32>(segment) / static_cast<f32>(segments);
            const f32 theta = u * 2.0f * 3.14159265358979323846f;
            const f32 sin_phi = std::sin(phi);
            const Vec3 normal{sin_phi * std::cos(theta), std::cos(phi), sin_phi * std::sin(theta)};
            const Vec3 tangent{-std::sin(theta), 0.0f, std::cos(theta)};
            vertices.push_back(make_vertex(normal * radius, normal, {u, v}, {tangent, 1.0f}));
        }
    }
    for (u32 ring = 0; ring < rings; ++ring) {
        for (u32 segment = 0; segment < segments; ++segment) {
            const u32 a = ring * (segments + 1) + segment;
            const u32 b = a + segments + 1;
            indices.push_back(a);
            indices.push_back(b);
            indices.push_back(a + 1);
            indices.push_back(a + 1);
            indices.push_back(b);
            indices.push_back(b + 1);
        }
    }
}

f32 srgb_to_linear(f32 value) {
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

f32 linear_to_srgb(f32 value) {
    return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

AABB compute_bounds(const std::vector<renderer::MeshVertex>& vertices) {
    AABB bounds;
    for (const renderer::MeshVertex& vertex : vertices) {
        bounds.expand(vertex.position);
    }
    if (vertices.empty()) {
        bounds = AABB::from_center_extents({0.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f});
    }
    return bounds;
}

} // namespace

EditorScene::EditorScene() = default;
EditorScene::~EditorScene() = default;

bool EditorScene::initialize(rhi::Device& device, Scene& scene,
                             const std::filesystem::path& asset_root) {
    device_ = &device;
    scene_ = &scene;
    asset_root_ = asset_root;

    static const rhi::DescriptorBinding material_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
        // M24 toon ramp sampler; Material always writes binding 6 (falling back to the
        // base-color texture), so the editor layout must declare it too.
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    material_layout_ = device_->create_descriptor_set_layout(material_bindings);
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = true;
    sampler_desc.mip_linear = true;
    sampler_desc.anisotropy = 4;
    material_sampler_ = device_->create_sampler(sampler_desc);
    if (!material_layout_ || !material_sampler_) {
        WHALE_LOG_ERROR("editor", "failed to create the editor material layout/sampler");
        return false;
    }

    white_srgb_ = solid(rhi::TextureFormat::Rgba8Srgb, {255, 255, 255, 255}, "editor_white");
    flat_normal_ = solid(rhi::TextureFormat::Rgba8Unorm, {128, 128, 255, 255}, "editor_flat_normal");
    default_orm_ = solid(rhi::TextureFormat::Rgba8Unorm, {255, 255, 255, 255}, "editor_default_orm");
    black_emissive_ = solid(rhi::TextureFormat::Rgba8Srgb, {0, 0, 0, 255}, "editor_black");
    if (!white_srgb_ || !flat_normal_ || !default_orm_ || !black_emissive_) {
        WHALE_LOG_ERROR("editor", "failed to create editor fallback textures");
        return false;
    }

    if (!add_primitive_meshes()) {
        return false;
    }

    // Default scene: a ground plane and four primitives so the hierarchy and inspector
    // have something to manipulate on first launch.
    (void)create_entity("Ground", {0.0f, 0.0f, 0.0f}, 0, {0.52f, 0.54f, 0.57f, 1.0f});
    (void)create_entity("Box", {0.0f, 0.6f, 0.0f}, 1, {0.78f, 0.34f, 0.24f, 1.0f});
    (void)create_entity("Sphere", {2.2f, 0.75f, 0.2f}, 2, {0.25f, 0.55f, 0.82f, 1.0f});
    (void)create_entity("Metal Box", {-2.2f, 0.5f, 1.1f}, 1, {0.86f, 0.72f, 0.35f, 1.0f});
    (void)create_entity("Sphere 2", {0.4f, 0.5f, -2.2f}, 2, {0.30f, 0.72f, 0.42f, 1.0f});
    return true;
}

bool EditorScene::add_primitive_meshes() {
    struct Primitive {
        const char* name;
        std::vector<renderer::MeshVertex> vertices;
        std::vector<u32> indices;
    };
    std::array<Primitive, 3> primitives{};
    primitives[0].name = "Plane";
    build_plane(primitives[0].vertices, primitives[0].indices, 12.0f);
    primitives[1].name = "Box";
    build_box(primitives[1].vertices, primitives[1].indices, 0.5f);
    primitives[2].name = "Sphere";
    build_uv_sphere(primitives[2].vertices, primitives[2].indices, 48, 24, 0.5f);

    for (Primitive& primitive : primitives) {
        const std::vector<renderer::Submesh> submeshes = {
            {0, static_cast<u32>(primitive.indices.size()), 0}};
        auto mesh = std::make_unique<renderer::Mesh>();
        if (!mesh->create(*device_, primitive.vertices, primitive.indices, submeshes)) {
            WHALE_LOG_ERROR("editor", "failed to create the '{}' primitive mesh", primitive.name);
            return false;
        }
        EditorMeshInfo info;
        info.name = primitive.name;
        info.mesh = std::move(mesh);
        info.bounds = compute_bounds(primitive.vertices);
        meshes_.push_back(std::move(info));
    }
    return true;
}

rhi::Texture* EditorScene::add_texture(const rhi::TextureDesc& desc, const void* pixels, u64 size) {
    auto texture = device_->create_texture(desc);
    if (!texture) {
        return nullptr;
    }
    if (pixels != nullptr && !device_->upload_texture(*texture, pixels, size)) {
        return nullptr;
    }
    rhi::Texture* pointer = texture.get();
    textures_.push_back(std::move(texture));
    return pointer;
}

rhi::Texture* EditorScene::solid(rhi::TextureFormat format, std::array<u8, 4> rgba, const char* name) {
    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = format;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    return add_texture(desc, rgba.data(), rgba.size());
}

Entity EditorScene::create_entity_internal(std::string name, const Vec3& position, u32 mesh_index,
                                           const Vec4& color, const rhi::Texture* albedo) {
    const Entity entity = scene_->create_with_transform();
    scene_->registry().emplace<NameComponent>(entity, std::move(name));
    RenderableComponent renderable;
    renderable.mesh = mesh_index;
    scene_->registry().emplace<RenderableComponent>(entity, renderable);
    EditorMaterialComponent material;
    material.base_color = color;
    scene_->registry().emplace<EditorMaterialComponent>(entity, material);
    scene_->transforms().set_local(entity, position, Quat::identity(), Vec3::one());
    EntityGpu& gpu = gpu_[entity];
    gpu.albedo = albedo;
    return entity;
}

Entity EditorScene::create_entity(std::string name, const Vec3& position, u32 mesh_index,
                                  const Vec4& color) {
    return create_entity_internal(std::move(name), position, mesh_index, color, nullptr);
}

void EditorScene::delete_entity(Entity entity) {
    gpu_.erase(entity);
    if (scene_ != nullptr) {
        (void)scene_->destroy(entity);
    }
}

renderer::Material* EditorScene::ensure_material(Entity entity, usize slot) {
    auto found = gpu_.find(entity);
    if (found == gpu_.end()) {
        found = gpu_.emplace(entity, EntityGpu{}).first;
    }
    EntityGpu& gpu = found->second;
    std::unique_ptr<renderer::Material>& cached = gpu.materials[slot & 1u];
    if (cached != nullptr) {
        return cached.get();
    }

    renderer::MaterialUniforms uniforms;
    uniforms.model = Mat4::identity();
    uniforms.normal_matrix = Mat4::identity();
    uniforms.prev_model = Mat4::identity();
    uniforms.base_color = {0.8f, 0.8f, 0.8f, 1.0f};
    uniforms.params = {0.0f, 0.45f, 1.0f, 1.0f};
    uniforms.flags = renderer::MaterialFlagOcclusion;
    renderer::MaterialTextures textures;
    textures.base_color = gpu.albedo != nullptr ? gpu.albedo : white_srgb_;
    textures.normal = flat_normal_;
    textures.orm = default_orm_;
    textures.emissive = black_emissive_;

    auto material = std::make_unique<renderer::Material>();
    if (!material->create(*device_, *material_layout_, uniforms, textures, *material_sampler_)) {
        WHALE_LOG_ERROR("editor", "failed to create a material for entity {}", entity);
        return nullptr;
    }
    cached = std::move(material);
    return cached.get();
}

void EditorScene::sync() {
    for (auto it = gpu_.begin(); it != gpu_.end();) {
        const Entity entity = it->first;
        if (!scene_->registry().valid(entity) || !scene_->registry().has<RenderableComponent>(entity)) {
            it = gpu_.erase(it);
        } else {
            ++it;
        }
    }
}

void EditorScene::update() {
    if (scene_ == nullptr) {
        return;
    }
    scene_->transforms().resolve_dirty();
    draw_items_.clear();
    const usize slot = static_cast<usize>(device_->frame_index() % 2u);

    for (Entity entity : scene_->registry().entities()) {
        const RenderableComponent* renderable = scene_->registry().try_get<RenderableComponent>(entity);
        if (renderable == nullptr) {
            continue;
        }
        renderer::Mesh* mesh_ptr = mesh(renderable->mesh);
        if (mesh_ptr == nullptr) {
            continue;
        }
        renderer::Material* material_ptr = ensure_material(entity, slot);
        if (material_ptr == nullptr) {
            continue;
        }

        const Mat4 world = scene_->transforms().world_matrix(entity);
        const EditorMaterialComponent* authored =
            scene_->registry().try_get<EditorMaterialComponent>(entity);
        Vec4 color = authored != nullptr ? authored->base_color : Vec4(0.8f, 0.8f, 0.8f, 1.0f);
        const f32 metallic = authored != nullptr ? authored->metallic : 0.0f;
        const f32 roughness = authored != nullptr ? authored->roughness : 0.45f;
        const f32 emissive = authored != nullptr ? authored->emissive_strength : 0.0f;

        renderer::MaterialUniforms uniforms;
        uniforms.model = world;
        uniforms.normal_matrix = renderer::normal_matrix(world);
        uniforms.prev_model = gpu_[entity].previous_model;
        gpu_[entity].previous_model = world;
        uniforms.base_color = {srgb_to_linear(std::clamp(color.x, 0.0f, 1.0f)),
                               srgb_to_linear(std::clamp(color.y, 0.0f, 1.0f)),
                               srgb_to_linear(std::clamp(color.z, 0.0f, 1.0f)),
                               std::clamp(color.w, 0.0f, 1.0f)};
        uniforms.params = {std::clamp(metallic, 0.0f, 1.0f), std::clamp(roughness, 0.0f, 1.0f), 1.0f,
                           1.0f};
        uniforms.flags = renderer::MaterialFlagOcclusion;
        if (emissive > 0.0f) {
            uniforms.flags |= renderer::MaterialFlagEmissive;
            uniforms.emissive = {uniforms.base_color.x * emissive, uniforms.base_color.y * emissive,
                                 uniforms.base_color.z * emissive, 1.0f};
        }
        (void)material_ptr->update(uniforms);

        DrawItem item;
        item.entity = entity;
        item.mesh = renderable->mesh;
        item.material = material_ptr;
        item.bounds = mesh_bounds(renderable->mesh).transformed(world);
        draw_items_.push_back(item);
    }
}

u32 EditorScene::draw_call_count() const {
    u32 count = 0;
    for (const DrawItem& item : draw_items_) {
        const renderer::Mesh* mesh_ptr = mesh(item.mesh);
        if (mesh_ptr != nullptr) {
            count += mesh_ptr->submesh_count();
        }
    }
    return count;
}

u32 EditorScene::add_model_mesh(const std::filesystem::path& path, std::string* error) {
    asset::Model model;
    if (!asset::load_gltf(path, model, error) || !model.valid()) {
        return std::numeric_limits<u32>::max();
    }

    std::vector<renderer::MeshVertex> vertices;
    vertices.reserve(model.vertices.size());
    AABB bounds;
    const Mat4 transform = model.transform;
    for (const asset::MeshVertex& source : model.vertices) {
        renderer::MeshVertex vertex;
        vertex.position = transform.transform_point(source.position);
        vertex.normal = normalize(transform.transform_direction(source.normal));
        vertex.uv = source.uv;
        vertex.tangent = source.tangent;
        vertex.joints = source.joints;
        vertex.weights = source.weights;
        vertices.push_back(vertex);
        bounds.expand(vertex.position);
    }
    std::vector<renderer::Submesh> submeshes;
    submeshes.reserve(model.submeshes.size());
    for (const asset::Submesh& source : model.submeshes) {
        submeshes.push_back({source.first_index, source.index_count, source.material_index});
    }
    if (submeshes.empty()) {
        submeshes.push_back({0, static_cast<u32>(model.indices.size()), 0});
    }

    auto mesh = std::make_unique<renderer::Mesh>();
    if (!mesh->create(*device_, vertices, model.indices, submeshes)) {
        if (error != nullptr) {
            *error = "failed to upload the glTF mesh";
        }
        return std::numeric_limits<u32>::max();
    }
    EditorMeshInfo info;
    info.name = path.filename().string();
    info.mesh = std::move(mesh);
    info.bounds = bounds;
    meshes_.push_back(std::move(info));
    return static_cast<u32>(meshes_.size() - 1);
}

Entity EditorScene::spawn_gltf(const std::filesystem::path& path, const Vec3& position) {
    std::error_code error_code;
    const std::string key = std::filesystem::weakly_canonical(path, error_code).generic_string();
    u32 mesh_index = static_cast<u32>(std::numeric_limits<u32>::max());
    const auto loaded = loaded_models_.find(key);
    if (loaded != loaded_models_.end()) {
        mesh_index = loaded->second;
    }

    asset::Model model;
    std::string error;
    rhi::Texture* albedo = nullptr;
    if (mesh_index == std::numeric_limits<u32>::max()) {
        mesh_index = add_model_mesh(path, &error);
        if (mesh_index == std::numeric_limits<u32>::max()) {
            WHALE_LOG_WARN("editor", "failed to drop '{}': {}", path.string(), error);
            return kInvalidEntity;
        }
        loaded_models_[key] = mesh_index;
    }

    if (asset::load_gltf(path, model, &error) && !model.materials.empty()) {
        const asset::Material& source = model.materials.front();
        asset::Image image;
        bool have_image = false;
        if (!source.base_color_texture.path.empty()) {
            have_image = asset::load_image(source.base_color_texture.path, image, nullptr);
        } else if (!source.base_color_texture.bytes.empty()) {
            have_image = asset::load_image_memory(source.base_color_texture.bytes, image, nullptr);
        }
        if (have_image && image.valid()) {
            rhi::TextureDesc desc;
            desc.width = image.width;
            desc.height = image.height;
            desc.format = rhi::TextureFormat::Rgba8Srgb;
            desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
            desc.name = "gltf_base_color";
            albedo = add_texture(desc, image.pixels.data(), image.pixels.size());
        }
    }

    const Vec4 base_color = model.materials.empty()
                                ? Vec4(0.80f, 0.82f, 0.86f, 1.0f)
                                : Vec4(linear_to_srgb(std::clamp(model.materials.front().base_color.x, 0.0f, 1.0f)),
                                       linear_to_srgb(std::clamp(model.materials.front().base_color.y, 0.0f, 1.0f)),
                                       linear_to_srgb(std::clamp(model.materials.front().base_color.z, 0.0f, 1.0f)),
                                       1.0f);
    const Entity entity = create_entity_internal(path.stem().string(), position, mesh_index, base_color,
                                                 albedo);
    attach_asset_reference(*scene_, entity, path, asset_root_, static_cast<u32>(AssetKind::Gltf));
    if (!model.materials.empty()) {
        if (EditorMaterialComponent* material =
                scene_->registry().try_get<EditorMaterialComponent>(entity)) {
            material->metallic = model.materials.front().metallic;
            material->roughness = model.materials.front().roughness;
        }
    }
    WHALE_LOG_INFO("editor", "spawned '{}' from '{}'", path.filename().string(), path.string());
    return entity;
}

const char* EditorScene::mesh_name(u32 index) const {
    return index < meshes_.size() ? meshes_[index].name.c_str() : "<none>";
}

renderer::Mesh* EditorScene::mesh(u32 index) const {
    return index < meshes_.size() ? meshes_[index].mesh.get() : nullptr;
}

const AABB& EditorScene::mesh_bounds(u32 index) const {
    static const AABB kEmpty = AABB::from_center_extents({0.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f});
    return index < meshes_.size() ? meshes_[index].bounds : kEmpty;
}

renderer::Material* EditorScene::material(Entity entity) const {
    const auto found = gpu_.find(entity);
    if (found == gpu_.end()) {
        return nullptr;
    }
    const usize slot = device_ != nullptr ? static_cast<usize>(device_->frame_index() % 2u) : 0u;
    return found->second.materials[slot].get();
}

void EditorScene::destroy() {
    draw_items_.clear();
    gpu_.clear();
    meshes_.clear();
    loaded_models_.clear();
    textures_.clear();
    white_srgb_ = nullptr;
    flat_normal_ = nullptr;
    default_orm_ = nullptr;
    black_emissive_ = nullptr;
    material_sampler_.reset();
    material_layout_.reset();
    scene_ = nullptr;
    device_ = nullptr;
}

} // namespace whale::editor
