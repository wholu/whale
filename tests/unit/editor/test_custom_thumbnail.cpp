#include "whale/editor/ThumbnailCache.h"
#include "whale/editor/UndoStack.h"

#include "test_framework.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

// Fixture reused locally from tests/unit/editor/test_asset_depth.cpp
// (editor_asset_thumbnail_cache_key_hit_and_eviction): a unique temp directory
// that is removed on scope exit.
namespace fs = std::filesystem;

std::string unique_suffix() {
    static u64 counter = 0;
    ++counter;
    return std::to_string(
               static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count())) +
           "_" + std::to_string(counter);
}

struct TempDir {
    fs::path path;

    explicit TempDir(const std::string& name) {
        path = fs::temp_directory_path() / ("whale_cthumb_" + name + "_" + unique_suffix());
        std::error_code code;
        fs::remove_all(path, code);
        fs::create_directories(path, code);
    }
    ~TempDir() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

ThumbnailImage solid_image(u32 width, u32 height, u8 r, u8 g, u8 b, u8 a) {
    ThumbnailImage image;
    image.width = width;
    image.height = height;
    image.rgba.assign(static_cast<usize>(width) * height * 4, 0);
    for (usize pixel = 0; pixel < static_cast<usize>(width) * height; ++pixel) {
        image.rgba[pixel * 4 + 0] = r;
        image.rgba[pixel * 4 + 1] = g;
        image.rgba[pixel * 4 + 2] = b;
        image.rgba[pixel * 4 + 3] = a;
    }
    return image;
}

bool same_size(const ThumbnailSize& size, u32 width, u32 height) {
    return size.width == width && size.height == height;
}

} // namespace

TEST_CASE(editor_custom_thumbnail_persists_across_cache_instances) {
    TempDir temp("persist");
    const ThumbnailKey key{asset::make_asset_id("custom-key"), asset::hash128("custom-hash"), 77};
    const ThumbnailImage custom = solid_image(4, 2, 12, 34, 56, 255);

    {
        ThumbnailCache cache(temp.path / "thumbs");
        cache.set_custom_thumbnails_enabled(true);
        UndoStack undo;
        REQUIRE(cache.set_custom_thumbnail(key, custom, undo, "Set") == CustomThumbnailResult::Ok);
    }

 // A fresh instance has an empty memory tier: the custom record is read from
 // its dedicated sidecar and served instead of a procedural swatch.
    ThumbnailCache fresh(temp.path / "thumbs");
    fresh.set_custom_thumbnails_enabled(true);
    const ThumbnailImage served = fresh.get_or_generate(key, AssetKind::Image, 48);
    REQUIRE(served.valid());
    CHECK(served.width == 4);
    CHECK(served.height == 2);
    CHECK(served.rgba == custom.rgba);
    CHECK(served.rgba != ThumbnailCache::make_swatch(AssetKind::Image, key.content_hash, 48).rgba);
    CHECK(fresh.stats().generations == 1);

    ThumbnailImage read_back;
    CHECK(fresh.read_custom_thumbnail(key, read_back) == CustomThumbnailResult::Ok);
    CHECK(read_back.rgba == custom.rgba);
}

TEST_CASE(editor_custom_thumbnail_undo_restores_previous_states) {
    TempDir temp("undo");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    UndoStack undo;
    const ThumbnailKey key{asset::make_asset_id("undo-key"), asset::hash128("undo-hash"), 12};
    const ThumbnailImage a = solid_image(2, 1, 10, 20, 30, 255);
    const ThumbnailImage b = solid_image(2, 1, 70, 80, 90, 255);

    ThumbnailImage read;
    REQUIRE(cache.set_custom_thumbnail(key, a, undo, "Set A") == CustomThumbnailResult::Ok);
    CHECK(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == a.rgba);

 // Set on an existing key is a replace, not a second independent record.
    REQUIRE(cache.set_custom_thumbnail(key, b, undo, "Replace B") == CustomThumbnailResult::Ok);
    CHECK(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == b.rgba);

    REQUIRE(cache.clear_custom_thumbnail(key, undo, "Clear") == CustomThumbnailResult::Ok);
    CHECK(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Missing);
    CHECK(undo.undo_size() == 3);
    CHECK(undo.generation() == 3);

    REQUIRE(undo.undo());
    CHECK(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == b.rgba);
    CHECK(undo.undo_size() == 2);

    REQUIRE(undo.undo());
    CHECK(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == a.rgba);
    CHECK(undo.undo_size() == 1);

    REQUIRE(undo.undo());
    CHECK(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Missing);
    CHECK(undo.undo_size() == 0);
}

