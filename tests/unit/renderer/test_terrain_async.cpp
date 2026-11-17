// test_terrain_async.cpp - part of tests/unit/renderer/test_landscape.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_landscape_shared.h.

#include "test_framework.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/renderer/Foliage.h"
#include "whale/renderer/Landscape.h"
#include "whale/terrain/AsyncPageSaver.h"
#include "whale/terrain/PageProvider.h"
#include "whale/terrain/PageStreamer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace whale;

#include "unit/renderer/test_landscape_shared.h"

TEST_CASE(terrain_page_codec_rejects_non_finite_samples) {
    terrain::HeightPage page;
    page.key = terrain::PageKey{0, 0, 0};
    page.quads = terrain::kHeightPageQuads;
    page.spacing = 1.0f;
    page.size_meters = 64.0f;
    page.samples.fill(0.0f);
    page.min_height = 0.0f;
    page.max_height = 0.0f;
    page.content_hash = page.compute_content_hash();
    std::vector<u8> bytes = page.encode();
    REQUIRE(terrain::HeightPage::decode(bytes).has_value());

    // A valid content hash over the corrupted bytes must not make a NaN page installable.
    page.samples[17] = std::nanf("");
    page.content_hash = page.compute_content_hash();
    bytes = page.encode();
    CHECK(!terrain::HeightPage::decode(bytes).has_value());
}

TEST_CASE(terrain_create_from_samples_rejects_non_finite) {
    terrain::PagedHeightfield field;
    std::vector<f32> heights(129u * 129u, 0.0f);
    heights[5] = std::nanf("");
    CHECK(!field.create_from_samples(129u, 129u, 1.0f, 1.0f, Vec3{0.0f, 0.0f, 0.0f}, heights));
}

TEST_CASE(terrain_provider_round_trip_and_page_layout) {
    TempPageDirectory directory = make_temp_page_directory("roundtrip");
    terrain::FileSystemPageProvider provider(directory.path);
    REQUIRE(provider.initialize());
    CHECK(provider.writable());

    terrain::PagedHeightfield source;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    info.origin = Vec3{-64.0f, 0.0f, -64.0f};
    REQUIRE(create_pattern_field(source, info));
    const std::vector<f32> expected = source.dense_samples();
    const u32 page_count = write_all(source, provider);
    CHECK(page_count == source.stored_page_count());
    CHECK(provider.page_count() == page_count);

    const terrain::PageKey key{0, 1, 1};
    const std::filesystem::path expected_path = directory.path / terrain::page_file_name(key);
    CHECK(std::filesystem::exists(expected_path));
    CHECK(terrain::page_file_path(directory.path, key) == expected_path);
    terrain::PageKey parsed;
    REQUIRE(terrain::parse_page_file_name(expected_path.filename().string(), parsed));
    CHECK(parsed == key);

    terrain::PagedHeightfield loaded;
    REQUIRE(loaded.create(info));
    REQUIRE(
        loaded.attach_page_provider(std::make_shared<terrain::FileSystemPageProvider>(directory.path), true));
    CHECK(loaded.provider_backed());
    CHECK(loaded.is_resident(loaded.root_page()));
    CHECK(loaded.dense_samples() == expected);

    // The provider validates the shared codec (magic, version, hash) before writing.
    std::vector<u8> corrupted = source.encode_page(key);
    corrupted[0] ^= 0xFFu;
    CHECK(!provider.write_page(key, corrupted));
}

class CorruptPageProvider final : public terrain::PageProvider {
public:
    [[nodiscard]] bool read_page(const terrain::PageKey&, std::vector<u8>& out) override {
        // A payload that is not a valid encoded page.
        out = {0u, 1u, 2u, 3u};
        return true;
    }
    [[nodiscard]] bool write_page(const terrain::PageKey&, std::span<const u8>) override { return false; }
    [[nodiscard]] bool writable() const noexcept override { return false; }
};

TEST_CASE(terrain_provider_attach_is_transactional) {
    auto provider = std::make_shared<MemoryPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));
    REQUIRE(field.is_resident(field.root_page()));
    // The first attach installs only the root page; base-resolution samples may legitimately
    // resolve through the coarse ancestor. The transactional check is that a failed second
    // attach changes nothing relative to this post-attach state.
    const f32 attached = field.sample_height(12.5f, 19.5f);

    // A provider whose root is not a decodable page must not replace the working provider or
    // drop its resident pages on the way to failing.
    auto corrupt = std::make_shared<CorruptPageProvider>();
    CHECK(!field.attach_page_provider(corrupt, true));
    CHECK(field.provider_backed());
    CHECK(field.is_resident(field.root_page()));
    CHECK_NEAR(field.sample_height(12.5f, 19.5f), attached, 1.0e-5f);
}

