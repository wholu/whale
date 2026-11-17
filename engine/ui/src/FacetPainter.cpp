#include "whale/ui/FacetPainter.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::ui {
namespace {

constexpr f32 kBakedSizes[] = {12.0f, 14.0f, 16.0f, 18.0f, 20.0f, 22.0f,
                               24.0f, 28.0f, 32.0f, 36.0f, 40.0f};

ImU32 to_u32(const facet::Color& color, f32 opacity) {
    const auto channel = [](f32 value) {
        return static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    return IM_COL32(channel(color.r), channel(color.g), channel(color.b),
                    channel(color.a * std::clamp(opacity, 0.0f, 1.0f)));
}

struct PixelRect {
    f32 x0 = 0.0f;
    f32 y0 = 0.0f;
    f32 x1 = 0.0f;
    f32 y1 = 0.0f;
};

PixelRect snap(const facet::Rect& rect, f32 scale) {
    PixelRect result;
    result.x0 = std::round(rect.x * scale);
    result.y0 = std::round(rect.y * scale);
    result.x1 = std::round((rect.x + rect.width) * scale);
    result.y1 = std::round((rect.y + rect.height) * scale);
    if (result.x1 < result.x0) {
        std::swap(result.x1, result.x0);
    }
    if (result.y1 < result.y0) {
        std::swap(result.y1, result.y0);
    }
    return result;
}

std::array<ImVec2, 4> rotated_corners(const PixelRect& rect, f32 rotation, ImVec2 pivot) {
    const f32 cosine = std::cos(rotation);
    const f32 sine = std::sin(rotation);
    const auto transform = [&](f32 x, f32 y) {
        const f32 dx = x - pivot.x;
        const f32 dy = y - pivot.y;
        return ImVec2{pivot.x + dx * cosine - dy * sine, pivot.y + dx * sine + dy * cosine};
    };
    return {transform(rect.x0, rect.y0), transform(rect.x1, rect.y0),
            transform(rect.x1, rect.y1), transform(rect.x0, rect.y1)};
}

} // namespace

struct FacetPainter::Impl : facet::TextMeasurer {
    ImFont* fonts[sizeof(kBakedSizes) / sizeof(kBakedSizes[0])] = {};
    std::unordered_map<u64, ImTextureID> textures;
    bool initialized = false;

    [[nodiscard]] ImFont* pick(f32 size) const {
        ImFont* best = nullptr;
        f32 best_distance = 1.0e9f;
        for (ImFont* font : fonts) {
            if (font == nullptr) {
                continue;
            }
            const f32 distance = std::fabs(font->LegacySize - size);
            if (distance < best_distance) {
                best_distance = distance;
                best = font;
            }
        }
        return best;
    }

    [[nodiscard]] facet::TextMetrics measure(std::string_view font_name, f32 size,
                                           std::string_view text) const override {
        (void)font_name;
        ImFont* font = pick(size);
        if (font == nullptr) {
            facet::MonospaceTextMeasurer fallback;
            return fallback.measure(font_name, size, text);
        }
        const ImVec2 measured =
            font->CalcTextSizeA(size, 1.0e9f, 0.0f, text.data(), text.data() + text.size());
        return {{measured.x, measured.y}, line_height(font_name, size), measured.y * 0.82f};
    }

    [[nodiscard]] f32 line_height(std::string_view font_name, f32 size) const override {
        (void)font_name;
        ImFont* font = pick(size);
        if (font == nullptr) {
            facet::MonospaceTextMeasurer fallback;
            return fallback.line_height(font_name, size);
        }
        return font->CalcTextSizeA(size, 1.0e9f, 0.0f, "Mg").y;
    }
};

FacetPainter::FacetPainter() : impl_(std::make_unique<Impl>()) {}
FacetPainter::~FacetPainter() = default;

bool FacetPainter::initialize() {
    if (ImGui::GetCurrentContext() == nullptr) {
        return false;
    }
    if (impl_->initialized) {
        return true;
    }
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts == nullptr) {
        return false;
    }
    usize index = 0;
    for (f32 size : kBakedSizes) {
        ImFontConfig config;
        config.SizePixels = size;
        config.OversampleH = 2;
        config.OversampleV = 2;
        config.PixelSnapH = true;
        impl_->fonts[index++] = io.Fonts->AddFontDefault(&config);
    }
    // Build immediately so measurements on the first UI frame are valid and
    // ImGui's backend uploads the final atlas in its first NewFrame.
    io.Fonts->Build();
    impl_->initialized = true;
    return true;
}

