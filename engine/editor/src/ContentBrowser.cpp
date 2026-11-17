#include "whale/editor/ContentBrowser.h"

#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace whale::editor {
namespace {

std::string lower_ascii(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool is_under(const std::filesystem::path& relative, const std::filesystem::path& folder) {
    if (folder.empty()) {
        return true;
    }
    const std::filesystem::path parent = normalize_folder(relative.parent_path());
    if (parent == folder) {
        return true;
    }
    const std::filesystem::path relative_to_folder = parent.lexically_relative(folder);
    if (relative_to_folder.empty()) {
        return false;
    }
    for (const std::filesystem::path& part : relative_to_folder) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

} // namespace

std::filesystem::path normalize_folder(const std::filesystem::path& folder) {
    if (folder.empty()) {
        return {};
    }
    if (folder.is_absolute() || folder.has_root_name()) {
        return {};
    }
    std::filesystem::path normalized = folder.lexically_normal();
    for (const std::filesystem::path& part : normalized) {
        if (part == "..") {
            return {};
        }
    }
    if (normalized == ".") {
        return {};
    }
    return normalized;
}

std::vector<std::filesystem::path> all_folders(const AssetDatabase& database) {
    std::set<std::filesystem::path> folders;
    for (const AssetEntry& entry : database.entries()) {
        std::filesystem::path parent = normalize_folder(entry.relative.parent_path());
        while (!parent.empty()) {
            folders.insert(parent);
            parent = normalize_folder(parent.parent_path());
        }
    }
    return {folders.begin(), folders.end()};
}

std::vector<std::filesystem::path> child_folders(const AssetDatabase& database,
                                                 const std::filesystem::path& folder) {
    const std::filesystem::path normalized = normalize_folder(folder);
    std::vector<std::filesystem::path> children;
    for (const std::filesystem::path& candidate : all_folders(database)) {
        if (normalize_folder(candidate.parent_path()) == normalized) {
            children.push_back(candidate);
        }
    }
    std::sort(children.begin(), children.end());
    return children;
}

std::string make_breadcrumb(const std::filesystem::path& folder) {
    std::string out = "Assets";
    const std::filesystem::path normalized = normalize_folder(folder);
    for (const std::filesystem::path& part : normalized) {
        out += " / ";
        out += part.generic_string();
    }
    return out;
}

std::vector<const AssetEntry*> visible_entries(const AssetDatabase& database,
                                               const ContentBrowserState& state) {
    const std::filesystem::path folder = normalize_folder(state.folder);
    const std::string search = lower_ascii(state.search);
    // Opt-in ranked search:
    // exact and prefix hits must not fall past the panel's visible cutoff. With
    // the gate off this function keeps its original substring filter and sort.
    const bool ranked = ranked_asset_search_enabled() && !state.search.empty();
    std::vector<const AssetEntry*> visible;
    for (const AssetEntry& entry : database.entries()) {
        const std::string extension = entry.relative.extension().string();
        if (extension == ".whalemeta" || whale::core::is_atomic_temp(entry.relative)) {
            continue;
        }
        const std::filesystem::path relative = entry.relative.lexically_normal();
        const std::filesystem::path parent = normalize_folder(relative.parent_path());
        const bool in_folder =
            state.recursive ? is_under(relative, folder) : parent == folder;
        if (!in_folder) {
            continue;
        }
        if (state.filter.has_value() && entry.kind != *state.filter) {
            continue;
        }
        if (!search.empty() && !ranked) {
            const std::string haystack = lower_ascii(relative.generic_string());
            const std::string filename = lower_ascii(relative.filename().string());
            if (haystack.find(search) == std::string::npos &&
                filename.find(search) == std::string::npos) {
                continue;
            }
        }
        visible.push_back(&entry);
    }
    if (ranked) {
        return ranked_asset_entries(visible, state.search);
    }
    std::sort(visible.begin(), visible.end(), [](const AssetEntry* a, const AssetEntry* b) {
        return a->relative.generic_string() < b->relative.generic_string();
    });
    return visible;
}

} // namespace whale::editor
