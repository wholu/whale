#include "bc7enc.h"
#include "whale/cooker/Cooker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>

#if defined(WHALE_COOK_HAVE_ASTC) && WHALE_COOK_HAVE_ASTC
#include <astcenc.h>
#endif

namespace whale::cooker {
namespace {

constexpr u32 kTextureCookerMaxDimension = 16384;
constexpr u32 kBlockSize = 4;

constexpr std::array<u16, 256> kSrgbToLinear = {
    0,     20,    40,    60,    80,    99,    119,   139,   159,   179,   199,   219,   241,   264,   288,
    313,   340,   367,   396,   427,   458,   491,   526,   562,   599,   637,   677,   718,   761,   805,
    851,   898,   947,   997,   1048,  1101,  1156,  1212,  1270,  1330,  1391,  1453,  1517,  1583,  1651,
    1720,  1790,  1863,  1937,  2013,  2090,  2170,  2250,  2333,  2418,  2504,  2592,  2681,  2773,  2866,
    2961,  3058,  3157,  3258,  3360,  3464,  3570,  3678,  3788,  3900,  4014,  4129,  4247,  4366,  4488,
    4611,  4736,  4864,  4993,  5124,  5257,  5392,  5530,  5669,  5810,  5953,  6099,  6246,  6395,  6547,
    6700,  6856,  7014,  7174,  7335,  7500,  7666,  7834,  8004,  8177,  8352,  8528,  8708,  8889,  9072,
    9258,  9445,  9635,  9828,  10022, 10219, 10417, 10619, 10822, 11028, 11235, 11446, 11658, 11873, 12090,
    12309, 12530, 12754, 12980, 13209, 13440, 13673, 13909, 14146, 14387, 14629, 14874, 15122, 15371, 15623,
    15878, 16135, 16394, 16656, 16920, 17187, 17456, 17727, 18001, 18277, 18556, 18837, 19121, 19407, 19696,
    19987, 20281, 20577, 20876, 21177, 21481, 21787, 22096, 22407, 22721, 23038, 23357, 23678, 24002, 24329,
    24658, 24990, 25325, 25662, 26001, 26344, 26688, 27036, 27386, 27739, 28094, 28452, 28813, 29176, 29542,
    29911, 30282, 30656, 31033, 31412, 31794, 32179, 32567, 32957, 33350, 33745, 34143, 34544, 34948, 35355,
    35764, 36176, 36591, 37008, 37429, 37852, 38278, 38706, 39138, 39572, 40009, 40449, 40891, 41337, 41785,
    42236, 42690, 43147, 43606, 44069, 44534, 45002, 45473, 45947, 46423, 46903, 47385, 47871, 48359, 48850,
    49344, 49841, 50341, 50844, 51349, 51858, 52369, 52884, 53401, 53921, 54445, 54971, 55500, 56032, 56567,
    57105, 57646, 58190, 58737, 59287, 59840, 60396, 60955, 61517, 62082, 62650, 63221, 63795, 64372, 64952,
    65535,
};

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] u8 linear_to_srgb(u32 value) {
    const auto found = std::lower_bound(kSrgbToLinear.begin(), kSrgbToLinear.end(),
                                        static_cast<u16>(std::min(value, 65535U)));
    if (found == kSrgbToLinear.begin()) {
        return 0;
    }
    if (found == kSrgbToLinear.end()) {
        return 255;
    }
    const auto previous = found - 1;
    const u32 high_distance = static_cast<u32>(*found) - value;
    const u32 low_distance = value - static_cast<u32>(*previous);
    return static_cast<u8>(high_distance < low_distance ? found - kSrgbToLinear.begin()
                                                        : previous - kSrgbToLinear.begin());
}

[[nodiscard]] u32 linear_channel(const u8* pixel, usize channel, bool srgb) {
    const u8 value = pixel[channel];
    return srgb ? kSrgbToLinear[value] : static_cast<u32>(value) * 257U;
}

[[nodiscard]] u8 encode_linear_channel(u32 linear, bool srgb) {
    if (srgb) {
        return linear_to_srgb(linear);
    }
    return static_cast<u8>((linear + 128U) / 257U);
}

[[nodiscard]] u8 encode_alpha(u32 linear) {
    return static_cast<u8>((linear + 128U) / 257U);
}

struct Bc7State {
    bc7enc_compress_block_params params{};