class FailingPageProvider final : public MemoryPageProvider {
public:
    [[nodiscard]] bool write_page(const terrain::PageKey&, std::span<const u8>) override { return false; }
};

TEST_CASE(terrain_write_all_failure_survives_a_zero_budget_probe) {
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));

    FailingPageProvider provider;
    bool failed = false;
    CHECK(field.write_all_pages(provider, 4096u, &failed) == 0u);
    CHECK(failed);
    // A zero-budget probe must not clear the failure signal; the next real sweep retries the
    // same page.
    CHECK(field.write_all_pages(provider, 0u, &failed) == 0u);
    CHECK(failed);
}

class RetryPageProvider final : public MemoryPageProvider {
public:
    [[nodiscard]] bool write_page(const terrain::PageKey& key, std::span<const u8> bytes) override {
        // Record every attempt (including the failed one) in call order so the test can prove
        // the cursor did not advance past the failed page.
        attempts.push_back(key);
        if (failures_ > 0u) {
            --failures_;
            return false;
        }
        return MemoryPageProvider::write_page(key, bytes);
    }

    std::vector<terrain::PageKey> attempts;

private:
    u32 failures_ = 1u;
};

TEST_CASE(terrain_write_all_retries_the_same_page_after_a_failure) {
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));

    RetryPageProvider provider;
    bool failed = false;
    // The first page write fails; the cursor must not advance.
    CHECK(field.write_all_pages(provider, 4096u, &failed) == 0u);
    CHECK(failed);
    REQUIRE(provider.attempts.size() == 1u);
    const terrain::PageKey first_page = provider.attempts.front();
    // The next real sweep retries the same page, succeeds and clears the flag.
    CHECK(field.write_all_pages(provider, 4096u, &failed) > 0u);
    CHECK(!failed);
    REQUIRE(provider.attempts.size() > 1u);
    // If the failed page had advanced the cursor, the second sweep would start at a later key
    // and still return > 0; comparing the retried key is what proves the invariant.
    CHECK(provider.attempts[1] == first_page);
    CHECK(provider.size() > 0u);
}

class MissingPageProvider final : public terrain::PageProvider {
public:
    [[nodiscard]] bool read_page(const terrain::PageKey&, std::vector<u8>&) override { return false; }
    [[nodiscard]] bool write_page(const terrain::PageKey&, std::span<const u8>) override { return false; }
    [[nodiscard]] bool writable() const noexcept override { return false; }
};

TEST_CASE(terrain_async_reports_source_unavailable_separately) {
    auto provider = std::make_shared<MissingPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(field.attach_page_provider(provider, true));

    terrain::PageStreamConfig config;
    config.worker_count = 2;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    REQUIRE(streamer.request(terrain::PageKey{0, 0, 0}));
    streamer.wait_idle();
    const terrain::PageStreamStats stats = streamer.stats();
    CHECK(stats.failures >= 1u);
    CHECK(stats.source_unavailable >= 1u);
}


// requested again unless the latch is explicitly cleared.
TEST_CASE(terrain_async_failed_load_latch_stops_retry) {
    auto provider = std::make_shared<MissingPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(field.attach_page_provider(provider, true));

    terrain::PageStreamConfig config;
    config.worker_count = 2;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    const terrain::PageKey missing{0, 0, 0};
    bool third_accepted = true;
    for (u32 attempt = 0; attempt < 3u; ++attempt) {
        const bool accepted = streamer.request(missing);
        if (attempt == 2u) {
            third_accepted = accepted;
        }
        streamer.wait_idle();
        (void)streamer.commit(4u);
    }
    const terrain::PageStreamStats stats = streamer.stats();
    CHECK(stats.requests_issued == 1u);
    CHECK(stats.source_unavailable == 1u);
    CHECK(stats.failures == 1u);
    CHECK(stats.commits == 0u);
    CHECK(!third_accepted);
    CHECK(!streamer.request(missing));
    CHECK(streamer.committed_pages().empty());
}

class CountingPageProvider final : public MemoryPageProvider {
public:
    [[nodiscard]] bool read_page(const terrain::PageKey& key, std::vector<u8>& out) override {
        std::lock_guard lock(count_mutex_);
        ++reads_;
        return MemoryPageProvider::read_page(key, out);
    }
    [[nodiscard]] u32 reads() const {
        std::lock_guard lock(count_mutex_);
        return reads_;
    }

private:
    mutable std::mutex count_mutex_;
    u32 reads_ = 0;
};

