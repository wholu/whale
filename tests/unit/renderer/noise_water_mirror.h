#pragma once

// Shared double-precision mirrors of shaders/glsl/include/noise.glsl (noise_mirror)
// and shaders/glsl/include/water.glsl (water_mirror). Statement-for-statement with
// the GLSL: three consumers include this header —
//   * tests/unit/renderer/test_noise_library.cpp pins the noise contract,
//   * tests/unit/renderer/test_water_waves.cpp pins the water contract,
//   * tests/unit/renderer/test_noise_water_gpu.cpp compares the GPU evaluation of
//     both libraries (tests/shaders/noise_water_probe.comp) against these mirrors.
// A change on either the GLSL or the mirror side must fail a test here.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace noise_mirror {

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

// Mirror of noise.glsl noise_hash3. uint32 arithmetic wraps exactly like the GLSL.
struct UVec3 {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t z = 0;
};

inline UVec3 hash3(uint32_t vx, uint32_t vy, uint32_t vz) {
    vx = vx * 1664525u + 1013904223u;
    vy = vy * 1664525u + 1013904223u;
    vz = vz * 1664525u + 1013904223u;
    vx += vy * vz;
    vy += vz * vx;
    vz += vx * vy;
    vx += vy * vz;
    vy += vz * vx;
    vz += vx * vy;
    return {vx >> 16u, vy >> 16u, vz >> 16u};
}

inline double hash01(uint32_t vx, uint32_t vy, uint32_t vz) {
    return static_cast<double>(hash3(vx, vy, vz).x) * (1.0 / 65536.0);
}

