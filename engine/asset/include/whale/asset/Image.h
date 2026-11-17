#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// Decoded 8-bit RGBA image with tightly packed rows.
struct Image {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> pixels;

    [[nodiscard]] bool valid() const {
        return width != 0 && height != 0 && pixels.size() == static_cast<usize>(width) * height * 4;
    }
};

// Decode limits are checked against the image header before stb allocates the
// pixel buffer. The default budget is intentionally generous for authoring
// content but small enough that a crafted PNG cannot force a multi-gigabyte
// allocation. Only the listed container formats are accepted.
struct ImageLimits {
    u32 max_width = 16384;
    u32 max_height = 16384;
    u64 max_decoded_bytes = 256ull * 1024ull * 1024ull;
    u64 max_encoded_bytes = 64ull * 1024ull * 1024ull;
    bool allow_png = true;
    bool allow_jpeg = true;
    bool allow_bmp = true;
    bool allow_gif = true;
};

// Decodes PNG/JPEG/BMP/GIF through stb_image. Errors are reported through the
// optional message. Both entry points reject oversized headers, unsupported
// formats, and integer overflow before allocating decoded pixels.
bool load_image(const std::filesystem::path& path, Image& image, std::string* error = nullptr,
                const ImageLimits& limits = {});
bool load_image_memory(std::span<const u8> encoded, Image& image, std::string* error = nullptr,
                       const ImageLimits& limits = {});

// The dimensions read from an image's header, without decoding the pixels.
struct ImageSize {
    u32 width = 0;
    u32 height = 0;
};


// (An image-header probe that reads an image's size from
// header information without needing to load the entire image's pixel data",
// CL 60564804). A caller that needs the size to plan a layout, a budget or a
// thumbnail gets it without paying the decode or the pixel allocation.
//
// The probe runs the SAME validation as load_image_memory - allowed format,
// dimension limits, decoded byte budget - through one shared helper, so a caller
// that probes and then loads cannot be told the image fits and then be refused.
// A refused probe reports why through `error` and leaves `image_size` zeroed, so
// the caller cannot mistake a rejection for a 0x0 image.
bool probe_image_size(std::span<const u8> encoded, ImageSize& image_size,
                       std::string* error = nullptr, const ImageLimits& limits = {});
bool probe_image_size(const std::filesystem::path& path, ImageSize& image_size,
                       std::string* error = nullptr, const ImageLimits& limits = {});

} // namespace whale::asset
