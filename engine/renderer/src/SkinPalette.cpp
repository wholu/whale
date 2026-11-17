#include "whale/renderer/SkinPalette.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::renderer {

SkinPalette::SkinPalette() {
    for (Mat4& matrix : matrices_) {
        matrix = Mat4::identity();
    }
}

SkinPalette::~SkinPalette() = default;

bool SkinPalette::create(rhi::Device& device) {
    buffer_ = device.create_buffer(nullptr, kSkinPaletteBytes, rhi::BufferUsage::Uniform);
    if (!buffer_ || !buffer_->write(matrices_, kSkinPaletteBytes)) {
        WHALE_LOG_ERROR("renderer", "failed to create the skin palette buffer");
        buffer_.reset();
        return false;
    }
    return true;
}

bool SkinPalette::update(std::span<const Mat4> matrices) {
    if (!buffer_) {
        return false;
    }
    for (Mat4& matrix : matrices_) {
        matrix = Mat4::identity();
    }
    const usize count = std::min<usize>(matrices.size(), kMaxSkinBones);
    for (usize index = 0; index < count; ++index) {
        matrices_[index] = matrices[index];
    }
    return buffer_->write(matrices_, kSkinPaletteBytes);
}

const Mat4& SkinPalette::matrix(u32 index) const noexcept {
    static const Mat4 identity = Mat4::identity();
    return index < kMaxSkinBones ? matrices_[index] : identity;
}

const rhi::Buffer& SkinPalette::buffer() const {
    return *buffer_;
}

} // namespace whale::renderer
