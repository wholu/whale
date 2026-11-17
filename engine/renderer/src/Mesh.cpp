#include "whale/renderer/Mesh.h"

#include <cmath>

#include "whale/core/Log.h"

namespace whale::renderer {

Mesh::Mesh() = default;
Mesh::~Mesh() = default;

bool Mesh::create(rhi::Device& device, std::span<const MeshVertex> vertices, std::span<const u32> indices,
                  std::span<const Submesh> submeshes, const MeshletData* meshlets) {
    return create_impl(device, vertices, indices, submeshes, meshlets, false);
}

bool Mesh::create_dynamic(rhi::Device& device, std::span<const MeshVertex> vertices,
                          std::span<const u32> indices, std::span<const Submesh> submeshes) {
    return create_impl(device, vertices, indices, submeshes, nullptr, true);
}

bool Mesh::create_impl(rhi::Device& device, std::span<const MeshVertex> vertices,
                       std::span<const u32> indices, std::span<const Submesh> submeshes,
                       const MeshletData* meshlets, bool dynamic) {
    if (vertices.empty() || indices.empty()) {
        WHALE_LOG_ERROR("renderer", "Mesh::create needs vertices and indices");
        return false;
    }

    vertex_buffer_ = device.create_buffer(
        vertices.data(), vertices.size() * sizeof(MeshVertex),
        dynamic ? rhi::BufferUsage::DynamicVertex : rhi::BufferUsage::Vertex);
    index_buffer_ =
        device.create_buffer(indices.data(), indices.size() * sizeof(u32), rhi::BufferUsage::Index);
    dynamic_vertices_ = dynamic;
    vertex_count_ = static_cast<u32>(vertices.size());

    if (!vertex_buffer_ || !index_buffer_) {
        WHALE_LOG_ERROR("renderer", "failed to create mesh buffers");
        destroy();
        return false;
    }
    vertex_count_ = static_cast<u32>(vertices.size());

    if (meshlets != nullptr && !meshlets->meshlets.empty()) {
        meshlets_.assign(meshlets->meshlets.begin(), meshlets->meshlets.end());
        if (!meshlets->vertices.empty()) {
            meshlet_vertex_buffer_ =
                device.create_buffer(meshlets->vertices.data(), meshlets->vertices.size() * sizeof(u32),
                                     rhi::BufferUsage::Storage);
        }
        if (!meshlets->triangles.empty()) {
            meshlet_triangle_buffer_ = device.create_buffer(
                meshlets->triangles.data(), meshlets->triangles.size(), rhi::BufferUsage::Storage);
        }
        if (meshlets->vertices.empty() != meshlets->triangles.empty()) {
            WHALE_LOG_ERROR("renderer", "meshlet vertex and triangle arrays must both be present");
            destroy();
            return false;
        }
        if ((!meshlets->vertices.empty() && !meshlet_vertex_buffer_) ||
            (!meshlets->triangles.empty() && !meshlet_triangle_buffer_)) {
            WHALE_LOG_ERROR("renderer", "failed to create meshlet buffers");
            destroy();
            return false;
        }
    }

    submeshes_.assign(submeshes.begin(), submeshes.end());
    if (submeshes_.empty()) {
        submeshes_.push_back({0, static_cast<u32>(indices.size())});
    }
    index_count_ = static_cast<u32>(indices.size());
    return true;
}

bool Mesh::update_vertices(std::span<const MeshVertex> vertices) {
    if (!dynamic_vertices_ || vertex_buffer_ == nullptr || vertices.size() != vertex_count_) {
        return false;
    }
    for (const MeshVertex& vertex : vertices) {
        if (!std::isfinite(vertex.position.x) || !std::isfinite(vertex.position.y) ||
            !std::isfinite(vertex.position.z) || !std::isfinite(vertex.normal.x) ||
            !std::isfinite(vertex.normal.y) || !std::isfinite(vertex.normal.z) ||
            !std::isfinite(vertex.tangent.x) || !std::isfinite(vertex.tangent.y) ||
            !std::isfinite(vertex.tangent.z)) {
            WHALE_LOG_ERROR("renderer", "Mesh::update_vertices rejected a non-finite vertex");
            return false;
        }
    }
    return vertex_buffer_->write(vertices.data(), vertices.size() * sizeof(MeshVertex));
}

void Mesh::destroy() {
    vertex_buffer_.reset();
    index_buffer_.reset();
    meshlet_vertex_buffer_.reset();
    meshlet_triangle_buffer_.reset();
    submeshes_.clear();
    meshlets_.clear();
    index_count_ = 0;
    vertex_count_ = 0;
    dynamic_vertices_ = false;
}


bool Mesh::valid() const {
    return vertex_buffer_ != nullptr && index_buffer_ != nullptr;
}

u32 Mesh::index_count() const {
    return index_count_;
}

u32 Mesh::submesh_count() const {
    return static_cast<u32>(submeshes_.size());
}

const Submesh& Mesh::submesh(u32 index) const {
    WHALE_ASSERT(index < submeshes_.size(), "Invalid submesh index");
    return submeshes_[index];
}

bool Mesh::has_meshlets() const {
    return !meshlets_.empty() && meshlet_vertex_buffer_ != nullptr && meshlet_triangle_buffer_ != nullptr;
}

u32 Mesh::meshlet_count() const {
    return static_cast<u32>(meshlets_.size());
}

const Meshlet& Mesh::meshlet(u32 index) const {
    WHALE_ASSERT(index < meshlets_.size(), "Invalid meshlet index");
    return meshlets_[index];
}

void Mesh::bind(rhi::CommandList& commands) const {
    WHALE_ASSERT(valid(), "Mesh is not valid");
    commands.bind_vertex_buffer(*vertex_buffer_);
    commands.bind_index_buffer(*index_buffer_);
}

void Mesh::draw(rhi::CommandList& commands, u32 submesh_index) const {
    WHALE_ASSERT(valid(), "Mesh is not valid");
    const Submesh& range = submesh(submesh_index);
    commands.draw_indexed(range.index_count, 1, range.first_index);
}

void Mesh::draw_instanced(rhi::CommandList& commands, u32 submesh_index, u32 instance_count,
                          u32 first_instance) const {
    WHALE_ASSERT(valid(), "Mesh is not valid");
    if (instance_count == 0) {
        return;
    }
    const Submesh& range = submesh(submesh_index);
    commands.draw_indexed(range.index_count, instance_count, range.first_index, 0,
                          first_instance);
}

} // namespace whale::renderer
