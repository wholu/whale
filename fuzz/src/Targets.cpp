#include "whale/fuzz/Targets.h"

#include "whale/fuzz/RustSafetyTargets.h"
#include "whale/asset/Gltf.h"
#include "whale/input/ActionMap.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#if !defined(WHALE_FUZZ_HAVE_COOKED)
#define WHALE_FUZZ_HAVE_COOKED 0
#endif

#if !defined(WHALE_FUZZ_HAVE_IMAGE)
#define WHALE_FUZZ_HAVE_IMAGE 0
#endif

#if !defined(WHALE_FUZZ_HAVE_NET)
#define WHALE_FUZZ_HAVE_NET 0
#endif

#if !defined(WHALE_FUZZ_HAVE_GAME)
#define WHALE_FUZZ_HAVE_GAME 0
#endif

#if WHALE_FUZZ_HAVE_COOKED
#include "whale/asset/CookedMesh.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"
#include "whale/asset/Strata.h"
#include "whale/asset/StrataFormat.h"
#endif

#if WHALE_FUZZ_HAVE_IMAGE
#include "whale/asset/Image.h"
#endif

#if WHALE_FUZZ_HAVE_NET
#include "whale/net/NetConnection.h"
#include "whale/net/NetLoopback.h"
#include "whale/net/NetPacket.h"
#endif

#if WHALE_FUZZ_HAVE_GAME
#include "whale/game/SaveGame.h"
#endif

namespace whale::fuzz {
namespace {

constexpr u32 kGlbMagic = 0x46546C67u; // "glTF"
constexpr u32 kGlbJson = 0x4E4F534Au;  // "JSON"
constexpr u32 kGlbBin = 0x004E4942u;   // "BIN\0"
constexpr u32 kGlbVersion = 2u;

void append_u32(std::vector<u8>& output, u32 value) {
    output.push_back(static_cast<u8>(value));
    output.push_back(static_cast<u8>(value >> 8));
    output.push_back(static_cast<u8>(value >> 16));
    output.push_back(static_cast<u8>(value >> 24));
}

void append_u8(std::vector<u8>& output, u8 value) {
    output.push_back(value);
}

void append_f32(std::vector<u8>& output, f32 value) {
    append_u32(output, std::bit_cast<u32>(value));
}

void append_u16(std::vector<u8>& output, u16 value) {
    output.push_back(static_cast<u8>(value));
    output.push_back(static_cast<u8>(value >> 8));
}

void append_bytes(std::vector<u8>& output, std::span<const u8> bytes) {
    output.insert(output.end(), bytes.begin(), bytes.end());
}

u32 read_u32(std::span<const u8> bytes, usize offset) {
    if (offset + 4 > bytes.size()) {
        return 0;
    }
    return static_cast<u32>(bytes[offset]) | (static_cast<u32>(bytes[offset + 1]) << 8) |
           (static_cast<u32>(bytes[offset + 2]) << 16) | (static_cast<u32>(bytes[offset + 3]) << 24);
}

void write_u32_at(std::vector<u8>& bytes, usize offset, u32 value) {
    if (offset + 4 <= bytes.size()) {
        bytes[offset + 0] = static_cast<u8>(value);
        bytes[offset + 1] = static_cast<u8>(value >> 8);
        bytes[offset + 2] = static_cast<u8>(value >> 16);
        bytes[offset + 3] = static_cast<u8>(value >> 24);
    }
}

std::vector<u8> build_glb(std::string_view json, std::span<const u8> bin) {
    std::vector<u8> json_bytes(json.begin(), json.end());
    while ((json_bytes.size() % 4) != 0) {
        json_bytes.push_back(static_cast<u8>(' '));
    }
    std::vector<u8> bin_bytes(bin.begin(), bin.end());
    while ((bin_bytes.size() % 4) != 0) {
        bin_bytes.push_back(0);
    }

    const usize total = 12 + 8 + json_bytes.size() + (bin_bytes.empty() ? 0 : 8 + bin_bytes.size());
    if (total > 0xFFFFFFFFu) {
        throw std::runtime_error("generated glTF exceeds the GLB size limit");
    }

    std::vector<u8> output;
    output.reserve(total);
    append_u32(output, kGlbMagic);
    append_u32(output, kGlbVersion);
    append_u32(output, static_cast<u32>(total));
    append_u32(output, static_cast<u32>(json_bytes.size()));
    append_u32(output, kGlbJson);
    append_bytes(output, json_bytes);
    if (!bin_bytes.empty()) {
        append_u32(output, static_cast<u32>(bin_bytes.size()));
        append_u32(output, kGlbBin);
        append_bytes(output, bin_bytes);
    }
    return output;
}

bool contains_text(std::span<const u8> bytes, std::string_view needle) {
    return std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end()) != bytes.end();
}

std::vector<Site> glb_sites(std::span<const u8> bytes) {
    std::vector<Site> sites = header_sites(bytes.size(), 20);
    if (bytes.size() < 20) {
        return sites;
    }
    const u32 json_length = read_u32(bytes, 12);
    if (json_length > bytes.size() - 20) {
        return sites;
    }
    const std::span<const u8> json = bytes.subspan(20, json_length);
    constexpr std::array<std::string_view, 12> kKeys = {
        "\"count\"",    "\"byteLength\"", "\"byteOffset\"",    "\"componentType\"",
        "\"mode\"",     "\"material\"",   "\"indices\"",       "\"POSITION\"",
        "\"JOINTS_0\"", "\"WEIGHTS_0\"",  "\"interpolation\"", "\"path\"",
    };
    for (const std::string_view key : kKeys) {
        usize search_from = 0;
        while (search_from < json.size()) {
            const auto found = std::search(json.begin() + static_cast<isize>(search_from), json.end(),
                                           key.begin(), key.end());
            if (found == json.end()) {
                break;
            }
            usize position = static_cast<usize>(found - json.begin()) + key.size();
            while (position < json.size() && (json[position] == ' ' || json[position] == '\t' ||
                                              json[position] == '\n' || json[position] == '\r')) {
                ++position;
            }
            if (position < json.size() && json[position] == ':') {
                ++position;
                while (position < json.size() && (json[position] == ' ' || json[position] == '\t' ||
                                                  json[position] == '\n' || json[position] == '\r')) {
                    ++position;
                }
                if (position < json.size()) {
                    sites.push_back(Site{20 + position});
                }
            }
            search_from = static_cast<usize>(found - json.begin()) + key.size();
        }
    }

    const usize bin_header = 20 + ((static_cast<usize>(json_length) + 3u) & ~static_cast<usize>(3u));
    if (bin_header + 8 <= bytes.size()) {
        sites.push_back(Site{bin_header});
        sites.push_back(Site{bin_header + 4});
        sites.push_back(Site{bin_header + 8});
    }
    return sites;
}

std::vector<u8> make_static_glb() {
    constexpr std::string_view kJson =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"name":"triangle","primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],"materials":[{"name":"mat","pbrMetallicRoughness":{"baseColorFactor":[0.8,0.4,0.2,1.0],"metallicFactor":0.1,"roughnessFactor":0.7}}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36,"target":34962},{"buffer":0,"byteOffset":36,"byteLength":6,"target":34963}],"buffers":[{"byteLength":42}]})";

    std::vector<u8> bin;
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 1.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 1.0f);
    append_f32(bin, 0.0f);
    append_u16(bin, 0);
    append_u16(bin, 1);
    append_u16(bin, 2);
    return build_glb(kJson, bin);
}

