#pragma once

#include "whale/core/Config.h"
#include "whale/scene/ComponentRegistry.h"

#include <span>
#include <vector>

namespace whale {

class Scene;

// Binary scene format (little-endian, explicit lengths):
//   header  { "WHALES", u32 format, u32 entity_count, u32 section_count }
//   entities{ u32 serial_id } * entity_count
//   hierarchy{ u32 pair_count, (u32 child_serial, u32 parent_serial) * }
//   section { u32 name_len, name bytes, u32 type_version, u32 record_count }
//   record  { u32 serial_id, u32 payload_bytes, payload bytes }
//
// Save assigns serials in hierarchy preorder, then remaining live entities by
// handle. Components sort by name, records by serial. Matrices, dirty flags,
// hierarchy arrays, and the dirty queue are never written, so repeated saves
// are byte-identical.
[[nodiscard]] std::vector<u8> save_scene(Scene& scene, const ComponentRegistry& components);

// Two-pass load: create every entity first, then components and hierarchy.
// Entity-valued component fields remap through ComponentReadContext.
bool load_scene(Scene& scene, const ComponentRegistry& components, std::span<const u8> bytes);

} // namespace whale