TEST_CASE(terrain_async_page_saver_writes_off_thread_and_reports_completions) {
    MemoryPageProvider provider;
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 65;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, provider) > 0u);

    const terrain::PageKey keys[3] = {{0, 0, 0}, {0, 1, 0}, {1, 0, 0}};
    std::vector<std::vector<u8>> payloads;
    for (const terrain::PageKey& key : keys) {
        std::vector<u8> bytes;
        REQUIRE(provider.read_page(key, bytes));
        payloads.push_back(bytes);
    }

    terrain::AsyncPageSaver saver(provider, 8u);
    REQUIRE(saver.valid());
    for (usize index = 0; index < 3u; ++index) {
        REQUIRE(saver.enqueue(keys[index], payloads[index]));
    }
    saver.wait_idle();
    CHECK(saver.stats().pending == 0u);
    CHECK(saver.stats().completed >= 3u);
    CHECK(saver.stats().failed == 0u);
    CHECK(saver.stats().dropped == 0u);

    terrain::PageSaveCompletion completions[8]{};
    const u32 drained = saver.drain(completions, 8u);
    CHECK(drained >= 3u);
    bool all_written = true;
    for (u32 index = 0; index < drained; ++index) {
        all_written = all_written && completions[index].written;
    }
    CHECK(all_written);
    // A second drain after the completions were consumed is empty.
    CHECK(saver.drain(completions, 8u) == 0u);
}

TEST_CASE(terrain_copy_resident_page_survives_eviction) {
    auto provider = std::make_shared<MemoryPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    const terrain::PageKey key{0, 0, 0};
    REQUIRE(field.ensure_resident(key));
    terrain::HeightPage copy;
    REQUIRE(field.copy_resident_page(key, copy));
    CHECK(copy.key == key);

    REQUIRE(field.evict_page(key));
    terrain::HeightPage absent;
    CHECK(!field.copy_resident_page(key, absent));
    // The copied page keeps its data after the resident entry is gone.
    CHECK(copy.key == key);
}

TEST_CASE(terrain_async_encoded_cache_avoids_provider_reread) {
    auto provider = std::make_shared<CountingPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    terrain::PageStreamConfig config;
    config.worker_count = 1;
    config.encoded_cache_enabled = true;
    config.encoded_cache_max_pages = 4;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    const terrain::PageKey key{0, 0, 0};
    const u32 reads_before = provider->reads();

    REQUIRE(streamer.request(key));
    streamer.wait_idle();
    CHECK(streamer.commit(4u) == 1u);
    CHECK(provider->reads() == reads_before + 1u);
    CHECK(streamer.stats().encoded_cache_entries >= 1u);

    // Evict the resident copy: the next request must be served from the L2 cache.
    REQUIRE(field.evict_page(key));
    REQUIRE(streamer.request(key));
    streamer.wait_idle();
    CHECK(streamer.commit(4u) == 1u);
    CHECK(provider->reads() == reads_before + 1u);
    CHECK(streamer.stats().encoded_cache_hits >= 1u);
}

TEST_CASE(terrain_async_commit_order_is_deterministic) {
    auto provider = std::make_shared<BarrierPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    const terrain::PageKey keys[4] = {
        terrain::PageKey{0, 0, 0},
        terrain::PageKey{0, 1, 0},
        terrain::PageKey{0, 2, 0},
        terrain::PageKey{0, 3, 0},
    };
    provider->enable_barrier();
    terrain::PageStreamConfig config;
    config.worker_count = 4;
    config.max_in_flight = 8;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    for (const terrain::PageKey& key : keys) {
        CHECK(streamer.request(key));
    }
    streamer.wait_idle();
    const std::vector<terrain::PageKey> read_order = provider->read_order();
    REQUIRE(read_order.size() == 4u);
    // The barrier forces the first requested page to finish its read last.
    CHECK(!(read_order.front() == keys[0]));

    CHECK(streamer.commit(8u) == 4u);
    const std::vector<terrain::PageKey> committed = streamer.committed_pages();
    REQUIRE(committed.size() == 4u);
    for (usize index = 0; index < 4u; ++index) {
        CHECK(committed[index] == keys[index]);
    }
}