inline double ramp(double t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

inline double ramp_derivative(double t) {
    return t * t * (t * (t * 30.0 - 60.0) + 30.0);
}

inline Vec3 tile_wrap(const Vec3& iv, const Vec3& repeat_size) {
    Vec3 wrapped;
    wrapped.x = repeat_size.x > 0.0 ? std::fmod(iv.x, repeat_size.x) : iv.x;
    wrapped.y = repeat_size.y > 0.0 ? std::fmod(iv.y, repeat_size.y) : iv.y;
    wrapped.z = repeat_size.z > 0.0 ? std::fmod(iv.z, repeat_size.z) : iv.z;
    return wrapped;
}

inline double gradient_corner(double seed, const Vec3& offset) {
    const UVec3 rand = hash3(static_cast<uint32_t>(static_cast<int32_t>(seed)), 0u, 0u);
    const double dx = static_cast<double>(rand.x & 0x8000u) * (1.0 / 0x4000) - 1.0;
    const double dy = static_cast<double>(rand.y & 0x4000u) * (1.0 / 0x2000) - 1.0;
    const double dz = static_cast<double>(rand.z & 0x2000u) * (1.0 / 0x1000) - 1.0;
    return dx * offset.x + dy * offset.y + dz * offset.z;
}

inline double gradient3(const Vec3& v, double seed) {
    const double ix = std::floor(v.x);
    const double iy = std::floor(v.y);
    const double iz = std::floor(v.z);
    const double fx = v.x - ix;
    const double fy = v.y - iy;
    const double fz = v.z - iz;
    const double seed000 = ix * 19.0 + iy * 47.0 + iz * 101.0 + seed;

    const double n000 = gradient_corner(seed000, {fx, fy, fz});
    const double n100 = gradient_corner(seed000 + 19.0, {fx - 1.0, fy, fz});
    const double n010 = gradient_corner(seed000 + 47.0, {fx, fy - 1.0, fz});
    const double n110 = gradient_corner(seed000 + 66.0, {fx - 1.0, fy - 1.0, fz});
    const double n001 = gradient_corner(seed000 + 101.0, {fx, fy, fz - 1.0});
    const double n101 = gradient_corner(seed000 + 120.0, {fx - 1.0, fy, fz - 1.0});
    const double n011 = gradient_corner(seed000 + 148.0, {fx, fy - 1.0, fz - 1.0});
    const double n111 = gradient_corner(seed000 + 167.0, {fx - 1.0, fy - 1.0, fz - 1.0});

    const double wx = ramp(fx);
    const double wy = ramp(fy);
    const double wz = ramp(fz);
    const double i = (n000 + (n100 - n000) * wx) +
                     ((n010 + (n110 - n010) * wx) - (n000 + (n100 - n000) * wx)) * wy;
    const double j = (n001 + (n101 - n001) * wx) +
                     ((n011 + (n111 - n011) * wx) - (n001 + (n101 - n001) * wx)) * wy;
    return i + (j - i) * wz;
}

inline double gradient2(double vx, double vy, double seed) {
    return gradient3({vx, vy, 0.0}, seed);
}

inline double value3(const Vec3& v, double seed) {
    const double ix = std::floor(v.x);
    const double iy = std::floor(v.y);
    const double iz = std::floor(v.z);
    const double fx = v.x - ix;
    const double fy = v.y - iy;
    const double fz = v.z - iz;
    const double seed000 = ix * 19.0 + iy * 47.0 + iz * 101.0 + seed;

    const auto at = [seed000](double dx, double dy, double dz) {
        const double s = seed000 + dx * 19.0 + dy * 47.0 + dz * 101.0;
        return hash01(static_cast<uint32_t>(static_cast<int32_t>(s)), 0u, 0u);
    };
    const double c000 = at(0.0, 0.0, 0.0);
    const double c100 = at(1.0, 0.0, 0.0);
    const double c010 = at(0.0, 1.0, 0.0);
    const double c110 = at(1.0, 1.0, 0.0);
    const double c001 = at(0.0, 0.0, 1.0);
    const double c101 = at(1.0, 0.0, 1.0);
    const double c011 = at(0.0, 1.0, 1.0);
    const double c111 = at(1.0, 1.0, 1.0);

    const double wx = ramp(fx);
    const double wy = ramp(fy);
    const double wz = ramp(fz);
    const double i = (c000 + (c100 - c000) * wx) +
                     ((c010 + (c110 - c010) * wx) - (c000 + (c100 - c000) * wx)) * wy;
    const double j = (c001 + (c101 - c001) * wx) +
                     ((c011 + (c111 - c011) * wx) - (c001 + (c101 - c001) * wx)) * wy;
    return i + (j - i) * wz;
}

inline double simplex3(const Vec3& v, double seed) {
    const double skew = (v.x + v.y + v.z) / 3.0;
    const double tx = std::floor(v.x + skew);
    const double ty = std::floor(v.y + skew);
    const double tz = std::floor(v.z + skew);
    const double unskew = (tx + ty + tz) / 6.0;
    const double bx = tx - unskew;
    const double by = ty - unskew;
    const double bz = tz - unskew;

    const double fx = v.x - bx;
    const double fy = v.y - by;
    const double fz = v.z - bz;

    // step(f.yzx, f.xyz) then 1 - g.zxy.
    const double gx = fx >= fy ? 1.0 : 0.0;
    const double gy = fy >= fz ? 1.0 : 0.0;
    const double gz = fz >= fx ? 1.0 : 0.0;
    const double hx = 1.0 - gz;
    const double hy = 1.0 - gx;
    const double hz = 1.0 - gy;
    const double a1x = std::min(gx, hx) - 1.0 / 6.0;
    const double a1y = std::min(gy, hy) - 1.0 / 6.0;
    const double a1z = std::min(gz, hz) - 1.0 / 6.0;
    const double a2x = std::max(gx, hx) - 1.0 / 3.0;
    const double a2y = std::max(gy, hy) - 1.0 / 3.0;
    const double a2z = std::max(gz, hz) - 1.0 / 3.0;

    const Vec3 corners[4] = {
        {bx, by, bz},
        {bx + a1x, by + a1y, bz + a1z},
        {bx + a2x, by + a2y, bz + a2z},
        {bx + 0.5, by + 0.5, bz + 0.5},
    };

    const double scale = 1024.0 / 375.0;
    double sum = 0.0;
    for (const Vec3& corner : corners) {
        const double ox = v.x - corner.x;
        const double oy = v.y - corner.y;
        const double oz = v.z - corner.z;
        const double d = ox * ox + oy * oy + oz * oz;
        const double s = std::clamp(2.0 * d, 0.0, 1.0);
        const double weight = scale + s * (-3.0 * scale + s * (3.0 * scale - s * scale));
        const auto stable = [](double c) { return std::floor(c * 6.0 + 0.5); };
        const double corner_seed =
            stable(corner.x) * 19.0 + stable(corner.y) * 47.0 + stable(corner.z) * 101.0 + seed;
        sum += weight * gradient_corner(corner_seed, {ox, oy, oz});
    }
    return sum;
}

inline double fbm(const Vec3& p, double seed, int octaves, double gain, double lacunarity) {
    double sum = 0.0;
    double amplitude = 1.0;
    double total = 0.0;
    Vec3 point = p;
    for (int octave = 0; octave < octaves; ++octave) {
        sum += gradient3(point, seed + static_cast<double>(octave)) * amplitude;
        total += amplitude;
        point.x *= lacunarity;
        point.y *= lacunarity;
        point.z *= lacunarity;
        amplitude *= gain;
    }
    return sum / (total > 1.0e-6 ? total : 1.0e-6);
}

inline double ridged(const Vec3& p, double seed, int octaves, double gain, double lacunarity) {
    double sum = 0.0;
    double amplitude = 1.0;
    double total = 0.0;
    Vec3 point = p;
    for (int octave = 0; octave < octaves; ++octave) {
        const double n = 1.0 - std::abs(gradient3(point, seed + static_cast<double>(octave)));
        sum += n * n * amplitude;
        total += amplitude;
        point.x *= lacunarity;
        point.y *= lacunarity;
        point.z *= lacunarity;
        amplitude *= gain;
    }
    return sum / (total > 1.0e-6 ? total : 1.0e-6);
}

inline double billow(const Vec3& p, double seed, int octaves, double gain, double lacunarity) {
    double sum = 0.0;
    double amplitude = 1.0;
    double total = 0.0;
    Vec3 point = p;
    for (int octave = 0; octave < octaves; ++octave) {
        sum += std::abs(gradient3(point, seed + static_cast<double>(octave))) * amplitude;
        total += amplitude;
        point.x *= lacunarity;
        point.y *= lacunarity;
        point.z *= lacunarity;
        amplitude *= gain;
    }
    return sum / (total > 1.0e-6 ? total : 1.0e-6);
}

inline Vec3 warp(const Vec3& p, double seed, double amount, int octaves) {
    const double warp_seed = seed + 977.0;
    Vec3 out;
    out.x = p.x + amount * fbm({p.x + 0.0, p.y + 123.456, p.z + 123.456}, warp_seed, octaves, 0.5, 2.0);
    out.y = p.y + amount * fbm({p.x + 123.456, p.y + 456.123, p.z + 0.0}, warp_seed, octaves, 0.5, 2.0);
    out.z = p.z + amount * fbm({p.x + 456.123, p.y + 456.123, p.z + 0.0}, warp_seed, octaves, 0.5, 2.0);
    return out;
}

inline double wind_gust(double world_x, double world_z, double time, double dir_x, double dir_z,
                 double speed, double scale, double seed) {
    const double sx = world_x * scale - dir_x * (time * speed);
    const double sy = world_z * scale - dir_z * (time * speed);
    const double field = fbm({sx, sy, 0.0}, seed, 3, 0.5, 2.0);
    return std::clamp(0.5 + 0.5 * field, 0.0, 1.0);
}

inline double gradient3_tiled(const Vec3& v, double seed, const Vec3& repeat_size) {
    const double ix = std::floor(v.x);
    const double iy = std::floor(v.y);
    const double iz = std::floor(v.z);
    const double fx = v.x - ix;
    const double fy = v.y - iy;
    const double fz = v.z - iz;
    const Vec3 wrapped = tile_wrap({ix, iy, iz}, repeat_size);
    const double seed000 = wrapped.x * 19.0 + wrapped.y * 47.0 + wrapped.z * 101.0 + seed;

    const auto corner_seed = [&repeat_size](double cx, double cy, double cz) {
        const Vec3 w = tile_wrap({cx, cy, cz}, repeat_size);
        return w.x * 19.0 + w.y * 47.0 + w.z * 101.0;
    };

    const double n000 = gradient_corner(seed000, {fx, fy, fz});
    const double n100 = gradient_corner(corner_seed(ix + 1.0, iy, iz) + seed, {fx - 1.0, fy, fz});
    const double n010 = gradient_corner(corner_seed(ix, iy + 1.0, iz) + seed, {fx, fy - 1.0, fz});
    const double n110 = gradient_corner(corner_seed(ix + 1.0, iy + 1.0, iz) + seed, {fx - 1.0, fy - 1.0, fz});
    const double n001 = gradient_corner(corner_seed(ix, iy, iz + 1.0) + seed, {fx, fy, fz - 1.0});
    const double n101 = gradient_corner(corner_seed(ix + 1.0, iy, iz + 1.0) + seed, {fx - 1.0, fy, fz - 1.0});
    const double n011 = gradient_corner(corner_seed(ix, iy + 1.0, iz + 1.0) + seed, {fx, fy - 1.0, fz - 1.0});
    const double n111 = gradient_corner(corner_seed(ix + 1.0, iy + 1.0, iz + 1.0) + seed, {fx - 1.0, fy - 1.0, fz - 1.0});

    const double wx = ramp(fx);
    const double wy = ramp(fy);
    const double wz = ramp(fz);
    const double i = (n000 + (n100 - n000) * wx) +
                     ((n010 + (n110 - n010) * wx) - (n000 + (n100 - n000) * wx)) * wy;
    const double j = (n001 + (n101 - n001) * wx) +
                     ((n011 + (n111 - n011) * wx) - (n001 + (n101 - n001) * wx)) * wy;
    return i + (j - i) * wz;
}

inline double gradient2_tiled(double vx, double vy, double seed, double rx, double ry) {
    return gradient3_tiled({vx, vy, 0.0}, seed, {rx, ry, 0.0});
}

} // namespace noise_mirror

