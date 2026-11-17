#include "whale/mosaic/StreamingSource.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale {

namespace {

[[nodiscard]] f32 finite_non_negative(f32 value) {
    return std::isfinite(value) && value > 0.0f ? value : 0.0f;
}

[[nodiscard]] Vec3 normalize_velocity(const Vec3& velocity) {
    const auto finite = [](f32 value) { return std::isfinite(value) ? value : 0.0f; };
    return Vec3{finite(velocity.x), finite(velocity.y), finite(velocity.z)};
}

} // namespace

i32 streaming_radius_for_range(f32 range_m, f32 prediction_distance_m, f32 cell_size_m) {
    const f32 cell = cell_size_m > 0.0f ? cell_size_m : 256.0f;
    const f32 total = finite_non_negative(range_m) + finite_non_negative(prediction_distance_m);
    if (total <= 0.0f) {
        return 0;
    }
    const f32 cells = std::ceil(total / cell);
    if (cells >= 4096.0f) {
        return 4096;
    }
    return static_cast<i32>(cells);
}

PredictedStreamingSource::PredictedStreamingSource(std::string name, StreamingSourceKind kind,
                                                   StreamingSourceConfig config)
    : name_(std::move(name)), kind_(kind), config_(config) {
    set_config(config_);
}

void PredictedStreamingSource::set_config(const StreamingSourceConfig& config) {
    config_ = config;
    config_.load_range_m = finite_non_negative(config_.load_range_m);
    config_.unload_range_m =
        std::max(config_.load_range_m, finite_non_negative(config_.unload_range_m));
    config_.hlod_range_m = std::max(config_.unload_range_m, finite_non_negative(config_.hlod_range_m));
    config_.prediction_seconds = std::clamp(config_.prediction_seconds, 0.0f, 2.0f);
    config_.max_prediction_distance_m = finite_non_negative(config_.max_prediction_distance_m);
    if (config_.load_radius_override >= 0) {
        config_.unload_radius_override =
            std::max(config_.unload_radius_override, config_.load_radius_override);
        config_.hlod_radius_override =
            std::max(config_.hlod_radius_override, config_.unload_radius_override);
    }
}

StreamingFocus PredictedStreamingSource::focus(const CellGrid& grid, f32 dt) {
    (void)dt;
    StreamingFocus result;
    result.name = name_;
    result.position = position_;
    result.velocity = normalize_velocity(velocity_);
    result.active = active_;

    f32 prediction_distance = 0.0f;
    if (config_.prediction_seconds > 0.0f) {
        const f32 speed = std::sqrt(dot(result.velocity, result.velocity));
        prediction_distance = speed * config_.prediction_seconds;
        if (config_.max_prediction_distance_m > 0.0f) {
            prediction_distance = std::min(prediction_distance, config_.max_prediction_distance_m);
        }
    }
    const Vec3 direction =
        dot(result.velocity, result.velocity) > 0.0f
            ? result.velocity * (1.0f / std::sqrt(dot(result.velocity, result.velocity)))
            : Vec3::zero();
    result.predicted = result.position + direction * prediction_distance;

    const f32 cell_size = grid.cell_size();
    if (config_.load_radius_override >= 0) {
        result.load_radius = config_.load_radius_override;
        result.unload_radius = std::max(result.load_radius, config_.unload_radius_override);
        result.hlod_radius = std::max(result.unload_radius, config_.hlod_radius_override);
    } else {
        result.load_radius =
            streaming_radius_for_range(config_.load_range_m, prediction_distance, cell_size);
        result.unload_radius =
            streaming_radius_for_range(config_.unload_range_m, prediction_distance, cell_size);
        result.unload_radius = std::max(result.load_radius, result.unload_radius);
        result.hlod_radius =
            streaming_radius_for_range(config_.hlod_range_m, prediction_distance, cell_size);
        result.hlod_radius = std::max(result.unload_radius, result.hlod_radius);
    }
    if (!active_) {
        result.load_radius = 0;
    }
    return result;
}

std::unique_ptr<StreamingSource> make_player_controller_source(std::string name) {
    StreamingSourceConfig config;
    config.load_range_m = 640.0f;
    config.unload_range_m = 896.0f;
    config.hlod_range_m = 1152.0f;
    return std::make_unique<PredictedStreamingSource>(std::move(name), StreamingSourceKind::PlayerController,
                                                     config);
}

std::unique_ptr<StreamingSource> make_mosaic_source(std::string name) {
    StreamingSourceConfig config;
    config.load_range_m = 1024.0f;
    config.unload_range_m = 1280.0f;
    config.hlod_range_m = 1792.0f;
    config.prediction_seconds = 1.0f;
    config.max_prediction_distance_m = 768.0f;
    return std::make_unique<PredictedStreamingSource>(std::move(name), StreamingSourceKind::Mosaic,
                                                     config);
}

void StreamingSourceManager::add(std::unique_ptr<StreamingSource> source) {
    if (source == nullptr) {
        return;
    }
    sources_.push_back(std::move(source));
}

bool StreamingSourceManager::remove(std::string_view name) {
    const auto found = std::find_if(sources_.begin(), sources_.end(),
                                    [name](const std::unique_ptr<StreamingSource>& source) {
                                        return source != nullptr && source->name() == name;
                                    });
    if (found == sources_.end()) {
        return false;
    }
    sources_.erase(found);
    return true;
}

void StreamingSourceManager::clear() {
    sources_.clear();
}

StreamingSource* StreamingSourceManager::find(std::string_view name) {
    for (const std::unique_ptr<StreamingSource>& source : sources_) {
        if (source != nullptr && source->name() == name) {
            return source.get();
        }
    }
    return nullptr;
}

std::vector<StreamingFocus> StreamingSourceManager::gather(const CellGrid& grid, f32 dt) const {
    std::vector<StreamingFocus> focuses;
    focuses.reserve(sources_.size());
    for (const std::unique_ptr<StreamingSource>& source : sources_) {
        if (source == nullptr || !source->active()) {
            continue;
        }
        focuses.push_back(source->focus(grid, dt));
    }
    return focuses;
}

} // namespace whale