void FacetPainter::shutdown() {
    impl_->initialized = false;
    impl_->textures.clear();
    for (ImFont*& font : impl_->fonts) {
        font = nullptr;
    }
}

void FacetPainter::register_texture(u64 id, void* imgui_texture) {
    impl_->textures[id] = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(imgui_texture));
}

void FacetPainter::unregister_texture(u64 id) {
    impl_->textures.erase(id);
}

void FacetPainter::clear_textures() {
    impl_->textures.clear();
}

const facet::TextMeasurer& FacetPainter::text_measurer() const {
    return *impl_;
}

bool FacetPainter::valid() const {
    return impl_->initialized && ImGui::GetCurrentContext() != nullptr;
}

void FacetPainter::paint(const facet::DrawList& draw_list, f32 dpi_scale) const {
    if (!valid()) {
        return;
    }
    ImDrawList* list = ImGui::GetForegroundDrawList();
    if (list == nullptr) {
        return;
    }
    list->Flags |= ImDrawListFlags_AntiAliasedFill | ImDrawListFlags_AntiAliasedLines;
    const f32 scale = std::max(0.25f, dpi_scale);

    for (const facet::DrawCommand& command : draw_list.commands()) {
        if (command.has_clip) {
            const PixelRect clip = snap(command.clip, scale);
            list->PushClipRect(ImVec2(clip.x0, clip.y0), ImVec2(clip.x1, clip.y1), true);
        }
        const PixelRect rect = snap(command.rect, scale);
        const ImU32 color = to_u32(command.brush.color, command.opacity);
        const ImVec2 pivot{(rect.x0 + rect.x1) * 0.5f, (rect.y0 + rect.y1) * 0.5f};

        switch (command.kind) {
        case facet::DrawKind::SolidRect:
            if (command.border_width > 0.0f) {
                const f32 width = std::max(1.0f, command.border_width * scale);
                list->AddRect(ImVec2(rect.x0 + width * 0.5f, rect.y0 + width * 0.5f),
                              ImVec2(rect.x1 - width * 0.5f, rect.y1 - width * 0.5f), color,
                              command.brush.corner_radius * scale, 0, width);
            } else if (command.rotation != 0.0f) {
                const auto corners = rotated_corners(rect, command.rotation, pivot);
                list->AddQuadFilled(corners[0], corners[1], corners[2], corners[3], color);
            } else {
                list->AddRectFilled(ImVec2(rect.x0, rect.y0), ImVec2(rect.x1, rect.y1), color,
                                    command.brush.corner_radius * scale);
            }
            break;
        case facet::DrawKind::TexturedRect: {
            const auto iterator = impl_->textures.find(command.brush.texture);
            if (iterator == impl_->textures.end() || iterator->second == 0) {
                if (command.rotation != 0.0f) {
                    const auto corners = rotated_corners(rect, command.rotation, pivot);
                    list->AddQuadFilled(corners[0], corners[1], corners[2], corners[3], color);
                } else {
                    list->AddRectFilled(ImVec2(rect.x0, rect.y0), ImVec2(rect.x1, rect.y1), color,
                                        command.brush.corner_radius * scale);
                }
                break;
            }
            const facet::Rect& uv = command.brush.uv;
            const ImVec2 uv0{uv.x, uv.y};
            const ImVec2 uv1{uv.x + uv.width, uv.y + uv.height};
            if (command.rotation != 0.0f) {
                const auto corners = rotated_corners(rect, command.rotation, pivot);
                list->AddImageQuad(iterator->second, corners[0], corners[1], corners[2], corners[3],
                                   uv0, ImVec2(uv1.x, uv0.y), uv1, ImVec2(uv0.x, uv1.y), color);
            } else {
                list->AddImage(iterator->second, ImVec2(rect.x0, rect.y0), ImVec2(rect.x1, rect.y1),
                               uv0, uv1, color);
            }
            break;
        }
        case facet::DrawKind::NineSlice: {
            const auto iterator = impl_->textures.find(command.brush.texture);
            const facet::Brush& brush = command.brush;
            const f32 left = std::max(0.0f, brush.slice.left) * scale;
            const f32 top = std::max(0.0f, brush.slice.top) * scale;
            const f32 right = std::max(0.0f, brush.slice.right) * scale;
            const f32 bottom = std::max(0.0f, brush.slice.bottom) * scale;
            const f32 width = rect.x1 - rect.x0;
            const f32 height = rect.y1 - rect.y0;
            const f32 wl = std::min(left, width * 0.5f);
            const f32 wr = std::min(right, width * 0.5f);
            const f32 ht = std::min(top, height * 0.5f);
            const f32 hb = std::min(bottom, height * 0.5f);
            const std::array<f32, 4> xs{rect.x0, rect.x0 + wl, rect.x1 - wr, rect.x1};
            const std::array<f32, 4> ys{rect.y0, rect.y0 + ht, rect.y1 - hb, rect.y1};
            const bool have_texture = iterator != impl_->textures.end() && iterator->second != 0;
            const facet::Rect& uv = brush.uv;
            const f32 nw = brush.texture_size.x > 0.0f ? brush.texture_size.x : 1.0f;
            const f32 nh = brush.texture_size.y > 0.0f ? brush.texture_size.y : 1.0f;
            const f32 us[4] = {uv.x,
                               uv.x + uv.width * std::min(1.0f, brush.slice.left / nw),
                               uv.x + uv.width * (1.0f - std::min(1.0f, brush.slice.right / nw)),
                               uv.x + uv.width};
            const f32 vs[4] = {uv.y,
                               uv.y + uv.height * std::min(1.0f, brush.slice.top / nh),
                               uv.y + uv.height * (1.0f - std::min(1.0f, brush.slice.bottom / nh)),
                               uv.y + uv.height};
            for (u32 row = 0; row < 3; ++row) {
                for (u32 column = 0; column < 3; ++column) {
                    const f32 x0 = xs[column];
                    const f32 x1 = xs[column + 1];
                    const f32 y0 = ys[row];
                    const f32 y1 = ys[row + 1];
                    if (x1 <= x0 || y1 <= y0) {
                        continue;
                    }
                    if (have_texture) {
                        list->AddImage(iterator->second, ImVec2(x0, y0), ImVec2(x1, y1),
                                       ImVec2(us[column], vs[row]),
                                       ImVec2(us[column + 1], vs[row + 1]), color);
                    } else {
                        list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), color);
                    }
                }
            }
            break;
        }
        case facet::DrawKind::Text: {
            ImFont* font = impl_->pick(command.font_size * scale);
            if (font == nullptr) {
                break;
            }
            const f32 font_size = command.font_size * scale;
            const ImVec2 measured = font->CalcTextSizeA(font_size, 1.0e9f, 0.0f,
                                                        command.text.c_str(),
                                                        command.text.c_str() + command.text.size());
            f32 x = rect.x0;
            if (command.text_align == facet::TextAlign::Center) {
                x = (rect.x0 + rect.x1) * 0.5f - measured.x * 0.5f;
            } else if (command.text_align == facet::TextAlign::Right) {
                x = rect.x1 - measured.x;
            }
            f32 y = rect.y0;
            if (command.text_vertical_align == facet::TextVerticalAlign::Center) {
                y = (rect.y0 + rect.y1) * 0.5f - measured.y * 0.5f;
            } else if (command.text_vertical_align == facet::TextVerticalAlign::Bottom) {
                y = rect.y1 - measured.y;
            }
            list->AddText(font, font_size, ImVec2(std::round(x), std::round(y)), color,
                          command.text.c_str(), command.text.c_str() + command.text.size());
            break;
        }
        }

        if (command.has_clip) {
            list->PopClipRect();
        }
    }
}

} // namespace whale::ui
