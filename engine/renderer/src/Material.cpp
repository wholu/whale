#include "whale/renderer/Material.h"

#include "whale/core/Log.h"
#include "whale/material/MaterialPermutation.h"

namespace whale::renderer {

Mat4 normal_matrix(const Mat4& model) {
    // The inverse transpose only exists when the model matrix is invertible. A
    // degenerate model - a zero scale on any axis - has no inverse, and the
    // inverse answers with a zero matrix, which the shader turns into a zero
    // normal for every vertex: the object shades black, or worse, and nothing
    // anywhere says why. Consume the outcome report,

    // matrix of a transform that neither rotates nor scales.
    //
    // The fallback is a visible behaviour change for a degenerate model: the
    // normals are left untransformed instead of being annihilated. Identity is
    // the neutral answer and the only one that keeps lighting defined.
    bool invertible = false;
    const Mat4 inverse_model = model.inverse(invertible);
    if (!invertible) {
        WHALE_LOG_ERROR("renderer.normal",
                        "model matrix is not invertible; using identity for the normal matrix");
        return Mat4::identity();
    }
    Mat4 result = inverse_model.transposed();
    // The shader consumes mat3(normalMatrix); zero the translation column for clarity.
    result.m[12] = 0.0f;
    result.m[13] = 0.0f;
    result.m[14] = 0.0f;
    result.m[15] = 1.0f;
    return result;
}

u32 shader_permutation(u32 material_flags) {
    // Single source of truth shared with the graph compiler's permutation key.
    return material::uber_shader_permutation(material_flags);
}

Material::Material() = default;
Material::~Material() {
    if (bindless_ != nullptr && bindless_textures_.valid()) {
        bindless_->release(bindless_textures_);
    }
}

bool Material::create(rhi::Device& device, const rhi::DescriptorSetLayout& layout,
                      const MaterialUniforms& uniforms, const MaterialTextures& textures,
                      const rhi::Sampler& sampler, BindlessTextureTable* bindless, bool with_prev_palette) {
    if (textures.base_color == nullptr || textures.normal == nullptr || textures.orm == nullptr ||
        textures.emissive == nullptr) {
        WHALE_LOG_ERROR("renderer", "material requires four non-null texture slots");
        return false;
    }

    MaterialUniforms record = uniforms;
    if (bindless != nullptr) {
        const BindlessMaterialTextures indices = bindless->acquire(
            *textures.base_color, *textures.normal, *textures.orm, *textures.emissive, textures.toon_ramp);
        if (!indices.valid()) {
            WHALE_LOG_ERROR("renderer", "failed to acquire bindless texture slots");
            return false;
        }
        set_material_texture_slots(record, indices);
        bindless_ = bindless;
        bindless_textures_ = indices;
    }

    uniforms_ = device.create_buffer(nullptr, sizeof(MaterialUniforms), rhi::BufferUsage::Uniform);
    if (!uniforms_ || !uniforms_->write(&record, sizeof(record))) {
        WHALE_LOG_ERROR("renderer", "failed to create the material uniform buffer");
        return false;
    }

    palette_ = std::make_unique<SkinPalette>();
    if (!palette_->create(device)) {
        return false;
    }

    set_ = device.create_descriptor_set(layout);
    if (!set_) {
        WHALE_LOG_ERROR("renderer", "failed to allocate the material descriptor set");
        return false;
    }
    set_->write_uniform_buffer(0, *uniforms_, sizeof(MaterialUniforms));
    if (bindless == nullptr) {
        set_->write_combined_image_sampler(1, *textures.base_color, sampler);
        set_->write_combined_image_sampler(2, *textures.normal, sampler);
        set_->write_combined_image_sampler(3, *textures.orm, sampler);
        set_->write_combined_image_sampler(4, *textures.emissive, sampler);
        set_->write_combined_image_sampler(
            6, textures.toon_ramp != nullptr ? *textures.toon_ramp : *textures.base_color, sampler);
    }
    set_->write_uniform_buffer(5, palette_->buffer(), kSkinPaletteBytes);
    if (with_prev_palette) {
        prev_palette_ = std::make_unique<SkinPalette>();
        if (!prev_palette_->create(device)) {
            return false;
        }
        set_->write_uniform_buffer(7, prev_palette_->buffer(), kSkinPaletteBytes);
    }

    permutation_ = shader_permutation(record.flags);
    uniforms_copy_ = record;
    return true;
}

bool Material::update(const MaterialUniforms& uniforms) {
    if (!uniforms_) {
        return false;
    }
    MaterialUniforms record = uniforms;
    if (bindless_) {
        // Animation or gameplay code updates transforms through this path and does not know the
        // array slots; keep the values written by create().
        set_material_texture_slots(record, bindless_textures_);
    }
    if (!uniforms_->write(&record, sizeof(record))) {
        return false;
    }
    uniforms_copy_ = record;
    return true;
}

bool Material::update_palette(std::span<const Mat4> matrices) {
    return palette_ != nullptr && palette_->update(matrices);
}

bool Material::update_prev_palette(std::span<const Mat4> matrices) {
    return prev_palette_ != nullptr && prev_palette_->update(matrices);
}

const Mat4& Material::debug_read_prev_palette(u32 index) const noexcept {
    static const Mat4 identity = Mat4::identity();
    return prev_palette_ != nullptr ? prev_palette_->matrix(index) : identity;
}

bool Material::valid() const {
    return uniforms_ != nullptr && set_ != nullptr;
}

const rhi::DescriptorSet& Material::descriptor_set() const {
    WHALE_ASSERT(valid(), "Material is not valid");
    return *set_;
}

u32 Material::permutation() const {
    return permutation_;
}

} // namespace whale::renderer