TEST_CASE(terrain_async_commit_uses_completion_order_when_opted_in) {
    auto provider = std::make_shared<BarrierPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    const terrain::PageKey keys[4] = {
        terrain::PageKey{0, 0, 0},
        terrain::PageKey{0, 1, 0},
        terrain::PageKey{0, 2, 0},
        terrain::PageKey{0, 3, 0},
    };
    provider->enable_barrier();
    terrain::PageStreamConfig config;
    config.worker_count = 4;
    config.max_in_flight = 8;
    config.out_of_order_commit = true;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    for (const terrain::PageKey& key : keys) {
        CHECK(streamer.request(key));
    }
    streamer.wait_idle();
    REQUIRE(provider->read_order().size() == 4u);
    CHECK(!(provider->read_order().front() == keys[0]));

    REQUIRE(streamer.commit(8u) == 4u);
    const std::vector<terrain::PageKey> committed = streamer.committed_pages();
    REQUIRE(committed.size() == 4u);
    // The barrier makes key 0 finish last; a ready page no longer waits for it.
    CHECK(committed.front() != keys[0]);
    // All pages still install exactly once; only their order changed.
    const std::vector<terrain::PageKey> sorted_committed = [&committed] {
        std::vector<terrain::PageKey> copy = committed;
        std::sort(copy.begin(), copy.end());
        return copy;
    }();
    const std::vector<terrain::PageKey> sorted_keys = [&keys] {
        std::vector<terrain::PageKey> copy(std::begin(keys), std::end(keys));
        std::sort(copy.begin(), copy.end());
        return copy;
    }();
    CHECK(sorted_committed == sorted_keys);
    CHECK(streamer.stats().commits == 4u);
}

TEST_CASE(terrain_async_dedup_holds_until_commit_and_caps_done) {
    auto provider = std::make_shared<GatePageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257u;
    info.height = 65u;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    terrain::PageStreamConfig config;
    config.worker_count = 2;
    config.max_in_flight = 2;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    const terrain::PageKey keys[3] = {
        terrain::PageKey{0, 0, 0},
        terrain::PageKey{0, 1, 0},
        terrain::PageKey{0, 2, 0},
    };
    CHECK(streamer.request(keys[0]));
    CHECK(streamer.request(keys[1]));
    streamer.wait_idle();

    // Both results are decoded but not committed. The admission cap must include `done`, and the
    // key must stay reserved until commit so the next frame cannot queue a duplicate read.
    CHECK(!streamer.request(keys[2]));
    CHECK(!streamer.request(keys[0]));
    CHECK(streamer.commit(4u) == 2u);
    CHECK(streamer.request(keys[2]));

    streamer.cancel_all();
    streamer.wait_idle();
    (void)streamer.commit(4u);
}

TEST_CASE(terrain_async_cancel_drops_queued_and_inflight) {
    auto provider = std::make_shared<GatePageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    provider->block();
    terrain::PageStreamConfig config;
    config.worker_count = 1;
    config.max_in_flight = 8;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    const terrain::PageKey keys[4] = {
        terrain::PageKey{0, 0, 0},
        terrain::PageKey{0, 1, 0},
        terrain::PageKey{0, 2, 0},
        terrain::PageKey{0, 3, 0},
    };
    for (const terrain::PageKey& key : keys) {
        CHECK(streamer.request(key));
    }
    streamer.cancel_all();
    provider->open();
    streamer.wait_idle();
    CHECK(streamer.commit(8u) == 0u);
    CHECK(streamer.committed_pages().empty());
    const terrain::PageStreamStats stats = streamer.stats();
    CHECK(stats.cancelled >= 1u);
    for (const terrain::PageKey& key : keys) {
        CHECK(!field.is_resident(key));
    }
}

TEST_CASE(terrain_async_failed_key_does_not_block_good_sibling) {
    auto provider = std::make_shared<MemoryPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    const terrain::PageKey missing{0, 1, 0};
    const terrain::PageKey sibling{0, 0, 0};
    provider->erase(missing);
    terrain::PageStreamConfig config;
    config.worker_count = 2;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    const terrain::PageKey keys[2] = {missing, sibling};
    CHECK(streamer.request(keys, 2u) == 2u);
    streamer.wait_idle();
    CHECK(streamer.commit(4u) == 1u);
    const terrain::PageStreamStats stats = streamer.stats();
    CHECK(stats.requests_issued == 2u);
    CHECK(stats.commits == 1u);
    CHECK(stats.failures == 1u);
    CHECK(stats.next_commit_sequence == 2u);
    CHECK(field.is_resident(sibling));
    CHECK(!field.is_resident(missing));
}

