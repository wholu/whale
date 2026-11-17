// v3 opt-in: a table-backed audio buffer holds no samples until written; reads
// of an unwritten row route to ONE bounded shared-silence block.
//

// Whale has no Metasound table
// allocator, so the guard's pool row + shared silence block is the analogue.
// Companion the reference rules (Abs/Crossfade/Band Splitter, polyphony) have no exact
// Whale nodes and are NOT faked; the consumer-side analogue is that a slot with
// no live row renders silence without NaN leakage. The HRIR chain's live callers
// are the audio test suite / manifest fixtures - the shipped mixer uses
// AudioHrtfLite - so the switch is an API, not a production cvar. MEASURED HRIR
// coefficients remain out of scope. Every case restores the process-wide gate,
// stats and the test-only fault-injection seam via RAII.

#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"
#include "whale/audio/AudioBufferLifetime.h"
#include "whale/audio/AudioConvolution.h"
#include "whale/audio/AudioConvolutionStereo.h"
#include "whale/audio/AudioHrirDataset.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::audio;

namespace {

constexpr u32 kRate = 48000u;
constexpr u32 kFrames = 256u;
constexpr u32 kIrFrames = 16u;
using Slot = AudioConvolutionStereo::Slot;

// Restores all process-wide state touched by these cases, even on REQUIRE's
// early return. Also zeroes the resettable counters at case entry so each case
// owns its counts.
struct AbsenceScope {
    explicit AbsenceScope(bool absence) {
        previous_ = audio_buffer_absence_guard_enabled();
        set_audio_buffer_absence_guard(absence);
        reset_audio_absence_stats();
        set_audio_convolution_stereo_test_reject_next_install(false);
    }
    ~AbsenceScope() {
        set_audio_convolution_stereo_test_reject_next_install(false);
        set_audio_buffer_absence_guard(previous_);
        reset_audio_absence_stats();
    }
    AbsenceScope(const AbsenceScope&) = delete;
    AbsenceScope& operator=(const AbsenceScope&) = delete;

private:
    bool previous_ = false;
};

std::string valid_wav(const std::string& name) {
    return audio_test::write_wav(name, 1u, kRate, kIrFrames,
                                 [](u32, u32) -> f32 { return 0.25f; });
}

bool all_zero_and_finite(const f32* data, usize count) noexcept {
    for (usize index = 0u; index < count; ++index) {
        if (!std::isfinite(data[index]) || data[index] != 0.0f) {
            return false;
        }
    }
    return true;
}

} // namespace

// (1) Gate OFF parity: v1 acquire zero-fills, the v1 rejected-install path
// still publishes a row, and all four new counters stay at zero.
TEST_CASE(audio_buffer_absence_gate_off_parity_v1_oracle) {
    AbsenceScope scope(false);

    AudioBufferLifetimeGuard guard(false);
    auto row = guard.acquire(8u);
    CHECK(row.size() == 8u);
    CHECK(all_zero_and_finite(row.data(), row.size()));

    bool unwritten = true;
    auto same = guard.acquire(8u, unwritten);
    CHECK(!unwritten);
    CHECK(same.size() == 8u);
    CHECK(all_zero_and_finite(same.data(), same.size()));
    CHECK(guard.live_samples(same, unwritten) == same.data());
    CHECK(audio_absence_stats().unwritten_acquisitions == 0u);
    CHECK(audio_absence_stats().silence_reads == 0u);

 // v1 oracle for load_response_row(): poison gate ON (so the guarded loader
 // runs) but absence gate OFF. A rejected install still publishes the row.
    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
    host.set_poison_recycled_rows(true);
    const std::string wav = valid_wav("absence_v1_oracle.wav");
    set_audio_convolution_stereo_test_reject_next_install(true);
    CHECK(!host.set_response_file(Slot::LL, wav));
    u32 frames = 0u;
    const f32* published = host.response_row(Slot::LL, frames);
    REQUIRE(published != nullptr);
    CHECK(frames == kIrFrames);
    CHECK(audio_absence_stats().rejected_installs == 0u);
    CHECK(audio_absence_stats().retired_rows == 0u);
}

