#pragma once

#include "whale/core/Config.h"

namespace whale {

// Compile-time target facts. A phone/tablet toolchain may define WHALE_TARGET_MOBILE; Android
// is detected directly so a future NDK preset needs no extra switch.
#if defined(__ANDROID__) || (defined(WHALE_TARGET_MOBILE) && WHALE_TARGET_MOBILE)
inline constexpr bool kTargetMobile = true;
#else
inline constexpr bool kTargetMobile = false;
#endif

// Optional capability modules. CMake exposes WHALE_ENABLE_MOBILE_RENDERER and
// WHALE_ENABLE_VR_STEREO so a constrained build can strip the stubs. Normal desktop
// builds keep them compiled in: they cost a few kilobytes and are inert unless a
// caller asks for them through FeatureFlags.
#if defined(WHALE_ENABLE_MOBILE_RENDERER)
inline constexpr bool kMobileRendererCompiled = WHALE_ENABLE_MOBILE_RENDERER != 0;
#else
inline constexpr bool kMobileRendererCompiled = true;
#endif

#if defined(WHALE_ENABLE_VR_STEREO)
inline constexpr bool kVrStereoCompiled = WHALE_ENABLE_VR_STEREO != 0;
#else
inline constexpr bool kVrStereoCompiled = true;
#endif

// What a caller asks the engine to enable. The defaults are the existing desktop
// path: every optional capability is off, so a desktop sample that never touches
// this struct renders exactly as it did before.
struct FeatureFlags {
    bool mobile_renderer = false;
    bool vr_stereo = false;
    bool vulkan_mobile = false;

    [[nodiscard]] constexpr bool any() const {
        return mobile_renderer || vr_stereo || vulkan_mobile;
    }

    [[nodiscard]] constexpr bool operator==(const FeatureFlags&) const = default;

    // Explicit presets keep call sites readable and make the intent testable.
    [[nodiscard]] static constexpr FeatureFlags desktop() { return {}; }
    [[nodiscard]] static constexpr FeatureFlags mobile() { return {true, false, true}; }
    [[nodiscard]] static constexpr FeatureFlags vr() { return {false, true, false}; }
};

// What this binary was compiled with. Tests and diagnostics compare the request
// against this set instead of duplicating preprocessor checks.
struct CompiledFeatures {
    bool mobile_renderer = kMobileRendererCompiled;
    bool vr_stereo = kVrStereoCompiled;

    [[nodiscard]] constexpr bool operator==(const CompiledFeatures&) const = default;
};

// Three-way gate used by every optional capability: the caller must request it,
// the binary must contain it, and the device must support it. Keeping the truth
// table in one place stops the renderer, RHI probe, and stereo stub from drifting.
struct FeatureStatus {
    bool requested = false;
    bool compiled_in = false;
    bool device_supported = false;

    [[nodiscard]] constexpr bool enabled() const {
        return requested && compiled_in && device_supported;
    }

    [[nodiscard]] constexpr const char* reason() const {
        if (!requested) {
            return "not requested";
        }
        if (!compiled_in) {
            return "not compiled in";
        }
        if (!device_supported) {
            return "device unsupported";
        }
        return "enabled";
    }

    [[nodiscard]] static constexpr FeatureStatus make(bool requested_value, bool compiled_value,
                                                      bool device_supported_value) {
        return {requested_value, compiled_value, device_supported_value};
    }

    [[nodiscard]] constexpr bool operator==(const FeatureStatus&) const = default;
};

} // namespace whale
