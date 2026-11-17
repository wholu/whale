#include "whale/facet/DrawList.h"

#include <algorithm>

namespace whale::facet {

void DrawList::clear() {
    commands_.clear();
    clip_stack_.clear();
    transform_stack_.clear();
    next_sequence_ = 1;
}

void DrawList::set_scale(f32 scale) {
    scale_ = std::max(0.01f, scale);
}

void DrawList::set_viewport(Rect viewport) {
    viewport_ = viewport;
}

void DrawList::push_clip(const Rect& clip) {
    if (clip_stack_.empty()) {
        clip_stack_.push_back(clip);
        return;
    }
    clip_stack_.push_back(clip_stack_.back().intersect(clip));
}

void DrawList::pop_clip() {
    if (!clip_stack_.empty()) {
        clip_stack_.pop_back();
    }
}

const Rect& DrawList::current_clip() const {
    static const Rect kNoClip{-1.0e9f, -1.0e9f, 2.0e9f, 2.0e9f};
    return clip_stack_.empty() ? kNoClip : clip_stack_.back();
}

void DrawList::push_transform(Vec2 translation, f32 scale, Vec2 pivot) {
    Transform transform;
    transform.scale = scale;
    // x -> scale * x + translation, expressed with a zero pivot. Keeping the
    // accumulated form as (S, O) makes nested subtree transforms exact:
    //   child(p) = Pc + (p - Pc) * Sc + Tc
    //   parent(x) = Sp * x + Op
    transform.translation = pivot * (1.0f - scale) + translation;
    transform.pivot = {};
    if (!transform_stack_.empty()) {
        const Transform& parent = transform_stack_.back();
        transform.translation =
            (parent.translation - pivot) * scale + pivot + translation;
        transform.scale = parent.scale * scale;
    }
    transform_stack_.push_back(transform);
}

void DrawList::pop_transform() {
    if (!transform_stack_.empty()) {
        transform_stack_.pop_back();
    }
}

void DrawList::append(DrawCommand command) {
    command.has_clip = !clip_stack_.empty();
    if (command.has_clip) {
        command.clip = clip_stack_.back();
    }
    if (!transform_stack_.empty()) {
        const Transform& transform = transform_stack_.back();
        command.rect = command.rect.scaled_around(transform.pivot, transform.scale)
                           .translated(transform.translation);
        // Clips stay in logical window space. A visual transform moves the
        // widget's pixels, not the viewport/scissor rectangle, so transforming
        // the clip here would let an animated panel draw outside its parent.
    }
    command.sequence = next_sequence_++;
    commands_.push_back(std::move(command));
}

void DrawList::add_solid(const Rect& rect, const Color& color, f32 corner_radius, f32 opacity,
                         f32 rotation) {
    if (rect.empty() || color.a <= 0.0f || opacity <= 0.0f) {
        return;
    }
    DrawCommand command;
    command.kind = DrawKind::SolidRect;
    command.rect = rect;
    command.brush = Brush::solid(color, corner_radius);
    command.opacity = std::clamp(opacity, 0.0f, 1.0f);
    command.rotation = rotation;
    append(std::move(command));
}

void DrawList::add_brush(const Rect& rect, const Brush& brush, f32 opacity, f32 rotation) {
    if (rect.empty() || !brush.visible() || opacity <= 0.0f) {
        return;
    }
    DrawCommand command;
    command.kind = brush.kind == BrushKind::NineSlice ? DrawKind::NineSlice : DrawKind::TexturedRect;
    if (brush.kind == BrushKind::Solid || brush.texture == 0) {
        command.kind = DrawKind::SolidRect;
    }
    command.rect = rect;
    command.brush = brush;
    command.opacity = std::clamp(opacity, 0.0f, 1.0f);
    command.rotation = rotation;
    append(std::move(command));
}

void DrawList::add_border(const Rect& rect, const Color& color, f32 width, f32 corner_radius,
                          f32 opacity) {
    if (rect.empty() || color.a <= 0.0f || width <= 0.0f || opacity <= 0.0f) {
        return;
    }
    DrawCommand command;
    command.kind = DrawKind::SolidRect;
    command.rect = rect;
    command.brush = Brush::solid(color, corner_radius);
    command.border_width = width;
    command.opacity = std::clamp(opacity, 0.0f, 1.0f);
    append(std::move(command));
}

void DrawList::add_text(const Rect& rect, std::string_view text, const std::string& font,
                        f32 font_size, const Color& color, TextAlign align,
                        TextVerticalAlign vertical_align, f32 opacity, f32 rotation) {
    if (rect.empty() || text.empty() || color.a <= 0.0f || opacity <= 0.0f) {
        return;
    }
    DrawCommand command;
    command.kind = DrawKind::Text;
    command.rect = rect;
    command.text = std::string(text);
    command.font = font;
    command.font_size = font_size;
    command.brush.color = color;
    command.text_align = align;
    command.text_vertical_align = vertical_align;
    command.opacity = std::clamp(opacity, 0.0f, 1.0f);
    command.rotation = rotation;
    append(std::move(command));
}

} // namespace whale::facet
