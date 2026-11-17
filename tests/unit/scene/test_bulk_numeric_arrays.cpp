#include "whale/scene/BinaryStream.h"
#include "whale/scene/Components.h"
#include "whale/scene/Entity.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"
#include "test_framework.h"

#include <array>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace whale;

namespace {

// Fixtures reused locally from tests/test_scene.cpp: the entity-valued LinkComponent
// exercises a non-numeric payload that must stay on the per-element path.
struct LinkComponent {
    Entity target = kInvalidEntity;
};

void save_link(const void* value, BinaryWriter& writer, const ComponentWriteContext& context) {
    const auto& link = *static_cast<const LinkComponent*>(value);
    writer.write_u32(link.target == kInvalidEntity ? kInvalidSerialEntity : context.to_serial(link.target));
}

bool load_link(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext& context) {
    if (payload_size != 4) {
        return false;
    }
    u32 serial_id = 0;
    if (!reader.read_u32(serial_id) || !reader.at_end()) {
        return false;
    }
    static_cast<LinkComponent*>(value)->target = context.from_serial(serial_id);
    return true;
}

Entity find_by_name(Scene& scene, std::string_view name) {
    auto* pool = scene.registry().pool<NameComponent>();
    if (pool == nullptr) {
        return kInvalidEntity;
    }
    for (usize slot = 0; slot < pool->size(); ++slot) {
        const Entity entity = pool->entity_at(slot);
        if (pool->get(entity).name == name) {
            return entity;
        }
    }
    return kInvalidEntity;
}

u32 u32_at(const std::vector<u8>& bytes, usize offset) {
    return static_cast<u32>(bytes[offset]) | (static_cast<u32>(bytes[offset + 1u]) << 8u) |
           (static_cast<u32>(bytes[offset + 2u]) << 16u) | (static_cast<u32>(bytes[offset + 3u]) << 24u);
}

void patch_u32_at(std::vector<u8>& bytes, usize offset, u32 value) {
    for (usize index = 0; index < 4u; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8u));
    }
}

struct BulkSwitchGuard {
    bool previous;
    explicit BulkSwitchGuard(bool enabled) : previous(g_bulk_numeric_arrays_enabled) {
        g_bulk_numeric_arrays_enabled = enabled;
    }
    ~BulkSwitchGuard() { g_bulk_numeric_arrays_enabled = previous; }
    BulkSwitchGuard(const BulkSwitchGuard&) = delete;
    BulkSwitchGuard& operator=(const BulkSwitchGuard&) = delete;
};

std::vector<u8> save_with(Scene& scene, bool bulk) {
    BulkSwitchGuard guard(bulk);
    return save_scene(scene, scene.components());
}

// A mix of serials and parent pairs, plus named entities so the component
// sections (non-numeric payloads) are present in every parity fixture.
void make_parity_scene(Scene& scene, u32 count) {
    Entity root = kInvalidEntity;
    for (u32 index = 0; index < count; ++index) {
        const Entity entity = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(entity).name = "e" + std::to_string(index);
        if (index == 0u) {
            root = entity;
        } else if (index >= 3u && index % 3u == 0u) {
            REQUIRE(scene.set_parent(entity, root));
        }
    }
}

// A single chain of `count` parents; serials and pairs are both dense arrays.
void make_chain(Scene& scene, u32 count) {
    Entity parent = kInvalidEntity;
    for (u32 index = 0; index < count; ++index) {
        const Entity entity = scene.create_with_transform();
        scene.registry().emplace<NameComponent>(entity).name = "n" + std::to_string(index);
        if (parent != kInvalidEntity) {
            REQUIRE(scene.set_parent(entity, parent));
        }
        parent = entity;
    }
}

const std::array<u8, 4> kMagic = {'W', 'H', 'L', 'S'};

std::vector<u8> truncated_pair_image() {
    BinaryWriter writer;
    writer.write_bytes(kMagic.data(), kMagic.size());
    writer.write_u32(1u); // format version
    writer.write_u32(2u); // entity_count
    writer.write_u32(0u); // section_count
    writer.write_u32(0u);
    writer.write_u32(1u); // serials
    writer.write_u32(1u); // one pair declared
    writer.write_u32(0u);
    writer.write_u8(1u); // only one of the four parent bytes is present
    return writer.data();
}

} // namespace

