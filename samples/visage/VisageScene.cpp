#include "VisageScene.h"

#include "whale/core/Log.h"
#include "whale/math/Quat.h"
#include "whale/math/Transform.h"
#include "whale/renderer/FaceShading.h"
#include "whale/renderer/PbrMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace whale::visage_demo {
namespace {

constexpr f32 kHeadRadiusX = 0.105f;
constexpr f32 kHeadRadiusY = 0.155f;
constexpr f32 kHeadRadiusZ = 0.115f;
constexpr f32 kEyeRadius = 0.030f;
constexpr Vec3 kEyeLeftCenter{-0.046f, 0.018f, 0.100f};
constexpr Vec3 kEyeRightCenter{0.046f, 0.018f, 0.100f};
constexpr f32 kMouthCenterY = -0.070f;
constexpr f32 kMouthCenterZ = 0.104f;
constexpr f32 kPanelTextureSize = 1024.0f;
constexpr f32 kPanelRowStart = 84.0f;
constexpr f32 kPanelRowHeight = 19.0f;
constexpr f32 kPanelTrackStart = 300.0f;
constexpr f32 kPanelTrackEnd = 1000.0f;

[[nodiscard]] f32 saturate(f32 value) {
    return std::min(std::max(value, 0.0f), 1.0f);
}

[[nodiscard]] f32 smoothstep01(f32 value) {
    const f32 t = saturate(value);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] f32 gaussian(f32 x, f32 y, f32 cx, f32 cy, f32 sx, f32 sy) {
    const f32 dx = (x - cx) / std::max(sx, 1.0e-5f);
    const f32 dy = (y - cy) / std::max(sy, 1.0e-5f);
    return std::exp(-(dx * dx + dy * dy));
}

// --- bitmap font -----------------------------------------------------------

struct Glyph {
    char character;
    u8 rows[7];
};

constexpr Glyph kGlyphs[] = {
    {'A', {0b01110, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001}},
    {'B', {0b11110, 0b10001, 0b10001, 0b11110, 0b10001, 0b10001, 0b11110}},
    {'C', {0b01110, 0b10001, 0b10000, 0b10000, 0b10000, 0b10001, 0b01110}},
    {'D', {0b11110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b11110}},
    {'E', {0b11111, 0b10000, 0b10000, 0b11110, 0b10000, 0b10000, 0b11111}},
    {'F', {0b11111, 0b10000, 0b10000, 0b11110, 0b10000, 0b10000, 0b10000}},
    {'G', {0b01110, 0b10001, 0b10000, 0b10111, 0b10001, 0b10001, 0b01111}},
    {'H', {0b10001, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001}},
    {'I', {0b01110, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}},
    {'J', {0b00111, 0b00010, 0b00010, 0b00010, 0b00010, 0b10010, 0b01100}},
    {'K', {0b10001, 0b10010, 0b10100, 0b11000, 0b10100, 0b10010, 0b10001}},
    {'L', {0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b10000, 0b11111}},
    {'M', {0b10001, 0b11011, 0b10101, 0b10101, 0b10001, 0b10001, 0b10001}},
    {'N', {0b10001, 0b11001, 0b10101, 0b10011, 0b10001, 0b10001, 0b10001}},
    {'O', {0b01110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110}},
    {'P', {0b11110, 0b10001, 0b10001, 0b11110, 0b10000, 0b10000, 0b10000}},
    {'Q', {0b01110, 0b10001, 0b10001, 0b10001, 0b10101, 0b10010, 0b01101}},
    {'R', {0b11110, 0b10001, 0b10001, 0b11110, 0b10100, 0b10010, 0b10001}},
    {'S', {0b01111, 0b10000, 0b10000, 0b01110, 0b00001, 0b00001, 0b11110}},
    {'T', {0b11111, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100}},
    {'U', {0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110}},
    {'V', {0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01010, 0b00100}},
    {'W', {0b10001, 0b10001, 0b10001, 0b10101, 0b10101, 0b11011, 0b10001}},
    {'X', {0b10001, 0b10001, 0b01010, 0b00100, 0b01010, 0b10001, 0b10001}},
    {'Y', {0b10001, 0b10001, 0b01010, 0b00100, 0b00100, 0b00100, 0b00100}},
    {'Z', {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b10000, 0b11111}},
    {'0', {0b01110, 0b10001, 0b10011, 0b10101, 0b11001, 0b10001, 0b01110}},
    {'1', {0b00100, 0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}},
    {'2', {0b01110, 0b10001, 0b00001, 0b00010, 0b00100, 0b01000, 0b11111}},
    {'3', {0b11110, 0b00001, 0b00001, 0b01110, 0b00001, 0b00001, 0b11110}},
    {'4', {0b00010, 0b00110, 0b01010, 0b10010, 0b11111, 0b00010, 0b00010}},
    {'5', {0b11111, 0b10000, 0b11110, 0b00001, 0b00001, 0b10001, 0b01110}},
    {'6', {0b00110, 0b01000, 0b10000, 0b11110, 0b10001, 0b10001, 0b01110}},
    {'7', {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b01000, 0b01000}},
    {'8', {0b01110, 0b10001, 0b10001, 0b01110, 0b10001, 0b10001, 0b01110}},
    {'9', {0b01110, 0b10001, 0b10001, 0b01111, 0b00001, 0b00010, 0b01100}},
    {'_', {0b00000, 0b00000, 0b00000, 0b00000, 0b00000, 0b00000, 0b11111}},
    {'-', {0b00000, 0b00000, 0b00000, 0b11111, 0b00000, 0b00000, 0b00000}},
    {'.', {0b00000, 0b00000, 0b00000, 0b00000, 0b00000, 0b00110, 0b00110}},
    {'/', {0b00001, 0b00010, 0b00010, 0b00100, 0b01000, 0b01000, 0b10000}},
    {':', {0b00000, 0b00110, 0b00110, 0b00000, 0b00110, 0b00110, 0b00000}},
};

const Glyph* find_glyph(char character) {
    if (character >= 'a' && character <= 'z') {
        character = static_cast<char>(character - 'a' + 'A');
    }
    for (const Glyph& glyph : kGlyphs) {
        if (glyph.character == character) {
            return &glyph;
        }
    }
    return nullptr;
}

void fill_rect(std::vector<u8>& pixels, u32 width, u32 height, f32 x, f32 y, f32 w, f32 h,
               Vec4 color) {
    const i32 x0 = std::max(0, static_cast<i32>(std::floor(x)));
    const i32 y0 = std::max(0, static_cast<i32>(std::floor(y)));
    const i32 x1 = std::min(static_cast<i32>(width), static_cast<i32>(std::ceil(x + w)));
    const i32 y1 = std::min(static_cast<i32>(height), static_cast<i32>(std::ceil(y + h)));
    const auto to_byte = [](f32 value) {
        return static_cast<u8>(std::lround(saturate(value) * 255.0f));
    };
    for (i32 py = y0; py < y1; ++py) {
        for (i32 px = x0; px < x1; ++px) {
            const usize offset = (static_cast<usize>(py) * width + static_cast<usize>(px)) * 4;
            pixels[offset + 0] = to_byte(color.x);
            pixels[offset + 1] = to_byte(color.y);
            pixels[offset + 2] = to_byte(color.z);
            pixels[offset + 3] = to_byte(color.w);
        }
    }
}

void draw_text(std::vector<u8>& pixels, u32 width, u32 height, f32 x, f32 y, f32 scale,
               std::string_view text, Vec4 color) {
    f32 cursor = x;
    for (const char character : text) {
        if (character == ' ') {
            cursor += 6.0f * scale;
            continue;
        }
        const Glyph* glyph = find_glyph(character);
        if (glyph == nullptr) {
            cursor += 6.0f * scale;
            continue;
        }
        for (u32 row = 0; row < 7; ++row) {
            for (u32 column = 0; column < 5; ++column) {
                if ((glyph->rows[row] & (1u << (4u - column))) != 0u) {
                    fill_rect(pixels, width, height, cursor + static_cast<f32>(column) * scale,
                              y + static_cast<f32>(row) * scale, scale, scale, color);
                }
            }
        }
        cursor += 6.0f * scale;
    }
}

[[nodiscard]] u32 hash_pixel(u32 x, u32 y, u32 seed) {
    u32 value = x * 374761393u + y * 668265263u + seed * 1442695041u;
    value = (value ^ (value >> 13)) * 1274126177u;
    return value ^ (value >> 16);
}

// --- texture generation -----------------------------------------------------

std::vector<u8> make_face_albedo() {
    constexpr u32 kSize = 512;
    std::vector<u8> pixels(static_cast<usize>(kSize) * kSize * 4);
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = 0; x < kSize; ++x) {
            const f32 u = (static_cast<f32>(x) + 0.5f) / kSize;
            const f32 v = (static_cast<f32>(y) + 0.5f) / kSize;
            const f32 noise = static_cast<f32>(hash_pixel(x, y, 17u) & 0xFFu) / 255.0f;
            Vec3 color{0.98f, 0.80f, 0.72f};
            color = color * (0.97f + noise * 0.03f);

            // Cheek blush.
            const f32 blush =
                gaussian(u, v, 0.39f, 0.57f, 0.075f, 0.055f) +
                gaussian(u, v, 0.61f, 0.57f, 0.075f, 0.055f);
            color = color + Vec3{0.16f, -0.02f, 0.00f} * (blush * 0.55f);

            // Lips: a soft outer lip and a darker seam.
            const f32 lip = gaussian(u, v, 0.5f, 0.705f, 0.062f, 0.023f);
            color = color + Vec3{-0.20f, -0.38f, -0.24f} * (lip * 0.9f);
            const f32 seam = gaussian(u, v, 0.5f, 0.705f, 0.050f, 0.004f);
            color = color + Vec3{-0.45f, -0.30f, -0.22f} * seam;

            // Brows (the geometric brow ridge is sculpted separately).
            const auto brow_arc = [&](f32 side) {
                const f32 center = 0.5f + side * 0.085f;
                const f32 curve = v + 0.06f * (u - center) * (u - center) * 40.0f;
                return gaussian(u, curve, center, 0.335f, 0.075f, 0.008f);
            };
            const f32 brow = brow_arc(-1.0f) + brow_arc(1.0f);
            color = color + Vec3{-0.78f, -0.62f, -0.55f} * saturate(brow);

            // Nose shadow.
            const f32 nose = gaussian(u, v, 0.5f, 0.61f, 0.020f, 0.030f);
            color = color + Vec3{-0.08f, -0.07f, -0.06f} * nose;

            const usize offset = (static_cast<usize>(y) * kSize + x) * 4;
            pixels[offset + 0] = static_cast<u8>(std::lround(saturate(color.x) * 255.0f));
            pixels[offset + 1] = static_cast<u8>(std::lround(saturate(color.y) * 255.0f));
            pixels[offset + 2] = static_cast<u8>(std::lround(saturate(color.z) * 255.0f));
            pixels[offset + 3] = 255;
        }
    }
    return pixels;
}

