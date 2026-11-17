#pragma once

// Lane C.6: page requests raised by the cull shader.
//
// The cull pass already resolves an unmapped cluster through the fallback map, and that resolution
// is where the residency decision is *made*: a cluster whose own page is not resident is exactly a
// page the current cut wanted and did not get. StrataPageTable::update() has always accepted a
// `requested_pages` span, but nothing ever filled it, so residency was driven by the eye position
// alone.
//
// The shader now appends one *packed* word per miss to a request buffer (binding 14/15):
// `(severity << 26) | (page & 0x03FFFFFF)` where severity is the LOD gap the fallback papered over
// (own level minus the fallback ancestor's level; 63 when nothing covers the cluster at all). The
// severity is the analog of the reference streaming manager's threshold-over-projected-edge ratio:
// it says how much finer the wanted level is than what is resident. The list is unordered, may
// repeat a page with different severities, and is capped. This module is the device-free half that
// turns it into something update() can use: unpack, sanitise, deduplicate (keeping the worst
// severity per page), sort by severity, and cap. It has no Vulkan dependency and no frame state, so
// it is testable on its own.

#include "whale/core/Config.h"

#include <span>

namespace whale::renderer::strata {

// Upper bound on the request list given to StrataPageTable::update(). Deterministic streaming needs a
// bound that does not depend on how many clusters happen to miss; the shader also enforces it so the
// buffer can never be written past its end.
inline constexpr u32 kStrataMaxPageRequests = 512;

// The packed word layout: bits 31..26 carry the severity (0..63), bits 25..0 the page id. A page
// count above 2^26 cannot address this path and the merge drops such words as corrupt.
inline constexpr u32 kStrataRequestSeverityShift = 26;
inline constexpr u32 kStrataRequestPageMask = 0x03FFFFFFu;

// The shader's "no page" marker inside the page field. A cluster whose page index is absent still
// reads its own record for every other field, so a word whose page field is the full mask is a real
// value that must be filtered rather than trusted.
inline constexpr u32 kStrataNoPage = 0x03FFFFFFu;

// Unpacks one shader word. `page` receives the masked id, `severity` the 0..63 gap.
inline constexpr void strata_page_request_unpack(u32 packed, u32& page, u32& severity) {
    severity = packed >> kStrataRequestSeverityShift;
    page = packed & kStrataRequestPageMask;
}

// Merges a raw request list into `out` and returns the number of entries written. When
// `out_severities` is non-empty it is filled index-aligned with `out` (each entry's worst LOD gap),
// ready to hand to StrataPageTable::update() as the requested_priorities span.
//
//   * words whose page field is the no-page marker or beyond the mask are dropped (a cluster with
//     no page cannot be streamed),
//   * duplicates collapse keeping the *worst* (largest) severity: a page missed by ten clusters is
//     still one page to make resident, and the deepest LOD gap is what the streamer should see,
//   * the result is ordered by severity descending, page ascending — the streamer feeds the most
//     severe miss first and the order stays reproducible for a given frame,
//   * the output is capped at min(out.size(), kStrataMaxPageRequests). Dropping the tail is safe
//     because `out` is processed in severity order and the caller re-reads the cut next frame; the
//     cap only ever delays a page, never loses one forever.
//
// `out` may alias `raw` is *not* supported: pass separate storage, because sorting in place would
// reorder the caller's readback buffer.
[[nodiscard]] u32 strata_page_requests_merge(std::span<const u32> raw, std::span<u32> out,
                                             std::span<u32> out_severities = {});

} // namespace whale::renderer::strata