TEST_CASE(editor_custom_thumbnail_invalidation_and_unchanged_noop) {
    TempDir temp("invalidate");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    UndoStack undo;
    const ThumbnailKey key{asset::make_asset_id("inv-key"), asset::hash128("inv-hash"), 5};
    const ThumbnailImage a = solid_image(3, 3, 11, 22, 33, 255);
    const ThumbnailImage b = solid_image(3, 3, 44, 55, 66, 255);

 // A v1 swatch exists before the first custom mutation.
    const ThumbnailImage swatch = cache.get_or_generate(key, AssetKind::Scene, 32);
    REQUIRE(swatch.valid());
    REQUIRE(fs::exists(cache.path_for(key)));
    CHECK(cache.stats().generations == 1);

    REQUIRE(cache.set_custom_thumbnail(key, a, undo, "Set A") == CustomThumbnailResult::Ok);
    CHECK(cache.custom_invalidation_count() == 1);
    CHECK(!fs::exists(cache.path_for(key)));
    ThumbnailImage served = cache.get_or_generate(key, AssetKind::Scene, 32);
    CHECK(served.rgba == a.rgba);
    CHECK(cache.stats().generations == 2);
    CHECK(fs::exists(cache.path_for(key)));

 // An unchanged image is a NoChange: no write, no invalidation, no undo entry,
 // no extra generation on the following query.
    REQUIRE(cache.set_custom_thumbnail(key, a, undo, "Set A Again") == CustomThumbnailResult::NoChange);
    CHECK(cache.custom_invalidation_count() == 1);
    CHECK(undo.undo_size() == 1);
    CHECK(fs::exists(cache.path_for(key)));
    served = cache.get_or_generate(key, AssetKind::Scene, 32);
    CHECK(served.rgba == a.rgba);
    CHECK(cache.stats().generations == 2);

    REQUIRE(cache.set_custom_thumbnail(key, b, undo, "Replace B") == CustomThumbnailResult::Ok);
    CHECK(cache.custom_invalidation_count() == 2);
    CHECK(!fs::exists(cache.path_for(key)));
    served = cache.get_or_generate(key, AssetKind::Scene, 32);
    CHECK(served.rgba == b.rgba);
    CHECK(cache.stats().generations == 3);

    REQUIRE(cache.clear_custom_thumbnail(key, undo, "Clear") == CustomThumbnailResult::Ok);
    CHECK(cache.custom_invalidation_count() == 3);
    CHECK(!fs::exists(cache.path_for(key)));
    served = cache.get_or_generate(key, AssetKind::Scene, 32);
    CHECK(served.rgba == swatch.rgba);
    CHECK(cache.stats().generations == 4);
    CHECK(undo.undo_size() == 3);
}

