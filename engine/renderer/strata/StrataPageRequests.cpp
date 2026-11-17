#include "strata/StrataPageRequests.h"

#include <algorithm>
#include <vector>

namespace whale::renderer::strata {

u32 strata_page_requests_merge(std::span<const u32> raw, std::span<u32> out,
                               std::span<u32> out_severities) {
    if (out.empty()) {
        return 0u;
    }
    const u32 limit = static_cast<u32>(std::min<usize>(out.size(), kStrataMaxPageRequests));
    if (raw.empty()) {
        return 0u;
    }

    // A local copy keeps `raw` (the mapping the shader wrote through) untouched and lets the
    // sort stay simple. The raw list is at most kStrataMaxPageRequests long, so this is a
    // stack-sized allocation in practice.
    std::vector<u32> sorted;
    sorted.reserve(std::min<usize>(raw.size(), limit));
    for (const u32 packed : raw) {
        u32 page = 0u;
        u32 severity = 0u;
        strata_page_request_unpack(packed, page, severity);
        if (page == kStrataNoPage || page >= kStrataRequestPageMask) {
            continue;
        }
        sorted.push_back(packed);
    }
    if (sorted.empty()) {
        return 0u;
    }
    std::sort(sorted.begin(), sorted.end());
    // Duplicates of the same page collapse onto their worst severity. The ascending packed order
    // puts a page's severities ascending (severity is the high half of the word), so the LAST
    // word of each page run carries the largest gap; walk the runs instead of std::unique, which
    // would keep the first — the mildest — word.
    std::vector<u32> worst;
    worst.reserve(sorted.size());
    for (usize index = 0; index < sorted.size();) {
        const u32 page = sorted[index] & kStrataRequestPageMask;
        usize next = index + 1;
        while (next < sorted.size() && (sorted[next] & kStrataRequestPageMask) == page) {
            ++next;
        }
        worst.push_back(sorted[next - 1]);
        index = next;
    }
    // Order by severity descending, page ascending — the severity-first order the streamer
    // consumes.
    std::sort(worst.begin(), worst.end(), [](u32 a, u32 b) {
        const u32 severity_a = a >> kStrataRequestSeverityShift;
        const u32 severity_b = b >> kStrataRequestSeverityShift;
        if (severity_a != severity_b) {
            return severity_a > severity_b;
        }
        return (a & kStrataRequestPageMask) < (b & kStrataRequestPageMask);
    });
    const u32 written = static_cast<u32>(std::min<usize>(worst.size(), static_cast<usize>(limit)));
    for (u32 index = 0; index < written; ++index) {
        out[index] = worst[index] & kStrataRequestPageMask;
        if (!out_severities.empty()) {
            out_severities[index] = worst[index] >> kStrataRequestSeverityShift;
        }
    }
    return written;
}

} // namespace whale::renderer::strata