std::vector<u8> make_eye_albedo() {
    constexpr u32 kSize = 64;
    std::vector<u8> pixels(static_cast<usize>(kSize) * kSize * 4);
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = 0; x < kSize; ++x) {
            const f32 noise = static_cast<f32>(hash_pixel(x, y, 3u) & 0x1Fu) / 31.0f;
            const u8 value = static_cast<u8>(238 + static_cast<u8>(noise * 12.0f));
            const usize offset = (static_cast<usize>(y) * kSize + x) * 4;
            pixels[offset + 0] = value;
            pixels[offset + 1] = value;
            pixels[offset + 2] = 255;
            pixels[offset + 3] = 255;
        }
    }
    return pixels;
}

std::vector<u8> make_hair_albedo(bool opaque = false) {
    constexpr u32 kWidth = 64;
    constexpr u32 kHeight = 256;
    std::vector<u8> pixels(static_cast<usize>(kWidth) * kHeight * 4);
    for (u32 y = 0; y < kHeight; ++y) {
        const f32 v = static_cast<f32>(y) / static_cast<f32>(kHeight - 1);
        for (u32 x = 0; x < kWidth; ++x) {
            const f32 u = static_cast<f32>(x) / static_cast<f32>(kWidth - 1);
            const f32 edge = smoothstep01(std::min(u, 1.0f - u) / 0.16f);
            const u32 strand = hash_pixel(x / 2, y / 16, 11u) & 0xFFu;
            f32 alpha = edge * (0.62f + 0.38f * static_cast<f32>(strand) / 255.0f);
            alpha *= smoothstep01((1.0f - v) * 6.0f);
            if (opaque) {
                // The crown cap is a closed surface; a translucent copy would show
                // the skin through the scalp. Cards keep the tapered alpha.
                alpha = 1.0f;
            }
            const f32 highlight = std::pow(1.0f - std::fabs(u - 0.5f) * 2.0f, 6.0f);
            Vec3 color{0.17f, 0.10f, 0.24f};
            color = color + Vec3{0.20f, 0.16f, 0.30f} * highlight * 0.35f;
            const usize offset = (static_cast<usize>(y) * kWidth + x) * 4;
            pixels[offset + 0] = static_cast<u8>(std::lround(saturate(color.x) * 255.0f));
            pixels[offset + 1] = static_cast<u8>(std::lround(saturate(color.y) * 255.0f));
            pixels[offset + 2] = static_cast<u8>(std::lround(saturate(color.z) * 255.0f));
            pixels[offset + 3] = static_cast<u8>(std::lround(saturate(alpha) * 255.0f));
        }
    }
    return pixels;
}

std::vector<u8> make_toon_ramp() {
    constexpr u32 kWidth = 256;
    std::vector<u8> pixels(kWidth * 4);
    for (u32 x = 0; x < kWidth; ++x) {
        const f32 t = static_cast<f32>(x) / static_cast<f32>(kWidth - 1);
        f32 value = 0.30f;
        value += (0.58f - value) * smoothstep01((t - 0.24f) / 0.10f);
        value += (0.90f - value) * smoothstep01((t - 0.58f) / 0.10f);
        value += (1.00f - value) * smoothstep01((t - 0.87f) / 0.08f);
        const u8 encoded = static_cast<u8>(std::lround(saturate(value) * 255.0f));
        pixels[x * 4 + 0] = encoded;
        pixels[x * 4 + 1] = encoded;
        pixels[x * 4 + 2] = encoded;
        pixels[x * 4 + 3] = 255;
    }
    return pixels;
}

// --- geometry ---------------------------------------------------------------

struct SphereDesc {
    Vec3 center{};
    Vec3 radii{1.0f, 1.0f, 1.0f};
    u32 segments = 24;
    u32 rings = 16;
    whale::anim::BoneIndex joint = 0;
    bool planar_uv = false;
};

} // namespace

VisageScene::VisageScene() = default;
VisageScene::~VisageScene() = default;

bool VisageScene::build(rhi::Device& device, const rhi::DescriptorSetLayout& material_layout,
                      const rhi::Sampler& sampler, const FaceBuildOptions& options) {
    device_ = &device;
    options_ = options;
    debug_panel_ = options.debug_panel;
    low_quality_ = options.low_quality;

    // Skeleton: root -> head -> two eye bones. The eye bones rotate the eye
    // spheres for saccades; every other vertex is weighted to the head bone.
    std::array<anim::BoneDesc, 4> bones;
    bones[0].name_hash = anim::hash_name("face_root");
    bones[0].bind_local = Transform{};
    bones[0].bind_global = Mat4::identity();
    bones[0].has_bind_global = true;
    bones[1].name_hash = anim::hash_name("face_head");
    bones[1].parent = 0;
    bones[1].bind_local = Transform{};
    bones[1].bind_global = Mat4::identity();
    bones[1].has_bind_global = true;
    bones[2].name_hash = anim::hash_name("eye_left");
    bones[2].parent = 1;
    bones[2].bind_local = Transform{};
    bones[2].bind_global = Mat4::translation(kEyeLeftCenter);
    bones[2].has_bind_global = true;
    bones[3].name_hash = anim::hash_name("eye_right");
    bones[3].parent = 1;
    bones[3].bind_local = Transform{};
    bones[3].bind_global = Mat4::translation(kEyeRightCenter);
    bones[3].has_bind_global = true;
    if (!skeleton_.build(bones)) {
        WHALE_LOG_ERROR("face", "failed to build the face skeleton");
        return false;
    }
    head_bone_ = skeleton_.find_bone(anim::hash_name("face_head"));
    eye_left_bone_ = skeleton_.find_bone(anim::hash_name("eye_left"));
    eye_right_bone_ = skeleton_.find_bone(anim::hash_name("eye_right"));
    eye_left_center_ = kEyeLeftCenter;
    eye_right_center_ = kEyeRightCenter;

    build_face_geometry();
    build_hair_cards();
    build_morph_targets();
    build_panel_geometry();

    // Textures shared by every material.
    const std::vector<u8> flat_normal = {128, 128, 255, 255};
    const std::vector<u8> white = {255, 255, 255, 255};
    const std::vector<u8> black = {0, 0, 0, 255};
    const std::vector<u8> face_albedo = make_face_albedo();
    const std::vector<u8> eye_albedo = make_eye_albedo();
    const std::vector<u8> hair_albedo = make_hair_albedo();
    const std::vector<u8> hair_cap_albedo = make_hair_albedo(true);
    const std::vector<u8> ramp = make_toon_ramp();

    const auto add_texture = [&](u32 width, u32 height, rhi::TextureFormat format,
                                 const std::vector<u8>& pixels, const char* name)
        -> rhi::Texture* {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = format;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = name;
        auto texture = device.create_texture(desc);
        if (!texture || !device.upload_texture(*texture, pixels.data(), pixels.size())) {
            return nullptr;
        }
        rhi::Texture* pointer = texture.get();
        textures_.push_back(std::move(texture));
        return pointer;
    };

    rhi::Texture* flat_normal_texture =
        add_texture(1, 1, rhi::TextureFormat::Rgba8Unorm, flat_normal, "face_flat_normal");
    rhi::Texture* white_texture =
        add_texture(1, 1, rhi::TextureFormat::Rgba8Srgb, white, "face_white");
    rhi::Texture* black_texture =
        add_texture(1, 1, rhi::TextureFormat::Rgba8Srgb, black, "face_black");
    rhi::Texture* face_texture =
        add_texture(512, 512, rhi::TextureFormat::Rgba8Srgb, face_albedo, "face_albedo");
    rhi::Texture* eye_texture =
        add_texture(64, 64, rhi::TextureFormat::Rgba8Srgb, eye_albedo, "face_eye");
    rhi::Texture* hair_texture =
        add_texture(64, 256, rhi::TextureFormat::Rgba8Srgb, hair_albedo, "face_hair");
    rhi::Texture* ramp_texture =
        add_texture(256, 1, rhi::TextureFormat::Rgba8Unorm, ramp, "face_ramp");
    panel_pixels_.assign(static_cast<usize>(kPanelTextureSize) * static_cast<usize>(kPanelTextureSize) * 4,
                         0);
    panel_texture_ = add_texture(static_cast<u32>(kPanelTextureSize),
                                 static_cast<u32>(kPanelTextureSize), rhi::TextureFormat::Rgba8Srgb,
                                 panel_pixels_, "face_panel");
    rhi::Texture* hair_cap_texture =
        add_texture(64, 256, rhi::TextureFormat::Rgba8Srgb, hair_cap_albedo, "face_hair_cap");
    if (flat_normal_texture == nullptr || white_texture == nullptr || black_texture == nullptr ||
        face_texture == nullptr || eye_texture == nullptr || hair_texture == nullptr ||
        ramp_texture == nullptr || panel_texture_ == nullptr || hair_cap_texture == nullptr) {
        WHALE_LOG_ERROR("face", "failed to create face textures");
        return false;
    }

    upload_geometry(device);
    build_materials(device, material_layout, sampler);

    // Draw lists: opaque face parts first, the debug panel second, blended hair
    // cards last (sorted per frame).
    if (face_mesh_ != nullptr) {
        const u32 submesh_count = face_mesh_->submesh_count();
        for (u32 submesh = 0; submesh < submesh_count; ++submesh) {
            const u32 material_index = face_mesh_->submesh(submesh).material_index;
            if (material_index >= materials_.size()) {
                continue;
            }
            FaceDraw draw;
            draw.mesh = face_mesh_;
            draw.submesh = submesh;
            draw.material = materials_[material_index].get();
            draw.skinned = true;
            draw.depth_write = true;
            opaque_draws_.push_back(draw);
        }
    }
    if (panel_mesh_ != nullptr && panel_fill_mesh_ != nullptr && materials_.size() >= 9) {
        FaceDraw panel;
        panel.mesh = panel_mesh_;
        panel.submesh = 0;
        panel.material = materials_[7].get();
        panel.skinned = false;
        panel.double_sided = true;
        panel_draws_.push_back(panel);

        FaceDraw fill;
        fill.mesh = panel_fill_mesh_;
        fill.submesh = 0;
        fill.material = materials_[8].get();
        fill.skinned = false;
        fill.double_sided = true;
        panel_draws_.push_back(fill);
    }

    pose_.resize(skeleton_.bone_count());
    pose_.reset_to_bind(skeleton_);
    palette_.assign(anim::kMaxBones, Mat4::identity());

    rig_.set_seed(17u);
    lip_track_ = anim::make_demo_lip_flap_track();
    rig_.set_lip_track(&lip_track_);
    (void)rig_.set_expression("smile");
    regenerate_panel_texture(device);
    update_panel_fill();
    return true;
}

