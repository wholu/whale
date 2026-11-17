#pragma once

#include "whale/asset/Image.h"
#include "whale/core/Config.h"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// WHLCINE1 cutscene container.
//
// A cutscene is an ordered run of *encoded stills* (JPEG or PNG, decoded through
// stb_image) plus an optional WAV track. There is no inter-frame prediction, so
// a cutscene can start at any frame, a broken frame only loses that frame, and
// the runtime needs no codec library: the same decoder the asset pipeline uses
// for textures plays video.
//
// Why not real inter-frame video: an H.264/AV1 decoder is a multi-megabyte
// dependency with its own threading and error model, and a shipping build would
// have to carry it or re-encode every cutscene. MJPEG sequences at 24-30 fps are
// visually fine for a stylised game's intro and credits, are 2-3x the size of
// H.264, and cost nothing to integrate. A studio that needs better compression
// swaps the frame codec, not the container or the player.
//
// Layout (all little-endian):
//
//   header (64 bytes)
//     0  magic[8]        'WHLCINE1'
//     8  u16 major       = 1
//    10  u16 minor       = 0
//    12  u32 frame_count
//    16  u32 fps_num     frames per second numerator
//    20  u32 fps_den     denominator (never 0)
//    24  u32 width       declared frame width
//    28  u32 height      declared frame height
//    32  u32 flags       bit 0 = an audio track is present
//    36  u32 reserved    0
//    40  u64 index_offset
//    48  u64 audio_offset 0 when there is no track
//    56  u64 audio_size   0 when there is no track
//
//   frame payloads        back to back, no padding
//   frame index           frame_count x { u32 offset, u32 size }, absolute offsets
//   audio track           raw WAV file bytes
//
// The reader validates every offset and size against the file length before it
// reserves anything, so a crafted header cannot make the loader allocate a
// gigabyte for a two-byte file.

inline constexpr usize kCutsceneHeaderSize = 64;
inline constexpr u32 kCutsceneMaxFrames = 1u << 20;
inline constexpr u32 kCutsceneMaxDimension = 16384;
inline constexpr u32 kCutsceneMaxFrameBytes = 64u << 20;
inline constexpr u32 kCutsceneFlagAudio = 1u;
inline constexpr u32 kCutsceneMaxFpsNum = 1000;

struct CutsceneSettings {
    u32 width = 0;
    u32 height = 0;
    u32 fps_num = 24;
    u32 fps_den = 1;
    // Raw WAV bytes. Empty means "no audio track".
    std::span<const u8> audio{};
};

// One frame's location inside the loaded container.
struct CutsceneFrameRef {
    u64 offset = 0;
    u32 size = 0;
};

class Cutscene {
public:
    Cutscene() = default;

    // Packs encoded frames into a container. `frames` may mix JPEG and PNG; the
    // decoder sniffs each one. Width/height are authoring metadata (the player
    // scales to the window), and every frame is expected to decode to them.
    [[nodiscard]] static bool build(std::span<const std::span<const u8>> frames,
                                    const CutsceneSettings& settings, Cutscene& out,
                                    std::string* error = nullptr);

    [[nodiscard]] static bool load(std::span<const u8> bytes, Cutscene& out,
                                   std::string* error = nullptr);
    [[nodiscard]] static bool load_file(const std::filesystem::path& path, Cutscene& out,
                                        std::string* error = nullptr);

    [[nodiscard]] bool write_file(const std::filesystem::path& path, std::string* error = nullptr) const;

    [[nodiscard]] bool valid() const { return frame_count_ > 0 && !storage_.empty(); }
    [[nodiscard]] u32 frame_count() const { return frame_count_; }
    [[nodiscard]] u32 width() const { return width_; }
    [[nodiscard]] u32 height() const { return height_; }
    [[nodiscard]] f32 fps() const;
    // Seconds the whole sequence runs. Uses the frame count, not the last
    // timestamp, so a 24-frame 24 fps cutscene is exactly 1.0 s.
    [[nodiscard]] f64 duration() const;

    // Frame shown at `seconds`, clamped to the first and last frame. Negative
    // times map to frame 0 so a caller can seek without checking.
    [[nodiscard]] u32 frame_at(f64 seconds) const;
    // Presentation time of a frame, in seconds.
    [[nodiscard]] f64 frame_start(u32 index) const;

    [[nodiscard]] std::span<const u8> encoded_frame(u32 index) const;
    // Raw WAV bytes of the authored track; empty when the container has none.
    [[nodiscard]] std::span<const u8> audio_track() const;

    // Decodes one frame to tightly packed RGBA8.
    [[nodiscard]] bool decode_frame(u32 index, Image& out, std::string* error = nullptr) const;

    // Whole container bytes, for tests and for embedding in a save/pak.
    [[nodiscard]] std::span<const u8> bytes() const { return storage_; }

private:
    std::vector<u8> storage_;
    std::vector<CutsceneFrameRef> frames_;
    u32 frame_count_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
    u32 fps_num_ = 24;
    u32 fps_den_ = 1;
    u64 audio_offset_ = 0;
    u64 audio_size_ = 0;
};

} // namespace whale::asset
