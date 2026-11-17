#pragma once

// Scene inspector model (architecture step 6).
//
// The editor's view of a frame's snapshot, built as a plain list of rows so a UI panel only has to draw them.
// It reads `renderer::SceneData` (what the renderer was told) and `asset::AssetTable` (what content exists),
// produces no GPU work and holds no references past `build()`, so a row can outlive the frame it came from.
//
// Why a model instead of the panel querying directly: the panel would otherwise re-derive "is this asset
// missing" on every repaint, and that answer is exactly what the upload policy already computed. One row per
// primitive, with the policy's verdict and the payload cost, is the whole interface.

#include "whale/asset/AssetTable.h"
#include "whale/asset/MeshAsset.h"

#include <string>
#include <vector>

// The model only names the renderer's snapshot and upload tracker by reference, so this
// public header forward-declares them instead of including the graphics stack. Including
// those headers was what made `whale_editor_core` pull in `whale_renderer` include paths
// and broke the `headless` preset (WHALE_BUILD_GRAPHICS=OFF), whose editor core is meant
// to stay graphics-free; `SceneInspector.cpp` is the only unit that needs the definitions
// and it is compiled only when the graphics stack is enabled.
namespace whale::renderer {
class SceneData;
class AssetUploadTracker;
} // namespace whale::renderer

namespace whale::editor {

enum class SceneRowState : u8 {
    // The upload policy would have to fetch this before it can be drawn correctly.
    Missing = 0,
    // Resident at the revision the asset layer reports.
    Resident = 1,
    // Present but from an older revision: a stale GPU copy is being drawn.
    Stale = 2,
    // The asset layer says the payload cannot be used.
    Unusable = 3,
    // No identity at all: a procedural primitive, which has nothing to fetch.
    Unnamed = 4,
};

[[nodiscard]] std::string_view scene_row_state_name(SceneRowState state);

struct SceneRow {
    u32 primitive_id = 0;
    std::string_view kind;   // asset type name, or "procedural"
    SceneRowState state = SceneRowState::Unnamed;
    u32 flags = 0;
    u64 payload_bytes = 0;
    bool casts_shadow = false;
};

class SceneInspector {
public:
    // Fills `rows_` from a snapshot plus the tables the renderer resolved it against. `tracker` is optional;
    // when null, residency falls back to "usable means resident", which is what a debug build without the
    // upload policy should report.
    void build(const renderer::SceneData& scene, const asset::AssetTable<asset::MeshAsset>& meshes,
               const renderer::AssetUploadTracker* tracker = nullptr);

    [[nodiscard]] const std::vector<SceneRow>& rows() const { return rows_; }
    [[nodiscard]] u32 count(SceneRowState state) const;
    // Payload the rows are asking for: what a budget line should show next to `resident_bytes()`.
    [[nodiscard]] u64 requested_bytes() const;
    void clear();

private:
    std::vector<SceneRow> rows_;
};

// One panel's worth of text, produced without a UI toolkit.
//
// The docking layer only needs lines: a title, a subtitle carrying the budget line, and one line per row. Doing
// the formatting here keeps the panel dumb and makes the wording testable, which is the part that goes wrong
// silently (a state name, a byte count, an order).
struct InspectorPanel {
    std::string title;
    std::string subtitle;
    std::vector<std::string> lines;
    // Rows dropped by `max_rows`, so a truncated panel can say so instead of looking complete.
    u32 hidden_rows = 0;
};

struct InspectorPanelConfig {
    // 0 means "no limit". A panel that silently hides rows is worse than a long one, so truncation is reported.
    u32 max_rows = 0;
    bool show_flags = true;
    // Cap on payload digits is not needed; the byte count is exact.
};

[[nodiscard]] InspectorPanel build_inspector_panel(const SceneInspector& inspector,
                                                   const renderer::AssetUploadTracker* tracker,
                                                   const InspectorPanelConfig& config = {});

} // namespace whale::editor
