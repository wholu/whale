#pragma once

// .kstrata product: a deterministic cluster DAG, page directory and streamed
// geometry pages for one cooked mesh. A cluster still names a draw range
// (first_index/count) inside the source .kmesh LOD index buffer, and that flat
// path remains the fallback. v2 additionally stores a quantized vertex/index
// blob per page so a resident page can be decoded without the source mesh.
//
// The geometry blob is self-describing: page header, per-cluster page-local
// index bases, quantized vertices and page-local indices. See
// docs/strata-geometry-pages.md for the format and decode contract.

#include "whale/asset/CookedFormat.h"
#include "whale/core/FormatMagic.h"
#include "whale/asset/Hash.h"
#include "whale/math/Vec.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

inline constexpr u32 kStrataMagic = format::magic_u32(format::kStrata);
inline constexpr u16 kStrataMajor = 1;
// v2 adds the quantized geometry page directory and blob section. v1 products
// are rejected with a recook message: StrataPage grew from 88 to 128 bytes and
// the header's last u64 became the geometry-section offset.
//
// The optional per-vertex skin stream is an additive v2 extension: it is flagged
// per page, lives inside the existing geometry blob, and the blob header's last
// word (formerly `reserved`) is now the skin-section offset (zero when absent).
// A static product is byte-identical to before the extension and an older v2
// product without the flag still parses; the runtime then keeps the flat
// skinned draw. A product with a skin stream also sets the header flag
// kStrataFlagSkinPages, so a pre-extension runtime (which rejects unknown
// header flags) refuses it rather than drawing the bind pose. A minor bump
// would change every static product's bytes, so the compatibility rule is the
// header/page flag pair, not the file version.
inline constexpr u16 kStrataMinor = 2;
inline constexpr u32 kStrataHeaderSize = 128;

inline constexpr u32 kStrataMaxClusterTriangles = 128;
inline constexpr u32 kStrataMaxClusterVertices = 64;
inline constexpr u32 kStrataMaxClustersPerPage = 64;
// Payload alignment for one page slot. A slot is a 16-byte self-describing
// header followed by up to clusters_per_page cluster records, zero padded.
inline constexpr u32 kStrataPageSlotAlignment = 256;

// Page flags. Root pages contain at least one DAG root cluster and stay
// permanently resident; the cut can always fall back to a root page.
inline constexpr u32 kStrataPageFlagRoot = 1u << 0;
// Asset flags. Bit 0 says the v2 geometry section is present. Bit 1 says the
// product's geometry pages carry the skin stream (a skinned source writes it
// for every page; a mixed product is rejected). Bit 1 is deliberately a header
// flag (not only a page flag) so a runtime that predates the extension rejects
// the product instead of drawing a skinned item in its bind pose; a product
// without skin leaves the bit clear and stays byte-identical.
inline constexpr u32 kStrataFlagGeometryPages = 1u << 0;
inline constexpr u32 kStrataFlagSkinPages = 1u << 1;

// One cluster draw range. A cluster at level L owns the contiguous child slice
// [child_offset, child_offset + child_count) in StrataAsset::cluster_children,
// whose entries are clusters at level L-1. parent is kStrataNoParent for a
// root. `error` is world-space (LOD geometric error scaled by mesh extent).
struct StrataCluster {
    u32 first_index = 0;
    u32 index_count = 0;
    u32 level = 0;
    u32 page = 0;
    std::array<f32, 3> center{};
    f32 radius = 0.0f;
    f32 error = 0.0f;
    std::array<i8, 3> cone_axis{};
    i8 cone_cutoff = 0;
    u32 child_offset = 0;
    u32 child_count = 0;
    u32 parent = 0xFFFFFFFFu;
    std::array<f32, 3> bounds_min{};
    std::array<f32, 3> bounds_max{};
    u32 vertex_count = 0;
    u32 material_index = 0;
    u32 reserved = 0;
};

inline constexpr u32 kStrataNoParent = 0xFFFFFFFFu;

static_assert(sizeof(StrataCluster) == 88, "StrataCluster must stay 88 bytes");

// Streaming unit: a contiguous run of cluster records plus its quantized
// geometry blob. The directory record below is the page header: bounds, source
// index range, material range, LOD, error and the geometry byte range.
struct StrataPage {
    u32 first_cluster = 0;
    u32 cluster_count = 0;
    u32 level = 0; // highest level in the page
    u32 flags = 0; // kStrataPageFlagRoot and future flags
    u32 first_index = 0;
    u32 index_count = 0;
    u32 material_first = 0;
    u32 material_count = 0;
    std::array<f32, 3> bounds_min{};
    std::array<f32, 3> bounds_max{};
    f32 max_error = 0.0f;
    u32 page_id = 0;       // deterministic virtual page id (page index)
    u64 page_offset = 0;   // byte offset into the page payload section
    u32 page_stride = 0;   // fixed slot size in bytes
    u32 page_capacity = 0; // clusters_per_page used to pack the slot
    u32 content_hash = 0;  // deterministic hash of the header and records
    u32 reserved = 0;
    // v2 geometry. `geometry_offset` is relative to the geometry data base
    // (the end of the geometry directory), not the file start.
    u64 geometry_offset = 0;
    u32 geometry_bytes = 0;
    u32 geometry_vertex_count = 0;
    u32 geometry_index_count = 0;
    u32 geometry_flags = 0; // kStrataGeometryFlag* bits
    u32 geometry_hash = 0;
    u32 geometry_alignment = 0;
    u32 reserved2 = 0;
};

