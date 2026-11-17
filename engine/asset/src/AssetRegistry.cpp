#include "whale/asset/AssetRegistry.h"

#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>

namespace whale::asset {
namespace {

using SortKey = std::tuple<u64, u64, u32, u32>;

std::atomic<bool> g_late_probe_enabled{false};
std::atomic<u64> g_late_probe_count{0};
std::atomic<u64> g_late_probe_found{0};
std::atomic<u64> g_late_probe_accepted{0};

struct ProbeResult {
    bool candidate = false; // source is a loose one-time snapshot
    bool found = false;     // the single key stat found a regular file
    bool accepted = false;  // that file was inserted into the loose index
};

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] std::string normalize_path(std::string_view path) {
    return normalize_pak_path(path);
}

[[nodiscard]] bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to query the size of " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    try {
        bytes.resize(static_cast<usize>(size));
    } catch (const std::bad_alloc&) {
        set_error(error, "failed to allocate " + std::to_string(size) + " bytes for " + path.string());
        return false;
    }
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
        if (!file) {
            bytes.clear();
            set_error(error, "failed to read " + path.string());
            return false;
        }
    }
    return true;
}

struct SourceEntry {
    std::string path;
    AssetId id;
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
    bool has_id = false;
};

class Source {
public:
    virtual ~Source() = default;

    [[nodiscard]] virtual int priority() const = 0;
    [[nodiscard]] virtual u64 sequence() const = 0;
    [[nodiscard]] virtual bool find(std::string_view path, SourceEntry& entry) const = 0;
    [[nodiscard]] virtual bool find(const AssetId& id, ProductKind kind, u32 sub,
                                    SourceEntry& entry) const = 0;
    [[nodiscard]] virtual bool read(const SourceEntry& entry, std::vector<u8>& bytes,
                                    std::string* error) const = 0;

    // Opt-in late-disk probe. Only a loose source with a one-time mount
    // snapshot can be stale; pak and layered sources keep this default and stay
    // authoritative. Called with the registry mutex held.
    [[nodiscard]] virtual ProbeResult probe(std::string_view /*path*/) const { return {}; }
};

class LooseSource final : public Source {
public:
    LooseSource(std::filesystem::path root, std::string manifest, int priority, u64 sequence)
        : root_(std::move(root)), manifest_(std::move(manifest)), priority_(priority), sequence_(sequence) {}

    [[nodiscard]] bool open(std::string* error) {
        std::error_code code;
        root_ = std::filesystem::absolute(root_, code);
        if (code) {
            set_error(error, "failed to resolve the cooked directory " + root_.string());
            return false;
        }
        root_ = root_.lexically_normal();
        if (!std::filesystem::is_directory(root_, code)) {
            set_error(error, "cooked directory does not exist: " + root_.string());
            return false;
        }

        std::filesystem::recursive_directory_iterator iterator(
            root_, std::filesystem::directory_options::skip_permission_denied, code);
        const std::filesystem::recursive_directory_iterator end;
        while (!code && iterator != end) {
            if (iterator->is_regular_file(code)) {
                const std::filesystem::path relative = iterator->path().lexically_relative(root_);
                const std::string normalized = normalize_path(relative.generic_string());
                if (!normalized.empty()) {
                    files_[normalized] = iterator->path();
                }
            }
            code.clear();
            iterator.increment(code);
        }
        code.clear();

        if (!manifest_.empty()) {
            std::filesystem::path manifest_path(manifest_);
            if (manifest_path.is_relative()) {
                manifest_path = root_ / manifest_path;
            }
            manifest_path = manifest_path.lexically_normal();
            const std::filesystem::path manifest_relative = manifest_path.lexically_relative(root_);
            if (!manifest_relative.empty() && *manifest_relative.begin() != "..") {
                manifest_key_ = normalize_path(manifest_relative.generic_string());
            }
            std::error_code exists_code;
            if (std::filesystem::exists(manifest_path, exists_code)) {
                CookedManifest manifest;
                if (!load_manifest(manifest_path, manifest, error)) {
                    return false;
                }
                index_manifest(manifest);
                manifest_indexed_ = true;
            }
        }
        return true;
    }

