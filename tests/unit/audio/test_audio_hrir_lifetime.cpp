// Production-caller coverage for the opt-in audio buffer-lifetime poison guard

//
// MEASURED HRIR coefficients remain UNCLOSABLE - there is no local
// licensed measured dataset, the shipped asset is modeled, and the manifest

// buffer-lifetime mechanics are ported here; no acoustic/measurement data is
// implied. With the flag off this file's convolver path is byte-for-byte the
// original one (test 6), so existing PCM/HRTF-lite tests are unaffected.
//
// Local copies of the fixtures from test_audio_hrir_dataset_manifest.cpp and
// test_audio_buffer_lifetime.cpp keep this translation unit self-contained.

#include "test_framework.h"
#include "test_paths.h"
#include "whale/audio/AudioBufferLifetime.h"
#include "whale/audio/AudioConvolutionStereo.h"
#include "whale/audio/AudioHrirDataset.h"
#include "whale/audio/AudioHrirManifest.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::audio;

namespace {

#ifdef WHALE_TEST_HRIR_ASSET_DIR
const char* kHrirAssetDir = WHALE_TEST_HRIR_ASSET_DIR;
#else
const char* kHrirAssetDir = nullptr;
#endif

constexpr f32 kPi = 3.14159265358979323846f;
constexpr u32 kFrames = 256u;
constexpr u32 kPoisonBits = 0x7FC0DEADu;

std::filesystem::path shipped_asset_dir() {
    if (kHrirAssetDir == nullptr) {
        return {};
    }
    return test::absolute_path(kHrirAssetDir);
}

bool shipped_available() {
    const std::filesystem::path dir = shipped_asset_dir();
    return !dir.empty() && std::filesystem::is_regular_file(dir / "manifest.json");
}

// Local fixture: manifest + dataset from the shipped modeled asset.
bool load_shipped(AudioHrirDataset& dataset, HrirManifest& manifest) {
    if (!shipped_available()) {
        return false;
    }
    std::string error;
    const auto loaded = load_hrir_manifest(shipped_asset_dir() / "manifest.json", &error);
    if (!loaded.has_value() || loaded->provenance != "modeled") {
        return false;
    }
    manifest = *loaded;
    return dataset.load(manifest.directions);
}

// One stereo block with a unit impulse on both channels. Returns false if any
// output sample is non-finite.
bool render_block(AudioConvolutionStereo& convolver, std::vector<f32>& out) {
    std::vector<f32> in(kFrames * 2u, 0.0f);
    in[0] = 1.0f;
    in[1] = 1.0f;
    out.assign(kFrames * 2u, 0.0f);
    convolver.process(in.data(), out.data(), kFrames);
    for (f32 sample : out) {
        if (!std::isfinite(sample)) {
            return false;
        }
    }
    return true;
}

bool live_rows_finite(const AudioConvolutionStereo& convolver) {
    const std::array<AudioConvolutionStereo::Slot, 4u> slots = {
        AudioConvolutionStereo::Slot::LL, AudioConvolutionStereo::Slot::LR,
        AudioConvolutionStereo::Slot::RL, AudioConvolutionStereo::Slot::RR};
    for (AudioConvolutionStereo::Slot slot : slots) {
        u32 frames = 0u;
        const f32* row = convolver.response_row(slot, frames);
        if (row == nullptr || frames == 0u) {
            return false;
        }
        for (u32 frame = 0; frame < frames; ++frame) {
            if (!std::isfinite(row[frame])) {
                return false;
            }
        }
    }
    return true;
}

u32 float_bits(f32 value) noexcept {
    u32 bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

void require_shipped_or_skip(const char* name, AudioHrirDataset& dataset, HrirManifest& manifest,
                             bool& ready) {
    ready = load_shipped(dataset, manifest);
    if (!ready) {
        test::report_skip(name, "WHALE_TEST_HRIR_ASSET_DIR is unset or the modeled dataset is missing");
    }
}

} // namespace

TEST_CASE(audio_hrir_lifetime_live_rows_stay_finite_across_direction_switch) {
    AudioHrirDataset dataset;
    HrirManifest manifest;
    bool ready = false;
    require_shipped_or_skip("audio_hrir_lifetime_live_rows_stay_finite_across_direction_switch",
                            dataset, manifest, ready);
    if (!ready) {
        return;
    }

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(manifest.sample_rate, kFrames));
    dataset.set_poison_recycled_rows(true);
    CHECK(dataset.poison_recycled_rows());

