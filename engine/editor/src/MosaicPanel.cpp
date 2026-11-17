#include "whale/editor/EditorContext.h"

#include "whale/editor/MosaicView.h"
#include "whale/mosaic/WorldAsset.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

const char* state_label(CellStreamState state) {
    switch (state) {
    case CellStreamState::Unloaded:
        return "unloaded";
    case CellStreamState::Loading:
        return "loading";
    case CellStreamState::Loaded:
        return "loaded";
    case CellStreamState::Failed:
        return "failed";
    }
    return "?";
}

ImU32 state_color(CellStreamState state) {
    switch (state) {
    case CellStreamState::Loaded:
        return IM_COL32(52, 168, 83, 255);
    case CellStreamState::Loading:
        return IM_COL32(214, 178, 46, 255);
    case CellStreamState::Failed:
        return IM_COL32(190, 62, 62, 255);
    case CellStreamState::Unloaded:
    default:
        return IM_COL32(42, 44, 52, 255);
    }
}

const char* level_label(MosaicGridLevel level) {
    return level == MosaicGridLevel::HlodGroup ? "HLOD groups" : "Runtime cells";
}

const char* filter_label(MosaicCellFilter filter) {
    switch (filter) {
    case MosaicCellFilter::All:
        return "All grid cells";
    case MosaicCellFilter::Loaded:
        return "Loaded";
    case MosaicCellFilter::Streaming:
        return "Loading";
    case MosaicCellFilter::Failed:
        return "Failed";
    case MosaicCellFilter::Proxies:
        return "HLOD proxies";
    }
    return "?";
}

bool section_header(const char* text, bool default_open = true) {
    ImGui::Spacing();
    return ImGui::CollapsingHeader(text, default_open ? ImGuiTreeNodeFlags_DefaultOpen : 0);
}

} // namespace

