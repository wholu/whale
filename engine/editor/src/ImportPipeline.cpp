#include "whale/editor/ImportPipeline.h"

#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <fstream>
#include <system_error>
#include <utility>

namespace whale::editor {
namespace {

std::string lower_extension(const std::filesystem::path& path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

bool has_dotdot_component(const std::filesystem::path& path) {
    for (const std::filesystem::path& part : path) {
        if (part == "..") {
            return true;
        }
    }
    return false;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
 *error = std::move(message);
    }
}

std::string importer_name(ImportKind kind) {
    switch (kind) {
    case ImportKind::Texture:
        return "texture";
    case ImportKind::Mesh:
        return "mesh";
    case ImportKind::Material:
        return "material";
    case ImportKind::Unknown:
        break;
    }
    return "unknown";
}

bool copy_file_atomic(const std::filesystem::path& source, const std::filesystem::path& destination,
                      std::string* error) {
    std::error_code code;
    if (!destination.parent_path().empty()) {
        std::filesystem::create_directories(destination.parent_path(), code);
        if (code) {
            set_error(error, "cannot create '" + destination.parent_path().string() + "': " +
                                 code.message());
            return false;
        }
    }

 // Stream into a host-unique sibling; a fixed `<dest>.tmp` let two importers truncate the
 // same file and publish a mixture of both sources.
    const std::filesystem::path temporary = whale::core::unique_sibling_path(destination);
    {
        std::ifstream input(source, std::ios::binary);
        if (!input) {
            set_error(error, "cannot open '" + source.string() + "'");
            return false;
        }
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            set_error(error, "cannot open '" + temporary.string() + "' for writing");
            return false;
        }
        std::array<char, 64 * 1024> buffer{};
        while (input) {
            input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const std::streamsize count = input.gcount();
            if (count > 0) {
                output.write(buffer.data(), count);
            }
        }
        if (input.bad() || !output.good()) {
            set_error(error, "failed while copying '" + source.string() + "'");
            output.close();
            std::filesystem::remove(temporary, code);
            return false;
        }
        output.close();
        if (!output) {
            set_error(error, "failed while closing '" + temporary.string() + "'");
            std::filesystem::remove(temporary, code);
            return false;
        }
    }

    if (!whale::core::replace_file_atomic(temporary, destination, error)) {
        std::filesystem::remove(temporary, code);
        return false;
    }
    return true;
}

} // namespace

void ImportPipeline::set_root(std::filesystem::path root) {
    root_ = canonicalize(root);
}

void ImportPipeline::set_cook_hook(std::function<void(const ImportResult&)> hook) {
    cook_hook_ = std::move(hook);
}

void ImportPipeline::set_cook_queue(std::filesystem::path queue_path) {
    cook_queue_ = std::move(queue_path);
}

SourcePreview ImportPipeline::preview_source(const std::filesystem::path& source,
                                             std::string* error) const {
    SourcePreview preview;
    preview.kind = classify_import_kind(source.string());
    if (preview.kind == ImportKind::Unknown) {
        set_error(error, "unsupported import source '" + source.string() + "'");
        return preview;
    }
    if (!std::filesystem::is_regular_file(source)) {
        set_error(error, "source file does not exist: '" + source.string() + "'");
        return preview;
    }

    std::string message;
    if (preview.kind == ImportKind::Texture) {
        asset::Image image;
        if (!asset::load_image(source, image, &message) || !image.valid()) {
            preview.message = message.empty() ? "failed to decode the image" : message;
            set_error(error, preview.message);
            return preview;
        }
        preview.width = image.width;
        preview.height = image.height;
        preview.valid = true;
        preview.message = std::to_string(image.width) + " x " + std::to_string(image.height);
    } else if (preview.kind == ImportKind::Mesh) {
        asset::Model model;
        if (!asset::load_gltf(source, model, &message) || !model.valid()) {
            preview.message = message.empty() ? "failed to load the glTF" : message;
            set_error(error, preview.message);
            return preview;
        }
        preview.vertex_count = model.vertices.size();
        preview.index_count = model.indices.size();
        preview.triangle_count = static_cast<u32>(model.indices.size() / 3);
        preview.submesh_count = static_cast<u32>(model.submeshes.size());
        preview.valid = true;
        preview.message = std::to_string(preview.triangle_count) + " triangles, " +
                          std::to_string(preview.vertex_count) + " vertices";
    } else {
        std::error_code code;
        const u64 size = std::filesystem::file_size(source, code);
        preview.valid = !code;
        preview.message = code ? "cannot read the material source"
                               : (std::to_string(size) + " bytes");
    }
    return preview;
}