    Bc7State() {
        bc7enc_compress_block_init();
        bc7enc_compress_block_params_init(&params);
        // Fixed settings keep output independent of thread count. Capping the
        // partition search keeps large textures tractable while staying well
        // above the quality of a per-channel scalar quantizer.
        params.m_max_partitions = 16;
        params.m_uber_level = 0;
    }
};

[[nodiscard]] const Bc7State& bc7_state() {
    static const Bc7State state;
    return state;
}

[[nodiscard]] u8 bc4_interpolate(u8 high, u8 low, u32 index) {
    if (index == 0) {
        return high;
    }
    if (index == 1) {
        return low;
    }
    const u32 high_weight = 8U - index;
    const u32 low_weight = index - 1U;
    return static_cast<u8>((high_weight * high + low_weight * low + 3U) / 7U);
}

void encode_bc4_block(const std::array<u8, 16>& values, u8* out) {
    u8 high = values[0];
    u8 low = values[0];
    for (const u8 value : values) {
        high = std::max(high, value);
        low = std::min(low, value);
    }

    u64 indices = 0;
    for (u32 index = 0; index < 16; ++index) {
        u32 best = 0;
        u32 best_error = std::numeric_limits<u32>::max();
        for (u32 candidate = 0; candidate < 8; ++candidate) {
            const u8 decoded = bc4_interpolate(high, low, candidate);
            const u32 error =
                static_cast<u32>(std::abs(static_cast<int>(decoded) - static_cast<int>(values[index])));
            if (error < best_error) {
                best_error = error;
                best = candidate;
            }
        }
        indices |= static_cast<u64>(best) << (index * 3U);
    }

    out[0] = high;
    out[1] = low;
    for (u32 byte = 0; byte < 6; ++byte) {
        out[2 + byte] = static_cast<u8>((indices >> (byte * 8U)) & 0xFFU);
    }
}

void encode_bc5(const std::vector<u8>& pixels, u32 width, u32 height, std::vector<u8>& out) {
    const u32 blocks_x = (width + kBlockSize - 1) / kBlockSize;
    const u32 blocks_y = (height + kBlockSize - 1) / kBlockSize;
    out.assign(static_cast<usize>(blocks_x) * blocks_y * 16U, 0);

    std::array<u8, 16> red{};
    std::array<u8, 16> green{};
    for (u32 block_y = 0; block_y < blocks_y; ++block_y) {
        for (u32 block_x = 0; block_x < blocks_x; ++block_x) {
            for (u32 y = 0; y < kBlockSize; ++y) {
                const u32 source_y = std::min(block_y * kBlockSize + y, height - 1);
                for (u32 x = 0; x < kBlockSize; ++x) {
                    const u32 source_x = std::min(block_x * kBlockSize + x, width - 1);
                    const u8* pixel = pixels.data() + (static_cast<usize>(source_y) * width + source_x) * 4;
                    const u32 slot = y * kBlockSize + x;
                    red[slot] = pixel[0];
                    green[slot] = pixel[1];
                }
            }
            u8* destination = out.data() + (static_cast<usize>(block_y) * blocks_x + block_x) * 16U;
            encode_bc4_block(red, destination);
            encode_bc4_block(green, destination + 8);
        }
    }
}

void encode_bc7(const std::vector<u8>& pixels, u32 width, u32 height, std::vector<u8>& out) {
    const u32 blocks_x = (width + kBlockSize - 1) / kBlockSize;
    const u32 blocks_y = (height + kBlockSize - 1) / kBlockSize;
    out.assign(static_cast<usize>(blocks_x) * blocks_y * 16U, 0);

    const Bc7State& state = bc7_state();
    std::array<u8, 64> block{};
    for (u32 block_y = 0; block_y < blocks_y; ++block_y) {
        for (u32 block_x = 0; block_x < blocks_x; ++block_x) {
            for (u32 y = 0; y < kBlockSize; ++y) {
                const u32 source_y = std::min(block_y * kBlockSize + y, height - 1);
                for (u32 x = 0; x < kBlockSize; ++x) {
                    const u32 source_x = std::min(block_x * kBlockSize + x, width - 1);
                    const u8* pixel = pixels.data() + (static_cast<usize>(source_y) * width + source_x) * 4;
                    std::memcpy(block.data() + (y * kBlockSize + x) * 4, pixel, 4);
                }
            }
            u8* destination = out.data() + (static_cast<usize>(block_y) * blocks_x + block_x) * 16U;
            (void)bc7enc_compress_block(destination, block.data(), &state.params);
        }
    }
}

#if defined(WHALE_COOK_HAVE_ASTC) && WHALE_COOK_HAVE_ASTC
bool encode_astc(const std::vector<u8>& pixels, u32 width, u32 height, u32 block_width, u32 block_height,
                 bool srgb, bool normal_map, std::vector<u8>& out, std::string* error) {
    astcenc_config config{};
    unsigned int flags = 0;
    if (normal_map) {
        flags |= ASTCENC_FLG_MAP_NORMAL;
    }
    const astcenc_profile profile = srgb ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR;
    astcenc_error result =
        astcenc_config_init(profile, block_width, block_height, 1, ASTCENC_PRE_MEDIUM, flags, &config);
    if (result != ASTCENC_SUCCESS) {
        set_error(error, "astcenc config failed: " + std::string(astcenc_get_error_string(result)));
        return false;
    }

    astcenc_context* context = nullptr;
    result = astcenc_context_alloc(&config, 1, &context);
    if (result != ASTCENC_SUCCESS || context == nullptr) {
        set_error(error,
                  "astcenc context allocation failed: " + std::string(astcenc_get_error_string(result)));
        return false;
    }

    const u32 blocks_x = (width + block_width - 1) / block_width;
    const u32 blocks_y = (height + block_height - 1) / block_height;
    out.assign(static_cast<usize>(blocks_x) * blocks_y * 16U, 0);

    void* slice = const_cast<u8*>(pixels.data());
    astcenc_image image{};
    image.dim_x = width;
    image.dim_y = height;
    image.dim_z = 1;
    image.data_type = ASTCENC_TYPE_U8;
    image.data = &slice;
    const astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};

