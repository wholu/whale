#include "whale/asset/AssetReloader.h"

#include <fstream>
#include <utility>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        return false;
    }
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
        if (!file) {
            return false;
        }
    }
    return true;
}

std::filesystem::path absolute_normal(const std::filesystem::path& path) {
    std::error_code code;
    std::filesystem::path absolute = std::filesystem::absolute(path, code);
    if (code) {
        absolute = path;
    }
    return absolute.lexically_normal();
}

} // namespace

AssetReloader::AssetReloader(AssetReloaderConfig config)
    : config_(std::move(config)), watcher_(FileWatcherConfig{config_.hash_every_poll}) {}

AssetReloader::~AssetReloader() = default;

void AssetReloader::set_on_manifest_changed(Callback callback) {
    on_manifest_changed_ = std::move(callback);
}

void AssetReloader::set_on_product_changed(Callback callback) {
    on_product_changed_ = std::move(callback);
}

std::string AssetReloader::product_path_key(std::string_view path) {
    std::string key(path);
    while (key.size() >= 2 && key[0] == '.' && (key[1] == '/' || key[1] == '\\')) {
        key.erase(0, 2);
    }
    for (char& character : key) {
        if (character == '\\') {
            character = '/';
        }
    }
    return key;
}

std::string AssetReloader::product_key_error(std::string_view key) const {
    if (!config_.strict_product_paths) {
        return {};
    }


    // decision contract was, not copied. Whale has no zip import
    // host, so the sandbox-entry containment / Windows-trim rules are mapped
    // onto cooked-root-relative product keys (root name -> cooked root); no
    // zip parsing is introduced here.
    const std::string text(key);
    if (key.empty()) {
        return "empty product path";
    }

    const std::filesystem::path candidate(key);
    if (candidate.is_absolute() || !candidate.root_name().empty() || key.front() == '/' ||
        key.front() == '\\') {
        return "absolute or drive-qualified product path: " + text;
    }
    if (key.back() == '/' || key.back() == '\\') {
        return "directory-style product path: " + text;
    }

    usize start = 0;
    while (start <= key.size()) {
        const usize separator = key.find_first_of("/\\", start);
        const std::string_view component = key.substr(
            start, separator == std::string_view::npos ? std::string_view::npos : separator - start);
        if (component.empty()) {
            return "empty component in product path: " + text;
        }
        // "." and ".." are traversal tokens rather than trimmed names. Windows
        // silently trims a trailing dot or space from any other component,
        // which can turn a harmless-looking entry into a parent traversal.
        if (component != "." && component != ".." &&
            (component.back() == '.' || component.back() == ' ')) {
            return "product path component ends in a trimmed dot or space: " + text;
        }
        for (const char character : component) {
            const auto value = static_cast<unsigned char>(character);
            if (value == ':' || value == '<' || value == '>' || value == '"' || value == '|' ||
                value == '?' || value == '*' || value < 0x20 || value == 0x7F) {
                return "invalid character in product path: " + text;
            }
        }
        if (separator == std::string_view::npos) {
            break;
        }
        start = separator + 1;
    }

    const std::filesystem::path collapsed = candidate.lexically_normal();
    const auto first = collapsed.begin();
    if (first != collapsed.end() && *first == "..") {
        return "product path escapes the cooked root: " + text;
    }
    return {};
}

std::filesystem::path AssetReloader::resolve_product(std::string_view relative) const {
    if (!product_key_error(relative).empty()) {
        return {};
    }

    const std::filesystem::path candidate(relative);
    if (candidate.is_absolute()) {
        return {};
    }

    const std::filesystem::path resolved = (root_ / candidate).lexically_normal();
    const std::filesystem::path inside = resolved.lexically_relative(root_);
    if (inside.empty()) {
        return {};
    }
    const auto first = inside.begin();
    if (first != inside.end() && *first == "..") {
        return {};
    }
    return resolved;
}

AssetBlobHandle AssetReloader::make_blob(std::string path, std::vector<u8> bytes, u64 generation) {
    auto blob = std::make_shared<AssetBlob>();
    blob->path = std::move(path);
    blob->hash = hash128(bytes);
    blob->bytes = std::move(bytes);
    blob->generation = generation;
    return blob;
}

