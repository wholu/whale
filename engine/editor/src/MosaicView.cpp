#include "whale/editor/MosaicView.h"

#include "whale/core/Log.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace whale::editor {

namespace {

[[nodiscard]] std::vector<u8> scene_payload(Scene& scene) {
    const std::string json = save_scene_json(scene, scene.components());
    return std::vector<u8>(json.begin(), json.end());
}

} // namespace

MosaicView::MosaicView() = default;
MosaicView::~MosaicView() = default;

bool MosaicView::initialize(const MosaicViewConfig& config, std::string* error, Scene* scene) {
    config_ = config;
    // A fresh session has no previous camera sample. The first tick therefore
    // reports zero velocity and does not predict the streaming ring forward.
    have_camera_ = false;
    last_camera_ = Vec3::zero();
    source_position_ = Vec3::zero();
    source_velocity_ = Vec3::zero();
    primary_focus_ = StreamingFocus{};
    (void)scene;

    if (!build_session(error)) {
        return false;
    }
    WHALE_LOG_INFO("editor.mosaic", "{}: {} actors, {}x{} cells, {:.0f} m cells", status_,
                 asset_->actor_count(), asset_->grid().cells_x(), asset_->grid().cells_z(),
                 static_cast<double>(asset_->grid().cell_size()));
    return true;
}

bool MosaicView::reload(std::string* error) {
    const bool keep_selection = has_selection_;
    const CellCoord previous = selected_cell_;
    if (!build_session(error)) {
        return false;
    }
    if (keep_selection) {
        has_selection_ = asset_ != nullptr && asset_->grid().contains(previous);
        if (has_selection_) {
            selected_cell_ = previous;
        }
    }
    WHALE_LOG_INFO("editor.mosaic", "reloaded {}: {} actors", status_,
                 asset_ != nullptr ? asset_->actor_count() : 0);
    return true;
}

bool MosaicView::build_session(std::string* error) {
    asset_.reset();
    partition_.reset();
    sources_.clear();
    hlod_.reset();
    using_files_ = false;
    generated_ = false;
    status_.clear();

    asset_ = std::make_shared<WorldAsset>();
    const std::filesystem::path manifest = config_.world_directory / "world.whaleworld";
    CellSourcePtr source;

    if (!config_.world_directory.empty() && std::filesystem::exists(manifest)) {
        if (!asset_->load(manifest, error)) {
            status_ = "world manifest rejected";
            return false;
        }
        source = std::make_shared<ActorFileCellSource>(config_.world_directory, *asset_);
        using_files_ = true;
        status_ = "loaded " + manifest.string();
    } else {
        if (!config_.demo_if_missing) {
            if (error != nullptr) {
                *error = "world manifest not found: " + manifest.string();
            }
            status_ = "world manifest not found";
            return false;
        }
        WorldAssetConfig asset_config;
        asset_config.name = "demo_world";
        asset_config.world_size_m =
            config_.world_size_m > 0.0f ? config_.world_size_m : 16384.0f;
        asset_config.cell_size_m = config_.cell_size_m > 0.0f ? config_.cell_size_m : 256.0f;
        // Center the demo on the origin so the default editor camera sits in
        // the middle cell and the minimap shows a loaded centre.
        asset_config.origin_x = -0.5f * asset_config.world_size_m;
        asset_config.origin_z = -0.5f * asset_config.world_size_m;
        *asset_ = WorldAsset::create_demo(
            asset_config, std::max(1u, config_.demo_actors_per_cell), 0x5eed1234u);

        // One combined payload per cell, built from the authored actor table.
        std::map<CellCoord, std::vector<const ActorRecord*>> by_cell;
        for (const ActorRecord& actor : asset_->actors()) {
            by_cell[actor.cell].push_back(&actor);
        }
        auto memory = std::make_shared<InMemoryCellSource>();
        for (const auto& [cell, actors] : by_cell) {
            Scene document;
            for (const ActorRecord* actor : actors) {
                const Entity entity = document.create_with_transform();
                document.registry().emplace<NameComponent>(
                    entity, NameComponent{actor->name + "_mesh"});
                document.transforms().set_local(entity, actor->bounds.center(), Quat::identity(),
                                                Vec3::one());
            }
            memory->set_cell(cell, scene_payload(document));
        }
        source = memory;
        generated_ = true;
        status_ = "generated demo world";
    }

    StreamingConfig streaming;
    streaming.asynchronous = config_.asynchronous;
    streaming.worker_count = config_.worker_count;
    streaming.load_radius = config_.load_radius;
    streaming.unload_radius = std::max(config_.unload_radius, config_.load_radius);
    streaming.hlod_radius = std::max(config_.hlod_radius, streaming.unload_radius);
    streaming.max_loaded_cells = 128;
    streaming.max_in_flight = 4;
    streaming.max_commits_per_update = 4;
    streaming.max_commit_bytes_per_update = 1u << 20u;
    streaming.memory_budget_bytes = 256u << 20u;
    partition_ = std::make_unique<Mosaic>(asset_->grid(), source, streaming, asset_.get());

    auto player = make_player_controller_source("PlayerController");
    auto world = make_mosaic_source("Mosaic");
    // The traversal and panel use explicit radii so the authored metre ranges
    // cannot silently grow the ring the UI reports.
    StreamingSourceConfig player_config = player->config();
    player_config.load_radius_override = config_.load_radius;
    player_config.unload_radius_override = streaming.unload_radius;
    player_config.hlod_radius_override = streaming.hlod_radius;
    player->set_config(player_config);
    StreamingSourceConfig world_config = world->config();
    world_config.load_radius_override = config_.load_radius;
    world_config.unload_radius_override = streaming.unload_radius;
    world_config.hlod_radius_override = streaming.hlod_radius;
    world->set_config(world_config);
    player->set_position(Vec3::zero());
    world->set_position(Vec3::zero());
    sources_.add(std::move(player));
    sources_.add(std::move(world));

    return true;
}