// (2) Unwritten state: a gated fresh acquire owns zero samples and has no live
// pointer; the view read yields the one bounded shared-silence block.
TEST_CASE(audio_buffer_absence_unwritten_row_routes_to_shared_silence) {
    AbsenceScope scope(true);

    AudioBufferLifetimeGuard guard(true);
    bool unwritten = false;
    auto row = guard.acquire(kRate, unwritten);
    CHECK(unwritten);
    CHECK(row.empty()); // holds no samples until written
    CHECK(guard.live_samples(row, unwritten) == nullptr);
    CHECK(guard.held_bytes() == 0u);

    usize frames = 0u;
    const f32* view = guard.view_samples(row, unwritten, static_cast<usize>(kRate), frames);
    REQUIRE(view != nullptr);
    CHECK(view == audio_shared_silence().data());
    CHECK(frames == static_cast<usize>(kAudioSharedSilenceFrames));
    CHECK(all_zero_and_finite(view, frames));
    CHECK(audio_absence_stats().unwritten_acquisitions == 1u);
    CHECK(audio_absence_stats().silence_reads == 1u);

 // Writing materializes the row; the live pointer becomes available.
    row.assign(8u, 0.5f);
    unwritten = false;
    CHECK(guard.live_samples(row, unwritten) == row.data());
    CHECK(guard.view_samples(row, unwritten, 8u, frames) == row.data());
    CHECK(frames == 8u);
}

// (3) Failed install through the real host chain: set_nearest reports false,
// the rejected slot is absent and the other three slots are untouched.
TEST_CASE(audio_buffer_absence_rejected_install_leaves_slot_absent) {
    AbsenceScope scope(true);

    const std::string wav = valid_wav("absence_rejected_install.wav");
    HrirDirection direction;
    direction.azimuth_rad = 0.0f;
    direction.elevation_rad = 0.0f;
    direction.ll = wav;
    direction.lr = wav;
    direction.rl = wav;
    direction.rr = wav;
    AudioHrirDataset dataset;
    REQUIRE(dataset.load(std::span<const HrirDirection>(&direction, 1u)));
    dataset.set_poison_recycled_rows(true);

    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
 // LL is the first of the four set_response_file() calls in set_nearest().
    set_audio_convolution_stereo_test_reject_next_install(true);
    CHECK(!dataset.set_nearest(host, 0.0f, 0.0f));

    u32 frames = 0u;
    CHECK(host.response_row(Slot::LL, frames) == nullptr);
    CHECK(frames == 0u);
    for (const Slot slot : {Slot::LR, Slot::RL, Slot::RR}) {
        const f32* live = host.response_row(slot, frames);
        REQUIRE(live != nullptr);
        CHECK(frames == kIrFrames);
        CHECK(std::isfinite(live[0]));
    }
    CHECK(audio_absence_stats().rejected_installs == 1u);
    CHECK(audio_absence_stats().unwritten_acquisitions >= 1u);
}

// (4) Explicit legacy materialization returns bounded zeros WITHOUT converting
// the unwritten state used by view reads.
TEST_CASE(audio_buffer_absence_legacy_materialization_keeps_unwritten) {
    AbsenceScope scope(true);

    AudioBufferLifetimeGuard guard(true);
    bool unwritten = false;
    auto row = guard.acquire(64u, unwritten);
    REQUIRE(unwritten);

    std::vector<f32> zeros = guard.materialize_silence(64u);
    CHECK(zeros.size() == 64u);
    CHECK(all_zero_and_finite(zeros.data(), zeros.size()));
    CHECK(zeros.data() != audio_shared_silence().data()); // separate caller-owned copy

 // Still unwritten: no live pointer, view still routes to shared silence,
 // and the materialization did not consume a silence-read count.
    CHECK(unwritten);
    CHECK(guard.live_samples(row, unwritten) == nullptr);
    usize frames = 0u;
    CHECK(guard.view_samples(row, unwritten, 64u, frames) == audio_shared_silence().data());
    CHECK(frames == 64u);
    CHECK(audio_absence_stats().silence_reads == 1u);
    CHECK(audio_absence_stats().unwritten_acquisitions == 1u);
}

