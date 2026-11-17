#include "whale/cooker/LodCook.h"

#include "whale/asset/CookedFormat.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <meshoptimizer.h>
#include <vector>

namespace whale::cooker {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] asset::CookedMeshLod make_lod0(const asset::CookedMesh& mesh) {
    asset::CookedMeshLod lod0;
    lod0.vertex_count = static_cast<u32>(mesh.vertices.size());
    lod0.index_count = static_cast<u32>(mesh.indices.size());
    lod0.submesh_count = static_cast<u32>(mesh.submeshes.size());
    lod0.screen_size = 1.0f;
    lod0.geometric_error = 0.0f;
    return lod0;
}

[[nodiscard]] bool level_in_range(const asset::CookedMesh& mesh, const asset::CookedMeshLod& level,
                                  std::string* error) {
    if (level.first_vertex > mesh.vertices.size() ||
        level.vertex_count > mesh.vertices.size() - level.first_vertex ||
        level.first_index > mesh.indices.size() || level.index_count > mesh.indices.size() - level.first_index ||
        level.first_submesh > mesh.submeshes.size() ||
        level.submesh_count > mesh.submeshes.size() - level.first_submesh) {
        set_error(error, "LOD range is outside the mesh arrays");
        return false;
    }
    return true;
}

[[nodiscard]] f32 lod_screen_size(u32 level, const LodChainOptions& options) {
    f32 value = 1.0f;
    for (u32 index = 0; index < level; ++index) {
        value /= static_cast<f32>(options.reduction);
        if (value < options.min_screen_size) {
            return options.min_screen_size;
        }
    }
    return value;
}

} // namespace

bool validate_lod_options(const LodChainOptions& options, std::string* error) {
    if (options.levels == 0 || options.levels > asset::kCookedMeshMaxLods) {
        set_error(error, "lod levels must be in 1.." + std::to_string(asset::kCookedMeshMaxLods));
        return false;
    }
    if (options.reduction < 2 || options.reduction > 16) {
        set_error(error, "lod reduction must be in 2..16");
        return false;
    }
    if (options.min_triangles == 0 || options.min_triangles > 65535) {
        set_error(error, "lod min_triangles must be in 1..65535");
        return false;
    }
    if (!std::isfinite(options.target_error) || options.target_error < 0.0f || options.target_error > 1.0f) {
        set_error(error, "lod target_error must be in 0..1");
        return false;
    }
    if (!std::isfinite(options.min_screen_size) || options.min_screen_size <= 0.0f ||
        options.min_screen_size >= 1.0f) {
        set_error(error, "lod min_screen_size must be in (0, 1)");
        return false;
    }
    return true;
}