asset::Hash128 ImportPipeline::options_hash(const ImportOptions& options) {
    return asset::hash128(canonical_import_options(options));
}

bool ImportPipeline::needs_reimport(const AssetMeta& meta, const std::filesystem::path& source,
                                    const ImportOptions& options) {
    if (meta.importer_version != kAssetImporterVersion) {
        return true;
    }
    if (meta.options_hash != options_hash(options)) {
        return true;
    }
    asset::Hash128 hash;
    u64 size = 0;
    if (!hash_source_file(source, hash, size, nullptr)) {
        return true;
    }
    return hash != meta.content_hash || size != meta.source_size;
}

std::filesystem::path ImportPipeline::canonicalize(const std::filesystem::path& path) {
    if (path.empty()) {
        return {};
    }
    std::error_code code;
    std::filesystem::path canonical = std::filesystem::weakly_canonical(path, code);
    if (!code) {
        return canonical;
    }
    code.clear();
    canonical = std::filesystem::absolute(path, code);
    return code ? path.lexically_normal() : canonical.lexically_normal();
}

bool ImportPipeline::is_within(const std::filesystem::path& root,
                               const std::filesystem::path& candidate) {
    if (root.empty()) {
        return false;
    }
    const std::filesystem::path canonical_root = canonicalize(root);
    const std::filesystem::path canonical_candidate = canonicalize(candidate);
    const std::filesystem::path relative = canonical_candidate.lexically_relative(canonical_root);
    if (relative.empty()) {
        return false;
    }
    for (const std::filesystem::path& part : relative) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

std::filesystem::path ImportPipeline::relative_to(const std::filesystem::path& root,
                                                  const std::filesystem::path& file) {
    if (root.empty()) {
        return file.lexically_normal();
    }
    const std::filesystem::path canonical_root = canonicalize(root);
    const std::filesystem::path canonical_file = canonicalize(file);
    const std::filesystem::path relative = canonical_file.lexically_relative(canonical_root);
    if (!relative.empty()) {
        for (const std::filesystem::path& part : relative) {
            if (part == "..") {
                return canonical_file.generic_string();
            }
        }
        return relative.generic_string();
    }
    return canonical_file.generic_string();
}

bool ImportPipeline::validate_destination(const std::filesystem::path& root,
                                          const std::filesystem::path& destination,
                                          std::filesystem::path& canonical, std::string* error) {
    if (root.empty()) {
        set_error(error, "the project asset root is not set");
        return false;
    }
    if (has_dotdot_component(destination)) {
        set_error(error, "destination may not contain '..'");
        return false;
    }
    const std::filesystem::path resolved =
        destination.empty() ? std::filesystem::path("imported")
                            : (destination.is_absolute() ? destination : root / destination);
    canonical = canonicalize(resolved);
    if (!is_within(root, canonical)) {
        set_error(error, "destination escapes the project asset root");
        return false;
    }
    std::error_code code;
    if (std::filesystem::exists(canonical, code) && !std::filesystem::is_directory(canonical, code)) {
        set_error(error, "destination is not a directory: '" + canonical.string() + "'");
        return false;
    }
    return true;
}

bool ImportPipeline::validate_asset_name(std::string_view name, std::string* error) {
    if (name.empty()) {
        set_error(error, "asset name is empty");
        return false;
    }
    if (name == "." || name == "..") {
        set_error(error, "asset name cannot be '.' or '..'");
        return false;
    }
    if (name.front() == ' ' || name.back() == ' ' || name.back() == '.') {
        set_error(error, "asset name cannot start with a space or end with a space or dot");
        return false;
    }
    for (const unsigned char character : name) {
        if (character < 0x20 || std::string_view("<>:\"/\\|?*").find(static_cast<char>(character)) !=
                                     std::string_view::npos) {
            set_error(error, "asset name contains an invalid path character");
            return false;
        }
    }
    return true;
}

std::string ImportPipeline::sanitize_asset_name(std::string_view name, std::string* error) {
    std::string out;
    out.reserve(name.size());
    for (const unsigned char character : name) {
        const bool invalid =
            character < 0x20 ||
            std::string_view("<>:\"/\\|?*").find(static_cast<char>(character)) != std::string_view::npos;
        out.push_back(invalid ? '_' : static_cast<char>(character));
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }
    if (out.empty() || out == "." || out == "..") {
        set_error(error, "cannot derive an asset name from the source");
        return {};
    }
    return out;
}

// Process-wide gate state for the naming choke. Function-local
// statics keep the switch/reset usable from any translation unit without an ABI
// change; the default is OFF, so none of these counters move in legacy runs.
namespace asset_name_allowed_detail {

std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}

std::atomic<u64>& names_checked_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

std::atomic<u64>& names_fixed_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

std::atomic<u64>& explicit_skips_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

std::atomic<u64>& prediction_matches_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

std::atomic<u64>& prediction_mismatches_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

bool allowed_first(unsigned char character) noexcept {
    return std::isalpha(character) != 0 || character == '_';
}

bool allowed_rest(unsigned char character) noexcept {
    return std::isalnum(character) != 0 || character == '_';
}

} // namespace asset_name_allowed_detail

