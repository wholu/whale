// FormatMagic tests. These assert the properties that keep the registry honest and that a fresh magic
// cannot silently break: WHL prefix, valid width, global uniqueness including prefix overlap, and the
// little-endian u32 view. They are pure header checks, so they run on every platform, GPU or not.
//
// The historical bug this guards against: the scene writer wrote {'E','L','N','S'} as a character array
// while the reader compared against "WHALES", and no compiler or test noticed until every load_scene
// returned false. Everything below is deliberately run against the *values*, so a writer can no longer
// drift from the registry without a test failing.
//
// The framework has no INFO() macro, so a failing iteration prints its own context before the check:
// without a name in the output a uniqueness failure is just "something is wrong somewhere".

#include "whale/core/FormatMagic.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <string_view>

using namespace whale;

namespace {

constexpr bool starts_with_brand(const format::MagicEntry& entry) {
    for (usize index = 0; index < format::kBrandPrefix.size(); ++index) {
        if (entry.bytes[index] != format::kBrandPrefix[index]) {
            return false;
        }
    }
    return true;
}

void report(const format::MagicEntry& entry, const char* what) {
    std::printf("    magic '%s' (%u bytes): %s\n", std::string(entry.name).c_str(),
                static_cast<unsigned>(entry.size), what);
}

void report_pair(const format::MagicEntry& left, const format::MagicEntry& right, const char* what) {
    std::printf("    magic '%s' vs '%s': %s\n", std::string(left.name).c_str(),
                std::string(right.name).c_str(), what);
}

} // namespace

TEST_CASE(format_magic_binary_entries_are_well_formed) {
    REQUIRE(!format::kBinaryMagics.empty());
    for (const format::MagicEntry& entry : format::kBinaryMagics) {
        const bool width_ok = entry.size == 4 || entry.size == 8;
        if (!width_ok) {
            report(entry, "width is neither 4 nor 8");
        }
        CHECK(width_ok);

        bool tail_zero = true;
        for (usize index = entry.size; index < format::kMaxMagicBytes; ++index) {
            tail_zero = tail_zero && entry.bytes[index] == 0;
        }
        if (!tail_zero) {
            report(entry, "bytes past the used width are not zero");
        }
        CHECK(tail_zero);
        // The name part must be printable ASCII. Everything from the first non-printable byte on is
        // padding or a terminator - NUL for WHLPAK, CR/LF/0x1A for the sequence magic - and may be a
        // control byte. At minimum the three-byte brand prefix has to be readable text.
        usize name_bytes = entry.size;
        for (usize index = 0; index < entry.size; ++index) {
            const u8 byte = entry.bytes[index];
            if (byte < 0x20 || byte > 0x7E) {
                name_bytes = index;
                break;
            }
        }
        const bool printable = name_bytes >= format::kBrandPrefix.size();
        if (!printable) {
            report(entry, "the readable part of the magic is shorter than the brand prefix");
        }
        CHECK(printable);
        CHECK(!entry.name.empty());
    }
}

TEST_CASE(format_magic_binary_entries_carry_the_brand_prefix) {
    // Legacy entries are exempt by design (existing files keep loading); everything else must be WHL.
    for (const format::MagicEntry& entry : format::kBinaryMagics) {
        const bool branded = starts_with_brand(entry);
        const bool ok = entry.legacy ? !branded : branded;
        if (!ok) {
            report(entry, entry.legacy ? "a legacy magic unexpectedly carries the WHL prefix"
                                       : "a non-legacy magic lost the WHL prefix");
        }
        CHECK(ok);
    }
    // And the only legacy entry is the one named in the header, so nobody sneaks a second exception in.
    u32 legacy_count = 0;
    for (const format::MagicEntry& entry : format::kBinaryMagics) {
        legacy_count += entry.legacy ? 1u : 0u;
    }
    CHECK(legacy_count == 1);
}

TEST_CASE(format_magic_binary_entries_are_unique_including_prefixes) {
    // A four-byte magic must not be the prefix of an eight-byte one, or a loader accepting "the first
    // N bytes" would swallow a file of the wrong type (WHLP used to collide with the WHLPAK prefix).
    for (const format::MagicEntry& left : format::kBinaryMagics) {
        for (const format::MagicEntry& right : format::kBinaryMagics) {
            if (&left == &right) {
                continue;
            }
            const usize overlap = std::min<usize>(left.size, right.size);
            const bool identical =
                std::equal(left.bytes.begin(), left.bytes.begin() + overlap, right.bytes.begin());
            if (!identical) {
                continue;
            }
            // A same-width clash is always a bug. A four-byte magic that matches the first four bytes of
            // an eight-byte one is allowed only when the shorter entry names the longer one as its
            // prefix_peer, which keeps the relation explicit and reviewable.
            const bool same_width = left.size == right.size;
            // The loop visits both orders, so the relation may be declared from either side.
            const bool declared = (left.size < right.size && left.prefix_peer == right.name) ||
                                  (right.size < left.size && right.prefix_peer == left.name);
            if (!declared) {
                report_pair(left, right, same_width ? "two formats share one magic"
                                                    : "undeclared four-byte prefix overlap");
            }
            CHECK(declared || !identical);
        }
    }
}

