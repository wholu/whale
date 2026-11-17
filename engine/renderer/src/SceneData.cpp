#include "whale/renderer/SceneData.h"

#include <algorithm>
#include <limits>

namespace whale::renderer {

bool SceneData::begin_frame(u64 frame_number) {
    // A repeated or older stamp is a caller bug, not something to paper over: reusing a frame number makes
    // every consumer of "this frame's" cull result silently read last frame's.
    if (has_frame_ && frame_number <= frame_number_) {
        return false;
    }
    frame_number_ = frame_number;
    has_frame_ = true;
    primitives_.clear();
    lights_.clear();
    return true;
}

u32 SceneData::add_primitive(const ScenePrimitive& primitive) {
    const auto index = static_cast<u32>(primitives_.size());
    primitives_.push_back(primitive);
    return index;
}

u32 SceneData::add_light(const SceneLight& light) {
    const auto index = static_cast<u32>(lights_.size());
    lights_.push_back(light);
    return index;
}

u32 SceneData::count_primitive_flag(u32 flags) const {
    return static_cast<u32>(std::count_if(primitives_.begin(), primitives_.end(),
                                          [flags](const ScenePrimitive& primitive) {
                                              return (primitive.flags & flags) != 0u;
                                          }));
}

AABB SceneData::bounds() const {
    if (primitives_.empty()) {
        return AABB{};
    }
    Vec3 minimum = primitives_.front().bounds.min;
    Vec3 maximum = primitives_.front().bounds.max;
    for (const ScenePrimitive& primitive : primitives_) {
        minimum = Vec3{std::min(minimum.x, primitive.bounds.min.x),
                       std::min(minimum.y, primitive.bounds.min.y),
                       std::min(minimum.z, primitive.bounds.min.z)};
        maximum = Vec3{std::max(maximum.x, primitive.bounds.max.x),
                       std::max(maximum.y, primitive.bounds.max.y),
                       std::max(maximum.z, primitive.bounds.max.z)};
    }
    return AABB{minimum, maximum};
}

void SceneData::clear() {
    frame_number_ = 0;
    has_frame_ = false;
    primitives_.clear();
    lights_.clear();
}

} // namespace whale::renderer
