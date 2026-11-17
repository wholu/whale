#include "whale_safety_abi.h"

#include <cstdint>

static_assert(sizeof(WhaleSafetyReport) == 64);
static_assert(alignof(WhaleSafetyReport) == 8);

int main() {
    return whale_safety_hello() == 0x454c4e52u &&
                   whale_safety_abi_version() == WHALE_SAFETY_ABI_VERSION &&
                   whale_safety_report_size() == sizeof(WhaleSafetyReport)
               ? 0
               : 1;
}
