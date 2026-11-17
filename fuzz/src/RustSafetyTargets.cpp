#include "whale/fuzz/RustSafetyTargets.h"

#include <array>
#include <cstring>
#include <span>
#include <string>
#include <utility>

// This unit is only meaningful when the Rust staticlib is linked in; the
// declarations below stay internal so the OFF build has no symbol dependency.
#if defined(WHALE_BUILD_RUST_SAFETY) && WHALE_BUILD_RUST_SAFETY
extern "C" {
#include "whale_safety_abi.h"
}
#define WHALE_FUZZ_RUST_COMPILED 1
#else
#define WHALE_FUZZ_RUST_COMPILED 0
#endif

namespace whale::fuzz {
namespace {

#if WHALE_FUZZ_RUST_COMPILED

// The auditor's FormatKind numbering (tools/rs/asset-audit/src/audit.rs), also
// mirrored in engine/safety/src/Safety.cpp.
constexpr u32 kFormatMesh = 0;
constexpr u32 kFormatTexture = 1;
constexpr u32 kFormatManifest = 2;
constexpr u32 kFormatPatch = 3;
constexpr u32 kFormatCount = 5;

// Container magics, verbatim from the Rust parsers (mesh.rs:16, texture.rs:15,
// manifest.rs:21, patch.rs:18, pak.rs:21). A seed keeps its magic so mutations
// land in the checksummed body rather than in the fast reject.
constexpr u32 kMeshMagic = 0x4D4C4857;     // "WHLM" little-endian
constexpr u32 kTextureMagic = 0x544C4857;  // "WHLT" little-endian

// Header sizes from common.rs: the Rust parser rejects a short file before
// touching any count, so seeds at least this long reach the real checks.
constexpr usize kMeshHeaderSize = 160;
constexpr usize kTextureHeaderSize = 128;
constexpr usize kManifestHeaderSize = 64;
constexpr usize kPatchHeaderSize = 64;
constexpr usize kPakHeaderSize = 112;

void append_u32_le(std::vector<u8>& output, u32 value) {
    output.push_back(static_cast<u8>(value));
    output.push_back(static_cast<u8>(value >> 8));
    output.push_back(static_cast<u8>(value >> 16));
    output.push_back(static_cast<u8>(value >> 24));
}

// Mutation sites: everything after the 8-byte magic. Mutating the magic only
// exercises the fast reject; the interesting code is behind the checksums.
std::vector<Site> body_sites(usize size) {
    std::vector<Site> sites;
    const usize start = size > 8 ? 8 : 0;
    for (usize offset = start; offset < size && offset < start + 48; ++offset) {
        sites.push_back(Site{offset});
    }
    return sites;
}

// One audit through the C ABI. Returns the Rust status code, or -3 when the
// report itself is inconsistent (a harness error, not a parser verdict).
i32 audit_once(std::span<const u8> bytes, u32 format, WhaleSafetyReport& report) {
    std::memset(&report, 0, sizeof(report));
    const u32 version = whale_safety_abi_version();
    const u32 report_size = whale_safety_report_size();
    const i32 status =
        whale_safety_audit_bytes(bytes.data(), bytes.size(), format, 0, &report);
    if (report.version != version || report.size != report_size) {
        return -3;
    }
    return status;
}

// A cooked container seed: correct magic, zeroed header fields, deterministic
// payload length. The parsers reject these cleanly (counts are zero), which is
// the interesting boundary: a rejection must stay a rejection, never a panic.
std::vector<u8> container_seed(u32 magic, usize header_size, usize payload) {
    std::vector<u8> bytes;
    bytes.reserve(header_size + payload);
    append_u32_le(bytes, magic);
    append_u32_le(bytes, 1); // version 1, the only version both sides know
    while (bytes.size() < header_size) {
        bytes.push_back(0);
    }
    for (usize index = 0; index < payload; ++index) {
        bytes.push_back(static_cast<u8>(index * 7 + 1));
    }
    return bytes;
}

Outcome run_bytes(std::span<const u8> bytes, const RunContext&, std::string* error) {
    // The report is caller-owned stack storage; the ABI contract says the Rust
    // side writes it exactly once per call.
    WhaleSafetyReport report{};
    for (u32 format = 0; format < kFormatCount; ++format) {
        const i32 status = audit_once(bytes, format, report);
        if (status == -3) {
            if (error != nullptr) {
                *error = "report layout drifted: version/size mismatch";
            }
            return Outcome::HarnessError;
        }
        if (status == 3) {
            // A panic was caught at the boundary. That is contained, but the
            // parser must never reach it on any input, so this is a finding.
            if (error != nullptr) {
                *error = "the Rust parser panicked inside catch_unwind";
            }
            return Outcome::HarnessError;
        }
        if (status < 0 || status > 2) {
            if (error != nullptr) {
                *error = "status outside {0,1,2}";
            }
            return Outcome::HarnessError;
        }
    }
    return Outcome::Accepted;
}

std::vector<u8> random_bytes(Rng& rng, usize max_input) {
    // Half the cases start from a real magic so the parser reaches its counted
    // sections; the other half are arbitrary bytes for the fast paths.
    const u32 format = rng.below(kFormatCount);
    std::vector<u8> bytes;
    const usize size = 16 + rng.below(static_cast<u32>(max_input - 16));
    bytes.resize(size);
    for (u8& value : bytes) {
        value = rng.byte();
    }
    if (rng.chance(1, 2)) {
        u32 magic = 0;
        usize header = 64;
        switch (format) {
        case kFormatMesh:
            magic = kMeshMagic;
            header = kMeshHeaderSize;
            break;
        case kFormatTexture:
            magic = kTextureMagic;
            header = kTextureHeaderSize;
            break;
        case kFormatManifest:
            std::memcpy(bytes.data(), "WHLMANIF", 8);
            header = kManifestHeaderSize;
            break;
        case kFormatPatch:
            std::memcpy(bytes.data(), "WHLPATCH", 8);
            header = kPatchHeaderSize;
            break;
        default:
            std::memcpy(bytes.data(), "WHLPAK\0\0", 8);
            header = kPakHeaderSize;
            break;
        }
        if (magic != 0 && bytes.size() >= 4) {
            bytes[0] = static_cast<u8>(magic);
            bytes[1] = static_cast<u8>(magic >> 8);
            bytes[2] = static_cast<u8>(magic >> 16);
            bytes[3] = static_cast<u8>(magic >> 24);
        }
        if (bytes.size() < header) {
            bytes.resize(header);
        }
    }
    return bytes;
}

// The pointer contract: every invalid argument combination is rejected with a
// negative status before any dereference, and no crash escapes.
Outcome run_pointer(std::span<const u8> bytes, const RunContext&, std::string* error) {
    WhaleSafetyReport report{};
    const auto check = [&](i32 status, i32 expected, std::string_view what) -> bool {
        if (status != expected) {
            if (error != nullptr) {
                *error = std::string(what) + ": expected " + std::to_string(expected) +
                         ", got " + std::to_string(status);
            }
            return false;
        }
        return true;
    };

    // Null output.
    if (!check(whale_safety_audit_bytes(bytes.data(), bytes.size(), 0, 0, nullptr), -1,
               "null report")) {
        return Outcome::HarnessError;
    }
    // Null input with nonzero length.
    if (!check(whale_safety_audit_bytes(nullptr, 1, 0, 0, &report), -2, "null input")) {
        return Outcome::HarnessError;
    }
    // Lengths above isize::MAX are rejected without reading.
    const usize oversized = static_cast<usize>(-1);
    if (!check(whale_safety_audit_bytes(bytes.data(), oversized, 0, 0, &report), -2,
               "oversized length")) {
        return Outcome::HarnessError;
    }
    // Empty input is legal: the parser answers "invalid", never a crash.
    const i32 empty = whale_safety_audit_bytes(nullptr, 0, 0, 0, &report);
    if (empty != 0 && empty != 1) {
        if (error != nullptr) {
            *error = "empty input must audit to a verdict";
        }
        return Outcome::HarnessError;
    }
    return Outcome::Rejected;
}

std::vector<u8> random_pointer(Rng& rng, usize max_input) {
    (void)max_input;
    std::vector<u8> bytes(1 + rng.below(64));
    for (u8& value : bytes) {
        value = rng.byte();
    }
    return bytes;
}

#endif // WHALE_FUZZ_RUST_COMPILED

} // namespace

bool rust_safety_available() {
#if WHALE_FUZZ_RUST_COMPILED
    return whale_safety_abi_version() != 0u && whale_safety_hello() == 0x454c4e52u;
#else
    return false;
#endif
}

std::vector<Target> make_rust_safety_targets() {
    std::vector<Target> targets;
#if WHALE_FUZZ_RUST_COMPILED
    {
        Target target;
        target.name = "rust-safety-bytes";
        target.description =
            "cooked-asset containers through whale_safety_audit_bytes: verdicts, never panics";
        target.max_input = 64u * 1024u;
        target.seeds.push_back(
            Seed{"mesh-header", container_seed(kMeshMagic, kMeshHeaderSize, 64), body_sites(kMeshHeaderSize + 64)});
        target.seeds.push_back(Seed{"texture-header",
                                    container_seed(kTextureMagic, kTextureHeaderSize, 32),
                                    body_sites(kTextureHeaderSize + 32)});
        target.seeds.push_back(
            Seed{"manifest-header", container_seed(0x46494E4Du, kManifestHeaderSize, 16),
                 body_sites(kManifestHeaderSize + 16)});
        target.seeds.push_back(
            Seed{"patch-header", container_seed(0x4843544Eu, kPatchHeaderSize, 16),
                 body_sites(kPatchHeaderSize + 16)});
        target.seeds.push_back(
            Seed{"pak-header", container_seed(0x4B415045u, kPakHeaderSize, 16),
                 body_sites(kPakHeaderSize + 16)});
        target.seeds.push_back(Seed{"no-magic", std::vector<u8>(64, 0xAB), body_sites(64)});
        target.seeds.push_back(Seed{"empty", {}, {}});
        target.run = run_bytes;
        target.random_case = random_bytes;
        targets.push_back(std::move(target));
    }
    {
        Target target;
        target.name = "rust-safety-pointer";
        target.description =
            "invalid FFI arguments through whale_safety_audit_bytes: rejected before dereference";
        target.max_input = 64u;
        target.seeds.push_back(Seed{"one-byte", std::vector<u8>{0x45}, body_sites(1)});
        // The pointer target always ends in the rejection outcome: it exists to
        // prove the invalid-argument paths answer, never that a buffer parses.
        target.seeds.back().expect_rejected = true;
        target.run = run_pointer;
        target.random_case = random_pointer;
        targets.push_back(std::move(target));
    }
#endif // WHALE_FUZZ_RUST_COMPILED
    return targets;
}

} // namespace whale::fuzz