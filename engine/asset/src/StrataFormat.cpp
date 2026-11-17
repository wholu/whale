#include "whale/asset/StrataFormat.h"

#include "whale/asset/CookedProductHeader.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <type_traits>

namespace whale::asset {
namespace {

constexpr u64 kSectionAlignment = 16;
constexpr u64 kMaxStrataBytes = 256ull * 1024ull * 1024ull;

struct StrataHeader {
    u32 magic = kStrataMagic;
    u16 major = kStrataMajor;
    u16 minor = kStrataMinor;
    u32 header_size = kStrataHeaderSize;
    u32 flags = 0;
    u32 max_triangles = kStrataMaxClusterTriangles;
    u32 max_vertices = kStrataMaxClusterVertices;
    u32 clusters_per_page = kStrataMaxClustersPerPage;
    u32 cluster_count = 0;
    u32 page_count = 0;
    u32 child_count = 0;
    u32 root_count = 0;
    f32 bounds_min[3] = {};
    f32 bounds_max[3] = {};
    u32 triangle_count = 0;
    u64 cluster_offset = 0;
    u64 page_offset = 0;
    u64 child_offset = 0;
    u64 payload_hash_hi = 0;
    u64 payload_hash_lo = 0;
    u64 file_size = 0;
    // v2: offset of the geometry page directory, zero when the product has no
    // geometry tier (the runtime then uses the flat .kmesh path).
    u64 geometry_offset = 0;
};

static_assert(sizeof(StrataHeader) == kStrataHeaderSize, "Strata header must stay 128 bytes");
static_assert(std::is_trivially_copyable_v<StrataHeader>);
static_assert(std::is_trivially_copyable_v<StrataCluster>);
static_assert(std::is_trivially_copyable_v<StrataPage>);
static_assert(std::is_trivially_copyable_v<StrataGeometryPage>);
static_assert(std::is_trivially_copyable_v<StrataGeometryPageHeader>);
static_assert(sizeof(StrataGeometryPageHeader) == kStrataGeometryHeaderSize,
              "StrataGeometryPageHeader size drift");

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

[[nodiscard]] bool range_ok(u64 offset, u64 count, u64 element_size, u64 size) {
    if (offset > size) {
        return false;
    }
    const u64 available = size - offset;
    return element_size == 0 || count <= available / element_size;
}

[[nodiscard]] bool finite(f32 value) {
    return std::isfinite(value);
}

[[nodiscard]] Hash128 payload_hash(std::span<const u8> bytes) {
    constexpr usize hash_offset = offsetof(StrataHeader, payload_hash_hi);
    constexpr usize hash_size = sizeof(u64) * 2;
    const u8 zeros[hash_size] = {};
    Hasher hasher;
    hasher.update(bytes.first(hash_offset));
    hasher.update(std::span<const u8>(zeros, hash_size));
    hasher.update(bytes.subspan(hash_offset + hash_size));
    return hasher.finish();
}

} // namespace

bool finalize_strata_pages(StrataAsset& asset, std::string* error) {
    if (asset.clusters.empty()) {
        set_error(error, "Strata pages need at least one cluster");
        return false;
    }
    if (asset.clusters_per_page == 0u || asset.clusters_per_page > kStrataMaxClustersPerPage) {
        set_error(error, "Strata clusters_per_page is out of range");
        return false;
    }
    const u32 stride = strata_page_stride(asset.clusters_per_page);

    if (asset.pages.empty()) {
        for (u32 first = 0; first < asset.clusters.size(); first += asset.clusters_per_page) {
            StrataPage page;
            // Zero the four tail padding bytes; encode_strata() copies the whole struct, so
            // leaving them uninitialized makes the cooked product hash process-dependent.
            page = {};
            page.first_cluster = first;
            page.cluster_count =
                std::min(asset.clusters_per_page, static_cast<u32>(asset.clusters.size()) - first);
            asset.pages.push_back(page);
        }
    }

    u32 expected = 0;
    for (const StrataPage& page : asset.pages) {
        if (page.first_cluster != expected || page.cluster_count == 0u ||
            page.cluster_count > asset.clusters_per_page || page.first_cluster > asset.clusters.size() ||
            page.cluster_count > asset.clusters.size() - page.first_cluster) {
            set_error(error, "Strata page ranges do not tile the cluster table");
            return false;
        }
        expected += page.cluster_count;
    }
    if (expected != asset.clusters.size()) {
        set_error(error, "Strata pages do not cover every cluster");
        return false;
    }

    // Assign the virtual page id before hashing or copying records: the cluster
    // record carries its page, and the payload must be byte-identical across
    // builds.
    for (u32 page_index = 0; page_index < asset.pages.size(); ++page_index) {
        StrataPage& page = asset.pages[page_index];
        for (u32 local = 0; local < page.cluster_count; ++local) {
            asset.clusters[page.first_cluster + local].page = page_index;
        }
    }

    asset.page_data.assign(static_cast<usize>(asset.pages.size()) * stride, 0);
    for (u32 page_index = 0; page_index < asset.pages.size(); ++page_index) {
        StrataPage& page = asset.pages[page_index];
        Vec3 bounds_min{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                        std::numeric_limits<f32>::max()};
        Vec3 bounds_max{std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest(),
                        std::numeric_limits<f32>::lowest()};
        u32 first_index = std::numeric_limits<u32>::max();
        u32 last_index = 0;
        u32 material_first = std::numeric_limits<u32>::max();
        u32 material_last = 0;
        u32 level = 0;
        f32 max_error = 0.0f;
        bool root = false;
        for (u32 local = 0; local < page.cluster_count; ++local) {
            const StrataCluster& cluster = asset.clusters[page.first_cluster + local];
            bounds_min = {std::min(bounds_min.x, cluster.bounds_min[0]),
                          std::min(bounds_min.y, cluster.bounds_min[1]),
                          std::min(bounds_min.z, cluster.bounds_min[2])};
            bounds_max = {std::max(bounds_max.x, cluster.bounds_max[0]),
                          std::max(bounds_max.y, cluster.bounds_max[1]),
                          std::max(bounds_max.z, cluster.bounds_max[2])};
            first_index = std::min(first_index, cluster.first_index);
            last_index = std::max(last_index, cluster.first_index + cluster.index_count);
            material_first = std::min(material_first, cluster.material_index);
            material_last = std::max(material_last, cluster.material_index);
            level = std::max(level, cluster.level);
            max_error = std::max(max_error, cluster.error);
            root = root || cluster.parent == kStrataNoParent;
        }

        page.page_id = page_index;
        page.page_stride = stride;
        page.page_capacity = asset.clusters_per_page;
        page.page_offset = static_cast<u64>(page_index) * stride;
        page.flags = (page.flags & ~kStrataPageFlagRoot) | (root ? kStrataPageFlagRoot : 0u);
        page.level = level;
        page.first_index = first_index == std::numeric_limits<u32>::max() ? 0u : first_index;
        page.index_count = first_index == std::numeric_limits<u32>::max() ? 0u : last_index - first_index;
        page.material_first = material_first == std::numeric_limits<u32>::max() ? 0u : material_first;
        page.material_count =
            material_first == std::numeric_limits<u32>::max() ? 0u : material_last - material_first + 1u;
        page.bounds_min = {bounds_min.x, bounds_min.y, bounds_min.z};
        page.bounds_max = {bounds_max.x, bounds_max.y, bounds_max.z};
        page.max_error = max_error;
        page.reserved = 0u;
        page.geometry_offset = 0u;
        page.geometry_bytes = 0u;
        page.geometry_vertex_count = 0u;
        page.geometry_index_count = 0u;
        page.geometry_flags = 0u;
        page.geometry_hash = 0u;
        page.geometry_alignment = 0u;
        page.reserved2 = 0u;
        // StrataPage is 128 bytes but its fields end at 124. Zero the tail so a pre-created page
        // (this function accepts one) cannot carry heap garbage into encode_strata()'s hash.
        constexpr usize kPageFieldsEnd = offsetof(StrataPage, reserved2) + sizeof(u32);
        std::memset(reinterpret_cast<u8*>(&page) + kPageFieldsEnd, 0,
                    sizeof(StrataPage) - kPageFieldsEnd);

        u8* slot = asset.page_data.data() + page.page_offset;
        StrataPageHeader header;
        header.page_id = page.page_id;
        header.first_cluster = page.first_cluster;
        header.cluster_count = page.cluster_count;
        header.flags = page.flags;
        std::memcpy(slot, &header, sizeof(header));
        std::memcpy(slot + sizeof(header), asset.clusters.data() + page.first_cluster,
                    static_cast<usize>(page.cluster_count) * sizeof(StrataCluster));

        Hasher hasher;
        hasher.update(std::span<const u8>(slot, sizeof(header) + static_cast<usize>(page.cluster_count) *
                                                                     sizeof(StrataCluster)));
        const Hash128 hash = hasher.finish();
        page.content_hash = static_cast<u32>(hash.lo ^ (hash.hi >> 32));
    }
    asset.version_major = kStrataMajor;
    asset.version_minor = kStrataMinor;
    return true;
}

std::vector<u8> encode_strata(const StrataAsset& asset) {
    StrataHeader header;
    header = {};
    header.magic = kStrataMagic;
    header.major = kStrataMajor;
    header.minor = kStrataMinor;
    header.header_size = kStrataHeaderSize;
    header.flags = asset.flags;
    header.max_triangles = asset.max_triangles;
    header.max_vertices = asset.max_vertices;
    header.clusters_per_page = asset.clusters_per_page;
    header.cluster_count = static_cast<u32>(asset.clusters.size());
    header.page_count = static_cast<u32>(asset.pages.size());
    header.child_count = static_cast<u32>(asset.cluster_children.size());
    header.root_count = asset.root_count;
    header.triangle_count = asset.triangle_count;
    const bool has_geometry = !asset.geometry_pages.empty();
    const bool has_skin = asset.has_skin();
    header.flags = (asset.flags & ~(kStrataFlagGeometryPages | kStrataFlagSkinPages)) |
                   (has_geometry ? kStrataFlagGeometryPages : 0u) |
                   (has_skin ? kStrataFlagSkinPages : 0u);
    for (u32 axis = 0; axis < 3; ++axis) {
        header.bounds_min[axis] = asset.bounds_min[axis];
        header.bounds_max[axis] = asset.bounds_max[axis];
    }

    u64 offset = kStrataHeaderSize;
    header.cluster_offset = align_up(offset, kSectionAlignment);
    offset = header.cluster_offset + static_cast<u64>(asset.clusters.size()) * sizeof(StrataCluster);
    header.page_offset = align_up(offset, kSectionAlignment);
    offset = header.page_offset + static_cast<u64>(asset.pages.size()) * sizeof(StrataPage);
    header.child_offset = align_up(offset, kSectionAlignment);
    offset = header.child_offset + static_cast<u64>(asset.cluster_children.size()) * sizeof(u32);
    const u64 page_data_offset = align_up(offset, kSectionAlignment);
    offset = page_data_offset + static_cast<u64>(asset.page_data.size());
    u64 geometry_offset = 0;
    u64 geometry_data_offset = 0;
    if (has_geometry) {
        geometry_offset = align_up(offset, kSectionAlignment);
        offset = geometry_offset + static_cast<u64>(asset.geometry_pages.size()) * sizeof(StrataGeometryPage);
        geometry_data_offset = align_up(offset, kSectionAlignment);
        offset = geometry_data_offset + static_cast<u64>(asset.geometry_data.size());
    }
    header.geometry_offset = geometry_offset;
    header.file_size = offset;

    std::vector<u8> bytes(static_cast<usize>(offset), 0);
    const auto write_at = [&](u64 at, const void* source, usize size) {
        std::memcpy(bytes.data() + static_cast<usize>(at), source, size);
    };
    if (!asset.clusters.empty()) {
        write_at(header.cluster_offset, asset.clusters.data(), asset.clusters.size() * sizeof(StrataCluster));
    }
    if (!asset.pages.empty()) {
        // Serialize a zero-tail copy so a caller that skipped finalize_strata_pages() still gets a
        // process-independent payload hash. The four tail bytes are not part of the format.
        std::vector<StrataPage> pages = asset.pages;
        constexpr usize kPageFieldsEnd = offsetof(StrataPage, reserved2) + sizeof(u32);
        for (StrataPage& page : pages) {
            std::memset(reinterpret_cast<u8*>(&page) + kPageFieldsEnd, 0,
                        sizeof(StrataPage) - kPageFieldsEnd);
        }
        write_at(header.page_offset, pages.data(), pages.size() * sizeof(StrataPage));
    }
    if (!asset.cluster_children.empty()) {
        write_at(header.child_offset, asset.cluster_children.data(),
                 asset.cluster_children.size() * sizeof(u32));
    }
    if (!asset.page_data.empty()) {
        write_at(page_data_offset, asset.page_data.data(), asset.page_data.size());
    }
    if (has_geometry) {
        write_at(geometry_offset, asset.geometry_pages.data(),
                 asset.geometry_pages.size() * sizeof(StrataGeometryPage));
        if (!asset.geometry_data.empty()) {
            write_at(geometry_data_offset, asset.geometry_data.data(), asset.geometry_data.size());
        }
    }

    header.payload_hash_hi = 0;
    header.payload_hash_lo = 0;
    write_at(0, &header, sizeof(header));
    const Hash128 hash = payload_hash(bytes);
    header.payload_hash_hi = hash.hi;
    header.payload_hash_lo = hash.lo;
    write_at(0, &header, sizeof(header));
    return bytes;
}

bool parse_strata(std::span<const u8> bytes, StrataAsset& asset, std::string* error) {
    asset = StrataAsset{};
    // The six shared header rules live in CookedProductHeader.h (size, budget, magic, major, minor
    // newer, header size); this product's own checks follow. The error text is unchanged.
    const CookedHeaderRule rule{"Strata", kStrataMagic, {}, kStrataMajor, kStrataMinor,
                                kStrataHeaderSize, kMaxStrataBytes};
    if (static_cast<u64>(bytes.size()) < sizeof(StrataHeader)) {
        set_error(error, "Strata product is smaller than its header");
        return false;
    }

    StrataHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    CookedHeaderValues values;
    values.magic = header.magic;
    values.major = header.major;
    values.minor = header.minor;
    values.header_size = header.header_size;
    values.file_size = header.file_size;
    std::string header_error;
    if (!validate_cooked_header(bytes, rule, values, header_error)) {
        set_error(error, header_error);
        return false;
    }
    // A minor older than this one is a product-specific rejection, so it stays here rather than
    // inside the shared check: three other parsers accept an older minor.
    if (header.minor < kStrataMinor) {
        set_error(error, "legacy Strata product; recook to write geometry pages");
        return false;
    }
    if (header.file_size != bytes.size()) {
        set_error(error, "Strata file size mismatch");
        return false;
    }
    if (header.max_triangles == 0 || header.max_triangles > kStrataMaxClusterTriangles ||
        header.max_vertices < 3 || header.max_vertices > kStrataMaxClusterVertices ||
        header.clusters_per_page == 0 || header.clusters_per_page > kStrataMaxClustersPerPage) {
        set_error(error, "Strata cluster/page limits are out of range");
        return false;
    }
    if (header.cluster_count == 0 || header.page_count == 0) {
        set_error(error, "Strata product has no clusters");
        return false;
    }
    if (header.root_count == 0 || header.root_count > header.cluster_count) {
        set_error(error, "Strata root count is out of range");
        return false;
    }
    if ((header.flags & ~(kStrataFlagGeometryPages | kStrataFlagSkinPages)) != 0u) {
        set_error(error, "Strata header flags are out of range");
        return false;
    }
    for (u32 axis = 0; axis < 3; ++axis) {
        if (!finite(header.bounds_min[axis]) || !finite(header.bounds_max[axis]) ||
            header.bounds_min[axis] > header.bounds_max[axis]) {
            set_error(error, "Strata product bounds are invalid");
            return false;
        }
    }

    const auto section = [&](u64 offset, u64 count, u64 element_size, const char* name) -> bool {
        if (offset % kSectionAlignment != 0 || offset < kStrataHeaderSize) {
            set_error(error, std::string("Strata ") + name + " offset is invalid");
            return false;
        }
        if (!range_ok(offset, count, element_size, header.file_size)) {
            set_error(error, std::string("Strata ") + name + " section is truncated");
            return false;
        }
        return true;
    };
    if (!section(header.cluster_offset, header.cluster_count, sizeof(StrataCluster), "cluster") ||
        !section(header.page_offset, header.page_count, sizeof(StrataPage), "page")) {
        return false;
    }
    if (header.child_count != 0 && !section(header.child_offset, header.child_count, sizeof(u32), "child")) {
        return false;
    }
    if (header.child_offset < kStrataHeaderSize || header.child_offset % kSectionAlignment != 0 ||
        header.child_offset > header.file_size ||
        header.child_count > (header.file_size - header.child_offset) / sizeof(u32)) {
        set_error(error, "Strata child section is invalid");
        return false;
    }
    const u64 child_end = header.child_offset + static_cast<u64>(header.child_count) * sizeof(u32);
    const u64 page_data_offset = align_up(child_end, kSectionAlignment);
    const u32 page_stride = strata_page_stride(header.clusters_per_page);
    if (!range_ok(page_data_offset, header.page_count, page_stride, header.file_size) ||
        page_data_offset + static_cast<u64>(header.page_count) * page_stride > header.file_size) {
        set_error(error, "Strata page payload section is truncated");
        return false;
    }
    const u64 page_data_end = page_data_offset + static_cast<u64>(header.page_count) * page_stride;
    const bool has_geometry = (header.flags & kStrataFlagGeometryPages) != 0u;
    u64 geometry_data_offset = 0;
    if (has_geometry) {
        if (header.geometry_offset != align_up(page_data_end, kSectionAlignment) ||
            !section(header.geometry_offset, header.page_count, sizeof(StrataGeometryPage), "geometry") ||
            header.geometry_offset + static_cast<u64>(header.page_count) * sizeof(StrataGeometryPage) >
                header.file_size) {
            set_error(error, "Strata geometry directory is invalid");
            return false;
        }
        geometry_data_offset = align_up(header.geometry_offset +
                                            static_cast<u64>(header.page_count) * sizeof(StrataGeometryPage),
                                        kSectionAlignment);
        if (geometry_data_offset > header.file_size) {
            set_error(error, "Strata geometry data section is truncated");
            return false;
        }
    } else if (header.geometry_offset != 0u || page_data_end != header.file_size) {
        set_error(error, "Strata geometry section flags disagree with the file layout");
        return false;
    }

    const Hash128 stored{header.payload_hash_hi, header.payload_hash_lo};
    if (payload_hash(bytes) != stored) {
        set_error(error, "Strata payload hash mismatch");
        return false;
    }

    asset.version_major = header.major;
    asset.version_minor = header.minor;
    asset.flags = header.flags;
    asset.max_triangles = header.max_triangles;
    asset.max_vertices = header.max_vertices;
    asset.clusters_per_page = header.clusters_per_page;
    asset.root_count = header.root_count;
    asset.triangle_count = header.triangle_count;
    for (u32 axis = 0; axis < 3; ++axis) {
        asset.bounds_min[axis] = header.bounds_min[axis];
        asset.bounds_max[axis] = header.bounds_max[axis];
    }

    asset.clusters.resize(header.cluster_count);
    std::memcpy(asset.clusters.data(), bytes.data() + header.cluster_offset,
                asset.clusters.size() * sizeof(StrataCluster));
    asset.pages.resize(header.page_count);
    std::memcpy(asset.pages.data(), bytes.data() + header.page_offset,
                asset.pages.size() * sizeof(StrataPage));
    asset.cluster_children.resize(header.child_count);
    if (!asset.cluster_children.empty()) {
        std::memcpy(asset.cluster_children.data(), bytes.data() + header.child_offset,
                    asset.cluster_children.size() * sizeof(u32));
    }
    asset.page_data.resize(static_cast<usize>(header.page_count) * page_stride);
    std::memcpy(asset.page_data.data(), bytes.data() + page_data_offset, asset.page_data.size());
    if (has_geometry) {
        asset.geometry_pages.resize(header.page_count);
        std::memcpy(asset.geometry_pages.data(), bytes.data() + header.geometry_offset,
                    asset.geometry_pages.size() * sizeof(StrataGeometryPage));
        asset.geometry_data.assign(bytes.begin() + static_cast<usize>(geometry_data_offset), bytes.end());
        asset.geometry_cluster_offsets.assign(asset.clusters.size(), 0u);
    }

    u32 expected = 0;
    for (u32 page_index = 0; page_index < asset.pages.size(); ++page_index) {
        const StrataPage& page = asset.pages[page_index];
        if (page.first_cluster != expected || page.cluster_count == 0 ||
            page.first_cluster > asset.clusters.size() ||
            page.cluster_count > asset.clusters.size() - page.first_cluster || !finite(page.max_error) ||
            page.max_error < 0.0f || page.page_id != page_index || page.page_stride != page_stride ||
            page.page_offset != static_cast<u64>(page_index) * page_stride ||
            page.page_capacity != header.clusters_per_page || page.reserved != 0u ||
            (page.flags & ~kStrataPageFlagRoot) != 0u || page.material_count == 0) {
            set_error(error, "Strata page range is invalid");
            return false;
        }
        for (u32 axis = 0; axis < 3; ++axis) {
            if (!finite(page.bounds_min[axis]) || !finite(page.bounds_max[axis]) ||
                page.bounds_min[axis] > page.bounds_max[axis]) {
                set_error(error, "Strata page bounds are invalid");
                return false;
            }
        }

        const u8* slot = asset.page_data.data() + page.page_offset;
        StrataPageHeader page_header;
        std::memcpy(&page_header, slot, sizeof(page_header));
        if (page_header.page_id != page.page_id || page_header.first_cluster != page.first_cluster ||
            page_header.cluster_count != page.cluster_count || page_header.flags != page.flags) {
            set_error(error, "Strata page payload header disagrees with its directory record");
            return false;
        }
        Hasher hasher;
        hasher.update(std::span<const u8>(
            slot, sizeof(StrataPageHeader) + static_cast<usize>(page.cluster_count) * sizeof(StrataCluster)));
        const Hash128 hash = hasher.finish();
        if (page.content_hash != static_cast<u32>(hash.lo ^ (hash.hi >> 32))) {
            set_error(error, "Strata page payload hash mismatch");
            return false;
        }
        for (u32 local = 0; local < page.cluster_count; ++local) {
            StrataCluster cluster;
            std::memcpy(&cluster,
                        slot + sizeof(StrataPageHeader) + static_cast<usize>(local) * sizeof(StrataCluster),
                        sizeof(cluster));
            const StrataCluster& source = asset.clusters[page.first_cluster + local];
            if (std::memcmp(&cluster, &source, sizeof(cluster)) != 0 || cluster.page != page_index) {
                set_error(error, "Strata page records disagree with the cluster table");
                return false;
            }
        }
        expected += page.cluster_count;
    }
    if (expected != asset.clusters.size()) {
        set_error(error, "Strata pages do not cover every cluster");
        return false;
    }

    if (has_geometry) {
        u64 geometry_end = 0;
        for (u32 page_id = 0; page_id < asset.geometry_pages.size(); ++page_id) {
            const StrataGeometryPage& directory = asset.geometry_pages[page_id];
            const StrataPage& page = asset.pages[page_id];
            if (directory.page_id != page_id || directory.first_cluster != page.first_cluster ||
                directory.cluster_count != page.cluster_count || directory.data_bytes == 0u ||
                // The blob starts with a 96-byte StrataGeometryPageHeader that is
                // read below; a shorter blob (data_bytes is only validated as
                // non-zero and 16-aligned) would read past the end of the
                // geometry data before the header checks can reject the page.
                directory.data_bytes < kStrataGeometryHeaderSize ||
                directory.data_bytes % 16u != 0u || directory.data_offset % 16u != 0u ||
                directory.data_offset > asset.geometry_data.size() ||
                directory.data_bytes > asset.geometry_data.size() - directory.data_offset ||
                directory.vertex_count == 0u || directory.index_count == 0u ||
                (directory.index_width != 2u && directory.index_width != 4u) ||
                (directory.quantization != kStrataGeometryPositionUnorm16 &&
                 directory.quantization != kStrataGeometryPositionFloat32) ||
                (directory.flags & ~(kStrataGeometryFlagIndex32 | kStrataGeometryFlagPosition32 |
                                     kStrataGeometryFlagSkinned)) != 0u) {
                set_error(error, "Strata geometry page directory is invalid");
                return false;
            }
            if (page.geometry_offset != directory.data_offset ||
                page.geometry_bytes != directory.data_bytes ||
                page.geometry_vertex_count != directory.vertex_count ||
                page.geometry_index_count != directory.index_count ||
                page.geometry_flags != directory.flags || page.geometry_hash != directory.content_hash ||
                page.geometry_alignment != 16u) {
                set_error(error, "Strata page geometry fields disagree with the directory");
                return false;
            }
            const u8* blob = asset.geometry_data.data() + directory.data_offset;
            StrataGeometryPageHeader geometry_header;
            std::memcpy(&geometry_header, blob, sizeof(geometry_header));
            if (geometry_header.page_id != page_id || geometry_header.first_cluster != page.first_cluster ||
                geometry_header.cluster_count != page.cluster_count ||
                geometry_header.vertex_count != directory.vertex_count ||
                geometry_header.index_count != directory.index_count ||
                geometry_header.vertex_stride != directory.vertex_stride ||
                geometry_header.index_width != directory.index_width ||
                geometry_header.quantization != directory.quantization ||
                geometry_header.flags != directory.flags ||
                geometry_header.vertex_offset > directory.data_bytes ||
                geometry_header.index_offset > directory.data_bytes ||
                // The products must be formed in 64-bit: u32 count * stride wraps before the
                // comparison and lets a hostile header pass, then the loops read out of bounds.
                static_cast<u64>(directory.vertex_count) * directory.vertex_stride >
                    static_cast<u64>(directory.data_bytes) - geometry_header.vertex_offset ||
                static_cast<u64>(directory.index_count) * directory.index_width >
                    static_cast<u64>(directory.data_bytes) - geometry_header.index_offset ||
                geometry_header.vertex_offset % 16u != 0u || geometry_header.index_offset % 4u != 0u) {
                set_error(error, "Strata geometry blob header is invalid");
                return false;
            }
            const bool skinned = (directory.flags & kStrataGeometryFlagSkinned) != 0u;
            const u64 vertex_end = static_cast<u64>(geometry_header.vertex_offset) +
                                   static_cast<u64>(directory.vertex_count) * directory.vertex_stride;
            const u64 skin_end =
                static_cast<u64>(geometry_header.skin_offset) +
                static_cast<u64>(directory.vertex_count) * kStrataGeometrySkinStride;
            if (skinned) {
                if (geometry_header.skin_offset == 0u || geometry_header.skin_offset % 4u != 0u ||
                    static_cast<u64>(geometry_header.skin_offset) < vertex_end ||
                    skin_end > geometry_header.index_offset ||
                    skin_end > directory.data_bytes) {
                    set_error(error, "Strata geometry skin section is invalid");
                    return false;
                }
            } else if (geometry_header.skin_offset != 0u) {
                set_error(error, "Strata geometry blob carries a skin offset without the skin flag");
                return false;
            }
            std::vector<u8> hash_bytes(blob, blob + directory.data_bytes);
            constexpr usize kHashField = offsetof(StrataGeometryPageHeader, content_hash);
            for (usize index = 0; index < sizeof(u32); ++index) {
                hash_bytes[kHashField + index] = 0u;
            }
            Hasher hasher;
            hasher.update(std::span<const u8>(hash_bytes.data(), hash_bytes.size()));
            const Hash128 hash = hasher.finish();
            if (geometry_header.content_hash != static_cast<u32>(hash.lo ^ (hash.hi >> 32)) ||
                directory.content_hash != geometry_header.content_hash) {
                set_error(error, "Strata geometry blob hash mismatch");
                return false;
            }
            const usize base_offset = kStrataGeometryHeaderSize;
            if (static_cast<u64>(base_offset) +
                    static_cast<u64>(directory.cluster_count) * sizeof(u32) >
                directory.data_bytes) {
                set_error(error, "Strata geometry cluster base table is truncated");
                return false;
            }
            u32 previous_base = 0;
            for (u32 local = 0; local < directory.cluster_count; ++local) {
                u32 base = 0;
                std::memcpy(&base, blob + base_offset + static_cast<usize>(local) * sizeof(u32),
                            sizeof(base));
                if (base >= directory.index_count || (local != 0u && base < previous_base)) {
                    set_error(error, "Strata geometry cluster index base is invalid");
                    return false;
                }
                previous_base = base;
                asset.geometry_cluster_offsets[page.first_cluster + local] = base;
            }
            if (directory.index_count - previous_base !=
                asset.clusters[page.first_cluster + directory.cluster_count - 1u].index_count) {
                set_error(error, "Strata geometry cluster range disagrees with the cluster table");
                return false;
            }
            for (u32 index = 0; index < directory.index_count; ++index) {
                u32 value = 0;
                if (directory.index_width == 2u) {
                    u16 narrow = 0;
                    std::memcpy(&narrow, blob + geometry_header.index_offset + static_cast<usize>(index) * 2u,
                                sizeof(narrow));
                    value = narrow;
                } else {
                    std::memcpy(&value, blob + geometry_header.index_offset + static_cast<usize>(index) * 4u,
                                sizeof(value));
                }
                if (value >= directory.vertex_count) {
                    set_error(error, "Strata geometry index is out of range");
                    return false;
                }
            }
            if (skinned) {
                for (u32 vertex = 0; vertex < directory.vertex_count; ++vertex) {
                    const u8* skin = blob + geometry_header.skin_offset +
                                     static_cast<usize>(vertex) * kStrataGeometrySkinStride;
                    for (u32 influence = 0; influence < kStrataGeometrySkinInfluences; ++influence) {
                        const u16 joint = static_cast<u16>(skin[influence * 2u]) |
                                          static_cast<u16>(skin[influence * 2u + 1u]) << 8;
                        if (skin[8u + influence] != 0u && joint >= kStrataMaxSkinJoints) {
                            set_error(error, "Strata geometry skin joint is outside the palette");
                            return false;
                        }
                    }
                }
            }
            if (directory.data_offset != geometry_end) {
                set_error(error, "Strata geometry blobs are not contiguous");
                return false;
            }
            geometry_end += directory.data_bytes;
        }
        if (geometry_end != asset.geometry_data.size()) {
            set_error(error, "Strata geometry data has trailing bytes");
            return false;
        }
        if (geometry_data_offset + geometry_end != header.file_size) {
            set_error(error, "Strata geometry section size mismatch");
            return false;
        }
    } else {
        for (const StrataPage& page : asset.pages) {
            if (page.geometry_offset != 0u || page.geometry_bytes != 0u || page.geometry_alignment != 0u) {
                set_error(error, "Strata page carries geometry without a geometry section");
                return false;
            }
        }
    }

    // The header skin flag and the per-page flags must agree. A skinned source
    // writes the stream for every page, so a mixed product is rejected rather
    // than letting one page silently draw the bind pose. A pre-extension runtime
    // rejects the unknown header flag before it can draw a bind pose.
    const bool header_skin = (header.flags & kStrataFlagSkinPages) != 0u;
    u32 skinned_pages = 0;
    for (const StrataGeometryPage& page : asset.geometry_pages) {
        skinned_pages += (page.flags & kStrataGeometryFlagSkinned) != 0u ? 1u : 0u;
    }
    if (header_skin ? skinned_pages != asset.geometry_pages.size() : skinned_pages != 0u) {
        set_error(error, "Strata skin header flag disagrees with the geometry pages");
        return false;
    }

    u32 roots = 0;
    u64 root_triangles = 0;
    for (usize index = 0; index < asset.clusters.size(); ++index) {
        const StrataCluster& cluster = asset.clusters[index];
        if (cluster.index_count == 0 || cluster.index_count % 3 != 0 ||
            cluster.index_count > asset.max_triangles * 3) {
            set_error(error, "Strata cluster triangle count is invalid");
            return false;
        }
        if (cluster.vertex_count == 0 || cluster.vertex_count > asset.max_vertices) {
            set_error(error, "Strata cluster vertex count is invalid");
            return false;
        }
        if (cluster.page >= asset.pages.size()) {
            set_error(error, "Strata cluster page is out of range");
            return false;
        }
        if (cluster.reserved != 0) {
            set_error(error, "Strata cluster reserved field is not zero");
            return false;
        }
        if (cluster.child_count != 0 &&
            (cluster.child_offset > asset.cluster_children.size() ||
             cluster.child_count > asset.cluster_children.size() - cluster.child_offset)) {
            set_error(error, "Strata cluster child range is invalid");
            return false;
        }
        for (u32 child = 0; child < cluster.child_count; ++child) {
            const u32 child_index = asset.cluster_children[cluster.child_offset + child];
            if (child_index >= asset.clusters.size() || asset.clusters[child_index].parent != index ||
                asset.clusters[child_index].level + 1 != cluster.level) {
                set_error(error, "Strata cluster child link is invalid");
                return false;
            }
        }
        if (cluster.parent == kStrataNoParent) {
            ++roots;
            root_triangles += cluster.index_count / 3;
        } else if (cluster.parent >= asset.clusters.size() ||
                   asset.clusters[cluster.parent].level != cluster.level + 1) {
            set_error(error, "Strata cluster parent link is invalid");
            return false;
        }
        if (!finite(cluster.radius) || cluster.radius < 0.0f || !finite(cluster.error) ||
            cluster.error < 0.0f || !finite(cluster.center[0]) || !finite(cluster.center[1]) ||
            !finite(cluster.center[2])) {
            set_error(error, "Strata cluster bounds are non-finite");
            return false;
        }
        for (u32 axis = 0; axis < 3; ++axis) {
            if (!finite(cluster.bounds_min[axis]) || !finite(cluster.bounds_max[axis]) ||
                cluster.bounds_min[axis] > cluster.bounds_max[axis]) {
                set_error(error, "Strata cluster bounds are invalid");
                return false;
            }
        }
    }
    if (roots != header.root_count) {
        set_error(error, "Strata root count disagrees with its records");
        return false;
    }
    // triangle_count is the total reachable at the root level. A mismatch
    // means the header and the cluster records describe different geometry.
    if (root_triangles != header.triangle_count) {
        set_error(error, "Strata triangle total disagrees with its records");
        return false;
    }
    return true;
}

u32 strata_geometry_blob_bytes(u32 cluster_count, u32 vertex_count, u32 index_count, u32 vertex_stride,
                               u32 index_width, bool skinned) {
    // Form every product in 64-bit: a u32 count*stride wraps and would under-report the
    // allocation, which is exactly the hostile-header case the parser must reject. A result that
    // does not fit returns 0, and callers treat 0 as invalid.
    const u64 cluster_bytes = static_cast<u64>(cluster_count) * sizeof(u32);
    const u64 vertex_offset = (kStrataGeometryHeaderSize + cluster_bytes + 15u) & ~u64{15u};
    const u64 skin_bytes =
        skinned ? static_cast<u64>(vertex_count) * kStrataGeometrySkinStride : 0u;
    const u64 index_offset =
        (vertex_offset + static_cast<u64>(vertex_count) * vertex_stride + skin_bytes + 3u) & ~u64{3u};
    const u64 bytes =
        (index_offset + static_cast<u64>(index_count) * index_width + 15u) & ~u64{15u};
    return bytes <= 0xFFFFFFFFull ? static_cast<u32>(bytes) : 0u;
}

namespace {

[[nodiscard]] u16 load_u16(const u8* bytes) {
    return static_cast<u16>(bytes[0]) | static_cast<u16>(bytes[1]) << 8;
}

[[nodiscard]] u32 load_u32(const u8* bytes) {
    return static_cast<u32>(bytes[0]) | static_cast<u32>(bytes[1]) << 8 | static_cast<u32>(bytes[2]) << 16 |
           static_cast<u32>(bytes[3]) << 24;
}

[[nodiscard]] f32 load_f32(const u8* bytes) {
    return std::bit_cast<f32>(load_u32(bytes));
}

[[nodiscard]] Vec3 octahedral_decode(f32 x, f32 y) {
    Vec3 n{x, y, 1.0f - std::abs(x) - std::abs(y)};
    if (n.z < 0.0f) {
        const f32 nx = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const f32 ny = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        n = {nx, ny, n.z};
    }
    const f32 length_sq = dot(n, n);
    return length_sq > 1.0e-20f ? n / std::sqrt(length_sq) : Vec3{0.0f, 0.0f, 1.0f};
}

} // namespace

bool decode_strata_vertex(const StrataGeometryPageHeader& header, const u8* record,
                          StrataDecodedVertex& out) {
    if (record == nullptr) {
        return false;
    }
    if (header.quantization == kStrataGeometryPositionFloat32) {
        if (header.vertex_stride != kStrataGeometryVertexStride32) {
            return false;
        }
        out.position = {load_f32(record + 0), load_f32(record + 4), load_f32(record + 8)};
        const f32 nx = static_cast<f32>(static_cast<i16>(load_u16(record + 12))) / 32767.0f;
        const f32 ny = static_cast<f32>(static_cast<i16>(load_u16(record + 14))) / 32767.0f;
        out.normal = octahedral_decode(nx, ny);
        out.uv = {header.uv_min[0] + (static_cast<f32>(load_u16(record + 16)) / 65535.0f) *
                                         (header.uv_max[0] - header.uv_min[0]),
                  header.uv_min[1] + (static_cast<f32>(load_u16(record + 18)) / 65535.0f) *
                                         (header.uv_max[1] - header.uv_min[1])};
        out.tangent_sign = record[20] != 0u ? 1.0f : -1.0f;
        return true;
    }
    if (header.quantization != kStrataGeometryPositionUnorm16 ||
        header.vertex_stride != kStrataGeometryVertexStride16) {
        return false;
    }
    for (u32 axis = 0; axis < 3; ++axis) {
        const f32 extent = header.bounds_max[axis] - header.bounds_min[axis];
        const f32 value =
            header.bounds_min[axis] + (static_cast<f32>(load_u16(record + axis * 2u)) / 65535.0f) * extent;
        if (axis == 0) {
            out.position.x = value;
        } else if (axis == 1) {
            out.position.y = value;
        } else {
            out.position.z = value;
        }
    }
    const f32 nx = static_cast<f32>(static_cast<i16>(load_u16(record + 6))) / 32767.0f;
    const f32 ny = static_cast<f32>(static_cast<i16>(load_u16(record + 8))) / 32767.0f;
    out.normal = octahedral_decode(nx, ny);
    out.uv = {header.uv_min[0] + (static_cast<f32>(load_u16(record + 10)) / 65535.0f) *
                                     (header.uv_max[0] - header.uv_min[0]),
              header.uv_min[1] + (static_cast<f32>(load_u16(record + 12)) / 65535.0f) *
                                     (header.uv_max[1] - header.uv_min[1])};
    out.tangent_sign = record[14] != 0u ? 1.0f : -1.0f;
    return true;
}

bool decode_strata_skin(const StrataGeometryPageHeader& header, const u8* record,
                        StrataDecodedSkin& out) {
    if (record == nullptr || header.skin_offset == 0u ||
        (header.flags & kStrataGeometryFlagSkinned) == 0u) {
        return false;
    }
    for (u32 influence = 0; influence < kStrataGeometrySkinInfluences; ++influence) {
        out.joints[influence] = load_u16(record + influence * 2u);
        out.weights[influence] = static_cast<f32>(record[8u + influence]) / 255.0f;
    }
    return true;
}

bool decode_strata_geometry_page(const StrataAsset& asset, u32 page_id, std::vector<StrataDecodedVertex>& out,
                                 std::string* error) {
    out.clear();
    if (page_id >= asset.geometry_pages.size() || !asset.has_geometry()) {
        set_error(error, "Strata geometry page is missing");
        return false;
    }
    const StrataGeometryPage& page = asset.geometry_pages[page_id];
    if (page.data_offset > asset.geometry_data.size() ||
        page.data_bytes > asset.geometry_data.size() - page.data_offset ||
        page.data_bytes < sizeof(StrataGeometryPageHeader)) {
        set_error(error, "Strata geometry page range is invalid");
        return false;
    }
    StrataGeometryPageHeader header;
    std::memcpy(&header, asset.geometry_data.data() + page.data_offset, sizeof(header));
    if (header.vertex_offset > page.data_bytes || header.index_offset > page.data_bytes ||
        static_cast<u64>(page.vertex_count) * page.vertex_stride >
            static_cast<u64>(page.data_bytes) - header.vertex_offset) {
        set_error(error, "Strata geometry vertex range is invalid");
        return false;
    }
    out.resize(page.vertex_count);
    const u8* base = asset.geometry_data.data() + page.data_offset;
    for (u32 vertex = 0; vertex < page.vertex_count; ++vertex) {
        if (!decode_strata_vertex(header, base + header.vertex_offset + vertex * page.vertex_stride,
                                  out[vertex])) {
            set_error(error, "Strata geometry vertex format is unsupported");
            return false;
        }
    }
    return true;
}

bool load_strata(const std::filesystem::path& path, StrataAsset& asset, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open Strata product " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0 || static_cast<u64>(size) > kMaxStrataBytes) {
        set_error(error, "failed to size Strata product " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read Strata product " + path.string());
            return false;
        }
    }
    return parse_strata(bytes, asset, error);
}

} // namespace whale::asset
