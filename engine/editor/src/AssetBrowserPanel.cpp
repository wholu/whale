#include "whale/editor/EditorContext.h"

#include "whale/editor/AssetMeta.h"
#include "whale/editor/ContentBrowser.h"
#include "whale/editor/EditorScene.h"
#include "whale/editor/EditorState.h"
#include "whale/editor/ThumbnailCache.h"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace whale::editor {
namespace {

class AssetBrowserPanel final : public Panel {
public:
    const char* name() const override { return asset_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.assets) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.assets)) {
            ImGui::End();
            return;
        }
        if (context.browser == nullptr) {
            ImGui::TextDisabled("Content browser state is not bound.");
            ImGui::End();
            return;
        }

        ContentBrowserState& browser = *context.browser;
        if (search_[0] == '\0' && !browser.search.empty()) {
            std::snprintf(search_, sizeof(search_), "%s", browser.search.c_str());
        }

        if (ImGui::Button("Import...")) {
            if (context.request_import) {
                context.request_import();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) {
            context.assets.refresh();
            hashes_.clear();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", context.assets.root().string().c_str());

        ImGui::SetNextItemWidth(190.0f);
        if (ImGui::InputTextWithHint("##asset_search", "Search assets...", search_, sizeof(search_))) {
            browser.search = search_;
        }
        ImGui::SameLine();
        draw_type_filter(browser);
        ImGui::SameLine();
        ImGui::Checkbox("Recursive", &browser.recursive);
        ImGui::SameLine();
        ImGui::TextDisabled("%zu files", context.assets.entries().size());

        ImGui::Separator();
        if (!browser.folder.empty()) {
            if (ImGui::SmallButton("Up")) {
                browser.folder = normalize_folder(browser.folder.parent_path());
            }
            ImGui::SameLine();
        }
        ImGui::TextUnformatted(make_breadcrumb(browser.folder).c_str());

        const f32 tree_width = std::clamp(ImGui::GetContentRegionAvail().x * 0.26f, 120.0f, 240.0f);
        if (ImGui::BeginChild("##asset_folders", ImVec2(tree_width, 0.0f),
                              ImGuiChildFlags_Borders)) {
            draw_folder_tree(context, browser, {});
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("##asset_files", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
            draw_tiles(context, browser);
        }
        ImGui::EndChild();
        ImGui::End();
    }

private:
    struct CachedHash {
        u64 size = 0;
        asset::Hash128 hash;
    };

    static ImVec4 kind_color(AssetKind kind) {
        switch (kind) {
        case AssetKind::Gltf:
            return ImVec4(0.36f, 0.62f, 0.92f, 1.0f);
        case AssetKind::Image:
            return ImVec4(0.36f, 0.82f, 0.56f, 1.0f);
        case AssetKind::Scene:
            return ImVec4(0.92f, 0.74f, 0.30f, 1.0f);
        case AssetKind::Prefab:
            return ImVec4(0.86f, 0.55f, 0.32f, 1.0f);
        case AssetKind::Material:
            return ImVec4(0.82f, 0.42f, 0.72f, 1.0f);
        case AssetKind::Text:
            return ImVec4(0.62f, 0.65f, 0.72f, 1.0f);
        case AssetKind::Unknown:
            return ImVec4(0.45f, 0.47f, 0.52f, 1.0f);
        }
        return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    }

    static void draw_type_filter(ContentBrowserState& browser) {
        constexpr AssetKind kKinds[] = {AssetKind::Gltf, AssetKind::Image, AssetKind::Scene,
                                        AssetKind::Prefab, AssetKind::Material, AssetKind::Text,
                                        AssetKind::Unknown};
        const char* current = browser.filter.has_value()
                                  ? AssetDatabase::kind_name(*browser.filter).data()
                                  : "All types";
        ImGui::SetNextItemWidth(120.0f);
        if (ImGui::BeginCombo("##asset_type", current)) {
            if (ImGui::Selectable("All types", !browser.filter.has_value())) {
                browser.filter.reset();
            }
            for (const AssetKind kind : kKinds) {
                const bool selected = browser.filter.has_value() && *browser.filter == kind;
                if (ImGui::Selectable(AssetDatabase::kind_name(kind).data(), selected)) {
                    browser.filter = kind;
                }
            }
            ImGui::EndCombo();
        }
    }

    void draw_folder_tree(EditorContext& context, ContentBrowserState& browser,
                          const std::filesystem::path& folder) {
        const std::vector<std::filesystem::path> children =
            child_folders(context.assets, folder);
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                                   ImGuiTreeNodeFlags_SpanAvailWidth;
        if (folder == browser.folder) {
            flags |= ImGuiTreeNodeFlags_Selected;
        }
        if (folder.empty()) {
            flags |= ImGuiTreeNodeFlags_DefaultOpen;
        }
        if (children.empty()) {
            flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }

        const std::string label = folder.empty() ? "Assets" : folder.filename().string();
        ImGui::PushID(folder.generic_string().c_str());
        const bool open = ImGui::TreeNodeEx("##folder", flags, "%s", label.c_str());
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
            browser.folder = folder;
        }
        if (open) {
            for (const std::filesystem::path& child : children) {
                draw_folder_tree(context, browser, child);
            }
            if (!(flags & ImGuiTreeNodeFlags_NoTreePushOnOpen)) {
                ImGui::TreePop();
            }
        }
        ImGui::PopID();
    }

    asset::Hash128 content_hash(const AssetEntry& entry) {
        const std::string key = entry.relative.generic_string();
        const auto found = hashes_.find(key);
        if (found != hashes_.end() && found->second.size == entry.size) {
            return found->second.hash;
        }
        asset::Hash128 hash;
        u64 size = 0;
        if (!hash_source_file(entry.path, hash, size, nullptr)) {
            hash = asset::hash128(key);
        }
        hashes_[key] = CachedHash{entry.size, hash};
        return hash;
    }

    void draw_tiles(EditorContext& context, ContentBrowserState& browser) {
        const std::vector<const AssetEntry*> entries =
            visible_entries(context.assets, browser);
        if (entries.empty()) {
            ImGui::Spacing();
            ImGui::TextDisabled("No assets match this folder and filter.");
            return;
        }

        const f32 available = ImGui::GetContentRegionAvail().x;
        const int columns = std::max(1, static_cast<int>(available / 210.0f));
        if (!ImGui::BeginTable("##asset_tiles", columns,
                               ImGuiTableFlags_SizingStretchSame |
                                   ImGuiTableFlags_NoSavedSettings)) {
            return;
        }
        for (const AssetEntry* entry : entries) {
            ImGui::TableNextColumn();
            draw_tile(context, *entry);
        }
        ImGui::EndTable();
    }

    void draw_tile(EditorContext& context, const AssetEntry& entry) {
        const std::string label = entry.relative.filename().string();
        ImGui::PushID(entry.relative.generic_string().c_str());

        const ThumbnailKey key{asset::make_asset_id(entry.relative.generic_string()),
                               content_hash(entry), entry.size};
        ThumbnailImage thumbnail = context.thumbnails != nullptr
                                       ? context.thumbnails->get_or_generate(key, entry.kind, 48)
                                       : ThumbnailCache::make_swatch(entry.kind, key.content_hash, 48);
        const ThumbnailColor color = ThumbnailCache::average_color(thumbnail);

        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(32.0f, 32.0f));
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        draw_list->AddRectFilled(min, max, IM_COL32(static_cast<int>(color.r * 255.0f),
                                                    static_cast<int>(color.g * 255.0f),
                                                    static_cast<int>(color.b * 255.0f), 255),
                                 4.0f);
        draw_list->AddRect(min, max, IM_COL32(18, 20, 24, 255), 4.0f, 0, 1.5f);
        const ImVec4 accent = kind_color(entry.kind);
        draw_list->AddRectFilled(ImVec2(min.x, max.y - 5.0f), max,
                                 IM_COL32(static_cast<int>(accent.x * 255.0f),
                                          static_cast<int>(accent.y * 255.0f),
                                          static_cast<int>(accent.z * 255.0f), 255),
                                 0.0f);
        ImGui::SameLine();

        const bool selected = selected_ == entry.path;
        if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick)) {
            selected_ = entry.path;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                if (entry.kind == AssetKind::Gltf) {
                    spawn_gltf(context, entry.path);
                } else if (entry.kind == AssetKind::Prefab &&
                           context.request_instantiate_prefab) {
                    context.request_instantiate_prefab(entry.path);
                }
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
            ImGui::SetTooltip("%s\n%s", entry.relative.generic_string().c_str(),
                              AssetDatabase::kind_name(entry.kind).data());
        }

        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            AssetDragPayload payload;
            payload.version = kAssetPayloadVersion;
            std::snprintf(payload.path, sizeof(payload.path), "%s", entry.path.string().c_str());
            ImGui::SetDragDropPayload(kAssetPayloadType, &payload, sizeof(payload));
            ImGui::Text("%s", label.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginPopupContextItem("##asset_context")) {
            std::filesystem::path meta = entry.path;
            meta += ".whalemeta";
            const bool imported = std::filesystem::is_regular_file(meta);
            if (imported && ImGui::MenuItem("Reimport")) {
                if (context.request_reimport) {
                    context.request_reimport(entry.path);
                }
            }
            if (entry.kind == AssetKind::Prefab && context.request_instantiate_prefab &&
                ImGui::MenuItem("Instantiate Prefab")) {
                context.request_instantiate_prefab(entry.path);
            }
            if (ImGui::MenuItem("Copy Path")) {
                ImGui::SetClipboardText(entry.path.string().c_str());
            }
            ImGui::Separator();
            ImGui::TextDisabled("%s  %llu bytes", AssetDatabase::kind_name(entry.kind).data(),
                                static_cast<unsigned long long>(entry.size));
            if (imported) {
                ImGui::TextDisabled("imported (.whalemeta)");
            }
            ImGui::Separator();
            ImGui::TextDisabled("Custom thumbnail (opt-in)");
            if (context.thumbnails == nullptr) {
                ImGui::TextDisabled("  unavailable");
            } else {
                if (ImGui::MenuItem("Capture from Preview")) {
                    // This panel captures the preview bytes it already holds; a
                    // full viewport readback is outside the asset-panel port. The
                    // cache API validates, caps and stores the record atomically.
                    ThumbnailImage source;
                    if (context.thumbnails->read_custom_thumbnail(key, source) !=
                        CustomThumbnailResult::Ok) {
                        source = thumbnail;
                    }
                    const CustomThumbnailResult result =
                        context.thumbnails->capture_custom_thumbnail(
                            key, static_cast<f32>(source.width), static_cast<f32>(source.height),
                            source.rgba, context.undo, "Capture Custom Thumbnail");
                    context.status = custom_thumbnail_result_name(result);
                }
                if (ImGui::MenuItem("Clear Custom Thumbnail")) {
                    const CustomThumbnailResult result = context.thumbnails->clear_custom_thumbnail(
                        key, context.undo, "Clear Custom Thumbnail");
                    context.status = custom_thumbnail_result_name(result);
                }
                if (ImGui::MenuItem("Export Custom Thumbnail...")) {
                    std::filesystem::path destination = entry.path;
                    destination += ".thumb.png";
                    const CustomThumbnailResult result =
                        context.thumbnails->export_custom_thumbnail(key, destination);
                    context.status = custom_thumbnail_result_name(result);
                }
                if (!context.thumbnails->custom_thumbnails_enabled()) {
                    ImGui::TextDisabled("  capture/clear/export: unavailable");
                }
            }
            ImGui::EndPopup();
        }
        ImGui::TextDisabled("%s", AssetDatabase::kind_name(entry.kind).data());
        ImGui::EndGroup();
        ImGui::PopID();
    }

    void spawn_gltf(EditorContext& context, const std::filesystem::path& path) {
        context.history.begin("Spawn glTF");
        const Entity entity = context.editor_scene.spawn_gltf(path, {0.0f, 0.5f, 0.0f});
        if (entity != kInvalidEntity) {
            (void)context.history.commit();
            context.document.mark_dirty();
            context.selection.set(entity);
            context.status = "Spawned " + path.filename().string();
        } else {
            context.history.cancel();
        }
    }

    std::filesystem::path selected_;
    char search_[256] = {};
    std::unordered_map<std::string, CachedHash> hashes_;
};

} // namespace

std::unique_ptr<Panel> make_asset_browser_panel() {
    return std::make_unique<AssetBrowserPanel>();
}

} // namespace whale::editor