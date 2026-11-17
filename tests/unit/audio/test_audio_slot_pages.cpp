#include "test_framework.h"
#include "whale/audio/AudioSlotPages.h"

#include <cstdint>
#include <vector>

using namespace whale;
using namespace whale::audio;

TEST_CASE(audio_slot_pages_carve_slots_from_a_page) {
    AudioSlotPages pages(64u, 256u, 64u); // 4 slots per page
    CHECK(pages.slot_bytes() == 64u);
    CHECK(pages.slots_per_page() == 4u);
    CHECK(pages.page_count() == 0u);

    std::vector<u8*> carved;
    CHECK(pages.carve(2u, carved) == 0u); // no page yet
    REQUIRE(pages.add_empty_page());
    CHECK(pages.page_count() == 1u);
    CHECK(pages.carve(2u, carved) == 2u);
    CHECK(carved.size() == 2u);
    // Slots are contiguous within the page and aligned to slot_bytes.
    const auto address = reinterpret_cast<std::uintptr_t>(carved[1]);
    const auto first = reinterpret_cast<std::uintptr_t>(carved[0]);
    CHECK(address - first == 64u);
    CHECK(carved[0] != nullptr);

    CHECK(pages.carve(3u, carved) == 2u); // only 2 left in this page
    CHECK(carved.size() == 2u);
    CHECK(pages.carve(1u, carved) == 0u); // exhausted
}

TEST_CASE(audio_slot_pages_new_page_becomes_carving_target) {
    AudioSlotPages pages(32u, 64u, 32u); // 2 slots per page
    REQUIRE(pages.add_empty_page());
    std::vector<u8*> carved;
    CHECK(pages.carve(1u, carved) == 1u);
    // Adding a page while the current one still has a free slot is rejected.
    CHECK(!pages.add_empty_page());
    CHECK(pages.carve(1u, carved) == 1u);
    // Now current page is full; a new page is accepted and carved first.
    REQUIRE(pages.add_empty_page());
    CHECK(pages.page_count() == 2u);
    CHECK(pages.carve(1u, carved) == 1u);
}

TEST_CASE(audio_slot_pages_alignment_and_clear) {
    AudioSlotPages pages(10u, 100u, 16u); // slot rounded to 16 -> 6 slots
    CHECK(pages.slot_bytes() == 16u);
    CHECK(pages.slots_per_page() == 6u);
    REQUIRE(pages.add_empty_page());
    std::vector<u8*> carved;
    REQUIRE(pages.carve(1u, carved) == 1u);
    CHECK(reinterpret_cast<std::uintptr_t>(carved[0]) % 16u == 0u);

    pages.clear();
    CHECK(pages.page_count() == 0u);
    CHECK(pages.carve(1u, carved) == 0u);
}

TEST_CASE(audio_slot_pages_residency_stats) {
    // report bytes resident across all pages plus allocation
    // count and peak residency, so a caller can audit pool churn.
    AudioSlotPages pages(64u, 256u, 64u); // 4 slots/page, 256 bytes/page
    CHECK(pages.resident_bytes() == 0u);
    CHECK(pages.allocation_count() == 0u);
    CHECK(pages.peak_resident_bytes() == 0u);

    REQUIRE(pages.add_empty_page());
    CHECK(pages.resident_bytes() == 256u);
    CHECK(pages.allocation_count() == 1u);
    CHECK(pages.peak_resident_bytes() == 256u);

    std::vector<u8*> carved;
    REQUIRE(pages.carve(4u, carved) == 4u);
    REQUIRE(pages.add_empty_page());
    CHECK(pages.resident_bytes() == 512u);
    CHECK(pages.allocation_count() == 2u);
    CHECK(pages.peak_resident_bytes() == 512u);

    // clear() releases residency but the cumulative counters keep their history.
    pages.clear();
    CHECK(pages.resident_bytes() == 0u);
    CHECK(pages.allocation_count() == 2u);
    CHECK(pages.peak_resident_bytes() == 512u);

    // A page smaller than a slot is rejected and must not count as an allocation.
    CHECK(!pages.add_page(std::vector<u8>(8u, 0u)));
    CHECK(pages.allocation_count() == 2u);
}
