// whale_cine - packs an MJPEG/PNG frame sequence plus an optional WAV track into
// a WHLCINE1 cutscene, and reports what a container holds.
//
// Artists export a shot as numbered stills from their DCC or compositor, and a
// WAV from the audio pipeline; this tool stamps them into one file the runtime
// opens with no frame-sequence bookkeeping.
//
//   whale_cine pack --fps 24 --frames shot/*.png --audio shot.wav -o intro.whalecine
//   whale_cine pack --fps 24/1 --size 1280x720 --frames a.png b.png -o splash.whalecine
//   whale_cine info intro.whalecine
//   whale_cine verify intro.whalecine        # decodes every frame

#include "whale/asset/Cutscene.h"
#include "whale/asset/Image.h"
#include "whale/asset/Wav.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

void usage() {
    std::printf(
        "usage:\n"
        "  whale_cine info <file.whalecine>\n"
        "  whale_cine verify <file.whalecine>\n"
        "  whale_cine pack --fps N[/D] [--size WxH] [--audio file.wav] "
        "--frames <first> [more...] -o <out.whalecine>\n"
        "\n"
        "pack accepts frames in the order given. `--frames` takes every following argument\n"
        "that does not start with '-' so a shell glob expands naturally.\n");
}

[[nodiscard]] bool read_file(const fs::path& path, std::vector<whale::u8>& out, std::string& error) {
    std::error_code code;
    const auto size = fs::file_size(path, code);
    if (code) {
        error = "cannot stat '" + path.string() + "': " + code.message();
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "cannot open '" + path.string() + "'";
        return false;
    }
    out.resize(static_cast<whale::usize>(size));
    stream.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    if (!stream) {
        error = "cannot read '" + path.string() + "'";
        return false;
    }
    return true;
}

[[nodiscard]] bool parse_fps(const char* text, whale::u32& num, whale::u32& den) {
    const char* slash = std::strchr(text, '/');
    if (slash == nullptr) {
        num = static_cast<whale::u32>(std::strtoul(text, nullptr, 10));
        den = 1;
    } else {
        std::string first(text, slash);
        num = static_cast<whale::u32>(std::strtoul(first.c_str(), nullptr, 10));
        den = static_cast<whale::u32>(std::strtoul(slash + 1, nullptr, 10));
    }
    return num > 0 && den > 0;
}

[[nodiscard]] bool parse_size(const char* text, whale::u32& width, whale::u32& height) {
    const char* x = std::strchr(text, 'x');
    if (x == nullptr) {
        x = std::strchr(text, 'X');
    }
    if (x == nullptr) {
        return false;
    }
    width = static_cast<whale::u32>(std::strtoul(text, nullptr, 10));
    height = static_cast<whale::u32>(std::strtoul(x + 1, nullptr, 10));
    return width > 0 && height > 0;
}

int command_info(const char* path) {
    whale::asset::Cutscene cutscene;
    std::string error;
    if (!whale::asset::Cutscene::load_file(path, cutscene, &error)) {
        std::fprintf(stderr, "whale_cine: %s\n", error.c_str());
        return 1;
    }
    std::printf("%s\n", path);
    std::printf("  frames      %u\n", cutscene.frame_count());
    std::printf("  size        %ux%u\n", cutscene.width(), cutscene.height());
    std::printf("  fps         %.3f\n", static_cast<double>(cutscene.fps()));
    std::printf("  duration    %.3f s\n", cutscene.duration());
    std::printf("  container   %zu bytes\n", cutscene.bytes().size());
    if (!cutscene.audio_track().empty()) {
        whale::asset::WavPcm pcm;
        std::string audio_error;
        if (whale::asset::decode_wav(cutscene.audio_track(), pcm, &audio_error)) {
            std::printf("  audio       %u Hz, %u ch, %.3f s (%zu bytes)\n", pcm.sample_rate,
                        pcm.channels, pcm.seconds(), cutscene.audio_track().size());
        } else {
            std::printf("  audio       %zu bytes, UNDECODABLE: %s\n", cutscene.audio_track().size(),
                        audio_error.c_str());
            return 1;
        }
    } else {
        std::printf("  audio       none\n");
    }
    return 0;
}

int command_verify(const char* path) {
    whale::asset::Cutscene cutscene;
    std::string error;
    if (!whale::asset::Cutscene::load_file(path, cutscene, &error)) {
        std::fprintf(stderr, "whale_cine: %s\n", error.c_str());
        return 1;
    }
    int failures = 0;
    for (whale::u32 index = 0; index < cutscene.frame_count(); ++index) {
        whale::asset::Image image;
        if (!cutscene.decode_frame(index, image, &error)) {
            std::fprintf(stderr, "  frame %u: %s\n", index, error.c_str());
            ++failures;
            continue;
        }
        if (cutscene.width() != 0 && cutscene.height() != 0 &&
            (image.width != cutscene.width() || image.height != cutscene.height())) {
            std::fprintf(stderr, "  frame %u: %ux%u does not match the declared %ux%u\n", index,
                         image.width, image.height, cutscene.width(), cutscene.height());
            ++failures;
        }
    }
    if (failures != 0) {
        std::fprintf(stderr, "whale_cine: %d of %u frames failed\n", failures, cutscene.frame_count());
        return 1;
    }
    std::printf("ok: %u frame(s) decoded\n", cutscene.frame_count());
    return 0;
}

