#include "test_framework.h"
#include "whale/asset/CookedProductHeader.h"
#include "whale/asset/Strata.h"
#include "whale/asset/StrataFormat.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace whale;

void write_u32_at(std::vector<u8>& bytes, usize offset, u32 value) {
    if (offset + 4 > bytes.size()) {
        return;
    }
    for (u32 index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

void write_u64_at(std::vector<u8>& bytes, usize offset, u64 value) {
    if (offset + 8 > bytes.size()) {
        return;
    }
    for (u32 index = 0; index < 8; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

void write_f32_at(std::vector<u8>& bytes, usize offset, f32 value) {
    write_u32_at(bytes, offset, std::bit_cast<u32>(value));
}

u32 read_u32_at(const std::vector<u8>& bytes, usize offset) {
    u32 value = 0;
    if (offset + 4 > bytes.size()) {
        return value;
    }
    for (u32 index = 0; index < 4; ++index) {
        value |= static_cast<u32>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

u64 read_u64_at(const std::vector<u8>& bytes, usize offset) {
    u64 value = 0;
    if (offset + 8 > bytes.size()) {
        return value;
    }
    for (u32 index = 0; index < 8; ++index) {
        value |= static_cast<u64>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

void write_u16_at(std::vector<u8>& bytes, usize offset, u16 value) {
    if (offset + 2 > bytes.size()) {
        return;
    }
    bytes[offset + 0] = static_cast<u8>(value & 0xFFu);
    bytes[offset + 1] = static_cast<u8>(value >> 8);
}

usize align_up(usize value, usize alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

void refresh_strata_hash(std::vector<u8>& bytes);

// Rewrites one page's blob hash, its directory mirror and the page-record
// mirror, then the whole-file hash. Used to test semantic skin checks that sit
// behind the three hash validations.
bool refresh_geometry_page_hash(std::vector<u8>& bytes, u32 page_id) {
    constexpr usize kPageOffsetField = 80;
    constexpr usize kPageCountField = 32;
    constexpr usize kGeometryOffsetField = 120;
    constexpr usize kGeometryDirectoryBytes = 80;
    constexpr usize kPageRecordBytes = 128;
    constexpr usize kGeometryHashField = 52;
    constexpr usize kPageGeometryHashField = 112;
    constexpr usize kBlobHashField = 48;
    const u64 geometry_offset = read_u64_at(bytes, kGeometryOffsetField);
    const u32 page_count = read_u32_at(bytes, kPageCountField);
    if (geometry_offset == 0u || page_id >= page_count) {
        return false;
    }
    const usize directory =
        static_cast<usize>(geometry_offset) + static_cast<usize>(page_id) * kGeometryDirectoryBytes;
    const u64 data_offset = read_u64_at(bytes, directory + 40u);
    const u32 data_bytes = read_u32_at(bytes, directory + 48u);
    const usize geometry_data = align_up(
        static_cast<usize>(geometry_offset) + static_cast<usize>(page_count) * kGeometryDirectoryBytes, 16);
    const usize blob = geometry_data + static_cast<usize>(data_offset);
    if (blob + data_bytes > bytes.size() || data_bytes < asset::kStrataGeometryHeaderSize) {
        return false;
    }
    write_u32_at(bytes, blob + kBlobHashField, 0u);
    asset::Hasher hasher;
    hasher.update(std::span<const u8>(bytes.data() + blob, data_bytes));
    const asset::Hash128 hash = hasher.finish();
    const u32 content_hash = static_cast<u32>(hash.lo ^ (hash.hi >> 32));
    write_u32_at(bytes, blob + kBlobHashField, content_hash);
    write_u32_at(bytes, directory + kGeometryHashField, content_hash);
    const usize page_record = static_cast<usize>(read_u64_at(bytes, kPageOffsetField)) +
                              static_cast<usize>(page_id) * kPageRecordBytes;
    write_u32_at(bytes, page_record + kPageGeometryHashField, content_hash);
    refresh_strata_hash(bytes);
    return true;
}

usize strata_page_data_offset(const std::vector<u8>& bytes) {
    constexpr usize kChildOffsetField = 88;
    constexpr usize kChildCountField = 36;
    return align_up(static_cast<usize>(read_u64_at(bytes, kChildOffsetField)) +
                        static_cast<usize>(read_u32_at(bytes, kChildCountField)) * 4,
                    16);
}

// Recomputes the whole-image hash with the hash fields zeroed, so a test can
// change one header field and still exercise the semantic check behind it.
void refresh_strata_hash(std::vector<u8>& bytes) {
    constexpr usize kHashOffset = 96;
    constexpr usize kHashSize = 16;
    if (bytes.size() < kHashOffset + kHashSize) {
        return;
    }
    for (usize index = 0; index < kHashSize; ++index) {
        bytes[kHashOffset + index] = 0;
    }
    const asset::Hash128 hash = asset::hash128(bytes);
    write_u64_at(bytes, kHashOffset, hash.hi);
    write_u64_at(bytes, kHashOffset + 8, hash.lo);
}

// Appends a resolution x resolution quad grid in the XY plane and returns the
// new LOD covering only those arrays.
asset::CookedMeshLod append_grid(asset::CookedMesh& mesh, u32 resolution, f32 error, f32 screen_size) {
    const u32 first_vertex = static_cast<u32>(mesh.vertices.size());
    const u32 first_index = static_cast<u32>(mesh.indices.size());
    const u32 first_submesh = static_cast<u32>(mesh.submeshes.size());
    for (u32 y = 0; y <= resolution; ++y) {
        for (u32 x = 0; x <= resolution; ++x) {
            asset::MeshVertex vertex;
            vertex.position = {static_cast<f32>(x) / static_cast<f32>(resolution),
                               static_cast<f32>(y) / static_cast<f32>(resolution), 0.0f};
            vertex.normal = {0.0f, 0.0f, 1.0f};
            vertex.uv = {static_cast<f32>(x) / static_cast<f32>(resolution),
                         static_cast<f32>(y) / static_cast<f32>(resolution)};
            mesh.vertices.push_back(vertex);
        }
    }
    const u32 stride = resolution + 1;
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            const u32 v0 = first_vertex + y * stride + x;
            const u32 v1 = v0 + 1;
            const u32 v2 = v0 + stride;
            const u32 v3 = v2 + 1;
            mesh.indices.insert(mesh.indices.end(), {v0, v2, v1, v1, v2, v3});
        }
    }
    mesh.submeshes.push_back(
        asset::CookedSubmesh{first_index, static_cast<u32>(mesh.indices.size()) - first_index, 0, 0});

    asset::CookedMeshLod lod;
    lod.first_vertex = first_vertex;
    lod.vertex_count = static_cast<u32>(mesh.vertices.size()) - first_vertex;
    lod.first_index = first_index;
    lod.index_count = static_cast<u32>(mesh.indices.size()) - first_index;
    lod.first_submesh = first_submesh;
    lod.submesh_count = 1;
    lod.screen_size = screen_size;
    lod.geometric_error = error;
    mesh.lods.push_back(lod);
    return lod;
}

asset::CookedMesh make_lod_grid() {
    asset::CookedMesh mesh;
    append_grid(mesh, 16, 0.0f, 1.0f);
    append_grid(mesh, 8, 0.005f, 0.5f);
    append_grid(mesh, 4, 0.02f, 0.25f);
    append_grid(mesh, 2, 0.08f, 0.125f);
    append_grid(mesh, 1, 0.20f, 0.0625f);
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};
    return mesh;
}

asset::CookedMesh make_skinned_grid() {
    asset::CookedMesh mesh = make_lod_grid();
    mesh.skinned = true;
    for (usize index = 0; index < mesh.vertices.size(); ++index) {
        asset::MeshVertex& vertex = mesh.vertices[index];
        vertex.joints = {0.0f, 1.0f, 2.0f, 3.0f};
        // A deterministic blend that quantizes to a non-trivial set of bytes.
        vertex.weights = index == 0u ? Vec4{0.0f, 0.0f, 0.0f, 0.0f} : Vec4{0.4f, 0.3f, 0.2f, 0.1f};
    }
    return mesh;
}

asset::StrataView make_view(f32 error_px) {
    asset::StrataView view;
    const Vec3 eye{0.5f, 0.5f, 3.0f};
    const Vec3 target{0.5f, 0.5f, 0.0f};
    view.view_projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
                           Mat4::look_at_rh(eye, target, Vec3{0.0f, 1.0f, 0.0f});
    view.eye = eye;
    view.forward = normalize(target - eye);
    view.viewport_height = 720.0f;
    view.tan_half_fov_y = std::tan(1.0471976f * 0.5f);
    view.near_plane = 0.1f;
    view.error_px = error_px;
    return view;
}

} // namespace

TEST_CASE(strata_cluster_partition_is_deterministic_and_bounded) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset first;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, first, {}, &error));

    asset::StrataAsset second;
    REQUIRE(asset::build_cluster_hierarchy(mesh, second, {}, &error));
    CHECK(asset::encode_strata(first) == asset::encode_strata(second));

    REQUIRE(!first.clusters.empty());
    CHECK(first.pages.size() ==
          (first.clusters.size() + asset::kStrataMaxClustersPerPage - 1) / asset::kStrataMaxClustersPerPage);
    for (const asset::StrataCluster& cluster : first.clusters) {
        CHECK(cluster.index_count > 0);
        CHECK(cluster.index_count <= asset::kStrataMaxClusterTriangles * 3);
        CHECK(cluster.vertex_count <= asset::kStrataMaxClusterVertices);
        CHECK(cluster.index_count % 3 == 0);
        CHECK(cluster.page < first.pages.size());
    }
    for (const asset::StrataPage& page : first.pages) {
        CHECK(page.cluster_count <= asset::kStrataMaxClustersPerPage);
        CHECK(page.max_error >= 0.0f);
        CHECK(page.page_stride == asset::strata_page_stride(first.clusters_per_page));
        CHECK(page.page_capacity == first.clusters_per_page);
    }
    CHECK(first.page_data.size() == first.pages.size() * asset::strata_page_stride(first.clusters_per_page));
    CHECK(asset::validate_strata_for_mesh(mesh, first, &error));
}

TEST_CASE(strata_animation_bounds_margin_expands_and_defaults_off) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset plain;
    asset::StrataAsset expanded;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, plain, {}, &error));

    asset::StrataBuildOptions options;
    options.animation_bounds_margin = 0.25f;
    REQUIRE(asset::build_cluster_hierarchy(mesh, expanded, options, &error));
    REQUIRE(plain.clusters.size() == expanded.clusters.size());
    CHECK(asset::encode_strata(plain) != asset::encode_strata(expanded));

    bool changed = false;
    for (usize index = 0; index < plain.clusters.size(); ++index) {
        const asset::StrataCluster& a = plain.clusters[index];
        const asset::StrataCluster& b = expanded.clusters[index];
        CHECK(b.bounds_min[0] <= a.bounds_min[0] - 0.24f);
        CHECK(b.bounds_max[0] >= a.bounds_max[0] + 0.24f);
        CHECK(b.radius >= a.radius - 1.0e-4f);
        if (std::abs(b.bounds_min[0] - a.bounds_min[0]) > 1.0e-4f) {
            changed = true;
        }
    }
    CHECK(changed);
}

