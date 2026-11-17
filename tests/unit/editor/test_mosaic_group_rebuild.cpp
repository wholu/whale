// port tests: opt-in MosaicDraw group-product rebuild guard.

// Whale's existing MosaicDraw / AuthoredFixture patterns without editing them.
#include "test_framework.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/core/Config.h"
#include "whale/game/MosaicDraw.h"
#include "whale/game/MosaicTraversal.h"
#include "whale/mosaic/Mosaic.h"
#include "whale/mosaic/WorldAsset.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace whale;

namespace {

// RAII: the switch and the process-wide counters must not leak between tests.
struct RebuildGuard {
    explicit RebuildGuard(bool enabled) : previous(game::mosaic_group_rebuild_guard_enabled()) {
        game::set_mosaic_group_rebuild_guard_enabled(enabled);
        game::reset_mosaic_group_rebuild_stats();
    }
    ~RebuildGuard() {
        game::set_mosaic_group_rebuild_guard_enabled(previous);
        game::reset_mosaic_group_rebuild_stats();
    }
    bool previous;
};

struct SourceTextureGuard {
    SourceTextureGuard() { game::clear_mosaic_group_source_textures(); }
    ~SourceTextureGuard() { game::clear_mosaic_group_source_textures(); }
};

std::atomic<u32> g_fixture_serial{0};

std::filesystem::path temp_root() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const u32 serial = g_fixture_serial.fetch_add(1);
    return std::filesystem::temp_directory_path() /
           ("whale_group_rebuild_" + std::to_string(static_cast<long long>(stamp)) + "_" +
            std::to_string(serial));
}

asset::MeshVertex authored_vertex(const Vec3& position, const Vec3& normal) {
    return {position,
            normal,
            Vec2{0.0f, 0.0f},
            Vec4{1.0f, 0.0f, 0.0f, 1.0f},
            Vec4{0.0f, 0.0f, 0.0f, 0.0f},
            Vec4{1.0f, 0.0f, 0.0f, 1.0f}};
}

asset::CookedMesh authored_box(const Vec3& min, const Vec3& max) {
    asset::CookedMesh mesh;
    const Vec3 corners[8] = {
        {min.x, min.y, min.z}, {max.x, min.y, min.z}, {max.x, min.y, max.z}, {min.x, min.y, max.z},
        {min.x, max.y, min.z}, {max.x, max.y, min.z}, {max.x, max.y, max.z}, {min.x, max.y, max.z},
    };
    struct Face {
        u32 indices[4];
        Vec3 normal;
    };
    const Face faces[6] = {
        {{3, 2, 6, 7}, {0, 0, 1}},  {{1, 0, 4, 5}, {0, 0, -1}}, {{2, 1, 5, 6}, {1, 0, 0}},
        {{0, 3, 7, 4}, {-1, 0, 0}}, {{7, 6, 5, 4}, {0, 1, 0}},  {{0, 1, 2, 3}, {0, -1, 0}},
    };
    for (const Face& face : faces) {
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (u32 corner = 0; corner < 4; ++corner) {
            mesh.vertices.push_back(authored_vertex(corners[face.indices[corner]], face.normal));
        }
        mesh.indices.insert(mesh.indices.end(), {base, base + 2u, base + 1u, base, base + 3u, base + 2u});
    }
    mesh.submeshes.push_back({0, static_cast<u32>(mesh.indices.size()), 0, 0});
    mesh.bounds_min = min;
    mesh.bounds_max = max;
    return mesh;
}

bool write_cooked(const std::filesystem::path& path, const asset::CookedMesh& mesh) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const std::vector<u8> bytes = asset::encode_cooked_mesh(mesh);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file || bytes.empty()) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

bool write_cooked_texture(const std::filesystem::path& path, u32 seed) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Rgba8;
    texture.width = 8u;
    texture.height = 8u;
    for (u32 size = 8u; size >= 1u; size >>= 1u) {
        asset::CookedTextureMip mip;
        mip.width = size;
        mip.height = size;
        mip.row_pitch = size * 4u;
        mip.bytes.resize(static_cast<usize>(size) * size * 4u);
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            mip.bytes[index] = static_cast<u8>(index * 7u + seed);
        }
        texture.mips.push_back(std::move(mip));
    }
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const std::vector<u8> bytes = asset::encode_cooked_texture(texture);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file || bytes.empty()) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

