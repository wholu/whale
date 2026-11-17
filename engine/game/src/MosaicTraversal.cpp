#include "whale/game/MosaicTraversal.h"

#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/core/Log.h"
#include "whale/mosaic/WorldAsset.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <numeric>
#include <system_error>
#include <utility>
#include <vector>

namespace whale::game {

namespace {

[[nodiscard]] std::vector<u8> scene_payload(Scene& scene) {
    const std::string json = save_scene_json(scene, scene.components());
    return std::vector<u8>(json.begin(), json.end());
}

// ---------------------------------------------------------------------------
// Deterministic demo cooked products
// ---------------------------------------------------------------------------

[[nodiscard]] asset::MeshVertex demo_vertex(const Vec3& position, const Vec3& normal,
                                            const Vec2& uv) {
    return {position, normal, uv, Vec4{1.0f, 0.0f, 0.0f, 1.0f}, Vec4{0.0f, 0.0f, 0.0f, 0.0f},
            Vec4{1.0f, 0.0f, 0.0f, 0.0f}};
}

// Corners are counter-clockwise when viewed from outside. The instanced PBR
// pipeline treats clockwise triangles as front-facing, matching the built-in
// box mesh, so both triangles are emitted clockwise.
void demo_quad(asset::CookedMesh& mesh, const Vec3& a, const Vec3& b, const Vec3& c,
               const Vec3& d) {
    Vec3 normal = cross(b - a, d - a);
    const f32 length = std::sqrt(dot(normal, normal));
    normal = length > 1.0e-6f ? normal * (1.0f / length) : Vec3::unit_y();
    const u32 base = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.push_back(demo_vertex(a, normal, Vec2{0.0f, 0.0f}));
    mesh.vertices.push_back(demo_vertex(b, normal, Vec2{1.0f, 0.0f}));
    mesh.vertices.push_back(demo_vertex(c, normal, Vec2{1.0f, 1.0f}));
    mesh.vertices.push_back(demo_vertex(d, normal, Vec2{0.0f, 1.0f}));
    mesh.indices.insert(mesh.indices.end(),
                        {base, base + 2u, base + 1u, base, base + 3u, base + 2u});
}

void demo_triangle(asset::CookedMesh& mesh, const Vec3& a, const Vec3& b, const Vec3& c) {
    Vec3 normal = cross(b - a, c - a);
    const f32 length = std::sqrt(dot(normal, normal));
    normal = length > 1.0e-6f ? normal * (1.0f / length) : Vec3::unit_y();
    const u32 base = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.push_back(demo_vertex(a, normal, Vec2{0.0f, 0.0f}));
    mesh.vertices.push_back(demo_vertex(b, normal, Vec2{1.0f, 0.0f}));
    mesh.vertices.push_back(demo_vertex(c, normal, Vec2{0.5f, 1.0f}));
    mesh.indices.insert(mesh.indices.end(), {base, base + 2u, base + 1u});
}

void finish_demo_mesh(asset::CookedMesh& mesh, bool hlod) {
    mesh.submeshes.push_back(
        {0, static_cast<u32>(mesh.indices.size()), 0, 0});
    mesh.bounds_min = mesh.vertices.front().position;
    mesh.bounds_max = mesh.vertices.front().position;
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        mesh.bounds_min.x = std::min(mesh.bounds_min.x, vertex.position.x);
        mesh.bounds_min.y = std::min(mesh.bounds_min.y, vertex.position.y);
        mesh.bounds_min.z = std::min(mesh.bounds_min.z, vertex.position.z);
        mesh.bounds_max.x = std::max(mesh.bounds_max.x, vertex.position.x);
        mesh.bounds_max.y = std::max(mesh.bounds_max.y, vertex.position.y);
        mesh.bounds_max.z = std::max(mesh.bounds_max.z, vertex.position.z);
    }
    if (hlod) {
        mesh.flags |= asset::kCookedMeshFlagsHlodProxy;
    }
}

// Authored demo actor: a 6 m tapered obelisk based on y = 0. It is visibly
// distinct from the 1 m fallback box at the capture's 200-600 m view distance.
[[nodiscard]] asset::CookedMesh demo_actor_mesh() {
    asset::CookedMesh mesh;
    constexpr f32 kBase = 0.72f;
    constexpr f32 kTop = 0.42f;
    constexpr f32 kShaft = 8.0f;
    constexpr f32 kApex = 10.0f;
    const Vec3 b0{-kBase, 0.0f, -kBase};
    const Vec3 b1{kBase, 0.0f, -kBase};
    const Vec3 b2{kBase, 0.0f, kBase};
    const Vec3 b3{-kBase, 0.0f, kBase};
    const Vec3 t0{-kTop, kShaft, -kTop};
    const Vec3 t1{kTop, kShaft, -kTop};
    const Vec3 t2{kTop, kShaft, kTop};
    const Vec3 t3{-kTop, kShaft, kTop};
    const Vec3 apex{0.0f, kApex, 0.0f};

    demo_quad(mesh, b3, b2, t2, t3); // +Z
    demo_quad(mesh, b1, b0, t0, t1); // -Z
    demo_quad(mesh, b2, b1, t1, t2); // +X
    demo_quad(mesh, b0, b3, t3, t0); // -X
    demo_triangle(mesh, t3, t2, apex);
    demo_triangle(mesh, t1, t0, apex);
    demo_triangle(mesh, t2, t1, apex);
    demo_triangle(mesh, t0, t3, apex);
    demo_quad(mesh, b0, b1, b2, b3); // bottom
    finish_demo_mesh(mesh, false);
    return mesh;
}

// Authored demo HLOD proxy: a cell-local frustum spanning a unit box around
// the origin. The draw builder scales it to the cached content footprint.
[[nodiscard]] asset::CookedMesh demo_hlod_mesh() {
    asset::CookedMesh mesh;
    constexpr f32 kBottom = 0.5f;
    constexpr f32 kTop = 0.32f;
    const Vec3 b0{-kBottom, -0.5f, -kBottom};
    const Vec3 b1{kBottom, -0.5f, -kBottom};
    const Vec3 b2{kBottom, -0.5f, kBottom};
    const Vec3 b3{-kBottom, -0.5f, kBottom};
    const Vec3 t0{-kTop, 0.5f, -kTop};
    const Vec3 t1{kTop, 0.5f, -kTop};
    const Vec3 t2{kTop, 0.5f, kTop};
    const Vec3 t3{-kTop, 0.5f, kTop};

    demo_quad(mesh, b3, b2, t2, t3); // +Z
    demo_quad(mesh, b1, b0, t0, t1); // -Z
    demo_quad(mesh, b2, b1, t1, t2); // +X
    demo_quad(mesh, b0, b3, t3, t0); // -X
    demo_quad(mesh, t0, t3, t2, t1); // +Y
    demo_quad(mesh, b0, b1, b2, b3); // -Y
    finish_demo_mesh(mesh, true);
    return mesh;
}

// Two by two RGB checker so a cooked material is visibly distinct from the
// flat layer tint even at a distance.
[[nodiscard]] asset::CookedTexture demo_texture(const std::array<std::array<u8, 4>, 4>& colors) {
    asset::CookedTexture texture;
    texture.flags = asset::kTextureFlagSrgb;
    texture.format = asset::TextureFormat::Rgba8;
    texture.width = 2;
    texture.height = 2;
    texture.alpha_mode = asset::TextureAlphaMode::Opaque;

    asset::CookedTextureMip mip0;
    mip0.width = 2;
    mip0.height = 2;
    mip0.row_pitch = 8;
    mip0.bytes.reserve(16);
    for (const std::array<u8, 4>& color : colors) {
        mip0.bytes.insert(mip0.bytes.end(), color.begin(), color.end());
    }
    texture.mips.push_back(std::move(mip0));

    asset::CookedTextureMip mip1;
    mip1.width = 1;
    mip1.height = 1;
    mip1.row_pitch = 4;
    for (u32 channel = 0; channel < 4; ++channel) {
        u32 sum = 0;
        for (const std::array<u8, 4>& color : colors) {
            sum += color[channel];
        }
        mip1.bytes.push_back(static_cast<u8>(sum / 4u));
    }
    texture.mips.push_back(std::move(mip1));
    return texture;
}

[[nodiscard]] bool write_bytes(const std::filesystem::path& path, std::span<const u8> bytes,
                               std::string* error) {
    std::error_code directory_error;
    std::filesystem::create_directories(path.parent_path(), directory_error);
    if (directory_error) {
        if (error != nullptr) {
            *error = "could not create " + path.parent_path().string();
        }
        return false;
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "could not open " + path.string();
        }
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        if (error != nullptr) {
            *error = "could not write " + path.string();
        }
        return false;
    }
    return true;
}