TEST_CASE(strata_page_payload_round_trips_and_ids_are_deterministic) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset first;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, first, {}, &error));
    asset::StrataAsset second;
    REQUIRE(asset::build_cluster_hierarchy(mesh, second, {}, &error));

    CHECK(first.pages.size() == second.pages.size());
    REQUIRE(first.page_data.size() == second.page_data.size());
    CHECK(std::memcmp(first.pages.data(), second.pages.data(),
                      first.pages.size() * sizeof(asset::StrataPage)) == 0);
    CHECK(first.page_data == second.page_data);
    CHECK(asset::encode_strata(first) == asset::encode_strata(second));

    const u32 stride = asset::strata_page_stride(first.clusters_per_page);
    CHECK(stride >= sizeof(asset::StrataPageHeader));
    CHECK(stride % asset::kStrataPageSlotAlignment == 0);
    CHECK(first.page_data.size() == first.pages.size() * stride);
    CHECK(!first.page_data.empty());

    u32 root_pages = 0;
    for (u32 page_index = 0; page_index < first.pages.size(); ++page_index) {
        const asset::StrataPage& page = first.pages[page_index];
        CHECK(page.page_id == page_index);
        CHECK(page.page_stride == stride);
        CHECK(page.page_offset == static_cast<u64>(page_index) * stride);
        CHECK(page.page_capacity == first.clusters_per_page);
        CHECK(page.material_count >= 1);
        CHECK(page.index_count > 0);
        CHECK(page.bounds_min[0] <= page.bounds_max[0]);
        CHECK(page.bounds_min[1] <= page.bounds_max[1]);
        CHECK(page.bounds_min[2] <= page.bounds_max[2]);
        CHECK(page.content_hash != 0);
        if ((page.flags & asset::kStrataPageFlagRoot) != 0) {
            ++root_pages;
        }

        asset::StrataPageHeader header;
        std::memcpy(&header, first.page_data.data() + page.page_offset, sizeof(header));
        CHECK(header.page_id == page.page_id);
        CHECK(header.first_cluster == page.first_cluster);
        CHECK(header.cluster_count == page.cluster_count);
        for (u32 local = 0; local < page.cluster_count; ++local) {
            asset::StrataCluster cluster;
            std::memcpy(&cluster,
                        first.page_data.data() + page.page_offset + sizeof(header) +
                            static_cast<usize>(local) * sizeof(asset::StrataCluster),
                        sizeof(cluster));
            REQUIRE(page.first_cluster + local < first.clusters.size());
            CHECK(std::memcmp(&cluster, &first.clusters[page.first_cluster + local], sizeof(cluster)) == 0);
            CHECK(cluster.page == page_index);
        }
    }
    CHECK(root_pages > 0);
    for (const asset::StrataCluster& cluster : first.clusters) {
        bool root = cluster.parent == asset::kStrataNoParent;
        const asset::StrataPage& page = first.pages[cluster.page];
        CHECK((page.flags & asset::kStrataPageFlagRoot) != 0 || !root);
    }

    const std::vector<u8> bytes = asset::encode_strata(first);
    asset::StrataAsset parsed;
    REQUIRE(asset::parse_strata(bytes, parsed, &error));
    CHECK(parsed.pages.size() == first.pages.size());
    CHECK(parsed.page_data == first.page_data);
    CHECK(asset::encode_strata(parsed) == bytes);

    // A corrupted page record and a corrupted payload both fail the payload
    // hash or the record cross-check, after the file hash is refreshed.
    constexpr usize kPageOffsetField = 80;
    const usize page_section = static_cast<usize>(read_u64_at(bytes, kPageOffsetField));
    std::vector<u8> corrupt = bytes;
    write_u32_at(corrupt, page_section + 60u, 0x7FFFFFFFu); // page_id
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));

    const usize page_data = strata_page_data_offset(bytes);
    corrupt = bytes;
    corrupt[page_data + sizeof(asset::StrataPageHeader) + 4u] ^= 0x80u;
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
    CHECK(error.find("page") != std::string::npos);
}