TEST_CASE(terrain_async_cancel_is_not_a_failed_load) {
    // (a) Cancellation is neither a failure nor a latch: the key is immediately requestable.
    {
        auto provider = std::make_shared<GatePageProvider>();
        terrain::PagedHeightfield field;
        terrain::HeightfieldCreateInfo info;
        info.width = 257;
        info.height = 65;
        info.spacing = 1.0f;
        info.height_scale = 1.0f;
        REQUIRE(create_pattern_field(field, info));
        REQUIRE(write_all(field, *provider) > 0u);
        REQUIRE(field.attach_page_provider(provider, true));
        provider->block();
        terrain::PageStreamConfig config;
        config.worker_count = 1;
        terrain::AsyncPageStreamer streamer(field, provider, config);
        REQUIRE(streamer.valid());
        const terrain::PageKey key{0, 0, 0};
        REQUIRE(streamer.request(key));
        streamer.cancel_all();
        provider->open();
        streamer.wait_idle();
        (void)streamer.commit(4u);
        const terrain::PageStreamStats cancelled_stats = streamer.stats();
        CHECK(cancelled_stats.cancelled >= 1u);
        CHECK(cancelled_stats.failures == 0u);
        CHECK(streamer.request(key));
        streamer.cancel_all();
    }
    // (b) A real failure latches the key. Cancelling afterwards must not clear that latch; only
    // an explicit clear_failed_load does.
    {
        auto provider = std::make_shared<MissingPageProvider>();
        terrain::PagedHeightfield field;
        terrain::HeightfieldCreateInfo info;
        info.width = 257;
        info.height = 65;
        info.spacing = 1.0f;
        info.height_scale = 1.0f;
        REQUIRE(create_pattern_field(field, info));
        REQUIRE(field.attach_page_provider(provider, true));
        terrain::PageStreamConfig config;
        config.worker_count = 1;
        terrain::AsyncPageStreamer streamer(field, provider, config);
        REQUIRE(streamer.valid());
        const terrain::PageKey key{0, 0, 0};
        REQUIRE(streamer.request(key));
        streamer.wait_idle();
        (void)streamer.commit(4u);
        CHECK(streamer.stats().failures == 1u);
        CHECK(!streamer.request(key));
        streamer.cancel_all();
        CHECK(!streamer.request(key));
        streamer.clear_failed_load(key);
        CHECK(streamer.request(key));
    }
}

TEST_CASE(terrain_async_settled_notice_is_one_shot) {
    // Missing page: one ok=false, a latch-refused request adds none, a good page gives ok=true.
    {
        auto provider = std::make_shared<MemoryPageProvider>();
        terrain::PagedHeightfield field;
        terrain::HeightfieldCreateInfo info;
        info.width = 257;
        info.height = 65;
        info.spacing = 1.0f;
        info.height_scale = 1.0f;
        REQUIRE(create_pattern_field(field, info));
        REQUIRE(write_all(field, *provider) > 0u);
        REQUIRE(field.attach_page_provider(provider, true));
        const terrain::PageKey missing{0, 1, 0};
        const terrain::PageKey good{0, 0, 0};
        provider->erase(missing);
        terrain::PageStreamConfig config;
        config.worker_count = 2;
        terrain::AsyncPageStreamer streamer(field, provider, config);
        REQUIRE(streamer.valid());
        std::vector<std::pair<terrain::PageKey, bool>> events;
        streamer.set_settled_callback([&events](const terrain::PageKey& key, bool ok) {
            events.emplace_back(key, ok);
        });
        REQUIRE(streamer.request(missing));
        streamer.wait_idle();
        (void)streamer.commit(4u);
        REQUIRE(events.size() == 1u);
        CHECK(events[0].first == missing);
        CHECK(!events[0].second);
        CHECK(!streamer.request(missing));
        (void)streamer.commit(4u);
        CHECK(events.size() == 1u);

        REQUIRE(streamer.request(good));
        streamer.wait_idle();
        CHECK(streamer.commit(4u) == 1u);
        REQUIRE(events.size() == 2u);
        CHECK(events[1].first == good);
        CHECK(events[1].second);
    }
    // Injected failure with a per-request callback: exactly one ok=false, no source read.
    {
        auto provider = std::make_shared<MemoryPageProvider>();
        terrain::PagedHeightfield field;
        terrain::HeightfieldCreateInfo info;
        info.width = 257;
        info.height = 65;
        info.spacing = 1.0f;
        info.height_scale = 1.0f;
        REQUIRE(create_pattern_field(field, info));
        REQUIRE(write_all(field, *provider) > 0u);
        REQUIRE(field.attach_page_provider(provider, true));
        terrain::PageStreamConfig config;
        config.worker_count = 1;
        config.debug_fail_every = 1;
        terrain::AsyncPageStreamer streamer(field, provider, config);
        REQUIRE(streamer.valid());
        u32 calls = 0;
        u32 ok_calls = 0;
        REQUIRE(streamer.request(terrain::PageKey{0, 0, 0},
                                 [&calls, &ok_calls](const terrain::PageKey&, bool ok) {
                                     ++calls;
                                     if (ok) {
                                         ++ok_calls;
                                     }
                                 }));
        streamer.wait_idle();
        (void)streamer.commit(4u);
        CHECK(calls == 1u);
        CHECK(ok_calls == 0u);
        const terrain::PageStreamStats stats = streamer.stats();
        CHECK(stats.debug_failures == 1u);
        CHECK(stats.source_unavailable == 0u);
    }
    // The stored callback is moved out before invocation, so it may destroy the streamer.
    {
        auto provider = std::make_shared<MemoryPageProvider>();
        terrain::PagedHeightfield field;
        terrain::HeightfieldCreateInfo info;
        info.width = 257;
        info.height = 65;
        info.spacing = 1.0f;
        info.height_scale = 1.0f;
        REQUIRE(create_pattern_field(field, info));
        REQUIRE(write_all(field, *provider) > 0u);
        REQUIRE(field.attach_page_provider(provider, true));
        terrain::PageStreamConfig config;
        config.worker_count = 1;
        std::optional<terrain::AsyncPageStreamer> streamer;
        streamer.emplace(field, provider, config);
        REQUIRE(streamer->valid());
        streamer->set_settled_callback([&streamer](const terrain::PageKey&, bool) {
            streamer.reset();
        });
        REQUIRE(streamer->request(terrain::PageKey{0, 0, 0}));
        streamer->wait_idle();
        (void)streamer->commit(4u);
        CHECK(!streamer.has_value());
    }
}