TEST_CASE(format_magic_binary_entries_have_unique_names) {
    for (const format::MagicEntry& left : format::kBinaryMagics) {
        for (const format::MagicEntry& right : format::kBinaryMagics) {
            if (&left == &right) {
                continue;
            }
            if (left.name == right.name) {
                report_pair(left, right, "duplicate registry name");
            }
            CHECK(left.name != right.name);
        }
    }
}

TEST_CASE(format_magic_u32_view_matches_little_endian_bytes) {
    // {'W','H','L','M'} reads as 0x4D4C4857 in a little-endian file; magic_u32 must reproduce it byte
    // for byte, because the integer-typed headers store this value and compare it against the disk.
    CHECK(format::magic_u32(format::kCookedMesh) == 0x4D4C4857u);
    CHECK(format::magic_u32(format::kCookedTexture) == 0x544C4857u);
    CHECK(format::magic_u32(format::kStrata) == 0x414C4857u);
    CHECK(format::magic_u32(format::kVirtualTexture) == 0x564C4857u);
    CHECK(format::magic_u32(format::kEmitter) == 0x454C4857u);
    CHECK(format::magic_u32(format::kDelta) == 0x444C4857u);
    CHECK(format::magic_u32(format::kNavMesh) == 0x4E4C4857u);
    CHECK(format::magic_u32(format::kBehaviorTree) == 0x424C4857u);
    CHECK(format::magic_u32(format::kGlintCards) == 0x5344524Bu); // KRDS, legacy
    CHECK(format::magic_u32(format::kScene) == 0x534C4857u);
}

TEST_CASE(format_magic_registry_regressions) {
    // Named values that specific formats rely on. If any of these change the on-disk format changes and
    // every file in the wild stops loading, so they are asserted literally here.
    const std::array<u8, 8> pak = format::magic_bytes<8>(format::kPak);
    CHECK(std::string_view(reinterpret_cast<const char*>(pak.data()), 6) == "WHLPAK");
    CHECK(pak[6] == 0 && pak[7] == 0);

    const std::array<u8, 8> manifest = format::magic_bytes<8>(format::kManifest);
    CHECK(std::string_view(reinterpret_cast<const char*>(manifest.data()), 8) == "WHLMANIF");

    const std::array<u8, 8> thumbnail = format::magic_bytes<8>(format::kThumbnail);
    CHECK(std::string_view(reinterpret_cast<const char*>(thumbnail.data()), 7) == "WHLTHM1");
    CHECK(thumbnail[7] == 0);

    const std::array<u8, 8> sequence = format::magic_bytes<8>(format::kSequenceCooked);
    CHECK(std::string_view(reinterpret_cast<const char*>(sequence.data()), 5) == "WHLSQ");
    CHECK(sequence[5] == '\r' && sequence[6] == '\n' && sequence[7] == 0x1A);
}

TEST_CASE(format_magic_text_entries_are_unique) {
    REQUIRE(!format::kTextMagics.empty());
    // Indexed loops, not range-for: the range-for variable is a copy, so comparing the addresses of two
    // copies never identifies the same entry and every entry would "collide" with itself.
    for (usize left_index = 0; left_index < format::kTextMagics.size(); ++left_index) {
        const std::string_view left = format::kTextMagics[left_index];
        CHECK(!left.empty());
        bool lowercase = true;
        for (const char byte : left) {
            lowercase = lowercase && byte >= 'a' && byte <= 'z';
        }
        if (!lowercase) {
            std::printf("    text magic '%s' is not lowercase\n", std::string(left).c_str());
        }
        CHECK(lowercase);
        for (usize right_index = 0; right_index < format::kTextMagics.size(); ++right_index) {
            if (left_index == right_index) {
                continue;
            }
            const std::string_view right = format::kTextMagics[right_index];
            if (left == right) {
                std::printf("    duplicate text magic '%s'\n", std::string(left).c_str());
            }
            CHECK(left != right);
        }
    }
}