int command_pack(int argc, char** argv) {
    whale::asset::CutsceneSettings settings;
    std::vector<fs::path> frames;
    fs::path audio_path;
    fs::path output;

    for (int index = 2; index < argc; ++index) {
        const char* argument = argv[index];
        if (std::strcmp(argument, "--fps") == 0 && index + 1 < argc) {
            if (!parse_fps(argv[++index], settings.fps_num, settings.fps_den)) {
                std::fprintf(stderr, "whale_cine: --fps needs a positive rate\n");
                return 2;
            }
        } else if (std::strcmp(argument, "--size") == 0 && index + 1 < argc) {
            if (!parse_size(argv[++index], settings.width, settings.height)) {
                std::fprintf(stderr, "whale_cine: --size needs WxH\n");
                return 2;
            }
        } else if (std::strcmp(argument, "--audio") == 0 && index + 1 < argc) {
            audio_path = argv[++index];
        } else if (std::strcmp(argument, "-o") == 0 && index + 1 < argc) {
            output = argv[++index];
        } else if (std::strcmp(argument, "--frames") == 0) {
            while (index + 1 < argc && argv[index + 1][0] != '-') {
                frames.emplace_back(argv[++index]);
            }
        } else {
            std::fprintf(stderr, "whale_cine: unknown argument '%s'\n", argument);
            usage();
            return 2;
        }
    }
    if (frames.empty() || output.empty()) {
        usage();
        return 2;
    }
    if (settings.fps_num == 0) {
        std::fprintf(stderr, "whale_cine: --fps is required\n");
        return 2;
    }

    std::vector<std::vector<whale::u8>> encoded;
    encoded.reserve(frames.size());
    std::string error;
    for (const fs::path& path : frames) {
        std::vector<whale::u8> bytes;
        if (!read_file(path, bytes, error)) {
            std::fprintf(stderr, "whale_cine: %s\n", error.c_str());
            return 1;
        }
        if (settings.width == 0 || settings.height == 0) {
            whale::asset::Image probe;
            if (whale::asset::load_image_memory(bytes, probe, &error)) {
                settings.width = probe.width;
                settings.height = probe.height;
            } else {
                std::fprintf(stderr, "whale_cine: '%s': %s\n", path.string().c_str(), error.c_str());
                return 1;
            }
        }
        encoded.push_back(std::move(bytes));
    }

    std::vector<whale::u8> audio;
    if (!audio_path.empty()) {
        if (!read_file(audio_path, audio, error)) {
            std::fprintf(stderr, "whale_cine: %s\n", error.c_str());
            return 1;
        }
        whale::asset::WavPcm pcm;
        if (!whale::asset::decode_wav(audio, pcm, &error)) {
            std::fprintf(stderr, "whale_cine: '%s': %s\n", audio_path.string().c_str(), error.c_str());
            return 1;
        }
        std::printf("audio: %u Hz, %u ch, %.3f s\n", pcm.sample_rate, pcm.channels, pcm.seconds());
        settings.audio = audio;
    }

    std::vector<std::span<const whale::u8>> spans;
    spans.reserve(encoded.size());
    for (const std::vector<whale::u8>& frame : encoded) {
        spans.emplace_back(frame);
    }

    whale::asset::Cutscene cutscene;
    if (!whale::asset::Cutscene::build(spans, settings, cutscene, &error)) {
        std::fprintf(stderr, "whale_cine: %s\n", error.c_str());
        return 1;
    }
    if (!cutscene.write_file(output, &error)) {
        std::fprintf(stderr, "whale_cine: %s\n", error.c_str());
        return 1;
    }
    std::printf("wrote '%s': %u frame(s), %ux%u, %.3f fps, %.3f s\n", output.string().c_str(),
                cutscene.frame_count(), cutscene.width(), cutscene.height(),
                static_cast<double>(cutscene.fps()), cutscene.duration());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        usage();
        return 2;
    }
    const char* command = argv[1];
    if (std::strcmp(command, "info") == 0) {
        return command_info(argv[2]);
    }
    if (std::strcmp(command, "verify") == 0) {
        return command_verify(argv[2]);
    }
    if (std::strcmp(command, "pack") == 0) {
        return command_pack(argc, argv);
    }
    usage();
    return 2;
}