void ImportPipeline::set_asset_name_allowed_enabled(bool enabled) noexcept {
    asset_name_allowed_detail::gate().store(enabled, std::memory_order_relaxed);
}

bool ImportPipeline::asset_name_allowed_enabled() noexcept {
    return asset_name_allowed_detail::gate().load(std::memory_order_relaxed);
}

ImportPipeline::AssetNameAllowedStats ImportPipeline::asset_name_allowed_stats() noexcept {
    return AssetNameAllowedStats{
        asset_name_allowed_detail::names_checked_counter().load(std::memory_order_relaxed),
        asset_name_allowed_detail::names_fixed_counter().load(std::memory_order_relaxed),
        asset_name_allowed_detail::explicit_skips_counter().load(std::memory_order_relaxed),
        asset_name_allowed_detail::prediction_matches_counter().load(std::memory_order_relaxed),
        asset_name_allowed_detail::prediction_mismatches_counter().load(std::memory_order_relaxed)};
}

void ImportPipeline::reset_asset_name_allowed_stats() noexcept {
    asset_name_allowed_detail::names_checked_counter().store(0, std::memory_order_relaxed);
    asset_name_allowed_detail::names_fixed_counter().store(0, std::memory_order_relaxed);
    asset_name_allowed_detail::explicit_skips_counter().store(0, std::memory_order_relaxed);
    asset_name_allowed_detail::prediction_matches_counter().store(0, std::memory_order_relaxed);
    asset_name_allowed_detail::prediction_mismatches_counter().store(0, std::memory_order_relaxed);
}

