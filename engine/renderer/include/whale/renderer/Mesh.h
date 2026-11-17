#pragma once

#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

// Interleaved static-mesh vertex. Matches the attribute table used by the forward shader.
// Joints index the 128-entry palette; weights are normalized. Static geometry uses bone 0.
struct MeshVertex {
    Vec3 position;
    Vec3 normal;
    Vec2 uv;
    Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f}; // xyz + glTF handedness (w)
    Vec4 joints{0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 weights{1.0f, 0.0f, 0.0f, 0.0f};
};

static_assert(sizeof(MeshVertex) == 80, "MeshVertex must stay tightly packed for skinning");

struct Submesh {
    u32 first_index = 0;
    u32 index_count = 0;
    u32 material_index = 0;
};

// Meshlet metadata mirrors the cooked .kmesh 40-byte record. The arrays are
// uploaded as optional storage buffers; no raster pass consumes them yet.
struct Meshlet {
    u32 vertex_offset = 0;
    u32 triangle_offset = 0;
    u32 vertex_count = 0;
    u32 triangle_count = 0;
    Vec3 bounds_center{};
    f32 bounds_radius = 0.0f;
    std::array<i8, 3> cone_axis{};
    i8 cone_cutoff = 0;
    std::array<u8, 4> reserved{};
};

static_assert(sizeof(Meshlet) == 40, "Meshlet must match the cooked 40-byte layout");

struct MeshletData {
    std::span<const Meshlet> meshlets;
    std::span<const u32> vertices; // u32 indices into the mesh vertex buffer
    std::span<const u8> triangles; // 8-bit micro-indices into the per-meshlet slice
};

// Vertex/index buffers plus one draw range per submesh. Indices are always 32-bit.
class Mesh {
public:
    Mesh();
    ~Mesh();

    Mesh(const Mesh&) = delete;
    Mesh& operator=(const Mesh&) = delete;
    Mesh(Mesh&&) = delete;
    Mesh& operator=(Mesh&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, std::span<const MeshVertex> vertices,
                              std::span<const u32> indices, std::span<const Submesh> submeshes,
                              const MeshletData* meshlets = nullptr);
    // Same layout as create(), but the vertex buffer is host-visible so
    // update_vertices() can replace the stream every frame. Used by CPU-deformed
    // geometry such as cloth and CPU-evaluated morph targets.
    [[nodiscard]] bool create_dynamic(rhi::Device& device, std::span<const MeshVertex> vertices,
                                      std::span<const u32> indices,
                                      std::span<const Submesh> submeshes);
    // Replaces every vertex of a dynamic mesh. Returns false for a static mesh,
    // a size mismatch, or a non-finite position/normal/tangent.
    [[nodiscard]] bool update_vertices(std::span<const MeshVertex> vertices);
    [[nodiscard]] bool dynamic_vertices() const noexcept { return dynamic_vertices_; }
    void destroy();

    [[nodiscard]] bool valid() const;
    [[nodiscard]] u32 index_count() const;
    [[nodiscard]] u32 submesh_count() const;
    [[nodiscard]] const Submesh& submesh(u32 index) const;

    [[nodiscard]] bool has_meshlets() const;
    [[nodiscard]] u32 meshlet_count() const;
    [[nodiscard]] const Meshlet& meshlet(u32 index) const;

    void bind(rhi::CommandList& commands) const;
    void draw(rhi::CommandList& commands, u32 submesh_index = 0) const;
    // Instanced variant. The caller binds the per-instance data at vertex
    // buffer binding 1 before calling.
    void draw_instanced(rhi::CommandList& commands, u32 submesh_index, u32 instance_count,
                        u32 first_instance = 0) const;

private:
    [[nodiscard]] bool create_impl(rhi::Device& device, std::span<const MeshVertex> vertices,
                                   std::span<const u32> indices,
                                   std::span<const Submesh> submeshes, const MeshletData* meshlets,
                                   bool dynamic);

    std::unique_ptr<rhi::Buffer> vertex_buffer_;
    std::unique_ptr<rhi::Buffer> index_buffer_;
    std::unique_ptr<rhi::Buffer> meshlet_vertex_buffer_;
    std::unique_ptr<rhi::Buffer> meshlet_triangle_buffer_;
    std::vector<Submesh> submeshes_;
    std::vector<Meshlet> meshlets_;
    u32 index_count_ = 0;
    u32 vertex_count_ = 0;
    bool dynamic_vertices_ = false;
};

} // namespace whale::renderer