    REQUIRE(dataset.set_nearest(convolver, 0.0f, 0.0f));
    std::vector<f32> out;
    REQUIRE(render_block(convolver, out));
    CHECK(live_rows_finite(convolver));

 // +30 degrees swaps all four rows. The live rows must be fresh IR data,
 // never the poisoned replacements, and the render must stay finite.
    REQUIRE(dataset.set_nearest(convolver, 0.0f, 30.0f * kPi / 180.0f));
    CHECK(live_rows_finite(convolver));
    REQUIRE(render_block(convolver, out));
    CHECK(live_rows_finite(convolver));
    CHECK(convolver.poisoned_row_count() >= 4u);
}

TEST_CASE(audio_hrir_lifetime_stale_pointer_reads_nan_only_when_enabled) {
 // Guard OFF control (fixture from test_audio_buffer_lifetime.cpp): a recycled
 // row goes on the plain free list with no NaN fill and stays finite.
    {
        AudioBufferLifetimeGuard off(false);
        auto row = off.acquire(8u);
        row[0] = 0.25f;
        const f32* stale = row.data();
        off.recycle(std::move(row));
        CHECK(off.free_count() == 1u);
        CHECK(off.poisoned_count() == 0u);
        CHECK(std::isfinite(*stale));
        CHECK_NEAR(*stale, 0.25, 1.0e-9);
    }

    AudioHrirDataset dataset;
    HrirManifest manifest;
    bool ready = false;
    require_shipped_or_skip("audio_hrir_lifetime_stale_pointer_reads_nan_only_when_enabled", dataset,
                            manifest, ready);
    if (!ready) {
        return;
    }

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(manifest.sample_rate, kFrames));
    dataset.set_poison_recycled_rows(true);
    REQUIRE(dataset.set_nearest(convolver, 0.0f, 0.0f));

    const std::array<AudioConvolutionStereo::Slot, 4u> slots = {
        AudioConvolutionStereo::Slot::LL, AudioConvolutionStereo::Slot::LR,
        AudioConvolutionStereo::Slot::RL, AudioConvolutionStereo::Slot::RR};
    std::array<const f32*, 4u> cached{};
    for (usize i = 0; i < cached.size(); ++i) {
        u32 frames = 0u;
        cached[i] = convolver.response_row(slots[i], frames);
        REQUIRE(cached[i] != nullptr);
        REQUIRE(frames > 0u);
        CHECK(std::isfinite(cached[i][0]));
    }

 // Swapping direction recycles all four rows. The cached pointers keep their
 // original buffer addresses (vector move) and now read the quiet NaN.
    REQUIRE(dataset.set_nearest(convolver, 0.5f * kPi, 0.0f));
    for (const f32* stale : cached) {
        CHECK(float_bits(*stale) == kPoisonBits);
        CHECK(std::isnan(*stale));
    }
    CHECK(live_rows_finite(convolver));
}

TEST_CASE(audio_hrir_lifetime_poison_survives_one_sweep_then_releases) {
 // Exact one-row semantics from test_audio_buffer_lifetime.cpp.
    {
        AudioBufferLifetimeGuard guard(true);
        {
            auto row = guard.acquire(8u);
            row[0] = 0.5f;
            guard.recycle(std::move(row));
        }
        CHECK(guard.poisoned_count() == 1u);
        CHECK(guard.free_count() == 0u);
        guard.sweep();
        CHECK(guard.poisoned_count() == 1u);
        guard.sweep();
        CHECK(guard.poisoned_count() == 0u);
        CHECK(guard.free_count() == 0u);
    }

 // Same contract at the real four-row swap: N rows after recycle, still N
 // after one boundary, 0 after two, and never returned to a free list.
    AudioHrirDataset dataset;
    HrirManifest manifest;
    bool ready = false;
    require_shipped_or_skip("audio_hrir_lifetime_poison_survives_one_sweep_then_releases", dataset,
                            manifest, ready);
    if (!ready) {
        return;
    }

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(manifest.sample_rate, kFrames));
    dataset.set_poison_recycled_rows(true);
    REQUIRE(dataset.set_nearest(convolver, 0.0f, 0.0f));
    std::vector<f32> out;
    REQUIRE(render_block(convolver, out));

    REQUIRE(dataset.set_nearest(convolver, 0.5f * kPi, 0.0f));
    const usize recycled = convolver.poisoned_row_count();
    CHECK(recycled == 4u);
    CHECK(convolver.held_row_bytes() > 0u);

    REQUIRE(render_block(convolver, out)); // boundary 1
    CHECK(convolver.poisoned_row_count() == recycled);
    CHECK(convolver.held_row_bytes() > 0u);

    REQUIRE(render_block(convolver, out)); // boundary 2
    CHECK(convolver.poisoned_row_count() == 0u);
    CHECK(convolver.held_row_bytes() == 0u);
}