TEST_CASE(strata_page_headers_cover_cluster_index_and_material_ranges) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    std::vector<u32> cluster_pages(strata.clusters.size(), asset::kStrataNoParent);
    for (const asset::StrataPage& page : strata.pages) {
        REQUIRE(page.cluster_count > 0);
        u32 first_index = std::numeric_limits<u32>::max();
        u32 last_index = 0;
        u32 material_first = std::numeric_limits<u32>::max();
        u32 material_last = 0;
        u32 level = 0;
        f32 max_error = 0.0f;
        for (u32 local = 0; local < page.cluster_count; ++local) {
            REQUIRE(page.first_cluster + local < strata.clusters.size());
            const asset::StrataCluster& cluster = strata.clusters[page.first_cluster + local];
            CHECK(cluster_pages[page.first_cluster + local] == asset::kStrataNoParent);
            cluster_pages[page.first_cluster + local] = page.page_id;
            first_index = std::min(first_index, cluster.first_index);
            last_index = std::max(last_index, cluster.first_index + cluster.index_count);
            material_first = std::min(material_first, cluster.material_index);
            material_last = std::max(material_last, cluster.material_index);
            level = std::max(level, cluster.level);
            max_error = std::max(max_error, cluster.error);
        }
        CHECK(page.first_index == first_index);
        CHECK(page.index_count == last_index - first_index);
        CHECK(page.material_first == material_first);
        CHECK(page.material_count == material_last - material_first + 1u);
        CHECK(page.level == level);
        CHECK_NEAR(page.max_error, max_error, 1.0e-6f);
    }
    for (const u32 page_id : cluster_pages) {
        CHECK(page_id != asset::kStrataNoParent);
        CHECK(page_id < strata.pages.size());
    }
}

