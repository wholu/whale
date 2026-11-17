#pragma once

#include "whale/editor/AssetDatabase.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// UI-independent content browser query state. The panel owns one of these so
// search, folder, and type filtering can be unit tested without ImGui.
struct ContentBrowserState {
    std::filesystem::path folder; // relative to the asset root; empty = root
    std::string search;
    std::optional<AssetKind> filter;
    bool recursive = false;
};

// Immediate child folders of `folder`, sorted by path. Folders are inferred from
// file paths, so no extra directory scan is needed.
[[nodiscard]] std::vector<std::filesystem::path> child_folders(const AssetDatabase& database,
                                                               const std::filesystem::path& folder);
[[nodiscard]] std::vector<std::filesystem::path> all_folders(const AssetDatabase& database);

// "Assets / demo / textures" for the breadcrumb row.
[[nodiscard]] std::string make_breadcrumb(const std::filesystem::path& folder);

// Entries visible for the current folder + search + type filter. Sorted by path
// by default; when the process-wide ranked-search gate is enabled, exact and
// prefix hits move ahead of other substring hits while folder/type filtering
// and this signature stay unchanged.
[[nodiscard]] std::vector<const AssetEntry*> visible_entries(const AssetDatabase& database,
                                                             const ContentBrowserState& state);

// Keeps a user-entered relative folder inside the asset tree. Traversal or an
// absolute path falls back to the root instead of escaping the scan.
[[nodiscard]] std::filesystem::path normalize_folder(const std::filesystem::path& folder);

} // namespace whale::editor