// (5) Clear/retire: set_response(nullptr, 0) retires the live row under the
// gate even with poison off is covered here with poison on, so the two-sweep
// release of held bytes is observable.
TEST_CASE(audio_buffer_absence_clear_retires_and_releases_after_two_sweeps) {
    AbsenceScope scope(true);

    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
    host.set_poison_recycled_rows(true);
    REQUIRE(host.set_response_file(Slot::LL, valid_wav("absence_clear.wav")));
    u32 frames = 0u;
    REQUIRE(host.response_row(Slot::LL, frames) != nullptr);
    CHECK(frames == kIrFrames);
 // held_row_bytes() counts guard-retained rows, not a live caller-owned row.
    CHECK(host.held_row_bytes() == 0u);

    CHECK(!host.set_response(Slot::LL, nullptr, 0u));
    CHECK(host.response_row(Slot::LL, frames) == nullptr);
    CHECK(frames == 0u);
    CHECK(audio_absence_stats().retired_rows == 1u);
    CHECK(host.held_row_bytes() > 0u); // retired row is now guard-retained

    std::vector<f32> in(kFrames * 2u, 0.0f);
    std::vector<f32> out(kFrames * 2u, 1.0f);
    host.process(in.data(), out.data(), kFrames); // boundary 1
    CHECK(host.held_row_bytes() > 0u);
    host.process(in.data(), out.data(), kFrames); // boundary 2
    CHECK(host.held_row_bytes() == 0u);
    CHECK(host.poisoned_row_count() == 0u);
}

// (6) Consumer side: a slot with no live row renders silence, and the poisoned
// bytes of its retired row never leak NaN into the mix. process_channels()
// stays allocation-free across many blocks.
TEST_CASE(audio_buffer_absence_absent_consumer_renders_silence_without_nan) {
    AbsenceScope scope(true);

    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
    host.set_poison_recycled_rows(true);
    const std::string wav = valid_wav("absence_consumer.wav");
    for (const Slot slot : {Slot::LL, Slot::LR, Slot::RL, Slot::RR}) {
        REQUIRE(host.set_response_file(slot, wav));
    }
 // Retire one cross-path; its old row is now quiet NaN in the held pool.
    host.set_response(Slot::LL, nullptr, 0u);
    u32 frames = 0u;
    CHECK(host.response_row(Slot::LL, frames) == nullptr);

    std::vector<f32> in(kFrames * 2u, 0.0f);
    in[0] = 1.0f;
    in[1] = 1.0f;
    std::vector<f32> out(kFrames * 2u, -1.0f);
    reset_audio_convolution_allocation_count();
    for (u32 pass = 0u; pass < 8u; ++pass) {
        host.process(in.data(), out.data(), kFrames);
        for (f32 sample : out) {
            CHECK(std::isfinite(sample));
        }
    }
    CHECK(audio_convolution_allocation_count() == 0u);
    CHECK(audio_absence_stats().retired_rows == 1u);
}

