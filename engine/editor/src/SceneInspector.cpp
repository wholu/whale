#include "whale/editor/SceneInspector.h"

// This translation unit is only part of whale_editor_core when the graphics
// stack is present (see engine/editor/CMakeLists.txt). The header keeps the two
// renderer types forward-declared so headless consumers can still see it; the
// full definitions are needed here because build() reads their members.
#include "whale/renderer/AssetUploadTracker.h"
#include "whale/renderer/SceneData.h"

#include <algorithm>

namespace whale::editor {

std::string_view scene_row_state_name(SceneRowState state) {
    switch (state) {
    case SceneRowState::Missing:
        return "missing";
    case SceneRowState::Resident:
        return "resident";
    case SceneRowState::Stale:
        return "stale";
    case SceneRowState::Unusable:
        return "unusable";
    case SceneRowState::Unnamed:
        return "procedural";
    }
    return "unknown";
}

void SceneInspector::build(const renderer::SceneData& scene,
                           const asset::AssetTable<asset::MeshAsset>& meshes,
                           const renderer::AssetUploadTracker* tracker) {
    rows_.clear();
    rows_.reserve(scene.primitives().size());
    for (const renderer::ScenePrimitive& primitive : scene.primitives()) {
        SceneRow row;
        row.primitive_id = primitive.id;
        row.flags = primitive.flags;
        row.casts_shadow = (primitive.flags & renderer::kScenePrimitiveCastsShadow) != 0u;

        if (!primitive.mesh_asset.valid()) {
            // Procedural content: nothing to fetch, so it is neither missing nor stale.
            row.kind = "procedural";
            row.state = SceneRowState::Unnamed;
            rows_.push_back(row);
            continue;
        }

        const asset::MeshAsset* mesh = meshes.find(primitive.mesh_asset);
        row.kind = mesh != nullptr ? mesh->type_name() : std::string_view{"unknown"};
        row.payload_bytes = mesh != nullptr ? mesh->byte_size() : 0u;

        if (mesh == nullptr || !mesh->usable()) {
            row.state = SceneRowState::Unusable;
        } else if (tracker == nullptr) {
            row.state = SceneRowState::Resident;
        } else if (!tracker->resident(primitive.mesh_asset)) {
            row.state = SceneRowState::Missing;
        } else if (tracker->resident_revision(primitive.mesh_asset) !=
                   meshes.revision(primitive.mesh_asset)) {
            // Resident, but from another revision: the drawn copy is older than the described one.
            row.state = SceneRowState::Stale;
        } else {
            row.state = SceneRowState::Resident;
        }
        rows_.push_back(row);
    }
}

u32 SceneInspector::count(SceneRowState state) const {
    u32 total = 0;
    for (const SceneRow& row : rows_) {
        if (row.state == state) {
            ++total;
        }
    }
    return total;
}

u64 SceneInspector::requested_bytes() const {
    u64 total = 0;
    for (const SceneRow& row : rows_) {
        if (row.state != SceneRowState::Unnamed) {
            total += row.payload_bytes;
        }
    }
    return total;
}

void SceneInspector::clear() { rows_.clear(); }

InspectorPanel build_inspector_panel(const SceneInspector& inspector,
                                    const renderer::AssetUploadTracker* tracker,
                                    const InspectorPanelConfig& config) {
    InspectorPanel panel;
    panel.title = "Scene inspector";

    u32 resident = 0;
    u32 missing = 0;
    u32 stale = 0;
    u32 unusable = 0;
    u32 unnamed = 0;
    for (const SceneRow& row : inspector.rows()) {
        switch (row.state) {
        case SceneRowState::Resident:
            ++resident;
            break;
        case SceneRowState::Missing:
            ++missing;
            break;
        case SceneRowState::Stale:
            ++stale;
            break;
        case SceneRowState::Unusable:
            ++unusable;
            break;
        case SceneRowState::Unnamed:
            ++unnamed;
            break;
        }
    }

    // The subtitle is the budget line: what the frame asks for, what it holds. `resident_bytes` is only known
    // when the policy is available, so it is printed as "?" rather than a confident zero.
    std::string subtitle = std::to_string(inspector.rows().size()) + " row(s): " +
                           std::to_string(resident) + " resident, " + std::to_string(missing) +
                           " missing, " + std::to_string(stale) + " stale, " +
                           std::to_string(unusable) + " unusable, " + std::to_string(unnamed) +
                           " procedural; requested " + std::to_string(inspector.requested_bytes()) + " B";
    subtitle += tracker != nullptr ? ", resident " + std::to_string(tracker->resident_bytes()) + " B"
                                   : std::string{", resident ? B"};
    panel.subtitle = std::move(subtitle);

    const u32 limit = config.max_rows == 0u ? static_cast<u32>(inspector.rows().size())
                                            : std::min(config.max_rows,
                                                       static_cast<u32>(inspector.rows().size()));
    panel.lines.reserve(limit);
    for (u32 index = 0; index < inspector.rows().size(); ++index) {
        const SceneRow& row = inspector.rows()[index];
        if (index >= limit) {
            ++panel.hidden_rows;
            continue;
        }
        std::string line = std::to_string(row.primitive_id) + "  ";
        line += std::string(row.kind);
        line += "  ";
        line += std::string(scene_row_state_name(row.state));
        if (config.show_flags) {
            line += row.casts_shadow ? "  casts" : "  no-cast";
        }
        if (row.payload_bytes != 0u) {
            line += "  " + std::to_string(row.payload_bytes) + " B";
        }
        panel.lines.push_back(std::move(line));
    }
    return panel;
}

} // namespace whale::editor
