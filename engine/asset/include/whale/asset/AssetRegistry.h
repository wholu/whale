#pragma once

#include "whale/asset/AssetBlob.h"
#include "whale/asset/AssetId.h"
#include "whale/asset/CookedFormat.h"
#include "whale/asset/LayeredPak.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale::asset {

struct MountDesc {
    enum class Kind : u8 {
        Directory,
        Pak,
    };

    Kind kind = Kind::Directory;
    std::filesystem::path path;
 // Higher priority wins. Equal priorities are resolved by mount order: the
 // later mount shadows the earlier one.
    int priority = 0;
 // Directory mounts only. Relative to the mount root, or absolute. An empty
 // value (or a missing file) mounts the directory for path lookups only.
    std::string manifest = "manifest.whalebin";
};

struct MissingProduct {
    std::string path; // empty when the lookup was by identity
    AssetId id;
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
    bool has_id = false;
};

// Thread-safe view over one or more cooked product sources.
//
// A source is either a loose cooked directory or an WHLPAK archive. Mounts are
// ordered by priority (descending) and then by mount sequence (descending).
// resolve() returns an immutable blob and caches it by normalized path. The
// cache is only a convenience: a hot-reload consumer calls invalidate() or
// publish() through ContentManager so later lookups observe the new bytes.
//
// Missing products are reported through the last error string and recorded in
// missing_products(); lookups never throw or terminate the process.
class AssetRegistry {
public:
    AssetRegistry();
    ~AssetRegistry();

    AssetRegistry(const AssetRegistry&) = delete;
    AssetRegistry& operator=(const AssetRegistry&) = delete;
    AssetRegistry(AssetRegistry&&) = delete;
    AssetRegistry& operator=(AssetRegistry&&) = delete;

    [[nodiscard]] bool mount(const MountDesc& desc, std::string* error = nullptr);
    [[nodiscard]] bool mount_directory(const std::filesystem::path& root, int priority = 0,
                                       std::string manifest = "manifest.whalebin",
                                       std::string* error = nullptr);
    [[nodiscard]] bool mount_pak(const std::filesystem::path& path, int priority = 0,
                                 std::string* error = nullptr);

 // Mounts an already-opened base+patch view as one source. The layered view
 // applies overrides, tombstones, and delta resolution before the registry
 // caches a blob.
    [[nodiscard]] bool mount_layered_pak(LayeredPak layered, int priority = 0,
                                         std::string* error = nullptr);

 // Removes every source and cached blob. The generation stays monotonic so
 // consumers can still order resources published before the clear.
    void clear();

    [[nodiscard]] AssetBlobHandle resolve(std::string_view path, std::string* error = nullptr) const;
    [[nodiscard]] AssetBlobHandle resolve(const AssetId& id, ProductKind kind, u32 sub,
                                          std::string* error = nullptr) const;

 // Returns the identity indexed for a path. Loose directories without a
 // manifest and loose files not listed by their manifest have no identity.
    [[nodiscard]] bool identity(std::string_view path, AssetId& id, ProductKind& kind, u32& sub) const;

 // True when any mounted source indexes the path. Does not read or cache.
    [[nodiscard]] bool contains(std::string_view path) const;

 // Drops a cached blob so the next resolve() rereads its source.
    void invalidate(std::string_view path);
    void invalidate_all();
 // Publishes bytes produced by a reload path, bypassing the source read.
    void publish(std::string path, AssetBlobHandle blob);

    [[nodiscard]] u64 generation() const;
    [[nodiscard]] std::vector<MissingProduct> missing_products() const;
    void clear_missing();
    [[nodiscard]] usize source_count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// (FindAssetByObjectPath discovers
// a package that exists on disk but is not yet in the registry; AssetExists

// Whale has no registry EExists enum and no game-thread-only scan,
// so the loose directory's one-time mount snapshot models the reference's "Unknown"
// state, and synchronization uses the registry mutex plus the existing per-key
// pending-load slot. There is no reference-style long package-name validator, so
// normalized key validation plus a regular-file containment check stands in.
// Pak/layered mounts stay authoritative and are never probed.
//
// Opt-in process-wide switch, default OFF. With it off, contains()/resolve()
// keep their v1 snapshot behavior: a miss does no filesystem probing at all.
void set_late_probe_enabled(bool enabled) noexcept;
[[nodiscard]] bool late_probe_enabled() noexcept;

// Attempted probes (one stat per miss), files found by that stat, and files
// accepted into a loose index. Resetting leaves the enabled flag unchanged.
void reset_late_probe_stats() noexcept;
[[nodiscard]] u64 late_probe_count() noexcept;
[[nodiscard]] u64 late_probe_found() noexcept;
[[nodiscard]] u64 late_probe_accepted() noexcept;

} // namespace whale::asset