TEST_CASE(editor_custom_thumbnail_capture_alpha_weighted_cap) {
 // 512x128 -> 256x64. Left half opaque red, right half fully transparent
 // but carrying a blue colour that must not bleed into the visible edge.
    ThumbnailImage big;
    big.width = 512;
    big.height = 128;
    big.rgba.assign(static_cast<usize>(512) * 128 * 4, 0);
    for (u32 y = 0; y < big.height; ++y) {
        for (u32 x = 0; x < big.width; ++x) {
            const usize index = (static_cast<usize>(y) * big.width + x) * 4;
            if (x < 256) {
                big.rgba[index + 0] = 200;
                big.rgba[index + 1] = 30;
                big.rgba[index + 2] = 40;
                big.rgba[index + 3] = 255;
            } else {
                big.rgba[index + 0] = 0;
                big.rgba[index + 1] = 0;
                big.rgba[index + 2] = 255;
                big.rgba[index + 3] = 0;
            }
        }
    }

    const ThumbnailImage capped = ThumbnailCache::cap_custom_rgba(big);
    REQUIRE(capped.valid());
    CHECK(capped.width == 256);
    CHECK(capped.height == 64);
 // Sample the first/last rows and the boundary columns on both sides; this
 // checks the whole filter contract without flooding the log on a failure.
    for (const u32 y : {0u, 32u, 63u}) {
        for (const u32 x : {0u, 64u, 127u, 128u, 192u, 255u}) {
            const usize index = (static_cast<usize>(y) * capped.width + x) * 4;
            if (x < 128) {
                CHECK(capped.rgba[index + 0] == 200);
                CHECK(capped.rgba[index + 1] == 30);
                CHECK(capped.rgba[index + 2] == 40);
                CHECK(capped.rgba[index + 3] == 255);
            } else {

 // alpha-weighted out of the result entirely.
                CHECK(capped.rgba[index + 0] == 0);
                CHECK(capped.rgba[index + 1] == 0);
                CHECK(capped.rgba[index + 2] == 0);
                CHECK(capped.rgba[index + 3] == 0);
            }
        }
    }

 // At or below the cap the bytes are returned unchanged.
    ThumbnailImage small;
    small.width = 128;
    small.height = 64;
    small.rgba.resize(static_cast<usize>(128) * 64 * 4);
    for (usize i = 0; i < small.rgba.size(); ++i) {
        small.rgba[i] = static_cast<u8>((i * 37) & 0xFFu);
    }
    const ThumbnailImage unchanged = ThumbnailCache::cap_custom_rgba(small);
    CHECK(unchanged.width == 128);
    CHECK(unchanged.height == 64);
    CHECK(unchanged.rgba == small.rgba);

    ThumbnailImage invalid;
    invalid.width = 0;
    invalid.height = 8;
    invalid.rgba.assign(8 * 4, 255);
    CHECK(!ThumbnailCache::cap_custom_rgba(invalid).valid());

    u32 width = 0;
    u32 height = 0;
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 infinity = std::numeric_limits<f32>::infinity();
    CHECK(!ThumbnailCache::valid_custom_size(nan, 64.0f, width, height));
    CHECK(!ThumbnailCache::valid_custom_size(64.0f, infinity, width, height));
    CHECK(!ThumbnailCache::valid_custom_size(0.0f, 64.0f, width, height));
    CHECK(!ThumbnailCache::valid_custom_size(64.0f, -1.0f, width, height));
    REQUIRE(ThumbnailCache::valid_custom_size(128.4f, 64.4f, width, height));
    CHECK(width == 128);
    CHECK(height == 64);
}

TEST_CASE(editor_custom_thumbnail_preview_size_fallback) {
    ThumbnailCache cache;
    CHECK(same_size(cache.preview_size(), 64, 64));

 // Missing, zero and non-finite stored sizes all fall back to the default.
    cache.set_custom_preview_size(0.0f, 0.0f);
    CHECK(same_size(cache.preview_size(), 64, 64));
    cache.set_custom_preview_size(std::numeric_limits<f32>::quiet_NaN(), 64.0f);
    CHECK(same_size(cache.preview_size(), 64, 64));
    cache.set_custom_preview_size(128.0f, std::numeric_limits<f32>::infinity());
    CHECK(same_size(cache.preview_size(), 64, 64));

 // A stored valid custom size wins, even over a later default change.
    cache.set_custom_preview_size(128.0f, 64.0f);
    CHECK(same_size(cache.preview_size(), 128, 64));
    cache.set_default_preview_size(200.0f, 100.0f);
    CHECK(same_size(cache.preview_size(), 128, 64));
    cache.clear_custom_preview_size();
    CHECK(same_size(cache.preview_size(), 200, 100));

 // Invalid design resolutions never replace a configured default.
    cache.set_default_preview_size(0.0f, 0.0f);
    CHECK(same_size(cache.preview_size(), 200, 100));
}