std::string ImportPipeline::make_asset_name_allowed_inline(std::string_view name) {
    if (!asset_name_allowed_enabled()) {
        return std::string(name);
    }
    asset_name_allowed_detail::names_checked_counter().fetch_add(1, std::memory_order_relaxed);

    if (!name.empty() &&
        asset_name_allowed_detail::allowed_first(static_cast<unsigned char>(name.front())) &&
        std::all_of(name.begin() + 1, name.end(), [](char character) {
            return asset_name_allowed_detail::allowed_rest(static_cast<unsigned char>(character));
        })) {
        return std::string(name);
    }

    std::string out;
    out.reserve(name.size() + 1);
    bool had_allowed = false;
    for (const unsigned char character : name) {
        if (asset_name_allowed_detail::allowed_rest(character)) {
            out.push_back(static_cast<char>(character));
            had_allowed = true;
        } else {
            out.push_back('_');
        }
    }
 // A leading digit is rebased onto '_'; a stem with no allowed characters at
 // all yields an empty result so sanitize_asset_name() reports the existing
 // derivation error rather than inventing a name.
    if (!had_allowed) {
        asset_name_allowed_detail::names_fixed_counter().fetch_add(1, std::memory_order_relaxed);
        return {};
    }
    if (!out.empty() &&
        !asset_name_allowed_detail::allowed_first(static_cast<unsigned char>(out.front()))) {
        out.insert(out.begin(), '_');
    }
    asset_name_allowed_detail::names_fixed_counter().fetch_add(1, std::memory_order_relaxed);
    return out;
}

std::filesystem::path ImportPipeline::resolve_staged_path(const std::filesystem::path& requested,
                                                          ConflictPolicy policy,
                                                          std::string* error) const {
    std::error_code code;
    const std::filesystem::path sidecar = asset_meta_path(requested);
    const bool exists = std::filesystem::exists(requested, code) ||
                        std::filesystem::exists(sidecar, code);
    if (!exists) {
        return requested;
    }
    switch (policy) {
    case ConflictPolicy::Replace:
        return requested;
    case ConflictPolicy::Fail:
        set_error(error, "destination already exists: '" + requested.string() + "'");
        return {};
    case ConflictPolicy::KeepBoth:
        break;
    }

    const std::filesystem::path directory = requested.parent_path();
    const std::string stem = requested.stem().string();
    const std::string extension = requested.extension().string();
    for (u32 index = 1; index < 10'000; ++index) {
        const std::filesystem::path candidate =
            directory / (stem + "-" + std::to_string(index) + extension);
        std::error_code candidate_code;
        if (!std::filesystem::exists(candidate, candidate_code) &&
            !std::filesystem::exists(asset_meta_path(candidate), candidate_code)) {
            return candidate;
        }
    }
    set_error(error, "could not find an unused destination name");
    return {};
}

bool ImportPipeline::stage_file(const std::filesystem::path& source,
                                const std::filesystem::path& destination, ImportResult& result,
                                std::string* error) const {
    if (canonicalize(source) == canonicalize(destination)) {
        return true;
    }
    if (!copy_file_atomic(source, destination, error)) {
        return false;
    }
    result.warnings.push_back("staged " + source.filename().string());
    return true;
}

void ImportPipeline::record_product(const std::filesystem::path& staged, AssetMeta& meta) const {
    AssetProduct product;
    product.path = relative_to(root_, staged).generic_string();
    std::string error;
    if (!hash_source_file(staged, product.hash, product.size, &error)) {
        return;
    }
    for (AssetProduct& existing : meta.products) {
        if (existing.path == product.path) {
            existing = product;
            return;
        }
    }
    meta.products.push_back(std::move(product));
}

void ImportPipeline::record_reference(const std::filesystem::path& referenced,
                                      AssetMeta& meta) const {
    const std::string path = relative_to(root_, referenced).generic_string();
    for (const std::string& existing : meta.references) {
        if (existing == path) {
            return;
        }
    }
    meta.references.push_back(path);
}

