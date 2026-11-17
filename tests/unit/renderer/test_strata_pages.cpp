#include "strata/StrataClusterTable.h"
#include "strata/StrataPageTable.h"
#include "test_framework.h"

#include <algorithm>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

namespace {

bool same_u32(std::span<const u32> a, std::span<const u32> b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

// A four-level chain with two clusters per level and one page per level, so
// the root tier is exactly page 0 and each finer page has a resident ancestor.
asset::StrataAsset make_chain_asset(u32 clusters_per_page = 2) {
    asset::StrataAsset asset;
    asset.clusters_per_page = clusters_per_page;
    asset.bounds_min[0] = -1.0f;
    asset.bounds_min[1] = -1.0f;
    asset.bounds_min[2] = 0.0f;
    asset.bounds_max[0] = 1.0f;
    asset.bounds_max[1] = 1.0f;
    asset.bounds_max[2] = 7.0f;

    constexpr u32 kClusters = 8;
    for (u32 index = 0; index < kClusters; ++index) {
        asset::StrataCluster cluster;
        cluster.first_index = index * 3u;
        cluster.index_count = 3u;
        cluster.vertex_count = 3u;
        cluster.level = index / 2u;
        cluster.material_index = 0u;
        cluster.error = static_cast<f32>(cluster.level);
        cluster.radius = 0.5f;
        const f32 z = static_cast<f32>(index);
        cluster.center = {0.0f, 0.0f, z};
        cluster.bounds_min = {-0.5f, -0.5f, z - 0.5f};
        cluster.bounds_max = {0.5f, 0.5f, z + 0.5f};
        if (index < 2u) {
            cluster.parent = asset::kStrataNoParent;
        } else {
            cluster.parent = index - 2u;
        }
        asset.clusters.push_back(cluster);
    }
    asset.root_count = 2u;
    asset.triangle_count = 2u;
    std::string error;
    const bool built = asset::finalize_strata_pages(asset, &error);
    CHECK(built);
    return asset;
}

asset::StrataAsset make_two_root_page_asset() {
    asset::StrataAsset asset;
    asset.clusters_per_page = 1u;
    for (u32 index = 0; index < 4u; ++index) {
        asset::StrataCluster cluster;
        cluster.first_index = index * 3u;
        cluster.index_count = 3u;
        cluster.vertex_count = 3u;
        cluster.level = index < 2u ? 0u : 1u;
        cluster.error = static_cast<f32>(cluster.level);
        cluster.parent = index < 2u ? asset::kStrataNoParent : index - 2u;
        cluster.center = {static_cast<f32>(index), 0.0f, 0.0f};
        cluster.bounds_min = {static_cast<f32>(index) - 0.4f, -0.4f, -0.4f};
        cluster.bounds_max = {static_cast<f32>(index) + 0.4f, 0.4f, 0.4f};
        asset.clusters.push_back(cluster);
    }
    asset.root_count = 2u;
    asset.triangle_count = 2u;
    std::string error;
    const bool built = asset::finalize_strata_pages(asset, &error);
    CHECK(built);
    return asset;
}

Vec3 page_eye(u32 page_id) {
    return Vec3{0.0f, 0.0f, static_cast<f32>(page_id) * 2.0f + 0.5f};
}

std::vector<asset::StrataGeometryPage> make_geometry_directory(const asset::StrataAsset& asset,
                                                               u32 data_bytes = 512u) {
    std::vector<asset::StrataGeometryPage> geometry(asset.pages.size());
    u64 offset = 0;
    for (u32 page_id = 0; page_id < geometry.size(); ++page_id) {
        geometry[page_id].page_id = page_id;
        geometry[page_id].first_cluster = asset.pages[page_id].first_cluster;
        geometry[page_id].cluster_count = asset.pages[page_id].cluster_count;
        geometry[page_id].vertex_count = 8u;
        geometry[page_id].index_count = 12u;
        geometry[page_id].data_offset = offset;
        geometry[page_id].data_bytes = data_bytes;
        geometry[page_id].content_hash = 1u;
        offset += data_bytes;
    }
    return geometry;
}

} // namespace

TEST_CASE(strata_pages_table_root_tier_is_pinned_and_deterministic) {
    const asset::StrataAsset asset = make_chain_asset();
    REQUIRE(asset.pages.size() == 4u);
    CHECK((asset.pages[0].flags & asset::kStrataPageFlagRoot) != 0u);
    for (u32 page = 1; page < asset.pages.size(); ++page) {
        CHECK((asset.pages[page].flags & asset::kStrataPageFlagRoot) == 0u);
    }

    const u64 budget = static_cast<u64>(asset.pages.size()) * asset.pages[0].page_stride;
    StrataPageTable table;
    std::string error;
    REQUIRE(table.configure(asset.pages, asset.clusters, 4u, budget, &error));
    CHECK(table.valid());
    CHECK(table.stats().root_pages == 1u);
    CHECK(table.stats().resident_pages == 1u);
    CHECK(table.resolve_page(0u) == 0u);
    CHECK(table.page_table()[0] == 1u);
    CHECK(!table.resident(1u));
    CHECK(table.fallback_cluster(0u) == 0u);
    CHECK(table.fallback_cluster(1u) == 1u);
    CHECK(table.fallback_cluster(7u) == 1u);

    // The same directory produces the same table in a second instance.
    StrataPageTable second;
    REQUIRE(second.configure(asset.pages, asset.clusters, 4u, budget, &error));
    CHECK(same_u32(second.page_table(), table.page_table()));
    CHECK(same_u32(second.fallback_clusters(), table.fallback_clusters()));
    CHECK(second.stats().resident_bytes == table.stats().resident_bytes);
}

TEST_CASE(strata_pages_camera_priority_prefers_nearer_pages) {
    const asset::StrataAsset asset = make_chain_asset();
    const u32 stride = asset.pages[0].page_stride;
    StrataPageTable table;
    std::string error;
    REQUIRE(table.configure(asset.pages, asset.clusters, 2u, static_cast<u64>(stride) * 2u, &error));
    CHECK(table.stats().physical_slots == 2u);

    // One root slot leaves one streamed slot; the camera near page 3 picks it.
    REQUIRE(table.update(page_eye(3u), 1u) == 1u);
    REQUIRE(table.stream_in().size() == 1u);
    CHECK(table.stream_in()[0] == 3u);
    CHECK(table.mark_queued_resident_all(1u) == 1u);
    CHECK(table.resident(3u));
    CHECK(table.page_table()[3] != 0u);

    // Moving to page 2 evicts page 3 and streams page 2.
    REQUIRE(table.update(page_eye(2u), 2u) == 1u);
    REQUIRE(table.stream_out().size() == 1u);
    CHECK(table.stream_out()[0] == 3u);
    REQUIRE(table.stream_in().size() == 1u);
    CHECK(table.stream_in()[0] == 2u);
    CHECK(!table.resident(3u));
    CHECK(table.page_table()[3] == 0u);
    CHECK(table.mark_queued_resident_all(2u) == 1u);
    CHECK(table.resident(2u));
    CHECK(table.page_table()[2] != 0u);

    // An explicit cut request outranks camera distance.
    REQUIRE(table.update(page_eye(3u), 3u, std::vector<u32>{1u}) == 1u);
    REQUIRE(table.stream_in().size() == 1u);
    CHECK(table.stream_in()[0] == 1u);
}

TEST_CASE(strata_pages_severity_ranks_overflow_requests_over_distance) {
    // Pool overflow with severities: a page whose resident fallback is four levels coarser wins
    // the slot over an equally requested page the eye is actually nearer to — a missing finer
    // level projects a larger screen error than its distance alone suggests. An empty severity
    // span keeps the legacy distance-only rank.
    const asset::StrataAsset asset = make_chain_asset();
    const u32 stride = asset.pages[0].page_stride;
    StrataPageTable table;
    std::string error;
    REQUIRE(table.configure(asset.pages, asset.clusters, 2u, static_cast<u64>(stride) * 2u, &error));
    CHECK(table.stats().physical_slots == 2u);

    // One root slot leaves one streamed slot; both requests overflow it. The eye sits at page 2,
    // yet page 3 carries the deep gap and takes the slot.
    REQUIRE(table.update(page_eye(2u), 1u, std::vector<u32>{2u, 3u}, std::vector<u32>{1u, 4u}) == 1u);
    REQUIRE(table.stream_in().size() == 1u);
    CHECK(table.stream_in()[0] == 3u);
    CHECK(table.mark_queued_resident_all(1u) == 1u);
    CHECK(table.resident(3u));

    // Same requests without severities: the legacy distance rank keeps the nearer page 2.
    StrataPageTable legacy;
    REQUIRE(legacy.configure(asset.pages, asset.clusters, 2u, static_cast<u64>(stride) * 2u, &error));
    REQUIRE(legacy.update(page_eye(2u), 1u, std::vector<u32>{2u, 3u}) == 1u);
    REQUIRE(legacy.stream_in().size() == 1u);
    CHECK(legacy.stream_in()[0] == 2u);
}

TEST_CASE(strata_pages_lru_eviction_honours_the_byte_budget) {
    const asset::StrataAsset asset = make_chain_asset();
    const u32 stride = asset.pages[0].page_stride;
    StrataPageTable table;
    std::string error;

    // Three slots fit in the byte budget even though four are requested.
    REQUIRE(table.configure(asset.pages, asset.clusters, 4u, static_cast<u64>(stride) * 3u, &error));
    CHECK(table.stats().physical_slots == 3u);
    CHECK(table.stats().budget_bytes == static_cast<u64>(stride) * 3u);
    CHECK(table.stats().resident_bytes == stride);

    // Fill all three slots: the root plus the two nearest streamed pages.
    REQUIRE(table.update(page_eye(3u), 1u) == 2u);
    REQUIRE(table.stream_in().size() == 2u);
    CHECK(table.stream_in()[0] == 3u);
    CHECK(table.stream_in()[1] == 2u);
    REQUIRE(table.mark_queued_resident_all(1u) == 2u);
    CHECK(table.stats().resident_pages == 3u);
    CHECK(table.stats().resident_bytes == static_cast<u64>(stride) * 3u);

    // Move the camera to page 1: page 3 leaves and page 1 enters.
    REQUIRE(table.update(page_eye(1u), 2u) == 1u);
    REQUIRE(table.stream_out().size() == 1u);
    CHECK(table.stream_out()[0] == 3u);
    REQUIRE(table.stream_in().size() == 1u);
    CHECK(table.stream_in()[0] == 1u);
    REQUIRE(table.mark_queued_resident_all(2u) == 1u);
    CHECK(table.stats().resident_pages == 3u);

    // Back to page 3: the least recently used streamed page (1) is evicted.
    REQUIRE(table.update(page_eye(3u), 3u) == 1u);
    REQUIRE(table.stream_out().size() == 1u);
    CHECK(table.stream_out()[0] == 1u);
    CHECK(!table.resident(1u));
    REQUIRE(table.stream_in().size() == 1u);
    CHECK(table.stream_in()[0] == 3u);

    // Shrinking the budget to the root tier evicts every streamed page.
    REQUIRE(table.resize(3u, stride, &error));
    CHECK(table.stats().physical_slots == 1u);
    CHECK(table.stats().resident_pages == 1u);
    CHECK(table.resident(0u));
    CHECK(!table.resident(2u));
    CHECK(!table.resident(3u));
    CHECK(table.page_table()[2] == 0u);
    CHECK(table.page_table()[3] == 0u);

    // Growing the pool reassigns compact slots without changing the root.
    REQUIRE(table.resize(4u, static_cast<u64>(stride) * 4u, &error));
    CHECK(table.stats().physical_slots == 4u);
    CHECK(table.resolve_page(0u) == 0u);
    CHECK(table.page_table()[0] == 1u);
}

TEST_CASE(strata_pages_unmapped_falls_back_to_a_resident_ancestor) {
    const asset::StrataAsset asset = make_chain_asset();
    const u32 stride = asset.pages[0].page_stride;
    StrataPageTable table;
    std::string error;
    REQUIRE(table.configure(asset.pages, asset.clusters, 2u, stride, &error));
    CHECK(table.stats().physical_slots == 1u);

    REQUIRE(table.update(page_eye(3u), 1u) == 0u);
    for (u32 cluster = 0; cluster < asset.clusters.size(); ++cluster) {
        const u32 fallback = table.fallback_cluster(cluster);
        CHECK(fallback != kStrataPageUnmapped);
        CHECK(fallback < asset.clusters.size());
        CHECK(table.resident(asset.clusters[fallback].page));
    }
    CHECK(table.fallback_cluster(2u) == 0u);
    CHECK(table.fallback_cluster(4u) == 0u);
    CHECK(table.fallback_cluster(7u) == 1u);
    CHECK(table.stats().unmapped_clusters == 0u);
    CHECK(table.stats().fallback_clusters == 6u);

    // Stream page 1: the nearest ancestor of page 2/3 clusters becomes 2 or 3.
    REQUIRE(table.resize(2u, static_cast<u64>(stride) * 2u, &error));
    REQUIRE(table.update(page_eye(1u), 2u) == 1u);
    REQUIRE(table.mark_queued_resident_all(2u) == 1u);
    CHECK(table.resident(1u));
    CHECK(table.fallback_cluster(4u) == 2u);
    CHECK(table.fallback_cluster(6u) == 2u);
    CHECK(table.fallback_cluster(7u) == 3u);
    for (u32 cluster = 0; cluster < asset.clusters.size(); ++cluster) {
        CHECK(table.fallback_cluster(cluster) != kStrataPageUnmapped);
    }
}

TEST_CASE(strata_pages_page_table_hides_queued_pages_until_installed) {
    const asset::StrataAsset asset = make_chain_asset();
    const u32 stride = asset.pages[0].page_stride;
    StrataPageTable table;
    std::string error;
    REQUIRE(table.configure(asset.pages, asset.clusters, 4u, static_cast<u64>(stride) * 4u, &error));
    CHECK(table.stats().resident_pages == 1u);

    REQUIRE(table.update(page_eye(3u), 1u) == 3u);
    CHECK(table.stream_in().size() == 3u);
    // Queued pages own slots but are not shader-visible yet.
    for (u32 page = 1; page < asset.pages.size(); ++page) {
        CHECK(!table.resident(page));
        CHECK(table.page_table()[page] == 0u);
        CHECK(table.queued_slot(page) != kStrataPageSlotNone);
    }
    CHECK(table.pending_uploads() == 3u);

    CHECK(table.mark_resident(1u, 1u));
    CHECK(table.resident(1u));
    CHECK(table.page_table()[1] != 0u);
    CHECK(table.mark_resident(1u, 1u));
    CHECK(table.pending_uploads() == 2u);
}

TEST_CASE(strata_pages_configuration_rejects_an_undersized_root_tier) {
    const asset::StrataAsset asset = make_two_root_page_asset();
    const u32 stride = asset.pages[0].page_stride;
    StrataPageTable table;
    std::string error;
    CHECK(!table.configure(asset.pages, asset.clusters, 1u, stride, &error));
    CHECK(error.find("root") != std::string::npos);
    CHECK(!table.valid());
    REQUIRE(table.configure(asset.pages, asset.clusters, 2u, static_cast<u64>(stride) * 2u, &error));
    CHECK(table.stats().root_pages == 2u);
    CHECK(table.stats().resident_pages == 2u);
}

TEST_CASE(strata_pages_geometry_slots_share_the_residency_budget) {
    const asset::StrataAsset asset = make_chain_asset();
    const std::vector<asset::StrataGeometryPage> geometry = make_geometry_directory(asset, 512u);
    const u32 stride = asset.pages[0].page_stride;
    const u32 slot_cost = stride + 512u;

    StrataPageTable table;
    std::string error;
    // Three combined slots fit in the byte budget even though four are asked for.
    REQUIRE(
        table.configure(asset.pages, asset.clusters, geometry, 4u, static_cast<u64>(slot_cost) * 3u, &error));
    CHECK(table.has_geometry());
    CHECK(table.geometry_stride() == 512u);
    CHECK(table.slot_bytes() == slot_cost);
    CHECK(table.stats().geometry_stride == 512u);
    CHECK(table.stats().physical_slots == 3u);
    CHECK(table.stats().budget_bytes == static_cast<u64>(slot_cost) * 3u);
    CHECK(table.stats().resident_bytes == slot_cost); // root page only

    // Skin records live inside the blob, so they grow the same geometry stride
    // and the same combined slot cost. 8 vertices * 12 B = 96 B, 512 + 96
    // rounds up to a 768-byte stride.
    std::vector<asset::StrataGeometryPage> skinned_geometry = geometry;
    for (asset::StrataGeometryPage& page : skinned_geometry) {
        page.flags |= asset::kStrataGeometryFlagSkinned;
        page.data_bytes += page.vertex_count * asset::kStrataGeometrySkinStride;
    }
    StrataPageTable skinned_table;
    const u32 skinned_stride =
        (skinned_geometry.front().data_bytes + asset::kStrataGeometrySlotAlignment - 1u) &
        ~(asset::kStrataGeometrySlotAlignment - 1u);
    const u32 skinned_slot_cost = stride + skinned_stride;
    REQUIRE(skinned_table.configure(asset.pages, asset.clusters, skinned_geometry, 4u,
                                    static_cast<u64>(skinned_slot_cost) * asset.pages.size(),
                                    &error));
    CHECK(skinned_table.geometry_stride() == 768u);
    CHECK(skinned_table.slot_bytes() == skinned_slot_cost);
    CHECK(skinned_table.stats().resident_bytes == skinned_slot_cost);

    // The geometry directory must describe the same page tiling.
    std::vector<asset::StrataGeometryPage> broken = geometry;
    broken[1].first_cluster += 1u;
    StrataPageTable rejected;
    CHECK(!rejected.configure(asset.pages, asset.clusters, broken, 4u, static_cast<u64>(slot_cost) * 4u,
                              &error));

    // The root tier must fit in the combined cost, not just the cluster stride.
    StrataPageTable undersized;
    CHECK(!undersized.configure(asset.pages, asset.clusters, geometry, 4u, static_cast<u64>(stride + 1u),
                                &error));
    CHECK(!error.empty());

    // Growing after a shrink keeps geometry residency tied to the page slot.
    REQUIRE(table.update(page_eye(3u), 1u) == 2u);
    REQUIRE(table.mark_queued_resident_all(1u) == 2u);
    CHECK(table.stats().resident_pages == 3u);
    REQUIRE(table.resize(2u, static_cast<u64>(slot_cost) * 2u, &error));
    CHECK(table.stats().physical_slots == 2u);
    CHECK(table.stats().resident_bytes == static_cast<u64>(slot_cost) * 2u);
    for (u32 cluster = 0; cluster < asset.clusters.size(); ++cluster) {
        const u32 fallback = table.fallback_cluster(cluster);
        CHECK(fallback != kStrataPageUnmapped);
        CHECK(table.resident(asset.clusters[fallback].page));
    }
}

TEST_CASE(strata_cluster_table_key_is_content_addressed) {
    std::vector<asset::StrataCluster> table(4);
    for (u32 index = 0; index < table.size(); ++index) {
        table[index].first_index = index * 3u;
        table[index].index_count = 3u;
        table[index].level = index % 2u;
        table[index].center = {static_cast<f32>(index), 0.0f, 0.0f};
        table[index].radius = 0.5f + static_cast<f32>(index);
        table[index].child_offset = index;
        table[index].child_count = 1u;
        table[index].parent = index == 0u ? asset::kStrataNoParent : 0u;
    }
    const u64 key = strata_cluster_table_key(table);
    // Two independently built tables with equal content share one upload, which is the whole point:
    // the sample rebuilds a StrataAsset per draw item, so pointer equality would never fire.
    std::vector<asset::StrataCluster> copy = table;
    CHECK(strata_cluster_table_key(copy) == key);

    // A single field change must miss, otherwise two different meshes would silently share clusters.
    copy[2].first_index += 1u;
    CHECK(strata_cluster_table_key(copy) != key);
    copy = table;
    copy[1].radius += 0.25f;
    CHECK(strata_cluster_table_key(copy) != key);
    copy = table;
    copy[3].parent = 1u;
    CHECK(strata_cluster_table_key(copy) != key);
    copy = table;
    copy[0].center[2] = -1.0f;
    CHECK(strata_cluster_table_key(copy) != key);

    // Length is part of the key: a prefix is not the same table.
    CHECK(strata_cluster_table_key(std::span<const asset::StrataCluster>(table).first(3)) != key);

    // The hash ignores padding, so an otherwise identical table with different gap bytes still
    // shares. Rebuilding the vector from freshly zeroed storage exercises that path.
    std::vector<asset::StrataCluster> rebuilt(table.size());
    for (usize index = 0; index < table.size(); ++index) {
        asset::StrataCluster cluster{};
        cluster.first_index = table[index].first_index;
        cluster.index_count = table[index].index_count;
        cluster.level = table[index].level;
        cluster.page = table[index].page;
        cluster.center = table[index].center;
        cluster.radius = table[index].radius;
        cluster.error = table[index].error;
        cluster.cone_axis = table[index].cone_axis;
        cluster.cone_cutoff = table[index].cone_cutoff;
        cluster.child_offset = table[index].child_offset;
        cluster.child_count = table[index].child_count;
        cluster.parent = table[index].parent;
        cluster.bounds_min = table[index].bounds_min;
        cluster.bounds_max = table[index].bounds_max;
        cluster.vertex_count = table[index].vertex_count;
        cluster.material_index = table[index].material_index;
        rebuilt[index] = cluster;
    }
    CHECK(strata_cluster_table_key(rebuilt) == key);
}