TEST_CASE(editor_custom_thumbnail_default_off_parity) {
    TempDir temp("default_off");
    ThumbnailCache cache(temp.path / "thumbs");
    const ThumbnailKey key{asset::make_asset_id("off-key"), asset::hash128("off-hash"), 9};

    CHECK(!cache.custom_thumbnails_enabled());
    CHECK(cache.path_for(key).extension() == ".thumb");
    CHECK(cache.custom_path_for(key).extension() == ".cthumb");
    CHECK(cache.path_for(key) != cache.custom_path_for(key));

 // draw_tile calls get_or_generate; with the opt-in off its bytes are the v1 swatch.
    const ThumbnailImage swatch = cache.get_or_generate(key, AssetKind::Text, 48);
    CHECK(swatch.rgba == ThumbnailCache::make_swatch(AssetKind::Text, key.content_hash, 48).rgba);

    const ThumbnailCacheStats before = cache.stats();
    UndoStack undo;
    const ThumbnailImage image = solid_image(2, 2, 7, 8, 9, 255);
    CHECK(cache.set_custom_thumbnail(key, image, undo, "Set") == CustomThumbnailResult::Unavailable);
    CHECK(cache.capture_custom_thumbnail(key, 2.0f, 2.0f, image.rgba, undo, "Capture") ==
          CustomThumbnailResult::Unavailable);
    CHECK(cache.clear_custom_thumbnail(key, undo, "Clear") == CustomThumbnailResult::Unavailable);
    CHECK(cache.export_custom_thumbnail(key, temp.path / "out.png") ==
          CustomThumbnailResult::Unavailable);
    CHECK(std::string(custom_thumbnail_result_name(CustomThumbnailResult::Unavailable)) ==
          "unavailable");

    const ThumbnailCacheStats after = cache.stats();
    CHECK(after.hits == before.hits);
    CHECK(after.misses == before.misses);
    CHECK(after.generations == before.generations);
    CHECK(after.memory_evictions == before.memory_evictions);
    CHECK(after.disk_evictions == before.disk_evictions);
    CHECK(after.memory_bytes == before.memory_bytes);
    CHECK(after.memory_entries == before.memory_entries);
    CHECK(after.disk_bytes == before.disk_bytes);
    CHECK(after.disk_files == before.disk_files);
    CHECK(undo.undo_size() == 0);
    CHECK(cache.custom_invalidation_count() == 0);
    CHECK(!fs::exists(cache.custom_path_for(key)));
}

// ("The Blueprint node template cache no longer
// records into the caller's transaction
// the reference suppresses the ambient transaction for objects its node-template cache
// retains, because the cache outlives the caller's transaction and an undo must
// not destroy what it holds. Whale has no ambient transaction, so the analogue
// is a retained sink that the cache records into instead of the caller's stack:
// a caller handing this cache an isolated ScopedUndoIsolation buffer would have
// the restore entry discarded while the cache's retained sidecar state survives.

TEST_CASE(editor_custom_thumbnail_retained_sink_is_off_by_default) {
    TempDir temp("sink_off");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey key{asset::make_asset_id("sink-off-key"), asset::hash128("sink-off"), 11};

    CHECK(!cache.has_retained_undo());
    CHECK(cache.retained_undo_entries() == 0);
    CHECK(cache.caller_undo_entries() == 0);

    UndoStack undo;
    const ThumbnailImage image = solid_image(2, 2, 1, 2, 3, 255);
    REQUIRE(cache.set_custom_thumbnail(key, image, undo, "Set") == CustomThumbnailResult::Ok);
 // v1 default: the caller's stack is the single destination.
    CHECK(undo.undo_size() == 1);
    CHECK(cache.caller_undo_entries() == 1);
    CHECK(cache.retained_undo_entries() == 0);

 // capture and clear both route through the same seam.
    REQUIRE(cache.clear_custom_thumbnail(key, undo, "Clear") == CustomThumbnailResult::Ok);
    CHECK(undo.undo_size() == 2);
    CHECK(cache.caller_undo_entries() == 2);

 // An out-of-order release is refused and the redirection never engages.
    UndoStack other;
    CHECK(!cache.detach_retained_undo(other));
    CHECK(!cache.has_retained_undo());
}