    result = astcenc_compress_image(context, &image, &swizzle, out.data(), out.size(), 0);
    astcenc_context_free(context);
    if (result != ASTCENC_SUCCESS) {
        set_error(error, "astcenc compression failed: " + std::string(astcenc_get_error_string(result)));
        return false;
    }
    return true;
}
#endif

[[nodiscard]] bool has_alpha(const asset::Image& image) {
    for (usize index = 3; index < image.pixels.size(); index += 4) {
        if (image.pixels[index] != 255) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] u8 normal_to_byte(f32 value) {
    const i32 encoded =
        static_cast<i32>(std::lround((std::clamp(value, -1.0f, 1.0f) * 0.5f + 0.5f) * 255.0f));
    return static_cast<u8>(std::clamp(encoded, 0, 255));
}

void normalize_normal_pixels(std::vector<u8>& pixels, usize count) {
    for (usize index = 0; index < count; ++index) {
        u8* pixel = pixels.data() + index * 4;
        f32 x = static_cast<f32>(pixel[0]) / 127.5f - 1.0f;
        f32 y = static_cast<f32>(pixel[1]) / 127.5f - 1.0f;
        f32 z = static_cast<f32>(pixel[2]) / 127.5f - 1.0f;
        const f32 length = std::sqrt(x * x + y * y + z * z);
        if (length > 1.0e-6f) {
            x /= length;
            y /= length;
            z /= length;
        } else {
            x = 0.0f;
            y = 0.0f;
            z = 1.0f;
        }
        pixel[0] = normal_to_byte(x);
        pixel[1] = normal_to_byte(y);
        pixel[2] = normal_to_byte(z);
        pixel[3] = 255;
    }
}

void prepare_level_zero(std::vector<u8>& pixels, usize count, asset::TextureAlphaMode alpha_mode,
                        u8 alpha_cutoff, bool normal_map) {
    if (normal_map) {
        normalize_normal_pixels(pixels, count);
        return;
    }
    if (alpha_mode == asset::TextureAlphaMode::Opaque) {
        for (usize index = 0; index < count; ++index) {
            pixels[index * 4 + 3] = 255;
        }
        return;
    }
    if (alpha_mode == asset::TextureAlphaMode::Mask) {
        for (usize index = 0; index < count; ++index) {
            u8& alpha = pixels[index * 4 + 3];
            alpha = alpha >= alpha_cutoff ? 255 : 0;
        }
    }
}

void filter_normal(const std::vector<u8>& source, u32 source_width, u32 source_height,
                   std::vector<u8>& destination, u32 width, u32 height) {
    destination.resize(static_cast<usize>(width) * height * 4);
    for (u32 y = 0; y < height; ++y) {
        const u32 source_y0 = y * source_height / height;
        const u32 source_y1 = std::max(source_y0 + 1U, (y + 1U) * source_height / height);
        for (u32 x = 0; x < width; ++x) {
            const u32 source_x0 = x * source_width / width;
            const u32 source_x1 = std::max(source_x0 + 1U, (x + 1U) * source_width / width);
            f64 sum_x = 0.0;
            f64 sum_y = 0.0;
            f64 sum_z = 0.0;
            u64 sample_count = 0;
            for (u32 source_y = source_y0; source_y < source_y1 && source_y < source_height; ++source_y) {
                for (u32 source_x = source_x0; source_x < source_x1 && source_x < source_width; ++source_x) {
                    const u8* pixel =
                        source.data() + (static_cast<usize>(source_y) * source_width + source_x) * 4;
                    sum_x += static_cast<f64>(pixel[0]) / 127.5 - 1.0;
                    sum_y += static_cast<f64>(pixel[1]) / 127.5 - 1.0;
                    sum_z += static_cast<f64>(pixel[2]) / 127.5 - 1.0;
                    ++sample_count;
                }
            }
            const f64 inverse = sample_count != 0 ? 1.0 / static_cast<f64>(sample_count) : 0.0;
            f32 x_value = static_cast<f32>(sum_x * inverse);
            f32 y_value = static_cast<f32>(sum_y * inverse);
            f32 z_value = static_cast<f32>(sum_z * inverse);
            const f32 length = std::sqrt(x_value * x_value + y_value * y_value + z_value * z_value);
            if (length > 1.0e-6f) {
                x_value /= length;
                y_value /= length;
                z_value /= length;
            } else {
                x_value = 0.0f;
                y_value = 0.0f;
                z_value = 1.0f;
            }
            u8* pixel = destination.data() + (static_cast<usize>(y) * width + x) * 4;
            pixel[0] = normal_to_byte(x_value);
            pixel[1] = normal_to_byte(y_value);
            pixel[2] = normal_to_byte(z_value);
            pixel[3] = 255;
        }
    }
}

void filter_color(const std::vector<u8>& source, u32 source_width, u32 source_height,
                  std::vector<u8>& destination, u32 width, u32 height, bool srgb,
                  asset::TextureAlphaMode alpha_mode, u8 alpha_cutoff) {
    destination.resize(static_cast<usize>(width) * height * 4);
    const bool weighted = alpha_mode == asset::TextureAlphaMode::Straight;

    for (u32 y = 0; y < height; ++y) {
        const u32 source_y0 = y * source_height / height;
        const u32 source_y1 = std::max(source_y0 + 1U, (y + 1U) * source_height / height);
        for (u32 x = 0; x < width; ++x) {
            const u32 source_x0 = x * source_width / width;
            const u32 source_x1 = std::max(source_x0 + 1U, (x + 1U) * source_width / width);
            u64 sum_r = 0;
            u64 sum_g = 0;
            u64 sum_b = 0;
            u64 sum_a = 0;
            u64 weight_sum = 0;
            u64 sample_count = 0;
            for (u32 source_y = source_y0; source_y < source_y1 && source_y < source_height; ++source_y) {
                for (u32 source_x = source_x0; source_x < source_x1 && source_x < source_width; ++source_x) {
                    const u8* pixel =
                        source.data() + (static_cast<usize>(source_y) * source_width + source_x) * 4;
                    const u32 alpha = static_cast<u32>(pixel[3]) * 257U;
                    const u32 red = linear_channel(pixel, 0, srgb);
                    const u32 green = linear_channel(pixel, 1, srgb);
                    const u32 blue = linear_channel(pixel, 2, srgb);
                    if (weighted) {
                        sum_r += static_cast<u64>(red) * alpha;
                        sum_g += static_cast<u64>(green) * alpha;
                        sum_b += static_cast<u64>(blue) * alpha;
                        weight_sum += alpha;
                    } else {
                        sum_r += red;
                        sum_g += green;
                        sum_b += blue;
                    }
                    sum_a += alpha;
                    ++sample_count;
                }
            }

            const u64 color_divisor = weighted ? weight_sum : sample_count;
            const u32 red = color_divisor != 0 ? static_cast<u32>(sum_r / color_divisor) : 0U;
            const u32 green = color_divisor != 0 ? static_cast<u32>(sum_g / color_divisor) : 0U;
            const u32 blue = color_divisor != 0 ? static_cast<u32>(sum_b / color_divisor) : 0U;
            u32 alpha = sample_count != 0 ? static_cast<u32>(sum_a / sample_count) : 0U;
            if (alpha_mode == asset::TextureAlphaMode::Opaque) {
                alpha = 65535U;
            } else if (alpha_mode == asset::TextureAlphaMode::Mask) {
                alpha = alpha >= static_cast<u32>(alpha_cutoff) * 257U ? 65535U : 0U;
            }

            u8* pixel = destination.data() + (static_cast<usize>(y) * width + x) * 4;
            pixel[0] = encode_linear_channel(red, srgb);
            pixel[1] = encode_linear_channel(green, srgb);
            pixel[2] = encode_linear_channel(blue, srgb);
            pixel[3] = encode_alpha(alpha);
        }
    }
}

[[nodiscard]] bool encode_mip(const std::vector<u8>& pixels, u32 width, u32 height,
                              asset::TextureFormat format, bool srgb, bool normal_map, std::vector<u8>& out,
                              std::string* error) {
    switch (format) {
    case asset::TextureFormat::Rgba8:
        out = pixels;
        return true;
    case asset::TextureFormat::Bc7:
        encode_bc7(pixels, width, height, out);
        return true;
    case asset::TextureFormat::Bc5:
        encode_bc5(pixels, width, height, out);
        return true;
    case asset::TextureFormat::Astc4x4:
    case asset::TextureFormat::Astc6x6: {
#if defined(WHALE_COOK_HAVE_ASTC) && WHALE_COOK_HAVE_ASTC
        const u32 block = format == asset::TextureFormat::Astc4x4 ? 4U : 6U;
        return encode_astc(pixels, width, height, block, block, srgb, normal_map, out, error);
#else
        (void)pixels;
        (void)width;
        (void)height;
        (void)srgb;
        (void)normal_map;
        (void)out;
        set_error(error, "ASTC cooking is not enabled in this build (configure with -DWHALE_BUILD_ASTC=ON)");
        return false;
#endif
    }
    }
    set_error(error, "unknown texture format");
    return false;
}

[[nodiscard]] std::string relative_path(const std::filesystem::path& path, const std::filesystem::path& root,
                                        std::string* error) {
    std::error_code code;
    const std::filesystem::path canonical_root = std::filesystem::weakly_canonical(root, code);
    if (code) {
        set_error(error, "failed to resolve source root: " + code.message());
        return {};
    }
    const std::filesystem::path canonical_path = std::filesystem::weakly_canonical(path, code);
    if (code) {
        set_error(error, "failed to resolve " + path.string() + ": " + code.message());
        return {};
    }
    const std::filesystem::path relative = canonical_path.lexically_relative(canonical_root);
    const auto first = relative.begin();
    if (relative.empty() || (first != relative.end() && *first == "..")) {
        set_error(error, path.string() + " is outside the source root");
        return {};
    }
    return relative.generic_string();
}

[[nodiscard]] bool read_source_bytes(const std::filesystem::path& path, std::vector<u8>& bytes,
                                     std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to size " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read " + path.string());
            return false;
        }
    }
    return true;
}

} // namespace

