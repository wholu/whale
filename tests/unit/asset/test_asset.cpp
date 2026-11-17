#include "whale/asset/Asset.h"

#include "test_framework.h"

using namespace whale;
using namespace whale::asset;

namespace {

class StubAsset : public Asset {
public:
    explicit StubAsset(AssetId id) : Asset(id) {}
    std::string_view type_name() const override { return "stub"; }
};

} // namespace

TEST_CASE(asset_starts_unloaded_with_identity) {
    const AssetId id{0x11u, 0x22u};
    StubAsset asset(id);
    REQUIRE(asset.id().hi == 0x11u);
    REQUIRE(asset.id().lo == 0x22u);
    REQUIRE(asset.type_name() == "stub");
    REQUIRE(asset.state() == AssetState::Unloaded);
    REQUIRE(!asset.usable());
    REQUIRE(asset.byte_size() == 0u);
    REQUIRE(asset.error().empty());
}

TEST_CASE(asset_load_transitions_and_reports_size) {
    StubAsset asset{AssetId{1u, 2u}};
    asset.mark_loading();
    REQUIRE(asset.state() == AssetState::Loading);
    REQUIRE(!asset.usable());
    asset.mark_loaded(4096u);
    REQUIRE(asset.usable());
    REQUIRE(asset.state() == AssetState::Loaded);
    REQUIRE(asset.byte_size() == 4096u);
    REQUIRE(asset.error().empty());
}

TEST_CASE(asset_failure_keeps_reason_and_is_not_usable) {
    StubAsset asset{AssetId{3u, 4u}};
    asset.mark_failed("cooked header mismatch");
    REQUIRE(asset.state() == AssetState::Failed);
    REQUIRE(!asset.usable());
    REQUIRE(asset.error() == "cooked header mismatch");
    REQUIRE(asset.byte_size() == 0u);
}

TEST_CASE(asset_new_attempt_clears_previous_error) {
    StubAsset asset{AssetId{5u, 6u}};
    asset.mark_failed("gone");
    REQUIRE(asset.error() == "gone");
    // A retry that starts must not report the old reason next to a fresh attempt.
    asset.mark_loading();
    REQUIRE(asset.state() == AssetState::Loading);
    REQUIRE(asset.error().empty());
    asset.mark_loaded(128u);
    REQUIRE(asset.usable());
    REQUIRE(asset.error().empty());
}

TEST_CASE(asset_unload_keeps_last_error_and_drops_size) {
    StubAsset asset{AssetId{7u, 8u}};
    asset.mark_loaded(64u);
    REQUIRE(asset.byte_size() == 64u);
    asset.mark_unloaded();
    REQUIRE(asset.state() == AssetState::Unloaded);
    REQUIRE(asset.byte_size() == 0u);
    // "Why did this go away" survives the unload.
    asset.mark_failed("evicted");
    asset.mark_unloaded();
    REQUIRE(asset.error() == "evicted");
    REQUIRE(asset_state_name(AssetState::Unloaded) == "unloaded");
}
