#include "whale/asset/AssetTable.h"
#include "whale/asset/MeshAsset.h"

#include "test_framework.h"

using namespace whale;
using namespace whale::asset;

namespace {

struct Holder {
    MeshAsset a{AssetId{1u, 1u}, "mesh"};
    MeshAsset b{AssetId{2u, 2u}, "mesh"};
};

} // namespace

TEST_CASE(asset_table_resolves_and_tracks_revisions) {
    Holder holder;
    AssetTable<MeshAsset> table;
    REQUIRE(table.empty());
    REQUIRE(table.find(AssetId{1u, 1u}) == nullptr);
    REQUIRE(table.revision(AssetId{1u, 1u}) == 0u);

    const u32 first = table.set(AssetId{1u, 1u}, &holder.a);
    REQUIRE(first == 1u);
    REQUIRE(table.find(AssetId{1u, 1u}) == &holder.a);
    REQUIRE(table.size() == 1u);

    // Re-setting the same pointer still bumps: a reload can rebuild in place.
    const u32 second = table.set(AssetId{1u, 1u}, &holder.a);
    REQUIRE(second == 2u);
    REQUIRE(table.size() == 1u);
    REQUIRE(table.revision(AssetId{1u, 1u}) == 2u);
}

TEST_CASE(asset_table_null_removes_entry) {
    Holder holder;
    AssetTable<MeshAsset> table;
    (void)table.set(AssetId{1u, 1u}, &holder.a);
    REQUIRE(table.contains(AssetId{1u, 1u}));
    // A null set must remove, not store a null: find() returning nullptr and a stale pointer must be the
    // same answer.
    REQUIRE(table.set(AssetId{1u, 1u}, nullptr) == 0u);
    REQUIRE(!table.contains(AssetId{1u, 1u}));
    REQUIRE(table.find(AssetId{1u, 1u}) == nullptr);
    REQUIRE(table.revision(AssetId{1u, 1u}) == 0u);
}

TEST_CASE(asset_table_replace_keeps_one_entry_per_id) {
    Holder holder;
    AssetTable<MeshAsset> table;
    (void)table.set(AssetId{1u, 1u}, &holder.a);
    (void)table.set(AssetId{1u, 1u}, &holder.b);
    REQUIRE(table.size() == 1u);
    REQUIRE(table.find(AssetId{1u, 1u}) == &holder.b);
    table.erase(AssetId{1u, 1u});
    REQUIRE(table.empty());
}

TEST_CASE(asset_table_reports_only_usable_entries_sorted) {
    Holder holder;
    AssetTable<MeshAsset> table;
    (void)table.set(AssetId{3u, 0u}, &holder.a);
    (void)table.set(AssetId{1u, 5u}, &holder.b);
    REQUIRE(table.usable_ids().empty());
    REQUIRE(table.measured_bytes() == 0u);

    holder.a.mark_loaded(100u);
    holder.b.mark_loaded(250u);
    const std::vector<AssetId> ids = table.usable_ids();
    REQUIRE(ids.size() == 2u);
    // Ordered by hi then lo, so a cook or a log is reproducible.
    REQUIRE(ids[0].hi == 1u);
    REQUIRE(ids[1].hi == 3u);
    REQUIRE(table.measured_bytes() == 350u);

    table.clear();
    REQUIRE(table.empty());
    REQUIRE(table.measured_bytes() == 0u);
}