TEST_CASE(audio_hrir_lifetime_multi_switch_across_blocks_stays_finite) {
    AudioHrirDataset dataset;
    HrirManifest manifest;
    bool ready = false;
    require_shipped_or_skip("audio_hrir_lifetime_multi_switch_across_blocks_stays_finite", dataset,
                            manifest, ready);
    if (!ready) {
        return;
    }

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(manifest.sample_rate, kFrames));
    dataset.set_poison_recycled_rows(true);
    std::vector<f32> out;

    REQUIRE(dataset.set_nearest(convolver, 0.0f, 0.0f));
    u32 frames = 0u;
    const f32* first = convolver.response_row(AudioConvolutionStereo::Slot::LL, frames);
    REQUIRE(first != nullptr);
    REQUIRE(render_block(convolver, out));

    REQUIRE(dataset.set_nearest(convolver, 0.5f * kPi, 0.0f));
    CHECK(float_bits(*first) == kPoisonBits);
    CHECK(live_rows_finite(convolver));
    REQUIRE(render_block(convolver, out));

    const f32* second = convolver.response_row(AudioConvolutionStereo::Slot::LL, frames);
    REQUIRE(second != nullptr);
    REQUIRE(dataset.set_nearest(convolver, -0.5f * kPi, 0.0f));
    CHECK(float_bits(*second) == kPoisonBits);
    CHECK(live_rows_finite(convolver));
    REQUIRE(render_block(convolver, out));
    CHECK(convolver.poisoned_row_count() <= 8u);
}

TEST_CASE(audio_hrir_lifetime_all_directions_bounded_and_finite) {
    AudioHrirDataset dataset;
    HrirManifest manifest;
    bool ready = false;
    require_shipped_or_skip("audio_hrir_lifetime_all_directions_bounded_and_finite", dataset,
                            manifest, ready);
    if (!ready) {
        return;
    }
    CHECK(manifest.directions.size() == 72u);
    REQUIRE(!manifest.directions.empty());

 // Two held generations of four rows each is the whole pool (the reference rule).
    const usize kMaxHeldBytes = 8u * static_cast<usize>(manifest.ir_frames) * sizeof(f32);

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(manifest.sample_rate, kFrames));
    dataset.set_poison_recycled_rows(true);
    std::vector<f32> out;
    usize rendered = 0u;
    for (const HrirDirection& direction : manifest.directions) {
        REQUIRE(dataset.set_nearest(convolver, direction.azimuth_rad, direction.elevation_rad));
        CHECK(live_rows_finite(convolver));
        REQUIRE(render_block(convolver, out));
        CHECK(convolver.poisoned_row_count() <= 8u);
        CHECK(convolver.held_row_bytes() <= kMaxHeldBytes);
        ++rendered;
    }
    CHECK(rendered == manifest.directions.size());
}

