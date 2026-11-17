#include "whale/asset/ContentManager.h"

#include "whale/asset/PatchStore.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <utility>

namespace whale::asset {
namespace {

MountDesc mount_desc_for(const ContentMount& mount) {
    MountDesc desc;
    desc.path = mount.path;
    desc.priority = mount.priority;
    desc.manifest = mount.manifest;
    desc.kind = MountDesc::Kind::Directory;
    std::error_code code;
    if (std::filesystem::is_regular_file(mount.path, code)) {
        desc.kind = MountDesc::Kind::Pak;
    }
    return desc;
}

bool mount_content(AssetRegistry& registry, const ContentMount& mount, std::string* error) {
    if (mount.patch_store.empty()) {
        return registry.mount(mount_desc_for(mount), error);
    }
    PatchStore store(mount.patch_store);
    LayeredPak layered;
    if (!store.open_active(layered, error)) {
        return false;
    }
    return registry.mount_layered_pak(std::move(layered), mount.priority, error);
}

} // namespace

ContentManager::ContentManager() = default;
ContentManager::~ContentManager() = default;

bool ContentManager::open(const ContentManagerConfig& config, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    close_locked();
    config_ = config;
    manifest_ = CookedManifest{};
    manifest_generation_ = 0;
    last_error_.clear();

    if (config_.mounts.empty()) {
        last_error_ = "content manager has no mounts";
        if (error != nullptr) {
            *error = last_error_;
        }
        return false;
    }

    for (const ContentMount& mount : config_.mounts) {
        std::error_code code;
        const std::filesystem::path& mount_root =
            mount.patch_store.empty() ? mount.path : mount.patch_store;
        if (!std::filesystem::exists(mount_root, code)) {
            last_error_ = "content mount does not exist: " + mount_root.string();
            if (error != nullptr) {
                *error = last_error_;
            }
            return false;
        }

        std::string mount_error;
        if (!mount_content(registry_, mount, &mount_error)) {
            last_error_ = mount_error;
            if (error != nullptr) {
                *error = last_error_;
            }
            return false;
        }

        if (mount.watch && mount.patch_store.empty()) {
            std::error_code directory_code;
            if (!std::filesystem::is_directory(mount.path, directory_code)) {
                WHALE_LOG_WARN("asset", "ignoring watch on a non-directory mount: {}", mount.path.string());
                continue;
            }
            AssetReloaderConfig reload_config;
            reload_config.root = mount.path;
            reload_config.manifest = mount.manifest;
            reload_config.hash_every_poll = config_.hash_every_poll;
            reload_config.initial_generation = registry_.generation();
            auto reloader = std::make_unique<AssetReloader>(std::move(reload_config));
            std::string reload_error;
            if (!reloader->open(&reload_error)) {
                WHALE_LOG_WARN("asset", "asset watcher disabled for '{}': {}", mount.path.string(),
                             reload_error);
                continue;
            }
            reloaders_.push_back(std::move(reloader));
        }
    }

    load_manifest_locked();
    open_ = true;
    return true;
}

void ContentManager::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    close_locked();
}

void ContentManager::close_locked() {
    registry_.clear();
    reloaders_.clear();
    config_ = ContentManagerConfig{};
    manifest_ = CookedManifest{};
    manifest_generation_ = 0;
    open_ = false;
    last_error_.clear();
}

bool ContentManager::is_open() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return open_;
}

bool ContentManager::watching() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !reloaders_.empty();
}

u64 ContentManager::generation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return registry_.generation();
}

AssetBlobHandle ContentManager::resolve(std::string_view path, std::string* error) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return registry_.resolve(path, error);
}

AssetBlobHandle ContentManager::resolve(const AssetId& id, ProductKind kind, u32 sub,
                                        std::string* error) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return registry_.resolve(id, kind, sub, error);
}

CookedManifest ContentManager::manifest() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return manifest_;
}

u64 ContentManager::manifest_generation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return manifest_generation_;
}

void ContentManager::set_on_changed(Callback callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = std::move(callback);
}

std::vector<AssetEvent> ContentManager::poll() {
    std::vector<AssetEvent> events;
    Callback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!open_) {
            return events;
        }

        for (const std::unique_ptr<AssetReloader>& reloader : reloaders_) {
            std::vector<AssetEvent> reload_events = reloader->poll();
            events.insert(events.end(), reload_events.begin(), reload_events.end());
        }

        bool manifest_changed = false;
        for (const AssetEvent& event : events) {
            if (event.kind == AssetEventKind::Manifest) {
                manifest_changed = true;
                break;
            }
        }
        if (manifest_changed) {
            rebuild_registry_locked();
            load_manifest_locked();
        }

        for (const AssetEvent& event : events) {
            if (event.kind == AssetEventKind::Manifest) {
                manifest_generation_ = std::max(manifest_generation_, event.generation);
                continue;
            }
            if (event.removed || event.blob == nullptr) {
                registry_.invalidate(event.path);
                continue;
            }
            registry_.publish(event.path, event.blob);
        }

        callback = callback_;
    }

    if (callback) {
        for (const AssetEvent& event : events) {
            callback(event);
        }
    }
    return events;
}

void ContentManager::retire() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::unique_ptr<AssetReloader>& reloader : reloaders_) {
        reloader->retire();
    }
}

std::vector<MissingProduct> ContentManager::missing_products() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return registry_.missing_products();
}

void ContentManager::clear_missing() {
    std::lock_guard<std::mutex> lock(mutex_);
    registry_.clear_missing();
}

std::string ContentManager::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

void ContentManager::rebuild_registry_locked() {
    registry_.clear();
    for (const ContentMount& mount : config_.mounts) {
        std::string mount_error;
        if (!mount_content(registry_, mount, &mount_error)) {
            last_error_ = mount_error;
            WHALE_LOG_WARN("asset", "failed to remount '{}': {}",
                         (mount.patch_store.empty() ? mount.path : mount.patch_store).string(), mount_error);
        }
    }
}

void ContentManager::load_manifest_locked() {
    manifest_ = CookedManifest{};
    manifest_generation_ = 0;
    if (!registry_.contains("manifest.whalebin")) {
        return;
    }

    std::string error;
    AssetBlobHandle blob = registry_.resolve("manifest.whalebin", &error);
    if (blob == nullptr) {
        last_error_ = error;
        WHALE_LOG_WARN("asset", "failed to read the cooked manifest: {}", error);
        return;
    }

    CookedManifest parsed;
    if (!parse_manifest(blob->bytes, parsed, &error)) {
        last_error_ = error;
        WHALE_LOG_WARN("asset", "failed to parse the cooked manifest: {}", error);
        return;
    }
    manifest_ = std::move(parsed);
    manifest_generation_ = blob->generation;
}

} // namespace whale::asset
