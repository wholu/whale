#include "whale/asset/Image.h"

#include <cstring>
#include <fstream>
#include <limits>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] const char* decode_failure() {
    const char* reason = stbi_failure_reason();
    return reason != nullptr ? reason : "image decode failed";
}

enum class ImageFormat {
    Unknown,
    Png,
    Jpeg,
    Bmp,
    Gif,
};

[[nodiscard]] ImageFormat sniff_format(std::span<const u8> bytes) {
    constexpr u8 kPng[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (bytes.size() >= sizeof(kPng) && std::memcmp(bytes.data(), kPng, sizeof(kPng)) == 0) {
        return ImageFormat::Png;
    }
    if (bytes.size() >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF) {
        return ImageFormat::Jpeg;
    }
    if (bytes.size() >= 2 && bytes[0] == 'B' && bytes[1] == 'M') {
        return ImageFormat::Bmp;
    }
    if (bytes.size() >= 6 && std::memcmp(bytes.data(), "GIF87a", 6) == 0) {
        return ImageFormat::Gif;
    }
    if (bytes.size() >= 6 && std::memcmp(bytes.data(), "GIF89a", 6) == 0) {
        return ImageFormat::Gif;
    }
    return ImageFormat::Unknown;
}

[[nodiscard]] bool format_allowed(ImageFormat format, const ImageLimits& limits) {
    switch (format) {
    case ImageFormat::Png:
        return limits.allow_png;
    case ImageFormat::Jpeg:
        return limits.allow_jpeg;
    case ImageFormat::Bmp:
        return limits.allow_bmp;
    case ImageFormat::Gif:
        return limits.allow_gif;
    case ImageFormat::Unknown:
        return false;
    }
    return false;
}

[[nodiscard]] bool read_encoded_file(const std::filesystem::path& path, const ImageLimits& limits,
                                     std::vector<u8>& bytes, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open image " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size <= 0) {
        set_error(error, "image is empty");
        return false;
    }
    if (static_cast<u64>(size) > limits.max_encoded_bytes ||
        static_cast<u64>(size) > static_cast<u64>(std::numeric_limits<usize>::max())) {
        set_error(error, "encoded image exceeds the size budget");
        return false;
    }
    bytes.resize(static_cast<usize>(size));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!file) {
        set_error(error, "failed to read image " + path.string());
        return false;
    }
    return true;
}

// Shared header validation: allowed format, sane dimensions, and the size budgets.
// Both the decoder and the header-only probe run it, so the two entry points
// cannot disagree about whether an image is acceptable - a probe that says "fits"
// is followed by a load that accepts the same bytes.
[[nodiscard]] bool validate_header(std::span<const u8> encoded, const ImageLimits& limits,
                                  u32& width, u32& height, std::string* error) {
    const ImageFormat format = sniff_format(encoded);
    if (!format_allowed(format, limits)) {
        set_error(error, "unsupported or unapproved image format");
        return false;
    }

    int header_width = 0;
    int header_height = 0;
    int channels = 0;
    if (stbi_info_from_memory(encoded.data(), static_cast<int>(encoded.size()), &header_width,
                              &header_height, &channels) == 0) {
        set_error(error, decode_failure());
        return false;
    }
    if (header_width <= 0 || header_height <= 0) {
        set_error(error, "image header has invalid dimensions");
        return false;
    }
    if (static_cast<u64>(header_width) > limits.max_width ||
        static_cast<u64>(header_height) > limits.max_height) {
        set_error(error, "image dimensions exceed the configured limit");
        return false;
    }
    const u64 pixels = static_cast<u64>(header_width) * static_cast<u64>(header_height);
    if (pixels > limits.max_decoded_bytes / 4u) {
        set_error(error, "decoded image exceeds the byte budget");
        return false;
    }
    const u64 decoded_size = pixels * 4u;
    if (decoded_size > static_cast<u64>(std::numeric_limits<usize>::max())) {
        set_error(error, "decoded image size overflows the address space");
        return false;
    }

    width = static_cast<u32>(header_width);
    height = static_cast<u32>(header_height);
    return true;
}

[[nodiscard]] bool decode(std::span<const u8> encoded, Image& image, const ImageLimits& limits,
                          std::string* error) {
    if (encoded.empty()) {
        set_error(error, "encoded image is empty");
        return false;
    }
    if (static_cast<u64>(encoded.size()) > limits.max_encoded_bytes) {
        set_error(error, "encoded image exceeds the size budget");
        return false;
    }

    u32 header_width = 0;
    u32 header_height = 0;
    if (!validate_header(encoded, limits, header_width, header_height, error)) {
        return false;
    }
    const u64 decoded_size =
        static_cast<u64>(header_width) * static_cast<u64>(header_height) * 4u;

    int width = 0;
    int height = 0;
    int channels = 0;

    unsigned char* decoded = stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()),
                                                   &width, &height, &channels, 4);
    if (decoded == nullptr) {
        set_error(error, decode_failure());
        return false;
    }
    if (width <= 0 || height <= 0) {
        stbi_image_free(decoded);
        set_error(error, "stb_image returned an empty image");
        return false;
    }
    const u64 actual_size = static_cast<u64>(width) * static_cast<u64>(height) * 4u;
    if (actual_size != decoded_size) {
        stbi_image_free(decoded);
        set_error(error, "decoded image dimensions changed during decode");
        return false;
    }

    image.width = static_cast<u32>(width);
    image.height = static_cast<u32>(height);
    image.pixels.resize(static_cast<usize>(decoded_size));
    std::memcpy(image.pixels.data(), decoded, static_cast<usize>(decoded_size));
    stbi_image_free(decoded);
    return true;
}

} // namespace

bool probe_image_size(std::span<const u8> encoded, ImageSize& image_size, std::string* error,
                      const ImageLimits& limits) {
    image_size = ImageSize{};
    if (encoded.empty()) {
        set_error(error, "encoded image is empty");
        return false;
    }
    if (static_cast<u64>(encoded.size()) > limits.max_encoded_bytes) {
        set_error(error, "encoded image exceeds the size budget");
        return false;
    }
    // The header read is the only allocation-free step, so the probe answers in
    // constant memory and never touches the pixel buffer. A refusal leaves the
    // output zeroed, so a caller cannot read a rejection as a 0x0 image.
    u32 width = 0;
    u32 height = 0;
    if (!validate_header(encoded, limits, width, height, error)) {
        image_size = ImageSize{};
        return false;
    }
    image_size.width = width;
    image_size.height = height;
    return true;
}

bool probe_image_size(const std::filesystem::path& path, ImageSize& image_size, std::string* error,
                      const ImageLimits& limits) {
    image_size = ImageSize{};
    std::vector<u8> bytes;
    if (!read_encoded_file(path, limits, bytes, error)) {
        return false;
    }
    return probe_image_size(bytes, image_size, error, limits);
}

bool load_image(const std::filesystem::path& path, Image& image, std::string* error,
                const ImageLimits& limits) {
    image = Image{};
    std::vector<u8> bytes;
    if (!read_encoded_file(path, limits, bytes, error)) {
        return false;
    }
    return decode(bytes, image, limits, error);
}

bool load_image_memory(std::span<const u8> encoded, Image& image, std::string* error,
                       const ImageLimits& limits) {
    image = Image{};
    if (encoded.size() > static_cast<usize>(std::numeric_limits<int>::max())) {
        set_error(error, "encoded image is too large for the decoder");
        return false;
    }
    return decode(encoded, image, limits, error);
}

} // namespace whale::asset