TEST_CASE(strata_geometry_pages_round_trip_and_are_aligned) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset built;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, built, {}, &error));
    REQUIRE(built.has_geometry());
    CHECK(built.geometry_pages.size() == built.pages.size());
    CHECK(built.geometry_cluster_offsets.size() == built.clusters.size());
    CHECK(!built.geometry_data.empty());

    u64 expected_offset = 0;
    for (u32 page_id = 0; page_id < built.geometry_pages.size(); ++page_id) {
        const asset::StrataGeometryPage& page = built.geometry_pages[page_id];
        const asset::StrataPage& resident = built.pages[page_id];
        CHECK(page.page_id == page_id);
        CHECK(page.first_cluster == resident.first_cluster);
        CHECK(page.cluster_count == resident.cluster_count);
        CHECK(page.data_offset == expected_offset);
        CHECK(page.data_offset % 16u == 0u);
        CHECK(page.data_bytes % 16u == 0u);
        CHECK(page.data_offset + page.data_bytes <= built.geometry_data.size());
        CHECK(resident.geometry_offset == page.data_offset);
        CHECK(resident.geometry_bytes == page.data_bytes);
        CHECK(resident.geometry_alignment == 16u);
        CHECK(page.content_hash != 0u);
        CHECK(page.vertex_stride == asset::kStrataGeometryVertexStride16);
        CHECK(page.index_width == 2u);

        asset::StrataGeometryPageHeader header;
        std::memcpy(&header, built.geometry_data.data() + page.data_offset, sizeof(header));
        CHECK(header.page_id == page_id);
        CHECK(header.vertex_count == page.vertex_count);
        CHECK(header.index_count == page.index_count);
        CHECK(header.vertex_offset ==
              ((asset::kStrataGeometryHeaderSize + page.cluster_count * 4u + 15u) & ~15u));
        CHECK(header.index_offset % 4u == 0u);
        CHECK(header.vertex_offset + page.vertex_count * page.vertex_stride <= page.data_bytes);
        CHECK(header.index_offset + page.index_count * page.index_width <= page.data_bytes);
        CHECK(header.content_hash == page.content_hash);
        CHECK(asset::strata_geometry_blob_bytes(page.cluster_count, page.vertex_count, page.index_count,
                                                page.vertex_stride, page.index_width) == page.data_bytes);
        expected_offset += page.data_bytes;
    }
    CHECK(expected_offset == built.geometry_data.size());

    // The exact file tail is the end of the geometry data section.
    const std::vector<u8> bytes = asset::encode_strata(built);
    asset::StrataAsset parsed;
    REQUIRE(asset::parse_strata(bytes, parsed, &error));
    CHECK(parsed.version_minor == asset::kStrataMinor);
    CHECK(parsed.geometry_pages.size() == built.geometry_pages.size());
    CHECK(parsed.geometry_data == built.geometry_data);
    CHECK(parsed.geometry_cluster_offsets == built.geometry_cluster_offsets);
    CHECK(asset::encode_strata(parsed) == bytes);
    CHECK((parsed.flags & asset::kStrataFlagGeometryPages) != 0u);

    // A corrupted geometry byte (with a refreshed whole-file hash) fails the
    // per-page geometry hash.
    std::vector<u8> corrupt = bytes;
    const usize geometry_tail = corrupt.size() - built.geometry_data.size();
    corrupt[geometry_tail + 12u] ^= 0x10u;
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
    CHECK(error.find("geometry") != std::string::npos);

    // Truncating the geometry tail is rejected.
    corrupt = bytes;
    corrupt.resize(bytes.size() - 1u);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
}

TEST_CASE(strata_geometry_decode_matches_source_within_quantization_bounds) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    u32 decoded_page_vertices = 0;
    u32 checked_indices = 0;
    for (u32 page_id = 0; page_id < strata.geometry_pages.size(); ++page_id) {
        const asset::StrataGeometryPage& page = strata.geometry_pages[page_id];
        std::vector<asset::StrataDecodedVertex> decoded;
        REQUIRE(asset::decode_strata_geometry_page(strata, page_id, decoded, &error));
        REQUIRE(decoded.size() == page.vertex_count);
        decoded_page_vertices += static_cast<u32>(decoded.size());

        asset::StrataGeometryPageHeader header;
        std::memcpy(&header, strata.geometry_data.data() + page.data_offset, sizeof(header));
        const u8* blob = strata.geometry_data.data() + page.data_offset;
        const f32 step[3] = {(header.bounds_max[0] - header.bounds_min[0]) / 65535.0f,
                             (header.bounds_max[1] - header.bounds_min[1]) / 65535.0f,
                             (header.bounds_max[2] - header.bounds_min[2]) / 65535.0f};
        const f32 uv_step[2] = {(header.uv_max[0] - header.uv_min[0]) / 65535.0f,
                                (header.uv_max[1] - header.uv_min[1]) / 65535.0f};
        for (u32 cluster_local = 0; cluster_local < page.cluster_count; ++cluster_local) {
            const asset::StrataCluster& cluster = strata.clusters[page.first_cluster + cluster_local];
            const u32 base = strata.geometry_cluster_offsets[page.first_cluster + cluster_local];
            for (u32 offset = 0; offset < cluster.index_count; ++offset) {
                u32 local_index = 0;
                if (page.index_width == 2u) {
                    u16 narrow = 0;
                    std::memcpy(&narrow, blob + header.index_offset + static_cast<usize>(base + offset) * 2u,
                                sizeof(narrow));
                    local_index = narrow;
                } else {
                    std::memcpy(&local_index,
                                blob + header.index_offset + static_cast<usize>(base + offset) * 4u,
                                sizeof(local_index));
                }
                REQUIRE(local_index < decoded.size());
                const asset::StrataDecodedVertex& vertex = decoded[local_index];
                const asset::MeshVertex& source = mesh.vertices[mesh.indices[cluster.first_index + offset]];
                if (page.quantization == asset::kStrataGeometryPositionUnorm16) {
                    CHECK(std::abs(vertex.position.x - source.position.x) <= step[0] * 0.5f + 1.0e-6f);
                    CHECK(std::abs(vertex.position.y - source.position.y) <= step[1] * 0.5f + 1.0e-6f);
                    CHECK(std::abs(vertex.position.z - source.position.z) <= step[2] * 0.5f + 1.0e-6f);
                } else {
                    CHECK_NEAR(vertex.position.x, source.position.x, 1.0e-6f);
                    CHECK_NEAR(vertex.position.y, source.position.y, 1.0e-6f);
                    CHECK_NEAR(vertex.position.z, source.position.z, 1.0e-6f);
                }
                CHECK(dot(vertex.normal, source.normal) >= 0.9994f); // < ~2 degrees
                CHECK(std::abs(vertex.uv.x - source.uv.x) <= uv_step[0] * 0.5f + 1.0e-6f);
                CHECK(std::abs(vertex.uv.y - source.uv.y) <= uv_step[1] * 0.5f + 1.0e-6f);
                CHECK_NEAR(vertex.tangent_sign, source.tangent.w >= 0.0f ? 1.0f : -1.0f, 1.0e-6f);
                ++checked_indices;
            }
        }
    }
    CHECK(decoded_page_vertices > 0u);
    CHECK(checked_indices > 0u);
}