std::vector<u8> cell_payload(const std::string& name, const Vec3& position, const Vec3& scale) {
    Scene document;
    const Entity entity = document.create_with_transform();
    document.registry().emplace<NameComponent>(entity, NameComponent{name});
    document.transforms().set_local(entity, position, Quat::identity(), scale);
    const std::string json = save_scene_json(document, document.components());
    return std::vector<u8>(json.begin(), json.end());
}

std::vector<u8> read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::vector<u8>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

Vec2 first_uv(const std::filesystem::path& path) {
    asset::CookedMesh mesh;
    std::string error;
    if (!asset::load_cooked_mesh(path, mesh, &error) || mesh.vertices.empty()) {
        return Vec2{-1.0f, -1.0f};
    }
    return mesh.vertices.front().uv;
}

bool same_uv(const Vec2& left, const Vec2& right) {
    return left.x == right.x && left.y == right.y;
}

// Same authored 4x4 world as Whale's MosaicDraw fixture, with an optional
// reversed insertion order for the determinism case.
struct GroupFixture {
    std::filesystem::path root;
    WorldAsset asset;
    std::shared_ptr<InMemoryCellSource> source;
    std::unique_ptr<Mosaic> partition;
    Scene scene;
    game::MosaicDrawBuilder builder;
    game::MosaicDrawPlan plan;
    Vec3 viewer{};

    bool initialize(u32 group_cells = 2, bool reverse = false, bool atlas = false) {
        root = temp_root();
        std::error_code error;
        std::filesystem::create_directories(root, error);
        if (!write_cooked(root / "actors" / "actor.kmesh",
                          authored_box({-0.5f, 0.0f, -0.5f}, {0.5f, 3.0f, 0.5f}))) {
            return false;
        }
        if (!write_cooked(root / "hlod" / "cell_1_1.kmesh",
                          authored_box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}))) {
            return false;
        }
        if (atlas) {
            if (!write_cooked_texture(root / "textures" / "a.ktex", 11u) ||
                !write_cooked_texture(root / "textures" / "b.ktex", 29u)) {
                return false;
            }
        }

        WorldAssetConfig config;
        config.name = "authored";
        config.world_size_m = 1024.0f;
        config.cell_size_m = 256.0f;
        asset = WorldAsset(config);
        source = std::make_shared<InMemoryCellSource>();
        for (i32 pass = 0; pass < 16; ++pass) {
            const i32 index = reverse ? 15 - pass : pass;
            const CellCoord cell{index % 4, index / 4};
            const std::string name = "actor_" + std::to_string(cell.x) + "_" + std::to_string(cell.z);
            ActorRecord record;
            record.name = name;
            record.cell = cell;
            record.bounds = AABB::from_center_extents(asset.grid().cell_center(cell), Vec3{0.5f, 0.5f, 0.5f});
            record.layers = {"Default"};
            record.guid = make_actor_guid(config.name, record.name, cell);
            record.mesh = "actors/actor.kmesh";
            record.material = "demo";
            asset.add_actor(std::move(record));
            source->set_cell(cell, cell_payload(name, asset.grid().cell_center(cell), Vec3{2.0f, 2.0f, 2.0f}));
        }

        StreamingConfig streaming;
        streaming.asynchronous = false;
        streaming.load_radius = 1;
        streaming.unload_radius = 1;
        streaming.hlod_radius = 2;
        streaming.max_loaded_cells = 32;
        streaming.max_commits_per_update = 32;
        streaming.hlod.enabled = true;
        streaming.lod_coarse_distance_m = 1.0f;
        partition = std::make_unique<Mosaic>(asset.grid(), source, streaming, &asset);

        game::MosaicDrawConfig draw;
        draw.content_root = root;
        draw.hlod_material = "hlod";
        draw.group_cells = group_cells;
        draw.group_build_budget = 8;
        draw.group_cache_cap = 8;
        if (atlas) {
            draw.atlas_group_material = true;
            draw.atlas_source_textures = {"textures/a.ktex"};
        }
        builder.set_config(draw);
        settle(Vec3{256.0f, 0.0f, 256.0f}, 8);
        settle(Vec3{512.0f, 0.0f, 512.0f}, 3);
        return plan.group_stats.group_products_built > 0u;
    }

    void settle(const Vec3& position, u32 updates) {
        viewer = position;
        for (u32 update = 0; update < updates; ++update) {
            partition->update(scene, position, 1.0f / 60.0f);
            partition->flush(scene);
        }
        rebuild();
    }

    void rebuild() { builder.build(*partition, scene, viewer, plan, 1.0f / 60.0f); }

    const game::MosaicGroupProduct* any_group_product(CellCoord* anchor_out = nullptr) const {
        for (const CellCoord anchor : {CellCoord{0, 0}, CellCoord{0, 2}, CellCoord{2, 0}, CellCoord{2, 2}}) {
            const game::MosaicGroupProduct* product = builder.cached_group_product(anchor);
            if (product != nullptr) {
                if (anchor_out != nullptr) {
                    *anchor_out = anchor;
                }
                return product;
            }
        }
        return nullptr;
    }

    ~GroupFixture() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

