#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/mosaic/Mosaic.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale {

// A streaming source is one point of interest the Mosaic loads
// around. Game code updates its transform; the grid converts the authored
// ranges in metres to cell radii.
struct StreamingFocus {
    std::string name;
    Vec3 position{};
    Vec3 velocity{};
    // Position extrapolated by the configured prediction window. Load requests
    // and priority sort use this point; the unload hysteresis still uses the
    // current position so a fast actor cannot leave geometry behind.
    Vec3 predicted{};
    i32 load_radius = 2;
    i32 unload_radius = 3;
    i32 hlod_radius = 4;
    bool active = true;
};

enum class StreamingSourceKind : u8 {
    PlayerController = 0,
    Mosaic = 1,
    Custom = 2,
};

struct StreamingSourceConfig {
    // Authored range in metres around the source. The controller default is a
    // 640 m full-detail ring; the partition source is wider (a long view).
    f32 load_range_m = 640.0f;
    f32 unload_range_m = 896.0f;
    f32 hlod_range_m = 1152.0f;
    // Velocity look-ahead in seconds. 0 disables prediction.
    f32 prediction_seconds = 0.75f;
    // Prediction distance cap. A teleport or a bad velocity cannot pull the
    // streaming ring further than this in one update.
    f32 max_prediction_distance_m = 512.0f;
    // Explicit cell radii override the range-derived values when >= 0.
    i32 load_radius_override = -1;
    i32 unload_radius_override = -1;
    i32 hlod_radius_override = -1;
};

class StreamingSource {
public:
    virtual ~StreamingSource() = default;

    [[nodiscard]] virtual std::string_view name() const = 0;
    [[nodiscard]] virtual StreamingSourceKind kind() const = 0;

    [[nodiscard]] virtual bool active() const noexcept = 0;
    virtual void set_active(bool active) = 0;
    virtual void set_position(const Vec3& position) = 0;
    virtual void set_velocity(const Vec3& velocity) = 0;
    virtual void set_transform(const Vec3& position, const Vec3& velocity) {
        set_position(position);
        set_velocity(velocity);
    }
    [[nodiscard]] virtual Vec3 position() const noexcept = 0;
    [[nodiscard]] virtual Vec3 velocity() const noexcept = 0;

    [[nodiscard]] virtual const StreamingSourceConfig& config() const noexcept = 0;
    virtual void set_config(const StreamingSourceConfig& config) = 0;

    // Builds the focus for one update. `dt` is accepted so a future revision
    // can smooth velocity; the current implementation keeps the caller's
    // velocity and only uses it for the look-ahead.
    [[nodiscard]] virtual StreamingFocus focus(const CellGrid& grid, f32 dt) = 0;
};

// Player controller source: position + velocity of the possessed pawn. A
// Mosaic streaming source uses the same machinery with a wider
// authored range; the distinction is visible to the editor panel and tools.
class PredictedStreamingSource : public StreamingSource {
public:
    explicit PredictedStreamingSource(std::string name, StreamingSourceKind kind = StreamingSourceKind::Custom,
                                      StreamingSourceConfig config = {});

    [[nodiscard]] std::string_view name() const override { return name_; }
    [[nodiscard]] StreamingSourceKind kind() const override { return kind_; }
    [[nodiscard]] bool active() const noexcept override { return active_; }
    void set_active(bool active) override { active_ = active; }
    void set_position(const Vec3& position) override { position_ = position; }
    void set_velocity(const Vec3& velocity) override { velocity_ = velocity; }
    [[nodiscard]] Vec3 position() const noexcept override { return position_; }
    [[nodiscard]] Vec3 velocity() const noexcept override { return velocity_; }
    [[nodiscard]] const StreamingSourceConfig& config() const noexcept override { return config_; }
    void set_config(const StreamingSourceConfig& config) override;

    void set_transform(const Vec3& position, const Vec3& velocity) override {
        position_ = position;
        velocity_ = velocity;
    }

    [[nodiscard]] StreamingFocus focus(const CellGrid& grid, f32 dt) override;

private:
    std::string name_;
    StreamingSourceKind kind_ = StreamingSourceKind::Custom;
    StreamingSourceConfig config_{};
    Vec3 position_{};
    Vec3 velocity_{};
    bool active_ = true;
};

// Convenience factory names keep call sites readable and make the source kind
// explicit in logs and the editor panel.
[[nodiscard]] std::unique_ptr<StreamingSource> make_player_controller_source(std::string name = "PlayerController");
[[nodiscard]] std::unique_ptr<StreamingSource> make_mosaic_source(std::string name = "Mosaic");

// Owns the active source list. Mosaic consumes the gathered focuses;
// the manager itself is main-thread only.
class StreamingSourceManager {
public:
    void add(std::unique_ptr<StreamingSource> source);
    bool remove(std::string_view name);
    void clear();
    [[nodiscard]] const std::vector<std::unique_ptr<StreamingSource>>& sources() const noexcept {
        return sources_;
    }
    [[nodiscard]] StreamingSource* find(std::string_view name);
    [[nodiscard]] std::vector<StreamingFocus> gather(const CellGrid& grid, f32 dt) const;

private:
    std::vector<std::unique_ptr<StreamingSource>> sources_;
};

// Converts an authored range in metres to a Chebyshev cell radius. Includes the
// prediction distance so the look-ahead region is already resident; rounds up
// to cover a partially covered cell.
[[nodiscard]] i32 streaming_radius_for_range(f32 range_m, f32 prediction_distance_m, f32 cell_size_m);

} // namespace whale