class MosaicPanel final : public Panel {
public:
    const char* name() const override { return mosaic_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.mosaic) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.mosaic)) {
            ImGui::End();
            return;
        }

        MosaicView* view = context.mosaic;
        if (view == nullptr || !view->initialized() || view->partition() == nullptr) {
            ImGui::TextUnformatted("Mosaic streaming is not initialized.");
            ImGui::TextWrapped("Launch with --mosaic <dir> to open an authored world. "
                               "A deterministic demo is generated when the directory has no "
                               "world.whaleworld manifest.");
            ImGui::End();
            return;
        }

        const WorldAsset& asset = *view->asset();
        Mosaic& partition = *view->partition();
        const CellGrid& grid = partition.grid();
        const StreamingStats stats = partition.stats();

        ImGui::Text("World: %s", asset.config().name.c_str());
        ImGui::Text("Grid: %d x %d cells, %.0f m, %.1f km", grid.cells_x(), grid.cells_z(),
                    static_cast<double>(grid.cell_size()),
                    static_cast<double>(grid.cells_x()) * grid.cell_size() / 1000.0);
        ImGui::Text("Mode: %s%s",
                    view->using_files() ? "one-file-per-actor files" : "in-memory demo",
                    view->generated() ? " (generated)" : "");
        ImGui::TextDisabled("%s", view->status().c_str());

        // Grid/level selector and the cell-list filter. Both are view state and
        // survive a source reload.
        i32 level = static_cast<i32>(view->grid_level());
        const char* levels[] = {level_label(MosaicGridLevel::Cell),
                                level_label(MosaicGridLevel::HlodGroup)};
        if (ImGui::Combo("Grid level", &level, levels, 2)) {
            view->set_grid_level(static_cast<MosaicGridLevel>(level));
        }
        i32 filter = static_cast<i32>(view->cell_filter());
        const char* filters[] = {filter_label(MosaicCellFilter::All),
                                 filter_label(MosaicCellFilter::Loaded),
                                 filter_label(MosaicCellFilter::Streaming),
                                 filter_label(MosaicCellFilter::Failed),
                                 filter_label(MosaicCellFilter::Proxies)};
        if (ImGui::Combo("Cell filter", &filter, filters, 5)) {
            view->set_cell_filter(static_cast<MosaicCellFilter>(filter));
        }
        ImGui::SameLine();
        bool debug = view->debug();
        if (ImGui::Checkbox("Debug overlay", &debug)) {
            view->set_debug(debug);
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload world")) {
            std::string error;
            if (view->reload(&error)) {
                context.status = "Mosaic: reloaded " + view->status();
            } else {
                context.status = "Mosaic: " + error;
            }
        }

        const auto draw_sources = [&]() {
            if (!section_header("Streaming sources")) {
                return;
            }
            for (const std::unique_ptr<StreamingSource>& source : view->sources().sources()) {
                if (source == nullptr) {
                    continue;
                }
                const Vec3 position = source->position();
                const Vec3 velocity = source->velocity();
                const f32 speed = std::sqrt(dot(velocity, velocity));
                const StreamingFocus focus = source->focus(grid, 0.0f);
                ImGui::BulletText("%s  [%s]", std::string(source->name()).c_str(),
                                  source->active() ? "active" : "inactive");
                ImGui::Text("  pos (%.1f, %.1f)  speed %.1f m/s", static_cast<double>(position.x),
                            static_cast<double>(position.z), static_cast<double>(speed));
                ImGui::Text("  cell (%d, %d) -> predicted (%d, %d)", grid.cell_at(position).x,
                            grid.cell_at(position).z, grid.cell_at(focus.predicted).x,
                            grid.cell_at(focus.predicted).z);
                ImGui::Text("  rings L%d U%d H%d cells", focus.load_radius, focus.unload_radius,
                            focus.hlod_radius);
            }
        };

        const auto draw_residency = [&]() {
            if (!section_header("Residency")) {
                return;
            }
            ImGui::Text("cells  loaded %zu  loading %zu  proxies %zu", stats.loaded_cells,
                        stats.loading_cells, stats.proxy_cells);
            ImGui::Text("entities %zu  active %zu  layer-hidden %zu", stats.owned_entities,
                        stats.active_entities, stats.hidden_by_layer);
            ImGui::Text("resident %.1f KB  pending %zu/%zu",
                        static_cast<double>(stats.estimated_bytes) / 1024.0,
                        stats.pending_requests, stats.pending_commits);
            ImGui::Text("update last %.3f ms  max %.3f ms",
                        static_cast<double>(stats.last_update_ms),
                        static_cast<double>(stats.max_update_ms));
            ImGui::Text("events +%llu -%llu fail %llu  always-loaded %zu",
                        static_cast<unsigned long long>(stats.cells_loaded),
                        static_cast<unsigned long long>(stats.cells_unloaded),
                        static_cast<unsigned long long>(stats.load_failures),
                        stats.always_loaded_cells);

            const MosaicHlodStats hlod = view->hlod().stats();
            ImGui::Text("HLOD  near %zu  far %zu  sources %zu  draws %zu", hlod.cell_proxies,
                        hlod.far_proxies, hlod.source_items, hlod.draws);
            ImGui::TextDisabled("Near %.0f m, far %.0f m, fade %.2f s, group %u cells",
                                static_cast<double>(view->hlod().config().near_transition_m),
                                static_cast<double>(view->hlod().config().far_transition_m),
                                static_cast<double>(view->hlod().config().fade_seconds),
                                view->hlod_group_cells());
        };

        const auto draw_layers = [&]() {
            if (!section_header("Data layers", false)) {
                return;
            }
            for (const std::string& layer_name : partition.data_layer_names()) {
                const DataLayerDefinition* definition = asset.layers().find(layer_name);
                bool active = partition.data_layer_active(layer_name);
                bool visible = partition.data_layer_editor_visible(layer_name);
                ImGui::PushID(layer_name.c_str());
                if (ImGui::Checkbox("##runtime", &active)) {
                    (void)partition.set_data_layer_active(layer_name, active);
                }
                ImGui::SameLine();
                if (ImGui::Checkbox("##editor", &visible)) {
                    (void)partition.set_data_layer_editor_visible(layer_name, visible);
                }
                ImGui::SameLine();
                const char* policy = definition == nullptr ? "unknown" : [&] {
                    switch (definition->policy) {
                    case DataLayerPolicy::Runtime:
                        return "runtime";
                    case DataLayerPolicy::AlwaysLoaded:
                        return "always";
                    case DataLayerPolicy::Manual:
                        return "manual";
                    }
                    return "?";
                }();
                ImGui::Text("%s  [%s]  %zu actor(s)", layer_name.c_str(), policy,
                            partition.entities_in_layer(layer_name).size());
                ImGui::PopID();
            }
            ImGui::TextDisabled("left: runtime / right: editor visibility");
        };

        const auto draw_cells = [&]() {
            if (section_header("Cells", false)) {
                draw_cell_list(*view, asset);
            }
        };
        const auto draw_map = [&]() {
            section_header("Minimap");
            draw_minimap(context, *view, grid, asset);
        };
        const auto draw_details = [&]() {
            if (section_header("Detail")) {
                draw_detail(*view, grid, asset);
            }
        };

        // Wide docks (the center node) put the map beside the readouts; a
        // narrow inspector-column tab keeps the single-column order.
        const f32 body_width = ImGui::GetContentRegionAvail().x;
        if (body_width >= 560.0f &&
            ImGui::BeginTable("mosaic_body", 2, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("info", ImGuiTableColumnFlags_WidthStretch, 0.55f);
            ImGui::TableSetupColumn("map", ImGuiTableColumnFlags_WidthStretch, 0.45f);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            draw_sources();
            draw_residency();
            draw_layers();
            draw_cells();
            ImGui::TableSetColumnIndex(1);
            draw_map();
            draw_details();
            ImGui::EndTable();
        } else {
            draw_sources();
            draw_residency();
            draw_layers();
            draw_map();
            draw_cells();
            draw_details();
        }

        ImGui::End();
    }