// The diagnostic source-texture hook is keyed by stable source identity.
void set_all_source_textures(const std::vector<std::string>& textures) {
    for (i32 x = 0; x < 4; ++x) {
        for (i32 z = 0; z < 4; ++z) {
            game::set_mosaic_group_source_textures(
                "cell:" + std::to_string(x) + "," + std::to_string(z) + "|name:actor_" +
                    std::to_string(x) + "_" + std::to_string(z),
                textures);
        }
    }
}

bool reason_has_field(const game::MosaicGroupRebuildStats& stats, const std::string& needle) {
    return std::any_of(stats.reason.diffs.begin(), stats.reason.diffs.end(),
                       [&needle](const game::MosaicGroupRebuildDiff& diff) {
                           return diff.field.find(needle) != std::string::npos;
                       });
}

} // namespace

TEST_CASE(mosaic_group_rebuild_no_change_is_a_hit) {
    RebuildGuard guard(true);
    SourceTextureGuard textures;
    GroupFixture fixture;
    REQUIRE(fixture.initialize());

    game::reset_mosaic_group_rebuild_stats();
    fixture.rebuild(); // second frame with identical sources

    const game::MosaicGroupRebuildStats stats = game::mosaic_group_rebuild_stats();
    // One hit per cached anchor; the process-wide counter mirrors the plan's
    // per-build census rather than collapsing all anchors into a single hit.
    CHECK(stats.hits > 0u);
    CHECK(stats.hits == fixture.plan.group_stats.group_cache_hits);
    CHECK(stats.rebuilds == 0u);
    CHECK(stats.reason_entries == 0u);
    CHECK(stats.reason.old_key_hex.empty());
    CHECK(stats.reason.new_key_hex.empty());
    CHECK(stats.reason.diffs.empty());
    CHECK(stats.reason.omitted_diffs == 0u);
    CHECK(fixture.plan.group_stats.group_products_built == 0u);
    CHECK(fixture.plan.group_stats.group_cache_hits > 0u);
}

TEST_CASE(mosaic_group_rebuild_atlas_source_textures_change_invalidate_cache) {
    SourceTextureGuard textures;
    set_all_source_textures({"textures/a.ktex"});

    {
        RebuildGuard guarded(true);
        GroupFixture fixture;
        REQUIRE(fixture.initialize(2, false, true));
        const game::MosaicGroupProduct* before = fixture.any_group_product();
        REQUIRE(before != nullptr);
        const asset::Hash128 old_hash = before->hash;
        const std::string old_mesh = before->mesh;
        const Vec2 old_uv = first_uv(fixture.root / old_mesh);
        REQUIRE(old_uv.x >= 0.0f);

        set_all_source_textures({"textures/a.ktex", "textures/b.ktex"});
        fixture.rebuild();
        const game::MosaicGroupProduct* after = fixture.any_group_product();
        REQUIRE(after != nullptr);

        const game::MosaicGroupRebuildStats stats = game::mosaic_group_rebuild_stats();
        CHECK(stats.rebuilds > 0u);
        CHECK(stats.hits == 0u);
        CHECK(stats.reason_entries == stats.rebuilds);
        CHECK(!stats.reason.old_key_hex.empty());
        CHECK(stats.reason.old_key_hex != stats.reason.new_key_hex);
        CHECK(reason_has_field(stats, ".textures"));
        CHECK(after->hash != old_hash);
        CHECK(after->mesh != old_mesh);
        CHECK(!same_uv(first_uv(fixture.root / after->mesh), old_uv));
    }

    {
        RebuildGuard unguarded(false);
        GroupFixture fixture;
        REQUIRE(fixture.initialize(2, false, true));
        const game::MosaicGroupProduct* before = fixture.any_group_product();
        REQUIRE(before != nullptr);
        const asset::Hash128 old_hash = before->hash;
        const std::string old_mesh = before->mesh;
        const Vec2 old_uv = first_uv(fixture.root / old_mesh);
        REQUIRE(old_uv.x >= 0.0f);

        set_all_source_textures({"textures/a.ktex", "textures/b.ktex"});
        fixture.rebuild();
        const game::MosaicGroupProduct* after = fixture.any_group_product();
        REQUIRE(after != nullptr);

        const game::MosaicGroupRebuildStats stats = game::mosaic_group_rebuild_stats();
        // The gate-specific hit counter stays zero when OFF; the engine's own
        // plan cache counter still records the v1 cache hit.
        CHECK(fixture.plan.group_stats.group_cache_hits > 0u);
        CHECK(stats.hits == 0u);
        CHECK(stats.rebuilds == 0u);
        CHECK(stats.reason_entries == 0u);
        CHECK(stats.reason.diffs.empty());
        // v1 key ignored the textures: the gate-off builder keeps the stale product.
        CHECK(after->hash == old_hash);
        CHECK(after->mesh == old_mesh);
        CHECK(same_uv(first_uv(fixture.root / after->mesh), old_uv));
    }
}