    void index_manifest(const CookedManifest& manifest) const {
        for (const ManifestAsset& asset : manifest.assets) {
            for (const ProductInfo& product : asset.products) {
                const std::string key = normalize_path(product.path);
                if (key.empty()) {
                    continue;
                }
                by_id_[std::make_tuple(asset.id.hi, asset.id.lo, static_cast<u32>(product.kind),
                                       product.sub)] = key;
                id_by_path_[key] = std::make_tuple(asset.id, product.kind, product.sub);
            }
        }
    }

    [[nodiscard]] int priority() const override { return priority_; }
    [[nodiscard]] u64 sequence() const override { return sequence_; }

    [[nodiscard]] bool find(std::string_view path, SourceEntry& entry) const override {
        const std::string key = normalize_path(path);
        if (key.empty()) {
            return false;
        }
        const auto found = files_.find(key);
        if (found == files_.end()) {
            return false;
        }
        entry = SourceEntry{};
        entry.path = key;
        const auto identity = id_by_path_.find(key);
        if (identity != id_by_path_.end()) {
            entry.id = std::get<0>(identity->second);
            entry.kind = std::get<1>(identity->second);
            entry.sub = std::get<2>(identity->second);
            entry.has_id = true;
        }
        return true;
    }

    [[nodiscard]] bool find(const AssetId& id, ProductKind kind, u32 sub, SourceEntry& entry) const override {
        if (!id.valid()) {
            return false;
        }
        const auto found = by_id_.find(std::make_tuple(id.hi, id.lo, static_cast<u32>(kind), sub));
        if (found == by_id_.end()) {
            return false;
        }
        entry = SourceEntry{};
        entry.path = found->second;
        entry.id = id;
        entry.kind = kind;
        entry.sub = sub;
        entry.has_id = true;
        return true;
    }

    [[nodiscard]] bool read(const SourceEntry& entry, std::vector<u8>& bytes,
                            std::string* error) const override {
        const auto found = files_.find(entry.path);
        if (found == files_.end()) {
            set_error(error, "cooked file is not indexed: " + entry.path);
            return false;
        }
        return read_file(found->second, bytes, error);
    }

    [[nodiscard]] ProbeResult probe(std::string_view path) const override {
        ProbeResult result;
        // The registry validates the key with normalize_pak_path before calling
        // here; these checks are the containment backstop before any stat.
        if (path.empty()) {
            return result;
        }
        const std::filesystem::path relative{std::string(path)};
        if (relative.is_absolute() || !relative.root_name().empty()) {
            return result;
        }
        const std::filesystem::path target = (root_ / relative).lexically_normal();
        const std::filesystem::path inside = target.lexically_relative(root_);
        if (inside.empty() || *inside.begin() == "..") {
            return result;
        }
        result.candidate = true;

        // Exactly one stat for exactly this key; no recursive rescan.
        std::error_code code;
        if (!std::filesystem::is_regular_file(target, code) || code) {
            return result;
        }
        result.found = true;
        const std::string key = normalize_path(path);
        if (key.empty()) {
            return result;
        }
        files_.emplace(key, target);

        // A manifest that arrived after mount is the only case where identity
        // needs refreshing: the mount snapshot had no manifest to index.
        if (!manifest_indexed_ && !manifest_key_.empty() && key == manifest_key_) {
            CookedManifest manifest;
            if (load_manifest(target, manifest, nullptr)) {
                index_manifest(manifest);
                manifest_indexed_ = true;
            }
        }
        result.accepted = true;
        return result;
    }

private:
    std::filesystem::path root_;
    std::string manifest_;
    int priority_ = 0;
    u64 sequence_ = 0;
    std::string manifest_key_;
    mutable bool manifest_indexed_ = false;
    mutable std::map<std::string, std::filesystem::path> files_;
    mutable std::map<SortKey, std::string> by_id_;
    mutable std::map<std::string, std::tuple<AssetId, ProductKind, u32>> id_by_path_;
};

class PakSource final : public Source {
public:
    PakSource(const std::filesystem::path& path, int priority, u64 sequence)
        : path_(path), priority_(priority), sequence_(sequence) {}

    // Mounted paks are trusted cooked input: opt in to the CPU-only string-table
    // validation so a malformed path table cannot reach per-entry path carving.
    [[nodiscard]] bool open(std::string* error) {
        PakOpenOptions options;
        options.strict_string_table = true;
        return reader_.open(path_, options, error);
    }

    [[nodiscard]] int priority() const override { return priority_; }
    [[nodiscard]] u64 sequence() const override { return sequence_; }