const char* texture_format_choice_name(TextureFormatChoice choice) {
    switch (choice) {
    case TextureFormatChoice::Auto:
        return "auto";
    case TextureFormatChoice::Rgba8:
        return "rgba8";
    case TextureFormatChoice::Bc7:
        return "bc7";
    case TextureFormatChoice::Bc5:
        return "bc5";
    case TextureFormatChoice::Astc4x4:
        return "astc4x4";
    case TextureFormatChoice::Astc6x6:
        return "astc6x6";
    }
    return "unknown";
}

const char* texture_alpha_choice_name(TextureAlphaChoice choice) {
    switch (choice) {
    case TextureAlphaChoice::Auto:
        return "auto";
    case TextureAlphaChoice::Opaque:
        return "opaque";
    case TextureAlphaChoice::Straight:
        return "straight";
    case TextureAlphaChoice::Premultiplied:
        return "premultiplied";
    case TextureAlphaChoice::Mask:
        return "mask";
    }
    return "unknown";
}

bool parse_texture_format_choice(std::string_view text, TextureFormatChoice& choice) {
    if (text == "auto") {
        choice = TextureFormatChoice::Auto;
    } else if (text == "rgba8") {
        choice = TextureFormatChoice::Rgba8;
    } else if (text == "bc7") {
        choice = TextureFormatChoice::Bc7;
    } else if (text == "bc5") {
        choice = TextureFormatChoice::Bc5;
    } else if (text == "astc4x4") {
        choice = TextureFormatChoice::Astc4x4;
    } else if (text == "astc6x6") {
        choice = TextureFormatChoice::Astc6x6;
    } else {
        return false;
    }
    return true;
}

