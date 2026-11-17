#include "whale/particles/EmitterAsset.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

namespace whale::particles {
namespace {

constexpr u32 kMaxStringLength = 4096;

class Writer {
public:
    [[nodiscard]] const std::vector<u8>& data() const noexcept { return data_; }
    [[nodiscard]] std::vector<u8> take() && { return std::move(data_); }

    void write_u8(u8 value) { data_.push_back(value); }

    void write_u16(u16 value) {
        write_u8(static_cast<u8>(value));
        write_u8(static_cast<u8>(value >> 8u));
    }

    void write_u32(u32 value) {
        write_u16(static_cast<u16>(value));
        write_u16(static_cast<u16>(value >> 16u));
    }

    void write_u64(u64 value) {
        write_u32(static_cast<u32>(value));
        write_u32(static_cast<u32>(value >> 32u));
    }

    void write_f32(f32 value) { write_u32(std::bit_cast<u32>(value)); }

    void write_string(const std::string& value) {
        write_u32(static_cast<u32>(value.size()));
        for (const char character : value) {
            write_u8(static_cast<u8>(character));
        }
    }

    void write_vec3(const Vec3& value) {
        write_f32(value.x);
        write_f32(value.y);
        write_f32(value.z);
    }

    void write_vec4(const Vec4& value) {
        write_f32(value.x);
        write_f32(value.y);
        write_f32(value.z);
        write_f32(value.w);
    }

    void patch_u32(usize offset, u32 value) {
        WHALE_ASSERT(offset + 4u <= data_.size(), "asset patch out of range");
        data_[offset + 0u] = static_cast<u8>(value);
        data_[offset + 1u] = static_cast<u8>(value >> 8u);
        data_[offset + 2u] = static_cast<u8>(value >> 16u);
        data_[offset + 3u] = static_cast<u8>(value >> 24u);
    }

private:
    std::vector<u8> data_;
};

class Reader {
public:
    explicit Reader(std::span<const u8> bytes) : bytes_(bytes) {}

    [[nodiscard]] usize remaining() const noexcept { return bytes_.size() - offset_; }
    [[nodiscard]] usize offset() const noexcept { return offset_; }

    bool read_u8(u8& value) {
        if (remaining() < 1u) {
            return false;
        }
        value = bytes_[offset_++];
        return true;
    }

    bool read_u16(u16& value) {
        u8 low = 0;
        u8 high = 0;
        if (!read_u8(low) || !read_u8(high)) {
            return false;
        }
        value = static_cast<u16>(low) | static_cast<u16>(static_cast<u16>(high) << 8u);
        return true;
    }

    bool read_u32(u32& value) {
        u16 low = 0;
        u16 high = 0;
        if (!read_u16(low) || !read_u16(high)) {
            return false;
        }
        value = static_cast<u32>(low) | (static_cast<u32>(high) << 16u);
        return true;
    }

    bool read_u64(u64& value) {
        u32 low = 0;
        u32 high = 0;
        if (!read_u32(low) || !read_u32(high)) {
            return false;
        }
        value = static_cast<u64>(low) | (static_cast<u64>(high) << 32u);
        return true;
    }

    bool read_f32(f32& value) {
        u32 bits = 0;
        if (!read_u32(bits)) {
            return false;
        }
        value = std::bit_cast<f32>(bits);
        return true;
    }

    bool read_string(std::string& value) {
        u32 length = 0;
        if (!read_u32(length) || length > kMaxStringLength || remaining() < length) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(bytes_.data() + offset_), length);
        offset_ += length;
        return true;
    }

    bool read_vec3(Vec3& value) { return read_f32(value.x) && read_f32(value.y) && read_f32(value.z); }