TEST_CASE(editor_custom_thumbnail_retained_sink_survives_an_isolated_caller_stack) {
    TempDir temp("sink_isolation");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey key{asset::make_asset_id("sink-iso"), asset::hash128("sink-iso"), 12};

    UndoStack retained;
    REQUIRE(cache.attach_retained_undo(retained));
    CHECK(cache.has_retained_undo());

 // The caller's stack is isolated: its buffer is discarded on release.
    UndoStack caller;
    ScopedUndoIsolation isolation(caller);
    const ThumbnailImage first = solid_image(2, 2, 4, 5, 6, 255);
    REQUIRE(cache.set_custom_thumbnail(key, first, caller, "Set") == CustomThumbnailResult::Ok);

 // The entry is NOT in the isolated caller's buffer.
    CHECK(caller.undo_size() == 0);
    CHECK(isolation.private_stack().undo_size() == 0);
 // It is in the retained sink, so an undo can restore what the cache holds.
    CHECK(retained.undo_size() == 1);
    CHECK(cache.retained_undo_entries() == 1);
    CHECK(cache.caller_undo_entries() == 0);

    isolation.release();
    REQUIRE(retained.undo_size() == 1);
    REQUIRE(retained.undo());
    CHECK(retained.undo_size() == 0);
 // Undoing the only entry leaves no custom record at all.
    ThumbnailImage cleared;
    CHECK(cache.read_custom_thumbnail(key, cleared) == CustomThumbnailResult::Missing);

    REQUIRE(cache.detach_retained_undo(retained));
    CHECK(!cache.has_retained_undo());
    CHECK(cache.caller_undo_entries() == 0);
    CHECK(cache.retained_undo_entries() == 1);
}

TEST_CASE(editor_custom_thumbnail_retained_sink_restores_through_undo_and_redo) {
    TempDir temp("sink_chain");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey key{asset::make_asset_id("sink-chain"), asset::hash128("sink-chain"), 13};

    UndoStack retained;
    REQUIRE(cache.attach_retained_undo(retained));
    UndoStack caller;

    const ThumbnailImage a = solid_image(2, 2, 10, 20, 30, 255);
    const ThumbnailImage b = solid_image(2, 2, 40, 50, 60, 255);
    REQUIRE(cache.set_custom_thumbnail(key, a, caller, "Set A") == CustomThumbnailResult::Ok);
    REQUIRE(cache.set_custom_thumbnail(key, b, caller, "Set B") == CustomThumbnailResult::Ok);
    CHECK(retained.undo_size() == 2);
    CHECK(caller.undo_size() == 0);

    REQUIRE(retained.undo()); // restores A
    ThumbnailImage read;
    REQUIRE(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == a.rgba);
    REQUIRE(retained.redo()); // re-applies B
    REQUIRE(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == b.rgba);
    REQUIRE(cache.detach_retained_undo(retained));
}

TEST_CASE(editor_custom_thumbnail_retained_sink_refuses_nesting_and_wrong_release) {
    TempDir temp("sink_nest");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey key{asset::make_asset_id("sink-nest"), asset::hash128("sink-nest"), 14};

    UndoStack first;
    UndoStack second;
    REQUIRE(cache.attach_retained_undo(first));
 // A second attach is refused: nesting would silently re-point and an
 // out-of-order release would restore the wrong stack.
    CHECK(!cache.attach_retained_undo(second));
    CHECK(cache.has_retained_undo());

    REQUIRE(cache.detach_retained_undo(second) == false);
    REQUIRE(cache.detach_retained_undo(first));
    CHECK(!cache.has_retained_undo());

    UndoStack caller;
    const ThumbnailImage image = solid_image(2, 2, 7, 7, 7, 255);
    REQUIRE(cache.set_custom_thumbnail(key, image, caller, "Set") == CustomThumbnailResult::Ok);
 // Back on the v1 destination.
    CHECK(caller.undo_size() == 1);
    CHECK(cache.caller_undo_entries() == 1);
    CHECK(cache.retained_undo_entries() == 0);
}