    [[nodiscard]] bool find(std::string_view path, SourceEntry& entry) const override {
        const PakEntry* found = reader_.find(path);
        if (found == nullptr) {
            return false;
        }
        entry = SourceEntry{};
        entry.path = found->path;
        entry.id = found->id;
        entry.kind = found->kind;
        entry.sub = found->sub;
        entry.has_id = true;
        return true;
    }

    [[nodiscard]] bool find(const AssetId& id, ProductKind kind, u32 sub, SourceEntry& entry) const override {
        const PakEntry* found = reader_.find(id, kind, sub);
        if (found == nullptr) {
            return false;
        }
        entry = SourceEntry{};
        entry.path = found->path;
        entry.id = found->id;
        entry.kind = found->kind;
        entry.sub = found->sub;
        entry.has_id = true;
        return true;
    }

    [[nodiscard]] bool read(const SourceEntry& entry, std::vector<u8>& bytes,
                            std::string* error) const override {
        return reader_.read_path(entry.path, bytes, error);
    }

private:
    std::filesystem::path path_;
    int priority_ = 0;
    u64 sequence_ = 0;
    PakReader reader_;
};

class LayeredPakSource final : public Source {
public:
    LayeredPakSource(LayeredPak layered, int priority, u64 sequence)
        : layered_(std::move(layered)), priority_(priority), sequence_(sequence) {}

    [[nodiscard]] int priority() const override { return priority_; }
    [[nodiscard]] u64 sequence() const override { return sequence_; }

    [[nodiscard]] bool find(std::string_view path, SourceEntry& entry) const override {
        const PakEntry* found = layered_.find(path);
        if (found == nullptr) {
            return false;
        }
        entry = SourceEntry{};
        entry.path = found->path;
        entry.id = found->id;
        entry.kind = found->kind;
        entry.sub = found->sub;
        entry.has_id = true;
        return true;
    }

    [[nodiscard]] bool find(const AssetId& id, ProductKind kind, u32 sub, SourceEntry& entry) const override {
        const PakEntry* found = layered_.find(id, kind, sub);
        if (found == nullptr) {
            return false;
        }
        entry = SourceEntry{};
        entry.path = found->path;
        entry.id = found->id;
        entry.kind = found->kind;
        entry.sub = found->sub;
        entry.has_id = true;
        return true;
    }

    [[nodiscard]] bool read(const SourceEntry& entry, std::vector<u8>& bytes,
                            std::string* error) const override {
        return layered_.read(entry.path, bytes, error);
    }

private:
    LayeredPak layered_;
    int priority_ = 0;
    u64 sequence_ = 0;
};

} // namespace

struct AssetRegistry::Impl {
    mutable std::mutex mutex;
    // Shared so a load can keep its Source alive after dropping the registry
    // mutex. clear() destroys the vector entry, not the Source object.
    std::vector<std::shared_ptr<Source>> sources;
    mutable std::map<std::string, AssetBlobHandle> cache;
    mutable std::vector<MissingProduct> missing;
    u64 generation = 1;
    u64 next_sequence = 1;

    // One mutex per normalized path. A cold load holds only this mutex while
    // reading and hashing, so distinct paths load in parallel while two callers
    // asking for the same path share one read. Slots live for the registry's
    // lifetime; their count is bounded by the paths ever resolved.
    struct PendingLoad {
        std::mutex mutex;
    };
    std::map<std::string, std::shared_ptr<PendingLoad>> pending;

    // Bumped whenever cached bytes are dropped or replaced. A load that started
    // before the bump discards its result instead of publishing stale bytes.
    u64 cache_epoch = 1;
    std::map<std::string, u64> key_epochs;

    [[nodiscard]] std::shared_ptr<PendingLoad> slot_for(const std::string& key) {
        const auto found = pending.find(key);
        if (found != pending.end()) {
            return found->second;
        }
        auto slot = std::make_shared<PendingLoad>();
        pending.emplace(key, slot);
        return slot;
    }

    [[nodiscard]] u64 key_epoch(const std::string& key) const {
        const auto found = key_epochs.find(key);
        return found == key_epochs.end() ? 0 : found->second;
    }

    void bump_key_epoch(const std::string& key) { ++key_epochs[key]; }