    bool read_vec4(Vec4& value) {
        return read_f32(value.x) && read_f32(value.y) && read_f32(value.z) && read_f32(value.w);
    }

private:
    std::span<const u8> bytes_;
    usize offset_ = 0;
};

void write_curve(Writer& writer, const ScalarCurve& curve) {
    writer.write_u32(static_cast<u32>(curve.size()));
    for (const ScalarCurveKey& key : curve.keys()) {
        writer.write_f32(key.time);
        writer.write_f32(key.value);
        writer.write_f32(key.in_tangent);
        writer.write_f32(key.out_tangent);
    }
}

bool read_curve(Reader& reader, ScalarCurve& curve) {
    u32 count = 0;
    if (!reader.read_u32(count) || count > kMaxCurveKeys) {
        return false;
    }
    curve.keys().clear();
    curve.keys().resize(count);
    for (ScalarCurveKey& key : curve.keys()) {
        if (!reader.read_f32(key.time) || !reader.read_f32(key.value) || !reader.read_f32(key.in_tangent) ||
            !reader.read_f32(key.out_tangent)) {
            return false;
        }
    }
    return true;
}

void write_gradient(Writer& writer, const ColorGradient& gradient) {
    writer.write_u32(static_cast<u32>(gradient.size()));
    for (const ColorKey& key : gradient.keys()) {
        writer.write_f32(key.time);
        writer.write_vec4(key.color);
    }
}

bool read_gradient(Reader& reader, ColorGradient& gradient) {
    u32 count = 0;
    if (!reader.read_u32(count) || count > kMaxCurveKeys) {
        return false;
    }
    gradient.keys().clear();
    gradient.keys().resize(count);
    for (ColorKey& key : gradient.keys()) {
        if (!reader.read_f32(key.time) || !reader.read_vec4(key.color)) {
            return false;
        }
    }
    return true;
}

void write_range(Writer& writer, const ScalarRange& range) {
    writer.write_f32(range.min);
    writer.write_f32(range.max);
    writer.write_u8(range.curve_enabled ? 1u : 0u);
    write_curve(writer, range.curve);
}

bool read_range(Reader& reader, ScalarRange& range) {
    u8 curve_enabled = 0;
    if (!reader.read_f32(range.min) || !reader.read_f32(range.max) || !reader.read_u8(curve_enabled)) {
        return false;
    }
    range.curve_enabled = curve_enabled != 0u;
    return read_curve(reader, range.curve);
}

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

bool require_finite(std::string* error, const char* label, f32 value) {
    if (!std::isfinite(value)) {
        return fail(error, std::format("{} must be finite", label));
    }
    return true;
}

bool require_range(std::string* error, const char* label, const ScalarRange& range, bool non_negative) {
    if (!require_finite(error, label, range.min) || !require_finite(error, label, range.max)) {
        return false;
    }
    if (range.max < range.min) {
        return fail(error, std::format("{} max must be >= min", label));
    }
    if (non_negative && range.min < 0.0f) {
        return fail(error, std::format("{} must be non-negative", label));
    }
    if (!range.curve.valid(error)) {
        return false;
    }
    return true;
}

} // namespace

const char* emission_shape_name(EmissionShape shape) noexcept {
    switch (shape) {
    case EmissionShape::Point:
        return "Point";
    case EmissionShape::Sphere:
        return "Sphere";
    case EmissionShape::Hemisphere:
        return "Hemisphere";
    case EmissionShape::Box:
        return "Box";
    case EmissionShape::Cone:
        return "Cone";
    case EmissionShape::Circle:
        return "Circle";
    }
    return "Unknown";
}

const char* particle_render_mode_name(ParticleRenderMode mode) noexcept {
    switch (mode) {
    case ParticleRenderMode::Billboard:
        return "Billboard";
    case ParticleRenderMode::Mesh:
        return "Mesh";
    }
    return "Unknown";
}

const char* particle_sort_mode_name(ParticleSortMode mode) noexcept {
    switch (mode) {
    case ParticleSortMode::None:
        return "None";
    case ParticleSortMode::BackToFront:
        return "BackToFront";
    case ParticleSortMode::FrontToBack:
        return "FrontToBack";
    case ParticleSortMode::ByMaterial:
        return "ByMaterial";
    }
    return "Unknown";
}

void normalize_emitter_asset(EmitterAsset& asset) {
    std::stable_sort(asset.bursts.begin(), asset.bursts.end(),
                     [](const ParticleBurst& a, const ParticleBurst& b) { return a.time < b.time; });
    asset.emission_rate.curve.normalize();
    asset.lifetime.curve.normalize();
    asset.initial_speed.curve.normalize();
    asset.initial_size.curve.normalize();
    asset.rotation.curve.normalize();
    asset.angular_velocity.curve.normalize();
    asset.size_over_life.normalize();
    asset.color_over_life.normalize();
    // Playback type is derived from authored fields; recompute it here so a
    // normalize/edit cycle cannot leave a stale cache behind. Non-fatal:
    // degenerate inputs simply resolve to Undefined with a warning.
    refresh_playback_resolution(asset);
}