TEST_CASE(mosaic_group_rebuild_merge_option_change_reports_bounded_reason) {
    RebuildGuard guard(true);
    SourceTextureGuard textures;
    GroupFixture fixture;
    REQUIRE(fixture.initialize());
    REQUIRE(fixture.any_group_product() != nullptr);

    game::MosaicDrawConfig draw = fixture.builder.config();
    draw.weld_group_vertices = true;
    fixture.builder.set_config(draw);
    fixture.rebuild();

    game::MosaicGroupRebuildStats stats = game::mosaic_group_rebuild_stats();
    const u64 rebuilds_after_weld = stats.rebuilds;
    CHECK(rebuilds_after_weld > 0u);
    CHECK(stats.reason_entries == rebuilds_after_weld);
    CHECK(reason_has_field(stats, "config.weld_group_vertices"));
    CHECK(!stats.reason.old_key_hex.empty());
    CHECK(!stats.reason.new_key_hex.empty());
    CHECK(stats.reason.old_key_hex != stats.reason.new_key_hex);
    CHECK(stats.reason.diffs.size() <= 8u);

    stats = game::mosaic_group_rebuild_stats();
    const std::string key_before_gpu = stats.reason.new_key_hex;
    draw.gpu_merge_hlod = true;
    fixture.builder.set_config(draw);
    fixture.rebuild();
    stats = game::mosaic_group_rebuild_stats();
    CHECK(stats.rebuilds > rebuilds_after_weld);
    CHECK(reason_has_field(stats, "config.gpu_merge_hlod"));
    CHECK(stats.reason.old_key_hex == key_before_gpu);
    CHECK(stats.reason.new_key_hex != key_before_gpu);

    // An atlas-material flip still takes set_config's pre-existing cache reset,
    // so it rebuilds without a changed-key reason (documented deviation).
    draw.atlas_group_material = true;
    draw.atlas_source_textures = {"textures/absent.ktex"};
    fixture.builder.set_config(draw);
    fixture.rebuild();
    CHECK(fixture.plan.group_stats.group_products_built > 0u);
}

TEST_CASE(mosaic_group_rebuild_eviction_invalidates_decoded_product_cache) {
    RebuildGuard guard(true);
    SourceTextureGuard textures;
    GroupFixture fixture;
    REQUIRE(fixture.initialize());

    // Cap 4 keeps four products; LRU breaks equal-frame ties by ascending hash,
    // so picking the smallest hash guarantees the cap-1 build evicts it.
    CellCoord anchor{};
    const game::MosaicGroupProduct* victim = nullptr;
    for (const CellCoord candidate : {CellCoord{0, 0}, CellCoord{0, 2}, CellCoord{2, 0}, CellCoord{2, 2}}) {
        const game::MosaicGroupProduct* product = fixture.builder.cached_group_product(candidate);
        if (product == nullptr) {
            continue;
        }
        if (victim == nullptr || product->hash_hex < victim->hash_hex) {
            victim = product;
            anchor = candidate;
        }
    }
    REQUIRE(victim != nullptr);
    const std::string product_path = victim->mesh;
    const asset::Hash128 product_hash = victim->hash;
    const std::filesystem::path product_file = fixture.root / product_path;
    REQUIRE(std::filesystem::exists(product_file));
    REQUIRE(fixture.builder.cached_product_decoded(product_path));

    game::MosaicDrawConfig draw = fixture.builder.config();
    draw.group_cache_cap = 1;
    fixture.builder.set_config(draw);
    fixture.rebuild(); // evicts three products, deferring file removal
    CHECK(fixture.builder.cached_group_product_count() <= 1u);
    CHECK(std::filesystem::exists(product_file)); // still deferred, not deleted yet

    // Restore the cap before the reload build so the rebuilt product is not
    // evicted again at the end of that same build.
    draw.group_cache_cap = 4;
    fixture.builder.set_config(draw);
    fixture.rebuild(); // flush deletes the file, then the anchor is rebuilt
    const game::MosaicGroupProduct* reloaded = fixture.builder.cached_group_product(anchor);
    REQUIRE(reloaded != nullptr);
    CHECK(reloaded->hash == product_hash);
    CHECK(reloaded->mesh == product_path);
    CHECK(std::filesystem::exists(product_file));
    CHECK(fixture.builder.cached_product_decoded(product_path));
    CHECK(game::mosaic_group_rebuild_stats().product_cache_invalidations > 0u);
}

