#include "whale/facet/Widget.h"

#include "whale/facet/DataContext.h"
#include "whale/facet/Observable.h"
#include "whale/facet/UiRoot.h"

#include <algorithm>
#include <cmath>

namespace whale::facet {

Widget::Widget(std::string name) : name_(std::move(name)), style_(default_widget_style()) {}

Widget::~Widget() = default;

Widget& Widget::add_child(std::unique_ptr<Widget> child, Slot slot) {
    if (child == nullptr) {
        return *this;
    }
    child->parent_ = this;
    child->set_root(root_);
    Child entry;
    entry.widget = std::move(child);
    entry.slot = slot;
    children_.push_back(std::move(entry));
    if (root_ != nullptr) {
        // A widget added to a live tree can carry bindings (code-built HUDs).
        // Resolve now so the first frame after insertion applies them. Documents
        // were already resolved against their declared constants at load time.
        children_.back().widget->for_each([this](Widget& widget) {
            if (!widget.bindings_resolved()) {
                widget.resolve_bindings(root_->data());
            }
        });
    }
    invalidate(Invalidation::ChildOrder);
    return *children_.back().widget;
}

std::unique_ptr<Widget> Widget::remove_child(Widget* child) {
    for (auto iterator = children_.begin(); iterator != children_.end(); ++iterator) {
        if (iterator->widget.get() != child) {
            continue;
        }
        std::unique_ptr<Widget> removed = std::move(iterator->widget);
        if (root_ != nullptr) {
            root_->notify_subtree_detached(removed.get());
        }
        removed->parent_ = nullptr;
        removed->set_root(nullptr);
        children_.erase(iterator);
        invalidate(Invalidation::ChildOrder);
        return removed;
    }
    return nullptr;
}

void Widget::clear_children() {
    for (Child& child : children_) {
        if (root_ != nullptr) {
            root_->notify_subtree_detached(child.widget.get());
        }
        child.widget->set_root(nullptr);
        child.widget->parent_ = nullptr;
    }
    children_.clear();
    invalidate(Invalidation::ChildOrder);
}

Widget* Widget::child_at(usize index) const {
    return index < children_.size() ? children_[index].widget.get() : nullptr;
}

const Slot& Widget::slot_at(usize index) const {
    return children_[index].slot;
}

Slot& Widget::slot_at(usize index) {
    return children_[index].slot;
}

Widget* Widget::find_by_name(std::string_view value) {
    if (value == name_) {
        return this;
    }
    for (Child& child : children_) {
        if (Widget* found = child.widget->find_by_name(value)) {
            return found;
        }
    }
    return nullptr;
}

const Widget* Widget::find_by_name(std::string_view value) const {
    if (value == name_) {
        return this;
    }
    for (const Child& child : children_) {
        if (const Widget* found = child.widget->find_by_name(value)) {
            return found;
        }
    }
    return nullptr;
}

void Widget::for_each(const std::function<void(Widget&)>& visitor) {
    visitor(*this);
    for (Child& child : children_) {
        child.widget->for_each(visitor);
    }
}

void Widget::for_each(const std::function<void(const Widget&)>& visitor) const {
    visitor(*this);
    for (const Child& child : children_) {
        static_cast<const Widget*>(child.widget.get())->for_each(visitor);
    }
}

void Widget::set_visibility(Visibility value) {
    if (visibility_ == value) {
        return;
    }
    visibility_ = value;
    if (value == Visibility::Collapsed) {
        measure_dirty_ = true;
        arrange_dirty_ = true;
    }
    invalidate(Invalidation::Visibility);
}

void Widget::set_enabled(bool value) {
    if (enabled_ == value) {
        return;
    }
    enabled_ = value;
    if (!enabled_) {
        pressed_ = false;
    }
    invalidate(Invalidation::Paint);
}

void Widget::set_focusable(bool value) {
    focusable_ = value;
    if (value) {
        interactive_ = true;
    }
}

void Widget::set_interactive(bool value) {
    interactive_ = value;
}

void Widget::set_focused(bool value) {
    if (focused_ == value) {
        return;
    }
    focused_ = value;
    on_focus_changed(value);
    invalidate(Invalidation::Paint);
}

void Widget::set_hovered(bool value) {
    if (hovered_ == value) {
        return;
    }
    hovered_ = value;
    on_hover_changed(value);
    invalidate(Invalidation::Paint);
}

void Widget::set_pressed(bool value) {
    if (pressed_ == value) {
        return;
    }
    pressed_ = value;
    on_press_changed(value);
    invalidate(Invalidation::Paint);
}

void Widget::set_clips_children(bool value) {
    if (clips_children_ == value) {
        return;
    }
    clips_children_ = value;
    invalidate(Invalidation::Paint);
}

void Widget::set_z_order(f32 value) {
    if (z_order_ == value) {
        return;
    }
    z_order_ = value;
    invalidate(Invalidation::Paint);
    if (parent_ != nullptr) {
        parent_->invalidate(Invalidation::Paint);
    }
}

void Widget::set_style(WidgetStyle style, std::string style_name) {
    style_ = std::move(style);
    style_name_ = std::move(style_name);
    invalidate(Invalidation::Layout);
}

void Widget::set_opacity(f32 value) {
    const f32 clamped = std::clamp(value, 0.0f, 1.0f);
    if (opacity_ == clamped) {
        return;
    }
    opacity_ = clamped;
    invalidate(Invalidation::Paint);
}

void Widget::invalidate(Invalidation reason) {
    if (has_flag(reason, Invalidation::Layout) || has_flag(reason, Invalidation::ChildOrder) ||
        has_flag(reason, Invalidation::Visibility)) {
        measure_dirty_ = true;
        arrange_dirty_ = true;
        notify_layout_parents();
    }
    if (root_ != nullptr) {
        root_->mark_dirty(reason);
    }
}

void Widget::notify_layout_parents() {
    Widget* current = parent_;
    while (current != nullptr) {
        current->measure_dirty_ = true;
        current->arrange_dirty_ = true;
        current = current->parent_;
    }
}

void Widget::set_root(UiRoot* root) {
    root_ = root;
    if (root == nullptr) {
        // Detached subtrees may be attached to another root with a different
        // DataContext; force bindings to resolve again on the next attach.
        bindings_resolved_ = false;
    }
    for (Child& child : children_) {
        child.widget->set_root(root);
    }
}

void Widget::measure(const LayoutContext& context) {
    if (!measure_dirty_) {
        return;
    }
    if (visibility_ == Visibility::Collapsed) {
        desired_size_ = {};
        measure_dirty_ = false;
        return;
    }
    const Vec2 content = measure_self(context);
    desired_size_ = {content.x + style_.padding.horizontal(), content.y + style_.padding.vertical()};
    measure_dirty_ = false;
    ++measure_calls_;
}

Vec2 Widget::measure_self(const LayoutContext& context) {
    (void)context;
    return {};
}

void Widget::arrange(const Rect& rect) {
    if (!arrange_dirty_ && geometry_ == rect) {
        return;
    }
    geometry_ = rect;
    arrange_dirty_ = false;
    ++arrange_calls_;
    arrange_children();
}

const VisualStyle& Widget::visual_state() const {
    if (!enabled_) {
        return style_.disabled;
    }
    if (pressed_ && style_.pressed.background.kind != BrushKind::None) {
        return style_.pressed;
    }
    if (hovered_ && style_.hovered.background.kind != BrushKind::None) {
        return style_.hovered;
    }
    return style_.normal;
}

Rect Widget::visual_rect() const {
    return geometry_;
}

void Widget::paint(DrawList& list, f32 inherited_opacity, const Rect& parent_clip) const {
    if (!paints(visibility_)) {
        return;
    }
    const f32 opacity = inherited_opacity * opacity_ * style_.opacity;
    if (opacity <= 0.0f) {
        return;
    }
    ++paint_calls_;

    const bool transformed = translation_.x != 0.0f || translation_.y != 0.0f || scale_ != 1.0f;
    if (transformed) {
        list.push_transform(translation_, scale_, geometry_.center());
    }

    const VisualStyle& visual = visual_state();
    const Rect rect = visual_rect();
    if (!parent_clip.empty()) {
        list.push_clip(parent_clip);
    }
    const f32 radius = visual.corner_radius > 0.0f ? visual.corner_radius : visual.background.corner_radius;
    if (visual.background.visible()) {
        Brush background = visual.background;
        background.color = background.color * tint_;
        list.add_brush(rect, background, opacity, rotation_);
    }
    if (visual.border.visible() && visual.border_width > 0.0f) {
        list.add_border(rect, visual.border.color * tint_, visual.border_width, radius, opacity);
    }
    if (visual.overlay.a > 0.0f) {
        list.add_solid(rect, visual.overlay * tint_, radius, opacity, rotation_);
    }
    if (focused_ && enabled_ && style_.focused.border.visible() &&
        style_.focused.border_width > 0.0f) {
        list.add_border(rect, style_.focused.border.color * tint_, style_.focused.border_width,
                        radius, opacity);
    }
    paint_self(list, visual, opacity);
    if (!parent_clip.empty()) {
        list.pop_clip();
    }

    if (hit_tests_children(visibility_) && !children_.empty()) {
        const Rect child_clip = clips_children_ ? parent_clip.intersect(geometry_) : parent_clip;
        if (!child_clip.empty()) {
            list.push_clip(child_clip);
            std::vector<usize> order;
            order.reserve(children_.size());
            children_in_paint_order(order);
            for (usize index : order) {
                children_[index].widget->paint(list, opacity, child_clip);
            }
            list.pop_clip();
        }
    }

    if (transformed) {
        list.pop_transform();
    }
}

void Widget::paint_self(DrawList& list, const VisualStyle& visual, f32 opacity) const {
    (void)list;
    (void)visual;
    (void)opacity;
}

void Widget::children_in_paint_order(std::vector<usize>& order) const {
    order.resize(children_.size());
    for (usize index = 0; index < children_.size(); ++index) {
        order[index] = index;
    }
}

Widget* Widget::hit_test(Vec2 point, const Rect& parent_clip) {
    if (!is_visible(visibility_) || !parent_clip.contains(point)) {
        return nullptr;
    }
    const Rect clip = clips_children_ ? parent_clip.intersect(geometry_) : parent_clip;
    if (hit_tests_children(visibility_)) {
        std::vector<usize> order;
        order.reserve(children_.size());
        children_in_paint_order(order);
        for (auto iterator = order.rbegin(); iterator != order.rend(); ++iterator) {
            if (*iterator >= children_.size()) {
                continue;
            }
            if (Widget* found = children_[*iterator].widget->hit_test(point, clip)) {
                return found;
            }
        }
    }
    if (accepts_pointer() && geometry_.contains(point)) {
        return this;
    }
    return nullptr;
}

Widget* Widget::hit_test_self_only(Vec2 point) {
    return accepts_pointer() && geometry_.contains(point) ? this : nullptr;
}

void Widget::play_animation(std::shared_ptr<const Timeline> timeline, bool loop, f32 speed,
                            f32 from_time) {
    animation_ = std::make_unique<AnimationState>(std::move(timeline), loop, speed);
    animation_->play(from_time);
    apply_animation_values(animation_->values());
}

void Widget::stop_animation() {
    if (animation_ != nullptr) {
        animation_->stop(true);
        apply_animation_values(animation_->values());
        animation_.reset();
    }
}

void Widget::update_animation(f32 delta_seconds) {
    if (animation_ == nullptr) {
        return;
    }
    if (animation_->update(delta_seconds)) {
        apply_animation_values(animation_->values());
    }
}

bool Widget::animation_playing() const {
    return animation_ != nullptr && animation_->playing();
}

void Widget::apply_animation_values(const AnimationValues& values) {
    bool changed = false;
    if (values.has(AnimProperty::Opacity)) {
        const f32 value = std::clamp(values.opacity, 0.0f, 1.0f);
        if (opacity_ != value) {
            opacity_ = value;
            changed = true;
        }
    }
    if (values.has(AnimProperty::TranslationX)) {
        if (translation_.x != values.translation_x) {
            translation_.x = values.translation_x;
            changed = true;
        }
    }
    if (values.has(AnimProperty::TranslationY)) {
        if (translation_.y != values.translation_y) {
            translation_.y = values.translation_y;
            changed = true;
        }
    }
    if (values.has(AnimProperty::Scale)) {
        if (scale_ != values.scale) {
            scale_ = values.scale;
            changed = true;
        }
    }
    if (values.has(AnimProperty::Rotation)) {
        if (rotation_ != values.rotation) {
            rotation_ = values.rotation;
            changed = true;
        }
    }
    Color next = tint_;
    if (values.has(AnimProperty::TintR)) {
        next.r = values.tint_r;
    }
    if (values.has(AnimProperty::TintG)) {
        next.g = values.tint_g;
    }
    if (values.has(AnimProperty::TintB)) {
        next.b = values.tint_b;
    }
    if (values.has(AnimProperty::TintA)) {
        next.a = values.tint_a;
    }
    if (!(next == tint_)) {
        tint_ = next;
        changed = true;
    }
    if (changed) {
        invalidate(Invalidation::Paint);
    }
}

void Widget::add_binding(BindingDesc binding) {
    bindings_.push_back(std::move(binding));
    bindings_resolved_ = false;
    if (root_ != nullptr) {
        resolve_bindings(root_->data());
    }
}

void Widget::set_bound_text(const std::string& value) {
    (void)value;
}

void Widget::set_bound_value(f32 value) {
    (void)value;
}

f32 Widget::bound_value() const {
    return 0.0f;
}

void Widget::resolve_bindings(DataContext& context) {
    binding_updates_.clear();
    bindings_resolved_ = true;
    for (const BindingDesc& binding : bindings_) {
        switch (binding.target) {
        case BindingTarget::Text: {
            const StringProperty* property = context.find_string(binding.source);
            if (property == nullptr) {
                continue;
            }
            binding_updates_.push_back([this, property, version = u64{0}]() mutable {
                if (version == property->version()) {
                    return;
                }
                version = property->version();
                set_bound_text(property->get());
            });
            break;
        }
        case BindingTarget::Visibility: {
            const BoolProperty* property = context.find_boolean(binding.source);
            if (property == nullptr) {
                continue;
            }
            binding_updates_.push_back([this, property, version = u64{0}]() mutable {
                if (version == property->version()) {
                    return;
                }
                version = property->version();
                set_visibility(property->get() ? Visibility::Visible : Visibility::Collapsed);
            });
            break;
        }
        case BindingTarget::Enabled: {
            const BoolProperty* property = context.find_boolean(binding.source);
            if (property == nullptr) {
                continue;
            }
            binding_updates_.push_back([this, property, version = u64{0}]() mutable {
                if (version == property->version()) {
                    return;
                }
                version = property->version();
                set_enabled(property->get());
            });
            break;
        }
        case BindingTarget::TextColor: {
            const ColorProperty* property = context.find_color(binding.source);
            if (property == nullptr) {
                continue;
            }
            binding_updates_.push_back([this, property, version = u64{0}]() mutable {
                if (version == property->version()) {
                    return;
                }
                version = property->version();
                style_.text.color = property->get();
                style_.normal.text_color = property->get();
                invalidate(Invalidation::Paint);
            });
            break;
        }
        case BindingTarget::Value: {
            FloatProperty* property = context.find_number(binding.source);
            if (property == nullptr) {
                continue;
            }
            const bool two_way = binding.two_way;
            binding_updates_.push_back([this, property, two_way, version = u64{0}]() mutable {
                if (version != property->version()) {
                    version = property->version();
                    set_bound_value(property->get());
                    return;
                }
                if (two_way) {
                    const f32 current = bound_value();
                    if (std::fabs(current - property->get()) > 1.0e-4f) {
                        property->set(current);
                        version = property->version();
                    }
                }
            });
            break;
        }
        }
    }
}

void Widget::tick_bindings() {
    for (const std::function<void()>& update : binding_updates_) {
        update();
    }
}

} // namespace whale::facet