bool parse_texture_alpha_choice(std::string_view text, TextureAlphaChoice& choice) {
    if (text == "auto") {
        choice = TextureAlphaChoice::Auto;
    } else if (text == "opaque") {
        choice = TextureAlphaChoice::Opaque;
    } else if (text == "straight") {
        choice = TextureAlphaChoice::Straight;
    } else if (text == "premultiplied") {
        choice = TextureAlphaChoice::Premultiplied;
    } else if (text == "mask") {
        choice = TextureAlphaChoice::Mask;
    } else {
        return false;
    }
    return true;
}

bool astc_encoder_available() {
#if defined(WHALE_COOK_HAVE_ASTC) && WHALE_COOK_HAVE_ASTC
    return true;
#else
    return false;
#endif
}

bool resolve_texture_format(TextureFormatChoice choice, bool normal_map, std::string_view platform,
                            asset::TextureFormat& format, std::string* error) {
    switch (choice) {
    case TextureFormatChoice::Auto:
        if (normal_map) {
            format = asset::TextureFormat::Bc5;
        } else if (platform == "android" || platform == "ios" || platform == "mobile") {
            format = asset::TextureFormat::Astc4x4;
        } else {
            format = asset::TextureFormat::Bc7;
        }
        break;
    case TextureFormatChoice::Rgba8:
        format = asset::TextureFormat::Rgba8;
        break;
    case TextureFormatChoice::Bc7:
        format = asset::TextureFormat::Bc7;
        break;
    case TextureFormatChoice::Bc5:
        format = asset::TextureFormat::Bc5;
        break;
    case TextureFormatChoice::Astc4x4:
        format = asset::TextureFormat::Astc4x4;
        break;
    case TextureFormatChoice::Astc6x6:
        format = asset::TextureFormat::Astc6x6;
        break;
    default:
        set_error(error, "unknown texture format choice");
        return false;
    }

    if ((format == asset::TextureFormat::Astc4x4 || format == asset::TextureFormat::Astc6x6) &&
        !astc_encoder_available()) {
        set_error(error, "ASTC cooking is not enabled in this build (configure with -DWHALE_BUILD_ASTC=ON)");
        return false;
    }
    return true;
}

