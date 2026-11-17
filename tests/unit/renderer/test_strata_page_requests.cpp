// test_strata_page_requests.cpp - lane C.6: the host half of the GPU page-request loop.
//
// The cull shader appends one *packed* word per cluster whose own page was unmapped:
// `(severity << 26) | page` where severity is the LOD gap the resident fallback papered over.
// That list is unordered, repeats a page with different severities and can be longer than any
// pool can hold, so strata_page_requests_merge() is the only thing standing between the GPU
// output and StrataPageTable::update(). These gates pin the four properties update() relies on:
// no corrupt word leaks through, a page appears at most once carrying its *worst* severity, the
// order is severity-first with a deterministic tie-break, and the ceiling holds. The last three
// cases cover the bound every readback counter goes through (readback/ReadbackCount.h): a counter
// at or below the record capacity bounds exactly the records that were written, and one above it is
// reported as a truncated cut rather than clamped into looking whole.

#include "readback/ReadbackCount.h"
#include "strata/StrataPageRequests.h"
#include "test_framework.h"

#include <vector>

using namespace whale;
using whale::renderer::readback::bound_readback_count;
using whale::renderer::readback::CountBound;
using whale::renderer::strata::kStrataMaxPageRequests;
using whale::renderer::strata::kStrataNoPage;
using whale::renderer::strata::strata_page_request_unpack;
using whale::renderer::strata::strata_page_requests_merge;

namespace {

// Packs a (page, severity) pair the way the shader does.
u32 pack(u32 page, u32 severity) {
    return (severity << whale::renderer::strata::kStrataRequestSeverityShift) | page;
}

} // namespace

TEST_CASE(page_requests_merge_deduplicates_keeping_the_worst_severity) {
    // Page 9 is missed by a gap-3 cluster and a gap-5 cluster; page 3 by a gap-1 cluster. The
    // merged list keeps one entry per page with the deepest gap, ordered severity-first.
    const std::vector<u32> raw = {pack(9u, 3u), pack(3u, 1u), pack(9u, 5u), pack(1u, 2u), pack(3u, 1u)};
    std::vector<u32> out(8u, 0u);
    std::vector<u32> severities(8u, 0u);
    const u32 count = strata_page_requests_merge(raw, out, severities);
    CHECK(count == 3u);
    // severity 5 first, then 2, then 1; page ascending inside equal severity.
    CHECK(out[0] == 9u);
    CHECK(severities[0] == 5u);
    CHECK(out[1] == 1u);
    CHECK(severities[1] == 2u);
    CHECK(out[2] == 3u);
    CHECK(severities[2] == 1u);
}

TEST_CASE(page_requests_merge_unpacks_the_packed_layout) {
    // The unpack helper splits severity and page exactly the way the shader packs them, and the
    // round trip is lossless inside the documented ranges.
    const u32 packed = pack(0x0123ABCDu & whale::renderer::strata::kStrataRequestPageMask, 42u);
    u32 page = 0u;
    u32 severity = 0u;
    strata_page_request_unpack(packed, page, severity);
    CHECK(page == (0x0123ABCDu & whale::renderer::strata::kStrataRequestPageMask));
    CHECK(severity == 42u);
}

TEST_CASE(page_requests_merge_drops_corrupt_words) {
    // A word whose page field carries the no-page marker cannot be streamed. Words above the page
    // mask are corrupt by definition (the shader never writes them) and drop too. Everything left
    // in the output is untouched when nothing valid remains.
    const std::vector<u32> raw = {pack(kStrataNoPage, 4u), pack(kStrataNoPage, 1u),
                                  pack(4u, 2u)};
    std::vector<u32> out(4u, 0u);
    std::vector<u32> severities(4u, 0u);
    const u32 count = strata_page_requests_merge(raw, out, severities);
    CHECK(count == 1u);
    CHECK(out[0] == 4u);
    CHECK(severities[0] == 2u);

    std::vector<u32> out2(4u, 7u);
    const std::vector<u32> sentinel_only = {pack(kStrataNoPage, 9u)};
    CHECK(strata_page_requests_merge(sentinel_only, out2) == 0u);
    CHECK(out2[0] == 7u);

    // Severity beyond 63 cannot happen from the shader (min(gap, 63)); the merge keeps the word
    // intact because the page field is what matters.
    std::vector<u32> out3(4u, 0u);
    const std::vector<u32> oversized_severity = {pack(6u, 200u)};
    const u32 count3 = strata_page_requests_merge(oversized_severity, out3);
    CHECK(count3 == 1u);
    CHECK(out3[0] == 6u);
}

TEST_CASE(page_requests_merge_orders_severity_first) {
    // Severity-first with page-ascending tie-break: the streamer sees the deepest LOD gap first
    // and the order is reproducible for the same input.
    const std::vector<u32> raw = {pack(20u, 1u), pack(2u, 1u), pack(10u, 4u)};
    std::vector<u32> out(8u, 0u);
    const u32 count = strata_page_requests_merge(raw, out);
    CHECK(count == 3u);
    CHECK(out[0] == 10u);
    CHECK(out[1] == 2u);
    CHECK(out[2] == 20u);

    // Re-running on the same input is stable.
    std::vector<u32> again(8u, 0u);
    CHECK(strata_page_requests_merge(raw, again) == count);
    CHECK(again == out);
}