[[nodiscard]] bool write_encoded_mesh(const std::filesystem::path& path,
                                      const asset::CookedMesh& mesh, std::string* error) {
    const std::vector<u8> bytes = asset::encode_cooked_mesh(mesh);
    if (bytes.empty()) {
        if (error != nullptr) {
            *error = "could not encode " + path.string();
        }
        return false;
    }
    return write_bytes(path, bytes, error);
}

[[nodiscard]] bool write_demo_cooked_content(const std::filesystem::path& root,
                                             const CellGrid& grid, std::string* error) {
    if (!write_encoded_mesh(root / "actors" / "demo_actor.kmesh", demo_actor_mesh(), error)) {
        return false;
    }
    // One shared proxy mesh; the per-cell footprint transform places it. A
    // content set that needs distinct geometry writes hlod/cell_<x>_<z>.kmesh
    // instead and the builder prefers it.
    if (!write_encoded_mesh(root / "hlod" / "proxy.kmesh", demo_hlod_mesh(), error)) {
        return false;
    }
    (void)grid;

    const asset::CookedTexture actor_material = demo_texture(
        {std::array<u8, 4>{236, 176, 86, 255}, std::array<u8, 4>{132, 198, 224, 255},
         std::array<u8, 4>{208, 216, 148, 255}, std::array<u8, 4>{192, 128, 96, 255}});
    const std::vector<u8> actor_bytes = asset::encode_cooked_texture(actor_material, error);
    if (actor_bytes.empty() || !write_bytes(root / "materials" / "demo.ktex", actor_bytes, error)) {
        return false;
    }
    const asset::CookedTexture hlod_material = demo_texture(
        {std::array<u8, 4>{148, 168, 194, 255}, std::array<u8, 4>{122, 146, 176, 255},
         std::array<u8, 4>{164, 180, 202, 255}, std::array<u8, 4>{108, 128, 154, 255}});
    const std::vector<u8> hlod_bytes = asset::encode_cooked_texture(hlod_material, error);
    if (hlod_bytes.empty() || !write_bytes(root / "materials" / "hlod.ktex", hlod_bytes, error)) {
        return false;
    }
    return true;
}