TEST_CASE(bulk_numeric_arrays_byte_parity_across_counts) {
    for (const u32 count : {0u, 1u, 3u, 257u}) {
        Scene off;
        Scene on;
        make_parity_scene(off, count);
        make_parity_scene(on, count);

        const std::vector<u8> bytes_off = save_with(off, false);
        const std::vector<u8> bytes_on = save_with(on, true);
        CHECK(bytes_on == bytes_off);
        REQUIRE(bytes_on.size() >= 16u);

        // Header count fields and the pair count field are untouched.
        CHECK(u32_at(bytes_on, 8u) == count);
        CHECK(u32_at(bytes_on, 8u) == u32_at(bytes_off, 8u));
        CHECK(u32_at(bytes_on, 12u) == u32_at(bytes_off, 12u));
        const usize pair_offset = 16u + static_cast<usize>(count) * 4u;
        REQUIRE(bytes_on.size() >= pair_offset + 4u);
        CHECK(u32_at(bytes_on, pair_offset) == u32_at(bytes_off, pair_offset));
        CHECK(u32_at(bytes_on, pair_offset) == (count >= 3u ? (count - 1u) / 3u : 0u));
    }
}

TEST_CASE(bulk_numeric_arrays_zero_count_writes_only_count_field) {
    // Helper level: zero count never evaluates the element generator or reads
    // any payload; only the caller's count field exists on the wire.
    for (const bool bulk : {false, true}) {
        BulkSwitchGuard guard(bulk);
        BinaryWriter writer;
        writer.write_u32(0u);
        write_numeric_array(writer, 0u, [](usize) -> u32 {
            CHECK(false);
            return 0u;
        });
        CHECK(writer.size() == 4u);

        BinaryReader reader(std::span<const u8>(writer.data()));
        u32 count = 99u;
        REQUIRE(reader.read_u32(count));
        CHECK(count == 0u);
        bool called = false;
        CHECK(read_numeric_array(reader, 0u, [&called](u32) {
            called = true;
            return true;
        }));
        CHECK(!called);
        CHECK(reader.at_end());
    }

    // Scene level: an empty image is header + one pair-count u32. The final
    // eight bytes are the zero section_count (header) and zero pair_count.
    Scene empty;
    const std::vector<u8> bytes = save_with(empty, true);
    REQUIRE(bytes.size() == 20u);
    CHECK(u32_at(bytes, 12u) == 0u);
    CHECK(u32_at(bytes, 16u) == 0u);

    Scene loaded;
    REQUIRE(load_scene(loaded, loaded.components(), bytes));
    CHECK(loaded.registry().live_count() == 0u);

    // A stray trailing byte must still be rejected: the zero-count array did
    // not silently consume it.
    std::vector<u8> with_tail = bytes;
    with_tail.push_back(0u);
    Scene rejected;
    CHECK(!load_scene(rejected, rejected.components(), with_tail));
    CHECK(rejected.registry().live_count() == 0u);
}

TEST_CASE(bulk_numeric_arrays_deep_chain_round_trip) {
    for (const u32 count : {3u, 10000u}) {
        Scene original;
        make_chain(original, count);
        const std::vector<u8> bytes = save_with(original, true);

        Scene loaded;
        REQUIRE(load_scene(loaded, loaded.components(), bytes));
        CHECK(loaded.registry().live_count() == count);

        Entity cursor = find_by_name(loaded, "n" + std::to_string(count - 1u));
        REQUIRE(cursor != kInvalidEntity);
        for (u32 expected = count - 1u;; --expected) {
            CHECK(loaded.registry().get<NameComponent>(cursor).name == "n" + std::to_string(expected));
            const Entity parent = loaded.hierarchy().parent(cursor);
            if (expected == 0u) {
                CHECK(parent == kInvalidEntity);
                break;
            }
            if (parent == kInvalidEntity) {
                CHECK(false);
                break;
            }
            cursor = parent;
        }

        // scene.snapshot: repeated saves of the loaded scene are stable, and
        // switching the opt-in between calls does not change a single byte.
        const std::vector<u8> snapshot_bulk = save_with(loaded, true);
        const std::vector<u8> snapshot_plain = save_with(loaded, false);
        CHECK(snapshot_bulk == bytes);
        CHECK(snapshot_plain == bytes);
    }
}