    [[nodiscard]] bool view_changed(u64 seen_generation, u64 seen_cache_epoch, const std::string& key,
                                    u64 seen_key_epoch) const {
        return generation != seen_generation || cache_epoch != seen_cache_epoch ||
               key_epoch(key) != seen_key_epoch;
    }

    void sort_sources() {
        std::stable_sort(sources.begin(), sources.end(),
                         [](const std::shared_ptr<Source>& left, const std::shared_ptr<Source>& right) {
                             if (left->priority() != right->priority()) {
                                 return left->priority() > right->priority();
                             }
                             return left->sequence() > right->sequence();
                         });
    }

    [[nodiscard]] std::shared_ptr<Source> find_source(std::string_view path, SourceEntry& entry) const {
        for (const std::shared_ptr<Source>& source : sources) {
            if (source->find(path, entry)) {
                return source;
            }
        }
        return nullptr;
    }

    [[nodiscard]] std::shared_ptr<Source> find_source(const AssetId& id, ProductKind kind, u32 sub,
                                                      SourceEntry& entry) const {
        for (const std::shared_ptr<Source>& source : sources) {
            if (source->find(id, kind, sub, entry)) {
                return source;
            }
        }
        return nullptr;
    }

    // Called with the mutex held from contains()/resolve(). Returns true when a
    // loose snapshot was refreshed, so the caller must re-run find_source().
    [[nodiscard]] bool probe_late(std::string_view path) {
        if (!late_probe_enabled()) {
            return false;
        }
        // normalize_pak_path rejects empty, absolute, drive-qualified and ".."
        // keys before any filesystem call happens.
        const std::string key = normalize_path(path);
        if (key.empty() || sources.empty()) {
            return false;
        }
        // sources[0] is the highest-priority mount. A pak/layered source is
        // authoritative and final, so a lower-priority loose file cannot win.
        const ProbeResult result = sources.front()->probe(key);
        if (!result.candidate) {
            return false;
        }
        g_late_probe_count.fetch_add(1u, std::memory_order_relaxed);
        if (result.found) {
            g_late_probe_found.fetch_add(1u, std::memory_order_relaxed);
        }
        if (!result.accepted) {
            return false;
        }
        g_late_probe_accepted.fetch_add(1u, std::memory_order_relaxed);
        // No stale negative may be reused: a load already in flight discards
        // its result, and consumers observe a new registry generation.
        bump_key_epoch(key);
        ++generation;
        return true;
    }

    void record_missing(SourceEntry entry, bool has_id) const {
        MissingProduct missing_product;
        missing_product.path = std::move(entry.path);
        missing_product.id = entry.id;
        missing_product.kind = entry.kind;
        missing_product.sub = entry.sub;
        missing_product.has_id = has_id;
        missing.push_back(std::move(missing_product));
    }

    enum class LoadResult { Published, Retry, Failed };

    // Called without the registry mutex, with the per-key slot mutex held.
    // The read and the hash are the expensive part; they now run outside the
    // registry lock. Publishing happens under it with an epoch recheck so a
    // concurrent mount/invalidate/publish cannot be overwritten by this load.
    [[nodiscard]] LoadResult load(const std::shared_ptr<Source>& source, const SourceEntry& entry,
                                  const std::string& key, u64 seen_generation, u64 seen_cache_epoch,
                                  u64 seen_key_epoch, AssetBlobHandle& out, std::string* error) const {
        std::vector<u8> bytes;
        std::string read_error;
        if (!source->read(entry, bytes, &read_error)) {
            std::lock_guard<std::mutex> lock(mutex);
            if (!view_changed(seen_generation, seen_cache_epoch, key, seen_key_epoch)) {
                record_missing(entry, entry.has_id);
            }
            set_error(error, read_error);
            return LoadResult::Failed;
        }

        auto blob = std::make_shared<AssetBlob>();
        blob->path = entry.path;
        blob->hash = hash128(bytes);
        blob->bytes = std::move(bytes);
        blob->generation = seen_generation;

        std::lock_guard<std::mutex> lock(mutex);
        const auto published = cache.find(key);
        if (published != cache.end()) {
            // A reload published a blob, or another load finished first.
            out = published->second;
            return LoadResult::Published;
        }
        if (view_changed(seen_generation, seen_cache_epoch, key, seen_key_epoch)) {
            return LoadResult::Retry;
        }
        cache[key] = blob;
        out = blob;
        return LoadResult::Published;
    }
};

