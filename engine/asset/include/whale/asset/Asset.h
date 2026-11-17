#pragma once

// Asset root class (architecture step 4).
//
// Every cooked thing the engine can reference — mesh, material, texture, clip, atlas, page — is an `Asset`.
// The class exists for three facts and nothing else: who it is (`id`), what it is (`type_name`), and whether
// it is usable right now (`state`). Payload ownership stays with the concrete subclasses, because a mesh and
// a texture have nothing in common beyond those three answers.
//
// Rules borrowed from what an engine's asset level actually needs (read at depth 1, no names reused):
//  * Identity is a value, not a pointer. `AssetId` is the 128-bit key `asset` already uses, so an id survives
//    a reload and can be written to a file.
//  * State is explicit and monotonic per load attempt: `Unloaded -> Loading -> Loaded | Failed`. A consumer
//    that finds `Failed` must fall back, not retry inline.
//  * An asset never refers to a device object. Uploading is the renderer's step, so an asset can be created,
//    cooked and tested without a GPU.

#include "AssetId.h"
#include "whale/core/Config.h"

#include <string>
#include <string_view>

namespace whale::asset {

enum class AssetState : u8 {
    Unloaded = 0,
    Loading = 1,
    Loaded = 2,
    Failed = 3,
};

[[nodiscard]] std::string_view asset_state_name(AssetState state);

// Base class for cooked content. Non-copyable: identity and load state belong to one object, and a copy
// would make two objects claim the same id.
class Asset {
public:
    explicit Asset(AssetId id) : id_(id) {}
    virtual ~Asset() = default;
    Asset(const Asset&) = delete;
    Asset& operator=(const Asset&) = delete;

    // Stable for the lifetime of the object, and across a reload of the same source.
    [[nodiscard]] AssetId id() const { return id_; }
    // Concrete kind ("mesh", "material", "texture", ...). Used for diagnostics and for the registry's type
    // filter; nothing dispatches on it at runtime.
    [[nodiscard]] virtual std::string_view type_name() const = 0;

    [[nodiscard]] AssetState state() const { return state_; }
    [[nodiscard]] bool usable() const { return state_ == AssetState::Loaded; }
    // Reason the last load attempt failed; empty unless `state() == Failed`.
    [[nodiscard]] std::string_view error() const { return error_; }

    // Transitions. `Loaded` and `Failed` are terminal for one attempt; starting a new attempt goes back
    // through `Loading`, which is the only way to clear the error text.
    void mark_loading();
    void mark_loaded(u64 byte_size);
    void mark_failed(std::string_view reason);
    void mark_unloaded();

    // Bytes this asset costs once loaded, for budgets and logs. Zero until `mark_loaded`.
    [[nodiscard]] u64 byte_size() const { return byte_size_; }

protected:
    // Subclasses that keep their payload elsewhere report it here.
    void set_byte_size(u64 byte_size) { byte_size_ = byte_size; }

private:
    AssetId id_{};
    AssetState state_ = AssetState::Unloaded;
    std::string error_;
    u64 byte_size_ = 0;
};

} // namespace whale::asset
