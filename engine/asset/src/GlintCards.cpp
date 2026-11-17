#include "whale/asset/GlintCards.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace whale::asset {
namespace {

constexpr u32 kHeaderHashHiOffset = 72;
constexpr u32 kHeaderHashLoOffset = 80;

struct Bounds2 {
    f32 u_min = 1.0e30f;
    f32 u_max = -1.0e30f;
    f32 v_min = 1.0e30f;
    f32 v_max = -1.0e30f;
    bool valid = false;

    void add(f32 u, f32 v) {
        u_min = std::min(u_min, u);
        u_max = std::max(u_max, u);
        v_min = std::min(v_min, v);
        v_max = std::max(v_max, v);
        valid = true;
    }
    void merge(const Bounds2& other) {
        if (!other.valid) {
            return;
        }
        u_min = std::min(u_min, other.u_min);
        u_max = std::max(u_max, other.u_max);
        v_min = std::min(v_min, other.v_min);
        v_max = std::max(v_max, other.v_max);
        valid = true;
    }
};

struct Bounds3 {
    Vec3 min{1.0e30f, 1.0e30f, 1.0e30f};
    Vec3 max{-1.0e30f, -1.0e30f, -1.0e30f};
    bool valid = false;

    void add(const Vec3& value) {
        min.x = std::min(min.x, value.x);
        min.y = std::min(min.y, value.y);
        min.z = std::min(min.z, value.z);
        max.x = std::max(max.x, value.x);
        max.y = std::max(max.y, value.y);
        max.z = std::max(max.z, value.z);
        valid = true;
    }
};

Vec3 axis_vector(u32 facing) {
    switch (facing) {
    case 0:
        return {1.0f, 0.0f, 0.0f};
    case 1:
        return {-1.0f, 0.0f, 0.0f};
    case 2:
        return {0.0f, 1.0f, 0.0f};
    case 3:
        return {0.0f, -1.0f, 0.0f};
    case 4:
        return {0.0f, 0.0f, 1.0f};
    default:
        return {0.0f, 0.0f, -1.0f};
    }
}

u32 axis_index(u32 facing) { return facing >> 1u; }
bool positive_facing(u32 facing) { return (facing & 1u) == 0u; }

Vec3 transform_point(const GlintCardSource& source, const Vec3& point) {
    return {point.x * source.scale.x + source.translate.x,
            point.y * source.scale.y + source.translate.y,
            point.z * source.scale.z + source.translate.z};
}

bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

f32 component(const Vec3& value, u32 axis) {
    return axis == 0 ? value.x : (axis == 1 ? value.y : value.z);
}

void set_component(Vec3& value, u32 axis, f32 element) {
    if (axis == 0) {
        value.x = element;
    } else if (axis == 1) {
        value.y = element;
    } else {
        value.z = element;
    }
}

struct DirectionAccumulator {
    Bounds2 rectangle;
    Bounds3 bounds;
    f32 outer_plane = 0.0f;
    f32 inner_plane = 0.0f;
    bool plane_valid = false;
    u32 instances = 0;
};

void accumulate_triangle(const GlintCardSource& source, const Vec3& a, const Vec3& b,
                         const Vec3& c, const Vec3& geometric_normal, u32 facing,
                         DirectionAccumulator& accumulator) {
    const Vec3 normal = axis_vector(facing);
    if (dot(geometric_normal, normal) < 0.35f) {
        return;
    }
    const u32 axis = axis_index(facing);
    const u32 u_axis = (axis + 1u) % 3u;
    const u32 v_axis = (axis + 2u) % 3u;
    const Vec3 points[3] = {a, b, c};
    const f32 projections[3] = {component(a, axis), component(b, axis), component(c, axis)};
    const f32 plane = positive_facing(facing) ? std::max({projections[0], projections[1], projections[2]})
                                              : std::min({projections[0], projections[1], projections[2]});
    for (const Vec3& point : points) {
        accumulator.rectangle.add(component(point, u_axis), component(point, v_axis));
        accumulator.bounds.add(point);
        if (!accumulator.plane_valid) {
            accumulator.outer_plane = plane;
            accumulator.inner_plane = plane;
            accumulator.plane_valid = true;
        } else {
            if (positive_facing(facing)) {
                accumulator.outer_plane = std::max(accumulator.outer_plane, plane);
                accumulator.inner_plane = std::min(accumulator.inner_plane, component(point, axis));
            } else {
                accumulator.outer_plane = std::min(accumulator.outer_plane, plane);
                accumulator.inner_plane = std::max(accumulator.inner_plane, component(point, axis));
            }
        }
    }
    (void)source;
}

DirectionAccumulator accumulate_instance(const GlintCardSource& source, u32 facing) {
    DirectionAccumulator accumulator;
    const u32 axis = axis_index(facing);
    const u32 u_axis = (axis + 1u) % 3u;
    const u32 v_axis = (axis + 2u) % 3u;

    Bounds3 instance_bounds;
    for (const MeshVertex& vertex : source.vertices) {
        instance_bounds.add(transform_point(source, vertex.position));
    }
    if (!instance_bounds.valid) {
        return accumulator;
    }

    if (!source.indices.empty() && source.indices.size() >= 3) {
        for (usize index = 0; index + 2 < source.indices.size(); index += 3) {
            const u32 i0 = source.indices[index];
            const u32 i1 = source.indices[index + 1];
            const u32 i2 = source.indices[index + 2];
            if (i0 >= source.vertices.size() || i1 >= source.vertices.size() ||
                i2 >= source.vertices.size()) {
                continue;
            }
            const Vec3 p0 = transform_point(source, source.vertices[i0].position);
            const Vec3 p1 = transform_point(source, source.vertices[i1].position);
            const Vec3 p2 = transform_point(source, source.vertices[i2].position);
            Vec3 geometric = cross(p1 - p0, p2 - p0);
            if (length_squared(geometric) <= 1.0e-16f) {
                continue;
            }
            geometric = normalize(geometric);
            accumulate_triangle(source, p0, p1, p2, geometric, facing, accumulator);
        }
    }

    if (accumulator.rectangle.valid) {
        // The captured depth range is the whole mesh extent along the facing axis, not just the
        // selected face's vertices. A box face therefore gets a 2 m deep card, matching the
        // runtime capture that traces inward through the box.
        accumulator.bounds = instance_bounds;
        accumulator.inner_plane = positive_facing(facing) ? component(instance_bounds.min, axis)
                                                         : component(instance_bounds.max, axis);
        ++accumulator.instances;
        return accumulator;
    }

    // No oriented triangles contributed: fall back to the instance's bounding face. This makes
    // point clouds and index-less fixtures usable and guarantees a box always gets six cards.
    const f32 plane = positive_facing(facing) ? component(instance_bounds.max, axis)
                                              : component(instance_bounds.min, axis);
    const f32 other_plane = positive_facing(facing) ? component(instance_bounds.min, axis)
                                                     : component(instance_bounds.max, axis);
    Vec3 minimum = instance_bounds.min;
    Vec3 maximum = instance_bounds.max;
    set_component(minimum, axis, plane);
    set_component(maximum, axis, plane);
    accumulator.rectangle.add(component(minimum, u_axis), component(minimum, v_axis));
    accumulator.rectangle.add(component(maximum, u_axis), component(maximum, v_axis));
    accumulator.bounds = instance_bounds;
    accumulator.outer_plane = plane;
    accumulator.inner_plane = other_plane;
    accumulator.plane_valid = true;
    ++accumulator.instances;
    return accumulator;
}

bool card_less(const GlintCard& a, const GlintCard& b) {
    if (a.facing != b.facing) {
        return a.facing < b.facing;
    }
    if (a.center.x != b.center.x) {
        return a.center.x < b.center.x;
    }
    if (a.center.y != b.center.y) {
        return a.center.y < b.center.y;
    }
    if (a.center.z != b.center.z) {
        return a.center.z < b.center.z;
    }
    if (a.extent_u != b.extent_u) {
        return a.extent_u < b.extent_u;
    }
    if (a.extent_v != b.extent_v) {
        return a.extent_v < b.extent_v;
    }
    return a.depth < b.depth;
}

class Writer {
public:
    void write_u16(u16 value) {
        bytes_.push_back(static_cast<u8>(value & 0xFFu));
        bytes_.push_back(static_cast<u8>((value >> 8u) & 0xFFu));
    }
    void write_u32(u32 value) {
        for (u32 shift = 0; shift < 32; shift += 8) {
            bytes_.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }
    void write_u64(u64 value) {
        for (u32 shift = 0; shift < 64; shift += 8) {
            bytes_.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }
    void write_f32(f32 value) {
        u32 bits = 0;
        static_assert(sizeof(bits) == sizeof(value));
        std::memcpy(&bits, &value, sizeof(bits));
        write_u32(bits);
    }
    void write_pad(usize count) { bytes_.insert(bytes_.end(), count, 0u); }
    std::vector<u8>& bytes() { return bytes_; }

private:
    std::vector<u8> bytes_;
};

class Reader {
public:
    explicit Reader(std::span<const u8> bytes) : bytes_(bytes) {}
    bool read_u16(u16& value) {
        if (offset_ + 2 > bytes_.size()) {
            return false;
        }
        value = static_cast<u16>(bytes_[offset_]) | static_cast<u16>(bytes_[offset_ + 1]) << 8u;
        offset_ += 2;
        return true;
    }
    bool read_u32(u32& value) {
        if (offset_ + 4 > bytes_.size()) {
            return false;
        }
        value = 0;
        for (u32 index = 0; index < 4; ++index) {
            value |= static_cast<u32>(bytes_[offset_ + index]) << (index * 8u);
        }
        offset_ += 4;
        return true;
    }
    bool read_u64(u64& value) {
        if (offset_ + 8 > bytes_.size()) {
            return false;
        }
        value = 0;
        for (u32 index = 0; index < 8; ++index) {
            value |= static_cast<u64>(bytes_[offset_ + index]) << (index * 8u);
        }
        offset_ += 8;
        return true;
    }
    bool read_f32(f32& value) {
        u32 bits = 0;
        if (!read_u32(bits)) {
            return false;
        }
        std::memcpy(&value, &bits, sizeof(value));
        return std::isfinite(value);
    }
    [[nodiscard]] usize offset() const { return offset_; }
    void seek(usize offset) { offset_ = offset; }

private:
    std::span<const u8> bytes_;
    usize offset_ = 0;
};

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
}

} // namespace

bool glint_card_facing_valid(u32 facing) { return facing < kGlintCardsDirections; }

void glint_card_basis(u32 facing, Vec3& out_u, Vec3& out_v, Vec3& out_normal) {
    switch (facing) {
    case 0: // +X
        out_u = Vec3::unit_y();
        out_v = Vec3::unit_z();
        out_normal = Vec3::unit_x();
        break;
    case 1: // -X
        out_u = Vec3::unit_z();
        out_v = Vec3::unit_y();
        out_normal = Vec3{-1.0f, 0.0f, 0.0f};
        break;
    case 2: // +Y
        out_u = Vec3::unit_z();
        out_v = Vec3::unit_x();
        out_normal = Vec3::unit_y();
        break;
    case 3: // -Y
        out_u = Vec3::unit_x();
        out_v = Vec3::unit_z();
        out_normal = Vec3{0.0f, -1.0f, 0.0f};
        break;
    case 4: // +Z
        out_u = Vec3::unit_x();
        out_v = Vec3::unit_y();
        out_normal = Vec3::unit_z();
        break;
    default: // -Z
        out_u = Vec3::unit_y();
        out_v = Vec3::unit_x();
        out_normal = Vec3{0.0f, 0.0f, -1.0f};
        break;
    }
}

GlintCardSet generate_glint_cards(std::span<const GlintCardSource> instances,
                                  const GlintCardGenOptions& options) {
    GlintCardSet set;
    if (instances.empty()) {
        return set;
    }
    set.merged_instances = static_cast<u32>(instances.size());

    std::array<DirectionAccumulator, kGlintCardsDirections> accumulators{};
    for (u32 facing = 0; facing < kGlintCardsDirections; ++facing) {
        DirectionAccumulator merged;
        for (const GlintCardSource& source : instances) {
            const DirectionAccumulator part = accumulate_instance(source, facing);
            if (!part.rectangle.valid) {
                continue;
            }
            merged.rectangle.merge(part.rectangle);
            if (part.bounds.valid) {
                merged.bounds.add(part.bounds.min);
                merged.bounds.add(part.bounds.max);
            }
            if (!merged.plane_valid) {
                merged.outer_plane = part.outer_plane;
                merged.inner_plane = part.inner_plane;
                merged.plane_valid = true;
            } else if (positive_facing(facing)) {
                merged.outer_plane = std::max(merged.outer_plane, part.outer_plane);
                merged.inner_plane = std::min(merged.inner_plane, part.inner_plane);
            } else {
                merged.outer_plane = std::min(merged.outer_plane, part.outer_plane);
                merged.inner_plane = std::max(merged.inner_plane, part.inner_plane);
            }
            merged.instances += part.instances;
        }
        accumulators[facing] = merged;
    }

    f32 largest_area = 0.0f;
    std::array<f32, kGlintCardsDirections> areas{};
    for (u32 facing = 0; facing < kGlintCardsDirections; ++facing) {
        const DirectionAccumulator& accumulator = accumulators[facing];
        if (!accumulator.rectangle.valid) {
            continue;
        }
        areas[facing] = std::max(accumulator.rectangle.u_max - accumulator.rectangle.u_min, 0.0f) *
                        std::max(accumulator.rectangle.v_max - accumulator.rectangle.v_min, 0.0f);
        largest_area = std::max(largest_area, areas[facing]);
    }

    for (u32 facing = 0; facing < kGlintCardsDirections; ++facing) {
        const DirectionAccumulator& accumulator = accumulators[facing];
        if (!accumulator.rectangle.valid || !accumulator.bounds.valid) {
            continue;
        }
        const f32 area = areas[facing];
        if (area < options.min_face_area) {
            continue;
        }
        if (instances.size() > 1 && area < largest_area * options.merge_area_fraction) {
            continue;
        }
        Vec3 u_axis;
        Vec3 v_axis;
        Vec3 normal;
        glint_card_basis(facing, u_axis, v_axis, normal);
        const u32 axis = axis_index(facing);
        const f32 u_mid = (accumulator.rectangle.u_min + accumulator.rectangle.u_max) * 0.5f;
        const f32 v_mid = (accumulator.rectangle.v_min + accumulator.rectangle.v_max) * 0.5f;
        Vec3 center{};
        set_component(center, (axis + 1u) % 3u, u_mid);
        set_component(center, (axis + 2u) % 3u, v_mid);
        set_component(center, axis, accumulator.outer_plane);
        GlintCard card;
        card.facing = facing;
        card.instance_count = accumulator.instances;
        card.center = center;
        card.depth = std::max(std::fabs(accumulator.outer_plane - accumulator.inner_plane), 1.0e-4f);
        card.axis_u = u_axis;
        card.extent_u = accumulator.rectangle.u_max - accumulator.rectangle.u_min;
        card.axis_v = v_axis;
        card.extent_v = accumulator.rectangle.v_max - accumulator.rectangle.v_min;
        card.bounds_min = accumulator.bounds.min;
        card.bounds_max = accumulator.bounds.max;
        card.area = card.extent_u * card.extent_v;
        set.cards.push_back(card);
    }

    std::sort(set.cards.begin(), set.cards.end(), card_less);
    if (!set.cards.empty()) {
        set.bounds_min = set.cards.front().bounds_min;
        set.bounds_max = set.cards.front().bounds_max;
        for (const GlintCard& card : set.cards) {
            set.bounds_min.x = std::min(set.bounds_min.x, card.bounds_min.x);
            set.bounds_min.y = std::min(set.bounds_min.y, card.bounds_min.y);
            set.bounds_min.z = std::min(set.bounds_min.z, card.bounds_min.z);
            set.bounds_max.x = std::max(set.bounds_max.x, card.bounds_max.x);
            set.bounds_max.y = std::max(set.bounds_max.y, card.bounds_max.y);
            set.bounds_max.z = std::max(set.bounds_max.z, card.bounds_max.z);
        }
    }
    return set;
}

GlintCardSet generate_glint_cards(const CookedMesh& mesh, const GlintCardGenOptions& options) {
    if (!mesh.valid()) {
        return {};
    }
    const GlintCardSource source{mesh.vertices, mesh.indices, Vec3::zero(), Vec3::one()};
    const std::array<GlintCardSource, 1> sources{source};
    return generate_glint_cards(std::span<const GlintCardSource>(sources.data(), sources.size()),
                                options);
}

std::vector<u8> encode_glint_cards(const GlintCardSet& set, std::string* error) {
    if (set.cards.empty() || set.cards.size() > kGlintCardsMaxCount) {
        set_error(error, "glint cards: invalid card count");
        return {};
    }
    for (const GlintCard& card : set.cards) {
        if (!glint_card_facing_valid(card.facing) || !finite_vec(card.center) ||
            !finite_vec(card.axis_u) || !finite_vec(card.axis_v) || !finite_vec(card.bounds_min) ||
            !finite_vec(card.bounds_max) || !std::isfinite(card.depth) || card.depth <= 0.0f ||
            !std::isfinite(card.extent_u) || card.extent_u < 0.0f || !std::isfinite(card.extent_v) ||
            card.extent_v < 0.0f || !std::isfinite(card.area) || card.area < 0.0f) {
            set_error(error, "glint cards: non-finite or invalid card");
            return {};
        }
    }

    Writer writer;
    writer.write_u32(kGlintCardsMagic);
    writer.write_u16(kGlintCardsMajor);
    writer.write_u16(kGlintCardsMinor);
    writer.write_u32(kGlintCardsHeaderSize);
    writer.write_u32(static_cast<u32>(set.cards.size()));
    writer.write_u32(kGlintCardsPageSize);
    writer.write_u32(0u); // flags
    writer.write_f32(set.bounds_min.x);
    writer.write_f32(set.bounds_min.y);
    writer.write_f32(set.bounds_min.z);
    writer.write_f32(0.0f);
    writer.write_f32(set.bounds_max.x);
    writer.write_f32(set.bounds_max.y);
    writer.write_f32(set.bounds_max.z);
    writer.write_f32(0.0f);
    writer.write_u64(kGlintCardsHeaderSize);
    const u64 file_size = static_cast<u64>(kGlintCardsHeaderSize) +
                          static_cast<u64>(kGlintCardsRecordSize) * set.cards.size();
    writer.write_u64(file_size);
    writer.write_u64(0u); // hash hi
    writer.write_u64(0u); // hash lo
    writer.write_u32(set.merged_instances);
    writer.write_u32(0u);
    writer.write_u32(0u);
    writer.write_u32(0u);
    writer.write_u64(0u);
    writer.write_u64(0u);
    writer.write_u64(0u);
    if (writer.bytes().size() != kGlintCardsHeaderSize) {
        set_error(error, "glint cards: header size mismatch");
        return {};
    }

    for (const GlintCard& card : set.cards) {
        writer.write_u32(card.facing);
        writer.write_u32(card.instance_count);
        writer.write_u32(card.page_size);
        writer.write_u32(card.flags);
        writer.write_f32(card.center.x);
        writer.write_f32(card.center.y);
        writer.write_f32(card.center.z);
        writer.write_f32(card.depth);
        writer.write_f32(card.axis_u.x);
        writer.write_f32(card.axis_u.y);
        writer.write_f32(card.axis_u.z);
        writer.write_f32(card.extent_u);
        writer.write_f32(card.axis_v.x);
        writer.write_f32(card.axis_v.y);
        writer.write_f32(card.axis_v.z);
        writer.write_f32(card.extent_v);
        writer.write_f32(card.bounds_min.x);
        writer.write_f32(card.bounds_min.y);
        writer.write_f32(card.bounds_min.z);
        writer.write_f32(card.area);
        writer.write_f32(card.bounds_max.x);
        writer.write_f32(card.bounds_max.y);
        writer.write_f32(card.bounds_max.z);
        writer.write_f32(card.reserved);
    }

    std::vector<u8> bytes = writer.bytes();
    const Hash128 hash = hash128(bytes);
    for (u32 index = 0; index < 8; ++index) {
        bytes[kHeaderHashHiOffset + index] = static_cast<u8>((hash.hi >> (index * 8u)) & 0xFFu);
        bytes[kHeaderHashLoOffset + index] = static_cast<u8>((hash.lo >> (index * 8u)) & 0xFFu);
    }
    return bytes;
}

bool parse_glint_cards(std::span<const u8> bytes, GlintCardSet& set, std::string* error) {
    set = GlintCardSet{};
    if (bytes.size() < kGlintCardsHeaderSize) {
        set_error(error, "glint cards: truncated header");
        return false;
    }
    Reader reader(bytes);
    u32 magic = 0;
    u16 major = 0;
    u16 minor = 0;
    u32 header_size = 0;
    u32 card_count = 0;
    u32 page_size = 0;
    u32 flags = 0;
    u64 card_offset = 0;
    u64 file_size = 0;
    u64 hash_hi = 0;
    u64 hash_lo = 0;
    if (!reader.read_u32(magic) || !reader.read_u16(major) || !reader.read_u16(minor) || !reader.read_u32(header_size) ||
        !reader.read_u32(card_count) || !reader.read_u32(page_size) || !reader.read_u32(flags) ||
        !reader.read_f32(set.bounds_min.x) || !reader.read_f32(set.bounds_min.y) ||
        !reader.read_f32(set.bounds_min.z)) {
        set_error(error, "glint cards: truncated header fields");
        return false;
    }
    f32 ignored = 0.0f;
    if (!reader.read_f32(ignored) || !reader.read_f32(set.bounds_max.x) ||
        !reader.read_f32(set.bounds_max.y) || !reader.read_f32(set.bounds_max.z) ||
        !reader.read_f32(ignored) || !reader.read_u64(card_offset) || !reader.read_u64(file_size) ||
        !reader.read_u64(hash_hi) || !reader.read_u64(hash_lo) || !reader.read_u32(set.merged_instances)) {
        set_error(error, "glint cards: truncated header fields");
        return false;
    }
    if (magic != kGlintCardsMagic || major != kGlintCardsMajor) {
        set_error(error, "glint cards: unsupported magic or major version");
        return false;
    }
    if (header_size != kGlintCardsHeaderSize || page_size != kGlintCardsPageSize ||
        card_count == 0 || card_count > kGlintCardsMaxCount ||
        card_offset != kGlintCardsHeaderSize ||
        file_size != static_cast<u64>(kGlintCardsHeaderSize) +
                         static_cast<u64>(kGlintCardsRecordSize) * card_count ||
        bytes.size() != file_size) {
        set_error(error, "glint cards: inconsistent header");
        return false;
    }
    (void)flags;

    std::vector<u8> hashed(bytes.begin(), bytes.end());
    for (u32 index = 0; index < 8; ++index) {
        hashed[kHeaderHashHiOffset + index] = 0u;
        hashed[kHeaderHashLoOffset + index] = 0u;
    }
    const Hash128 hash = hash128(hashed);
    if (hash.hi != hash_hi || hash.lo != hash_lo) {
        set_error(error, "glint cards: content hash mismatch");
        return false;
    }

    reader.seek(kGlintCardsHeaderSize);
    set.cards.reserve(card_count);
    for (u32 index = 0; index < card_count; ++index) {
        GlintCard card;
        u32 facing = 0;
        u32 instance_count = 0;
        u32 record_page_size = 0;
        u32 record_flags = 0;
        if (!reader.read_u32(facing) || !reader.read_u32(instance_count) || !reader.read_u32(record_page_size) ||
            !reader.read_u32(record_flags) || !reader.read_f32(card.center.x) ||
            !reader.read_f32(card.center.y) || !reader.read_f32(card.center.z) ||
            !reader.read_f32(card.depth) || !reader.read_f32(card.axis_u.x) ||
            !reader.read_f32(card.axis_u.y) || !reader.read_f32(card.axis_u.z) ||
            !reader.read_f32(card.extent_u) || !reader.read_f32(card.axis_v.x) ||
            !reader.read_f32(card.axis_v.y) || !reader.read_f32(card.axis_v.z) ||
            !reader.read_f32(card.extent_v) || !reader.read_f32(card.bounds_min.x) ||
            !reader.read_f32(card.bounds_min.y) || !reader.read_f32(card.bounds_min.z) ||
            !reader.read_f32(card.area) || !reader.read_f32(card.bounds_max.x) ||
            !reader.read_f32(card.bounds_max.y) || !reader.read_f32(card.bounds_max.z) ||
            !reader.read_f32(card.reserved)) {
            set_error(error, "glint cards: truncated card record");
            return false;
        }
        Vec3 expected_u;
        Vec3 expected_v;
        Vec3 expected_normal;
        if (!glint_card_facing_valid(facing)) {
            set_error(error, "glint cards: invalid facing");
            return false;
        }
        glint_card_basis(facing, expected_u, expected_v, expected_normal);
        const f32 basis_error = std::max({std::fabs(dot(card.axis_u, expected_u)),
                                          std::fabs(dot(card.axis_v, expected_v))});
        if (record_page_size != kGlintCardsPageSize || instance_count == 0 ||
            !std::isfinite(card.depth) || card.depth <= 0.0f || !std::isfinite(card.extent_u) ||
            card.extent_u < 0.0f || !std::isfinite(card.extent_v) || card.extent_v < 0.0f ||
            !std::isfinite(card.area) || card.area < 0.0f || basis_error < 0.999f) {
            set_error(error, "glint cards: invalid card record");
            return false;
        }
        card.facing = facing;
        card.instance_count = instance_count;
        card.page_size = record_page_size;
        card.flags = record_flags;
        set.cards.push_back(card);
    }
    return true;
}

bool load_glint_cards(const std::filesystem::path& path, GlintCardSet& set, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "glint cards: failed to open file");
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        set_error(error, "glint cards: empty file");
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) {
        set_error(error, "glint cards: failed to read file");
        return false;
    }
    return parse_glint_cards(bytes, set, error);
}

} // namespace whale::asset