namespace water_mirror {

constexpr double kGravity = 9.81;
constexpr double kSteepnessThreshold = 50.0;
constexpr double kPi = 3.14159265358979;

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct WaveSample {
    Vec2 slope_xz;
    double slope_up = 0.0;
    Vec3 wpo;
    double crest = 0.0;
};

// Mirror of water.glsl water_dispersion.
inline Vec2 dispersion(double wavelength, double gravity) {
    const double k = 2.0 * kPi / (wavelength > 1.0e-4 ? wavelength : 1.0e-4);
    return {k, std::sqrt(k * gravity)};
}

// Mirror of water.glsl water_add_wave.
inline void add_wave(WaveSample& sample, Vec2 direction, double wavelength, double amplitude,
              double steepness, Vec2 world_xz, double time, double gravity) {
    const Vec2 d = dispersion(wavelength, gravity);
    const double phase = d.x * (direction.x * world_xz.x + direction.y * world_xz.y) - d.y * time;
    const double sin_phase = std::sin(phase);
    const double cos_phase = std::cos(phase);

    const double k_a = amplitude * d.x;
    const double q = steepness / (k_a > 1.0e-6 ? k_a : 1.0e-6);

    sample.wpo.x += -q * sin_phase * direction.x * amplitude;
    sample.wpo.z += -q * sin_phase * direction.y * amplitude;
    sample.wpo.y += cos_phase * amplitude;
    sample.slope_xz.x += sin_phase * k_a * direction.x;
    sample.slope_xz.y += sin_phase * k_a * direction.y;
    sample.slope_up += cos_phase * steepness *
                       std::min(amplitude * kSteepnessThreshold /
                                    (wavelength > 1.0e-4 ? wavelength : 1.0e-4),
                                1.0);
    sample.crest += steepness * (cos_phase > 0.0 ? cos_phase : 0.0);
}

// Mirror of water.glsl water_depth_attenuation.
inline double depth_attenuation(double depth, double mask_depth, double wave_count) {
    const double strength =
        std::exp(-std::max(depth, 0.0) / ((mask_depth * 0.5) > 1.0e-4 ? mask_depth * 0.5 : 1.0e-4));
    return std::clamp(1.0 - strength, 0.0, 1.0) * std::clamp(wave_count, 0.0, 1.0);
}

// CPU host half of the GPU buffer: waves packed as (dir.x, dir.z, wavelength,
// amplitude), (steepness, band, 0, 0) — two vec4 words per wave.
inline std::vector<std::array<double, 4>> pack_waves(
    const std::vector<std::array<double, 8>>& waves) {
    std::vector<std::array<double, 4>> words;
    words.reserve(waves.size() * 2);
    for (const std::array<double, 8>& wave : waves) {
        words.push_back({wave[0], wave[1], wave[2], wave[3]});
        words.push_back({wave[4], wave[5], 0.0, 0.0});
    }
    return words;
}

// Mirror of water.glsl water_gerstner_waves over the packed word list.
inline WaveSample gerstner_waves(const std::vector<std::array<double, 4>>& words, int first, int count,
                          int band, Vec2 world_xz, double time, double depth, double mask_depth,
                          double gravity) {
    WaveSample sample;
    for (int index = 0; index < count; ++index) {
        const int base = (first + index) * 2;
        const double dir_x = words[static_cast<size_t>(base)][0];
        const double dir_z = words[static_cast<size_t>(base)][1];
        const double wavelength = words[static_cast<size_t>(base)][2];
        const double amplitude = words[static_cast<size_t>(base)][3];
        const double steepness = words[static_cast<size_t>(base + 1)][0];
        const double wave_band = words[static_cast<size_t>(base + 1)][1];

        if (band >= 0 && static_cast<int>(wave_band) != band) {
            continue;
        }

        const double length = std::sqrt(dir_x * dir_x + dir_z * dir_z);
        add_wave(sample, {dir_x / length, dir_z / length}, wavelength, amplitude, steepness,
                 world_xz, time, gravity);
    }

    const double attenuation = depth_attenuation(depth, mask_depth, static_cast<double>(count));
    sample.slope_xz.x *= attenuation;
    sample.slope_xz.y *= attenuation;
    sample.slope_up *= attenuation;
    sample.wpo.x *= attenuation;
    sample.wpo.y *= attenuation;
    sample.wpo.z *= attenuation;
    sample.crest *= attenuation;
    return sample;
}

// Mirror of water.glsl water_reconstruct_normal.
inline Vec3 reconstruct_normal(const WaveSample& sample) {
    const double up = 1.0 - sample.slope_up;
    const double length = std::sqrt(sample.slope_xz.x * sample.slope_xz.x + up * up +
                                    sample.slope_xz.y * sample.slope_xz.y);
    return {sample.slope_xz.x / length, up / length, sample.slope_xz.y / length};
}

} // namespace water_mirror
