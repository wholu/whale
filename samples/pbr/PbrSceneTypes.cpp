// The sample's shared scene helpers, moved verbatim out of samples/pbr/main.cpp by the
// module-layout split lane. The declarations live in PbrSceneTypes.h.

#include "PbrSceneTypes.h"

#include "whale/core/Config.h"
#include "whale/golden/Image.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Resources.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>

namespace whale::pbr_sample {





// Measures history bleed for the synthetic moving box: the box is the only strongly red
// content, so red pixels outside its current bounding box are trailing history. The sweep is
// horizontal, which makes the trail length measurable directly.


// Converts a bottom-up Vulkan capture into the canonical top-down RGBA8 image used
// by the PNG writer and the golden comparator.

// Name of one foot plant phase, used by the --anim-foot-trace log.
const char* foot_phase_name(whale::anim::FootPlantPhase phase) {
    switch (phase) {
    case whale::anim::FootPlantPhase::Unplanted:
        return "unplanted";
    case whale::anim::FootPlantPhase::Planted:
        return "planted";
    case whale::anim::FootPlantPhase::Replanted:
        return "replanted";
    }
    return "unknown";
}
AssetPaths resolve_paths(const char* executable) {
    const std::filesystem::path executable_directory = std::filesystem::path(executable).parent_path();
    AssetPaths paths;
    paths.directory = executable_directory / "assets";
    if (!std::filesystem::exists(paths.directory / "cube.gltf")) {
#if defined(WHALE_PBR_ASSET_DIR)
        paths.directory = WHALE_PBR_ASSET_DIR;
#endif
    }
    paths.gltf = paths.directory / "cube.gltf";
    paths.shaders = executable_directory / "shaders";
    return paths;
}
whale::golden::Image capture_to_image(std::span<const whale::u8> pixels, whale::u32 width,
                                    whale::u32 height, bool bgra) {
    whale::golden::Image image;
    image.width = width;
    image.height = height;
    image.rgba.resize(static_cast<whale::usize>(width) * height * 4);
    for (whale::u32 row = 0; row < height; ++row) {
        // The tonemap already writes display-oriented rows through its negative-height viewport;
        // the offscreen target and the swapchain share that orientation. Reversing rows here made
        // every --dump-frame image vertically mirrored relative to the window.
        for (whale::u32 x = 0; x < width; ++x) {
            const whale::usize source = (static_cast<whale::usize>(row) * width + x) * 4;
            const whale::usize destination = (static_cast<whale::usize>(row) * width + x) * 4;
            const whale::u8* texel = pixels.data() + source;
            image.rgba[destination + 0] = bgra ? texel[2] : texel[0];
            image.rgba[destination + 1] = texel[1];
            image.rgba[destination + 2] = bgra ? texel[0] : texel[2];
            image.rgba[destination + 3] = 255;
        }
    }
    return image;
}
bool is_bgra_format(whale::rhi::TextureFormat format) {
    return format == whale::rhi::TextureFormat::Bgra8Srgb ||
           format == whale::rhi::TextureFormat::Bgra8Unorm;
}
GhostMeasurement measure_ghost(const whale::golden::Image& image) {
    GhostMeasurement result;
    if (!image.valid()) {
        return result;
    }
    const auto is_red = [&image](whale::u32 x, whale::u32 y) {
        const whale::usize index = (static_cast<whale::usize>(y) * image.width + x) * 4;
        const whale::u32 r = image.rgba[index + 0];
        const whale::u32 g = image.rgba[index + 1];
        const whale::u32 b = image.rgba[index + 2];
        return r >= 90u && r >= 2u * g && r >= 2u * b;
    };
    whale::u32 min_x = image.width;
    whale::u32 max_x = 0;
    whale::u32 min_y = image.height;
    whale::u32 max_y = 0;
    for (whale::u32 y = 0; y < image.height; ++y) {
        for (whale::u32 x = 0; x < image.width; ++x) {
            if (!is_red(x, y)) {
                continue;
            }
            min_x = std::min(min_x, x);
            max_x = std::max(max_x, x);
            min_y = std::min(min_y, y);
            max_y = std::max(max_y, y);
        }
    }
    if (min_x > max_x || min_y > max_y) {
        return result;
    }
    result.valid = true;
    const whale::u32 area = (max_x - min_x + 1u) * (max_y - min_y + 1u);
    const whale::u32 margin = 2u;
    whale::u32 ghost = 0;
    whale::u32 longest = 0;
    for (whale::u32 y = min_y; y <= max_y; ++y) {
        whale::u32 run = 0;
        for (whale::u32 x = 0; x < image.width; ++x) {
            if (!is_red(x, y)) {
                run = 0;
                continue;
            }
            const bool inside = x + margin >= min_x && x <= max_x + margin;
            if (inside) {
                run = 0;
                continue;
            }
            ++ghost;
            run += 1u;
            longest = std::max(longest, run);
        }
    }
    result.object_pixels = area;
    result.ghost_pixels = ghost;
    result.trail_pixels = longest;
    result.ratio = area > 0 ? static_cast<whale::f32>(ghost) / static_cast<whale::f32>(area) : 0.0f;
    return result;
}
whale::f32 halton(whale::u32 index, whale::u32 base) {
    whale::f32 result = 0.0f;
    whale::f32 fraction = 1.0f / static_cast<whale::f32>(base);
    while (index > 0) {
        result += static_cast<whale::f32>(index % base) * fraction;
        index /= base;
        fraction /= static_cast<whale::f32>(base);
    }
    return result;
}
std::string read_environment(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) == 0 && value != nullptr) {
        std::string result(value);
        std::free(value);
        return result;
    }
    return {};
#else
    const char* value = std::getenv(name);
    return value != nullptr ? value : "";
#endif
}
} // namespace whale::pbr_sample