TEST_CASE(editor_custom_thumbnail_retained_sink_accounts_for_every_entry) {
    TempDir temp("sink_accounting");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey a_key{asset::make_asset_id("sink-a"), asset::hash128("sink-a"), 21};
    const ThumbnailKey b_key{asset::make_asset_id("sink-b"), asset::hash128("sink-b"), 22};

    UndoStack retained;
    UndoStack caller;
    const ThumbnailImage first = solid_image(2, 2, 9, 9, 9, 255);
    const ThumbnailImage second = solid_image(2, 2, 8, 8, 8, 255);

 // Phase 1: no sink -> the caller's stack.
    REQUIRE(cache.set_custom_thumbnail(a_key, first, caller, "A1") == CustomThumbnailResult::Ok);
    CHECK(cache.caller_undo_entries() == 1);
    CHECK(cache.retained_undo_entries() == 0);
    CHECK(caller.undo_size() == 1);

 // Phase 2: sink attached -> every later entry, on every key.
    REQUIRE(cache.attach_retained_undo(retained));
    REQUIRE(cache.set_custom_thumbnail(a_key, second, caller, "A2") == CustomThumbnailResult::Ok);
    REQUIRE(cache.clear_custom_thumbnail(a_key, caller, "A3") == CustomThumbnailResult::Ok);
    REQUIRE(cache.set_custom_thumbnail(b_key, first, caller, "B1") == CustomThumbnailResult::Ok);
    CHECK(cache.retained_undo_entries() == 3);
    CHECK(cache.caller_undo_entries() == 1);
    CHECK(retained.undo_size() == 3);
    CHECK(caller.undo_size() == 1);

 // Phase 3: detached -> back to the caller's stack, accounting is cumulative.
    REQUIRE(cache.detach_retained_undo(retained));
    REQUIRE(cache.set_custom_thumbnail(b_key, second, caller, "B2") == CustomThumbnailResult::Ok);
    CHECK(cache.caller_undo_entries() == 2);
    CHECK(cache.retained_undo_entries() == 3);
    CHECK(caller.undo_size() == 2);
}
// ("[AIAssistant] Let go of a tool call's agent


// releases what it had captured; Whale's outer scope is the UndoStack a
// ThumbnailCache retained sink records into, so the analogue fires the stack's
// reset observer and the cache releases its entries.

TEST_CASE(editor_undo_reset_observer_is_off_by_default) {
 // An idle clear must not fire anything, and a clear that drops entries must
 // not fire either while no observer is installed (v1 behavior).
    UndoStack undo;
    CHECK(!undo.has_reset_observer());
    int calls = 0;
    undo.set_reset_observer([&calls](usize) { ++calls; });
    CHECK(undo.has_reset_observer());
    undo.clear(); // nothing dropped: silent
    CHECK(calls == 0);
    undo.record("a", []() {}, []() {});
    CHECK(undo.undo_size() == 1);
    undo.clear();
    CHECK(calls == 1); // the reset that dropped the entry is observable
    undo.set_reset_observer({});
    CHECK(!undo.has_reset_observer());
    undo.record("b", []() {}, []() {});
    undo.clear();
    CHECK(calls == 1); // detached again: v1 behavior
}

TEST_CASE(editor_undo_reset_observer_reports_the_dropped_count) {
    UndoStack undo;
    usize last = 0;
    int calls = 0;
    undo.set_reset_observer([&](usize dropped) {
        ++calls;
        last = dropped;
    });
    for (int index = 0; index < 3; ++index) {
        undo.record("entry", []() {}, []() {});
    }
    CHECK(undo.undo_size() == 3);
 // Redo entries count too: undo parks one entry, so the reset drops both
 // the remaining undo entries and the parked redo entry (2 + 1 = 3).
    REQUIRE(undo.undo());
    CHECK(undo.redo_size() == 1);
    CHECK(undo.undo_size() == 2);
    undo.clear();
    CHECK(calls == 1);
    CHECK(last == 3u);
}