void ImportPipeline::stage_mesh_dependencies(const std::filesystem::path& source,
                                             const std::filesystem::path& destination,
                                             const std::filesystem::path& destination_directory,
                                             ImportResult& result, AssetMeta& meta) const {
    const std::string source_stem = source.stem().string();
 // The sibling's staged stem is derived from the source filename, so the gate
 // rebases it to agree with the gated asset name. With the gate off (or when
 // no identifier characters survive) the original filename is kept verbatim.
    const bool name_gate_on = asset_name_allowed_enabled();
    const std::string allowed_stem =
        name_gate_on ? make_asset_name_allowed_inline(source_stem) : std::string{};
    const bool use_allowed_stem = name_gate_on && !allowed_stem.empty();
    std::error_code code;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(source.parent_path(), code)) {
        if (code || !entry.is_regular_file(code)) {
            continue;
        }
        const std::filesystem::path sibling = entry.path();
        if (canonicalize(sibling) == canonicalize(source) || sibling.stem().string() != source_stem) {
            continue;
        }
        const std::string extension = lower_extension(sibling);
        if (extension != ".bin" && extension != ".png" && extension != ".jpg" &&
            extension != ".jpeg") {
            continue;
        }
        const std::filesystem::path target =
            use_allowed_stem ? destination_directory / (allowed_stem + sibling.extension().string())
                             : destination_directory / sibling.filename();
        std::string copy_error;
        if (!copy_file_atomic(sibling, target, &copy_error)) {
            result.warnings.push_back("dependency not staged: " + copy_error);
        } else {
            record_product(target, meta);
            record_reference(target, meta);
            result.warnings.push_back("staged dependency " + sibling.filename().string());
        }
    }
    (void)destination;
}

bool ImportPipeline::import_file(const ImportRequest& request, ImportResult& result,
                                 std::string* error) {
    result = ImportResult{};
    if (root_.empty()) {
        set_error(error, "the project asset root is not set");
        return false;
    }
    if (request.source.empty() || !std::filesystem::is_regular_file(request.source)) {
        set_error(error, "source file does not exist: '" + request.source.string() + "'");
        return false;
    }
    const ImportKind kind = classify_import_kind(request.source.string());
    if (kind == ImportKind::Unknown) {
        set_error(error, "unsupported import source '" + request.source.string() + "'");
        return false;
    }

    std::filesystem::path destination_directory;
    if (!validate_destination(root_, request.destination, destination_directory, error)) {
        return false;
    }

    std::string asset_name;
    if (request.name.empty()) {
 // Only names derived from the source stem are eligible for the choke.
 // Run it before the existing sanitizer so an all-disallowed stem still
 // reports "cannot derive an asset name from the source".
        const std::string derived = make_asset_name_allowed_inline(request.source.stem().string());
        asset_name = sanitize_asset_name(derived, error);
    } else {
 // the reference's DestinationName rule: an explicit caller name is authoritative,
 // even when it would fail the identifier-like policy.
        if (asset_name_allowed_enabled()) {
            asset_name_allowed_detail::explicit_skips_counter().fetch_add(
                1, std::memory_order_relaxed);
        }
        if (!validate_asset_name(request.name, error)) {
            return false;
        }
        asset_name = request.name;
    }
    if (asset_name.empty()) {
        return false;
    }

    const std::filesystem::path requested = destination_directory /
                                            (asset_name + request.source.extension().string());
    if (!is_within(root_, requested)) {
        set_error(error, "destination escapes the project asset root");
        return false;
    }
    const std::filesystem::path staged_path =
        resolve_staged_path(requested, request.conflict, error);
    if (staged_path.empty()) {
        return false;
    }
    const std::filesystem::path meta_path = asset_meta_path(staged_path);

    AssetMeta previous;
    const bool replace_existing = request.conflict == ConflictPolicy::Replace &&
                                  std::filesystem::is_regular_file(meta_path) &&
                                  load_asset_meta(meta_path, previous, nullptr);

 // KeepBoth may have added a -1/-2 suffix; the sidecar name must describe the
 // staged asset, and the derived id must stay unique.
    std::string meta_name = asset_name;
    if (staged_path.stem().string() != asset_name) {
        meta_name = staged_path.stem().string();
    }

    AssetMeta meta;
    meta.name = replace_existing ? previous.name : meta_name;
    meta.id = replace_existing ? previous.id : asset::make_asset_id(meta_name);
    meta.source_path = relative_to(root_, request.source).generic_string();
    meta.staged_path = relative_to(root_, staged_path).generic_string();
    meta.importer = importer_name(kind);
    meta.importer_version = kAssetImporterVersion;
    meta.options = request.options;
    meta.options_hash = options_hash(request.options);
    meta.cook_state = replace_existing ? CookState::Stale : CookState::NotCooked;
    meta.reimport_count = replace_existing ? previous.reimport_count + 1 : 0;
    if (!hash_source_file(request.source, meta.content_hash, meta.source_size, error)) {
        return false;
    }

    if (!stage_file(request.source, staged_path, result, error)) {
        return false;
    }
    meta.products.clear();
    meta.references.clear();
    record_product(staged_path, meta);
    if (kind == ImportKind::Mesh) {
        stage_mesh_dependencies(request.source, staged_path, staged_path.parent_path(), result, meta);
    }
    if (!save_asset_meta(meta_path, meta, error)) {
        return false;
    }

    result.ok = true;
    result.reimported = replace_existing;
    result.staged_path = staged_path;
    result.meta_path = meta_path;
    result.meta = meta;
    fire_cook(result);
    return true;
}