AssetRegistry::AssetRegistry() : impl_(std::make_unique<Impl>()) {}
AssetRegistry::~AssetRegistry() = default;

bool AssetRegistry::mount(const MountDesc& desc, std::string* error) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const u64 sequence = impl_->next_sequence++;

    if (desc.kind == MountDesc::Kind::Directory) {
        auto source = std::make_shared<LooseSource>(desc.path, desc.manifest, desc.priority, sequence);
        if (!source->open(error)) {
            return false;
        }
        impl_->sources.push_back(std::move(source));
    } else {
        auto source = std::make_shared<PakSource>(desc.path, desc.priority, sequence);
        if (!source->open(error)) {
            return false;
        }
        impl_->sources.push_back(std::move(source));
    }

    impl_->sort_sources();
    // A later mount can outrank every source already present, so cached bytes
    // and recorded misses from the old view are no longer authoritative.
    impl_->cache.clear();
    impl_->missing.clear();
    ++impl_->generation;
    return true;
}

bool AssetRegistry::mount_directory(const std::filesystem::path& root, int priority, std::string manifest,
                                    std::string* error) {
    MountDesc desc;
    desc.kind = MountDesc::Kind::Directory;
    desc.path = root;
    desc.priority = priority;
    desc.manifest = std::move(manifest);
    return mount(desc, error);
}

bool AssetRegistry::mount_pak(const std::filesystem::path& path, int priority, std::string* error) {
    MountDesc desc;
    desc.kind = MountDesc::Kind::Pak;
    desc.path = path;
    desc.priority = priority;
    return mount(desc, error);
}

bool AssetRegistry::mount_layered_pak(LayeredPak layered, int priority, std::string* error) {
    if (layered.layer_count() == 0) {
        set_error(error, "cannot mount an empty layered pak");
        return false;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const u64 sequence = impl_->next_sequence++;
    impl_->sources.push_back(std::make_shared<LayeredPakSource>(std::move(layered), priority, sequence));
    impl_->sort_sources();
    impl_->cache.clear();
    impl_->missing.clear();
    ++impl_->generation;
    return true;
}

void AssetRegistry::clear() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->sources.clear();
    impl_->cache.clear();
    impl_->missing.clear();
    // Keep the generation monotonic; old handles stay valid and new blobs are
    // distinguishable from anything published before the clear.
    ++impl_->generation;
}

AssetBlobHandle AssetRegistry::resolve(std::string_view path, std::string* error) const {
    for (;;) {
        std::string key;
        std::shared_ptr<Source> source;
        SourceEntry entry;
        std::shared_ptr<Impl::PendingLoad> slot;
        u64 generation = 0;
        u64 cache_epoch = 0;
        u64 key_epoch = 0;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            key = normalize_path(path);
            if (key.empty()) {
                set_error(error, "invalid asset path: " + std::string(path));
                return nullptr;
            }
            source = impl_->find_source(key, entry);
            if (source == nullptr && impl_->probe_late(key)) {
                source = impl_->find_source(key, entry);
            }
            if (source == nullptr) {
                SourceEntry missing;
                missing.path = key;
                impl_->record_missing(std::move(missing), false);
                set_error(error, "asset not found: " + key);
                return nullptr;
            }
            const auto cached = impl_->cache.find(key);
            if (cached != impl_->cache.end()) {
                return cached->second;
            }
            slot = impl_->slot_for(key);
            generation = impl_->generation;
            cache_epoch = impl_->cache_epoch;
            key_epoch = impl_->key_epoch(key);
        }

        // Only this key is serialized. Other keys load concurrently.
        std::lock_guard<std::mutex> slot_lock(slot->mutex);
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (impl_->view_changed(generation, cache_epoch, key, key_epoch)) {
                continue;
            }
            const auto cached = impl_->cache.find(key);
            if (cached != impl_->cache.end()) {
                return cached->second;
            }
        }

        AssetBlobHandle result;
        if (impl_->load(source, entry, key, generation, cache_epoch, key_epoch, result, error) ==
            Impl::LoadResult::Retry) {
            continue;
        }
        return result;
    }
}

