#include "whale/sprout/PointCloud.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <limits>

namespace whale::sprout {

void PointCloud::reserve(usize count) {
    points.reserve(count);
    for (auto& [name, column] : attributes) {
        column.reserve(count);
    }
}

void PointCloud::clear() {
    points.clear();
    attributes.clear();
}

AABB PointCloud::bounds() const {
    AABB result;
    for (const Point& point : points) {
        const AABB local = point_bounds(point);
        result.expand(local.min);
        result.expand(local.max);
    }
    return result;
}

AABB PointCloud::point_bounds(const Point& point) const {
    const Vec3 extent{std::fabs(point.bounds_extent.x * point.scale.x),
                      std::fabs(point.bounds_extent.y * point.scale.y),
                      std::fabs(point.bounds_extent.z * point.scale.z)};
    return AABB::from_center_extents(point.position, extent);
}

void PointCloud::append(PointCloud&& other) {
    const usize offset = points.size();
    points.insert(points.end(), std::make_move_iterator(other.points.begin()),
                  std::make_move_iterator(other.points.end()));
    const usize total = points.size();
    for (auto& [name, column] : other.attributes) {
        std::vector<f32>& target = ensure_attribute(name, 0.0f);
        target.resize(offset, 0.0f);
        target.insert(target.end(), column.begin(), column.end());
        target.resize(total, 0.0f);
    }
    for (auto& [name, column] : attributes) {
        if (other.attributes.find(name) == other.attributes.end()) {
            column.resize(total, 0.0f);
        }
    }
    other.points.clear();
    other.attributes.clear();
}

std::vector<f32>* PointCloud::attribute(const std::string& name) {
    auto it = attributes.find(name);
    if (it == attributes.end()) {
        return nullptr;
    }
    return &it->second;
}

const std::vector<f32>* PointCloud::find_attribute(const std::string& name) const {
    auto it = attributes.find(name);
    if (it == attributes.end()) {
        return nullptr;
    }
    return &it->second;
}

std::vector<f32>& PointCloud::ensure_attribute(const std::string& name, f32 fill) {
    std::vector<f32>& column = attributes[name];
    if (column.size() < points.size()) {
        column.resize(points.size(), fill);
    }
    return column;
}

f32 PointCloud::attribute_or(const std::string& name, usize index, f32 fallback) const {
    if (name == "$density") {
        return index < points.size() ? points[index].density : fallback;
    }
    if (name == "$seed") {
        if (index >= points.size()) {
            return fallback;
        }
        return static_cast<f32>(points[index].seed & 0x00ffffffu) / 16777216.0f;
    }
    const std::vector<f32>* column = find_attribute(name);
    if (column == nullptr || index >= column->size()) {
        return fallback;
    }
    return (*column)[index];
}

void PointCloud::set_attribute(const std::string& name, usize index, f32 value) {
    if (name == "$density") {
        if (index < points.size()) {
            points[index].density = value;
        }
        return;
    }
    std::vector<f32>& column = ensure_attribute(name, 0.0f);
    if (index < column.size()) {
        column[index] = value;
    }
}

void PointCloud::validate_attributes(f32 fill) {
    for (auto& [name, column] : attributes) {
        (void)name;
        column.resize(points.size(), fill);
    }
}

AABB InstanceSet::bounds() const {
    AABB result;
    for (const Instance& instance : instances) {
        const Vec3 extent{std::fabs(instance.scale.x), std::fabs(instance.scale.y),
                          std::fabs(instance.scale.z)};
        const AABB item = AABB::from_center_extents(instance.position, extent);
        result.expand(item.min);
        result.expand(item.max);
    }
    return result;
}

} // namespace whale::sprout