TEST_CASE(strata_geometry_index_width_selection_is_per_page) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataBuildOptions options;
    options.force_geometry_index32 = true;
    asset::StrataAsset wide;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, wide, options, &error));
    REQUIRE(wide.has_geometry());
    for (const asset::StrataGeometryPage& page : wide.geometry_pages) {
        CHECK(page.index_width == 4u);
        CHECK((page.flags & asset::kStrataGeometryFlagIndex32) != 0u);
    }

    asset::StrataBuildOptions narrow_options;
    asset::StrataAsset narrow;
    REQUIRE(asset::build_cluster_hierarchy(mesh, narrow, narrow_options, &error));
    for (const asset::StrataGeometryPage& page : narrow.geometry_pages) {
        CHECK(page.index_width == 2u);
        CHECK((page.flags & asset::kStrataGeometryFlagIndex32) == 0u);
        CHECK(page.vertex_count <= asset::kStrataGeometryMaxIndex16Vertices);
    }

    // The wide page still decodes and round-trips through the file.
    const std::vector<u8> bytes = asset::encode_strata(wide);
    asset::StrataAsset parsed;
    REQUIRE(asset::parse_strata(bytes, parsed, &error));
    CHECK(parsed.geometry_pages.size() == wide.geometry_pages.size());
    CHECK(parsed.geometry_data == wide.geometry_data);

    // Force the wide position encoding too: the stride and quantization follow.
    asset::StrataBuildOptions position_options;
    position_options.force_geometry_position32 = true;
    asset::StrataAsset position32;
    REQUIRE(asset::build_cluster_hierarchy(mesh, position32, position_options, &error));
    for (const asset::StrataGeometryPage& page : position32.geometry_pages) {
        CHECK(page.vertex_stride == asset::kStrataGeometryVertexStride32);
        CHECK(page.quantization == asset::kStrataGeometryPositionFloat32);
        CHECK((page.flags & asset::kStrataGeometryFlagPosition32) != 0u);
    }
}

TEST_CASE(strata_dag_links_are_monotonic_and_cover_the_mesh) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    u32 roots = 0;
    std::vector<u32> child_counts(strata.clusters.size(), 0);
    for (u32 index = 0; index < strata.clusters.size(); ++index) {
        const asset::StrataCluster& cluster = strata.clusters[index];
        if (cluster.parent == asset::kStrataNoParent) {
            ++roots;
            CHECK(cluster.level + 1 == mesh.lods.size());
        } else {
            REQUIRE(cluster.parent < strata.clusters.size());
            const asset::StrataCluster& parent = strata.clusters[cluster.parent];
            CHECK(parent.level == cluster.level + 1);
            CHECK(parent.material_index == cluster.material_index);
            CHECK(parent.error >= cluster.error);
            for (u32 axis = 0; axis < 3; ++axis) {
                CHECK(parent.bounds_min[axis] <= cluster.bounds_min[axis] + 1.0e-5f);
                CHECK(parent.bounds_max[axis] + 1.0e-5f >= cluster.bounds_max[axis]);
            }
        }
        for (u32 child = 0; child < cluster.child_count; ++child) {
            REQUIRE(cluster.child_offset + child < strata.cluster_children.size());
            const u32 child_index = strata.cluster_children[cluster.child_offset + child];
            REQUIRE(child_index < strata.clusters.size());
            CHECK(strata.clusters[child_index].parent == index);
            CHECK(strata.clusters[child_index].level + 1 == cluster.level);
            ++child_counts[child_index];
        }
    }
    CHECK(roots == strata.root_count);
    CHECK(roots > 0);
    for (const u32 count : child_counts) {
        CHECK(count <= 1);
    }
}

TEST_CASE(strata_product_round_trips_and_rejects_corruption) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset built;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, built, {}, &error));

    const std::vector<u8> bytes = asset::encode_strata(built);
    REQUIRE(!bytes.empty());
    asset::StrataAsset parsed;
    REQUIRE(asset::parse_strata(bytes, parsed, &error));
    CHECK(parsed.clusters.size() == built.clusters.size());
    CHECK(parsed.pages.size() == built.pages.size());
    CHECK(parsed.cluster_children == built.cluster_children);
    CHECK(parsed.root_count == built.root_count);
    CHECK(asset::encode_strata(parsed) == bytes);
    CHECK(asset::validate_strata_for_mesh(mesh, parsed, &error));

    std::vector<u8> corrupt = bytes;
    corrupt[corrupt.size() / 2] ^= 0x40;
    CHECK(!asset::parse_strata(corrupt, parsed, &error));

    corrupt = bytes;
    corrupt.resize(bytes.size() - 1);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
}

TEST_CASE(strata_cut_error_is_monotonic) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    const f32 thresholds[] = {0.05f, 0.5f, 2.0f, 8.0f, 32.0f, 1000.0f};
    std::vector<asset::StrataCut> cuts;
    for (const f32 threshold : thresholds) {
        asset::StrataCut cut;
        REQUIRE(asset::cut_clusters(strata, make_view(threshold), cut, &error));
        cuts.push_back(cut);
    }

    for (usize index = 1; index < cuts.size(); ++index) {
        CHECK(cuts[index].max_error_px >= cuts[index - 1].max_error_px - 1.0e-4f);
        CHECK(cuts[index].triangle_count <= cuts[index - 1].triangle_count);
    }
    CHECK(cuts.front().triangle_count >= cuts.back().triangle_count);
    CHECK(cuts.back().triangle_count > 0);
    CHECK(!cuts.front().clusters.empty());
}