bool build_lod_chain(asset::CookedMesh& mesh, const LodChainOptions& options, std::string* error) {
    if (!validate_lod_options(options, error)) {
        return false;
    }
    if (!mesh.valid()) {
        set_error(error, "cannot build a LOD chain for a mesh without geometry");
        return false;
    }
    for (const asset::CookedSubmesh& submesh : mesh.submeshes) {
        if (submesh.first_index > mesh.indices.size() ||
            submesh.index_count > mesh.indices.size() - submesh.first_index || submesh.index_count % 3 != 0) {
            set_error(error, "cannot build a LOD chain for a mesh with invalid submesh ranges");
            return false;
        }
    }

    mesh.lods.clear();
    mesh.lods.push_back(make_lod0(mesh));

    // Each submesh is a sparse subset of the level's vertex range: other submeshes may reuse the
    // same positions (material or hard-edge splits) or leave vertices unreferenced. SimplifySparse
    // compacts the subset first, which keeps meshoptimizer from mistaking unreferenced duplicate
    // positions for welds that block every collapse.
    unsigned int simplify_options = options.lock_border ? static_cast<unsigned int>(meshopt_SimplifyLockBorder) : 0u;
    simplify_options |= meshopt_SimplifySparse;

    while (mesh.lods.size() < options.levels) {
        const asset::CookedMeshLod previous = mesh.lods.back();
        if (!level_in_range(mesh, previous, error)) {
            return false;
        }
        const f32 screen_size = lod_screen_size(static_cast<u32>(mesh.lods.size()), options);
        if (!(screen_size < previous.screen_size)) {
            break; // the clamp reached the previous threshold: the chain is full
        }

        std::vector<u32> simplified;
        simplified.reserve(previous.index_count);
        std::vector<asset::CookedSubmesh> level_submeshes;
        level_submeshes.reserve(previous.submesh_count);
        f32 level_error = previous.geometric_error;
        bool simplified_any = false;

        const asset::MeshVertex* level_vertices = mesh.vertices.data() + previous.first_vertex;

        for (u32 submesh_index = 0; submesh_index < previous.submesh_count; ++submesh_index) {
            const asset::CookedSubmesh& submesh = mesh.submeshes[previous.first_submesh + submesh_index];
            const u32 triangle_count = submesh.index_count / 3;
            const u32 local_first = submesh.first_index - previous.first_index;

            std::vector<u32> local(submesh.index_count);
            for (u32 index = 0; index < submesh.index_count; ++index) {
                const u32 absolute = mesh.indices[previous.first_index + local_first + index];
                if (absolute < previous.first_vertex ||
                    absolute >= previous.first_vertex + previous.vertex_count) {
                    set_error(error, "LOD source index leaves the previous level's vertex range");
                    return false;
                }
                local[index] = absolute - previous.first_vertex;
            }

            std::vector<u32> output(submesh.index_count);
            u32 output_count = submesh.index_count;
            if (triangle_count > options.min_triangles) {
                const u32 target_triangles =
                    std::max(options.min_triangles, triangle_count / options.reduction);
                const u32 target_index_count = target_triangles * 3;
                if (target_index_count < submesh.index_count) {
                    f32 submesh_error = 0.0f;
                    const size_t result = meshopt_simplify(
                        output.data(), local.data(), local.size(), &level_vertices->position.x,
                        previous.vertex_count, sizeof(asset::MeshVertex), target_index_count,
                        options.target_error, simplify_options, &submesh_error);
                    if (result >= 3 && result < local.size() && result % 3 == 0) {
                        output_count = static_cast<u32>(result);
                        level_error = std::max(level_error, previous.geometric_error + submesh_error);
                        simplified_any = true;
                    }
                }
            }

            if (output_count == submesh.index_count) {
                std::copy(local.begin(), local.end(), output.begin());
            }

            // Optimize one draw range at a time: optimizeVertexCache reorders
            // within a range and would otherwise blend materials together.
            if (output_count >= 3) {
                meshopt_optimizeVertexCache(output.data(), output.data(), output_count, previous.vertex_count);
            }

            asset::CookedSubmesh merged;
            merged.first_index = static_cast<u32>(simplified.size());
            merged.index_count = output_count;
            merged.material_index = submesh.material_index;
            level_submeshes.push_back(merged);
            simplified.insert(simplified.end(), output.begin(), output.begin() + output_count);
        }

        if (!simplified_any || simplified.empty() || simplified.size() >= previous.index_count) {
            break;
        }

        // Indices are still local to the previous level's vertex range here;
        // meshopt_optimizeVertexFetch compacts the survivors into one
        // sequential vertex buffer and remaps the indices in place.
        std::vector<asset::MeshVertex> compact(previous.vertex_count);
        const size_t unique = meshopt_optimizeVertexFetch(
            compact.data(), simplified.data(), simplified.size(), level_vertices, previous.vertex_count,
            sizeof(asset::MeshVertex));
        if (unique == 0) {
            break;
        }
        compact.resize(unique);

        asset::CookedMeshLod lod;
        lod.first_vertex = static_cast<u32>(mesh.vertices.size());
        lod.vertex_count = static_cast<u32>(compact.size());
        lod.first_index = static_cast<u32>(mesh.indices.size());
        lod.index_count = static_cast<u32>(simplified.size());
        lod.first_submesh = static_cast<u32>(mesh.submeshes.size());
        lod.submesh_count = static_cast<u32>(level_submeshes.size());
        lod.screen_size = screen_size;
        lod.geometric_error = level_error;

        // Vertex fetch remapped indices into the compact range; make them
        // absolute now that the destination vertex offset is known.
        for (u32& index : simplified) {
            index += lod.first_vertex;
        }

        mesh.vertices.insert(mesh.vertices.end(), compact.begin(), compact.end());
        mesh.indices.insert(mesh.indices.end(), simplified.begin(), simplified.end());
        for (asset::CookedSubmesh& submesh : level_submeshes) {
            submesh.first_index += lod.first_index;
            mesh.submeshes.push_back(submesh);
        }
        mesh.lods.push_back(lod);
    }

    return true;
}