TEST_CASE(terrain_async_debug_fail_every_is_stable_and_opt_in) {
    terrain::HeightfieldCreateInfo info;
    info.width = 4097;
    info.height = 65;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;

    // Pick 12 valid base-page keys with exactly 4 matching hash(key) % 3 == 0, so an exact
    // N/3 count can be asserted without depending on the hash distribution.
    std::vector<terrain::PageKey> fail_keys;
    std::vector<terrain::PageKey> ok_keys;
    for (i32 x = 0; x < 64 && (fail_keys.size() < 4u || ok_keys.size() < 8u); ++x) {
        const terrain::PageKey key{0, x, 0};
        if (static_cast<u64>(terrain::PageKeyHash{}(key)) % 3u == 0u) {
            if (fail_keys.size() < 4u) {
                fail_keys.push_back(key);
            }
        } else if (ok_keys.size() < 8u) {
            ok_keys.push_back(key);
        }
    }
    REQUIRE(fail_keys.size() == 4u);
    REQUIRE(ok_keys.size() == 8u);

    struct RunResult {
        std::vector<std::pair<terrain::PageKey, bool>> events;
        u64 debug_failures = 0;
        u64 failures = 0;
    };
    auto run = [&](u32 fail_every) -> RunResult {
        RunResult out;
        auto provider = std::make_shared<MemoryPageProvider>();
        terrain::PagedHeightfield field;
        if (!create_pattern_field(field, info)) {
            return out;
        }
        if (write_all(field, *provider) == 0u) {
            return out;
        }
        if (!field.attach_page_provider(provider, true)) {
            return out;
        }
        terrain::PageStreamConfig config;
        config.worker_count = 4;
        config.debug_fail_every = fail_every;
        terrain::AsyncPageStreamer streamer(field, provider, config);
        if (!streamer.valid()) {
            return out;
        }
        streamer.set_settled_callback([&out](const terrain::PageKey& key, bool ok) {
            out.events.emplace_back(key, ok);
        });
        std::vector<terrain::PageKey> keys = fail_keys;
        keys.insert(keys.end(), ok_keys.begin(), ok_keys.end());
        if (streamer.request(keys, static_cast<u32>(keys.size())) != keys.size()) {
            return out;
        }
        streamer.wait_idle();
        (void)streamer.commit(32u);
        const terrain::PageStreamStats stats = streamer.stats();
        out.debug_failures = stats.debug_failures;
        out.failures = stats.failures;
        return out;
    };

    const RunResult first = run(3u);
    const RunResult second = run(3u);
    const RunResult disabled = run(0u);

    auto failed_keys = [](const RunResult& result) {
        std::vector<terrain::PageKey> keys;
        for (const auto& [key, ok] : result.events) {
            if (!ok) {
                keys.push_back(key);
            }
        }
        std::sort(keys.begin(), keys.end());
        return keys;
    };
    std::vector<terrain::PageKey> expected_failed = fail_keys;
    std::sort(expected_failed.begin(), expected_failed.end());

    REQUIRE(first.events.size() == 12u);
    CHECK(first.debug_failures == 4u);
    CHECK(first.failures == 4u);
    CHECK(failed_keys(first) == expected_failed);
    REQUIRE(second.events.size() == 12u);
    CHECK(second.debug_failures == 4u);
    CHECK(failed_keys(second) == failed_keys(first));
    REQUIRE(disabled.events.size() == 12u);
    CHECK(disabled.debug_failures == 0u);
    CHECK(disabled.failures == 0u);
    CHECK(failed_keys(disabled).empty());
}