void MosaicView::tick(Scene& scene, const Vec3& camera_position, f32 dt) {
    if (partition_ == nullptr) {
        return;
    }
    const f32 step = std::clamp(dt, 1.0f / 240.0f, 0.25f);
    if (!have_camera_) {
        have_camera_ = true;
        last_camera_ = camera_position;
    }
    Vec3 velocity = (camera_position - last_camera_) / step;
    const f32 speed = std::sqrt(dot(velocity, velocity));
    if (speed > 200.0f) {
        velocity = velocity * (200.0f / speed);
    }
    last_camera_ = camera_position;
    source_position_ = camera_position;
    source_velocity_ = velocity;

    for (const std::unique_ptr<StreamingSource>& source : sources_.sources()) {
        if (source != nullptr) {
            source->set_transform(camera_position, velocity);
        }
    }
    const std::vector<StreamingFocus> focuses = sources_.gather(partition_->grid(), step);
    if (!focuses.empty()) {
        primary_focus_ = focuses.front();
    }
    const StreamingStats stats = partition_->update(scene, focuses, step);
    hlod_.update(scene, *partition_, camera_position, partition_->config().hlod_radius, step);
    status_ = "loaded " + std::to_string(stats.loaded_cells) + " / " +
              std::to_string(stats.loading_cells) + " loading";
}

void MosaicView::flush(Scene& scene) {
    if (partition_ != nullptr) {
        partition_->flush(scene);
        hlod_.update(scene, *partition_, source_position_, partition_->config().hlod_radius, 0.0f);
    }
}

const CellGrid& MosaicView::grid() const {
    static const CellGrid empty{};
    if (partition_ != nullptr) {
        return partition_->grid();
    }
    return asset_ != nullptr ? asset_->grid() : empty;
}

CellStreamState MosaicView::cell_state(const CellCoord& cell) const {
    return partition_ == nullptr ? CellStreamState::Unloaded : partition_->state(cell);
}

bool MosaicView::cell_has_proxy(const CellCoord& cell) const {
    return hlod_.proxy_for_cell(cell) != scene::kInvalidHlodId;
}

f32 MosaicView::cell_proxy_alpha(const CellCoord& cell) const {
    const u32 id = hlod_.proxy_for_cell(cell);
    return id == scene::kInvalidHlodId ? 0.0f : hlod_.proxy_weight(id);
}

u32 MosaicView::cell_proxy_id(const CellCoord& cell) const {
    return hlod_.proxy_for_cell(cell);
}

bool MosaicView::cell_in_source_range(const CellCoord& cell) const {
    if (partition_ == nullptr) {
        return false;
    }
    const CellGrid& current = partition_->grid();
    const CellCoord center = current.cell_at(primary_focus_.position);
    const i32 radius = std::max(1, primary_focus_.load_radius);
    return current.chebyshev_distance(center, cell) <= radius;
}

