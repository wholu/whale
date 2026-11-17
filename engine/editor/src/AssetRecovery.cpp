#include "whale/editor/AssetRecovery.h"

#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"

#include <array>
#include <cctype>
#include <mutex>
#include <string_view>
#include <system_error>
#include <utility>

namespace whale::editor {
namespace {

void append_u32(std::vector<u8>& bytes, u32 value) {
    for (u32 index = 0; index < 4; ++index) {
        bytes.push_back(static_cast<u8>(value >> (index * 8)));
    }
}

void append_string(std::vector<u8>& bytes, const std::string& value) {
    append_u32(bytes, static_cast<u32>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}

bool read_u32(std::span<const u8> bytes, usize& position, u32& value) {
    if (bytes.size() - position < 4) {
        return false;
    }
    value = 0;
    for (u32 index = 0; index < 4; ++index) {
        value |= static_cast<u32>(bytes[position + index]) << (index * 8);
    }
    position += 4;
    return true;
}

bool read_string(std::span<const u8> bytes, usize& position, std::string& value) {
    u32 length = 0;
    if (!read_u32(bytes, position, length)) {
        return false;
    }
    if (length > bytes.size() - position) {
        return false;
    }
    value.assign(reinterpret_cast<const char*>(bytes.data() + position), length);
    position += length;
    return true;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

std::filesystem::path canonicalize(const std::filesystem::path& path) {
    std::error_code code;
    std::filesystem::path canonical = std::filesystem::weakly_canonical(path, code);
    if (!code) {
        return canonical;
    }
    code.clear();
    canonical = std::filesystem::absolute(path, code);
    return code ? path.lexically_normal() : canonical.lexically_normal();
}

// The rename guard only rewrites project-relative paths. Both separator styles
// are accepted on input and normalized to '/'; the original spelling of every
// preserved segment is retained in the output.
std::string normalize_separators(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const char character : value) {
        out.push_back(character == '\\' ? '/' : character);
    }
    return out;
}

std::vector<std::string_view> split_segments(std::string_view value) {
    std::vector<std::string_view> segments;
    usize begin = 0;
    while (begin < value.size()) {
        while (begin < value.size() && value[begin] == '/') {
            ++begin;
        }
        if (begin >= value.size()) {
            break;
        }
        const usize end = value.find('/', begin);
        const usize stop = end == std::string_view::npos ? value.size() : end;
        segments.push_back(value.substr(begin, stop - begin));
        begin = stop;
    }
    return segments;
}

std::string join_segments(const std::vector<std::string_view>& segments) {
    std::string out;
    for (const std::string_view segment : segments) {
        if (!out.empty()) {
            out.push_back('/');
        }
        out.append(segment);
    }
    return out;
}

bool same_segment(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (usize index = 0; index < lhs.size(); ++index) {
        unsigned char left = static_cast<unsigned char>(lhs[index]);
        unsigned char right = static_cast<unsigned char>(rhs[index]);
#ifdef _WIN32
        left = static_cast<unsigned char>(std::tolower(left));
        right = static_cast<unsigned char>(std::tolower(right));
#endif
        if (left != right) {
            return false;
        }
    }
    return true;
}

bool same_segments(const std::vector<std::string_view>& lhs,
                   const std::vector<std::string_view>& rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (usize index = 0; index < lhs.size(); ++index) {
        if (!same_segment(lhs[index], rhs[index])) {
            return false;
        }
    }
    return true;
}

bool usable_project_relative(std::string_view value) {
    if (value.empty()) {
        return false;
    }
    const std::string normalized = normalize_separators(value);
    if (normalized.empty() || normalized.front() == '/') {
        return false;
    }
    if (normalized.size() > 1 && normalized[1] == ':' &&
        std::isalpha(static_cast<unsigned char>(normalized.front())) != 0) {
        return false;
    }
    const std::vector<std::string_view> segments = split_segments(normalized);
    if (segments.empty()) {
        return false;
    }
    for (const std::string_view segment : segments) {
        if (segment == "..") {
            return false;
        }
    }
    return true;
}

bool rewrite_segment_prefix(std::string& path, const std::vector<std::string_view>& old_segments,
                            const std::vector<std::string_view>& new_segments) {
    if (path.empty() || old_segments.empty()) {
        return false;
    }
    const std::string normalized = normalize_separators(path);
    if (normalized.empty() || normalized.front() == '/') {
        return false; // absolute or foreign path: never rewritten
    }
    if (normalized.size() > 1 && normalized[1] == ':' &&
        std::isalpha(static_cast<unsigned char>(normalized.front())) != 0) {
        return false;
    }
    const std::vector<std::string_view> segments = split_segments(normalized);
    if (segments.size() < old_segments.size()) {
        return false;
    }
    for (usize index = 0; index < old_segments.size(); ++index) {
        if (!same_segment(segments[index], old_segments[index])) {
            return false;
        }
    }
    std::string replacement = join_segments(new_segments);
    for (usize index = old_segments.size(); index < segments.size(); ++index) {
        replacement.push_back('/');
        replacement.append(segments[index]);
    }
    if (replacement == path) {
        return false;
    }
    path = std::move(replacement);
    return true;
}

// Remembered by attach/scan/apply and the dialog so the codec can resolve a
// stored project-relative path without changing its read-only caller signature.
std::mutex& root_mutex() {
    static std::mutex mutex;
    return mutex;
}
std::filesystem::path& root_latch() {
    static std::filesystem::path root;
    return root;
}

} // namespace

std::vector<u8> encode_asset_reference(const EditorAssetRefComponent& reference) {
    std::vector<u8> bytes;
    append_u32(bytes, reference.kind);
    append_u32(bytes, reference.status);
    append_string(bytes, reference.source_path);
    append_string(bytes, reference.resolved_path);
    return bytes;
}

bool decode_asset_reference(std::span<const u8> bytes, EditorAssetRefComponent& reference) {
    reference = EditorAssetRefComponent{};
    usize position = 0;
    if (!read_u32(bytes, position, reference.kind) ||
        !read_u32(bytes, position, reference.status) ||
        !read_string(bytes, position, reference.source_path) ||
        !read_string(bytes, position, reference.resolved_path)) {
        reference = EditorAssetRefComponent{};
        return false;
    }
    return position == bytes.size();
}

SceneComponentCodec make_editor_asset_ref_codec(Scene& scene) {
    SceneComponentCodec codec;
    codec.name = "EditorAssetRefComponent";
    codec.version = 1;
    codec.save = [&scene](Entity entity, std::vector<u8>& payload) {
        const EditorAssetRefComponent* reference =
            scene.registry().try_get<EditorAssetRefComponent>(entity);
        if (reference == nullptr) {
            return false;
        }
        payload = encode_asset_reference(*reference);
        return true;
    };
    codec.load = [&scene](Entity entity, std::span<const u8> payload) {
        EditorAssetRefComponent reference;
        if (!decode_asset_reference(payload, reference) || !scene.registry().valid(entity)) {
            return false;
        }
        if (asset_reference_remap_enabled() &&
            reference.status == static_cast<u32>(AssetRefStatus::Resolved)) {
            // A previously resolved export is stale when its stored path no
            // longer names a file. Returning false makes the serializer emit
            // one warning for this component and continue with its siblings.
            // Unresolved references stay live for the recovery dialog, and
            // Ignored decisions are intentionally never second-guessed.
            const std::filesystem::path root = asset_reference_root();
            if (!root.empty()) {
                const std::filesystem::path stored = asset_reference_path(reference);
                const std::filesystem::path absolute =
                    stored.is_absolute() ? stored : root / stored;
                std::error_code code;
                if (!stored.empty() && !std::filesystem::is_regular_file(absolute, code)) {
                    asset_reference_remap_detail::stale_skips_counter().fetch_add(
                        1, std::memory_order_relaxed);
                    return false;
                }
            }
        }
        (void)scene.registry().emplace_or_replace<EditorAssetRefComponent>(entity,
                                                                          std::move(reference));
        return true;
    };
    return codec;
}

std::string make_project_relative(const std::filesystem::path& root,
                                  const std::filesystem::path& file) {
    if (root.empty()) {
        return file.lexically_normal().generic_string();
    }
    const std::filesystem::path canonical_root = canonicalize(root);
    const std::filesystem::path canonical_file = canonicalize(file);
    const std::filesystem::path relative = canonical_file.lexically_relative(canonical_root);
    if (relative.empty()) {
        return canonical_file.generic_string();
    }
    for (const std::filesystem::path& part : relative) {
        if (part == "..") {
            return canonical_file.generic_string();
        }
    }
    return relative.generic_string();
}

void set_asset_reference_root(const std::filesystem::path& root) {
    if (!asset_reference_remap_enabled()) {
        return;
    }
    std::lock_guard<std::mutex> lock(root_mutex());
    root_latch() = root;
}

std::filesystem::path asset_reference_root() {
    std::lock_guard<std::mutex> lock(root_mutex());
    return root_latch();
}

void attach_asset_reference(Scene& scene, Entity entity, const std::filesystem::path& source,
                            const std::filesystem::path& root, u32 kind) {
    set_asset_reference_root(root);
    if (!scene.registry().valid(entity)) {
        return;
    }
    EditorAssetRefComponent reference;
    reference.kind = kind;
    reference.source_path = make_project_relative(root, source);
    std::error_code code;
    reference.status = std::filesystem::is_regular_file(source, code)
                           ? static_cast<u32>(AssetRefStatus::Resolved)
                           : static_cast<u32>(AssetRefStatus::Unresolved);
    (void)scene.registry().emplace_or_replace<EditorAssetRefComponent>(entity,
                                                                      std::move(reference));
}

std::filesystem::path asset_reference_path(const EditorAssetRefComponent& reference) {
    return std::filesystem::path(reference.resolved_path.empty() ? reference.source_path
                                                                 : reference.resolved_path);
}

std::vector<MissingReference> scan_missing_references(Scene& scene,
                                                      const std::filesystem::path& root) {
    set_asset_reference_root(root);
    std::vector<MissingReference> missing;
    for (Entity entity : scene.registry().entities()) {
        const EditorAssetRefComponent* reference =
            scene.registry().try_get<EditorAssetRefComponent>(entity);
        if (reference == nullptr) {
            continue;
        }
        if (reference->status == static_cast<u32>(AssetRefStatus::Ignored)) {
            continue;
        }
        const std::filesystem::path relative = asset_reference_path(*reference);
        const std::filesystem::path absolute =
            relative.is_absolute() ? relative : root / relative;
        std::error_code code;
        if (std::filesystem::is_regular_file(absolute, code)) {
            continue;
        }
        MissingReference record;
        record.entity = entity;
        record.source_path = reference->source_path;
        record.resolved_path = reference->resolved_path;
        missing.push_back(std::move(record));
    }
    return missing;
}

bool apply_asset_recovery(Scene& scene, Entity entity, AssetRecoveryAction action,
                          const std::filesystem::path& chosen,
                          const std::filesystem::path& root, std::string* error) {
    set_asset_reference_root(root);
    EditorAssetRefComponent* reference =
        scene.registry().try_get<EditorAssetRefComponent>(entity);
    if (reference == nullptr) {
        set_error(error, "the entity has no asset reference to resolve");
        return false;
    }
    if (action == AssetRecoveryAction::Ignore) {
        reference->status = static_cast<u32>(AssetRefStatus::Ignored);
        reference->resolved_path.clear();
        return true;
    }
    if (chosen.empty()) {
        set_error(error, "no replacement file was chosen");
        return false;
    }
    const std::filesystem::path candidate = chosen.is_absolute() ? chosen : root / chosen;
    std::error_code code;
    if (!std::filesystem::is_regular_file(candidate, code)) {
        set_error(error, "replacement file does not exist: '" + candidate.string() + "'");
        return false;
    }
    const std::string new_path = make_project_relative(root, candidate);
    reference->status = static_cast<u32>(AssetRefStatus::Resolved);
    bool changed = false;
    if (asset_reference_remap_enabled()) {
        // The source path is the persisted export; rewrite it across the
        // rename instead of leaving a stale path in the saved document.
        // Copy first: the helper writes the very string the view would alias.
        const std::string old_path = reference->source_path;
        if (apply_asset_reference_remap(*reference, old_path, new_path, changed) && changed) {
            asset_reference_remap_detail::applied_renames_counter().fetch_add(
                1, std::memory_order_relaxed);
        }
    }
    // Locate always records the chosen path, with or without the guard.
    reference->resolved_path = new_path;
    return true;
}

bool remap_asset_reference(std::string& source_path, std::string& resolved_path,
                           std::string_view old_path, std::string_view new_path, bool& changed) {
    changed = false;
    if (!usable_project_relative(old_path) || !usable_project_relative(new_path)) {
        return false;
    }
    const std::string old_normalized = normalize_separators(old_path);
    const std::string new_normalized = normalize_separators(new_path);
    const std::vector<std::string_view> old_segments = split_segments(old_normalized);
    const std::vector<std::string_view> new_segments = split_segments(new_normalized);
    // Renaming a path onto itself is always a no-op, even if the caller spelled
    // the separators differently.
    if (same_segments(old_segments, new_segments)) {
        return true;
    }
    const bool source_changed = rewrite_segment_prefix(source_path, old_segments, new_segments);
    const bool resolved_changed =
        rewrite_segment_prefix(resolved_path, old_segments, new_segments);
    changed = source_changed || resolved_changed;
    return true;
}

bool apply_asset_reference_remap(EditorAssetRefComponent& reference, std::string_view old_path,
                                 std::string_view new_path, bool& changed) {
    changed = false;
    if (!asset_reference_remap_enabled() ||
        reference.status == static_cast<u32>(AssetRefStatus::Ignored)) {
        return false;
    }
    // Copy the rename spec: a host may pass a view into one of the strings
    // the helper is about to rewrite.
    const std::string old_copy(old_path);
    const std::string new_copy(new_path);
    const bool valid = remap_asset_reference(reference.source_path, reference.resolved_path,
                                             old_copy, new_copy, changed);
    if (changed) {
        asset_reference_remap_detail::remaps_counter().fetch_add(1, std::memory_order_relaxed);
    } else {
        asset_reference_remap_detail::no_ops_counter().fetch_add(1, std::memory_order_relaxed);
    }
    return valid;
}

} // namespace whale::editor