bool validate_emitter_asset(const EmitterAsset& asset, std::string* error) {
    if (asset.name.size() > kMaxStringLength) {
        return fail(error, "asset name is too long");
    }
    if (!require_finite(error, "duration", asset.duration)) {
        return false;
    }
    if (asset.duration < 0.0f) {
        return fail(error, "duration must be >= 0 (0 means infinite)");
    }
    if (!require_finite(error, "start delay", asset.start_delay)) {
        return false;
    }
    if (asset.start_delay < 0.0f) {
        return fail(error, "start delay must be >= 0");
    }
    if (asset.max_particles == 0u || asset.max_particles > kMaxEmitterParticles) {
        return fail(error, std::format("max_particles must be in [1, {}]", kMaxEmitterParticles));
    }

    if (!require_range(error, "emission rate", asset.emission_rate, true) ||
        !require_range(error, "lifetime", asset.lifetime, true) ||
        !require_range(error, "initial speed", asset.initial_speed, true) ||
        !require_range(error, "initial size", asset.initial_size, true) ||
        !require_range(error, "rotation", asset.rotation, false) ||
        !require_range(error, "angular velocity", asset.angular_velocity, false)) {
        return false;
    }
    if (asset.lifetime.min <= 0.0f) {
        return fail(error, "lifetime must be greater than zero");
    }
    if (asset.bursts.size() > kMaxBursts) {
        return fail(error, std::format("at most {} bursts are supported", kMaxBursts));
    }
    for (usize index = 0; index < asset.bursts.size(); ++index) {
        const ParticleBurst& burst = asset.bursts[index];
        if (!require_finite(error, "burst time", burst.time) || burst.time < 0.0f) {
            return fail(error, std::format("burst {} time must be >= 0", index));
        }
        if (burst.count_max < burst.count_min) {
            return fail(error, std::format("burst {} count_max must be >= count_min", index));
        }
        if (!require_finite(error, "burst interval", burst.interval) || burst.interval < 0.0f) {
            return fail(error, std::format("burst {} interval must be >= 0", index));
        }
        if (burst.cycles != 1u && burst.interval <= 0.0f) {
            return fail(error, std::format("burst {} needs a positive interval when repeating", index));
        }
    }

    if (!require_finite(error, "gravity x", asset.gravity.x) ||
        !require_finite(error, "gravity y", asset.gravity.y) ||
        !require_finite(error, "gravity z", asset.gravity.z)) {
        return false;
    }
    if (!require_finite(error, "drag", asset.drag) || asset.drag < 0.0f) {
        return fail(error, "drag must be >= 0");
    }
    if (!require_finite(error, "friction", asset.friction) || asset.friction < 0.0f ||
        asset.friction > 1.0f) {
        return fail(error, "friction must be in [0, 1]");
    }

    if (asset.shape > EmissionShape::Circle) {
        return fail(error, "invalid emission shape");
    }
    if (!require_finite(error, "direction x", asset.direction.x) ||
        !require_finite(error, "direction y", asset.direction.y) ||
        !require_finite(error, "direction z", asset.direction.z)) {
        return false;
    }
    if (length_squared(asset.direction) <= kEpsilon) {
        return fail(error, "direction must not be zero");
    }
    if (!require_finite(error, "shape extents x", asset.shape_extents.x) ||
        !require_finite(error, "shape extents y", asset.shape_extents.y) ||
        !require_finite(error, "shape extents z", asset.shape_extents.z) || asset.shape_extents.x < 0.0f ||
        asset.shape_extents.y < 0.0f || asset.shape_extents.z < 0.0f) {
        return fail(error, "shape extents must be finite and non-negative");
    }
    if (!require_finite(error, "shape radius", asset.shape_radius) || asset.shape_radius < 0.0f) {
        return fail(error, "shape radius must be >= 0");
    }
    if (!require_finite(error, "cone angle", asset.cone_angle_deg) || asset.cone_angle_deg < 0.0f ||
        asset.cone_angle_deg > 180.0f) {
        return fail(error, "cone angle must be in [0, 180]");
    }
    if (!require_finite(error, "spread", asset.spread_deg) || asset.spread_deg < 0.0f ||
        asset.spread_deg > 180.0f) {
        return fail(error, "spread must be in [0, 180]");
    }

    if (!asset.size_over_life.valid(error)) {
        return false;
    }
    for (const ScalarCurveKey& key : asset.size_over_life.keys()) {
        if (key.value < 0.0f) {
            return fail(error, "size over life must be non-negative");
        }
    }
    if (!asset.color_over_life.valid(error)) {
        return false;
    }
    if (!require_finite(error, "tint red", asset.tint.x) ||
        !require_finite(error, "tint green", asset.tint.y) ||
        !require_finite(error, "tint blue", asset.tint.z) ||
        !require_finite(error, "tint alpha", asset.tint.w)) {
        return false;
    }
    if (asset.render_mode > ParticleRenderMode::Mesh) {
        return fail(error, "invalid render mode");
    }
    if (asset.sort_mode > ParticleSortMode::ByMaterial) {
        return fail(error, "invalid sort mode");
    }
    if (asset.render_mode == ParticleRenderMode::Mesh && asset.mesh == 0u) {
        return fail(error, "mesh render mode requires a non-zero mesh handle");
    }
    if (!require_finite(error, "cull distance", asset.cull_distance) || asset.cull_distance < 0.0f) {
        return fail(error, "cull distance must be >= 0");
    }
    return true;
}