std::vector<u8> make_skinned_glb() {
    constexpr std::string_view kJson =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1]}],"nodes":[{"mesh":0,"skin":0},{"name":"root","children":[2]},{"name":"bone","translation":[0,1,0]}],"meshes":[{"name":"skinned","primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2},"indices":4,"material":0}]}],"materials":[{"name":"skin","pbrMetallicRoughness":{"baseColorFactor":[0.2,0.6,0.9,1.0]}}],"skins":[{"joints":[1,2],"skeleton":1,"inverseBindMatrices":3}],"animations":[{"name":"idle_cycle","samplers":[{"input":5,"output":6,"interpolation":"LINEAR"}],"channels":[{"sampler":0,"target":{"node":2,"path":"translation"}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5121,"count":3,"type":"VEC4"},{"bufferView":2,"componentType":5126,"count":3,"type":"VEC4"},{"bufferView":3,"componentType":5126,"count":2,"type":"MAT4"},{"bufferView":4,"componentType":5123,"count":3,"type":"SCALAR"},{"bufferView":5,"componentType":5126,"count":2,"type":"SCALAR"},{"bufferView":6,"componentType":5126,"count":2,"type":"VEC3"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36,"target":34962},{"buffer":0,"byteOffset":36,"byteLength":12,"target":34962},{"buffer":0,"byteOffset":48,"byteLength":48,"target":34962},{"buffer":0,"byteOffset":96,"byteLength":128},{"buffer":0,"byteOffset":224,"byteLength":6,"target":34963},{"buffer":0,"byteOffset":232,"byteLength":8},{"buffer":0,"byteOffset":240,"byteLength":24}],"buffers":[{"byteLength":264}]})";

    std::vector<u8> bin;
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 1.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 1.0f);
    append_f32(bin, 0.0f);
    for (int vertex = 0; vertex < 3; ++vertex) {
        append_u8(bin, 0);
        append_u8(bin, 1);
        append_u8(bin, 0);
        append_u8(bin, 0);
    }
    for (int vertex = 0; vertex < 3; ++vertex) {
        append_f32(bin, vertex == 0 ? 0.5f : 1.0f);
        append_f32(bin, vertex == 0 ? 0.5f : 0.0f);
        append_f32(bin, 0.0f);
        append_f32(bin, 0.0f);
    }
    const f32 identity[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                              0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    for (const f32 value : identity) {
        append_f32(bin, value);
    }
    const f32 inverse_bone[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f,  0.0f, 0.0f,
                                  0.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f};
    for (const f32 value : inverse_bone) {
        append_f32(bin, value);
    }
    append_u16(bin, 0);
    append_u16(bin, 1);
    append_u16(bin, 2);
    append_u16(bin, 0);
    append_f32(bin, 0.0f);
    append_f32(bin, 1.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 1.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 0.0f);
    append_f32(bin, 2.0f);
    append_f32(bin, 0.0f);
    return build_glb(kJson, bin);
}

// Regression seeds for bugs fixed by SEC1. These are intentionally rejected
// by the hardened loaders; the fuzz driver checks the expected outcome.
std::vector<u8> make_cycle_glb() {
    constexpr std::string_view kJson =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"children":[1]},{"children":[0]}]})";
    return build_glb(kJson, std::span<const u8>{});
}

std::vector<u8> make_oob_accessor_glb() {
    constexpr std::string_view kJson =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],"buffers":[{"byteLength":36}]})";
    std::vector<u8> bin;
    for (int value = 0; value < 9; ++value) {
        append_f32(bin, static_cast<f32>(value));
    }
    return build_glb(kJson, bin);
}

#if WHALE_FUZZ_HAVE_IMAGE

constexpr u8 kPng1x1[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44,
    0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F,
    0x15, 0xC4, 0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60,
    0x60, 0x60, 0x60, 0x00, 0x00, 0x00, 0x05, 0x00, 0x01, 0xA5, 0xF6, 0x45, 0x40, 0x00, 0x00,
    0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
};

std::vector<u8> make_huge_dimension_png() {
    std::vector<u8> bytes(std::begin(kPng1x1), std::end(kPng1x1));
    if (bytes.size() >= 24) {
        bytes[16] = 0x00;
        bytes[17] = 0x00;
        bytes[18] = 0xFF;
        bytes[19] = 0xFF;
        bytes[20] = 0x00;
        bytes[21] = 0x00;
        bytes[22] = 0xFF;
        bytes[23] = 0xFF;
    }
    return bytes;
}

#endif

std::vector<u8> random_bytes(Rng& rng, usize size) {
    std::vector<u8> bytes(size);
    for (u8& value : bytes) {
        value = rng.byte();
    }
    return bytes;
}

std::vector<u8> random_scene(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 512);
    if (cap < 16) {
        return random_bytes(rng, cap);
    }
    std::vector<u8> bytes = random_bytes(rng, 16 + rng.below(static_cast<u32>(cap - 15)));
    if (rng.chance(3, 4)) {
        bytes[0] = 'E';
        bytes[1] = 'L';
        bytes[2] = 'N';
        bytes[3] = 'S';
        write_u32_at(bytes, 4, 1);
        constexpr u32 kCounts[] = {0, 1, 2, 3, 16, 64, 0xFFFFFu, 0x100000u, 0xFFFFFFFFu};
        write_u32_at(bytes, 8, kCounts[rng.below(static_cast<u32>(std::size(kCounts)))]);
        constexpr u32 kSections[] = {0, 1, 2, 4, 8, 0xFFFFu, 0xFFFFFFFFu};
        write_u32_at(bytes, 12, kSections[rng.below(static_cast<u32>(std::size(kSections)))]);
    }
    return bytes;
}

std::vector<u8> random_input(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 512);
    if (cap < 8) {
        return random_bytes(rng, cap);
    }
    std::vector<u8> bytes = random_bytes(rng, 8 + rng.below(static_cast<u32>(cap - 7)));
    if (rng.chance(3, 4)) {
        write_u32_at(bytes, 0, input::ActionMap::kMagic);
        bytes[4] = static_cast<u8>(input::ActionMap::kVersion);
        bytes[5] = static_cast<u8>(input::ActionMap::kVersion >> 8);
        constexpr u16 kCounts[] = {0, 1, 2, 4, 8, 0xFFFFu};
        const u16 count = kCounts[rng.below(static_cast<u32>(std::size(kCounts)))];
        bytes[6] = static_cast<u8>(count);
        bytes[7] = static_cast<u8>(count >> 8);
    }
    return bytes;
}

