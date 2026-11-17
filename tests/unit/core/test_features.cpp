#include "whale/core/Features.h"
#include "test_framework.h"

#include <string_view>

using namespace whale;

TEST_CASE(feature_flags_default_to_desktop) {
    const FeatureFlags desktop;
    CHECK(!desktop.mobile_renderer);
    CHECK(!desktop.vr_stereo);
    CHECK(!desktop.vulkan_mobile);
    CHECK(!desktop.any());
    CHECK(desktop == FeatureFlags::desktop());

    const FeatureFlags mobile = FeatureFlags::mobile();
    CHECK(mobile.mobile_renderer);
    CHECK(!mobile.vr_stereo);
    CHECK(mobile.vulkan_mobile);
    CHECK(mobile.any());

    const FeatureFlags vr = FeatureFlags::vr();
    CHECK(!vr.mobile_renderer);
    CHECK(vr.vr_stereo);
    CHECK(!vr.vulkan_mobile);
}

TEST_CASE(feature_status_truth_table) {
    const FeatureStatus off = FeatureStatus::make(false, true, true);
    CHECK(!off.enabled());
    CHECK(off.reason() == std::string_view("not requested"));

    const FeatureStatus not_compiled = FeatureStatus::make(true, false, true);
    CHECK(!not_compiled.enabled());
    CHECK(not_compiled.reason() == std::string_view("not compiled in"));

    const FeatureStatus unsupported = FeatureStatus::make(true, true, false);
    CHECK(!unsupported.enabled());
    CHECK(unsupported.reason() == std::string_view("device unsupported"));

    const FeatureStatus enabled = FeatureStatus::make(true, true, true);
    CHECK(enabled.enabled());
    CHECK(enabled.reason() == std::string_view("enabled"));

    // The compiled default must match the compile-time constants the stubs use.
    const CompiledFeatures compiled;
    CHECK(compiled.mobile_renderer == kMobileRendererCompiled);
    CHECK(compiled.vr_stereo == kVrStereoCompiled);
}