[[nodiscard]] std::filesystem::path resolve_content_directory(
    const std::filesystem::path& configured, const std::filesystem::path& world_directory) {
    if (!configured.empty()) {
        return configured;
    }
    if (!world_directory.empty()) {
        return world_directory / "cooked";
    }
    return {};
}

} // namespace

MosaicSession::MosaicSession() = default;
MosaicSession::~MosaicSession() = default;

bool MosaicSession::initialize(const MosaicTraversalConfig& config, std::string* error) {
    asset_ = std::make_shared<WorldAsset>();
    source_.reset();
    partition_.reset();
    sources_.clear();
    content_directory_ = resolve_content_directory(config.content_directory,
                                                   config.world_directory);
    using_files_ = false;
    generated_ = false;
    have_sample_ = false;
    last_position_ = Vec3::zero();
    source_position_ = Vec3::zero();
    source_velocity_ = Vec3::zero();
    mode_ = "memory";

    const std::filesystem::path manifest = config.world_directory / "world.whaleworld";
    if (!config.world_directory.empty() && std::filesystem::exists(manifest) &&
        !config.persist_demo) {
        if (!asset_->load(manifest, error)) {
            return false;
        }
        source_ = std::make_shared<ActorFileCellSource>(config.world_directory, *asset_);
        using_files_ = true;
        mode_ = "ofpa";
    } else {
        WorldAssetConfig asset_config;
        asset_config.name = "world";
        asset_config.world_size_m =
            config.world_size_m > 0.0f ? config.world_size_m : 16384.0f;
        asset_config.cell_size_m = config.cell_size_m > 0.0f ? config.cell_size_m : 256.0f;
        *asset_ = WorldAsset::create_demo(
            asset_config, std::max(1u, config.demo_actors_per_cell), 0x5eed1234u);
        if (config.demo_cooked_content) {
            if (content_directory_.empty()) {
                if (error != nullptr) {
                    *error = "demo cooked content needs a world or content directory";
                }
                return false;
            }
            if (!write_demo_cooked_content(content_directory_, asset_->grid(), error)) {
                return false;
            }
            // Rebuild the deterministic table with the authored references so
            // a persisted manifest and the in-memory demo agree.
            *asset_ = WorldAsset::create_demo(
                asset_config, std::max(1u, config.demo_actors_per_cell), 0x5eed1234u,
                "actors/demo_actor.kmesh", "demo");
        }
        generated_ = true;

        if (config.persist_demo && !config.world_directory.empty()) {
            const usize written =
                ActorFileCellSource::write_demo_world(config.world_directory, *asset_, error);
            if (written != asset_->actor_count()) {
                if (error != nullptr && error->empty()) {
                    *error = "demo world was only partially written";
                }
                return false;
            }
            source_ = std::make_shared<ActorFileCellSource>(config.world_directory, *asset_);
            using_files_ = true;
            mode_ = "ofpa";
        } else {
            auto memory = std::make_shared<InMemoryCellSource>();
            std::map<CellCoord, std::vector<const ActorRecord*>> by_cell;
            for (const ActorRecord& actor : asset_->actors()) {
                by_cell[actor.cell].push_back(&actor);
            }
            for (const auto& [cell, actors] : by_cell) {
                Scene document;
                for (const ActorRecord* actor : actors) {
                    const Entity entity = document.create_with_transform();
                    document.registry().emplace<NameComponent>(entity,
                                                               NameComponent{actor->name});
                    document.transforms().set_local(entity, actor->bounds.center(),
                                                    Quat::identity(), Vec3::one());
                }
                memory->set_cell(cell, scene_payload(document));
            }
            source_ = std::move(memory);
            mode_ = "memory";
        }
    }

    StreamingConfig streaming;
    streaming.asynchronous = true;
    streaming.worker_count = std::max(1u, config.worker_count);
    streaming.load_radius = config.load_radius;
    streaming.unload_radius = std::max(config.unload_radius, config.load_radius);
    streaming.hlod_radius = std::max(config.hlod_radius, streaming.unload_radius);
    streaming.hlod.enabled = config.hlod_enabled;
    streaming.max_loaded_cells = 256;
    streaming.max_in_flight = 4;
    // One apply per update is the bounded-hitch default; the reader ring stays
    // ahead because the traversal moves a fraction of a cell per update.
    streaming.max_commits_per_update = 1;
    streaming.max_commit_bytes_per_update = 256u * 1024u;
    streaming.memory_budget_bytes = 256u << 20u;
    partition_ = std::make_unique<Mosaic>(asset_->grid(), source_, streaming, asset_.get());

    auto player = make_player_controller_source("PlayerController");
    auto world = make_mosaic_source("Mosaic");
    StreamingSourceConfig player_config = player->config();
    player_config.load_radius_override = streaming.load_radius;
    player_config.unload_radius_override = streaming.unload_radius;
    player_config.hlod_radius_override = streaming.hlod_radius;
    player->set_config(player_config);
    StreamingSourceConfig world_config = world->config();
    world_config.load_radius_override = streaming.load_radius;
    world_config.unload_radius_override = streaming.unload_radius;
    world_config.hlod_radius_override = streaming.hlod_radius;
    world->set_config(world_config);
    player->set_position(Vec3::zero());
    world->set_position(Vec3::zero());
    sources_.add(std::move(player));
    sources_.add(std::move(world));

    WHALE_LOG_INFO("game.mosaic", "{}: {} actors, {}x{} cells, {:.0f} m cells, mode={}",
                 config.world_directory.empty() ? "in-memory demo"
                                                : config.world_directory.string(),
                 asset_->actor_count(), asset_->grid().cells_x(), asset_->grid().cells_z(),
                 static_cast<double>(asset_->grid().cell_size()), mode_);
    return true;
}