static_assert(sizeof(StrataPage) == 128, "StrataPage must stay 128 bytes");

// Quantized geometry page header at the start of every blob.
inline constexpr u32 kStrataGeometryHeaderSize = 96;
inline constexpr u32 kStrataGeometrySlotAlignment = 256;
inline constexpr u32 kStrataGeometryVertexStride16 = 16;
inline constexpr u32 kStrataGeometryVertexStride32 = 24;
inline constexpr u32 kStrataGeometryPositionUnorm16 = 0;
inline constexpr u32 kStrataGeometryPositionFloat32 = 1;
inline constexpr u32 kStrataGeometryFlagIndex32 = 1u << 0;
inline constexpr u32 kStrataGeometryFlagPosition32 = 1u << 1;
// Page carries a per-vertex skin stream. The section is only written for a
// skinned source mesh, so every static page keeps the old byte layout.
inline constexpr u32 kStrataGeometryFlagSkinned = 1u << 2;
// The builder selects 16-bit page-local indices while the page has at most this
// many unique vertices; a wider page (a future cluster cap) selects 32-bit.
inline constexpr u32 kStrataGeometryMaxIndex16Vertices = 65535;

// Skin record: four u16 joint indices followed by four UNORM8 weights.
// 12 bytes per page vertex; joint 0..127 matches the mesh path's 128-matrix
// palette. Weights are normalized at cook time and decoded as unorm/255 without
// renormalisation, exactly like pbr.vert's whale_skin_matrix() blend.
inline constexpr u32 kStrataGeometrySkinInfluences = 4;
inline constexpr u32 kStrataGeometrySkinStride = 12;
inline constexpr u32 kStrataMaxSkinJoints = 128;

struct StrataGeometryPageHeader {
    u32 page_id = 0;
    u32 first_cluster = 0;
    u32 cluster_count = 0;
    u32 lod = 0;
    u32 vertex_count = 0;
    u32 index_count = 0;
    u32 vertex_stride = kStrataGeometryVertexStride16;
    u32 index_width = 2;
    u32 quantization = kStrataGeometryPositionUnorm16;
    u32 flags = 0;
    u32 vertex_offset = 0; // relative to the blob start
    u32 index_offset = 0;  // relative to the blob start
    u32 content_hash = 0;
    f32 bounds_min[3] = {};
    f32 bounds_max[3] = {};
    f32 uv_min[2] = {};
    f32 uv_max[2] = {};
    // v2 skin extension. Offset of the skin record array from the blob start;
    // zero when the page has no skin stream. The field reuses the former
    // `reserved` word, so a static blob keeps the same bytes.
    u32 skin_offset = 0;
};

static_assert(sizeof(StrataGeometryPageHeader) == kStrataGeometryHeaderSize,
              "StrataGeometryPageHeader must stay 96 bytes");

// Directory record for one geometry blob. Blobs are concatenated in page order
// and each starts on a 16-byte boundary.
struct StrataGeometryPage {
    u32 page_id = 0;
    u32 first_cluster = 0;
    u32 cluster_count = 0;
    u32 lod = 0;
    u32 vertex_count = 0;
    u32 index_count = 0;
    u32 vertex_stride = kStrataGeometryVertexStride16;
    u32 index_width = 2;
    u32 quantization = kStrataGeometryPositionUnorm16;
    u32 flags = 0;
    u64 data_offset = 0; // relative to the geometry data base
    u32 data_bytes = 0;
    u32 content_hash = 0;
    f32 bounds_min[3] = {};
    f32 bounds_max[3] = {};
};

static_assert(sizeof(StrataGeometryPage) == 80, "StrataGeometryPage must stay 80 bytes");

// CPU-side decode result. Positions are in the source mesh's local space.
struct StrataDecodedVertex {
    Vec3 position;
    Vec3 normal{0.0f, 0.0f, 1.0f};
    Vec2 uv;
    f32 tangent_sign = 1.0f;
};

// CPU-side skin record decode. Weights are the raw UNORM8 values divided by
// 255; a zero sum is the documented bind-pose fallback (the mesh path's
// zero-matrix case is treated as "no influence" by the skin cache and the page
// vertex stage). Joint indices are already bounded by parse.
struct StrataDecodedSkin {
    std::array<u16, kStrataGeometrySkinInfluences> joints{};
    std::array<f32, kStrataGeometrySkinInfluences> weights{};
    [[nodiscard]] f32 weight_sum() const {
        return weights[0] + weights[1] + weights[2] + weights[3];
    }
};

// Prefix of one fixed page slot in the payload. The cluster records follow it
// immediately; the slot is padded to page_stride.
struct StrataPageHeader {
    u32 page_id = 0;
    u32 first_cluster = 0;
    u32 cluster_count = 0;
    u32 flags = 0;
};

