// Bakes a deterministic, MODELED HRIR dataset plus its manifest.
//

// Woodworth ITD / ILD / elevation-reflection model used by AudioHrtfIr). They
// are synthesized, not measured, and no third-party HRTF data (for example

//
// Usage: whale_hrir_bake [output_directory]
//        (default: assets/hrir/model_v1, relative to the current directory)
// The tool creates the directory and is idempotent: re-running it rewrites
// the same WAVs and manifest byte-for-byte.

#include "whale/audio/AudioHrirBake.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kSampleRate = 48000u;
constexpr u32 kIrFrames = 256u; // AudioHrtfIr::kIrFrames
constexpr f32 kPi = 3.14159265358979323846f;
constexpr const char* kModelDescription =
    "Whale modeled directional HRIR v1: Woodworth ITD + ILD + elevation early "
    "reflection, synthesized by AudioHrtfIr. Not measured, not individualised; "
    "no third-party HRTF data redistributed.";

struct DirectionSpec {
    i32 azimuth_deg = 0;
    i32 elevation_deg = 0;
};

std::string json_escape(const std::string& value) {
    std::string out;
    for (const char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20u) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += buffer;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

std::string file_name(const std::string& path) {
    return std::filesystem::path(path).filename().string();
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr, "usage: whale_hrir_bake [output_directory]\n");
        return 1;
    }
    const std::filesystem::path output =
        argc == 2 ? std::filesystem::path(argv[1]) : std::filesystem::path("assets/hrir/model_v1");

    std::error_code ec;
    std::filesystem::create_directories(output, ec);
    if (ec) {
        std::fprintf(stderr, "hrir_bake: cannot create %s: %s\n", output.string().c_str(),
                     ec.message().c_str());
        return 1;
    }

    // Full-circle azimuth grid in canonical [-180, 180] degrees. Iterating
    // 0..345 step 15 keeps the bake deterministic; canonicalizing avoids the
    // model's [-pi, pi] azimuth clamp silently folding 195..345 onto 180.
    std::vector<DirectionSpec> specs;
    for (const i32 elevation : {-30, 0, 30}) {
        for (i32 azimuth = 0; azimuth < 360; azimuth += 15) {
            specs.push_back({azimuth > 180 ? azimuth - 360 : azimuth, elevation});
        }
    }

    std::vector<std::pair<f32, f32>> directions;
    directions.reserve(specs.size());
    for (const DirectionSpec& spec : specs) {
        directions.emplace_back(static_cast<f32>(spec.azimuth_deg) * kPi / 180.0f,
                                static_cast<f32>(spec.elevation_deg) * kPi / 180.0f);
    }

    std::string error;
    const std::vector<whale::HrirDirection> entries =
        whale::bake_hrir_dataset(output, directions, kSampleRate, &error);
    if (entries.size() != directions.size()) {
        std::fprintf(stderr, "hrir_bake: %s\n",
                     error.empty() ? "bake_hrir_dataset failed" : error.c_str());
        return 1;
    }

    const std::filesystem::path manifest_path = output / "manifest.json";
    std::ofstream manifest(manifest_path, std::ios::binary | std::ios::trunc);
    if (!manifest.is_open()) {
        std::fprintf(stderr, "hrir_bake: cannot open %s for writing\n",
                     manifest_path.string().c_str());
        return 1;
    }

    manifest << "{\n"
             << "  \"version\": 1,\n"
             << "  \"provenance\": \"modeled\",\n"
             << "  \"model\": \"" << json_escape(kModelDescription) << "\",\n"
             << "  \"sample_rate_hz\": " << kSampleRate << ",\n"
             << "  \"ir_frames\": " << kIrFrames << ",\n"
             << "  \"directions\": [\n";
    for (usize index = 0; index < entries.size(); ++index) {
        const whale::HrirDirection& entry = entries[index];
        const DirectionSpec& spec = specs[index];
        manifest << "    {\n"
                 << "      \"azimuth_deg\": " << spec.azimuth_deg << ",\n"
                 << "      \"elevation_deg\": " << spec.elevation_deg << ",\n"
                 << "      \"files\": {\n"
                 << "        \"ll\": \"" << file_name(entry.ll) << "\",\n"
                 << "        \"lr\": \"" << file_name(entry.lr) << "\",\n"
                 << "        \"rl\": \"" << file_name(entry.rl) << "\",\n"
                 << "        \"rr\": \"" << file_name(entry.rr) << "\"\n"
                 << "      }\n"
                 << "    }" << (index + 1u < entries.size() ? "," : "") << "\n";
    }
    manifest << "  ]\n"
             << "}\n";
    manifest.close();
    if (!manifest.good()) {
        std::fprintf(stderr, "hrir_bake: short write to %s\n", manifest_path.string().c_str());
        return 1;
    }

    std::printf("hrir_bake: wrote %u modeled directions to %s\n",
                static_cast<unsigned>(entries.size()), output.string().c_str());
    return 0;
}