bool EmitterAsset::operator==(const EmitterAsset& other) const {
    const auto same_vec3 = [](const Vec3& a, const Vec3& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    };
    const auto same_vec4 = [](const Vec4& a, const Vec4& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
    };
    return name == other.name && duration == other.duration && looping == other.looping &&
           start_delay == other.start_delay && emission_rate == other.emission_rate &&
           bursts == other.bursts && max_particles == other.max_particles && lifetime == other.lifetime &&
           initial_speed == other.initial_speed && initial_size == other.initial_size &&
           rotation == other.rotation && angular_velocity == other.angular_velocity &&
           same_vec3(gravity, other.gravity) && drag == other.drag && friction == other.friction &&
           shape == other.shape && same_vec3(direction, other.direction) &&
           same_vec3(shape_extents, other.shape_extents) && shape_radius == other.shape_radius &&
           cone_angle_deg == other.cone_angle_deg && spread_deg == other.spread_deg &&
           size_over_life == other.size_over_life && color_over_life == other.color_over_life &&
           same_vec4(tint, other.tint) && render_mode == other.render_mode && sort_mode == other.sort_mode &&
           material == other.material && mesh == other.mesh && cull_distance == other.cull_distance &&
           priority == other.priority && random_seed == other.random_seed && playback_mode == other.playback_mode;
}

std::vector<u8> encode_emitter_asset(const EmitterAsset& asset) {
    Writer writer;
    writer.write_u32(kEmitterAssetMagic);
    writer.write_u16(static_cast<u16>(kEmitterAssetMajor));
    writer.write_u16(static_cast<u16>(kEmitterAssetMinor));
    const usize payload_size_offset = writer.data().size();
    writer.write_u32(0u);
    const usize payload_start = writer.data().size();

    writer.write_string(asset.name);
    writer.write_f32(asset.duration);
    writer.write_u8(asset.looping ? 1u : 0u);
    writer.write_f32(asset.start_delay);
    write_range(writer, asset.emission_rate);
    writer.write_u32(static_cast<u32>(asset.bursts.size()));
    for (const ParticleBurst& burst : asset.bursts) {
        writer.write_f32(burst.time);
        writer.write_u32(burst.count_min);
        writer.write_u32(burst.count_max);
        writer.write_u32(burst.cycles);
        writer.write_f32(burst.interval);
    }
    writer.write_u32(asset.max_particles);
    write_range(writer, asset.lifetime);
    write_range(writer, asset.initial_speed);
    write_range(writer, asset.initial_size);
    write_range(writer, asset.rotation);
    write_range(writer, asset.angular_velocity);
    writer.write_vec3(asset.gravity);
    writer.write_f32(asset.drag);
    writer.write_f32(asset.friction);
    writer.write_u8(static_cast<u8>(asset.shape));
    writer.write_vec3(asset.direction);
    writer.write_vec3(asset.shape_extents);
    writer.write_f32(asset.shape_radius);
    writer.write_f32(asset.cone_angle_deg);
    writer.write_f32(asset.spread_deg);
    write_curve(writer, asset.size_over_life);
    write_gradient(writer, asset.color_over_life);
    writer.write_vec4(asset.tint);
    writer.write_u8(static_cast<u8>(asset.render_mode));
    writer.write_u8(static_cast<u8>(asset.sort_mode));
    writer.write_u32(asset.material);
    writer.write_u32(asset.mesh);
    writer.write_f32(asset.cull_distance);
    writer.write_u32(asset.priority);
    writer.write_u64(asset.random_seed);

    const u32 payload_size = static_cast<u32>(writer.data().size() - payload_start);
    writer.patch_u32(payload_size_offset, payload_size);
    return std::move(writer).take();
}

