#include "whale/scene/Serialization.h"
#include "whale/core/FormatMagic.h"

#include <array>

#include "whale/core/Log.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whale {

namespace {

constexpr u32 kSceneFormatVersion = 1;
constexpr u32 kMaxSceneSections = 4096;

// Parses into `scene` only after every record has been structurally checked.
// The public entry point runs this once against a scratch scene and only then
// replays it into the caller's scene, so a malformed tail cannot leave a
// partially built world.
bool load_scene_pass(Scene& scene, const ComponentRegistry& components, std::span<const u8> bytes) {
    BinaryReader reader(bytes);

    std::array<u8, 4> magic{};
    u32 format_version = 0;
    u32 entity_count = 0;
    u32 section_count = 0;
    if (!reader.read_bytes(magic.data(), 4) || magic != format::magic_bytes<4>(format::kScene)) {
        return false;
    }
    if (!reader.read_u32(format_version) || format_version != kSceneFormatVersion) {
        return false;
    }
    if (!reader.read_u32(entity_count) || !reader.read_u32(section_count)) {
        return false;
    }
    if (entity_count > kEntityMaxIndex + 1u || entity_count > reader.remaining() / 4u ||
        section_count > kMaxSceneSections || section_count > reader.remaining() / 12u) {
        return false;
    }

    scene.clear();

    Array<Entity> remap;
    remap.reserve(entity_count);
    for (u32 index = 0; index < entity_count; ++index) {
        remap.push_back(scene.create());
    }

    std::vector<bool> serial_seen(entity_count, false);
    if (!read_numeric_array(reader, entity_count, [&serial_seen, entity_count](u32 serial_id) {
            if (serial_id >= entity_count || serial_seen[serial_id]) {
                return false;
            }
            serial_seen[serial_id] = true;
            return true;
        })) {
        return false;
    }

    u32 pair_count = 0;
    if (!reader.read_u32(pair_count) || pair_count > reader.remaining() / 8u) {
        return false;
    }
    std::vector<std::pair<u32, u32>> parent_pairs;
    parent_pairs.reserve(pair_count);
    std::vector<bool> child_seen(entity_count, false);
    u32 pending_child = 0;
    usize element_index = 0;
    if (!read_numeric_array(reader, static_cast<usize>(pair_count) * 2u, [&](u32 value) {
            if (element_index % 2u == 0u) {
                pending_child = value;
            } else {
                const u32 child = pending_child;
                const u32 parent = value;
                if (child >= entity_count || parent >= entity_count || child == parent || child_seen[child]) {
                    return false;
                }
                child_seen[child] = true;
                parent_pairs.emplace_back(child, parent);
            }
            ++element_index;
            return true;
        })) {
        return false;
    }

    ComponentReadContext read_context;
    read_context.from_serial = [&remap, entity_count](u32 serial_id) -> Entity {
        return serial_id < entity_count ? remap[serial_id] : kInvalidEntity;
    };

    for (u32 section = 0; section < section_count; ++section) {
        u32 name_length = 0;
        if (!reader.read_u32(name_length) || name_length > reader.remaining()) {
            return false;
        }
        const std::span<const u8> name_bytes = reader.take(name_length);
        if (name_bytes.size() != name_length ||
            std::find(name_bytes.begin(), name_bytes.end(), static_cast<u8>(0)) != name_bytes.end()) {
            return false;
        }
        std::string name;
        if (!name_bytes.empty()) {
            name.assign(reinterpret_cast<const char*>(name_bytes.data()), name_bytes.size());
        }

        u32 type_version = 0;
        u32 record_count = 0;
        if (!reader.read_u32(type_version) || !reader.read_u32(record_count) ||
            record_count > reader.remaining() / 8u) {
            return false;
        }

        const ComponentInfo* info = components.find(name);
        bool usable = info != nullptr && info->version == type_version && info->create_pool != nullptr &&
                      info->load != nullptr;
        if (info == nullptr) {
            WHALE_LOG_WARN("scene.serialization", "skipping unknown component '{}'", name);
        } else if (!usable) {
            WHALE_LOG_WARN("scene.serialization", "skipping '{}' version {} (registered version {})", name,
                         type_version, info->version);
        }

        SparseSet* pool = nullptr;
        if (usable) {
            info->create_pool(scene.registry());
            pool = scene.registry().pool_by_id(info->type_id);
            usable = pool != nullptr;
        }

        for (u32 record = 0; record < record_count; ++record) {
            u32 serial_id = 0;
            u32 payload_size = 0;
            if (!reader.read_u32(serial_id) || !reader.read_u32(payload_size) ||
                payload_size > reader.remaining()) {
                return false;
            }
            const std::span<const u8> payload = reader.take(payload_size);
            if (payload.size() != payload_size) {
                return false;
            }

            if (serial_id >= entity_count) {
                return false;
            }
            if (!usable) {
                continue;
            }
            const Entity entity = remap[serial_id];
            if (!scene.registry().valid(entity) || pool->contains(entity)) {
                return false;
            }

            void* value = pool->emplace_default(entity);
            if (!info->is_tag && value == nullptr) {
                return false;
            }
            BinaryReader payload_reader(payload);
            if (!info->load(payload_reader, payload_size, value, read_context) ||
                !payload_reader.at_end()) {
                return false;
            }
        }
    }

    if (!reader.at_end()) {
        return false;
    }

    for (const auto& [child_serial, parent_serial] : parent_pairs) {
        if (!scene.set_parent(remap[child_serial], remap[parent_serial])) {
            return false;
        }
    }

    scene.transforms().resolve_all();
    return true;
}

} // namespace

