#include "whale/asset/Asset.h"

namespace whale::asset {

std::string_view asset_state_name(AssetState state) {
    switch (state) {
    case AssetState::Unloaded:
        return "unloaded";
    case AssetState::Loading:
        return "loading";
    case AssetState::Loaded:
        return "loaded";
    case AssetState::Failed:
        return "failed";
    }
    return "unknown";
}

void Asset::mark_loading() {
    // Starting a new attempt is the only thing that clears a previous failure, so a stale reason can never
    // be reported next to a fresh attempt.
    state_ = AssetState::Loading;
    error_.clear();
    byte_size_ = 0;
}

void Asset::mark_loaded(u64 byte_size) {
    state_ = AssetState::Loaded;
    error_.clear();
    byte_size_ = byte_size;
}

void Asset::mark_failed(std::string_view reason) {
    state_ = AssetState::Failed;
    error_.assign(reason);
    byte_size_ = 0;
}

void Asset::mark_unloaded() {
    // Unloading keeps the last error: "why did this go away" is the question a consumer actually asks.
    state_ = AssetState::Unloaded;
    byte_size_ = 0;
}

} // namespace whale::asset
