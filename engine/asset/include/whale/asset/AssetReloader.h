#pragma once

#include "whale/asset/AssetBlob.h"
#include "whale/asset/AssetId.h"
#include "whale/asset/FileWatcher.h"
#include "whale/asset/Hash.h"
#include "whale/asset/Manifest.h"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace whale::asset {

enum class AssetEventKind : u8 {
    Manifest,
    Product,
};

struct AssetEvent {
    AssetEventKind kind = AssetEventKind::Product;
    std::string path; // manifest path or product path, relative to the cooked root
    u64 generation = 0;
    AssetBlobHandle blob; // null when removed
    bool removed = false;
};

struct AssetReloaderConfig {
    std::filesystem::path root;                         // cooked root
    std::filesystem::path manifest = "manifest.whalebin"; // relative to root, or absolute
    bool hash_every_poll = false;
    bool reload_products_on_manifest_change = true;
    // Optional first generation. ContentManager seeds this from the registry so
    // reloader event generations stay greater than already-published blobs.
    u64 initial_generation = 0;
    // Opt-in containment gate for cooked product keys (default off keeps v1
    // behavior and event counts byte-identical).
    // was Whale has no zip import host,
    // so only the containment / Windows-trim decision contract is ported
    // (sandbox entry -> cooked-root product key), not zip parsing.
    bool strict_product_paths = false;
};

// Graphics-independent hot reload for a cooked directory.
//
// open() loads the cooked manifest and every product it lists without firing
// callbacks. poll() compares watched files (size/mtime first, then content
// hash), parses a changed manifest, reloads changed products, swaps the new
// blobs into place, and only then invokes the callbacks. A manifest change also
// re-checks every product it lists, so a re-cook that publishes a new manifest
// and products is observed as one generation.
//
// This class never touches the renderer, RHI, or a GPU. Upload and frame-boundary
// retirement are the consumer's responsibility (see the spec's
// ContentManager/AssetUpload split).
class AssetReloader {
public:
    using Callback = std::function<void(const AssetEvent&)>;

    explicit AssetReloader(AssetReloaderConfig config);
    ~AssetReloader();

    AssetReloader(const AssetReloader&) = delete;
    AssetReloader& operator=(const AssetReloader&) = delete;
    AssetReloader(AssetReloader&&) noexcept = default;
    AssetReloader& operator=(AssetReloader&&) noexcept = default;

    // Loads the initial state. Products missing from disk are watched and
    // reported as Added when they appear.
    [[nodiscard]] bool open(std::string* error = nullptr);

    // Detects changes, updates state, invokes callbacks, and returns the events
    // dispatched this poll. At most one event per path is produced per poll.
    [[nodiscard]] std::vector<AssetEvent> poll();

    void set_on_manifest_changed(Callback callback);
    void set_on_product_changed(Callback callback);

    [[nodiscard]] bool is_open() const { return open_; }
    [[nodiscard]] const CookedManifest& manifest() const { return manifest_; }
    [[nodiscard]] u64 generation() const { return generation_; }
    [[nodiscard]] u64 manifest_generation() const { return manifest_generation_; }
    [[nodiscard]] const AssetBlobHandle& manifest_blob() const { return manifest_blob_; }
    [[nodiscard]] const std::string& last_error() const { return last_error_; }

    [[nodiscard]] AssetBlobHandle product(std::string_view path) const;
    [[nodiscard]] AssetBlobHandle product(const AssetId& id, ProductKind kind, u32 sub) const;
    [[nodiscard]] std::vector<std::string> product_paths() const;

    // Releases superseded blobs retained by the reloader. Consumers that copied
    // a handle keep their bytes alive through shared_ptr.
    void retire();
    [[nodiscard]] usize retired_count() const { return retired_.size(); }

private:
    // White-box hook used only by tests/unit/asset/test_asset_reload.cpp. The
    // manifest parser rejects malformed paths before they reach the reloader,
    // so the fixture needs this to drive the shared preflight directly without
    // widening the public API.
    friend struct AssetReloaderTestAccess;

    // Shared preflight for every product key entering the reloader. Returns an
    // error string when the key must be rejected, empty when it may proceed.
    // With strict_product_paths off this is a no-op by design.
    [[nodiscard]] std::string product_key_error(std::string_view key) const;
    [[nodiscard]] std::filesystem::path resolve_product(std::string_view relative) const;
    static std::string product_path_key(std::string_view path);

    void sync_products(std::vector<AssetEvent>& events, bool emit);
    void process_manifest_change(const FileChange& change, std::vector<AssetEvent>& events,
                                 std::set<std::string>& touched);
    void process_product_change(const FileChange& change, std::vector<AssetEvent>& events);

    [[nodiscard]] AssetBlobHandle make_blob(std::string path, std::vector<u8> bytes, u64 generation);

    AssetReloaderConfig config_;
    FileWatcher watcher_;

    std::filesystem::path root_;
    std::filesystem::path manifest_path_;
    std::string manifest_key_;
    std::string manifest_relative_;

    bool open_ = false;
    u64 generation_ = 0;
    u64 manifest_generation_ = 0;
    std::string last_error_;

    CookedManifest manifest_;
    AssetBlobHandle manifest_blob_;
    std::map<std::string, AssetBlobHandle> products_;
    std::set<std::string> product_paths_;
    std::vector<AssetBlobHandle> retired_;

    Callback on_manifest_changed_;
    Callback on_product_changed_;
};

} // namespace whale::asset