TEST_CASE(terrain_async_request_and_commit_budget_caps) {
    auto provider = std::make_shared<GatePageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 257;
    info.height = 257;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    provider->block();
    terrain::PageStreamConfig config;
    config.worker_count = 1;
    config.max_in_flight = 4;
    config.max_request_budget = 4;
    config.max_commit_budget = 3;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());

    u32 accepted = 0;
    for (i32 z = 0; z < 4; ++z) {
        for (i32 x = 0; x < 4; ++x) {
            if (streamer.request(terrain::PageKey{0, x, z})) {
                ++accepted;
            }
        }
    }
    CHECK(accepted == config.max_in_flight);
    const terrain::PageStreamStats capped = streamer.stats();
    CHECK(capped.requests_issued == config.max_in_flight);
    CHECK(capped.requests_rejected > 0u);

    provider->open();
    streamer.wait_idle();
    u32 installed = streamer.commit(64u);
    CHECK(installed <= config.max_commit_budget);
    for (;;) {
        const u32 committed = streamer.commit(64u);
        if (committed == 0u) {
            break;
        }
        CHECK(committed <= config.max_commit_budget);
        installed += committed;
    }
    CHECK(installed == accepted);
    CHECK(streamer.stats().commits == installed);
}

TEST_CASE(terrain_async_sampling_is_deterministic_before_and_after_install) {
    auto provider = std::make_shared<MemoryPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    info.origin = Vec3{-64.0f, 0.0f, -64.0f};
    REQUIRE(create_pattern_field(field, info));
    const terrain::PageKey key{0, 0, 0};
    const std::optional<terrain::PageInfo> page = field.page_info(key);
    REQUIRE(page.has_value());
    const f32 world_x = page->origin_x + page->size_meters * 0.5f;
    const f32 world_z = page->origin_z + page->size_meters * 0.5f;
    const f32 expected_height = field.sample_height(world_x, world_z);

    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));
    CHECK(!field.is_resident(key));
    const terrain::PageSample before = field.sample_page(world_x, world_z);
    CHECK(before.valid);
    CHECK(before.coarse);

    terrain::PageStreamConfig config;
    config.worker_count = 2;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    REQUIRE(streamer.request(key));
    streamer.wait_idle();
    CHECK(streamer.commit(4u) == 1u);
    CHECK(field.is_resident(key));
    const terrain::PageSample after = field.sample_page(world_x, world_z);
    CHECK(after.valid);
    CHECK(!after.coarse);
    CHECK(after.page == key);
    CHECK_NEAR(after.height, expected_height, 1.0e-5f);
    // Sampling never observed a half-installed page: the coarse fallback and the committed
    // page are both complete, finite surfaces.
    CHECK_NEAR(length(field.sample_normal(world_x, world_z)), 1.0f, 1.0e-3f);
}

TEST_CASE(terrain_async_missing_page_falls_back_to_resident_ancestor) {
    auto provider = std::make_shared<MemoryPageProvider>();
    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    info.origin = Vec3{-64.0f, 0.0f, -64.0f};
    REQUIRE(create_pattern_field(field, info));
    REQUIRE(write_all(field, *provider) > 0u);
    REQUIRE(field.attach_page_provider(provider, true));

    const terrain::PageKey missing{0, 1, 1};
    const terrain::PageKey ancestor{1, 0, 0};
    provider->erase(missing);
    CHECK(!field.is_resident(missing));
    CHECK(field.is_resident(ancestor));
    // Base page (1,1) covers grid [64,128) at a 1 m spacing; the field origin is -64 m.
    const f32 world_x = 32.0f;
    const f32 world_z = 32.0f;

    terrain::PageStreamConfig config;
    config.worker_count = 2;
    terrain::AsyncPageStreamer streamer(field, provider, config);
    REQUIRE(streamer.valid());
    CHECK(streamer.request(missing));
    streamer.wait_idle();
    CHECK(streamer.commit(4u) == 0u);
    CHECK(streamer.stats().failures >= 1u);
    CHECK(!field.is_resident(missing));

    const terrain::PageSample sample = field.sample_page(world_x, world_z);
    CHECK(sample.valid);
    CHECK(sample.coarse);
    CHECK(sample.page == ancestor);
    CHECK_NEAR(length(field.sample_normal(world_x, world_z)), 1.0f, 1.0e-3f);
}

TEST_CASE(terrain_async_no_page_file_falls_back_to_zero_root) {
    TempPageDirectory directory = make_temp_page_directory("empty");
    auto provider = std::make_shared<terrain::FileSystemPageProvider>(directory.path);
    REQUIRE(provider->initialize());
    CHECK(provider->page_count() == 0u);

    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    REQUIRE(field.create(info));
    REQUIRE(field.attach_page_provider(provider, true));
    CHECK(field.valid());
    CHECK(field.provider_backed());
    CHECK(field.is_resident(field.root_page()));
    const terrain::PageSample sample = field.sample_page(0.0f, 0.0f);
    CHECK(sample.valid);
    CHECK_NEAR(sample.height, 0.0f, 1.0e-6f);
    CHECK(terrain::HeightPage::decode(field.encode_page(field.root_page())).has_value());
}