TEST_CASE(strata_cut_skips_clusters_outside_the_frustum) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    asset::StrataView behind = make_view(1000.0f);
    behind.eye = {0.5f, 0.5f, -3.0f};
    behind.forward = {0.0f, 0.0f, -1.0f};
    behind.view_projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
                             Mat4::look_at_rh(behind.eye, Vec3{0.5f, 0.5f, -6.0f}, Vec3{0.0f, 1.0f, 0.0f});
    asset::StrataCut cut;
    REQUIRE(asset::cut_clusters(strata, behind, cut, &error));
    CHECK(cut.clusters.empty());
    CHECK(cut.triangle_count == 0u);
}

TEST_CASE(strata_cut_keeps_clusters_the_eye_is_inside) {

    // near plane, because "the sphere is always culled even though the camera may still be inside the
    // volume". The cluster cull has the same defect: the eye walks into the mesh, so the nearest
    // clusters' centres sit at a depth behind the near plane and their radius does not reach back to
    // it, and the frustum test alone drops every one of them - the mesh disappears as the camera
    // enters it. cut_clusters() now keeps a cluster whose world sphere contains the eye.
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    asset::StrataView inside = make_view(0.05f); // fine enough to descend to the leaf clusters
    // The grid lies in the z = 0 plane, and the eye sits 0.02 in front of it - inside the leaf
    // clusters' bounding spheres. The near plane is set past them (2.0 against radii of ~0.5), which
    // is the case the reference engine's fix addresses: the depth rejection culls a sphere that
    // crosses the near plane even though the camera may still be inside the volume.
    inside.eye = {0.5f, 0.5f, 0.02f};
    inside.forward = {0.0f, 0.0f, -1.0f};
    inside.near_plane = 2.0f;
    inside.view_projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 2.0f, 100.0f) *
                             Mat4::look_at_rh(inside.eye, Vec3{0.5f, 0.5f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    asset::StrataCut cut;
    REQUIRE(asset::cut_clusters(strata, inside, cut, &error));
    CHECK(!cut.clusters.empty());

    // Every *leaf* whose sphere contains the eye is kept. The eye is on the grid plane, so those
    // leaves' centres sit at a depth behind the near plane and their radius does not reach back to it:
    // without the eye-inside keep they are dropped one by one, while the coarse ancestors (whose
    // radius is large enough to span the near plane) still pass, which is why the coarse-only
    // assertion would not catch the defect.
    const auto contains_eye = [&inside](const asset::StrataCluster& cluster) {
        const Vec3 center{cluster.center[0], cluster.center[1], cluster.center[2]};
        return distance(center, inside.eye) <= std::max(cluster.radius, 1.0e-4f);
    };
    u32 expected_leaves = 0u;
    for (const asset::StrataCluster& cluster : strata.clusters) {
        if (cluster.child_count == 0u && contains_eye(cluster)) {
            ++expected_leaves;
        }
    }
    CHECK(expected_leaves > 0u);
    u32 kept_leaves = 0u;
    for (const u32 index : cut.clusters) {
        if (strata.clusters[index].child_count == 0u && contains_eye(strata.clusters[index])) {
            ++kept_leaves;
        }
    }
    CHECK(kept_leaves == expected_leaves);
}

TEST_CASE(strata_product_rejects_bad_bounds_and_totals) {
    const asset::CookedMesh mesh = make_lod_grid();
    asset::StrataAsset built;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, built, {}, &error));
    const std::vector<u8> bytes = asset::encode_strata(built);

    constexpr usize kRootCount = 40;
    constexpr usize kBoundsMin = 44;
    constexpr usize kBoundsMax = 56;
    constexpr usize kTriangleCount = 68;
    constexpr usize kClusterCount = 28;
    constexpr usize kClusterOffset = 72;

    asset::StrataAsset parsed;
    std::vector<u8> corrupt = bytes;
    write_f32_at(corrupt, kBoundsMin, std::numeric_limits<f32>::quiet_NaN());
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
    CHECK(error.find("bounds") != std::string::npos);

    corrupt = bytes;
    write_f32_at(corrupt, kBoundsMin, 100.0f);
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));

    corrupt = bytes;
    write_f32_at(corrupt, kBoundsMax, std::numeric_limits<f32>::infinity());
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));

    // The header triangle total must equal the sum of the root clusters.
    corrupt = bytes;
    write_u32_at(corrupt, kTriangleCount, built.triangle_count + 1);
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
    CHECK(error.find("triangle total") != std::string::npos);

    corrupt = bytes;
    write_u32_at(corrupt, kRootCount, 0);
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
    CHECK(error.find("root count") != std::string::npos);

    // Declared counts and offsets are checked against the real file size; a
    // huge count must fail before any allocation.
    corrupt = bytes;
    write_u32_at(corrupt, kClusterCount, 0xFFFFFFFFu);
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));

    corrupt = bytes;
    write_u64_at(corrupt, kClusterOffset, 0xFFFFFFF0ull);
    refresh_strata_hash(corrupt);
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
}

// A static mesh keeps the pre-skin byte layout even when its vertex records
// happen to carry non-default joint/weight values: the builder takes the
// CookedMesh::skinned hint, not the attributes.
TEST_CASE(strata_static_geometry_bytes_ignore_skin_attributes) {
    asset::CookedMesh plain = make_lod_grid();
    asset::CookedMesh dirty = make_lod_grid();
    dirty.skinned = false;
    for (asset::MeshVertex& vertex : dirty.vertices) {
        vertex.joints = {3.0f, 2.0f, 1.0f, 0.0f};
        vertex.weights = {0.25f, 0.25f, 0.25f, 0.25f};
    }

    asset::StrataAsset plain_product;
    asset::StrataAsset dirty_product;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(plain, plain_product, {}, &error));
    REQUIRE(asset::build_cluster_hierarchy(dirty, dirty_product, {}, &error));
    CHECK(!plain_product.has_skin());
    CHECK(!dirty_product.has_skin());
    CHECK(plain_product.geometry_data == dirty_product.geometry_data);
    CHECK(asset::encode_strata(plain_product) == asset::encode_strata(dirty_product));

    for (const asset::StrataGeometryPage& page : dirty_product.geometry_pages) {
        CHECK((page.flags & asset::kStrataGeometryFlagSkinned) == 0u);
        asset::StrataGeometryPageHeader header;
        std::memcpy(&header, dirty_product.geometry_data.data() + page.data_offset, sizeof(header));
        CHECK(header.skin_offset == 0u);
        CHECK(header.index_offset ==
              ((header.vertex_offset + page.vertex_count * page.vertex_stride + 3u) & ~3u));
        CHECK(asset::strata_geometry_blob_bytes(page.cluster_count, page.vertex_count, page.index_count,
                                                page.vertex_stride, page.index_width,
                                                false) == page.data_bytes);
    }
}

