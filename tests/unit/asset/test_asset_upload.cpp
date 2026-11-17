#include "whale/renderer/AssetUpload.h"
#include "test_framework.h"

#include <cstring>

namespace {

using namespace whale;

} // namespace

TEST_CASE(cooked_texture_format_mapping_table) {
    using CookedFormat = asset::TextureFormat;
    using GpuFormat = rhi::TextureFormat;

    CHECK(renderer::texture_format_for(CookedFormat::Rgba8, false) == GpuFormat::Rgba8Unorm);
    CHECK(renderer::texture_format_for(CookedFormat::Rgba8, true) == GpuFormat::Rgba8Srgb);

    CHECK(renderer::texture_format_for(CookedFormat::Bc7, false) == GpuFormat::Bc7Unorm);
    CHECK(renderer::texture_format_for(CookedFormat::Bc7, true) == GpuFormat::Bc7Srgb);

    // BC5 stores two normal channels and is always linear.
    CHECK(renderer::texture_format_for(CookedFormat::Bc5, false) == GpuFormat::Bc5Unorm);
    CHECK(renderer::texture_format_for(CookedFormat::Bc5, true) == GpuFormat::Bc5Unorm);

    CHECK(renderer::texture_format_for(CookedFormat::Astc4x4, false) == GpuFormat::Astc4x4Unorm);
    CHECK(renderer::texture_format_for(CookedFormat::Astc4x4, true) == GpuFormat::Astc4x4Srgb);
    CHECK(renderer::texture_format_for(CookedFormat::Astc6x6, false) == GpuFormat::Astc6x6Unorm);
    CHECK(renderer::texture_format_for(CookedFormat::Astc6x6, true) == GpuFormat::Astc6x6Srgb);

    CHECK(std::strcmp(rhi::texture_format_name(GpuFormat::Bc7Srgb), "bc7-srgb") == 0);
    CHECK(std::strcmp(rhi::texture_format_name(GpuFormat::Bc5Unorm), "bc5-unorm") == 0);
    CHECK(std::strcmp(rhi::texture_format_name(GpuFormat::Astc6x6Srgb), "astc6x6-srgb") == 0);
}
