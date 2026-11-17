// Emissive transport through the deferred GBuffer (D1).
//
// Before this lane the deferred path dropped emissive because the GBuffer had no attachment left
// (docs/deferred.md section 4). The emitted luminance now rides in the normal target's alpha
// channel at GBufferFormats::kEmissiveScale, signed by the fragment facing so the previous
// front-facing bit keeps its meaning.
//
// These tests are device-free: they pin the CPU contract in engine/renderer/src/GBuffer.cpp, which
// mirrors shaders/glsl/gbuffer.frag (pack) and shaders/glsl/deferred_light.comp (unpack).

#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Material.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;

namespace {

using renderer::MaterialUniforms;

MaterialUniforms make_uniforms(u32 flags) {
    MaterialUniforms uniforms{};
    uniforms.base_color = Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    uniforms.params = Vec4{0.0f, 1.0f, 0.0f, 0.0f};
    uniforms.flags = flags;
    return uniforms;
}

} // namespace

TEST_CASE(gbuffer_emissive_pack_is_lossless_at_the_scale) {
    // The encode/decode pair must be inverse over the representable range, so a consumer recovers
    // exactly what the fragment wrote.
    for (const f32 luminance : {0.0f, 0.5f, 2.0f, 8.0f, 16.0f, 32.0f}) {
        for (const bool front : {true, false}) {
            const f32 packed = renderer::gbuffer_encode_emissive(luminance, front);
            const f32 decoded = renderer::gbuffer_decode_emissive(packed);
            CHECK_NEAR(decoded, luminance, 1.0e-4f);
        }
    }
    // The sign carries the facing, which is what preserves the previous front-facing bit.
    CHECK(renderer::gbuffer_encode_emissive(4.0f, true) > 0.0f);
    CHECK(renderer::gbuffer_encode_emissive(4.0f, false) < 0.0f);
    // The facing is recoverable even for a non-emitter, which is what the software-raster parity
    // tests read from this channel.
    CHECK(renderer::gbuffer_decode_front_facing(renderer::gbuffer_encode_emissive(0.0f, true)));
    CHECK(!renderer::gbuffer_decode_front_facing(renderer::gbuffer_encode_emissive(0.0f, false)));
    CHECK(renderer::gbuffer_decode_front_facing(renderer::gbuffer_encode_emissive(9.0f, true)));
    CHECK(!renderer::gbuffer_decode_front_facing(renderer::gbuffer_encode_emissive(9.0f, false)));
}

TEST_CASE(gbuffer_emissive_non_emitter_is_unchanged) {
    // A material without the emissive flag must produce a packed value that decodes to zero, so the
    // deferred pass adds nothing and the frame is bit-identical to the pre-D1 build. The magnitude
    // must also still be the pre-D1 facing sign of +1 / -1, which is what every other consumer of
    // that channel already expected.
    const MaterialUniforms uniforms = make_uniforms(0u);
    const f32 luminance = renderer::gbuffer_emissive_luminance(uniforms, Vec4{1.0f, 1.0f, 1.0f, 1.0f});
    CHECK_NEAR(luminance, 0.0f, 1.0e-9f);
    const f32 packed_front = renderer::gbuffer_encode_emissive(luminance, true);
    const f32 packed_back = renderer::gbuffer_encode_emissive(luminance, false);
    CHECK_NEAR(packed_front, 1.0f, 1.0e-9f);
    CHECK_NEAR(packed_back, -1.0f, 1.0e-9f);
    CHECK_NEAR(renderer::gbuffer_decode_emissive(packed_front), 0.0f, 1.0e-9f);
    CHECK_NEAR(renderer::gbuffer_decode_emissive(packed_back), 0.0f, 1.0e-9f);
}

TEST_CASE(gbuffer_emissive_luminance_matches_the_rec709_reduction) {
    // The luminance must be the Rec.709 reduction of factor * map, exactly like gbuffer.frag. A pure
    // green emitter is the case where a naive per-channel average would disagree.
    MaterialUniforms uniforms = make_uniforms(static_cast<u32>(renderer::MaterialFlagEmissive));
    uniforms.emissive = Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    const Vec4 green_map{0.0f, 1.0f, 0.0f, 1.0f};
    const f32 luminance = renderer::gbuffer_emissive_luminance(uniforms, green_map);
    CHECK_NEAR(luminance, 0.7152f, 1.0e-5f);
    // A factor below one scales the result linearly.
    uniforms.emissive = Vec4{0.5f, 0.5f, 0.5f, 1.0f};
    CHECK_NEAR(renderer::gbuffer_emissive_luminance(uniforms, green_map), 0.3576f, 1.0e-4f);
}

TEST_CASE(gbuffer_emissive_clamps_above_the_scale) {
    // A luminance past kEmissiveScale saturates instead of wrapping. The shadow alpha channel is a
    // float16 target, so an unclamped value would still encode but the consumer's fixed scale would
    // read a different number; clamping keeps the pair exact up to the documented ceiling. The
    // magnitude is the one-unit bias plus the saturated ratio, so the ceiling is exactly 2.
    const f32 packed = renderer::gbuffer_encode_emissive(renderer::GBufferFormats::kEmissiveScale * 4.0f,
                                                         true);
    CHECK(packed <= 2.0f);
    CHECK_NEAR(packed, 2.0f, 1.0e-6f);
    CHECK_NEAR(renderer::gbuffer_decode_emissive(packed), renderer::GBufferFormats::kEmissiveScale,
               1.0e-4f);
    // A negative or non-finite luminance is an authoring mistake and maps to no emission: the facing
    // sign survives and the magnitude is the bare bias.
    CHECK_NEAR(renderer::gbuffer_encode_emissive(-5.0f, true), 1.0f, 1.0e-9f);
    CHECK_NEAR(renderer::gbuffer_decode_emissive(renderer::gbuffer_encode_emissive(-5.0f, true)),
               0.0f, 1.0e-9f);
    const f32 nan_packed = renderer::gbuffer_encode_emissive(std::nanf(""), true);
    CHECK(!std::isnan(nan_packed));
    CHECK_NEAR(nan_packed, 1.0f, 1.0e-9f);
    CHECK_NEAR(renderer::gbuffer_decode_emissive(nan_packed), 0.0f, 1.0e-9f);
}

TEST_CASE(gbuffer_emissive_is_independent_of_the_albedo) {
    // Emission is additive: a black body still emits. The packed luminance must therefore be driven
    // by the material emissive factor and map only, never by the base colour. This is the rule
    // Godot's forward path documents ("emission is additive, so it's independent from albedo") and
    // the bug the first D1 draft had, where the deferred term was scaled by the albedo hue.
    MaterialUniforms black = make_uniforms(static_cast<u32>(renderer::MaterialFlagEmissive));
    black.base_color = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    black.emissive = Vec4{2.0f, 2.0f, 2.0f, 1.0f};

    MaterialUniforms white = black;
    white.base_color = Vec4{1.0f, 1.0f, 1.0f, 1.0f};

    const Vec4 map{1.0f, 1.0f, 1.0f, 1.0f};
    const f32 black_luminance = renderer::gbuffer_emissive_luminance(black, map);
    const f32 white_luminance = renderer::gbuffer_emissive_luminance(white, map);
    CHECK_NEAR(black_luminance, white_luminance, 1.0e-6f);
    CHECK(black_luminance > 0.0f);
}