bool decode_emitter_asset(std::span<const u8> bytes, EmitterAsset& asset, std::string* error) {
    Reader reader(bytes);
    u32 magic = 0;
    u16 major = 0;
    u16 minor = 0;
    u32 payload_size = 0;
    if (!reader.read_u32(magic) || !reader.read_u16(major) || !reader.read_u16(minor) ||
        !reader.read_u32(payload_size)) {
        return fail(error, "truncated emitter asset header");
    }
    if (magic != kEmitterAssetMagic) {
        return fail(error, "not an emitter asset (bad magic)");
    }
    if (major != kEmitterAssetMajor) {
        return fail(error, std::format("unsupported emitter asset major version {}", major));
    }
    if (minor > kEmitterAssetMinor) {
        return fail(error, std::format("unsupported emitter asset minor version {}", minor));
    }
    if (payload_size != reader.remaining()) {
        return fail(error, "emitter asset payload size mismatch");
    }

    EmitterAsset decoded;
    u8 looping = 0;
    u32 burst_count = 0;
    if (!reader.read_string(decoded.name) || !reader.read_f32(decoded.duration) || !reader.read_u8(looping) ||
        !reader.read_f32(decoded.start_delay) || !read_range(reader, decoded.emission_rate) ||
        !reader.read_u32(burst_count) || burst_count > kMaxBursts) {
        return fail(error, "malformed emitter asset");
    }
    decoded.looping = looping != 0u;
    decoded.bursts.resize(burst_count);
    for (ParticleBurst& burst : decoded.bursts) {
        if (!reader.read_f32(burst.time) || !reader.read_u32(burst.count_min) ||
            !reader.read_u32(burst.count_max) || !reader.read_u32(burst.cycles) ||
            !reader.read_f32(burst.interval)) {
            return fail(error, "malformed emitter burst");
        }
    }

    u8 shape = 0;
    u8 render_mode = 0;
    u8 sort_mode = 0;
    if (!reader.read_u32(decoded.max_particles) || !read_range(reader, decoded.lifetime) ||
        !read_range(reader, decoded.initial_speed) || !read_range(reader, decoded.initial_size) ||
        !read_range(reader, decoded.rotation) || !read_range(reader, decoded.angular_velocity) ||
        !reader.read_vec3(decoded.gravity) || !reader.read_f32(decoded.drag)) {
        return fail(error, "malformed emitter asset payload");
    }
    // v1.1 appends friction; older payloads keep the zero-initialized default.
    if (minor >= 1u && !reader.read_f32(decoded.friction)) {
        return fail(error, "malformed emitter friction");
    }
    if (!reader.read_u8(shape) || !reader.read_vec3(decoded.direction) ||
        !reader.read_vec3(decoded.shape_extents) || !reader.read_f32(decoded.shape_radius) ||
        !reader.read_f32(decoded.cone_angle_deg) || !reader.read_f32(decoded.spread_deg) ||
        !read_curve(reader, decoded.size_over_life) || !read_gradient(reader, decoded.color_over_life) ||
        !reader.read_vec4(decoded.tint) || !reader.read_u8(render_mode) || !reader.read_u8(sort_mode) ||
        !reader.read_u32(decoded.material) || !reader.read_u32(decoded.mesh) ||
        !reader.read_f32(decoded.cull_distance) || !reader.read_u32(decoded.priority) ||
        !reader.read_u64(decoded.random_seed)) {
        return fail(error, "malformed emitter asset payload");
    }

    if (shape > static_cast<u8>(EmissionShape::Circle) ||
        render_mode > static_cast<u8>(ParticleRenderMode::Mesh) ||
        sort_mode > static_cast<u8>(ParticleSortMode::ByMaterial)) {
        return fail(error, "invalid enum in emitter asset");
    }
    decoded.shape = static_cast<EmissionShape>(shape);
    decoded.render_mode = static_cast<ParticleRenderMode>(render_mode);
    decoded.sort_mode = static_cast<ParticleSortMode>(sort_mode);

    if (!validate_emitter_asset(decoded, error)) {
        return false;
    }
    // Binary payloads never carry playback mode; decode resets it to Auto and
    // recomputes the in-memory cache. Resolution failures are warnings only.
    refresh_playback_resolution(decoded);
    asset = std::move(decoded);
    return true;
}

} // namespace whale::particles