std::vector<u8> save_scene(Scene& scene, const ComponentRegistry& components) {
    Registry& registry = scene.registry();
    Hierarchy& hierarchy = scene.hierarchy();

    hierarchy.ensure_order();
    const Array<Entity> live = registry.entities();

    std::unordered_map<Entity, u32> serial;
    serial.reserve(live.size() * 2 + 1);
    u32 next_serial = 0;

    for (Entity entity : hierarchy.order()) {
        if (registry.valid(entity) && serial.find(entity) == serial.end()) {
            serial.emplace(entity, next_serial++);
        }
    }
    for (Entity entity : live) {
        if (serial.find(entity) == serial.end()) {
            serial.emplace(entity, next_serial++);
        }
    }
    const u32 entity_count = next_serial;

    BinaryWriter writer;
    constexpr std::array<u8, 4> kMagic = format::magic_bytes<4>(format::kScene);
    writer.write_bytes(kMagic.data(), kMagic.size());
    writer.write_u32(kSceneFormatVersion);
    const usize entity_count_offset = writer.size();
    writer.write_u32(0);
    const usize section_count_offset = writer.size();
    writer.write_u32(0);

    // Serial ids are a dense identity array. The count field is the header's
    // entity_count, so the helper writes payload only.
    write_numeric_array(writer, entity_count, [](usize index) { return static_cast<u32>(index); });

    std::vector<std::pair<u32, u32>> parent_pairs;
    parent_pairs.reserve(live.size());
    for (Entity entity : live) {
        const Entity parent = hierarchy.parent(entity);
        const auto parent_serial = serial.find(parent);
        if (parent != kInvalidEntity && parent_serial != serial.end()) {
            parent_pairs.emplace_back(serial.find(entity)->second, parent_serial->second);
        }
    }
    std::sort(parent_pairs.begin(), parent_pairs.end());
    writer.write_u32(static_cast<u32>(parent_pairs.size()));
    // Interleaved [child, parent] u32s: one logical array of pair_count * 2
    // elements on either branch of the switch.
    write_numeric_array(writer, parent_pairs.size() * 2u, [&parent_pairs](usize index) {
        const auto& pair = parent_pairs[index / 2u];
        return (index % 2u == 0u) ? pair.first : pair.second;
    });

    ComponentWriteContext write_context;
    write_context.to_serial = [&serial](Entity entity) -> u32 {
        const auto found = serial.find(entity);
        return found == serial.end() ? kInvalidSerialEntity : found->second;
    };

    u32 section_count = 0;
    for (const ComponentInfo* info : components.all_sorted_by_name()) {
        SparseSet* pool = registry.pool_by_id(info->type_id);
        if (pool == nullptr) {
            continue;
        }

        std::vector<std::pair<u32, Entity>> records;
        records.reserve(pool->size());
        for (usize slot = 0; slot < pool->size(); ++slot) {
            const Entity entity = pool->entity_at(slot);
            const auto found = serial.find(entity);
            if (found != serial.end()) {
                records.emplace_back(found->second, entity);
            }
        }
        if (records.empty()) {
            continue;
        }
        std::sort(records.begin(), records.end());

        writer.write_u32(static_cast<u32>(info->name.size()));
        writer.write_bytes(info->name.data(), info->name.size());
        writer.write_u32(info->version);
        writer.write_u32(static_cast<u32>(records.size()));

        for (const auto& [serial_id, entity] : records) {
            BinaryWriter payload;
            if (info->save != nullptr) {
                info->save(pool->raw_of(entity), payload, write_context);
            }
            writer.write_u32(serial_id);
            writer.write_u32(static_cast<u32>(payload.size()));
            writer.write_bytes(payload.data().data(), payload.size());
        }
        ++section_count;
    }

    writer.patch_u32(entity_count_offset, entity_count);
    writer.patch_u32(section_count_offset, section_count);
    return writer.data();
}

bool load_scene(Scene& scene, const ComponentRegistry& components, std::span<const u8> bytes) {
    Scene scratch;
    if (!load_scene_pass(scratch, components, bytes)) {
        return false;
    }
    if (!load_scene_pass(scene, components, bytes)) {
        scene.clear();
        return false;
    }
    return true;
}

} // namespace whale