void MosaicSession::tick(Scene& scene, const Vec3& position, f32 dt) {
    if (partition_ == nullptr) {
        return;
    }
    const f32 step = std::clamp(dt, 1.0f / 240.0f, 0.25f);
    if (!have_sample_) {
        have_sample_ = true;
        last_position_ = position;
    }
    Vec3 velocity = (position - last_position_) / step;
    const f32 speed = std::sqrt(dot(velocity, velocity));
    if (speed > 200.0f) {
        velocity = velocity * (200.0f / speed);
    }
    last_position_ = position;
    source_position_ = position;
    source_velocity_ = velocity;

    for (const std::unique_ptr<StreamingSource>& source : sources_.sources()) {
        if (source != nullptr) {
            source->set_transform(position, velocity);
        }
    }
    const std::vector<StreamingFocus> focuses = sources_.gather(partition_->grid(), step);
    (void)partition_->update(scene, focuses, step);
}

void MosaicSession::flush(Scene& scene) {
    if (partition_ != nullptr) {
        partition_->flush(scene);
    }
}

MosaicTraversalReport run_mosaic_traversal(const MosaicTraversalConfig& config) {
    MosaicTraversalReport report;
    report.world_directory = config.world_directory;
    std::string error;
    MosaicSession session;
    if (!session.initialize(config, &error)) {
        report.message = "world fixture failed: " + error;
        WHALE_LOG_ERROR("game.mosaic", "{}", report.message);
        return report;
    }

    report.used_files = session.using_files();
    report.generated = session.generated();
    report.mode = session.mode();
    report.actors = session.asset().actor_count();
    report.data_layers = session.asset().layers().definitions().size();

    Scene scene;
    Mosaic& partition = session.partition();
    const CellGrid& grid = partition.grid();
    const f32 cell_size = grid.cell_size();
    const f32 start_x = grid.config().origin_x + cell_size * 0.5f;
    const f32 end_limit = grid.config().origin_x + static_cast<f32>(grid.cells_x()) * cell_size -
                          cell_size * 0.5f;
    const f32 z = grid.config().origin_z + static_cast<f32>(grid.cells_z()) * cell_size * 0.5f;
    const f32 step = std::max(config.step_m, 1.0f);
    const f32 dt = config.dt > 0.0f ? config.dt : 1.0f / 60.0f;
    const f32 wanted = config.distance_m > 0.0f ? config.distance_m : 16000.0f;
    const f32 end_x = std::min(end_limit, start_x + wanted);
    const u32 distance_updates =
        static_cast<u32>(std::ceil((end_x - start_x) / step)) + 1u;
    const u32 total_updates = config.frames > 0 ? config.frames : distance_updates;

    StreamingSource* player = nullptr;
    StreamingSource* world = nullptr;
    for (const std::unique_ptr<StreamingSource>& source : session.sources().sources()) {
        if (source == nullptr) {
            continue;
        }
        if (player == nullptr) {
            player = source.get();
        } else {
            world = source.get();
        }
    }

    const auto sample_focuses = [&](const Vec3& position) {
        const Vec3 velocity{config.speed_m_per_s, 0.0f, 0.0f};
        if (player != nullptr) {
            player->set_transform(position, velocity);
        }
        if (world != nullptr) {
            world->set_transform(position, velocity);
        }
        return session.sources().gather(grid, dt);
    };

    // Warm-up: the first update allocates the runtime maps and the streaming
    // queues. The no-hitch gate is about steady-state traversal, so fill the
    // initial residency ring before measurement instead of timing the burst.
    for (u32 warmup = 0; warmup < 2; ++warmup) {
        const Vec3 position{start_x, 0.0f, z};
        (void)partition.update(scene, sample_focuses(position), dt);
    }
    partition.flush(scene);

    std::vector<f32> update_times;
    update_times.reserve(total_updates);
    report.updates = total_updates;

    f32 last_x = start_x;
    for (u32 update = 0; update < total_updates; ++update) {
        const f32 x = std::min(end_x, start_x + static_cast<f32>(update) * step);
        last_x = x;
        const Vec3 position{x, 0.0f, z};
        const StreamingStats stats = partition.update(scene, sample_focuses(position), dt);
        update_times.push_back(stats.last_update_ms);
        report.peak_loaded_cells = std::max(report.peak_loaded_cells, stats.loaded_cells);
        report.peak_entities = std::max(report.peak_entities, stats.owned_entities);
        report.peak_resident_bytes =
            std::max(report.peak_resident_bytes, stats.estimated_bytes);
        if (config.census_interval > 0 && (update % config.census_interval) == 0) {
            const StreamingCensus census = partition.census();
            WHALE_LOG_INFO("game.mosaic",
                         "census frame {}: loaded {} pending {} evicted {} deferred {} hlod {} "
                         "(full {} coarse {} group {}) bytes {}/{} update {:.3f} ms",
                         static_cast<unsigned long long>(census.frame), census.loaded,
                         census.pending, census.evicted, census.deferred, census.hlod,
                         census.lod_full, census.lod_coarse, census.lod_group,
                         census.bytes_resident, census.bytes_budget,
                         static_cast<double>(census.last_update_ms));
        }
    }
    report.distance_m = static_cast<f64>(last_x - start_x);

    partition.flush(scene);
    const StreamingStats final_stats = partition.stats();
    report.cells_loaded = final_stats.cells_loaded;
    report.cells_unloaded = final_stats.cells_unloaded;
    report.cells_committed = final_stats.cells_committed;
    report.load_failures = final_stats.load_failures;
    report.save_failures = final_stats.save_failures;
    report.layer_toggles = final_stats.layer_toggles;
    report.final_loaded_cells = final_stats.loaded_cells;
    report.final_entities = final_stats.owned_entities;
    report.last_commit_ms = final_stats.last_commit_ms;
    report.max_commit_ms = final_stats.max_commit_ms;
    report.simulated_seconds = static_cast<f64>(report.updates) * static_cast<f64>(dt);
    report.cells_per_axis = static_cast<std::size_t>(grid.cells_x());
    report.peak_resident_bytes =
        std::max<std::size_t>(report.peak_resident_bytes, final_stats.estimated_bytes);

    if (config.debug && !update_times.empty()) {
        std::vector<u32> order(update_times.size());
        for (u32 index = 0; index < order.size(); ++index) {
            order[index] = index;
        }
        std::partial_sort(order.begin(), order.begin() + std::min<usize>(5, order.size()),
                          order.end(), [&update_times](u32 a, u32 b) {
                              return update_times[a] > update_times[b];
                          });
        for (usize rank = 0; rank < std::min<usize>(5, order.size()); ++rank) {
            WHALE_LOG_INFO("game.mosaic", "hitch rank {}: update {} took {:.3f} ms", rank + 1,
                         order[rank], static_cast<double>(update_times[order[rank]]));
        }
        WHALE_LOG_INFO("game.mosaic", "commit cost: last {:.3f} ms, max {:.3f} ms",
                     static_cast<double>(report.last_commit_ms),
                     static_cast<double>(report.max_commit_ms));
    }

    if (!update_times.empty()) {
        report.max_hitch_ms = *std::max_element(update_times.begin(), update_times.end());
        const f64 sum = std::accumulate(update_times.begin(), update_times.end(), 0.0);
        report.average_update_ms = static_cast<f32>(sum / static_cast<f64>(update_times.size()));
        std::vector<f32> sorted = update_times;
        std::sort(sorted.begin(), sorted.end());
        const std::size_t index = std::min(
            sorted.size() - 1,
            static_cast<std::size_t>(std::floor(static_cast<f64>(sorted.size()) * 0.99)));
        report.p99_update_ms = sorted[index];
    }
    report.hitch_ok = report.max_hitch_ms <= 2.0f;
    report.ok = report.load_failures == 0 && report.final_loaded_cells > 0 && report.updates > 0;
    report.message = report.ok ? "mosaic traversal complete" : "mosaic traversal reported failures";

    WHALE_LOG_INFO("game.mosaic",
                 "{:.1f} km in {} updates ({:.1f} s): max hitch {:.3f} ms (p99 {:.3f}), avg "
                 "{:.3f} ms; cells +{} -{}; peak loaded {} entities {} resident {:.1f} KB; mode={}",
                 report.distance_m / 1000.0, report.updates, report.simulated_seconds,
                 static_cast<double>(report.max_hitch_ms),
                 static_cast<double>(report.p99_update_ms),
                 static_cast<double>(report.average_update_ms),
                 static_cast<unsigned long long>(report.cells_loaded),
                 static_cast<unsigned long long>(report.cells_unloaded),
                 report.peak_loaded_cells, report.peak_entities,
                 static_cast<double>(report.peak_resident_bytes) / 1024.0, report.mode);
    return report;
}

} // namespace whale::game