void VisageScene::build_face_geometry() {
    base_vertices_.clear();
    indices_.clear();
    submeshes_.clear();

    // Material slots: 0 skin, 1 eye, 2 mouth, 3 tongue, 4 teeth, 5 lip.
    std::array<std::vector<u32>, 6> material_indices;

    const auto push_vertex = [&](const Vec3& position, const Vec3& normal, const Vec2& uv,
                                 const Vec4& tangent, anim::BoneIndex joint) {
        renderer::MeshVertex vertex;
        vertex.position = position;
        vertex.normal = normal;
        vertex.uv = uv;
        vertex.tangent = tangent;
        vertex.joints = Vec4(static_cast<f32>(joint), 0.0f, 0.0f, 0.0f);
        vertex.weights = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
        base_vertices_.push_back(vertex);
        return static_cast<u32>(base_vertices_.size() - 1);
    };

    const auto add_triangle = [&](u32 material, u32 a, u32 b, u32 c) {
        material_indices[material].push_back(a);
        material_indices[material].push_back(b);
        material_indices[material].push_back(c);
    };

    const auto add_sphere = [&](const SphereDesc& desc, u32 material, VertexGroup& group) {
        group.first = static_cast<u32>(base_vertices_.size());
        const u32 base = group.first;
        for (u32 ring = 0; ring <= desc.rings; ++ring) {
            const f32 v = static_cast<f32>(ring) / static_cast<f32>(desc.rings);
            const f32 phi = v * renderer::pbr::kPi;
            for (u32 segment = 0; segment <= desc.segments; ++segment) {
                const f32 u = static_cast<f32>(segment) / static_cast<f32>(desc.segments);
                const f32 theta = u * 2.0f * renderer::pbr::kPi;
                const f32 sin_phi = std::sin(phi);
                const Vec3 direction{sin_phi * std::cos(theta), std::cos(phi), sin_phi * std::sin(theta)};
                const Vec3 local{direction.x * desc.radii.x, direction.y * desc.radii.y,
                                 direction.z * desc.radii.z};
                const Vec3 position = desc.center + local;
                const Vec3 normal = normalize(Vec3{direction.x / std::max(desc.radii.x, 1.0e-5f),
                                                   direction.y / std::max(desc.radii.y, 1.0e-5f),
                                                   direction.z / std::max(desc.radii.z, 1.0e-5f)});
                const Vec3 tangent = normalize(Vec3{-std::sin(theta), 0.0f, std::cos(theta)});
                Vec2 uv{u, v};
                if (desc.planar_uv) {
                    uv = Vec2{0.5f + local.x / std::max(desc.radii.x * 2.0f, 1.0e-5f),
                              0.5f - local.y / std::max(desc.radii.y * 2.0f, 1.0e-5f)};
                }
                push_vertex(position, normal, uv, Vec4(tangent, 1.0f), desc.joint);
            }
        }
        for (u32 ring = 0; ring < desc.rings; ++ring) {
            for (u32 segment = 0; segment < desc.segments; ++segment) {
                const u32 a = base + ring * (desc.segments + 1) + segment;
                const u32 b = a + desc.segments + 1;
                add_triangle(material, a, b, a + 1);
                add_triangle(material, a + 1, b, b + 1);
            }
        }
        group.count = static_cast<u32>(base_vertices_.size()) - group.first;
    };

    // Head: a deformed ellipsoid with a tapered jaw, brow ridge, nose, cheeks
    // and a subtle chin. The front is +Z (the camera looks down -Z).
    head_group_.first = 0;
    constexpr u32 kHeadSegments = 64;
    constexpr u32 kHeadRings = 40;
    for (u32 ring = 0; ring <= kHeadRings; ++ring) {
        const f32 v = static_cast<f32>(ring) / static_cast<f32>(kHeadRings);
        const f32 phi = v * renderer::pbr::kPi;
        for (u32 segment = 0; segment <= kHeadSegments; ++segment) {
            const f32 u = static_cast<f32>(segment) / static_cast<f32>(kHeadSegments);
            const f32 theta = u * 2.0f * renderer::pbr::kPi;
            const f32 sin_phi = std::sin(phi);
            const Vec3 direction{sin_phi * std::cos(theta), std::cos(phi), sin_phi * std::sin(theta)};
            Vec3 position{direction.x * kHeadRadiusX, direction.y * kHeadRadiusY,
                          direction.z * kHeadRadiusZ};

            // Jaw taper and chin.
            const f32 jaw = smoothstep01((-position.y - 0.005f) / 0.125f);
            position.x *= 1.0f - 0.32f * jaw;
            position.z *= 1.0f - 0.10f * jaw;
            position.z += 0.010f * jaw * std::exp(-(position.x * position.x) / 0.0010f);

            const bool front = position.z > 0.0f;
            if (front) {
                // Brow ridge.
                const f32 brow = gaussian(position.x, position.y, 0.0f, 0.058f, 0.085f, 0.022f);
                position.z += 0.006f * brow;
                // Nose bridge and tip.
                const f32 nose = gaussian(position.x, position.y, 0.0f, -0.004f, 0.018f, 0.036f);
                position.z += 0.018f * nose;
                position.y -= 0.004f * nose;
                // Cheeks.
                const f32 cheek = gaussian(std::fabs(position.x), position.y, 0.058f, -0.020f,
                                           0.032f, 0.035f);
                position.z += 0.004f * cheek;
                // Lips.
                const f32 lips = gaussian(position.x, position.y, 0.0f, -0.068f, 0.045f, 0.020f);
                position.z += 0.003f * lips;
            }

            const Vec3 normal = normalize(Vec3{direction.x / (kHeadRadiusX * kHeadRadiusX),
                                               direction.y / (kHeadRadiusY * kHeadRadiusY),
                                               direction.z / (kHeadRadiusZ * kHeadRadiusZ)});
            const Vec3 tangent = normalize(Vec3{-std::sin(theta), 0.0f, std::cos(theta)});
            const Vec2 uv{0.5f + position.x / 0.294f, 0.5f - position.y / 0.341f};
            push_vertex(position, normal, uv, Vec4(tangent, 1.0f), head_bone_);
        }
    }
    for (u32 ring = 0; ring < kHeadRings; ++ring) {
        for (u32 segment = 0; segment < kHeadSegments; ++segment) {
            const u32 a = ring * (kHeadSegments + 1) + segment;
            const u32 b = a + kHeadSegments + 1;
            add_triangle(0, a, b, a + 1);
            add_triangle(0, a + 1, b, b + 1);
        }
    }
    head_group_.count = static_cast<u32>(base_vertices_.size()) - head_group_.first;

    // Ears.
    SphereDesc ear_left;
    ear_left.center = {-0.104f, 0.004f, -0.006f};
    ear_left.radii = {0.017f, 0.040f, 0.028f};
    ear_left.segments = 16;
    ear_left.rings = 10;
    ear_left.joint = head_bone_;
    add_sphere(ear_left, 0, ear_left_group_);
    SphereDesc ear_right = ear_left;
    ear_right.center.x = 0.104f;
    add_sphere(ear_right, 0, ear_right_group_);

    // Eyes.
    SphereDesc eye_left;
    eye_left.center = kEyeLeftCenter;
    eye_left.radii = {kEyeRadius, kEyeRadius, kEyeRadius * 0.65f};
    eye_left.segments = 28;
    eye_left.rings = 18;
    eye_left.joint = eye_left_bone_;
    eye_left.planar_uv = true;
    add_sphere(eye_left, 1, eye_left_group_);
    SphereDesc eye_right = eye_left;
    eye_right.center = kEyeRightCenter;
    eye_right.joint = eye_right_bone_;
    add_sphere(eye_right, 1, eye_right_group_);

    // Mouth line/cavity. It is a very flat dark ellipsoid; jaw_open pulls the
    // lower half down, revealing the tongue.
    SphereDesc mouth;
    mouth.center = {0.0f, kMouthCenterY, kMouthCenterZ};
    mouth.radii = {0.030f, 0.0055f, 0.0030f};
    mouth.segments = 24;
    mouth.rings = 10;
    mouth.joint = head_bone_;
    mouth.planar_uv = true;
    add_sphere(mouth, 2, mouth_group_);
    mouth_vertex_count_ = mouth_group_.count;

    // Tongue.
    SphereDesc tongue;
    tongue.center = {0.0f, kMouthCenterY - 0.010f, 0.0990f};
    tongue.radii = {0.018f, 0.009f, 0.0075f};
    tongue.segments = 20;
    tongue.rings = 10;
    tongue.joint = head_bone_;
    add_sphere(tongue, 3, tongue_group_);

    // Teeth: two shallow enamel bands just inside the mouth line. They are only
    // visible when jaw_open separates the lips, which is exactly where the
    // enamel/dentine shading and the translucency approximation can be read.
    SphereDesc teeth_upper;
    teeth_upper.center = {0.0f, kMouthCenterY + 0.0065f, kMouthCenterZ + 0.0030f};
    teeth_upper.radii = {0.0260f, 0.0038f, 0.0022f};
    teeth_upper.segments = 28;
    teeth_upper.rings = 8;
    teeth_upper.joint = head_bone_;
    teeth_upper.planar_uv = true;
    VertexGroup teeth_upper_group;
    add_sphere(teeth_upper, 4, teeth_upper_group);
    SphereDesc teeth_lower = teeth_upper;
    teeth_lower.center.y = kMouthCenterY - 0.0065f;
    teeth_lower.radii.y = 0.0032f;
    VertexGroup teeth_lower_group;
    add_sphere(teeth_lower, 4, teeth_lower_group);
    teeth_group_.first = teeth_upper_group.first;
    teeth_group_.count = teeth_lower_group.first + teeth_lower_group.count - teeth_upper_group.first;

    // Lips: two thin bands on top of the skin surface. The top band is slightly
    // flatter and the lower band carries most of the gloss.
    SphereDesc lip_upper;
    lip_upper.center = {0.0f, kMouthCenterY + 0.0080f, kMouthCenterZ + 0.0016f};
    lip_upper.radii = {0.0340f, 0.0036f, 0.0030f};
    lip_upper.segments = 32;
    lip_upper.rings = 8;
    lip_upper.joint = head_bone_;
    lip_upper.planar_uv = true;
    VertexGroup lip_upper_group;
    add_sphere(lip_upper, 5, lip_upper_group);
    SphereDesc lip_lower = lip_upper;
    lip_lower.center.y = kMouthCenterY - 0.0080f;
    lip_lower.radii = {0.0320f, 0.0042f, 0.0034f};
    VertexGroup lip_lower_group;
    add_sphere(lip_lower, 5, lip_lower_group);
    lip_group_.first = lip_upper_group.first;
    lip_group_.count = lip_lower_group.first + lip_lower_group.count - lip_upper_group.first;

    // Concatenate per-material index lists into one buffer and one submesh per
    // material. This keeps the face to four draws.
    submeshes_.resize(material_indices.size());
    for (usize material = 0; material < material_indices.size(); ++material) {
        submeshes_[material].first_index = static_cast<u32>(indices_.size());
        submeshes_[material].index_count = static_cast<u32>(material_indices[material].size());
        submeshes_[material].material_index = static_cast<u32>(material);
        indices_.insert(indices_.end(), material_indices[material].begin(),
                        material_indices[material].end());
    }
}