static_assert(sizeof(StrataPageHeader) == 16, "StrataPageHeader must stay 16 bytes");

// Fixed payload stride for a page with `clusters_per_page` capacity.
[[nodiscard]] constexpr u32 strata_page_stride(u32 clusters_per_page) {
    constexpr u32 kClusterBytes = 88;
    const u32 bytes = static_cast<u32>(sizeof(StrataPageHeader)) + clusters_per_page * kClusterBytes;
    return (bytes + kStrataPageSlotAlignment - 1u) & ~(kStrataPageSlotAlignment - 1u);
}

struct StrataAsset {
    u16 version_major = kStrataMajor;
    u16 version_minor = kStrataMinor;
    u32 flags = 0;
    u32 max_triangles = kStrataMaxClusterTriangles;
    u32 max_vertices = kStrataMaxClusterVertices;
    u32 clusters_per_page = kStrataMaxClustersPerPage;
    f32 bounds_min[3] = {0.0f, 0.0f, 0.0f};
    f32 bounds_max[3] = {0.0f, 0.0f, 0.0f};
    u32 triangle_count = 0;
    u32 root_count = 0;
    std::vector<StrataCluster> clusters;
    std::vector<StrataPage> pages;
    std::vector<u32> cluster_children;
    // One fixed-size slot per page: StrataPageHeader, cluster records, zero
    // padding. This is the streamed draw-record payload; clusters above stay
    // the resident hierarchy the cut reads.
    std::vector<u8> page_data;
    // v2 geometry tier. geometry_pages is the directory (one record per page,
    // same order and ids as `pages`); geometry_data holds the concatenated
    // quantized blobs. geometry_cluster_offsets is one page-local index base
    // per cluster and is derived from the blobs on parse.
    std::vector<StrataGeometryPage> geometry_pages;
    std::vector<u8> geometry_data;
    std::vector<u32> geometry_cluster_offsets;

    [[nodiscard]] bool valid() const { return !clusters.empty() && !pages.empty(); }
    [[nodiscard]] bool has_geometry() const {
        return !geometry_pages.empty() && !geometry_data.empty() && geometry_pages.size() == pages.size();
    }
    // True when the geometry pages carry the per-vertex joint/weight stream
    // (any page flag; a parsed product flags every page). A skinned draw may
    // only select page geometry when this is true.
    [[nodiscard]] bool has_skin() const {
        for (const StrataGeometryPage& page : geometry_pages) {
            if ((page.flags & kStrataGeometryFlagSkinned) != 0u) {
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] u32 affected_triangles() const;
};

// Recomputes every page header, the deterministic page ids, and page_data from
// clusters and the contiguous first_cluster/cluster_count layout. Callers may
// pre-create pages; when pages are empty this partitions clusters every
// clusters_per_page records. Returns false if the page ranges do not tile the
// cluster table or the material/index ranges are inconsistent.
[[nodiscard]] bool finalize_strata_pages(StrataAsset& asset, std::string* error = nullptr);

// Serializes to the .kstrata byte layout. Deterministic: fixed section order,
// zero padding, and a hash over the whole file with the hash fields zeroed.
[[nodiscard]] std::vector<u8> encode_strata(const StrataAsset& asset);
[[nodiscard]] bool parse_strata(std::span<const u8> bytes, StrataAsset& asset, std::string* error = nullptr);
[[nodiscard]] bool load_strata(const std::filesystem::path& path, StrataAsset& asset,
                               std::string* error = nullptr);

// Byte size of one geometry blob for the given counts and formats. This is the
// exact encoded size before slot alignment. `skinned` appends the per-vertex
// skin section between the vertex records and the indices; a static blob is
// byte-identical to the pre-skin layout.
[[nodiscard]] u32 strata_geometry_blob_bytes(u32 cluster_count, u32 vertex_count, u32 index_count,
                                             u32 vertex_stride, u32 index_width,
                                             bool skinned = false);

// Decodes one vertex record from a geometry blob. `record` points at the first
// byte of the vertex inside `header`'s blob; `header` supplies quantization
// bounds and format. Returns false on an unsupported format. The GPU reference
// (shaders/glsl/strata_geometry_decode.comp and strata_geometry.vert) uses the
// same packing.
[[nodiscard]] bool decode_strata_vertex(const StrataGeometryPageHeader& header, const u8* record,
                                        StrataDecodedVertex& out);

// Decodes one 12-byte skin record. `record` points at
// blob + header.skin_offset + vertex * kStrataGeometrySkinStride. Returns false
// when the page has no skin stream or the header offset is zero.
[[nodiscard]] bool decode_strata_skin(const StrataGeometryPageHeader& header, const u8* record,
                                      StrataDecodedSkin& out);

// Decodes every vertex of one page in deterministic vertex order.
[[nodiscard]] bool decode_strata_geometry_page(const StrataAsset& asset, u32 page_id,
                                               std::vector<StrataDecodedVertex>& out,
                                               std::string* error = nullptr);

} // namespace whale::asset