std::vector<u8> random_gltf(Rng& rng, usize max_size) {
    if (max_size < 32) {
        return random_bytes(rng, max_size);
    }
    if (rng.chance(1, 5)) {
        return random_bytes(rng, 1 + rng.below(static_cast<u32>(std::min<usize>(max_size, 256))));
    }
    constexpr std::string_view kJsonAlphabet = "{}[]\":,0123456789.eE+- truefalsnul";
    const usize json_length = 16 + rng.below(static_cast<u32>(std::min<usize>(max_size / 2, 512)));
    std::string json;
    json.reserve(json_length);
    for (usize index = 0; index < json_length; ++index) {
        json.push_back(kJsonAlphabet[rng.below(static_cast<u32>(kJsonAlphabet.size()))]);
    }
    std::vector<u8> bin = random_bytes(rng, rng.below(128));
    return build_glb(json, bin);
}

Outcome run_scene(std::span<const u8> bytes, const RunContext&, std::string* error) {
    Scene scene;
    if (!load_scene(scene, scene.components(), bytes)) {
        return Outcome::Rejected;
    }
    const std::vector<u8> saved = save_scene(scene, scene.components());
    if (saved.size() < 16) {
        *error = "scene was accepted but re-serialized to an empty image";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

Outcome run_input(std::span<const u8> bytes, const RunContext&, std::string* error) {
    input::ActionMap map;
    std::string parse_error;
    if (!map.deserialize(bytes, &parse_error)) {
        return Outcome::Rejected;
    }
    std::vector<u8> reencoded;
    if (!map.serialize(reencoded)) {
        *error = "binding map was accepted but failed to serialize";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

Outcome run_gltf(std::span<const u8> bytes, const RunContext&, std::string* error) {
    // cgltf can resolve external URIs relative to a base directory. Generated
    // seeds never contain one; reject mutated cases that invent the token so
    // the fuzzer cannot be steered into reading arbitrary local files.
    if (contains_text(bytes, "\"uri\"")) {
        return Outcome::Rejected;
    }

    asset::Model model;
    std::string parse_error;
    if (!asset::load_gltf_memory(bytes, model, &parse_error)) {
        return Outcome::Rejected;
    }
    if (!model.valid()) {
        *error = "glTF was accepted but produced an empty model";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

#if WHALE_FUZZ_HAVE_IMAGE
Outcome run_image(std::span<const u8> bytes, const RunContext&, std::string* error) {
    asset::Image image;
    std::string parse_error;
    if (!asset::load_image_memory(bytes, image, &parse_error)) {
        return Outcome::Rejected;
    }
    if (!image.valid()) {
        *error = "image was accepted but produced an empty pixel buffer";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

std::vector<u8> random_image(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 64u * 1024u);
    if (cap <= 24) {
        return random_bytes(rng, cap);
    }
    std::vector<u8> bytes = random_bytes(rng, 24 + rng.below(static_cast<u32>(cap - 23)));
    if (rng.chance(3, 4)) {
        constexpr u8 signature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
        std::memcpy(bytes.data(), signature, sizeof(signature));
    }
    return bytes;
}
#endif

Seed make_scene_nan_seed() {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity).name = "nan";
    scene.transforms().set_local(entity, Vec3{1.0f, 2.0f, 3.0f}, Quat::identity(),
                                 Vec3{1.0f, 1.0f, 1.0f});
    scene.transforms().resolve_all();

    Seed seed;
    seed.label = "reject-nan-transform";
    seed.bytes = save_scene(scene, scene.components());
    constexpr std::string_view kName = "TransformComponent";
    const auto found = std::search(seed.bytes.begin(), seed.bytes.end(), kName.begin(), kName.end());
    if (found == seed.bytes.end()) {
        throw std::runtime_error("failed to locate the transform section in the fuzz seed");
    }
    usize position = static_cast<usize>(found - seed.bytes.begin()) + kName.size();
    position += 4 + 4 + 4 + 4; // version, record count, serial, payload size
    if (position + 4 > seed.bytes.size()) {
        throw std::runtime_error("transform payload is missing from the fuzz seed");
    }
    write_u32_at(seed.bytes, position,
                 std::bit_cast<u32>(std::numeric_limits<f32>::quiet_NaN()));
    seed.sites = header_sites(seed.bytes.size(), 16);
    seed.expect_rejected = true;
    return seed;
}

Seed make_scene_seed(std::string label, bool nested) {
    Scene scene;
    const Entity root = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(root).name = "root";
    scene.registry().emplace<VisibleTag>(root);
    (void)scene.transforms().set_local(root, Vec3{1.0f, 2.0f, 3.0f}, Quat::identity(),
                                       Vec3{1.0f, 1.0f, 1.0f});
    if (nested) {
        const Entity child = scene.create_with_transform();
        const Entity grandchild = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(child).name = "child";
        scene.registry().emplace<NameComponent>(grandchild).name = "grandchild";
        (void)scene.transforms().set_local(child, Vec3{0.0f, 1.0f, 0.0f}, Quat::identity(),
                                           Vec3{0.5f, 0.5f, 0.5f});
        (void)scene.transforms().set_local(grandchild, Vec3{0.0f, 0.0f, 1.0f}, Quat::identity(),
                                           Vec3{1.0f, 1.0f, 1.0f});
        if (!scene.set_parent(child, root) || !scene.set_parent(grandchild, child)) {
            throw std::runtime_error("failed to build the nested scene fuzz seed");
        }
        scene.registry().emplace<RenderableComponent>(grandchild);
    }
    scene.transforms().resolve_all();

    Seed seed;
    seed.label = std::move(label);
    seed.bytes = save_scene(scene, scene.components());
    seed.sites = header_sites(seed.bytes.size(), 20);
    return seed;
}

Seed make_input_seed() {
    input::ActionMap map;
    map.install_defaults();
    input::ActionDef* custom = map.add_action("Custom", input::ActionKind::Axis1D);
    custom->deadzone = input::AxisDeadzone{0.1f, 0.9f, true};
    custom->smoothing_tau = 0.25f;
    custom->repeat = input::RepeatPolicy{true, 0.5f, 0.125f};
    custom->bind_key(input::Key::Q,
                     input::modifier_mask(input::ModifierAlt) | input::modifier_mask(input::ModifierShift));
    custom->bind(input::InputSource::gamepad_axis(input::GamepadAxis::LeftTrigger, -1.0f, 1),
                 input::modifier_mask(input::ModifierCtrl));
    custom->bind_chord({input::InputSource::key(input::Key::Q), input::InputSource::key(input::Key::W)},
                       input::modifier_mask(input::ModifierShift), 1, 0.5f);

    Seed seed;
    seed.label = "defaults";
    if (!map.serialize(seed.bytes)) {
        throw std::runtime_error("failed to serialize the input fuzz seed");
    }
    seed.sites = header_sites(seed.bytes.size(), 8);
    return seed;
}

Seed make_glb_seed(std::string label, std::vector<u8> bytes) {
    Seed seed;
    seed.label = std::move(label);
    seed.sites = glb_sites(bytes);
    seed.bytes = std::move(bytes);
    return seed;
}

#if WHALE_FUZZ_HAVE_COOKED

Outcome run_cooked_mesh(std::span<const u8> bytes, const RunContext&, std::string* error) {
    asset::CookedMesh mesh;
    std::string parse_error;
    if (!asset::parse_cooked_mesh(bytes, mesh, &parse_error)) {
        return Outcome::Rejected;
    }
    if (!mesh.valid()) {
        *error = "cooked mesh was accepted but is empty";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

Outcome run_cooked_manifest(std::span<const u8> bytes, const RunContext&, std::string* error) {
    asset::CookedManifest manifest;
    std::string parse_error;
    if (!asset::parse_manifest(bytes, manifest, &parse_error)) {
        return Outcome::Rejected;
    }
    if (manifest.assets.empty()) {
        *error = "cooked manifest was accepted with no assets";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

Seed make_cooked_mesh_seed() {
    asset::CookedMesh mesh;
    mesh.bounds_min = Vec3{0.0f, 0.0f, 0.0f};
    mesh.bounds_max = Vec3{1.0f, 1.0f, 0.0f};
    mesh.vertices.resize(3);
    mesh.vertices[0].position = Vec3{0.0f, 0.0f, 0.0f};
    mesh.vertices[1].position = Vec3{1.0f, 0.0f, 0.0f};
    mesh.vertices[2].position = Vec3{0.0f, 1.0f, 0.0f};
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.normal = Vec3{0.0f, 0.0f, 1.0f};
    }
    mesh.indices = {0, 1, 2};
    asset::CookedSubmesh submesh;
    submesh.index_count = 3;
    mesh.submeshes.push_back(submesh);

    Seed seed;
    seed.label = "triangle";
    seed.bytes = asset::encode_cooked_mesh(mesh);
    if (seed.bytes.empty()) {
        throw std::runtime_error("failed to encode the cooked mesh fuzz seed");
    }
    seed.sites = header_sites(seed.bytes.size(), 96);
    return seed;
}

Seed make_cooked_manifest_seed() {
    asset::CookedManifest manifest;
    manifest.package = "fuzz";
    manifest.platform = "windows";
    manifest.profile = "debug";
    manifest.cooker = "whale-fuzz";

    asset::ManifestAsset record;
    record.id = asset::make_asset_id("fuzz/triangle");
    record.name = "triangle";
    record.source = "triangle.gltf";
    record.source_size = 42;
    record.importer = "gltf";
    record.importer_version = 1;

    asset::ProductInfo product;
    product.kind = asset::ProductKind::Mesh;
    product.sub = 0;
    product.size = 160;
    product.path = "triangle.kmesh";
    record.products.push_back(product);
    manifest.assets.push_back(std::move(record));

    std::string error;
    Seed seed;
    seed.label = "single-mesh";
    seed.bytes = asset::encode_manifest(manifest, &error);
    if (seed.bytes.empty()) {
        throw std::runtime_error("failed to encode the cooked manifest fuzz seed: " + error);
    }
    seed.sites = header_sites(seed.bytes.size(), 32);
    return seed;
}

Seed make_bad_manifest_seed(std::string label, std::string product_path) {
    asset::CookedManifest manifest;
    manifest.package = "fuzz";
    manifest.platform = "windows";
    manifest.profile = "debug";
    manifest.cooker = "whale-fuzz";

    asset::ManifestAsset record;
    record.id = asset::make_asset_id("fuzz/bad-path");
    record.name = "bad-path";
    record.source = "triangle.gltf";
    record.source_size = 42;
    record.importer = "gltf";
    record.importer_version = 1;

    asset::ProductInfo product;
    product.kind = asset::ProductKind::Mesh;
    product.sub = 0;
    product.size = 160;
    product.path = std::move(product_path);
    record.products.push_back(std::move(product));
    manifest.assets.push_back(std::move(record));

    Seed seed;
    seed.label = std::move(label);
    seed.bytes = asset::encode_manifest_unchecked(manifest, nullptr);
    if (seed.bytes.empty()) {
        throw std::runtime_error("failed to encode a negative manifest fuzz seed");
    }
    seed.sites = header_sites(seed.bytes.size(), 32);
    seed.expect_rejected = true;
    return seed;
}

std::vector<u8> random_cooked_mesh(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 512);
    std::vector<u8> bytes = random_bytes(rng, std::min<usize>(cap, 160 + rng.below(160)));
    if (bytes.size() >= 160 && rng.chance(2, 3)) {
        bytes[0] = 'E';
        bytes[1] = 'L';
        bytes[2] = 'N';
        bytes[3] = 'M';
        bytes[4] = 1;
        bytes[5] = 0;
        write_u32_at(bytes, 8, 160);
    }
    return bytes;
}

std::vector<u8> random_cooked_manifest(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 512);
    std::vector<u8> bytes = random_bytes(rng, std::min<usize>(cap, 64 + rng.below(256)));
    constexpr char kMagic[8] = {'E', 'L', 'N', 'M', 'A', 'N', 'I', 'F'};
    if (bytes.size() >= 8 && rng.chance(2, 3)) {
        std::memcpy(bytes.data(), kMagic, sizeof(kMagic));
    }
    return bytes;
}

// ---------------------------------------------------------------------------
// Red-team targets. Every seed is built in memory with the engine's own
// encoders; the negative seeds are attacks that must be REJECTED cleanly, and
// a crash or an acceptance on any of them is a finding.

void redteam_write_u32(std::vector<u8>& bytes, usize offset, u32 value) {
    for (usize index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

void redteam_write_u64(std::vector<u8>& bytes, usize offset, u64 value) {
    for (usize index = 0; index < 8; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

// Recomputes the whole-image payload hash with the hash fields zeroed (the same
// way encode_strata does), so a patched field exercises the semantic checks
// behind the hash instead of failing it.
void refresh_strata_payload_hash(std::vector<u8>& bytes) {
    constexpr usize kHashOffset = 96;
    constexpr usize kHashSize = 16;
    if (bytes.size() < kHashOffset + kHashSize) {
        return;
    }
    std::memset(bytes.data() + kHashOffset, 0, kHashSize);
    const asset::Hash128 hash = asset::hash128(bytes);
    redteam_write_u64(bytes, kHashOffset, hash.hi);
    redteam_write_u64(bytes, kHashOffset + 8, hash.lo);
}

// StrataHeader field offsets (little-endian, 128-byte header).
constexpr usize kStrataFieldFlags = 12;
constexpr usize kStrataFieldClustersPerPage = 24;
constexpr usize kStrataFieldClusterOffset = 72;
constexpr usize kStrataFieldPageOffset = 80;
constexpr usize kStrataFieldFileSize = 112;
constexpr usize kStrataFieldGeometryOffset = 120;

// Builds one geometry-tiled grid product through the real cook path.
asset::StrataAsset make_redteam_strata_asset() {
    asset::CookedMesh mesh;
    constexpr u32 kResolution = 8;
    for (u32 y = 0; y <= kResolution; ++y) {
        for (u32 x = 0; x <= kResolution; ++x) {
            asset::MeshVertex vertex;
            vertex.position = {static_cast<f32>(x) / static_cast<f32>(kResolution),
                               static_cast<f32>(y) / static_cast<f32>(kResolution), 0.0f};
            vertex.normal = {0.0f, 0.0f, 1.0f};
            vertex.uv = {static_cast<f32>(x) / static_cast<f32>(kResolution),
                         static_cast<f32>(y) / static_cast<f32>(kResolution)};
            mesh.vertices.push_back(vertex);
        }
    }
    const u32 stride = kResolution + 1;
    for (u32 y = 0; y < kResolution; ++y) {
        for (u32 x = 0; x < kResolution; ++x) {
            const u32 v0 = y * stride + x;
            const u32 v1 = v0 + 1;
            const u32 v2 = v0 + stride;
            const u32 v3 = v2 + 1;
            mesh.indices.insert(mesh.indices.end(), {v0, v2, v1, v1, v2, v3});
        }
    }
    asset::CookedSubmesh submesh;
    submesh.index_count = static_cast<u32>(mesh.indices.size());
    mesh.submeshes.push_back(submesh);
    asset::CookedMeshLod lod;
    lod.vertex_count = static_cast<u32>(mesh.vertices.size());
    lod.index_count = static_cast<u32>(mesh.indices.size());
    lod.submesh_count = 1;
    lod.screen_size = 1.0f;
    lod.geometric_error = 0.0f;
    mesh.lods.push_back(lod);
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};

    asset::StrataAsset asset;
    std::string error;
    if (!asset::build_cluster_hierarchy(mesh, asset, {}, &error)) {
        throw std::runtime_error("red-team strata seed: build_cluster_hierarchy failed: " + error);
    }
    return asset;
}

Outcome run_strata(std::span<const u8> bytes, const RunContext&, std::string* error) {
    asset::StrataAsset asset;
    std::string parse_error;
    if (!asset::parse_strata(bytes, asset, &parse_error)) {
        *error = parse_error;
        return Outcome::Rejected;
    }
    if (!asset.valid() || asset.clusters.empty() || asset.pages.empty()) {
        *error = "strata product was accepted but is empty";
        return Outcome::HarnessError;
    }
    // Acceptance must be deterministic: re-encoding a parsed product has to
    // reproduce the input bytes (the cook format's core invariant).
    if (asset::encode_strata(asset) != std::vector<u8>(bytes.begin(), bytes.end())) {
        *error = "accepted strata product does not re-encode to its own bytes";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

std::vector<u8> random_strata(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 4096);
    std::vector<u8> bytes = random_bytes(rng, std::min<usize>(cap, 128 + rng.below(1024)));
    if (bytes.size() >= 128 && rng.chance(2, 3)) {
        redteam_write_u32(bytes, 0, 0x534E4C45u); // "WHALES"
        bytes[4] = 1;
        bytes[6] = 2;
        redteam_write_u32(bytes, 8, 128);
        redteam_write_u32(bytes, 112, static_cast<u32>(bytes.size()));
    }
    return bytes;
}

// A pak with two entries (one compressed) through the real writer.
Seed make_pak_seed() {
    asset::PakBuildEntry first;
    first.path = "products/triangle.kmesh";
    first.bytes.assign(1024, 0x5A);
    first.compress = true;
    asset::PakBuildEntry second;
    second.path = "products/manifest.whalebin";
    second.bytes = {'E', 'L', 'N', 'M', 'A', 'N', 'I', 'F', 1, 0, 0, 0, 0, 0, 0, 0};

    asset::PakBuildResult result;
    std::string error;
    const std::array<asset::PakBuildEntry, 2> entries = {first, second};
    result = asset::build_pak(entries, {}, &error);
    if (result.bytes.empty()) {
        throw std::runtime_error("red-team pak seed: build_pak failed: " + error);
    }
    Seed seed;
    seed.label = "two-entries";
    seed.bytes = std::move(result.bytes);
    seed.sites = header_sites(seed.bytes.size(), 112);
    return seed;
}

Outcome run_pak(std::span<const u8> bytes, const RunContext&, std::string* error) {
    asset::PakReader reader;
    std::string open_error;
    if (!reader.open(bytes, &open_error)) {
        *error = open_error;
        return Outcome::Rejected;
    }
    if (reader.entries().empty()) {
        *error = "pak was accepted with no entries";
        return Outcome::HarnessError;
    }
    // Contract: open() validates structure only; payload integrity is lazy.
    // verify() must flag every entry that cannot be read back, and must accept
    // a pak whose entries all read back byte-exactly.
    std::vector<u8> payload;
    bool readable = true;
    for (const asset::PakEntry& entry : reader.entries()) {
        if (!reader.read(entry, payload, &open_error)) {
            readable = false;
            break;
        }
    }
    std::string verify_error;
    const bool verified = reader.verify(&verify_error);
    if (verified && !readable) {
        *error = "pak verify() accepted an unreadable entry: " + verify_error;
        return Outcome::HarnessError;
    }
    if (!verified && readable) {
        *error = "pak verify() rejected a fully readable pak: " + verify_error;
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

std::vector<u8> random_pak(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 4096);
    std::vector<u8> bytes = random_bytes(rng, std::min<usize>(cap, 128 + rng.below(1024)));
    if (bytes.size() >= 112 && rng.chance(2, 3)) {
        constexpr u8 kMagic[8] = {'E', 'L', 'N', 'P', 'A', 'K', 0, 0};
        std::memcpy(bytes.data(), kMagic, sizeof(kMagic));
        bytes[8] = 1;
        bytes[10] = 1;
    }
    return bytes;
}

// Patches one 32/64-bit header field and refreshes the payload hash, so the
// parser's semantic checks (not the hash) decide the outcome.
bool patch_and_hash_u32(std::vector<u8>& bytes, usize offset, u32 value) {
    if (offset + 4u > bytes.size()) {
        return false;
    }
    redteam_write_u32(bytes, offset, value);
    refresh_strata_payload_hash(bytes);
    return true;
}

bool patch_and_hash_u64(std::vector<u8>& bytes, usize offset, u64 value) {
    if (offset + 8u > bytes.size()) {
        return false;
    }
    redteam_write_u64(bytes, offset, value);
    refresh_strata_payload_hash(bytes);
    return true;
}

Seed make_strata_seed(std::string label) {
    Seed seed;
    seed.label = std::move(label);
    asset::StrataAsset asset = make_redteam_strata_asset();
    seed.bytes = asset::encode_strata(asset);
    if (seed.bytes.empty()) {
        throw std::runtime_error("failed to encode the strata fuzz seed");
    }
    seed.sites = header_sites(seed.bytes.size(), 128);
    return seed;
}

Target make_strata_target() {
    Target target;
    target.name = "strata";
    target.description = "WHALES .kstrata header, sections, pages, geometry blobs";
    target.max_input = 1024u * 1024u;
    target.seeds.push_back(make_strata_seed("grid-geometry"));

    // Negative seeds: attacks the parser must reject without crashing. Each
    // one patches one header field and refreshes the payload hash so the
    // semantic checks (not the hash) decide.
    {
        const std::vector<u8> base = target.seeds.front().bytes;

        // The geometry-blob OOB read class: a directory whose blob is smaller
        // than the 96-byte blob header that parse reads unconditionally.
        std::vector<u8> attack = base;
        const u64 geometry_offset = [&] {
            u64 value = 0;
            for (usize index = 0; index < 8; ++index) {
                value |= static_cast<u64>(attack[kStrataFieldGeometryOffset + index]) << (index * 8);
            }
            return value;
        }();
        // StrataGeometryPage is 80 bytes: data_offset is a u64 at +40, data_bytes a u32 at +48.
        const usize directory = static_cast<usize>(geometry_offset);
        if (attack.size() > directory + 56) {
            redteam_write_u64(attack, directory + 40, 0u); // data_offset
            redteam_write_u32(attack, directory + 48, 16u); // data_bytes: 16-aligned but < 96
            // Keep the page record consistent so the directory check decides.
            // StrataPage: geometry_offset is a u64 at +88, geometry_bytes a u32 at +96.
            const u64 page_record_base = [&] {
                u64 value = 0;
                for (usize index = 0; index < 8; ++index) {
                    value |= static_cast<u64>(attack[kStrataFieldPageOffset + index]) << (index * 8);
                }
                return value;
            }();
            const usize page_record = static_cast<usize>(page_record_base);
            if (attack.size() > page_record + 100) {
                redteam_write_u64(attack, page_record + 88, 0u);
                redteam_write_u32(attack, page_record + 96, 16u);
            }
            refresh_strata_payload_hash(attack);
            Seed seed;
            seed.label = "reject-short-geometry-blob";
            seed.bytes = std::move(attack);
            seed.sites = header_sites(seed.bytes.size(), 128);
            seed.expect_rejected = true;
            target.seeds.push_back(std::move(seed));
        }

        // Header arithmetic overflow: clusters_per_page near the u32 maximum
        // wraps the page-stride multiplication.
        attack = base;
        if (patch_and_hash_u32(attack, kStrataFieldClustersPerPage, 0x20000000u)) {
            Seed seed;
            seed.label = "reject-huge-clusters-per-page";
            seed.bytes = std::move(attack);
            seed.sites = header_sites(seed.bytes.size(), 128);
            seed.expect_rejected = true;
            target.seeds.push_back(std::move(seed));
        }

        // Section offset beyond the file with a plausible count.
        attack = base;
        if (patch_and_hash_u64(attack, kStrataFieldClusterOffset, 0xFFFFFFFFFFFFFF00ull)) {
            Seed seed;
            seed.label = "reject-cluster-offset-overflow";
            seed.bytes = std::move(attack);
            seed.sites = header_sites(seed.bytes.size(), 128);
            seed.expect_rejected = true;
            target.seeds.push_back(std::move(seed));
        }

        // file_size mismatch.
        attack = base;
        if (patch_and_hash_u64(attack, kStrataFieldFileSize, 0x7FFFFFFFu)) {
            Seed seed;
            seed.label = "reject-file-size-mismatch";
            seed.bytes = std::move(attack);
            seed.sites = header_sites(seed.bytes.size(), 128);
            seed.expect_rejected = true;
            target.seeds.push_back(std::move(seed));
        }

        // Unknown header flag bits.
        attack = base;
        if (patch_and_hash_u32(attack, kStrataFieldFlags, 0xFFFFFFFCu)) {
            Seed seed;
            seed.label = "reject-unknown-flags";
            seed.bytes = std::move(attack);
            seed.sites = header_sites(seed.bytes.size(), 128);
            seed.expect_rejected = true;
            target.seeds.push_back(std::move(seed));
        }
    }

    target.run = run_strata;
    target.random_case = random_strata;
    return target;
}

Target make_pak_target() {
    Target target;
    target.name = "pak";
    target.description = "WHLPAK header, index, string table, entry bounds";
    target.max_input = 1024u * 1024u;
    target.seeds.push_back(make_pak_seed());
    target.run = run_pak;
    target.random_case = random_pak;
    return target;
}

#endif // WHALE_FUZZ_HAVE_COOKED

#if WHALE_FUZZ_HAVE_GAME

Outcome run_save(std::span<const u8> bytes, const RunContext&, std::string* error) {
    game::SaveGame save;
    std::string parse_error;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!save.load_text(text, &parse_error)) {
        *error = parse_error;
        return Outcome::Rejected;
    }
    return Outcome::Accepted;
}

Seed make_save_seed(std::string label, const game::SaveGame& state) {
    Seed seed;
    seed.label = std::move(label);
    const std::string text = state.to_json();
    seed.bytes.assign(text.begin(), text.end());
    seed.sites = header_sites(seed.bytes.size(), 96);
    return seed;
}

std::vector<u8> random_save(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 4096);
    std::vector<u8> bytes = random_bytes(rng, std::min<usize>(cap, 32 + rng.below(512)));
    if (bytes.size() >= 2 && rng.chance(1, 2)) {
        bytes[0] = '{';
    }
    return bytes;
}

Target make_save_target() {
    Target target;
    target.name = "save";
    target.description = "save JSON: version, checksum, migration, u64 fields";
    target.max_input = 64u * 1024u;

    game::SaveGame current;
    current.tick_count = 9007199254740993ull; // 2^53 + 1: the f64-precision attack
    current.world_seed = std::numeric_limits<u64>::max();
    current.play_time_seconds = 1234567890.4; // the %.9g-representation attack
    current.checkpoint = "courtyard";
    target.seeds.push_back(make_save_seed("full-range-u64", current));

    game::SaveGame plain;
    plain.tick_count = 600;
    plain.world_seed = 42;
    target.seeds.push_back(make_save_seed("small-values", plain));

    // Attack: a document whose checksum was computed over a different
    // representation must be rejected, not accepted with a stale payload.
    {
        Seed seed = make_save_seed("reject-tampered-payload", plain);
        std::string text(seed.bytes.begin(), seed.bytes.end());
        const usize tick = text.find("\"tick_count\"");
        if (tick != std::string::npos && text.size() > tick + 20) {
            text[tick + 14] = '5';
            seed.bytes.assign(text.begin(), text.end());
            seed.expect_rejected = true;
        }
        target.seeds.push_back(std::move(seed));
    }

    target.run = run_save;
    target.random_case = random_save;
    return target;
}

#endif // WHALE_FUZZ_HAVE_GAME

#if WHALE_FUZZ_HAVE_NET

Outcome run_net_packet(std::span<const u8> bytes, const RunContext&, std::string* error) {
    net::PacketHeader header;
    std::span<const u8> payload;
    if (!net::decode_packet(bytes, header, payload, nullptr)) {
        return Outcome::Rejected;
    }
    if (header.magic != net::kNetMagic || header.reserved != 0u) {
        *error = "decode_packet accepted a packet with a broken invariant";
        return Outcome::HarnessError;
    }
    return Outcome::Accepted;
}

// A loopback pair with two live connections, reset periodically so per-case
// state cannot grow without bound (the receive deque is unbounded by design).
struct NetPairFixture {
    net::LoopbackNetwork network{7u};
    std::unique_ptr<net::LoopbackTransport> left;
    std::unique_ptr<net::LoopbackTransport> right;
    std::unique_ptr<net::NetConnection> left_channel;
    std::unique_ptr<net::NetConnection> right_channel;
    net::NetConnectionId left_id = net::kInvalidConnection;
    net::NetConnectionId right_id = net::kInvalidConnection;
    u64 cases = 0;

    void reset() {
        left_channel.reset();
        right_channel.reset();
        left.reset();
        right.reset();
        left = network.create_transport({});
        right = network.create_transport({});
        if (!right->listen(7777u)) {
            return;
        }
        left_id = left->connect(net::TransportAddress::loopback(7777u));
        if (left_id == net::kInvalidConnection) {
            return;
        }
        net::TransportEvent event;
        while (right->receive(event)) {
            if (event.type == net::TransportEventType::Connected) {
                right_id = event.connection;
            }
        }
        while (left->receive(event)) {
        }
        if (right_id == net::kInvalidConnection) {
            left_id = net::kInvalidConnection;
            return;
        }
        left_channel = std::make_unique<net::NetConnection>(*left, left_id, 0);
        right_channel = std::make_unique<net::NetConnection>(*right, right_id, 0);
        cases = 0;
    }

    void pump(u64 now_us) {
        left->poll(now_us);
        right->poll(now_us);
        net::TransportEvent event;
        while (left->receive(event)) {
            left_channel->handle_event(event, now_us);
        }
        while (right->receive(event)) {
            right_channel->handle_event(event, now_us);
        }
        left_channel->poll(now_us);
        right_channel->poll(now_us);
        net::NetMessage drained;
        while (right_channel->receive(drained)) {
        }
        while (left_channel->receive(drained)) {
        }
    }
};

Outcome run_net_reliable(std::span<const u8> bytes, const RunContext&, std::string* error) {
    static NetPairFixture fixture;
    if (fixture.left_channel == nullptr || fixture.right_channel == nullptr ||
        fixture.cases >= 512u) {
        fixture.reset();
        if (fixture.left_channel == nullptr || fixture.right_channel == nullptr) {
            *error = "net fixture could not create a loopback pair";
            return Outcome::HarnessError;
        }
    }
    ++fixture.cases;

    // 1. Feed the fuzzed datagram through the receiver: decode + handle paths.
    {
        net::TransportEvent message;
        message.type = net::TransportEventType::Message;
        message.connection = fixture.right_id;
        message.data.assign(bytes.begin(), bytes.end());
        fixture.right_channel->handle_event(message, fixture.cases * 1000u);
    }
    fixture.pump(fixture.cases * 1000u);

    // 2. Deterministic behavioral attack, run once: the reorder-buffer wedge.
    // Fill the receiver's in-order buffer with future sequences 2..513 while
    // sequence 1 is missing, then deliver 1. Dropping the incoming hole (the
    // old behavior) wedged the channel permanently: nothing after it could be
    // delivered and no retransmission could repair the gap. Evicting the
    // farthest-ahead entry recovers immediately.
    static bool wedge_verified = false;
    if (!wedge_verified && fixture.cases == 8u) {
        wedge_verified = true;
        net::LoopbackNetwork wedge_network(9u);
        std::unique_ptr<net::LoopbackTransport> wedge_left = wedge_network.create_transport({});
        std::unique_ptr<net::LoopbackTransport> wedge_right = wedge_network.create_transport({});
        const net::NetConnectionId wedge_id =
            wedge_right->listen(7778u) ? wedge_left->connect(net::TransportAddress::loopback(7778u))
                                       : net::kInvalidConnection;
        net::TransportEvent wedge_event;
        while (wedge_right->receive(wedge_event)) {
        }
        if (wedge_id != net::kInvalidConnection) {
            net::NetConnection receiver(*wedge_left, wedge_id, 0);
            const auto deliver_reliable = [&receiver, &wedge_id](u32 reliable_seq, u32 packet_seq,
                                                                 u64 now_us) {
                net::PacketHeader header;
                header.flags = static_cast<u16>(net::PacketFlag::Reliable);
                header.channel = static_cast<u8>(net::ChannelId::Reliable);
                header.sequence = packet_seq;
                header.reliable_seq = reliable_seq;
                const std::vector<u8> payload = {
                    static_cast<u8>(reliable_seq), static_cast<u8>(reliable_seq >> 8),
                    static_cast<u8>(reliable_seq >> 16), static_cast<u8>(reliable_seq >> 24)};
                net::TransportEvent message;
                message.type = net::TransportEventType::Message;
                message.connection = wedge_id;
                message.data = net::encode_packet(header, payload);
                receiver.handle_event(message, now_us);
            };
            // Buffer 512 future sequences: reliable_seq 2..513. Sequence 1 is the hole.
            for (u32 future = 2u; future <= net::kReliableBacklogLimit + 1u; ++future) {
                deliver_reliable(future, future, future * 1000u);
            }
            if (receiver.stats().reliable_messages_received != 0u) {
                *error = "future reliable sequences were delivered out of order";
                return Outcome::HarnessError;
            }
            // The missing hole arrives while the buffer is full.
            deliver_reliable(1u, 1u, 600'000u);
            // The evicted tail (513) retransmits.
            deliver_reliable(net::kReliableBacklogLimit + 1u, net::kReliableBacklogLimit + 1u,
                             700'000u);
            const u64 delivered = receiver.stats().reliable_messages_received;
            if (delivered != static_cast<u64>(net::kReliableBacklogLimit) + 1u) {
                *error = "reliable channel wedged: hole delivery stalled (" +
                         std::to_string(delivered) + " of " +
                         std::to_string(static_cast<u64>(net::kReliableBacklogLimit) + 1u) + ")";
                return Outcome::HarnessError;
            }
        }
    }
    return Outcome::Accepted;
}

std::vector<u8> random_net(Rng& rng, usize max_size) {
    const usize cap = std::min<usize>(max_size, 4096);
    std::vector<u8> bytes = random_bytes(rng, std::min<usize>(cap, 30 + rng.below(1200)));
    if (bytes.size() >= 30 && rng.chance(2, 3)) {
        bytes[0] = 'E';
        bytes[1] = 'L';
        bytes[2] = 'N';
        bytes[3] = 'P';
        bytes[4] = 1;
        bytes[5] = 0;
    }
    return bytes;
}

Target make_net_packet_target() {
    Target target;
    target.name = "net-packet";
    target.description = "WHALEP packet header decode: bounds, flags, channels";
    target.max_input = 64u * 1024u;
    {
        Seed seed;
        seed.label = "minimal-unreliable";
        net::PacketHeader header;
        seed.bytes = net::encode_packet(header, {});
        seed.sites = header_sites(seed.bytes.size(), 30);
        target.seeds.push_back(std::move(seed));
    }
    {
        Seed seed;
        seed.label = "reject-bad-magic";
        net::PacketHeader header;
        seed.bytes = net::encode_packet(header, {});
        seed.bytes[0] = 'X';
        seed.sites = header_sites(seed.bytes.size(), 30);
        seed.expect_rejected = true;
        target.seeds.push_back(std::move(seed));
    }
    target.run = run_net_packet;
    target.random_case = random_net;
    return target;
}

Target make_net_reliable_target() {
    Target target;
    target.name = "net-reliable";
    target.description = "reliable channel under fuzzed datagrams plus the reorder-wedge attack";
    target.max_input = 64u * 1024u;
    {
        Seed seed;
        seed.label = "probe";
        net::PacketHeader header;
        const std::vector<u8> payload = {'a', 'b', 'c'};
        seed.bytes = net::encode_packet(header, payload);
        seed.sites = header_sites(seed.bytes.size(), 30);
        target.seeds.push_back(std::move(seed));
    }
    target.run = run_net_reliable;
    target.random_case = random_net;
    return target;
}

#endif // WHALE_FUZZ_HAVE_NET

Target make_scene_target() {
    Target target;
    target.name = "scene";
    target.description = "WHALES scene binary: header, hierarchy, component payloads";
    target.max_input = 64u * 1024u;
    target.seeds.push_back(make_scene_seed("minimal", false));
    target.seeds.push_back(make_scene_seed("nested", true));
    target.seeds.push_back(make_scene_nan_seed());
    target.run = run_scene;
    target.random_case = random_scene;
    return target;
}

Target make_input_target() {
    Target target;
    target.name = "input";
    target.description = "versioned action-map binding blob (magic, actions, sources, chords)";
    target.max_input = 64u * 1024u;
    target.seeds.push_back(make_input_seed());
    target.run = run_input;
    target.random_case = random_input;
    return target;
}

Target make_gltf_target() {
    Target target;
    target.name = "gltf";
    target.description = "GLB glTF 2.0 JSON + BIN through asset::load_gltf";
    target.max_input = 1024u * 1024u;
    target.seeds.push_back(make_glb_seed("static-triangle", make_static_glb()));
    target.seeds.push_back(make_glb_seed("skinned-animation", make_skinned_glb()));
    target.seeds.push_back(make_glb_seed("reject-node-cycle", make_cycle_glb()));
    target.seeds.back().expect_rejected = true;
    target.seeds.push_back(make_glb_seed("reject-oob-accessor", make_oob_accessor_glb()));
    target.seeds.back().expect_rejected = true;
    target.run = run_gltf;
    target.random_case = random_gltf;
    return target;
}

} // namespace

std::vector<Target> make_targets() {
    std::vector<Target> targets;
    targets.push_back(make_scene_target());
    targets.push_back(make_input_target());
    targets.push_back(make_gltf_target());

    // The Rust safety leaf reports its own availability: without the staticlib
    // this appends nothing, so the OFF build keeps the same target set.
    for (Target& target : make_rust_safety_targets()) {
        targets.push_back(std::move(target));
    }

#if WHALE_FUZZ_HAVE_IMAGE
    Target image;
    image.name = "image";
    image.description = "PNG/JPEG/BMP/GIF through asset::load_image_memory with decode budgets";
    image.max_input = 64u * 1024u;
    {
        Seed seed;
        seed.label = "png-1x1";
        seed.bytes.assign(std::begin(kPng1x1), std::end(kPng1x1));
        seed.sites = header_sites(seed.bytes.size(), 16);
        image.seeds.push_back(std::move(seed));
    }
    {
        Seed seed;
        seed.label = "reject-huge-dimensions";
        seed.bytes = make_huge_dimension_png();
        seed.sites = header_sites(seed.bytes.size(), 20);
        seed.expect_rejected = true;
        image.seeds.push_back(std::move(seed));
    }
    image.run = run_image;
    image.random_case = random_image;
    targets.push_back(std::move(image));
#else
    Target image;
    image.name = "image";
    image.description = "PNG/JPEG/BMP/GIF through asset::load_image_memory with decode budgets";
    image.available = false;
    image.unavailable_reason = "image decoder is not present in this checkout (engine/asset/include/whale/asset/Image.h)";
    targets.push_back(std::move(image));
#endif

#if WHALE_FUZZ_HAVE_COOKED
    Target cooked_mesh;
    cooked_mesh.name = "cooked-mesh";
    cooked_mesh.description = "WHALEM .kmesh header, sections, bounds, meshlets";
    cooked_mesh.max_input = 1024u * 1024u;
    cooked_mesh.seeds.push_back(make_cooked_mesh_seed());
    cooked_mesh.run = run_cooked_mesh;
    cooked_mesh.random_case = random_cooked_mesh;
    targets.push_back(std::move(cooked_mesh));

    Target cooked_manifest;
    cooked_manifest.name = "cooked-manifest";
    cooked_manifest.description = "WHLMANIF cooked asset manifest";
    cooked_manifest.max_input = 1024u * 1024u;
    cooked_manifest.seeds.push_back(make_cooked_manifest_seed());
    cooked_manifest.seeds.push_back(make_bad_manifest_seed("reject-traversal-path", "../escape.kmesh"));
    cooked_manifest.seeds.push_back(make_bad_manifest_seed("reject-absolute-path", "/etc/passwd"));
    cooked_manifest.seeds.push_back(make_bad_manifest_seed("reject-nul-path", std::string("bad\0path", 8)));
    cooked_manifest.run = run_cooked_manifest;
    cooked_manifest.random_case = random_cooked_manifest;
    targets.push_back(std::move(cooked_manifest));

    targets.push_back(make_strata_target());
    targets.push_back(make_pak_target());
#else
    Target cooked_mesh;
    cooked_mesh.name = "cooked-mesh";
    cooked_mesh.description = "WHALEM .kmesh header, sections, bounds, meshlets";
    cooked_mesh.available = false;
    cooked_mesh.unavailable_reason =
        "cooked mesh reader is not present in this checkout (engine/asset/include/whale/asset/CookedMesh.h)";
    targets.push_back(std::move(cooked_mesh));

    Target cooked_manifest;
    cooked_manifest.name = "cooked-manifest";
    cooked_manifest.description = "WHLMANIF cooked asset manifest";
    cooked_manifest.available = false;
    cooked_manifest.unavailable_reason =
        "cooked manifest reader is not present in this checkout (engine/asset/include/whale/asset/Manifest.h)";
    targets.push_back(std::move(cooked_manifest));
#endif

#if WHALE_FUZZ_HAVE_GAME
    targets.push_back(make_save_target());
#endif

#if WHALE_FUZZ_HAVE_NET
    targets.push_back(make_net_packet_target());
    targets.push_back(make_net_reliable_target());
#endif

    return targets;
}

const Target* find_target(const std::vector<Target>& targets, std::string_view name) {
    for (const Target& target : targets) {
        if (target.name == name) {
            return &target;
        }
    }
    return nullptr;
}

} // namespace whale::fuzz