bool ImportPipeline::reimport_meta(const std::filesystem::path& meta_path, ImportResult& result,
                                   std::string* error) {
    AssetMeta meta;
    if (!load_asset_meta(meta_path, meta, error)) {
        return false;
    }
    return reimport_meta(meta_path, meta.options, result, error);
}

bool ImportPipeline::reimport_meta(const std::filesystem::path& meta_path,
                                   const ImportOptions& options, ImportResult& result,
                                   std::string* error) {
    result = ImportResult{};
    AssetMeta meta;
    if (!load_asset_meta(meta_path, meta, error)) {
        return false;
    }
    if (root_.empty()) {
        set_error(error, "the project asset root is not set");
        return false;
    }

    const std::filesystem::path source =
        std::filesystem::path(meta.source_path).is_absolute()
            ? std::filesystem::path(meta.source_path)
            : root_ / std::filesystem::path(meta.source_path);
    if (!std::filesystem::is_regular_file(source)) {
        set_error(error, "source file is missing: '" + source.string() + "'");
        return false;
    }

    const std::filesystem::path staged_path =
        std::filesystem::path(meta.staged_path).is_absolute()
            ? std::filesystem::path(meta.staged_path)
            : root_ / std::filesystem::path(meta.staged_path);
    if (!is_within(root_, staged_path)) {
        set_error(error, "sidecar staged path escapes the project asset root");
        return false;
    }

 // Additive reimport prediction only: under the gate, compare the name the
 // choke would derive from the current source with the sidecar's staged stem.
 // This never redirects staged_path, rewrites the sidecar, or changes the
 // existing reimport decision; it only records whether the prediction agrees.
    if (asset_name_allowed_enabled()) {
        const std::string predicted = make_asset_name_allowed_inline(source.stem().string());
        auto& counter = !predicted.empty() && predicted == staged_path.stem().string()
                            ? asset_name_allowed_detail::prediction_matches_counter()
                            : asset_name_allowed_detail::prediction_mismatches_counter();
        counter.fetch_add(1, std::memory_order_relaxed);
    }

    asset::Hash128 content_hash;
    u64 source_size = 0;
    if (!hash_source_file(source, content_hash, source_size, error)) {
        return false;
    }
    bool product_changed = false;
    if (meta.products.empty()) {
        const std::filesystem::path implicit_product =
            std::filesystem::path(meta.staged_path).is_absolute()
                ? std::filesystem::path(meta.staged_path)
                : root_ / std::filesystem::path(meta.staged_path);
        asset::Hash128 product_hash;
        u64 product_size = 0;
        product_changed = !hash_source_file(implicit_product, product_hash, product_size, nullptr) ||
                          product_hash != content_hash || product_size != source_size;
    } else {
        for (const AssetProduct& product : meta.products) {
            const std::filesystem::path product_path =
                std::filesystem::path(product.path).is_absolute()
                    ? std::filesystem::path(product.path)
                    : root_ / std::filesystem::path(product.path);
            asset::Hash128 product_hash;
            u64 product_size = 0;
            if (!hash_source_file(product_path, product_hash, product_size, nullptr) ||
                product_hash != product.hash || product_size != product.size) {
                product_changed = true;
                break;
            }
        }
    }

    const bool changed = content_hash != meta.content_hash || source_size != meta.source_size ||
                         meta.options_hash != options_hash(options) ||
                         meta.importer_version != kAssetImporterVersion || product_changed;
    if (!changed) {
        result.ok = true;
        result.reimported = false;
        result.staged_path = staged_path;
        result.meta_path = meta_path;
        result.meta = meta;
        return true;
    }

    const ImportKind kind = classify_import_kind(source.string());
    if (kind == ImportKind::Unknown) {
        set_error(error, "unsupported import source '" + source.string() + "'");
        return false;
    }

    meta.options = options;
    meta.options_hash = options_hash(options);
    meta.content_hash = content_hash;
    meta.source_size = source_size;
    meta.importer_version = kAssetImporterVersion;
    meta.cook_state = CookState::Stale;
    ++meta.reimport_count;

    if (!stage_file(source, staged_path, result, error)) {
        return false;
    }
    meta.products.clear();
    meta.references.clear();
    record_product(staged_path, meta);
    if (kind == ImportKind::Mesh) {
        stage_mesh_dependencies(source, staged_path, staged_path.parent_path(), result, meta);
    }
    if (!save_asset_meta(meta_path, meta, error)) {
        return false;
    }

    result.ok = true;
    result.reimported = true;
    result.staged_path = staged_path;
    result.meta_path = meta_path;
    result.meta = meta;
    fire_cook(result);
    return true;
}