TEST_CASE(bulk_numeric_arrays_reject_bad_counts_and_truncation) {
    Scene source;
    make_chain(source, 3u);
    const std::vector<u8> bytes = save_with(source, false);
    const usize pair_offset = 16u + 3u * 4u;
    REQUIRE(bytes.size() >= pair_offset + 4u);

    // Declared pair_count larger than the remaining bytes.
    std::vector<u8> bad_count = bytes;
    patch_u32_at(bad_count, pair_offset, 0xFFFFFFFFu);
    Scene rejected_count;
    CHECK(!load_scene(rejected_count, rejected_count.components(), bad_count));
    CHECK(rejected_count.registry().live_count() == 0u);

    // A declared count whose byte size cannot be represented must fail before
    // any element callback runs, on both branches.
    for (const bool bulk : {false, true}) {
        BulkSwitchGuard guard(bulk);
        const std::array<u8, 4> tiny{0u, 0u, 0u, 0u};
        BinaryReader reader(std::span<const u8>(tiny.data(), tiny.size()));
        bool called = false;
        CHECK(!read_numeric_array(reader, std::numeric_limits<usize>::max(), [&called](u32) {
            called = true;
            return true;
        }));
        CHECK(!called);
        // The overflow guard rejects before consuming any byte, so the reader
        // is still positioned at the start (it is not "at end" — nothing read).
        CHECK(reader.offset() == 0u);
    }

    // Truncated numeric payload: 2 declared u32s but only 7 bytes available.
    // The strict remaining() check rejects before consuming anything.
    for (const bool bulk : {false, true}) {
        BulkSwitchGuard guard(bulk);
        std::array<u8, 7> truncated{1u, 0u, 0u, 0u, 2u, 0u, 0u};
        BinaryReader reader(std::span<const u8>(truncated.data(), truncated.size()));
        bool called = false;
        CHECK(!read_numeric_array(reader, 2u, [&called](u32) {
            called = true;
            return true;
        }));
        CHECK(!called);
        CHECK(reader.offset() == 0u);
    }

    // A scene-level truncated pair payload is rejected without creating any
    // entity in the caller's scene (the two-pass invariant).
    const std::vector<u8> truncated = truncated_pair_image();
    Scene rejected_payload;
    CHECK(!load_scene(rejected_payload, rejected_payload.components(), truncated));
    CHECK(rejected_payload.registry().live_count() == 0u);
}

TEST_CASE(bulk_numeric_arrays_eligibility_and_killswitch) {
    Scene source;
    source.components().register_component<LinkComponent>("LinkComponent", 1, save_link, load_link);
    const Entity first = source.create_with_transform();
    const Entity second = source.create_with_transform();
    source.registry().emplace<NameComponent>(first).name = "first";
    source.registry().emplace<NameComponent>(second).name = "second";
    source.registry().emplace<LinkComponent>(first).target = second;
    REQUIRE(source.set_parent(second, first));

    const std::vector<u8> plain = save_with(source, false);
    const std::vector<u8> bulk = save_with(source, true);
    CHECK(bulk == plain);

    // Non-numeric component-name bytes are byte-for-byte the registered name,
    // on both branches (the switch never touches the per-element path).
    bool found_name_bytes = false;
    constexpr std::string_view kLinkName = "LinkComponent";
    for (usize offset = 0u; offset + kLinkName.size() <= bulk.size(); ++offset) {
        bool matches = true;
        for (usize index = 0u; index < kLinkName.size(); ++index) {
            if (bulk[offset + index] != static_cast<u8>(kLinkName[index])) {
                matches = false;
                break;
            }
        }
        if (matches) {
            found_name_bytes = true;
            break;
        }
    }
    CHECK(found_name_bytes);

    // Explicit little-endian fixture: the bulk path emits the same four bytes
    // per element as write_u32, including mixed high/low bits.
    constexpr std::array<u32, 3> kValues{0x01020304u, 0x88776655u, 0u};
    const std::array<u8, 12> kExpected{0x04u, 0x03u, 0x02u, 0x01u, 0x55u, 0x66u,
                                        0x77u, 0x88u, 0x00u, 0x00u, 0x00u, 0x00u};
    for (const bool enabled : {false, true}) {
        BulkSwitchGuard guard(enabled);
        BinaryWriter writer;
        write_numeric_array(writer, kValues.size(), [&](usize index) { return kValues[index]; });
        CHECK(writer.data() == std::vector<u8>(kExpected.begin(), kExpected.end()));

        BinaryReader reader(std::span<const u8>(writer.data()));
        usize index = 0u;
        bool all_match = read_numeric_array(reader, kValues.size(), [&](u32 value) {
            const bool matches = value == kValues[index];
            ++index;
            return matches;
        });
        CHECK(all_match);
        CHECK(index == kValues.size());
        CHECK(reader.at_end());
    }
}

TEST_CASE(bulk_numeric_arrays_fuzz_style_save_load_save_smoke) {
    Scene source;
    source.components().register_component<LinkComponent>("LinkComponent", 1, save_link, load_link);
    Entity parent = kInvalidEntity;
    for (u32 index = 0u; index < 8u; ++index) {
        const Entity entity = source.create_with_transform();
        source.registry().emplace<NameComponent>(entity).name = "f" + std::to_string(index);
        source.registry().emplace<LinkComponent>(entity).target = parent;
        if (parent != kInvalidEntity) {
            REQUIRE(source.set_parent(entity, parent));
        }
        parent = entity;
    }

    const std::vector<u8> image = save_with(source, true);
    REQUIRE(image.size() >= 16u);

    for (const bool bulk : {false, true}) {
        Scene loaded;
        loaded.components().register_component<LinkComponent>("LinkComponent", 1, save_link, load_link);
        REQUIRE(load_scene(loaded, loaded.components(), image));
        CHECK(loaded.registry().live_count() == 8u);
        CHECK(save_with(loaded, bulk) == image);
    }
}
