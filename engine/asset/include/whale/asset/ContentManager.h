#pragma once

#include "whale/asset/AssetBlob.h"
#include "whale/asset/AssetRegistry.h"
#include "whale/asset/AssetReloader.h"
#include "whale/asset/Manifest.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace whale::asset {

struct ContentMount {
    // A directory is mounted loose; a file is opened as an WHLPAK archive.
    std::filesystem::path path;
    int priority = 0;
    // Watches a loose directory through AssetReloader. Ignored for pak files.
    bool watch = false;
    std::string manifest = "manifest.whalebin";
    // When set, `path` is ignored and the patch store's active version is
    // mounted as one layered base+patch source. The store root contains
    // state/active.whalestate and versions/<id>/.
    std::filesystem::path patch_store;
};

struct ContentManagerConfig {
    std::vector<ContentMount> mounts;
    bool hash_every_poll = false;
};

// Runtime facade over AssetRegistry and AssetReloader.
//
// open() mounts every configured directory/pak in priority order and loads the
// cooked manifest through the registry (so a manifest inside a pak is visible).
// poll() forwards watcher events into the registry: product blobs are published
// and a changed manifest re-indexes every mount. Callbacks run after all state
// is updated. retire() releases superseded CPU blobs after the consumer has
// finished the frame that used them.
class ContentManager {
public:
    using Callback = std::function<void(const AssetEvent&)>;

    ContentManager();
    ~ContentManager();

    ContentManager(const ContentManager&) = delete;
    ContentManager& operator=(const ContentManager&) = delete;
    ContentManager(ContentManager&&) = delete;
    ContentManager& operator=(ContentManager&&) = delete;

    [[nodiscard]] bool open(const ContentManagerConfig& config, std::string* error = nullptr);
    void close();

    [[nodiscard]] bool is_open() const;
    [[nodiscard]] bool watching() const;
    [[nodiscard]] u64 generation() const;

    [[nodiscard]] AssetBlobHandle resolve(std::string_view path, std::string* error = nullptr) const;
    [[nodiscard]] AssetBlobHandle resolve(const AssetId& id, ProductKind kind, u32 sub,
                                          std::string* error = nullptr) const;

    // Current cooked manifest, copied under the manager lock. Empty when no
    // manifest was published by any mount.
    [[nodiscard]] CookedManifest manifest() const;
    [[nodiscard]] u64 manifest_generation() const;

    void set_on_changed(Callback callback);
    [[nodiscard]] std::vector<AssetEvent> poll();
    void retire();

    [[nodiscard]] std::vector<MissingProduct> missing_products() const;
    void clear_missing();
    [[nodiscard]] std::string last_error() const;

private:
    void close_locked();
    void rebuild_registry_locked();
    void load_manifest_locked();

    mutable std::mutex mutex_;
    ContentManagerConfig config_;
    AssetRegistry registry_;
    std::vector<std::unique_ptr<AssetReloader>> reloaders_;
    CookedManifest manifest_;
    u64 manifest_generation_ = 0;
    bool open_ = false;
    std::string last_error_;
    Callback callback_;
};

} // namespace whale::asset