void VisageScene::build_hair_cards() {
    hair_vertices_.clear();
    hair_indices_.clear();
    hair_draws_.clear();

    struct Card {
        Vec3 root;
        Vec3 tip;
        f32 root_width;
        f32 tip_width;
        Vec3 bend;
    };
    std::vector<Card> cards;
    // Bangs. They stop above the brow line: the previous tips reached y = -0.02,
    // which put the fringe in front of the nose and mouth and read as a beard.
    for (u32 index = 0; index < 12; ++index) {
        const f32 t = static_cast<f32>(index) / 11.0f;
        const f32 x = -0.095f + t * 0.19f;
        Card card;
        card.root = {x, 0.128f - 0.010f * std::fabs(t - 0.5f) * 2.0f,
                     0.055f + 0.028f * (1.0f - std::fabs(t - 0.5f) * 2.0f)};
        card.tip = {x * 1.22f + (t - 0.5f) * 0.025f, 0.045f + 0.025f * std::fabs(t - 0.5f) * 2.0f,
                    0.118f + 0.012f * (t - 0.5f)};
        card.root_width = 0.035f;
        card.tip_width = 0.018f;
        card.bend = {0.0f, 0.0f, 0.020f};
        cards.push_back(card);
    }
    // Side locks.
    for (u32 side = 0; side < 2; ++side) {
        const f32 sign = side == 0 ? -1.0f : 1.0f;
        for (u32 index = 0; index < 5; ++index) {
            const f32 t = static_cast<f32>(index) / 4.0f;
            Card card;
            card.root = {sign * (0.095f + 0.004f * t), 0.095f - 0.025f * t,
                         -0.010f + 0.035f * t};
            card.tip = {sign * (0.115f + 0.010f * t), -0.120f + 0.020f * t,
                        0.030f - 0.015f * t};
            card.root_width = 0.030f;
            card.tip_width = 0.014f;
            card.bend = {sign * 0.015f, 0.0f, 0.012f};
            cards.push_back(card);
        }
    }
    // Back curtain.
    for (u32 index = 0; index < 8; ++index) {
        const f32 t = static_cast<f32>(index) / 7.0f;
        const f32 x = -0.085f + t * 0.17f;
        Card card;
        card.root = {x, 0.115f - 0.02f * std::fabs(t - 0.5f) * 2.0f, -0.075f};
        card.tip = {x * 1.25f, -0.135f, -0.105f};
        card.root_width = 0.032f;
        card.tip_width = 0.016f;
        card.bend = {0.0f, 0.0f, -0.018f};
        cards.push_back(card);
    }

    for (const Card& card : cards) {
        const u32 first_vertex = static_cast<u32>(hair_vertices_.size());
        constexpr u32 kSegments = 5;
        const Vec3 strand = normalize(card.tip - card.root);
        for (u32 segment = 0; segment <= kSegments; ++segment) {
            const f32 t = static_cast<f32>(segment) / static_cast<f32>(kSegments);
            const Vec3 center = card.root + (card.tip - card.root) * t + card.bend * (std::sin(t * renderer::pbr::kPi) * 0.5f);
            const Vec3 radial = normalize(Vec3{center.x / (kHeadRadiusX * kHeadRadiusX),
                                               center.y / (kHeadRadiusY * kHeadRadiusY),
                                               (center.z + 0.02f) / (kHeadRadiusZ * kHeadRadiusZ)});
            const Vec3 tangent = normalize(strand + radial * 0.15f);
            const Vec3 right = normalize(cross(tangent, radial));
            const f32 half_width = (card.root_width + (card.tip_width - card.root_width) * t) * 0.5f;
            for (u32 side = 0; side < 2; ++side) {
                const f32 sign = side == 0 ? -1.0f : 1.0f;
                const Vec3 position = center + right * (half_width * sign);
                renderer::MeshVertex vertex;
                vertex.position = position;
                vertex.normal = normalize(radial + right * (sign * 0.25f));
                vertex.uv = {side == 0 ? 0.0f : 1.0f, t};
                vertex.tangent = Vec4(tangent, 1.0f);
                vertex.joints = Vec4(static_cast<f32>(head_bone_), 0.0f, 0.0f, 0.0f);
                vertex.weights = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
                hair_vertices_.push_back(vertex);
            }
        }
        const u32 submesh_first = static_cast<u32>(hair_indices_.size());
        for (u32 segment = 0; segment < kSegments; ++segment) {
            const u32 a = first_vertex + segment * 2;
            const u32 b = a + 2;
            hair_indices_.insert(hair_indices_.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
        FaceDraw draw;
        draw.submesh = static_cast<u32>(hair_submeshes_.size());
        draw.skinned = true;
        draw.depth_write = false;
        draw.double_sided = true;
        draw.sort_center = (card.root + card.tip) * 0.5f;
        hair_draws_.push_back(draw);
        hair_submeshes_.push_back({submesh_first, static_cast<u32>(hair_indices_.size()) - submesh_first, 0});
    }

    // Crown cap: a scalp patch that closes the top of the head. Without it the
    // bare ellipsoid above the card roots read as a pointed, hairless cone.
    // The cap stops at the brow line in front and is hidden by the back
    // curtain and side locks at the sides and rear.
    {
        constexpr u32 kCapRings = 6;
        constexpr u32 kCapSegments = 24;
        constexpr f32 kCapTheta = 1.43f; // ~82 degrees from the crown
        constexpr f32 kCapRadiusX = kHeadRadiusX + 0.004f;
        constexpr f32 kCapRadiusY = kHeadRadiusY + 0.004f;
        constexpr f32 kCapRadiusZ = kHeadRadiusZ + 0.004f;
        const u32 cap_first = static_cast<u32>(hair_vertices_.size());
        for (u32 ring = 0; ring <= kCapRings; ++ring) {
            const f32 v = static_cast<f32>(ring) / static_cast<f32>(kCapRings);
            const f32 theta = kCapTheta * v;
            const f32 sin_theta = std::sin(theta);
            const f32 cos_theta = std::cos(theta);
            for (u32 segment = 0; segment <= kCapSegments; ++segment) {
                const f32 u = static_cast<f32>(segment) / static_cast<f32>(kCapSegments);
                const f32 phi = u * renderer::pbr::kPi * 2.0f;
                const Vec3 position{kCapRadiusX * sin_theta * std::cos(phi),
                                    kCapRadiusY * cos_theta,
                                    kCapRadiusZ * sin_theta * std::sin(phi)};
                const Vec3 radial = normalize(Vec3{position.x / (kCapRadiusX * kCapRadiusX),
                                                   position.y / (kCapRadiusY * kCapRadiusY),
                                                   position.z / (kCapRadiusZ * kCapRadiusZ)});
                const Vec3 tangent = normalize(Vec3{-sin_theta * std::sin(phi), 0.0f,
                                                    sin_theta * std::cos(phi)} + radial * 0.001f);
                renderer::MeshVertex vertex;
                vertex.position = position;
                vertex.normal = radial;
                vertex.uv = {u, v * 0.35f};
                vertex.tangent = Vec4(tangent, 1.0f);
                vertex.joints = Vec4(static_cast<f32>(head_bone_), 0.0f, 0.0f, 0.0f);
                vertex.weights = Vec4(1.0f, 0.0f, 0.0f, 0.0f);
                hair_vertices_.push_back(vertex);
            }
        }
        const u32 cap_submesh_first = static_cast<u32>(hair_indices_.size());
        for (u32 ring = 0; ring < kCapRings; ++ring) {
            for (u32 segment = 0; segment < kCapSegments; ++segment) {
                const u32 a = cap_first + ring * (kCapSegments + 1u) + segment;
                const u32 b = a + kCapSegments + 1u;
                hair_indices_.insert(hair_indices_.end(), {a, b, a + 1u, a + 1u, b, b + 1u});
            }
        }
        FaceDraw cap;
        cap.submesh = static_cast<u32>(hair_submeshes_.size());
        cap.skinned = true;
        cap.depth_write = false;
        cap.double_sided = true;
        cap.sort_center = {0.0f, 0.08f, -0.02f};
        hair_draws_.push_back(cap);
        hair_submeshes_.push_back(
            {cap_submesh_first, static_cast<u32>(hair_indices_.size()) - cap_submesh_first, 0});
    }
}

void VisageScene::build_morph_targets() {
    morphs_ = anim::MorphSet{};
    morphs_.vertex_count = base_vertices_.size();
    shape_target_.fill(-1);

    const auto add_delta = [&](anim::MorphTarget& target, u32 vertex, const Vec3& delta) {
        if (vertex < target.deltas.size()) {
            target.deltas[vertex].position += delta;
        }
    };
    const auto add_group = [&](anim::MorphTarget& target, const VertexGroup& group, const Vec3& delta) {
        for (u32 index = 0; index < group.count; ++index) {
            add_delta(target, group.first + index, delta);
        }
    };
    const auto add_head_masked = [&](anim::MorphTarget& target,
                                     const std::function<f32(const Vec3&)>& weight,
                                     const std::function<Vec3(const Vec3&)>& direction) {
        u32 affected = 0;
        for (u32 index = 0; index < head_group_.count; ++index) {
            const u32 vertex = head_group_.first + index;
            const Vec3& position = base_vertices_[vertex].position;
            const f32 w = weight(position);
            if (w > 0.01f) {
                add_delta(target, vertex, direction(position) * w);
                ++affected;
            }
        }
        return affected;
    };

    for (usize shape_index = 0; shape_index < anim::kFaceShapeCount; ++shape_index) {
        const anim::FaceShape& shape = anim::kFaceShapes[shape_index];
        anim::MorphTarget target;
        target.name = std::string(shape.name);
        target.name_hash = anim::hash_name(target.name);
        target.vertex_offset = 0;
        target.deltas.assign(base_vertices_.size(), anim::MorphDelta{});
        target.lod_mask = 0x07; // LOD 0-2 by default; detail targets narrow below.

        u32 affected = 0;
        switch (shape_index) {
        case 0:
        case 1: {
            const f32 sign = shape_index == 0 ? -1.0f : 1.0f;
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    return gaussian(p.x, p.y, sign * 0.038f, 0.070f, 0.030f, 0.018f) *
                           smoothstep01((p.z - 0.06f) / 0.03f);
                },
                [&](const Vec3&) { return Vec3{sign * 0.003f, 0.009f, -0.001f}; });
            break;
        }
        case 2:
        case 3: {
            const f32 sign = shape_index == 2 ? -1.0f : 1.0f;
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    return gaussian(p.x, p.y, sign * 0.068f, 0.075f, 0.026f, 0.018f) *
                           smoothstep01((p.z - 0.055f) / 0.03f);
                },
                [&](const Vec3&) { return Vec3{0.0f, 0.010f, -0.001f}; });
            break;
        }
        case 4:
        case 5: {
            const f32 sign = shape_index == 4 ? -1.0f : 1.0f;
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    return gaussian(p.x, p.y, sign * 0.045f, 0.065f, 0.045f, 0.020f) *
                           smoothstep01((p.z - 0.06f) / 0.03f);
                },
                [&](const Vec3&) { return Vec3{0.0f, -0.009f, 0.001f}; });
            break;
        }
        case 6:
        case 7:
        case 8:
        case 9: {
            const bool left = shape_index == 6 || shape_index == 8;
            const VertexGroup& group = left ? eye_left_group_ : eye_right_group_;
            const Vec3 center = left ? eye_left_center_ : eye_right_center_;
            const bool upper = shape_index == 6 || shape_index == 7;
            for (u32 index = 0; index < group.count; ++index) {
                const u32 vertex = group.first + index;
                const Vec3 local = base_vertices_[vertex].position - center;
                const f32 side = upper ? local.y : -local.y;
                if (side > 0.0f) {
                    const f32 w = saturate(side / (kEyeRadius * 0.9f));
                    add_delta(target, vertex, Vec3{0.0f, upper ? -0.020f * w : 0.012f * w, 0.002f * w});
                    ++affected;
                }
            }
            break;
        }
        case 10:
        case 11: {
            const bool left = shape_index == 10;
            const VertexGroup& group = left ? eye_left_group_ : eye_right_group_;
            const Vec3 center = left ? eye_left_center_ : eye_right_center_;
            for (u32 index = 0; index < group.count; ++index) {
                const u32 vertex = group.first + index;
                const Vec3 local = base_vertices_[vertex].position - center;
                const f32 w = saturate(std::fabs(local.y) / (kEyeRadius * 0.9f));
                add_delta(target, vertex, Vec3{0.0f, -local.y * 0.55f * w, 0.002f * w});
                ++affected;
            }
            break;
        }
        case 12:
        case 13:
        case 14:
        case 15:
        case 16:
        case 17: {
            const bool left = shape_index == 12 || shape_index == 14 || shape_index == 16;
            const f32 sign = left ? -1.0f : 1.0f;
            const f32 mode = static_cast<f32>(shape_index % 3);
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    return gaussian(p.x, p.y, sign * 0.060f, -0.025f, 0.040f, 0.040f) *
                           smoothstep01((p.z - 0.055f) / 0.03f);
                },
                [&](const Vec3&) {
                    if (mode < 0.5f) {
                        return Vec3{sign * 0.006f, 0.001f, 0.008f}; // puff
                    }
                    if (mode < 1.5f) {
                        return Vec3{-sign * 0.005f, 0.0f, -0.006f}; // suck
                    }
                    return Vec3{0.0f, 0.008f, 0.002f}; // raise
                });
            break;
        }
        case 18: {
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    return smoothstep01((-p.y - 0.035f) / 0.10f) * smoothstep01((p.z + 0.02f) / 0.09f);
                },
                [&](const Vec3&) { return Vec3{0.0f, -0.026f, 0.002f}; });
            // The lower half of the mouth cavity follows the jaw.
            for (u32 index = 0; index < mouth_group_.count; ++index) {
                const u32 vertex = mouth_group_.first + index;
                const Vec3 local = base_vertices_[vertex].position - Vec3{0.0f, kMouthCenterY, kMouthCenterZ};
                if (local.y < 0.0f) {
                    add_delta(target, vertex, Vec3{0.0f, -0.012f, 0.0f});
                    ++affected;
                }
            }
            // Lower teeth and the lower lip follow the jaw as well.
            for (u32 index = 0; index < teeth_group_.count; ++index) {
                const u32 vertex = teeth_group_.first + index;
                if (base_vertices_[vertex].position.y < kMouthCenterY) {
                    add_delta(target, vertex, Vec3{0.0f, -0.011f, 0.0f});
                    ++affected;
                }
            }
            for (u32 index = 0; index < lip_group_.count; ++index) {
                const u32 vertex = lip_group_.first + index;
                if (base_vertices_[vertex].position.y < kMouthCenterY) {
                    add_delta(target, vertex, Vec3{0.0f, -0.009f, 0.0f});
                    ++affected;
                }
            }
            break;
        }
        case 19:
        case 20:
        case 21:
        case 22:
        case 23: {
            const Vec3 direction = shape_index == 19 ? Vec3{0.0f, 0.0f, 0.010f}
                                   : shape_index == 20 ? Vec3{0.0f, 0.0f, -0.009f}
                                   : shape_index == 21 ? Vec3{0.010f, 0.0f, 0.0f}
                                   : shape_index == 22 ? Vec3{-0.010f, 0.0f, 0.0f}
                                                       : Vec3{0.0f, 0.005f, 0.0f};
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    return smoothstep01((-p.y - 0.030f) / 0.10f) * smoothstep01((p.z + 0.02f) / 0.09f);
                },
                [&](const Vec3&) { return direction; });
            break;
        }
        case 24:
        case 25:
        case 26:
        case 27:
        case 28:
        case 29: {
            const bool left = shape_index == 28;
            const f32 mode = static_cast<f32>(shape_index - 24);
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    const f32 mouth = gaussian(p.x, p.y, 0.0f, kMouthCenterY, 0.055f, 0.024f);
                    return mouth * smoothstep01((p.z - 0.07f) / 0.03f);
                },
                [&](const Vec3& p) {
                    const f32 upper = p.y > kMouthCenterY ? 1.0f : 0.0f;
                    if (mode < 0.5f) {
                        return Vec3{0.0f, upper * 0.006f, 0.0f};
                    }
                    if (mode < 1.5f) {
                        return Vec3{0.0f, upper * -0.006f, 0.0f};
                    }
                    if (mode < 2.5f) {
                        return Vec3{0.0f, (1.0f - upper) * -0.006f, 0.0f};
                    }
                    if (mode < 3.5f) {
                        return Vec3{0.0f, (1.0f - upper) * 0.006f, 0.0f};
                    }
                    return Vec3{(left ? -1.0f : 1.0f) * 0.008f * smoothstep01(std::fabs(p.x) / 0.04f),
                                0.003f, 0.0f};
                });
            // The separate lip bands track the same four lip directions so the
            // gloss layer never separates from the skin surface.
            for (u32 index = 0; index < lip_group_.count; ++index) {
                const u32 vertex = lip_group_.first + index;
                const bool upper = base_vertices_[vertex].position.y > kMouthCenterY;
                Vec3 delta{};
                if (mode < 0.5f) {
                    delta = Vec3{0.0f, upper ? 0.006f : 0.0f, 0.0f};
                } else if (mode < 1.5f) {
                    delta = Vec3{0.0f, upper ? -0.006f : 0.0f, 0.0f};
                } else if (mode < 2.5f) {
                    delta = Vec3{0.0f, upper ? 0.0f : -0.006f, 0.0f};
                } else if (mode < 3.5f) {
                    delta = Vec3{0.0f, upper ? 0.0f : 0.006f, 0.0f};
                } else {
                    delta = Vec3{(left ? -1.0f : 1.0f) * 0.006f, 0.0f, 0.0f};
                }
                add_delta(target, vertex, delta);
            }
            break;
        }
        case 30:
        case 31:
        case 32:
        case 33:
        case 34:
        case 35: {
            for (u32 index = 0; index < tongue_group_.count; ++index) {
                const u32 vertex = tongue_group_.first + index;
                const Vec3 local = base_vertices_[vertex].position - Vec3{0.0f, kMouthCenterY - 0.010f, 0.0990f};
                Vec3 delta{};
                if (shape_index == 30) {
                    delta = {0.0f, 0.004f, 0.012f};
                } else if (shape_index == 31) {
                    delta = {0.0f, 0.0f, -0.009f};
                } else if (shape_index == 32) {
                    delta = {-0.010f, 0.0f, 0.0f};
                } else if (shape_index == 33) {
                    delta = {0.010f, 0.0f, 0.0f};
                } else if (shape_index == 34) {
                    delta = {local.y * 0.6f, -local.x * 0.3f, 0.0f};
                } else {
                    delta = {0.0f, 0.010f * smoothstep01(local.z / 0.008f), 0.0f};
                }
                add_delta(target, vertex, delta);
                ++affected;
            }
            target.lod_mask = 0x03;
            break;
        }
        case 36:
        case 37:
        case 38:
        case 39:
        case 40:
        case 41: {
            const bool left = shape_index == 36 || shape_index == 39;
            const f32 sign = left ? -1.0f : 1.0f;
            affected = add_head_masked(
                target,
                [&](const Vec3& p) {
                    return gaussian(p.x, p.y, sign * 0.012f, -0.006f, 0.020f, 0.030f) *
                           smoothstep01((p.z - 0.085f) / 0.03f);
                },
                [&](const Vec3&) {
                    if (shape_index == 36 || shape_index == 37) {
                        return Vec3{sign * 0.004f, 0.006f, 0.002f}; // sneer
                    }
                    if (shape_index == 38) {
                        return Vec3{0.0f, 0.003f, -0.002f}; // wrinkle
                    }
                    if (shape_index == 39 || shape_index == 40) {
                        return Vec3{sign * 0.007f, 0.0f, 0.002f}; // flare
                    }
                    return Vec3{0.0f, -0.005f, 0.002f}; // down
                });
            break;
        }
        case 42:
        case 43: {
            const VertexGroup& group = shape_index == 42 ? ear_left_group_ : ear_right_group_;
            add_group(target, group, Vec3{0.0f, 0.014f, 0.0f});
            affected = group.count;
            target.lod_mask = 0x03;
            break;
        }
        case 44:
        case 45: {
            const VertexGroup& group = shape_index == 44 ? ear_left_group_ : ear_right_group_;
            add_group(target, group, Vec3{0.0f, 0.0f, -0.012f});
            affected = group.count;
            target.lod_mask = 0x03;
            break;
        }
        case 46:
        case 47: {
            const VertexGroup& group = shape_index == 46 ? ear_left_group_ : ear_right_group_;
            add_group(target, group, Vec3{(shape_index == 46 ? -1.0f : 1.0f) * 0.012f, 0.0f, 0.0f});
            affected = group.count;
            target.lod_mask = 0x03;
            break;
        }
        default:
            break;
        }

        if (affected == 0) {
            // Keep the registry honest even if a geometric mask misses every
            // vertex on a future topology change: move one deterministic vertex.
            const VertexGroup& fallback = shape.region == anim::FaceRegion::Ear ? ear_left_group_
                                         : shape.region == anim::FaceRegion::Tongue ? tongue_group_
                                         : shape.region == anim::FaceRegion::Eyelid ? eye_left_group_
                                                                                    : head_group_;
            if (fallback.count > 0) {
                add_delta(target, fallback.first, Vec3{0.0f, 0.001f, 0.0f});
            }
        }

        shape_target_[shape_index] = static_cast<i32>(morphs_.targets.size());
        morphs_.targets.push_back(std::move(target));
    }

    std::string error;
    if (!anim::validate_morph_set(morphs_, &error)) {
        WHALE_LOG_ERROR("face", "morph set validation failed: {}", error);
    }

    // Combination-driven correctives. Each one is a small extra deformation that
    // only exists when two authored shapes overlap (Pair) or when a driver is
    // halfway between neutral and full (Between). They are evaluated after the
    // base weights and never feed back into another corrective.
    const auto shape_index = [&](const char* name) -> u32 {
        const u8 index = anim::face_shape_index(name);
        if (index == anim::kInvalidFaceShape || shape_target_[index] < 0) {
            return 0u;
        }
        return static_cast<u32>(shape_target_[index]);
    };
    correctives_ = anim::MorphCorrectiveSet{};
    correctives_.name = "visage_demo_correctives";
    const auto add_corrective = [&](const char* name, u32 output, u32 driver_a, u32 driver_b,
                                    anim::MorphCorrectiveMode mode, f32 scale) {
        anim::MorphCorrective corrective;
        corrective.name = name;
        corrective.output_target = output;
        corrective.driver_a = driver_a;
        corrective.driver_b = driver_b;
        corrective.mode = mode;
        corrective.threshold_a = 0.35f;
        corrective.band_a = 0.30f;
        corrective.threshold_b = 0.35f;
        corrective.band_b = 0.30f;
        corrective.scale = scale;
        corrective.lod_mask = 0x07;
        correctives_.correctives.push_back(std::move(corrective));
    };
    add_corrective("lip_press", shape_index("lip_upper_down"), shape_index("lip_upper_down"),
                   shape_index("lip_lower_up"), anim::MorphCorrectiveMode::Pair, 0.25f);
    add_corrective("smile_cheek", shape_index("cheek_raise_L"), shape_index("cheek_raise_L"),
                   shape_index("lip_corner_pull_L"), anim::MorphCorrectiveMode::Pair, 0.20f);
    add_corrective("jaw_in_between", shape_index("lip_lower_down"), shape_index("jaw_open"), 0u,
                   anim::MorphCorrectiveMode::Between, 0.18f);
    add_corrective("squint_brow", shape_index("eyelid_squint_L"),
                   shape_index("eyelid_squint_L"), shape_index("brow_down_L"),
                   anim::MorphCorrectiveMode::Pair, 0.15f);
    if (!anim::validate_morph_corrective_set(morphs_, correctives_, &error)) {
        WHALE_LOG_ERROR("face", "corrective set validation failed: {}", error);
    }
    morph_budget_.max_active_targets = lod_model_.levels[0].morph_target_budget;
    morph_budget_.max_delta_ops = lod_model_.levels[0].morph_delta_budget;
}