TEST_CASE(editor_custom_thumbnail_retained_sink_reacts_to_a_stack_reset) {
    TempDir temp("sink_reset");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey key{asset::make_asset_id("sink-reset"), asset::hash128("sink-reset"), 31};

    UndoStack retained;
    REQUIRE(cache.attach_retained_undo(retained));
    UndoStack caller;
    const ThumbnailImage image = solid_image(2, 2, 5, 6, 7, 255);
    REQUIRE(cache.set_custom_thumbnail(key, image, caller, "Set") == CustomThumbnailResult::Ok);
    CHECK(retained.undo_size() == 1);
    CHECK(cache.retained_reset_releases() == 0);

 // The stack resets under the cache (document close / session reset).
    retained.clear();
    CHECK(cache.retained_reset_releases() == 1);
    CHECK(cache.retained_reset_dropped_entries() == 1u);
    CHECK(retained.undo_size() == 0);
 // Release, not deletion: the sidecar survives and no restore path is claimed.
    ThumbnailImage read;
    REQUIRE(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == image.rgba);

 // The now-empty retained stack keeps taking new entries.
    const ThumbnailImage next = solid_image(2, 2, 8, 9, 10, 255);
    REQUIRE(cache.set_custom_thumbnail(key, next, caller, "Set 2") == CustomThumbnailResult::Ok);
    CHECK(retained.undo_size() == 1);
    CHECK(cache.retained_undo_entries() == 2u);
    REQUIRE(cache.detach_retained_undo(retained));
    CHECK(cache.retained_reset_releases() == 1); // cumulative
}

TEST_CASE(editor_custom_thumbnail_retained_sink_reacts_to_an_isolated_buffer_release) {
    TempDir temp("sink_iso_reset");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey key{asset::make_asset_id("sink-iso-reset"), asset::hash128("sink-iso"), 32};

    UndoStack retained;
    REQUIRE(cache.attach_retained_undo(retained));
    UndoStack caller;
    ScopedUndoIsolation isolation(caller);
    const ThumbnailImage image = solid_image(2, 2, 11, 12, 13, 255);
    REQUIRE(cache.set_custom_thumbnail(key, image, caller, "Set") == CustomThumbnailResult::Ok);
 // The sink holds the entry, so the isolated buffer has nothing to discard.
    CHECK(cache.retained_undo_entries() == 1);
    CHECK(cache.retained_reset_releases() == 0);
    isolation.release();
    CHECK(cache.retained_reset_releases() == 0);

 // Now put the entry inside the isolation instead, with the sink detached:
 // the discarded buffer reaches the same owner reaction.
    REQUIRE(cache.detach_retained_undo(retained));
    UndoStack sink2;
    REQUIRE(cache.attach_retained_undo(sink2));
    ScopedUndoIsolation second(caller);
    const ThumbnailImage replaced = solid_image(2, 2, 21, 22, 23, 255);
    REQUIRE(cache.set_custom_thumbnail(key, replaced, caller, "Set B") == CustomThumbnailResult::Ok);
    CHECK(sink2.undo_size() == 1);
    second.release();
    CHECK(cache.retained_reset_releases() == 0);
    CHECK(sink2.undo_size() == 1);
    REQUIRE(cache.detach_retained_undo(sink2));
}

TEST_CASE(editor_custom_thumbnail_detached_cache_does_not_react_to_a_reset) {
    TempDir temp("sink_detached_reset");
    ThumbnailCache cache(temp.path / "thumbs");
    cache.set_custom_thumbnails_enabled(true);
    const ThumbnailKey key{asset::make_asset_id("sink-dt"), asset::hash128("sink-dt"), 33};

    UndoStack caller;
    const ThumbnailImage image = solid_image(2, 2, 14, 15, 16, 255);
    REQUIRE(cache.set_custom_thumbnail(key, image, caller, "Set") == CustomThumbnailResult::Ok);
    REQUIRE(caller.undo_size() == 1);
 // The default path never installs a reaction, so a caller-side reset is
 // silent and the v1 behavior is preserved exactly.
    caller.clear();
    CHECK(cache.retained_reset_releases() == 0);
    CHECK(cache.retained_reset_dropped_entries() == 0);
    ThumbnailImage read;
    REQUIRE(cache.read_custom_thumbnail(key, read) == CustomThumbnailResult::Ok);
    CHECK(read.rgba == image.rgba);
}