bool AssetReloader::open(std::string* error) {
    open_ = false;
    watcher_.clear();
    products_.clear();
    product_paths_.clear();
    retired_.clear();
    manifest_ = CookedManifest{};
    manifest_blob_.reset();
    generation_ = 0;
    manifest_generation_ = 0;
    last_error_.clear();

    root_ = absolute_normal(config_.root);
    if (config_.root.empty()) {
        set_error(error, "asset reloader root is empty");
        return false;
    }

    std::filesystem::path manifest = config_.manifest;
    if (manifest.is_relative()) {
        manifest = root_ / manifest;
    }
    manifest_path_ = absolute_normal(manifest);
    manifest_key_ = manifest_path_.generic_string();

    const std::filesystem::path relative = manifest_path_.lexically_relative(root_);
    if (relative.empty()) {
        manifest_relative_ = manifest_path_.filename().generic_string();
    } else {
        const auto first = relative.begin();
        manifest_relative_ = first != relative.end() && *first == ".."
                                 ? manifest_path_.filename().generic_string()
                                 : relative.generic_string();
    }

    std::vector<u8> bytes;
    if (!read_file(manifest_path_, bytes)) {
        set_error(error, "failed to read cooked manifest " + manifest_path_.string());
        return false;
    }

    CookedManifest parsed;
    if (!parse_manifest(bytes, parsed, error)) {
        return false;
    }

    manifest_ = std::move(parsed);
    generation_ = config_.initial_generation > 0 ? config_.initial_generation : 1;
    manifest_generation_ = generation_;
    manifest_blob_ = make_blob(manifest_relative_, std::move(bytes), generation_);

    watcher_.watch(manifest_path_);

    std::vector<AssetEvent> ignored;
    sync_products(ignored, false);

    open_ = true;
    // v1 always cleared a successful open's error. In strict mode a rejected
    // product key is a useful, persistent diagnostic and must survive here.
    if (!config_.strict_product_paths) {
        last_error_.clear();
    }
    return true;
}

void AssetReloader::sync_products(std::vector<AssetEvent>& events, bool emit) {
    std::set<std::string> desired;
    for (const ManifestAsset& asset : manifest_.assets) {
        for (const ProductInfo& product_info : asset.products) {
            const std::string key = product_path_key(product_info.path);
            const std::string error = product_key_error(key);
            if (!error.empty()) {
                last_error_ = error;
                continue;
            }
            if (!key.empty()) {
                desired.insert(key);
            }
        }
    }

    const std::set<std::string> previous = std::move(product_paths_);
    product_paths_ = desired;

    for (const std::string& key : previous) {
        if (desired.contains(key)) {
            continue;
        }
        const auto found = products_.find(key);
        watcher_.unwatch(root_ / std::filesystem::path(key));
        if (found == products_.end()) {
            continue;
        }
        retired_.push_back(found->second);
        products_.erase(found);
        if (emit) {
            const u64 generation = ++generation_;
            events.push_back(AssetEvent{AssetEventKind::Product, key, generation, nullptr, true});
        }
    }

    for (const std::string& key : desired) {
        const std::filesystem::path resolved = resolve_product(key);
        if (resolved.empty()) {
            last_error_ = "product path escapes the cooked root: " + key;
            continue;
        }

        const auto existing = products_.find(key);
        if (existing == products_.end()) {
            watcher_.watch(resolved);
        }

        std::vector<u8> bytes;
        if (!read_file(resolved, bytes)) {
            last_error_ = "failed to read product " + key;
            watcher_.invalidate(resolved);
            continue;
        }

        const Hash128 hash = hash128(bytes);
        if (existing != products_.end() && existing->second->hash == hash) {
            continue;
        }

        const u64 generation = ++generation_;
        AssetBlobHandle blob = make_blob(key, std::move(bytes), generation);
        if (existing != products_.end()) {
            retired_.push_back(existing->second);
        }
        products_[key] = blob;
        if (emit) {
            events.push_back(AssetEvent{AssetEventKind::Product, key, generation, std::move(blob), false});
        }
    }
}