TEST_CASE(page_requests_merge_caps_deterministically) {
    // A tight pool asks for fewer pages than the cut missed. Severity order means the cap keeps
    // the most severe prefix; a truncated page is re-requested next frame rather than lost.
    std::vector<u32> raw;
    for (u32 page = 20u; page > 0u; --page) {
        raw.push_back(pack(page, page <= 5u ? 3u : 1u));
    }
    std::vector<u32> out(5u, 0u);
    const u32 count = strata_page_requests_merge(raw, out);
    CHECK(count == 5u);
    // The five gap-3 pages come first (pages 1..5 ascending), then the cap stops the list.
    for (u32 index = 0; index < count; ++index) {
        CHECK(out[index] == index + 1u);
    }
    std::vector<u32> again(5u, 0u);
    CHECK(strata_page_requests_merge(raw, again) == count);
    CHECK(again == out);
}

TEST_CASE(page_requests_merge_respects_its_own_ceiling) {
    // The shader stops storing past kStrataMaxPageRequests but keeps counting, so the host can be
    // handed a longer raw list than the ceiling. `out` may be bigger than the ceiling, yet the
    // result must not grow past it.
    std::vector<u32> raw(kStrataMaxPageRequests + 64u, 0u);
    for (u32 index = 0; index < raw.size(); ++index) {
        raw[index] = pack(index & whale::renderer::strata::kStrataRequestPageMask, 1u);
    }
    std::vector<u32> oversized(raw.size(), 0u);
    const u32 count = strata_page_requests_merge(raw, oversized);
    CHECK(count == kStrataMaxPageRequests);

    // An empty output span is a "no room" case, not a crash.
    CHECK(strata_page_requests_merge(raw, std::span<u32>()) == 0u);
    // And an empty input leaves the output untouched.
    std::vector<u32> untouched(3u, 11u);
    CHECK(strata_page_requests_merge(std::span<const u32>(), untouched) == 0u);
    CHECK(untouched[0] == 11u);
}

// The readback counter bound. Every counter this module and its callers read back from the GPU is
// data the shader wrote, so the host has to decide what it means rather than trust it as a size.
// These gates pin the two decisions that matter: a counter at or below the capacity bounds exactly
// the records that were written, and a counter above it is reported as a truncated cut whose records
// are the stored prefix - never silently clamped into looking whole.

TEST_CASE(readback_count_bound_keeps_a_counter_inside_its_capacity) {
    // Zero is inside (an empty list is a whole empty list), and the capacity itself is inside: a
    // counter equal to the capacity bounds exactly the records that were written.
    u64 records = 99u;
    CHECK(bound_readback_count(0u, 512u, records) == CountBound::Inside);
    CHECK(records == 0u);

    CHECK(bound_readback_count(511u, 512u, records) == CountBound::Inside);
    CHECK(records == 511u);

    CHECK(bound_readback_count(512u, 512u, records) == CountBound::Inside);
    CHECK(records == 512u);

    // The record count is returned as written, not re-derived, so a caller can hand it straight to
    // a byte-size computation without a second conversion.
    CHECK(bound_readback_count(1u, kStrataMaxPageRequests, records) == CountBound::Inside);
    CHECK(records == 1u);
}

TEST_CASE(readback_count_bound_reports_an_overflow_as_a_truncated_cut) {
    // One past the ceiling: the stored records are the first `capacity` of them, so `records` is the
    // capacity and the disposition says the list is truncated. A caller that refuses on truncation
    // never reports a clamped count as a complete one.
    u64 records = 0u;
    CHECK(bound_readback_count(kStrataMaxPageRequests + 1u, kStrataMaxPageRequests, records) ==
          CountBound::Overflowed);
    CHECK(records == kStrataMaxPageRequests);

    // Far above the ceiling, the answer is the same prefix - the size of the overflow does not
    // change what the buffer holds.
    CHECK(bound_readback_count(0xFFFFFFFFu, kStrataMaxPageRequests, records) == CountBound::Overflowed);
    CHECK(records == kStrataMaxPageRequests);
}

TEST_CASE(readback_count_bound_compares_widened_and_handles_an_empty_capacity) {
    // The comparison is u64 on both sides, so the decision survives a readback whose count field is
    // wider than u32 (a future 64-bit counter word, or a u64 slot read from a struct buffer) instead
    // of being decided on a narrowed copy. One past 2^32 is still an overflow against a small
    // ceiling, where a 32-bit decision could wrap it to a small value that passes the bound.
    u64 records = 0u;
    CHECK(bound_readback_count(0x1'0000'0000ull, kStrataMaxPageRequests, records) ==
          CountBound::Overflowed);
    CHECK(records == kStrataMaxPageRequests);

    // A zero counter against a zero capacity is a whole empty list, not an error: an empty cut has
    // no records to store and refusing it would turn "nothing survived" into a failure.
    CHECK(bound_readback_count(0u, 0u, records) == CountBound::Inside);
    CHECK(records == 0u);

    // A non-zero counter against a zero capacity is the caller-bug case: the buffer cannot have
    // stored any record, so the count cannot be describing a whole list.
    CHECK(bound_readback_count(1u, 0u, records) == CountBound::Overflowed);
    CHECK(records == 0u);
}
