// Writer/reader round trips for the binary formats declared in whale/core/FormatMagic.h.
//
// The point of this file is not to re-test each format's logic (those live next to the formats); it is
// to pin each *writer* to the *registry*: a writer that stops emitting the registered magic fails here
// no matter how self-consistent its own round trip is. The historical bug was exactly that - a writer
// and its reader drifted away from the shared definition and nothing else noticed.

#include "test_framework.h"
#include "whale/ai/BehaviorTree.h"
#include "whale/asset/Delta.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"
#include "whale/asset/StrataFormat.h"
#include "whale/core/FormatMagic.h"
#include "whale/navigation/NavMesh.h"
#include "whale/particles/EmitterAsset.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"

#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace whale;
using namespace whale::ai;
using namespace whale::asset;
using namespace whale::particles;

// True when `bytes` begins with the registered magic (comparing only the entry's used width).
bool starts_with(std::span<const u8> bytes, const format::MagicEntry& entry) {
    if (bytes.size() < entry.size) {
        return false;
    }
    for (usize index = 0; index < entry.size; ++index) {
        if (bytes[index] != entry.bytes[index]) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE(format_round_trip_scene_writer_emits_registry_magic) {
    Scene scene;
    const std::vector<u8> bytes = save_scene(scene, scene.components());
    CHECK(starts_with(bytes, format::kScene));

    Scene loaded;
    CHECK(load_scene(loaded, loaded.components(), bytes));
}

TEST_CASE(format_round_trip_behavior_tree_writer_emits_registry_magic) {
    TreeBuilder builder;
    const NodeId root = builder.add_composite(CompositeType::Sequence, "seq");
    // A composite with no children fails validation, and a tree that fails validation does not build, so
    // one wait task is the smallest tree that can actually be serialised.
    TaskSpec wait;
    wait.type = TaskType::Wait;
    wait.duration = 0.1f;
    const NodeId child = builder.add_task(wait, "wait");
    builder.add_child(root, child);
    builder.set_root(root);
    std::expected<BehaviorTree, TreeValidationError> built = std::move(builder).build();
    REQUIRE(built.has_value());

    const Array<u8> bytes = built->serialize();
    const std::span<const u8> view(bytes.data(), bytes.size());
    CHECK(starts_with(view, format::kBehaviorTree));

    // The reader must accept what the writer produced, so the pair cannot drift apart silently.
    std::expected<BehaviorTree, TreeValidationError> decoded = BehaviorTree::deserialize(view);
    CHECK(decoded.has_value());
}

TEST_CASE(format_round_trip_emitter_writer_emits_registry_magic) {
    EmitterAsset asset;
    asset.name = "round.trip";
    const std::vector<u8> bytes = encode_emitter_asset(asset);
    CHECK(starts_with(bytes, format::kEmitter));

    EmitterAsset decoded;
    std::string error;
    CHECK(decode_emitter_asset(bytes, decoded, &error));
    CHECK(decoded.name == asset.name);
}

TEST_CASE(format_round_trip_emitter_friction_survives_and_is_bounded) {
    EmitterAsset asset;
    asset.name = "friction";
    asset.friction = 0.45f;
    const std::vector<u8> bytes = encode_emitter_asset(asset);
    EmitterAsset decoded;
    std::string error;
    REQUIRE(decode_emitter_asset(bytes, decoded, &error));
    CHECK_NEAR(decoded.friction, 0.45, 1.0e-6);
    CHECK(decoded == asset);

    asset.friction = -0.1f;
    CHECK(!validate_emitter_asset(asset, &error));
    asset.friction = 1.1f;
    CHECK(!validate_emitter_asset(asset, &error));
    asset.friction = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!validate_emitter_asset(asset, &error));
}

TEST_CASE(format_round_trip_manifest_writer_emits_registry_magic) {
    asset::CookedManifest manifest;
    manifest.package = "test";
    manifest.platform = "windows";
    manifest.profile = "dev";
    std::string error;
    const std::vector<u8> bytes = asset::encode_manifest(manifest, &error);
    CHECK(starts_with(bytes, format::kManifest));
}

TEST_CASE(format_round_trip_strata_writer_emits_registry_magic) {
    // An empty strata asset is a legal header-only archive; the writer still has to stamp the magic.
    const asset::StrataAsset strata;
    const std::vector<u8> bytes = asset::encode_strata(strata);
    CHECK(!bytes.empty());
    CHECK(starts_with(bytes, format::kStrata));
}

TEST_CASE(format_round_trip_pak_writer_emits_registry_magic) {
    std::vector<asset::PakBuildEntry> entries;
    asset::PakBuildEntry entry;
    entry.path = "data/test.bin";
    entry.bytes = {'h', 'e', 'l', 'l', 'o'};
    entries.push_back(entry);

    std::string error;
    const asset::PakBuildResult pak = asset::build_pak(entries, {}, &error);
    CHECK(starts_with(pak.bytes, format::kPak));

    asset::PakReader reader;
    CHECK(reader.open(pak.bytes, &error));
    CHECK(reader.find("data/test.bin") != nullptr);
}

TEST_CASE(format_round_trip_delta_writer_emits_registry_magic) {
    const std::vector<u8> old_bytes = {'a', 'b', 'c', 'd', 'e'};
    const std::vector<u8> new_bytes = {'a', 'b', 'c', 'x', 'y', 'z'};
    std::vector<u8> delta;
    std::string error;
    CHECK(asset::make_delta(old_bytes, new_bytes, 3, delta, &error));
    CHECK(starts_with(delta, format::kDelta));

    std::vector<u8> decoded;
    CHECK(asset::apply_delta(old_bytes, delta, decoded, &error));
    CHECK(decoded == new_bytes);
    // The applied product is the base payload, so it must not carry the delta magic.
    CHECK(!starts_with(decoded, format::kDelta));
}