u32 ImportPipeline::reimport_changed(std::vector<ImportResult>* results, std::string* error) {
    if (root_.empty()) {
        set_error(error, "the project asset root is not set");
        return 0;
    }
    u32 reimported = 0;
    std::error_code code;
    std::vector<std::filesystem::path> sidecars;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(
             root_, std::filesystem::directory_options::skip_permission_denied, code)) {
        if (code) {
            break;
        }
        if (entry.is_regular_file(code) && entry.path().extension() == ".whalemeta") {
            sidecars.push_back(entry.path());
        }
    }
    std::sort(sidecars.begin(), sidecars.end());
    for (const std::filesystem::path& sidecar : sidecars) {
        ImportResult result;
        std::string reimport_error;
        if (!reimport_meta(sidecar, result, &reimport_error)) {
            if (error != nullptr && error->empty()) {
 *error = reimport_error;
            }
            continue;
        }
        if (result.reimported) {
            ++reimported;
            if (results != nullptr) {
                results->push_back(std::move(result));
            }
        }
    }
    return reimported;
}

void ImportPipeline::fire_cook(const ImportResult& result) {
    if (cook_hook_) {
        cook_hook_(result);
        return;
    }
    if (cook_queue_.empty()) {
        return;
    }
    std::error_code code;
    if (!cook_queue_.parent_path().empty()) {
        std::filesystem::create_directories(cook_queue_.parent_path(), code);
        if (code) {
            return;
        }
    }
    std::ofstream queue(cook_queue_, std::ios::binary | std::ios::app);
    if (!queue) {
        return;
    }
    queue << "asset=" << asset::asset_id_to_string(result.meta.id)
          << " importer=" << result.meta.importer
          << " staged=" << result.meta.staged_path
          << " meta=" << relative_to(root_, result.meta_path).generic_string() << '\n';
}

} // namespace whale::editor
