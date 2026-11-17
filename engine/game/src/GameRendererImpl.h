#pragma once

// The game renderer implementation, split out of
// engine/game/src/GameRenderer.cpp by the module-layout split lane.
//
// `struct GameRenderer::Impl` is the object every other unit's members belong to, so the
// type moved here with its anonymous-namespace helpers; the definitions elsewhere are its
// members and include this header.

#include "whale/game/GameRenderer.h"

#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/core/Log.h"
#include "whale/game/GameWorld.h"
#include "whale/game/MosaicDraw.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/math/ShadowCascade.h"
#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/AssetUpload.h"
#include "whale/renderer/Bloom.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/CloudShadowFallback.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Ibl.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/Profiler.h"
#include "whale/renderer/ShaderLibrary.h"
#include "whale/renderer/Shadow.h"
#include "whale/renderer/Sky.h"
#include "whale/renderer/Tonemap.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>


namespace whale::game {

namespace {

constexpr u32 kFramesInFlight = 2;
constexpr u32 kShadowCascades = 2;
constexpr u32 kShadowResolution = 2048;
// Converts the game's display sun tint into the atmosphere's linear sun illuminance.
constexpr f32 kSkySunScale = 18.0f;

struct CameraUniforms {
    alignas(16) Mat4 view;
    alignas(16) Mat4 projection;
    alignas(16) Mat4 view_projection;
    alignas(16) Mat4 prev_view_projection;
    alignas(16) Mat4 view_projection_unjittered;
    alignas(16) Vec4 position_exposure;
};
static_assert(sizeof(CameraUniforms) == 336, "Camera UBO must match std140 layout");

struct GpuLight {
    alignas(16) Vec4 position_range;
    alignas(16) Vec4 color_intensity;
    alignas(16) Vec4 direction_type;
    alignas(16) Vec4 spot_params;
};
static_assert(sizeof(GpuLight) == 64);

struct LightUniforms {
    alignas(16) Vec4 direction;
    alignas(16) Vec4 color;
    alignas(16) Vec4 ambient;
    alignas(16) Vec4 counts;
    GpuLight lights[8];
};
static_assert(sizeof(LightUniforms) == 576, "Light UBO must match std140 layout");

struct ViewParams {
    alignas(16) Mat4 inv_view_projection;
    alignas(16) Vec4 debug_flags;
    alignas(16) Vec4 sky_params;
    alignas(16) Vec4 sun_color;
};
static_assert(sizeof(ViewParams) == 112, "View UBO must match std140 layout");

inline std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

struct AssetPaths {
    std::filesystem::path asset_root;
    std::filesystem::path shader_directory;
};

inline whale::renderer::MeshVertex make_vertex(const whale::Vec3& position, const whale::Vec3& normal,
                                      const whale::Vec2& uv, const whale::Vec4& tangent) {
    return {position, normal, uv, tangent, {0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
}

inline void build_plane(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
                 whale::f32 half_extent, whale::f32 tile_scale) {
    const whale::Vec3 normal{0.0f, 1.0f, 0.0f};
    const whale::Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    vertices.push_back(make_vertex({-half_extent, 0.0f, -half_extent}, normal, {0.0f, 0.0f}, tangent));
    vertices.push_back(make_vertex({half_extent, 0.0f, -half_extent}, normal, {tile_scale, 0.0f}, tangent));
    vertices.push_back(
        make_vertex({half_extent, 0.0f, half_extent}, normal, {tile_scale, tile_scale}, tangent));
    vertices.push_back(make_vertex({-half_extent, 0.0f, half_extent}, normal, {0.0f, tile_scale}, tangent));
    indices = {0, 2, 3, 0, 1, 2};
}

inline void build_box(std::vector<whale::renderer::MeshVertex>& vertices, std::vector<whale::u32>& indices,
               whale::f32 half_extent) {
    const whale::f32 h = half_extent;
    struct Face {
        whale::Vec3 normal;
        whale::Vec3 corners[4];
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
        const whale::u32 base = static_cast<whale::u32>(vertices.size());
        for (whale::u32 corner = 0; corner < 4; ++corner) {
            const whale::f32 u = (corner == 1 || corner == 2) ? 1.0f : 0.0f;
            const whale::f32 v = corner >= 2 ? 1.0f : 0.0f;
            vertices.push_back(make_vertex(face.corners[corner], face.normal, {u, v}, {1, 0, 0, 1}));
        }
        indices.insert(indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
    }
}

inline bool load_ref_image(const whale::asset::TextureRef& ref, whale::asset::Image& image) {
    if (!ref.path.empty()) {
        return whale::asset::load_image(ref.path, image, nullptr);
    }
    if (!ref.bytes.empty()) {
        return whale::asset::load_image_memory(ref.bytes, image, nullptr);
    }
    return false;
}

struct GpuItem {
    const renderer::Mesh* mesh = nullptr;
    u32 submesh = 0;
    usize entity = 0;
    bool enabled = true;
    bool skinned = false;
    bool npc = false;
    bool dynamic = false;
    bool double_sided = false;
    bool alpha_mask = false;
    bool cast_shadow = true;
    bool front_face_clockwise = true;
    AABB bounds{};
    Mat4 previous_model = Mat4::identity();

    renderer::MaterialUniforms uniforms{};
    std::array<const rhi::Texture*, 4> textures{};
    std::array<std::unique_ptr<renderer::Material>, kFramesInFlight> materials;
};

// One instanced material bucket for streamed Mosaic cells. Every bucket owns a
// host-visible instance buffer per frame slot and resolves one cooked mesh (or
// the shared unit box); the opaque pass draws it once per bucket.
struct MosaicMeshBucket {
    std::string name;
    std::string mesh_key;
    std::string material_key;
    u32 primitive = 0;
    Vec4 base_color{0.58f, 0.56f, 0.52f, 1.0f};
    f32 roughness = 0.78f;
    f32 metallic = 0.0f;
    bool cast_shadow = true;
    bool resolved = false;
    AABB bounds{};
    u32 count = 0;
    // Frame ordinal of the last update that referenced this bucket. A bucket that stays at
    // count == 0 for the retirement window is erased so a long traversal cannot grow the table
    // (and its per-bucket instance buffers) without bound.
    u64 last_used_frame = 0;
    renderer::Mesh* mesh = nullptr;
    rhi::Texture* base_texture = nullptr;
    std::unique_ptr<renderer::Material> material;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> instances;
    std::array<u32, kFramesInFlight> capacities{};
};

} // namespace

struct GameRenderer::Impl {
    rhi::Device* device = nullptr;
    const GameWorld* world = nullptr;
    std::filesystem::path shader_directory;

    std::unique_ptr<rhi::DescriptorSetLayout> camera_layout;
    std::unique_ptr<rhi::DescriptorSetLayout> material_layout;
    std::unique_ptr<rhi::DescriptorSetLayout> ibl_layout;
    std::unique_ptr<rhi::DescriptorSetLayout> shadow_layout;
    std::unique_ptr<rhi::DescriptorSetLayout> shadow_depth_layout;
    // Forward PBR/TOON reserve set 6 for the AmbientVolume field. The game
    // scene currently authors no volumes, but the shader statically declares
    // the set, so the pipeline layout and every draw binding must still exist.
    // Sets 4 and 5 are unused placeholders that keep the forward set numbering.
    std::unique_ptr<rhi::DescriptorSetLayout> unused_layout4;
    std::unique_ptr<rhi::DescriptorSetLayout> unused_layout5;
    std::unique_ptr<renderer::AmbientVolumeField> ambient_volumes;
    std::unique_ptr<rhi::Sampler> material_sampler;
    std::unique_ptr<rhi::Sampler> ibl_sampler;
    std::unique_ptr<rhi::Sampler> lut_sampler;
    std::unique_ptr<rhi::Sampler> shadow_sampler;
    std::unique_ptr<rhi::Sampler> raw_shadow_sampler;
    // Set-3 bindings 4/5 are the cloud shadow map and its receiver block. The game renderer has
    // no cloud pass, so it always binds the white/zero fallback.
    renderer::CloudShadowFallback cloud_shadow_fallback;

    std::vector<std::unique_ptr<rhi::Texture>> textures;
    std::unordered_map<std::string, rhi::Texture*> texture_cache;
    rhi::Texture* white_srgb = nullptr;
    rhi::Texture* flat_normal = nullptr;
    rhi::Texture* default_orm = nullptr;
    rhi::Texture* black_emissive = nullptr;

    std::unordered_map<std::string, std::unique_ptr<renderer::Mesh>> meshes;
    std::vector<GpuItem> items;
    u32 draw_calls = 0;

    // Cooked generation. Source glTF draws stay resident so an entity can fall
    // back without rebuilding the mesh map; cooked items are appended after
    // cooked_item_start and retired through AssetUploader.
    std::unique_ptr<renderer::AssetUploader> uploader;
    std::vector<std::unique_ptr<renderer::Mesh>> cooked_meshes;
    std::vector<std::unique_ptr<rhi::Texture>> cooked_textures;
    std::shared_ptr<const CookedScenePlan> pending_cooked;
    usize cooked_item_start = 0;
    u32 cooked_draws = 0;
    u64 cooked_generation = 0;

    // analogue: the renderer listens for the paired cooked
    // mount/unmount broadcast. Only populated when the process-wide gate is on;
    // with it off these stay at their defaults and no callback is registered.
    u64 lifecycle_subscription = 0;
    // Defensive weak token: the observer is normally removed by destroy() before
    // Impl goes away, but a callback that ever outlives it becomes a no-op.
    std::shared_ptr<bool> lifecycle_alive = std::make_shared<bool>(true);
    u64 mounted_generation = 0;
    bool cooked_mounted = false;

    std::unique_ptr<renderer::ShaderLibrary> shaders;
    renderer::ShadowPipelineCache shadow_pipelines;
    // ShadowPipelineCache stores the spans from ShadowPipelineDesc and creates
    // pipelines lazily on the first caster, so the bytecode and attribute arrays
    // must outlive create_static_resources().
    std::vector<u8> shadow_vertex_code;
    std::vector<u8> shadow_skinned_code;
    std::vector<u8> shadow_instanced_code;
    std::vector<u8> shadow_fragment_code;
    std::array<rhi::VertexAttribute, 4> shadow_attributes{};
    std::array<rhi::VertexAttribute, 2> shadow_static_attributes{};
    renderer::SkyAtmospherePass sky;
    renderer::TonemapPass tonemap;
    renderer::BloomPass bloom;
    bool bloom_ready = false;
    bool logged_lights = false;

    renderer::IblTextures ibl;
    std::unique_ptr<rhi::DescriptorSet> ibl_set;

    std::unique_ptr<rhi::Texture> shadow_texture;
    std::unique_ptr<rhi::Texture> exposure_texture;
    std::unique_ptr<rhi::Texture> black_bloom;

    struct FrameResources {
        std::unique_ptr<rhi::Buffer> camera;
        std::unique_ptr<rhi::Buffer> lights;
        std::unique_ptr<rhi::Buffer> view;
        std::unique_ptr<rhi::DescriptorSet> set;
        std::unique_ptr<rhi::Buffer> shadow;
        std::unique_ptr<rhi::DescriptorSet> shadow_set;
        std::array<std::unique_ptr<rhi::Buffer>, kMaxShadowCascades> cascade;
        std::array<std::unique_ptr<rhi::DescriptorSet>, kMaxShadowCascades> cascade_set;
    };
    std::array<FrameResources, kFramesInFlight> frames;

    std::unique_ptr<renderer::FrameGraph> graph;
    renderer::Profiler* profiler = nullptr;
    renderer::TextureHandle hdr_handle = renderer::FrameGraph::kInvalid;
    u32 graph_width = 0;
    u32 graph_height = 0;

    // Streamed Mosaic cells. One instanced unit-box draw per material bucket;
    // the plan is owned by the caller and only read during render().
    std::unique_ptr<renderer::Mesh> mosaic_mesh;
    std::unique_ptr<rhi::Pipeline> mosaic_pipeline;
    std::unique_ptr<rhi::Pipeline> mosaic_shadow_pipeline;
    std::vector<MosaicMeshBucket> mosaic_buckets;
    std::vector<Mat4> mosaic_staging;
    // Cooked products referenced by the streamed plan. Keyed by the product path
    // relative to the plan's content root; a null entry records a load failure
    // so a broken product is not retried every frame.
    std::unordered_map<std::string, std::unique_ptr<renderer::Mesh>> mosaic_meshes;
    std::unordered_map<std::string, std::unique_ptr<rhi::Texture>> mosaic_textures;
    std::string mosaic_content_root;
    u32 mosaic_draw_calls = 0;
    u32 mosaic_instance_count = 0;
    u32 mosaic_shadow_casters = 0;
    // Monotonic update counter for bucket retirement.
    u64 mosaic_bucket_frame = 0;

    Mat4 previous_view_projection = Mat4::identity();
    std::vector<ShadowCascade> cascades;
    ShadowSettings shadow_settings;
    Vec3 sun_direction{0.350544f, 0.620963f, 0.701088f};
    Vec3 sun_color{1.0f, 0.86f, 0.70f};
    bool shadows_enabled = true;

    [[nodiscard]] bool create_static_resources(std::string* error);
    [[nodiscard]] bool create_mosaic_resources(std::string* error);
    void destroy_mosaic_resources();
    void update_mosaic(const MosaicDrawPlan& plan);
    void resolve_mosaic_bucket(MosaicMeshBucket& bucket);
    void draw_mosaic_opaque(rhi::CommandList& commands, usize frame_index);
    void draw_mosaic_shadow(rhi::CommandList& commands, usize frame_index, u32 cascade_index);
    [[nodiscard]] bool build_graph(u32 width, u32 height, std::string* error);
    void update_uniforms(const renderer::Camera& camera);
    void draw_shadow(rhi::CommandList& commands, u32 cascade_index);
    void draw_sky_view(rhi::CommandList& commands);
    void draw_sky(rhi::CommandList& commands);
    void draw_opaque(rhi::CommandList& commands);
    [[nodiscard]] Mat4 item_model(const GpuItem& item) const;
    [[nodiscard]] rhi::Texture* add_texture(const rhi::TextureDesc& desc, const void* pixels, u64 size);
    [[nodiscard]] rhi::Texture* solid(rhi::TextureFormat format, std::array<u8, 4> rgba, const char* name);
    [[nodiscard]] rhi::Texture* texture_for(const asset::Material& material);
    [[nodiscard]] renderer::Mesh* create_mesh(std::span<const renderer::MeshVertex> vertices,
                                              std::span<const u32> indices,
                                              std::span<const renderer::Submesh> submeshes, const char* name);
    [[nodiscard]] renderer::Mesh* model_mesh(const std::string& key, const asset::Model& model);
    void add_model_items(const std::string& key, const asset::Model& model, usize entity);
    void add_character_items();
    void add_procedural_items();
    [[nodiscard]] bool make_material(GpuItem& item, renderer::MaterialUniforms uniforms,
                                     std::array<const rhi::Texture*, 4> textures);
    [[nodiscard]] bool apply_cooked_plan(const CookedScenePlan& plan, std::string* error);
    void release_cooked(u64 drop_frame);
    void subscribe_cooked_unmount();
    void unsubscribe_cooked_unmount() noexcept;
    void on_cooked_lifecycle(const CookedLifecycleEvent& event);
};

} // namespace whale::game