std::vector<CellCoord> MosaicView::filtered_cells(MosaicCellFilter filter) const {
    std::vector<CellCoord> cells;
    if (partition_ == nullptr) {
        return cells;
    }
    const CellGrid& current = partition_->grid();
    for (i32 x = 0; x < current.cells_x(); ++x) {
        for (i32 z = 0; z < current.cells_z(); ++z) {
            const CellCoord cell{x, z};
            bool keep = false;
            switch (filter) {
            case MosaicCellFilter::All:
                keep = true;
                break;
            case MosaicCellFilter::Loaded:
                keep = partition_->state(cell) == CellStreamState::Loaded;
                break;
            case MosaicCellFilter::Streaming:
                keep = partition_->state(cell) == CellStreamState::Loading;
                break;
            case MosaicCellFilter::Failed:
                keep = partition_->state(cell) == CellStreamState::Failed;
                break;
            case MosaicCellFilter::Proxies:
                keep = cell_has_proxy(cell);
                break;
            }
            if (keep) {
                cells.push_back(cell);
            }
        }
    }
    return cells;
}

void MosaicView::select_cell(const CellCoord& cell) {
    if (partition_ != nullptr && partition_->grid().contains(cell)) {
        selected_cell_ = cell;
        has_selection_ = true;
    }
}

void MosaicView::clear_selection() {
    has_selection_ = false;
    selected_cell_ = CellCoord{};
}

i32 MosaicView::minimap_units_x() const {
    const CellGrid& current = grid();
    const i32 cells = std::max(1, current.cells_x());
    if (grid_level_ == MosaicGridLevel::HlodGroup) {
        const i32 group = static_cast<i32>(std::max(1u, hlod_group_cells()));
        return (cells + group - 1) / group;
    }
    return cells;
}

i32 MosaicView::minimap_units_z() const {
    const CellGrid& current = grid();
    const i32 cells = std::max(1, current.cells_z());
    if (grid_level_ == MosaicGridLevel::HlodGroup) {
        const i32 group = static_cast<i32>(std::max(1u, hlod_group_cells()));
        return (cells + group - 1) / group;
    }
    return cells;
}

CellCoord MosaicView::minimap_cell_at(f32 pixel_x, f32 pixel_y, f32 size) const {
    if (size <= 0.0f) {
        return CellCoord{-1, -1};
    }
    const i32 units_x = std::max(1, minimap_units_x());
    const i32 units_z = std::max(1, minimap_units_z());
    const f32 span_x = size / static_cast<f32>(units_x);
    const f32 span_z = size / static_cast<f32>(units_z);
    // Floor rather than truncate so negative pixels map to negative units.
    i32 unit_x = static_cast<i32>(std::floor(pixel_x / span_x));
    i32 unit_z = static_cast<i32>(std::floor(pixel_y / span_z));
    if (grid_level_ == MosaicGridLevel::HlodGroup) {
        const i32 group = static_cast<i32>(std::max(1u, hlod_group_cells()));
        unit_x *= group;
        unit_z *= group;
    }
    return CellCoord{unit_x, unit_z};
}

MosaicMinimapRect MosaicView::minimap_cell_rect(const CellCoord& cell, f32 size) const {
    MosaicMinimapRect rect;
    if (size <= 0.0f) {
        return rect;
    }
    const i32 units_x = std::max(1, minimap_units_x());
    const i32 units_z = std::max(1, minimap_units_z());
    const f32 span_x = size / static_cast<f32>(units_x);
    const f32 span_z = size / static_cast<f32>(units_z);
    const CellCoord origin = grid_level_ == MosaicGridLevel::HlodGroup ? hlod_group_origin(cell)
                                                                      : cell;
    const i32 unit_x = grid_level_ == MosaicGridLevel::HlodGroup
                           ? origin.x / static_cast<i32>(std::max(1u, hlod_group_cells()))
                           : origin.x;
    const i32 unit_z = grid_level_ == MosaicGridLevel::HlodGroup
                           ? origin.z / static_cast<i32>(std::max(1u, hlod_group_cells()))
                           : origin.z;
    rect.x = static_cast<f32>(unit_x) * span_x;
    rect.y = static_cast<f32>(unit_z) * span_z;
    rect.width = span_x;
    rect.height = span_z;
    return rect;
}

CellCoord MosaicView::hlod_group_origin(const CellCoord& cell) const {
    const i32 group = static_cast<i32>(std::max(1u, hlod_group_cells()));
    const auto snap = [group](i32 value) {
        const i32 unit = value >= 0 ? value / group : -(((-value) + group - 1) / group);
        return unit * group;
    };
    return CellCoord{snap(cell.x), snap(cell.z)};
}

} // namespace whale::editor