private:
    static void draw_minimap(EditorContext& context, MosaicView& view, const CellGrid& grid,
                             const WorldAsset& asset) {
        const ImVec2 available = ImGui::GetContentRegionAvail();
        f32 map_size = std::min(available.x, 340.0f);
        if (available.y > 80.0f) {
            // Keep the whole square visible in a short dock; otherwise the
            // overlay legend and the grid bottom clip below the window.
            map_size = std::min(map_size, std::max(140.0f, available.y - 36.0f));
        }
        map_size = std::max(140.0f, map_size);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##mosaic_minimap", ImVec2(map_size, map_size));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin,
                            ImVec2(origin.x + map_size, origin.y + map_size),
                            IM_COL32(18, 19, 24, 255));

        const i32 units_x = std::max(1, view.minimap_units_x());
        const i32 units_z = std::max(1, view.minimap_units_z());
        const f32 span_x = map_size / static_cast<f32>(units_x);
        const f32 span_z = map_size / static_cast<f32>(units_z);
        const i32 group = static_cast<i32>(std::max(1u, view.hlod_group_cells()));

        for (i32 unit_x = 0; unit_x < units_x; ++unit_x) {
            for (i32 unit_z = 0; unit_z < units_z; ++unit_z) {
                ImU32 color = state_color(CellStreamState::Unloaded);
                bool has_proxy = false;
                f32 proxy_alpha = 0.0f;
                if (view.grid_level() == MosaicGridLevel::HlodGroup) {
                    // Aggregate the group: any loaded cell wins, then loading,
                    // then a resident proxy. The minimap is a residency map,
                    // not a per-cell exact render.
                    CellStreamState aggregate = CellStreamState::Unloaded;
                    for (i32 dx = 0; dx < group; ++dx) {
                        for (i32 dz = 0; dz < group; ++dz) {
                            const CellCoord cell{unit_x * group + dx, unit_z * group + dz};
                            if (!grid.contains(cell)) {
                                continue;
                            }
                            const CellStreamState state = view.cell_state(cell);
                            if (state == CellStreamState::Failed) {
                                aggregate = CellStreamState::Failed;
                            } else if (state == CellStreamState::Loaded &&
                                       aggregate != CellStreamState::Failed) {
                                aggregate = CellStreamState::Loaded;
                            } else if (state == CellStreamState::Loading &&
                                       aggregate == CellStreamState::Unloaded) {
                                aggregate = CellStreamState::Loading;
                            }
                            has_proxy = has_proxy || view.cell_has_proxy(cell);
                            proxy_alpha = std::max(proxy_alpha, view.cell_proxy_alpha(cell));
                        }
                    }
                    color = state_color(aggregate);
                } else {
                    const CellCoord cell{unit_x, unit_z};
                    if (grid.contains(cell)) {
                        color = state_color(view.cell_state(cell));
                        has_proxy = view.cell_has_proxy(cell);
                        proxy_alpha = view.cell_proxy_alpha(cell);
                    }
                }
                if (color == state_color(CellStreamState::Unloaded) && has_proxy) {
                    color = IM_COL32(58, 96, 178,
                                     static_cast<int>(40.0f + 170.0f *
                                                         std::clamp(proxy_alpha, 0.0f, 1.0f)));
                }
                const ImVec2 min{origin.x + static_cast<f32>(unit_x) * span_x,
                                 origin.y + static_cast<f32>(unit_z) * span_z};
                const ImVec2 max{min.x + span_x - 0.5f, min.y + span_z - 0.5f};
                draw->AddRectFilled(min, max, color);
            }
        }

        // Streaming rings around the primary source.
        const CellCoord source_cell = grid.cell_at(view.source_position());
        const MosaicMinimapRect source_rect = view.minimap_cell_rect(source_cell, map_size);
        const ImVec2 source_point{origin.x + source_rect.x + source_rect.width * 0.5f,
                                  origin.y + source_rect.y + source_rect.height * 0.5f};
        const StreamingFocus& focus = view.primary_focus();
        const f32 unit_pixels = std::min(span_x, span_z);
        const auto ring = [&](i32 radius, ImU32 color) {
            if (radius <= 0) {
                return;
            }
            const f32 extent = static_cast<f32>(radius) * unit_pixels;
            draw->AddRect(ImVec2(source_point.x - extent, source_point.y - extent),
                          ImVec2(source_point.x + extent, source_point.y + extent), color, 0.0f,
                          0, 1.0f);
        };
        ring(focus.load_radius, IM_COL32(250, 250, 250, 190));
        ring(focus.unload_radius, IM_COL32(250, 250, 250, 90));
        ring(focus.hlod_radius, IM_COL32(90, 150, 250, 150));

        // Camera/streaming source marker and velocity vector.
        draw->AddCircleFilled(source_point, std::max(2.5f, unit_pixels * 0.55f),
                              IM_COL32(255, 214, 64, 255));
        if (view.debug()) {
            const Vec3 velocity = view.source_velocity();
            const f32 speed = std::sqrt(dot(velocity, velocity));
            if (speed > 0.01f) {
                const Vec3 direction = velocity * (1.0f / speed);
                draw->AddLine(source_point,
                              ImVec2(source_point.x + direction.x * unit_pixels * 6.0f,
                                     source_point.y + direction.z * unit_pixels * 6.0f),
                              IM_COL32(255, 120, 40, 230), 2.0f);
            }
            const CellCoord predicted = grid.cell_at(view.primary_focus().predicted);
            const MosaicMinimapRect predicted_rect = view.minimap_cell_rect(predicted, map_size);
            draw->AddRect(ImVec2(origin.x + predicted_rect.x, origin.y + predicted_rect.y),
                          ImVec2(origin.x + predicted_rect.x + predicted_rect.width,
                                 origin.y + predicted_rect.y + predicted_rect.height),
                          IM_COL32(255, 120, 40, 220), 0.0f, 0, 1.5f);
        }

        if (view.has_selection()) {
            const MosaicMinimapRect selected = view.minimap_cell_rect(view.selected_cell(), map_size);
            draw->AddRect(ImVec2(origin.x + selected.x, origin.y + selected.y),
                          ImVec2(origin.x + selected.x + selected.width,
                                 origin.y + selected.y + selected.height),
                          IM_COL32(255, 255, 255, 240), 0.0f, 0, 2.0f);
        }

        if (ImGui::IsItemHovered()) {
            const ImVec2 mouse = ImGui::GetMousePos();
            const CellCoord cell =
                view.minimap_cell_at(mouse.x - origin.x, mouse.y - origin.y, map_size);
            if (grid.contains(cell)) {
                ImGui::BeginTooltip();
                ImGui::Text("cell (%d, %d)", cell.x, cell.z);
                ImGui::Text("state: %s", state_label(view.cell_state(cell)));
                ImGui::Text("actors: %zu", asset.actor_count_in_cell(cell));
                ImGui::Text("proxy: %s (%.2f)", view.cell_has_proxy(cell) ? "yes" : "no",
                            static_cast<double>(view.cell_proxy_alpha(cell)));
                ImGui::Text("in source ring: %s", view.cell_in_source_range(cell) ? "yes" : "no");
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    view.select_cell(cell);
                    context.status = "Mosaic: selected cell (" + std::to_string(cell.x) + ", " +
                                     std::to_string(cell.z) + ")";
                }
                ImGui::EndTooltip();
            }
        }
        ImGui::TextDisabled("green loaded  yellow loading  red failed  blue HLOD proxy");
        ImGui::TextDisabled("white: source load/unload ring  blue: HLOD ring  box: selection");
    }

    static void draw_cell_list(MosaicView& view, const WorldAsset& asset) {
        const std::vector<CellCoord> cells = view.filtered_cells();
        ImGui::Text("%s: %zu cell(s)", filter_label(view.cell_filter()), cells.size());
        const float list_height = std::max(90.0f, ImGui::GetTextLineHeightWithSpacing() * 7.0f);
        if (ImGui::BeginChild("mosaic_cells", ImVec2(0.0f, list_height), true)) {
            constexpr usize kMaxRows = 256;
            const usize rows = std::min(cells.size(), kMaxRows);
            for (usize index = 0; index < rows; ++index) {
                const CellCoord& cell = cells[index];
                const std::string label =
                    "(" + std::to_string(cell.x) + ", " + std::to_string(cell.z) + ")  " +
                    state_label(view.cell_state(cell)) + "  " +
                    std::to_string(asset.actor_count_in_cell(cell)) + " actor(s)";
                if (ImGui::Selectable(label.c_str(), view.has_selection() &&
                                                         view.selected_cell() == cell)) {
                    view.select_cell(cell);
                }
            }
            if (cells.size() > rows) {
                ImGui::TextDisabled("... %zu more (narrow the filter)", cells.size() - rows);
            }
            if (cells.empty()) {
                ImGui::TextDisabled("No cells match this filter.");
            }
        }
        ImGui::EndChild();
    }

    static void draw_detail(MosaicView& view, const CellGrid& grid, const WorldAsset& asset) {
        if (!view.has_selection()) {
            ImGui::TextDisabled("Click a minimap cell or a row above to inspect it.");
            return;
        }
        const CellCoord& cell = view.selected_cell();
        ImGui::Text("Cell (%d, %d) at (%.1f, %.1f)", cell.x, cell.z,
                    static_cast<double>(grid.cell_origin(cell).x),
                    static_cast<double>(grid.cell_origin(cell).z));
        ImGui::Text("state: %s   dirty: %s", state_label(view.cell_state(cell)),
                    view.partition()->is_dirty(cell) ? "yes" : "no");
        ImGui::Text("actors: %zu   HLOD proxy: %s (%.2f)", asset.actor_count_in_cell(cell),
                    view.cell_has_proxy(cell) ? "yes" : "no",
                    static_cast<double>(view.cell_proxy_alpha(cell)));
        ImGui::Text("in source ring: %s", view.cell_in_source_range(cell) ? "yes" : "no");
        if (view.debug()) {
            ImGui::Text("owned entities: %zu", view.partition()->owned_entities(cell).size());
            std::vector<std::string> layers;
            for (const u32 index : asset.actors_in_cell(cell)) {
                for (const std::string& layer : asset.actors()[index].layers) {
                    if (std::find(layers.begin(), layers.end(), layer) == layers.end()) {
                        layers.push_back(layer);
                    }
                }
            }
            ImGui::Text("authored layers:");
            for (const std::string& layer : layers) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", layer.c_str());
            }
            if (layers.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("none");
            }
        }
        if (ImGui::SmallButton("Clear selection")) {
            view.clear_selection();
        }
    }
};

const char* mosaic_panel_name() {
    return "Mosaic";
}

std::unique_ptr<Panel> make_mosaic_panel() {
    return std::make_unique<MosaicPanel>();
}

} // namespace whale::editor