TEST_CASE(strata_skinned_geometry_quantizes_and_round_trips_the_joint_stream) {
    const asset::CookedMesh mesh = make_skinned_grid();
    asset::StrataAsset product;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, product, {}, &error));
    REQUIRE(product.has_geometry());
    REQUIRE(product.has_skin());

    u32 zero_weight_records = 0;
    u32 decoded_records = 0;
    for (const asset::StrataGeometryPage& page : product.geometry_pages) {
        CHECK((page.flags & asset::kStrataGeometryFlagSkinned) != 0u);
        CHECK(page.vertex_stride == asset::kStrataGeometryVertexStride16);
        CHECK(page.data_bytes == asset::strata_geometry_blob_bytes(page.cluster_count, page.vertex_count,
                                                                   page.index_count, page.vertex_stride,
                                                                   page.index_width, true));
        asset::StrataGeometryPageHeader header;
        std::memcpy(&header, product.geometry_data.data() + page.data_offset, sizeof(header));
        CHECK(header.skin_offset != 0u);
        CHECK(header.skin_offset % 4u == 0u);
        CHECK(header.skin_offset >= header.vertex_offset + page.vertex_count * page.vertex_stride);
        CHECK(header.skin_offset + page.vertex_count * asset::kStrataGeometrySkinStride <=
              header.index_offset);
        const u8* blob = product.geometry_data.data() + page.data_offset;
        for (u32 vertex = 0; vertex < page.vertex_count; ++vertex) {
            asset::StrataDecodedSkin decoded;
            REQUIRE(asset::decode_strata_skin(
                header, blob + header.skin_offset + vertex * asset::kStrataGeometrySkinStride, decoded));
            ++decoded_records;
            const f32 sum = decoded.weight_sum();
            if (sum <= 1.0e-6f) {
                ++zero_weight_records;
                for (const f32 weight : decoded.weights) {
                    CHECK_NEAR(weight, 0.0f, 1.0e-7f);
                }
                continue;
            }
            CHECK_NEAR(sum, 1.0f, 1.0e-6f);
            for (u32 influence = 0; influence < asset::kStrataGeometrySkinInfluences; ++influence) {
                CHECK(decoded.joints[influence] < asset::kStrataMaxSkinJoints);
                CHECK(decoded.weights[influence] >= 0.0f);
                CHECK(decoded.weights[influence] <= 1.0f);
            }
            // The source blend is 0.4/0.3/0.2/0.1; largest-remainder UNORM8
            // stays within one byte step of each weight.
            CHECK(std::abs(decoded.weights[0] - 0.4f) <= 1.0f / 255.0f + 1.0e-6f);
            CHECK(std::abs(decoded.weights[1] - 0.3f) <= 1.0f / 255.0f + 1.0e-6f);
            CHECK(std::abs(decoded.weights[2] - 0.2f) <= 1.0f / 255.0f + 1.0e-6f);
            CHECK(std::abs(decoded.weights[3] - 0.1f) <= 1.0f / 255.0f + 1.0e-6f);
        }
    }
    CHECK(decoded_records > 0u);
    CHECK(zero_weight_records == 1u);

    // The section is inside the per-page content hash, so a byte flip in the
    // skin records is rejected before the decoder sees it.
    const std::vector<u8> bytes = asset::encode_strata(product);
    std::vector<u8> corrupt = bytes;
    const asset::StrataGeometryPage& first = product.geometry_pages.front();
    const usize geometry_tail = corrupt.size() - product.geometry_data.size();
    const u32 skin_offset = read_u32_at(corrupt, geometry_tail + first.data_offset + 92u);
    REQUIRE(skin_offset != 0u);
    corrupt[geometry_tail + first.data_offset + skin_offset + 0u] ^= 0x01u;
    // Refresh only the whole-file hash: the per-page blob hash must still catch
    // the skin byte before the joint decoder sees it.
    refresh_strata_hash(corrupt);
    asset::StrataAsset parsed;
    CHECK(!asset::parse_strata(corrupt, parsed, &error));
    CHECK(error.find("geometry blob hash") != std::string::npos);
}