bool cook_texture_from_image(const asset::Image& image, asset::TextureFormat format,
                             const TextureCookOptions& options, asset::CookedTexture& texture,
                             std::string* error) {
    texture = asset::CookedTexture{};

    if (!image.valid()) {
        set_error(error, "texture image is empty or malformed");
        return false;
    }
    if (image.width > kTextureCookerMaxDimension || image.height > kTextureCookerMaxDimension) {
        set_error(error, "texture dimensions exceed the cooker limit of " +
                             std::to_string(kTextureCookerMaxDimension));
        return false;
    }
    if (!asset::texture_format_is_valid(format)) {
        set_error(error, "unknown texture format");
        return false;
    }
    if ((format == asset::TextureFormat::Astc4x4 || format == asset::TextureFormat::Astc6x6) &&
        !astc_encoder_available()) {
        set_error(error, "ASTC cooking is not enabled in this build (configure with -DWHALE_BUILD_ASTC=ON)");
        return false;
    }

    asset::TextureAlphaMode alpha_mode = asset::TextureAlphaMode::Opaque;
    switch (options.alpha) {
    case TextureAlphaChoice::Auto:
        alpha_mode = has_alpha(image) ? asset::TextureAlphaMode::Straight : asset::TextureAlphaMode::Opaque;
        break;
    case TextureAlphaChoice::Opaque:
        alpha_mode = asset::TextureAlphaMode::Opaque;
        break;
    case TextureAlphaChoice::Straight:
        alpha_mode = asset::TextureAlphaMode::Straight;
        break;
    case TextureAlphaChoice::Premultiplied:
        alpha_mode = asset::TextureAlphaMode::Premultiplied;
        break;
    case TextureAlphaChoice::Mask:
        alpha_mode = asset::TextureAlphaMode::Mask;
        break;
    }
    if (options.normal_map) {
        // Normal maps are two-channel; alpha would only waste BC7 bits.
        alpha_mode = asset::TextureAlphaMode::Opaque;
    }

    const u32 full_mips = asset::texture_mip_count(image.width, image.height);
    u32 mip_count = options.mips == 0 ? full_mips : std::min(options.mips, full_mips);
    mip_count = std::max(1U, mip_count);

    u32 flags = 0;
    if (options.srgb) {
        flags |= asset::kTextureFlagSrgb;
    }
    if (options.normal_map) {
        flags |= asset::kTextureFlagNormalMap;
    }

    texture.flags = flags;
    texture.format = format;
    texture.width = image.width;
    texture.height = image.height;
    texture.layer_count = 1;
    texture.alpha_mode = alpha_mode;
    texture.alpha_cutoff = options.alpha_cutoff;

    std::vector<u8> pixels = image.pixels;
    prepare_level_zero(pixels, static_cast<usize>(image.width) * image.height, alpha_mode,
                       options.alpha_cutoff, options.normal_map);

    u32 width = image.width;
    u32 height = image.height;
    for (u32 level = 0; level < mip_count; ++level) {
        asset::CookedTextureMip mip;
        mip.width = width;
        mip.height = height;
        if (!encode_mip(pixels, width, height, format, options.srgb, options.normal_map, mip.bytes, error)) {
            return false;
        }
        texture.mips.push_back(std::move(mip));

        if (level + 1 >= mip_count) {
            break;
        }
        const u32 next_width = std::max(1U, width >> 1);
        const u32 next_height = std::max(1U, height >> 1);
        std::vector<u8> next;
        if (options.normal_map) {
            filter_normal(pixels, width, height, next, next_width, next_height);
        } else {
            filter_color(pixels, width, height, next, next_width, next_height, options.srgb, alpha_mode,
                         options.alpha_cutoff);
        }
        pixels = std::move(next);
        width = next_width;
        height = next_height;
    }
    return true;
}

bool cook_texture_source(const std::filesystem::path& source, const std::filesystem::path& source_root,
                         asset::TextureFormat format, const TextureCookOptions& options,
                         asset::CookedTexture& texture, std::vector<SourceFile>& dependencies,
                         std::string* error) {
    dependencies.clear();

    SourceFile file;
    file.path = relative_path(source, source_root, error);
    if (file.path.empty()) {
        return false;
    }
    std::vector<u8> bytes;
    if (!read_source_bytes(source, bytes, error)) {
        return false;
    }
    file.size = bytes.size();
    file.hash = asset::hash128(bytes);
    dependencies.push_back(file);

    asset::Image image;
    if (!asset::load_image(source, image, error)) {
        return false;
    }
    return cook_texture_from_image(image, format, options, texture, error);
}

} // namespace whale::cooker