TEST_CASE(terrain_provider_dirty_write_back_and_crash_safe_rename) {
    TempPageDirectory directory = make_temp_page_directory("dirty");
    auto provider = std::make_shared<terrain::FileSystemPageProvider>(directory.path);
    REQUIRE(provider->initialize());

    terrain::PagedHeightfield field;
    terrain::HeightfieldCreateInfo info;
    info.width = 129;
    info.height = 129;
    info.spacing = 1.0f;
    info.height_scale = 1.0f;
    info.origin = Vec3{-64.0f, 0.0f, -64.0f};
    REQUIRE(create_pattern_field(field, info));
    write_all(field, *provider);
    field.clear_dirty_pages();
    CHECK(field.dirty_page_count() == 0u);

    field.set_sample(4, 4, 12.5f);
    CHECK(field.dirty_page_count() > 0u);
    u32 written = 0;
    for (;;) {
        const u32 batch = field.write_dirty_pages(*provider, 1u);
        if (batch == 0u) {
            break;
        }
        CHECK(batch <= 1u);
        written += batch;
    }
    CHECK(written > 0u);
    CHECK(field.dirty_page_count() == 0u);

    terrain::PagedHeightfield loaded;
    REQUIRE(loaded.create(info));
    REQUIRE(loaded.attach_page_provider(provider, true));
    REQUIRE(loaded.ensure_resident(terrain::PageKey{0, 0, 0}));
    CHECK_NEAR(loaded.sample_height(-64.0f + 4.0f, -64.0f + 4.0f), 12.5f, 1.0e-5f);

    // Rewrite an existing page and verify the temp+rename leaves no partial file behind.
    const terrain::PageKey key{0, 0, 0};
    const std::vector<u8> bytes = field.encode_page(key);
    REQUIRE(!bytes.empty());
    CHECK(provider->write_page(key, bytes));
    CHECK(provider->write_page(key, bytes));
    for (const auto& entry : std::filesystem::directory_iterator(directory.path)) {
        CHECK(entry.path().filename().string().find(".tmp") == std::string::npos);
    }
    std::vector<u8> read_back;
    REQUIRE(provider->read_page(key, read_back));
    CHECK(read_back == bytes);
}

TEST_CASE(landscape_async_prefetch_drives_bounded_page_requests) {
    renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    desc.chunks_x = 8;
    desc.chunks_z = 8;
    desc.origin = Vec3{-256.0f, 0.0f, -256.0f};
    renderer::Landscape landscape;
    REQUIRE(landscape.create(desc));
    landscape.generate_demo(7);

    auto provider = std::make_shared<MemoryPageProvider>();
    CHECK(write_all(landscape.heightfield(), *provider) > 0u);
    terrain::PageStreamConfig config;
    config.worker_count = 2;
    config.max_in_flight = 32;
    config.max_commit_budget = 4;
    REQUIRE(landscape.set_page_provider(provider, true, config));
    REQUIRE(landscape.async_streaming());

    const Vec3 camera{0.0f, 80.0f, -180.0f};
    const Frustum frustum = camera_frustum(camera, Vec3{0.0f, 0.0f, 0.0f}, 3000.0f);
    renderer::LandscapeLodSettings settings;
    settings.viewport_height = 720;
    settings.max_nodes = 32;
    settings.max_page_requests = 8;
    settings.max_page_commits = 4;

    bool saw_request = false;
    bool saw_fallback = false;
    for (u32 frame = 0; frame < 256; ++frame) {
        const renderer::LandscapeLodResult lod = landscape.select_lod_nodes(frustum, camera, settings);
        CHECK(lod.page_requests <= settings.max_page_requests);
        saw_request = saw_request || lod.page_requests > 0u;
        saw_fallback = saw_fallback || lod.page_fallbacks > 0u;
        (void)landscape.pump_page_stream(settings.max_page_commits);
        if (!landscape.stream_pending()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const renderer::LandscapeLodResult settled = landscape.select_lod_nodes(frustum, camera, settings);
    CHECK(saw_request);
    CHECK(saw_fallback);
    CHECK(!landscape.stream_pending());
    CHECK(settled.page_fallbacks == 0u);
    const renderer::LandscapePageStats stats = landscape.page_stats();
    CHECK(stats.async_enabled);
    CHECK(stats.async_requests > 0u);
    CHECK(stats.async_commits > 0u);
    CHECK(stats.async_pending == 0u);
}