AssetBlobHandle AssetRegistry::resolve(const AssetId& id, ProductKind kind, u32 sub,
                                       std::string* error) const {
    for (;;) {
        std::string key;
        std::shared_ptr<Source> source;
        SourceEntry entry;
        std::shared_ptr<Impl::PendingLoad> slot;
        u64 generation = 0;
        u64 cache_epoch = 0;
        u64 key_epoch = 0;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (!id.valid()) {
                set_error(error, "invalid asset id");
                return nullptr;
            }
            source = impl_->find_source(id, kind, sub, entry);
            if (source == nullptr) {
                SourceEntry missing;
                missing.id = id;
                missing.kind = kind;
                missing.sub = sub;
                missing.has_id = true;
                impl_->record_missing(std::move(missing), true);
                set_error(error, "asset product not found: " + asset_id_to_string(id) + " kind " +
                                     std::to_string(static_cast<u32>(kind)) + " sub " + std::to_string(sub));
                return nullptr;
            }
            key = entry.path;
            const auto cached = impl_->cache.find(key);
            if (cached != impl_->cache.end()) {
                return cached->second;
            }
            slot = impl_->slot_for(key);
            generation = impl_->generation;
            cache_epoch = impl_->cache_epoch;
            key_epoch = impl_->key_epoch(key);
        }

        std::lock_guard<std::mutex> slot_lock(slot->mutex);
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (impl_->view_changed(generation, cache_epoch, key, key_epoch)) {
                continue;
            }
            const auto cached = impl_->cache.find(key);
            if (cached != impl_->cache.end()) {
                return cached->second;
            }
        }

        AssetBlobHandle result;
        if (impl_->load(source, entry, key, generation, cache_epoch, key_epoch, result, error) ==
            Impl::LoadResult::Retry) {
            continue;
        }
        return result;
    }
}

bool AssetRegistry::identity(std::string_view path, AssetId& id, ProductKind& kind, u32& sub) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string key = normalize_path(path);
    if (key.empty()) {
        return false;
    }
    SourceEntry entry;
    if (impl_->find_source(key, entry) == nullptr || !entry.has_id) {
        return false;
    }
    id = entry.id;
    kind = entry.kind;
    sub = entry.sub;
    return true;
}

bool AssetRegistry::contains(std::string_view path) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string key = normalize_path(path);
    if (key.empty()) {
        return false;
    }
    SourceEntry entry;
    if (impl_->find_source(key, entry) != nullptr) {
        return true;
    }
    if (impl_->probe_late(key)) {
        return impl_->find_source(key, entry) != nullptr;
    }
    return false;
}

void AssetRegistry::invalidate(std::string_view path) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string key = normalize_path(path);
    if (!key.empty()) {
        impl_->cache.erase(key);
        impl_->bump_key_epoch(key);
    }
}

void AssetRegistry::invalidate_all() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->cache.clear();
    ++impl_->cache_epoch;
    impl_->key_epochs.clear();
}

void AssetRegistry::publish(std::string path, AssetBlobHandle blob) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string key = normalize_path(path);
    if (key.empty()) {
        return;
    }
    // A load already in flight for this key must not overwrite the published
    // bytes (or re-insert a blob that publish just erased).
    impl_->bump_key_epoch(key);
    if (blob == nullptr) {
        impl_->cache.erase(key);
        return;
    }
    impl_->cache[key] = std::move(blob);
    if (impl_->cache[key]->generation > impl_->generation) {
        impl_->generation = impl_->cache[key]->generation;
    }
}

u64 AssetRegistry::generation() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->generation;
}

std::vector<MissingProduct> AssetRegistry::missing_products() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->missing;
}

void AssetRegistry::clear_missing() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->missing.clear();
}

usize AssetRegistry::source_count() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->sources.size();
}

void set_late_probe_enabled(bool enabled) noexcept {
    g_late_probe_enabled.store(enabled, std::memory_order_relaxed);
}

bool late_probe_enabled() noexcept {
    return g_late_probe_enabled.load(std::memory_order_relaxed);
}

void reset_late_probe_stats() noexcept {
    g_late_probe_count.store(0u, std::memory_order_relaxed);
    g_late_probe_found.store(0u, std::memory_order_relaxed);
    g_late_probe_accepted.store(0u, std::memory_order_relaxed);
}

u64 late_probe_count() noexcept {
    return g_late_probe_count.load(std::memory_order_relaxed);
}

u64 late_probe_found() noexcept {
    return g_late_probe_found.load(std::memory_order_relaxed);
}

u64 late_probe_accepted() noexcept {
    return g_late_probe_accepted.load(std::memory_order_relaxed);
}

} // namespace whale::asset