void AssetReloader::process_manifest_change(const FileChange& change, std::vector<AssetEvent>& events,
                                            std::set<std::string>& touched) {
    if (change.kind == FileChangeKind::Removed) {
        // Keep the last good state. A recreated manifest is an Added change and
        // will be retried then.
        last_error_ = "cooked manifest was removed";
        return;
    }

    std::vector<u8> bytes;
    if (!read_file(manifest_path_, bytes)) {
        last_error_ = "failed to read cooked manifest " + manifest_path_.string();
        watcher_.invalidate(manifest_path_);
        return;
    }

    CookedManifest parsed;
    std::string parse_error;
    if (!parse_manifest(bytes, parsed, &parse_error)) {
        // The cooker publishes atomically, but a hand-edited or interrupted
        // write can still be observed. Retry on the next poll.
        last_error_ = parse_error;
        watcher_.invalidate(manifest_path_);
        return;
    }

    if (manifest_blob_ != nullptr && manifest_blob_->hash == hash128(bytes)) {
        return;
    }

    const u64 generation = ++generation_;
    if (manifest_blob_ != nullptr) {
        retired_.push_back(manifest_blob_);
    }
    manifest_blob_ = make_blob(manifest_relative_, std::move(bytes), generation);
    manifest_generation_ = generation;
    manifest_ = std::move(parsed);
    last_error_.clear();
    events.push_back(
        AssetEvent{AssetEventKind::Manifest, manifest_relative_, generation, manifest_blob_, false});

    if (!config_.reload_products_on_manifest_change) {
        return;
    }

    sync_products(events, true);
    for (const ManifestAsset& asset : manifest_.assets) {
        for (const ProductInfo& product_info : asset.products) {
            const std::string key = product_path_key(product_info.path);
            const std::string error = product_key_error(key);
            if (!error.empty()) {
                last_error_ = error;
                continue;
            }
            touched.insert(key);
        }
    }
}

void AssetReloader::process_product_change(const FileChange& change, std::vector<AssetEvent>& events) {
    const std::filesystem::path relative = change.path.lexically_relative(root_);
    if (relative.empty()) {
        return;
    }
    const auto first = relative.begin();
    if (first != relative.end() && *first == "..") {
        return;
    }

    const std::string key = product_path_key(relative.generic_string());
    const std::string error = product_key_error(key);
    if (!error.empty()) {
        last_error_ = error;
        return;
    }
    if (!product_paths_.contains(key)) {
        return;
    }

    if (change.kind == FileChangeKind::Removed) {
        const auto found = products_.find(key);
        if (found == products_.end()) {
            last_error_ = "product was removed: " + key;
            return;
        }
        retired_.push_back(found->second);
        products_.erase(found);
        const u64 generation = ++generation_;
        last_error_.clear();
        events.push_back(AssetEvent{AssetEventKind::Product, key, generation, nullptr, true});
        return;
    }

    const std::filesystem::path resolved = resolve_product(key);
    std::vector<u8> bytes;
    if (!read_file(resolved, bytes)) {
        last_error_ = "failed to read product " + key;
        watcher_.invalidate(resolved);
        return;
    }

    const Hash128 hash = hash128(bytes);
    const auto found = products_.find(key);
    if (found != products_.end() && found->second->hash == hash) {
        return;
    }

    const u64 generation = ++generation_;
    AssetBlobHandle blob = make_blob(key, std::move(bytes), generation);
    if (found != products_.end()) {
        retired_.push_back(found->second);
    }
    products_[key] = blob;
    last_error_.clear();
    events.push_back(AssetEvent{AssetEventKind::Product, key, generation, std::move(blob), false});
}

std::vector<AssetEvent> AssetReloader::poll() {
    std::vector<AssetEvent> events;
    if (!open_) {
        return events;
    }

    const std::vector<FileChange> changes = watcher_.poll();
    if (changes.empty()) {
        return events;
    }

    std::set<std::string> touched;
    bool manifest_changed = false;
    for (const FileChange& change : changes) {
        if (change.path.generic_string() == manifest_key_) {
            process_manifest_change(change, events, touched);
            manifest_changed = true;
        }
    }

    for (const FileChange& change : changes) {
        if (change.path.generic_string() == manifest_key_) {
            continue;
        }
        if (manifest_changed) {
            const std::filesystem::path relative = change.path.lexically_relative(root_);
            if (!relative.empty() && touched.contains(product_path_key(relative.generic_string()))) {
                continue;
            }
        }
        process_product_change(change, events);
    }

    for (const AssetEvent& event : events) {
        if (event.kind == AssetEventKind::Manifest) {
            if (on_manifest_changed_) {
                on_manifest_changed_(event);
            }
        } else if (on_product_changed_) {
            on_product_changed_(event);
        }
    }

    return events;
}

AssetBlobHandle AssetReloader::product(std::string_view path) const {
    const auto found = products_.find(product_path_key(path));
    return found == products_.end() ? nullptr : found->second;
}

AssetBlobHandle AssetReloader::product(const AssetId& id, ProductKind kind, u32 sub) const {
    const ManifestAsset* asset = find_asset(manifest_, id);
    if (asset == nullptr) {
        return nullptr;
    }
    const ProductInfo* info = find_product(*asset, kind, sub);
    if (info == nullptr) {
        return nullptr;
    }
    return product(info->path);
}

std::vector<std::string> AssetReloader::product_paths() const {
    return {product_paths_.begin(), product_paths_.end()};
}

void AssetReloader::retire() {
    retired_.clear();
}

} // namespace whale::asset