TEST_CASE(audio_hrir_lifetime_disabled_is_byte_identical_and_releases_on_teardown) {
    AudioHrirDataset dataset;
    HrirManifest manifest;
    bool ready = false;
    require_shipped_or_skip("audio_hrir_lifetime_disabled_is_byte_identical_and_releases_on_teardown",
                            dataset, manifest, ready);
    if (!ready) {
        return;
    }
    REQUIRE(manifest.directions.size() >= 2u);

 // Guard OFF: set_nearest must be exactly the four original
 // set_response_file() calls, same samples and same PCM bytes.
    AudioConvolutionStereo via_dataset;
    AudioConvolutionStereo direct;
    REQUIRE(via_dataset.prepare(manifest.sample_rate, kFrames));
    REQUIRE(direct.prepare(manifest.sample_rate, kFrames));
    CHECK(!via_dataset.poison_recycled_rows());
    CHECK(!direct.poison_recycled_rows());

    const std::array<const HrirDirection*, 2u> picks = {&manifest.directions.front(),
                                                        &manifest.directions.back()};
    for (const HrirDirection* pick : picks) {
        std::vector<HrirDirection> single{*pick};
        AudioHrirDataset one;
        REQUIRE(one.load(single));
        REQUIRE(one.set_nearest(via_dataset, pick->azimuth_rad, pick->elevation_rad));
        REQUIRE(direct.set_response_file(AudioConvolutionStereo::Slot::LL, pick->ll));
        REQUIRE(direct.set_response_file(AudioConvolutionStereo::Slot::LR, pick->lr));
        REQUIRE(direct.set_response_file(AudioConvolutionStereo::Slot::RL, pick->rl));
        REQUIRE(direct.set_response_file(AudioConvolutionStereo::Slot::RR, pick->rr));

        std::vector<f32> out_dataset;
        std::vector<f32> out_direct;
        REQUIRE(render_block(via_dataset, out_dataset));
        REQUIRE(render_block(direct, out_direct));
        REQUIRE(out_dataset.size() == out_direct.size());
        CHECK(std::memcmp(out_dataset.data(), out_direct.data(), out_dataset.size() * sizeof(f32)) == 0);
    }

 // Guard ON produces the same PCM for the same direction (the shadow row is
 // a faithful copy of the authored IR, not different audio).
    {
        AudioConvolutionStereo guarded;
        AudioConvolutionStereo plain;
        REQUIRE(guarded.prepare(manifest.sample_rate, kFrames));
        REQUIRE(plain.prepare(manifest.sample_rate, kFrames));
        AudioHrirDataset on;
        AudioHrirDataset off;
        REQUIRE(on.load(std::span<const HrirDirection>(manifest.directions.data(), 1u)));
        REQUIRE(off.load(std::span<const HrirDirection>(manifest.directions.data(), 1u)));
        on.set_poison_recycled_rows(true);
        REQUIRE(on.set_nearest(guarded, manifest.directions[0].azimuth_rad,
                               manifest.directions[0].elevation_rad));
        REQUIRE(off.set_nearest(plain, manifest.directions[0].azimuth_rad,
                                manifest.directions[0].elevation_rad));
        std::vector<f32> out_guarded;
        std::vector<f32> out_plain;
        REQUIRE(render_block(guarded, out_guarded));
        REQUIRE(render_block(plain, out_plain));
        CHECK(std::memcmp(out_guarded.data(), out_plain.data(),
                          out_guarded.size() * sizeof(f32)) == 0);
    }

 // Explicit release and opt-out both drop held storage (no pinned memory).
    AudioConvolutionStereo owned;
    REQUIRE(owned.prepare(manifest.sample_rate, kFrames));
    dataset.set_poison_recycled_rows(true);
    REQUIRE(dataset.set_nearest(owned, 0.0f, 0.0f));
    REQUIRE(dataset.set_nearest(owned, 0.5f * kPi, 0.0f));
    CHECK(owned.poisoned_row_count() > 0u);
    CHECK(owned.held_row_bytes() > 0u);
    owned.release_lifetime_rows();
    CHECK(owned.poisoned_row_count() == 0u);
    CHECK(owned.held_row_bytes() == 0u);
    u32 frames = 0u;
    CHECK(owned.response_row(AudioConvolutionStereo::Slot::LL, frames) == nullptr);
    CHECK(frames == 0u);

 // After an explicit release there is no live row to retire, so repopulate
 // first; the following switch is what actually poisons the replaced rows.
    REQUIRE(dataset.set_nearest(owned, -0.5f * kPi, 0.0f));
    CHECK(owned.poisoned_row_count() == 0u);
    REQUIRE(dataset.set_nearest(owned, 0.25f * kPi, 0.0f));
    CHECK(owned.poisoned_row_count() > 0u);
    dataset.set_poison_recycled_rows(false);
    REQUIRE(dataset.set_nearest(owned, 0.0f, 0.0f)); // forwards the opt-out
    CHECK(!owned.poison_recycled_rows());
    CHECK(owned.poisoned_row_count() == 0u);
    CHECK(owned.held_row_bytes() == 0u);
    std::vector<f32> after_opt_out;
    REQUIRE(render_block(owned, after_opt_out));
}