bool merge_hlod_proxy(std::span<const HlodSource> sources, const HlodMergeOptions& options,
                      asset::CookedMesh& proxy, std::string* error) {
    if (sources.empty()) {
        set_error(error, "HLOD proxy needs at least one source");
        return false;
    }
    if (options.build_lods && !validate_lod_options(options.lods, error)) {
        return false;
    }

    proxy = asset::CookedMesh{};
    proxy.flags |= asset::kCookedMeshFlagsHlodProxy;

    u32 next_material_base = 0;
    bool have_bounds = false;
    Vec3 bounds_min{};
    Vec3 bounds_max{};

    for (const HlodSource& source : sources) {
        if (source.mesh == nullptr || !source.mesh->valid()) {
            set_error(error, "HLOD source has no geometry");
            return false;
        }
        const asset::CookedMesh& mesh = *source.mesh;
        const bool lod_missing =
            mesh.lods.empty() ? source.lod != 0 : source.lod >= mesh.lods.size();
        if (lod_missing) {
            set_error(error, "HLOD source LOD index is out of range");
            return false;
        }
        const asset::CookedMeshLod level = mesh.lods.empty() ? make_lod0(mesh) : mesh.lods[source.lod];
        if (!level_in_range(mesh, level, error)) {
            return false;
        }

        const u32 material_base = options.auto_material_base ? next_material_base : source.material_base;
        u32 max_material = 0;
        bool have_material = false;

        const u32 vertex_base = static_cast<u32>(proxy.vertices.size());
        const u32 index_base = static_cast<u32>(proxy.indices.size());

        const Mat4 normal_matrix = source.transform.inverse().transposed();
        // A degenerate source normal/tangent is left untouched rather than
        // normalized into NaN.
        const auto safe_normalize = [](const Vec3& value) {
            const f32 length_squared = value.x * value.x + value.y * value.y + value.z * value.z;
            return length_squared > 1.0e-16f ? normalize(value) : value;
        };
        proxy.vertices.reserve(proxy.vertices.size() + level.vertex_count);
        for (u32 index = 0; index < level.vertex_count; ++index) {
            asset::MeshVertex vertex = mesh.vertices[level.first_vertex + index];
            vertex.position = source.transform.transform_point(vertex.position);
            vertex.normal = safe_normalize(normal_matrix.transform_direction(vertex.normal));
            vertex.tangent = Vec4(safe_normalize(normal_matrix.transform_direction(vertex.tangent.xyz())),
                                  vertex.tangent.w);
            if (!finite(vertex.position) || !finite(vertex.normal)) {
                set_error(error, "HLOD source transform produced a non-finite vertex");
                return false;
            }
            if (!have_bounds) {
                bounds_min = vertex.position;
                bounds_max = vertex.position;
                have_bounds = true;
            } else {
                bounds_min = {std::min(bounds_min.x, vertex.position.x),
                              std::min(bounds_min.y, vertex.position.y),
                              std::min(bounds_min.z, vertex.position.z)};
                bounds_max = {std::max(bounds_max.x, vertex.position.x),
                              std::max(bounds_max.y, vertex.position.y),
                              std::max(bounds_max.z, vertex.position.z)};
            }
            proxy.vertices.push_back(vertex);
        }

        proxy.indices.reserve(proxy.indices.size() + level.index_count);
        for (u32 offset = 0; offset < level.index_count; ++offset) {
            const u32 index = mesh.indices[level.first_index + offset];
            if (index < level.first_vertex || index >= level.first_vertex + level.vertex_count) {
                set_error(error, "HLOD source index leaves the selected level's vertex range");
                return false;
            }
            proxy.indices.push_back(vertex_base + (index - level.first_vertex));
        }

        proxy.submeshes.reserve(proxy.submeshes.size() + level.submesh_count);
        for (u32 offset = 0; offset < level.submesh_count; ++offset) {
            const asset::CookedSubmesh& source_submesh = mesh.submeshes[level.first_submesh + offset];
            if (source_submesh.first_index < level.first_index ||
                source_submesh.index_count > level.index_count -
                                               (source_submesh.first_index - level.first_index)) {
                set_error(error, "HLOD source submesh leaves the selected level's index range");
                return false;
            }
            asset::CookedSubmesh submesh;
            submesh.first_index = index_base + (source_submesh.first_index - level.first_index);
            submesh.index_count = source_submesh.index_count;
            submesh.material_index = source_submesh.material_index + material_base;
            proxy.submeshes.push_back(submesh);
            if (!have_material || source_submesh.material_index > max_material) {
                max_material = source_submesh.material_index;
                have_material = true;
            }
        }
        if (have_material) {
            next_material_base += max_material + 1;
        }
    }

    if (!have_bounds || proxy.indices.empty()) {
        set_error(error, "HLOD proxy sources produced no geometry");
        return false;
    }
    proxy.bounds_min = bounds_min;
    proxy.bounds_max = bounds_max;

    if (options.build_lods) {
        if (!build_lod_chain(proxy, options.lods, error)) {
            return false;
        }
    } else {
        proxy.lods.clear();
        proxy.lods.push_back(make_lod0(proxy));
    }
    return true;
}

} // namespace whale::cooker
