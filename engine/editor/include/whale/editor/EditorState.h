#pragma once

#include <array>
#include <string>

namespace whale::editor {

// Published by the editor loop after each completed frame. The stats panel only reads
// these values; it never issues GPU queries.
struct FrameStats {
    static constexpr u32 kHistory = 120;

    f32 cpu_ms = 0.0f;
    f32 scene_ms = 0.0f;
    f32 ui_ms = 0.0f;
    u32 draw_calls = 0;
    u32 entities = 0;
    u32 ui_vertices = 0;
    u32 graph_passes = 0;

    void push(f32 milliseconds) {
        history[history_head] = milliseconds;
        history_head = (history_head + 1) % kHistory;
        if (history_count < kHistory) {
            ++history_count;
        }
    }

    [[nodiscard]] f32 average() const {
        if (history_count == 0) {
            return 0.0f;
        }
        f32 total = 0.0f;
        for (u32 index = 0; index < history_count; ++index) {
            total += history[index];
        }
        return total / static_cast<f32>(history_count);
    }

    std::array<f32, kHistory> history{};
    u32 history_head = 0;
    u32 history_count = 0;
};

struct PanelState {
    bool hierarchy = true;
    bool inspector = true;
    bool viewport = true;
    bool assets = true;
    bool console = true;
    bool stats = true;
    bool anim_graph = false;
    // Specialist panels start closed; Window > Sequencer opens the timeline.
    bool sequencer = false;
    // Off by default so the first launch keeps the six-panel layout; Window > Property
    // Matrix (or --multi-edit-demo) opens the grid in its dockspace slot.
    bool matrix = false;
    bool landscape = false;
    bool blueprint = false;
    bool material = false;
    // F1: off by default; Window > Sprout Forest or --sprout opens it.
    bool sprout = false;
    // Off by default; --mm-debug opens it with a baked demo database.
    bool motion = false;
    // Off by default; Window > Mosaic or --mosaic opens it. Kept out of the
    // default visible set so the six-panel layout is unchanged.
    bool mosaic = false;
};

class PlaySession;

struct PlayState {
    bool playing = false;
    bool paused = false;
    // True once a PlaySession is bound; the viewport toolbar disables PIE controls
    // otherwise (unit tests and non-editor hosts).
    bool available = false;
    f32 time_scale = 1.0f;
    f64 play_time = 0.0;
    // Set by EditorApp. Panels call play/pause/step/stop through this pointer so the
    // context aggregate stays unchanged for M12.1.
    PlaySession* session = nullptr;
};

// Payload shared by the asset browser drag source and the viewport drop target.
struct AssetDragPayload {
    u32 version = 1;
    char path[512] = {};
};

inline constexpr char kAssetPayloadType[] = "WHALE_ASSET";
inline constexpr u32 kAssetPayloadVersion = 1;

} // namespace whale::editor