// (7) Bounded silence: requests at/above the block cap clamp; repeated view
// reads reuse the one static block with no allocation or held-byte growth;
// release_all() leaves zero held bytes.
TEST_CASE(audio_buffer_absence_bounded_silence_no_per_read_allocation) {
    AbsenceScope scope(true);

    AudioBufferLifetimeGuard guard(true);
    const usize requests[] = {static_cast<usize>(kAudioSharedSilenceFrames),
                              static_cast<usize>(kAudioSharedSilenceFrames) + 1u,
                              static_cast<usize>(100000u)};
    for (usize request : requests) {
        bool unwritten = false;
        auto row = guard.acquire(request, unwritten);
        REQUIRE(unwritten);
        usize frames = 0u;
        const f32* view = guard.view_samples(row, unwritten, request, frames);
        CHECK(view == audio_shared_silence().data());
        CHECK(frames == static_cast<usize>(kAudioSharedSilenceFrames));
        CHECK(all_zero_and_finite(view, frames));
        CHECK(guard.materialize_silence(request).size() ==
              static_cast<usize>(kAudioSharedSilenceFrames));
    }
    CHECK(audio_absence_stats().silence_reads == 3u);
    CHECK(audio_absence_stats().unwritten_acquisitions == 3u);
    CHECK(guard.held_bytes() == 0u);

    bool unwritten = false;
    auto row = guard.acquire(8u, unwritten);
    REQUIRE(unwritten);
    usize frames = 0u;
    const f32* first = guard.view_samples(row, unwritten, 8u, frames);
    const usize held = guard.held_bytes();
    for (u32 pass = 0u; pass < 64u; ++pass) {
        CHECK(guard.view_samples(row, unwritten, 8u, frames) == first);
    }
    CHECK(frames == 8u);
    CHECK(guard.held_bytes() == held);
    CHECK(guard.held_bytes() == 0u);

    guard.recycle(std::move(row)); // still empty: no samples were written
    guard.release_all();
    CHECK(guard.held_bytes() == 0u);
    CHECK(guard.free_count() == 0u);
    CHECK(guard.poisoned_count() == 0u);
}

// (8) Teardown/re-arm: interleaved unwritten/written guard rows release cleanly,
// and a convolver re-armed after release_lifetime_rows() has a fresh live row
// with no stale pointer and a new gated acquisition.
TEST_CASE(audio_buffer_absence_teardown_and_rearm) {
    AbsenceScope scope(true);

    AudioBufferLifetimeGuard guard(true);
    bool unwritten = false;
    auto written = guard.acquire(16u, unwritten);
    REQUIRE(unwritten);
    written.assign(16u, 0.25f);
    auto pending = guard.acquire(16u, unwritten);
    CHECK(unwritten); // a second fresh row is still absent
    CHECK(pending.empty());
    CHECK(written.size() == 16u);
    CHECK(written.size() * sizeof(f32) == 16u * sizeof(f32));
    CHECK(guard.held_bytes() == 0u); // caller-held rows are not guard-retained

    guard.recycle(std::move(written));
    guard.recycle(std::move(pending));
    guard.sweep();
    guard.sweep();
    CHECK(guard.poisoned_count() == 0u);
    guard.release_all();
    CHECK(guard.held_bytes() == 0u);

    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
    host.set_poison_recycled_rows(true);
    const std::string wav = valid_wav("absence_rearm.wav");
    REQUIRE(host.set_response_file(Slot::LL, wav));
    u32 frames = 0u;
    const f32* stale = host.response_row(Slot::LL, frames);
    REQUIRE(stale != nullptr);
    CHECK(frames == kIrFrames);
    const u64 before = audio_absence_stats().unwritten_acquisitions;

    host.release_lifetime_rows();
    CHECK(host.response_row(Slot::LL, frames) == nullptr);
    CHECK(frames == 0u);
    CHECK(host.held_row_bytes() == 0u);

    REQUIRE(host.set_response_file(Slot::LL, wav)); // re-arm a fresh row
    const f32* fresh = host.response_row(Slot::LL, frames);
    REQUIRE(fresh != nullptr);
    CHECK(frames == kIrFrames);
    CHECK(std::isfinite(fresh[0]));
    CHECK(audio_absence_stats().unwritten_acquisitions > before);
 // Do not dereference `stale`: its heap buffer was released by teardown.
}