void VisageScene::build_panel_geometry() {
    // Panel quad. The texture is regenerated when the expression or quality
    // changes; only the fill bars are dynamic geometry.
    panel_vertices_.clear();
    panel_indices_.clear();
    const f32 x0 = panel_x_;
    const f32 x1 = panel_x_ + panel_width_;
    const f32 y0 = panel_y_;
    const f32 y1 = panel_y_ + panel_height_;
    const f32 z = panel_z_;
    const auto push = [&](f32 x, f32 y, f32 u, f32 v) {
        renderer::MeshVertex vertex;
        vertex.position = {x, y, z};
        vertex.normal = {0.0f, 0.0f, 1.0f};
        vertex.uv = {u, v};
        vertex.tangent = {1.0f, 0.0f, 0.0f, 1.0f};
        panel_vertices_.push_back(vertex);
    };
    push(x0, y1, 0.0f, 0.0f);
    push(x1, y1, 1.0f, 0.0f);
    push(x1, y0, 1.0f, 1.0f);
    push(x0, y0, 0.0f, 1.0f);
    panel_indices_ = {0, 2, 1, 0, 3, 2};

    update_panel_fill();
}

void VisageScene::update_panel_fill() {
    fill_vertices_.clear();
    fill_indices_.clear();
    const f32 x0 = panel_x_;
    const f32 y1 = panel_y_ + panel_height_;
    const f32 bar_height = (4.0f / kPanelTextureSize) * panel_height_;
    for (usize shape = 0; shape < anim::kFaceShapeCount; ++shape) {
        const u32 row = static_cast<u32>(shape);
        const f32 row_v = (kPanelRowStart + static_cast<f32>(row) * kPanelRowHeight + 9.5f) /
                          kPanelTextureSize;
        const f32 center_y = y1 - row_v * panel_height_;
        const f32 weight = std::min(std::max(weights().values[shape], 0.0f), 1.0f);
        const f32 track_start_x = x0 + (kPanelTrackStart / kPanelTextureSize) * panel_width_;
        const f32 track_end_x = x0 + (kPanelTrackEnd / kPanelTextureSize) * panel_width_;
        // Keep one quad per shape even at zero weight: the dynamic mesh's vertex count must stay
        // constant so update_vertices() can rewrite it every frame. A zero-weight bar collapses to
        // a degenerate quad and rasterizes no pixels.
        const f32 fill_end_x =
            weight <= 0.001f ? track_start_x
                             : track_start_x + (track_end_x - track_start_x) * weight;
        const u32 base = static_cast<u32>(fill_vertices_.size());
        const auto push = [&](f32 x, f32 y) {
            renderer::MeshVertex vertex;
            vertex.position = {x, y, panel_z_ + 0.002f};
            vertex.normal = {0.0f, 0.0f, 1.0f};
            vertex.uv = {0.0f, 0.0f};
            vertex.tangent = {1.0f, 0.0f, 0.0f, 1.0f};
            fill_vertices_.push_back(vertex);
        };
        push(track_start_x, center_y + bar_height * 0.5f);
        push(fill_end_x, center_y + bar_height * 0.5f);
        push(fill_end_x, center_y - bar_height * 0.5f);
        push(track_start_x, center_y - bar_height * 0.5f);
        fill_indices_.insert(fill_indices_.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
    }
}

void VisageScene::upload_geometry(rhi::Device& device) {
    face_mesh_ = nullptr;
    hair_mesh_ = nullptr;
    panel_mesh_ = nullptr;
    panel_fill_mesh_ = nullptr;

    auto face_mesh = std::make_unique<renderer::Mesh>();
    if (!face_mesh->create_dynamic(device, base_vertices_, indices_, submeshes_)) {
        WHALE_LOG_ERROR("face", "failed to create the dynamic face mesh");
        return;
    }
    face_mesh_ = face_mesh.get();
    meshes_.push_back(std::move(face_mesh));

    auto hair_mesh = std::make_unique<renderer::Mesh>();
    if (!hair_mesh->create(device, hair_vertices_, hair_indices_, hair_submeshes_)) {
        WHALE_LOG_ERROR("face", "failed to create the hair mesh");
        return;
    }
    hair_mesh_ = hair_mesh.get();
    meshes_.push_back(std::move(hair_mesh));

    auto panel_mesh = std::make_unique<renderer::Mesh>();
    if (!panel_mesh->create(device, panel_vertices_, panel_indices_,
                            std::vector<renderer::Submesh>{{0, static_cast<u32>(panel_indices_.size()), 0}})) {
        WHALE_LOG_ERROR("face", "failed to create the panel mesh");
        return;
    }
    panel_mesh_ = panel_mesh.get();
    meshes_.push_back(std::move(panel_mesh));

    auto fill_mesh = std::make_unique<renderer::Mesh>();
    if (!fill_mesh->create_dynamic(device, fill_vertices_, fill_indices_,
                                   std::vector<renderer::Submesh>{{0, static_cast<u32>(fill_indices_.size()), 0}})) {
        WHALE_LOG_ERROR("face", "failed to create the panel fill mesh");
        return;
    }
    panel_fill_mesh_ = fill_mesh.get();
    meshes_.push_back(std::move(fill_mesh));

    // Attach the hair submeshes to the actual mesh pointers now that the object
    // exists; the material is assigned in build_materials().
    for (usize index = 0; index < hair_draws_.size(); ++index) {
        hair_draws_[index].mesh = hair_mesh_;
        hair_draws_[index].submesh = static_cast<u32>(index);
    }
}

void VisageScene::build_materials(rhi::Device& device, const rhi::DescriptorSetLayout& material_layout,
                                const rhi::Sampler& sampler) {
    const auto add_material = [&](const renderer::MaterialUniforms& uniforms,
                                  const renderer::MaterialTextures& textures) {
        auto material = std::make_unique<renderer::Material>();
        if (!material->create(device, material_layout, uniforms, textures, sampler)) {
            WHALE_LOG_ERROR("face", "failed to create a face material");
            return static_cast<renderer::Material*>(nullptr);
        }
        renderer::Material* pointer = material.get();
        material_uniforms_.push_back(uniforms);
        materials_.push_back(std::move(material));
        return pointer;
    };

    // Texture pointers are owned by textures_; recover them from the known order.
    rhi::Texture* flat_normal = textures_[0].get();
    rhi::Texture* white = textures_[1].get();
    rhi::Texture* black = textures_[2].get();
    rhi::Texture* face = textures_[3].get();
    rhi::Texture* eye = textures_[4].get();
    rhi::Texture* hair = textures_[5].get();
    rhi::Texture* ramp = textures_[6].get();
    rhi::Texture* panel = panel_texture_;
    rhi::Texture* hair_cap = textures_[8].get();

    const auto base_uniforms = [&](Vec4 base_color, Vec4 params, u32 flags) {
        renderer::MaterialUniforms uniforms;
        uniforms.model = Mat4::identity();
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.prev_model = uniforms.model;
        uniforms.base_color = base_color;
        uniforms.params = params;
        uniforms.flags = flags;
        return uniforms;
    };

    renderer::MaterialTextures skin_textures;
    skin_textures.base_color = face;
    skin_textures.normal = flat_normal;
    skin_textures.orm = white;
    skin_textures.emissive = black;
    skin_textures.toon_ramp = ramp;

    renderer::MaterialUniforms skin =
        base_uniforms({0.82f, 0.64f, 0.55f, 1.0f}, {0.0f, 0.48f, 1.0f, 1.0f},
                      renderer::MaterialFlagToon | renderer::MaterialFlagSkin |
                          renderer::MaterialFlagOcclusion);
    skin.toon_skin_tint = {1.00f, 0.86f, 0.80f, 0.35f};
    skin.lobe_params = {1.376f, 0.28f, 0.35f, 0.0f};
    skin.lobe_params2 = {0.55f, 1.0f, 0.0f, 0.0f};
    if (add_material(skin, skin_textures) == nullptr) {
        return;
    }

    renderer::MaterialTextures eye_textures = skin_textures;
    eye_textures.base_color = eye;
    renderer::MaterialUniforms eye_uniforms =
        base_uniforms({1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.18f, 1.0f, 1.0f},
                      renderer::MaterialFlagToon | renderer::MaterialFlagEye);
    eye_uniforms.toon_skin_tint = {0.18f, 0.46f, 0.96f, 0.0f};
    eye_uniforms.toon_params = {0.0f, 0.0f, 96.0f, 0.0f};
    eye_uniforms.eye_params = {0.20f, 0.075f, 0.055f, low_quality_ ? 0.0f : 0.35f};
    eye_uniforms.lobe_params = {1.376f, 0.28f, 0.35f, 0.0f};
    eye_uniforms.lobe_params2 = {0.10f, low_quality_ ? 0.0f : 1.0f, 0.0f, 0.0f};
    if (add_material(eye_uniforms, eye_textures) == nullptr) {
        return;
    }

    renderer::MaterialTextures mouth_textures = skin_textures;
    mouth_textures.base_color = white;
    renderer::MaterialUniforms mouth =
        base_uniforms({0.10f, 0.02f, 0.03f, 1.0f}, {0.0f, 0.9f, 1.0f, 1.0f},
                      renderer::MaterialFlagUnlit);
    if (add_material(mouth, mouth_textures) == nullptr) {
        return;
    }

    renderer::MaterialUniforms tongue =
        base_uniforms({0.74f, 0.27f, 0.31f, 1.0f}, {0.0f, 0.55f, 1.0f, 1.0f},
                      renderer::MaterialFlagToon | renderer::MaterialFlagSkin);
    tongue.toon_skin_tint = {1.0f, 0.92f, 0.92f, 0.18f};
    tongue.lobe_params2 = {0.25f, 1.0f, 0.0f, 0.0f};
    if (add_material(tongue, skin_textures) == nullptr) {
        return;
    }

    renderer::MaterialUniforms teeth =
        base_uniforms({0.93f, 0.90f, 0.82f, 1.0f}, {0.0f, 0.18f, 1.0f, 1.0f},
                      renderer::MaterialFlagToon | renderer::MaterialFlagTooth);
    teeth.lobe_params = {1.376f, 0.28f, 0.35f, 0.0f};
    teeth.lobe_params2 = {0.40f, 1.0f, 0.0f, 0.0f};
    renderer::MaterialTextures teeth_textures = skin_textures;
    teeth_textures.base_color = white;
    if (add_material(teeth, teeth_textures) == nullptr) {
        return;
    }

    renderer::MaterialUniforms lip =
        base_uniforms({0.68f, 0.30f, 0.31f, 1.0f}, {0.0f, 0.30f, 1.0f, 1.0f},
                      renderer::MaterialFlagToon | renderer::MaterialFlagLip);
    lip.lobe_params = {1.376f, 0.28f, 0.38f, 0.0f};
    lip.lobe_params2 = {0.40f, 1.0f, 0.0f, 0.0f};
    renderer::MaterialTextures lip_textures = skin_textures;
    lip_textures.base_color = white;
    if (add_material(lip, lip_textures) == nullptr) {
        return;
    }

    renderer::MaterialTextures hair_textures = skin_textures;
    hair_textures.base_color = hair;
    renderer::MaterialUniforms hair_uniforms =
        base_uniforms({0.17f, 0.10f, 0.24f, 1.0f}, {0.0f, 0.32f, 1.0f, 1.0f},
                      renderer::MaterialFlagToon | renderer::MaterialFlagHair);
    hair_uniforms.hair_params =
        low_quality_ ? Vec4{0.03f, 0.04f, 0.85f, 0.0f} : Vec4{0.06f, 0.12f, 0.85f, 0.0f};
    hair_uniforms.lobe_params = {1.376f, 0.28f, 0.35f, low_quality_ ? -0.35f : 0.30f};
    hair_uniforms.lobe_params2 = {0.40f, 1.0f, 0.0f, 0.0f};
    if (add_material(hair_uniforms, hair_textures) == nullptr) {
        return;
    }
    if (hair_mesh_ != nullptr) {
        for (FaceDraw& draw : hair_draws_) {
            draw.material = materials_[6].get();
        }
    }

    renderer::MaterialTextures panel_textures = skin_textures;
    panel_textures.base_color = panel;
    renderer::MaterialUniforms panel_uniforms =
        base_uniforms({1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 1.0f, 1.0f, 1.0f},
                      renderer::MaterialFlagUnlit);
    if (add_material(panel_uniforms, panel_textures) == nullptr) {
        return;
    }

    renderer::MaterialUniforms fill_uniforms =
        base_uniforms({0.96f, 0.56f, 0.34f, 1.0f}, {0.0f, 1.0f, 1.0f, 1.0f},
                      renderer::MaterialFlagUnlit);
    if (add_material(fill_uniforms, panel_textures) == nullptr) {
        return;
    }

    // The scalp patch is the last hair draw. It uses the opaque strand texture
    // so the skin cannot show through the crown.
    renderer::MaterialTextures hair_cap_textures = hair_textures;
    hair_cap_textures.base_color = hair_cap;
    renderer::MaterialUniforms hair_cap_uniforms = hair_uniforms;
    if (add_material(hair_cap_uniforms, hair_cap_textures) == nullptr) {
        return;
    }
    if (hair_mesh_ != nullptr && !hair_draws_.empty()) {
        hair_draws_.back().material = materials_[9].get();
        hair_draws_.back().always_visible = true;
    }
}

void VisageScene::regenerate_panel_texture(rhi::Device& device) {
    if (panel_texture_ == nullptr || device_ == nullptr) {
        return;
    }
    const u32 size = static_cast<u32>(kPanelTextureSize);
    if (panel_pixels_.size() != static_cast<usize>(size) * size * 4) {
        panel_pixels_.assign(static_cast<usize>(size) * size * 4, 0);
    }
    fill_rect(panel_pixels_, size, size, 0.0f, 0.0f, static_cast<f32>(size), static_cast<f32>(size),
              {0.045f, 0.035f, 0.055f, 1.0f});
    fill_rect(panel_pixels_, size, size, 2.0f, 2.0f, static_cast<f32>(size) - 4.0f,
              static_cast<f32>(size) - 4.0f, {0.12f, 0.09f, 0.14f, 1.0f});
    fill_rect(panel_pixels_, size, size, 6.0f, 6.0f, static_cast<f32>(size) - 12.0f,
              static_cast<f32>(size) - 12.0f, {0.055f, 0.042f, 0.066f, 1.0f});

    draw_text(panel_pixels_, size, size, 24.0f, 18.0f, 3.0f, "FACE 48 SHAPES",
              {0.98f, 0.82f, 0.66f, 1.0f});
    draw_text(panel_pixels_, size, size, 24.0f, 50.0f, 2.0f, rig_.expression().name,
              {0.95f, 0.66f, 0.42f, 1.0f});
    draw_text(panel_pixels_, size, size, 720.0f, 50.0f, 2.0f,
              low_quality_ ? "QUALITY LOW" : "QUALITY HIGH",
              low_quality_ ? Vec4{0.95f, 0.55f, 0.35f, 1.0f} : Vec4{0.55f, 0.90f, 0.70f, 1.0f});
    char status[128];
    std::snprintf(status, sizeof(status), "LOD %u  MORPHS %u/%u DROP %u  TRIS %u  HAIR %u",
                  static_cast<unsigned>(lod_decision_.lod),
                  static_cast<unsigned>(active_morph_count_),
                  static_cast<unsigned>(morphs_.targets.size()),
                  static_cast<unsigned>(lod_decision_.dropped_targets),
                  static_cast<unsigned>(face_triangle_count()),
                  static_cast<unsigned>(visible_hair_draws_.size()));
    draw_text(panel_pixels_, size, size, 24.0f, 68.0f, 1.5f, status,
              {0.70f, 0.85f, 0.98f, 1.0f});

    for (usize shape_index = 0; shape_index < anim::kFaceShapeCount; ++shape_index) {
        const anim::FaceShape& shape = anim::kFaceShapes[shape_index];
        const f32 row_y = kPanelRowStart + static_cast<f32>(shape_index) * kPanelRowHeight;
        if ((shape_index % 2) == 0) {
            fill_rect(panel_pixels_, size, size, 8.0f, row_y - 1.0f, 1008.0f, kPanelRowHeight - 1.0f,
                      {0.070f, 0.055f, 0.082f, 1.0f});
        }
        const Vec3 region = anim::face_region_color(shape.region);
        fill_rect(panel_pixels_, size, size, 12.0f, row_y + 5.0f, 8.0f, 8.0f,
                  {region.x, region.y, region.z, 1.0f});
        draw_text(panel_pixels_, size, size, 30.0f, row_y + 5.0f, 2.0f, shape.name,
                  {0.86f, 0.86f, 0.92f, 1.0f});
        // Track bed.
        fill_rect(panel_pixels_, size, size, kPanelTrackStart, row_y + 8.0f,
                  kPanelTrackEnd - kPanelTrackStart, 5.0f, {0.16f, 0.13f, 0.19f, 1.0f});
        fill_rect(panel_pixels_, size, size, kPanelTrackStart, row_y + 8.0f,
                  kPanelTrackEnd - kPanelTrackStart, 1.0f, {0.30f, 0.25f, 0.36f, 1.0f});
    }

    // Footer energy readout (mirrors the CPU shading model for the screenshot).
    const renderer::face::SkinSample skin_sample =
        renderer::face::skin_surface(0.7f, 0.45f, 0.55f, 0.30f);
    char footer[128];
    std::snprintf(footer, sizeof(footer), "SKIN %.2f/%.2f  HAIR %.2f/%.2f  EYE %.2f/%.2f",
                  static_cast<double>(skin_sample.wrap), static_cast<double>(skin_sample.transmission),
                  static_cast<double>(renderer::face::hair_anisotropic_specular(
                      {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f},
                      {0.3f, 0.3f, 1.0f}, 0.32f, 0.06f, 0.30f)),
                  static_cast<double>(renderer::face::hair_strand_transmission(0.4f, 0.8f, 0.85f)),
                  static_cast<double>(renderer::face::eye_shading(
                      {0.5f, 0.5f}, {0.0f, 0.0f}, {0.20f, 0.075f, 0.055f, 0.35f},
                      {0.3f, 0.3f, 1.0f}, {0.0f, 0.0f, 1.0f}).catchlight),
                  static_cast<double>(renderer::face::eye_shading(
                      {0.5f, 0.5f}, {0.0f, 0.0f}, {0.20f, 0.075f, 0.055f, 0.35f},
                      {0.3f, 0.3f, 1.0f}, {0.0f, 0.0f, 1.0f}).cornea));
    draw_text(panel_pixels_, size, size, 24.0f, 990.0f, 1.5f, footer, {0.55f, 0.75f, 0.95f, 1.0f});

    (void)device.upload_texture(*panel_texture_, panel_pixels_.data(), panel_pixels_.size());
    panel_dirty_ = false;
}

void VisageScene::update(rhi::Device& device) {
    if (device_ == nullptr || face_mesh_ == nullptr) {
        return;
    }
    rig_.set_time(time_);
    rig_.evaluate();
    state_ = rig_.state();

    // Morph weights in registry order, then correctives, then a bounded active
    // set selected by the current face LOD. The CPU applies only the selected
    // targets, so the per-frame cost is deterministic and bounded.
    morph_weights_.assign(morphs_.targets.size(), 0.0f);
    for (usize shape = 0; shape < anim::kFaceShapeCount; ++shape) {
        const i32 target = shape_target_[shape];
        if (target >= 0 && static_cast<usize>(target) < morph_weights_.size()) {
            morph_weights_[static_cast<usize>(target)] = rig_.weights().values[shape];
        }
    }
    anim::clamp_morph_weights(morph_weights_);
    morph_corrected_.assign(morphs_.targets.size(), 0.0f);

    // The corrective mask and the morph budget both depend on the selected LOD,
    // while the LOD depends on the number of active targets the correctives
    // produce. solve_face_morph_frame() evaluates that pair to a fixed point and
    // runs the correctives with the level selected for this frame, not the
    // previous frame's level.
    anim::FaceLodInput lod_input;
    lod_input.distance = view_distance_;
    lod_input.bounds_radius = face_bounds_radius_;
    lod_input.screen_height_px = static_cast<f32>(device.height());
    lod_input.vertical_fov_radians = 0.837758f;
    lod_input.active_morph_targets = 0; // filled by the frame solve below
    lod_input.vertex_count = static_cast<u32>(base_vertices_.size());
    const u32 previous_lod = lod_decision_.lod;
    const u32 previous_morphs = active_morph_count_;
    anim::solve_face_morph_frame(lod_model_, morphs_, correctives_, morph_weights_,
                                 morph_corrected_, lod_input, morph_budget_, lod_state_,
                                 lod_decision_, active_morphs_, &morph_frame_stats_);
    active_morph_count_ = static_cast<u32>(active_morphs_.targets.size());
    if (lod_decision_.lod != previous_lod || active_morph_count_ != previous_morphs) {
        panel_dirty_ = true;
    }

    morph_work_.resize(base_vertices_.size());
    work_vertices_.resize(base_vertices_.size());
    for (usize index = 0; index < base_vertices_.size(); ++index) {
        morph_work_[index] = {base_vertices_[index].position, base_vertices_[index].normal,
                              base_vertices_[index].tangent.xyz()};
    }
    (void)anim::apply_morphs_selected(morphs_, active_morphs_, morph_work_, true, &morph_stats_);
    for (usize index = 0; index < base_vertices_.size(); ++index) {
        work_vertices_[index] = base_vertices_[index];
        work_vertices_[index].position = morph_work_[index].position;
        work_vertices_[index].normal = morph_work_[index].normal;
        work_vertices_[index].tangent = Vec4(morph_work_[index].tangent, base_vertices_[index].tangent.w);
    }
    (void)face_mesh_->update_vertices(work_vertices_);

    // Pose: breathing bob on the head, saccade rotation on the eye bones.
    pose_.reset_to_bind(skeleton_);
    if (head_bone_ != anim::kInvalidBone) {
        const f32 bob = (state_.breath - 0.5f) * 0.018f;
        pose_.local[head_bone_].rotation =
            skeleton_.bone(head_bone_).bind_local.rotation *
            Quat::from_axis_angle({1.0f, 0.0f, 0.0f}, bob);
    }
    if (eye_left_bone_ != anim::kInvalidBone) {
        pose_.local[eye_left_bone_].rotation =
            skeleton_.bone(eye_left_bone_).bind_local.rotation *
            Quat::from_euler(-state_.gaze.y, state_.gaze.x, 0.0f);
    }
    if (eye_right_bone_ != anim::kInvalidBone) {
        pose_.local[eye_right_bone_].rotation =
            skeleton_.bone(eye_right_bone_).bind_local.rotation *
            Quat::from_euler(-state_.gaze.y, state_.gaze.x, 0.0f);
    }
    anim::compose_palette(pose_, skeleton_, false, palette_);
    for (renderer::Material* material : {materials_[0].get(), materials_[1].get(),
                                         materials_[2].get(), materials_[3].get(),
                                         materials_[4].get(), materials_[5].get(),
                                         materials_[6].get()}) {
        if (material != nullptr) {
            (void)material->update_palette(palette_);
        }
    }

    // Eye uniforms carry the saccade and the low-quality parallax switch.
    if (materials_.size() > 1 && materials_[1] != nullptr) {
        renderer::MaterialUniforms uniforms = material_uniforms_[1];
        uniforms.toon_params.x = state_.gaze.x;
        uniforms.toon_params.y = state_.gaze.y;
        uniforms.eye_params.w = low_quality_ ? 0.0f : 0.35f;
        // The corneal lens and the iris parallax are one coupled approximation:
        // the low tier disables both.
        uniforms.lobe_params2.y = low_quality_ ? 0.0f : 1.0f;
        material_uniforms_[1] = uniforms;
        (void)materials_[1]->update(uniforms);
    }
    if (materials_.size() > 6 && materials_[6] != nullptr) {
        renderer::MaterialUniforms uniforms = material_uniforms_[6];
        uniforms.hair_params =
            low_quality_ ? Vec4{0.03f, 0.04f, 0.85f, 0.0f} : Vec4{0.06f, 0.12f, 0.85f, 0.0f};
        // Low quality widens the strand lobe (negative anisotropy) and disables
        // the second specular lobe gain through hair_params.y.
        uniforms.lobe_params.w = low_quality_ ? -0.35f : 0.30f;
        material_uniforms_[6] = uniforms;
        (void)materials_[6]->update(uniforms);
    }

    update_panel_fill();
    if (panel_fill_mesh_ != nullptr && !fill_vertices_.empty()) {
        (void)panel_fill_mesh_->update_vertices(fill_vertices_);
    }

    if (panel_dirty_) {
        regenerate_panel_texture(device);
    }
}

void VisageScene::sort_hair(const Vec3& camera_position) {
    std::stable_sort(hair_draws_.begin(), hair_draws_.end(),
                     [&](const FaceDraw& a, const FaceDraw& b) {
                         const f32 da = length_squared(a.sort_center - camera_position);
                         const f32 db = length_squared(b.sort_center - camera_position);
                         return da > db; // farthest first: back-to-front
                     });

    // Hair LOD: keep every Nth card plus the always-visible scalp patch. Cards
    // are already back-to-front, so the reduced list stays sorted.
    visible_hair_draws_.clear();
    const u32 stride = std::max(lod_decision_.hair_card_stride, 1u);
    u32 card_index = 0;
    for (const FaceDraw& draw : hair_draws_) {
        if (draw.always_visible || (card_index % stride) == 0u) {
            visible_hair_draws_.push_back(draw);
        }
        ++card_index;
    }
}

bool VisageScene::set_expression(std::string_view name) {
    if (!rig_.set_expression(name)) {
        return false;
    }
    panel_dirty_ = true;
    return true;
}

void VisageScene::set_time(f64 time) {
    time_ = time;
}

void VisageScene::set_low_quality(bool low) {
    low_quality_ = low;
    panel_dirty_ = true;
}

void VisageScene::set_view_distance(f32 distance) {
    if (!std::isfinite(distance) || distance <= 0.0f) {
        return;
    }
    view_distance_ = distance;
}

void VisageScene::set_debug_panel(bool enabled) {
    debug_panel_ = enabled;
}

void VisageScene::set_override(u8 shape, f32 weight) {
    rig_.set_override(shape, weight);
}

void VisageScene::clear_overrides() {
    rig_.clear_overrides();
}

bool VisageScene::has_override(u8 shape) const {
    return rig_.has_override(shape);
}

} // namespace whale::visage_demo