TEST_CASE(strata_skinned_geometry_rejects_joint_indices_outside_the_palette) {
    asset::CookedMesh bad = make_skinned_grid();
    bad.vertices[0].weights = {1.0f, 0.0f, 0.0f, 0.0f};
    bad.vertices[0].joints = {200.0f, 0.0f, 0.0f, 0.0f};
    asset::StrataAsset product;
    std::string error;
    CHECK(!asset::build_cluster_hierarchy(bad, product, {}, &error));
    CHECK(error.find("joint") != std::string::npos);

    // A corrupt parsed record is rejected even when all three hashes agree.
    const asset::CookedMesh mesh = make_skinned_grid();
    REQUIRE(asset::build_cluster_hierarchy(mesh, product, {}, &error));
    CHECK((product.flags & asset::kStrataFlagSkinPages) != 0u);
    std::vector<u8> bytes = asset::encode_strata(product);
    {
        asset::StrataAsset parsed;
        REQUIRE(asset::parse_strata(bytes, parsed, &error));
        CHECK((parsed.flags & asset::kStrataFlagSkinPages) != 0u);
        CHECK(parsed.has_skin());
    }
    const asset::StrataGeometryPage& first = product.geometry_pages.front();
    const usize geometry_tail = bytes.size() - product.geometry_data.size();
    const usize blob = geometry_tail + first.data_offset;
    asset::StrataGeometryPageHeader header;
    std::memcpy(&header, bytes.data() + blob, sizeof(header));
    usize bad_record = 0;
    while (bad_record < first.vertex_count &&
           bytes[blob + header.skin_offset + bad_record * asset::kStrataGeometrySkinStride + 8u] == 0u) {
        ++bad_record;
    }
    REQUIRE(bad_record < first.vertex_count);
    write_u16_at(bytes, blob + header.skin_offset + bad_record * asset::kStrataGeometrySkinStride, 200u);
    REQUIRE(refresh_geometry_page_hash(bytes, 0u));
    asset::StrataAsset parsed;
    CHECK(!asset::parse_strata(bytes, parsed, &error));
    CHECK(error.find("joint") != std::string::npos);

    // A skin flag with a zero section offset is a layout mismatch.
    bytes = asset::encode_strata(product);
    std::memcpy(&header, bytes.data() + blob, sizeof(header));
    write_u32_at(bytes, blob + 92u, 0u);
    // Zeroing the offset changes the blob bytes, so rebuild all mirror hashes.
    REQUIRE(refresh_geometry_page_hash(bytes, 0u));
    CHECK(!asset::parse_strata(bytes, parsed, &error));
    CHECK(error.find("skin") != std::string::npos);

    // The header skin flag and the page flags must agree.
    bytes = asset::encode_strata(product);
    const u32 flags = read_u32_at(bytes, 12u);
    write_u32_at(bytes, 12u, flags & ~asset::kStrataFlagSkinPages);
    refresh_strata_hash(bytes);
    CHECK(!asset::parse_strata(bytes, parsed, &error));
    CHECK(error.find("skin header flag") != std::string::npos);
}

// The shared cooked-product header prologue. Every parser in this module used to spell out its own
// copy of the same six checks; these gates pin the shared one, because a mistake here is shared by
// every parser that calls it: the message each caller would have written is unchanged, and the
// checks stay in the original order (too small, over budget, magic, major, minor newer, header size).

TEST_CASE(cooked_header_shared_prologue_accepts_a_matching_header) {
    // A span the size of the header, with every field equal to the rule's, passes and leaves the
    // error string untouched (a caller only reports it on failure).
    const asset::CookedHeaderRule rule{"demo", 0x44454D4Fu, {}, 3u, 7u, 64u, 4096u};
    const std::vector<u8> bytes(64u, 0u);
    std::vector<u8> mutable_bytes = bytes;
    asset::CookedHeaderValues values;
    values.magic = 0x44454D4Fu;
    values.major = 3u;
    values.minor = 7u;
    values.header_size = 64u;
    values.file_size = 64u;
    std::string error = "untouched";
    CHECK(asset::validate_cooked_header(mutable_bytes, rule, values, error));
    CHECK(error == "untouched");

    // An older minor is accepted here (three parsers accept it; only Strata rejects it, at its own
    // call site), and a zero budget means "no cap", so a 4096-byte product passes.
    values.minor = 2u;
    CHECK(asset::validate_cooked_header(mutable_bytes, rule, values, error));
    asset::CookedHeaderRule uncapped = rule;
    uncapped.max_bytes = 0u;
    CHECK(asset::validate_cooked_header(mutable_bytes, uncapped, values, error));
}

TEST_CASE(cooked_header_shared_prologue_reports_each_failure_in_order) {
    asset::CookedHeaderRule rule{"demo", 0x44454D4Fu, {}, 3u, 7u, 64u, 4096u};
    asset::CookedHeaderValues good;
    good.magic = 0x44454D4Fu;
    good.major = 3u;
    good.minor = 7u;
    good.header_size = 64u;
    good.file_size = 64u;
    std::string error;

    // Too small is reported before anything else is even read.
    std::vector<u8> short_bytes(32u, 0u);
    CHECK(!asset::validate_cooked_header(short_bytes, rule, good, error));
    CHECK(error == "demo is smaller than its header");

    // Over budget comes next, and only when the rule sets one.
    std::vector<u8> over(5000u, 0u);
    CHECK(!asset::validate_cooked_header(over, rule, good, error));
    CHECK(error == "demo exceeds the size budget");
    rule.max_bytes = 0u; // the rest of this case exercises the field checks, so drop the cap
    std::vector<u8> big(5000u, 0u);
    CHECK(asset::validate_cooked_header(big, rule, good, error));

    // Each remaining failure names the field and the value the caller wrote.
    asset::CookedHeaderValues values = good;
    values.magic = 0x12345678u;
    CHECK(!asset::validate_cooked_header(big, rule, values, error));
    CHECK(error == "demo magic mismatch");

    values = good;
    values.major = 9u;
    CHECK(!asset::validate_cooked_header(big, rule, values, error));
    CHECK(error == "unsupported demo major version 9");

    values = good;
    values.minor = 12u;
    CHECK(!asset::validate_cooked_header(big, rule, values, error));
    CHECK(error == "unsupported demo minor version 12");

    values = good;
    values.header_size = 32u;
    CHECK(!asset::validate_cooked_header(big, rule, values, error));
    CHECK(error == "demo header size mismatch");

    // A byte-array magic is compared as bytes, not as a word: the same value written as a u64 magic
    // must not pass, and the eight literal bytes must.
    const std::vector<u8> bloom{0x42, 0x4Cu, 0x4Fu, 0x4Fu, 0x4Du, 0x00u, 0x00u, 0x00u};
    asset::CookedHeaderRule bytes_rule = rule;
    bytes_rule.magic_bytes = std::span<const u8>(bloom);
    std::vector<u8> with_bytes = big;
    std::copy(bloom.begin(), bloom.end(), with_bytes.begin());
    values = good;
    values.magic = 0;
    CHECK(asset::validate_cooked_header(with_bytes, bytes_rule, values, error));
    std::vector<u8> wrong_bytes = with_bytes;
    wrong_bytes[1] = 0x58u;
    CHECK(!asset::validate_cooked_header(wrong_bytes, bytes_rule, values, error));
    CHECK(error == "demo magic mismatch");
}