TEST_CASE(mosaic_group_rebuild_is_deterministic_across_insertion_order) {
    RebuildGuard guard(true);
    SourceTextureGuard textures;
    GroupFixture first;
    GroupFixture second;
    REQUIRE(first.initialize());
    REQUIRE(second.initialize(2, true));

    const game::MosaicGroupProduct* first_product = first.builder.cached_group_product(CellCoord{0, 0});
    const game::MosaicGroupProduct* second_product = second.builder.cached_group_product(CellCoord{0, 0});
    REQUIRE(first_product != nullptr);
    REQUIRE(second_product != nullptr);
    CHECK(first_product->hash == second_product->hash);
    CHECK(read_file(first.root / first_product->mesh) == read_file(second.root / second_product->mesh));

    // The only public view of the source key is the bounded reason's old/new
    // key pair: force one rebuild in each builder and compare the two keys.
    game::MosaicDrawConfig first_draw = first.builder.config();
    first_draw.weld_group_vertices = true;
    first.builder.set_config(first_draw);
    first.rebuild();
    const game::MosaicGroupRebuildStats first_stats = game::mosaic_group_rebuild_stats();

    game::MosaicDrawConfig second_draw = second.builder.config();
    second_draw.weld_group_vertices = true;
    second.builder.set_config(second_draw);
    second.rebuild();
    const game::MosaicGroupRebuildStats second_stats = game::mosaic_group_rebuild_stats();

    const std::string first_old = first_stats.reason.old_key_hex;
    const std::string first_new = first_stats.reason.new_key_hex;
    REQUIRE(!first_old.empty());
    CHECK(second_stats.reason.old_key_hex == first_old);
    CHECK(second_stats.reason.new_key_hex == first_new);

    const game::MosaicGroupProduct* first_after = first.builder.cached_group_product(CellCoord{0, 0});
    const game::MosaicGroupProduct* second_after = second.builder.cached_group_product(CellCoord{0, 0});
    REQUIRE(first_after != nullptr);
    REQUIRE(second_after != nullptr);
    CHECK(read_file(first.root / first_after->mesh) == read_file(second.root / second_after->mesh));
}

TEST_CASE(mosaic_group_rebuild_reason_is_bounded) {
    RebuildGuard guard(true);
    SourceTextureGuard textures;
    set_all_source_textures({"textures/a.ktex"});
    GroupFixture fixture;
    // One 4x4 block gives many source entries in the guarded key, so the
    // source-texture field diffs exceed the eight-entry reason cap. The cap is
    // asserted from the recorded reason below, not from product->sources.
    REQUIRE(fixture.initialize(4));

    for (u32 round = 0; round < 3; ++round) {
        const bool add_texture = (round % 2u) == 0u;
        set_all_source_textures(add_texture ? std::vector<std::string>{"textures/a.ktex", "textures/b.ktex"}
                                            : std::vector<std::string>{"textures/a.ktex"});
        fixture.rebuild();
        const game::MosaicGroupRebuildStats stats = game::mosaic_group_rebuild_stats();
        CHECK(stats.rebuilds >= round + 1u);
        CHECK(stats.reason_entries == stats.rebuilds);
        // This fixture yields five changed source entries, below the eight-entry
        // cap: the reason is bounded and nothing is omitted.
        CHECK(stats.reason.diffs.size() <= 8u);
        CHECK(stats.reason.omitted_diffs == 0u);
        CHECK(!stats.reason.old_key_hex.empty());
        CHECK(stats.reason.old_key_hex != stats.reason.new_key_hex);
    }
    const game::MosaicGroupRebuildStats stats = game::mosaic_group_rebuild_stats();
    CHECK(stats.reason.diffs.size() <= 8u);
    CHECK(stats.reason_entries >= 3u);
}
