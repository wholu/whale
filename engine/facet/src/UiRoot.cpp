#include "whale/facet/UiRoot.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::facet {
namespace {

bool valid_focus_target(const Widget* widget) {
    if (widget == nullptr || !widget->focusable() || !widget->enabled()) {
        return false;
    }
    // A focusable widget inside a hidden/collapsed ancestor must not enter the
    // tab order; visibility is inherited for both paint and hit testing.
    for (const Widget* current = widget; current != nullptr; current = current->parent()) {
        if (!paints(current->visibility())) {
            return false;
        }
    }
    return true;
}

} // namespace

UiRoot::UiRoot() {
    context_.text = nullptr;
    draw_list_.set_viewport({0.0f, 0.0f, logical_width_, logical_height_});
}

UiRoot::~UiRoot() = default;

void UiRoot::set_root(std::unique_ptr<Widget> root) {
    if (root_ != nullptr) {
        root_->set_root(nullptr);
    }
    root_ = std::move(root);
    hovered_ = nullptr;
    focused_ = nullptr;
    captured_ = nullptr;
    if (root_ != nullptr) {
        root_->parent_ = nullptr;
        attach_root(root_.get());
        root_->for_each([this](Widget& widget) {
            if (!widget.bindings_resolved()) {
                widget.resolve_bindings(data_);
            }
        });
    }
    mark_dirty(Invalidation::Layout);
}

std::unique_ptr<Widget> UiRoot::take_root() {
    hovered_ = nullptr;
    focused_ = nullptr;
    captured_ = nullptr;
    if (root_ != nullptr) {
        root_->set_root(nullptr);
    }
    return std::move(root_);
}

void UiRoot::attach_root(Widget* widget) {
    widget->set_root(this);
}

void UiRoot::set_viewport(f32 physical_width, f32 physical_height) {
    physical_width = std::max(1.0f, physical_width);
    physical_height = std::max(1.0f, physical_height);
    const f32 next_width = physical_width / dpi_scale_;
    const f32 next_height = physical_height / dpi_scale_;
    if (physical_width_ == physical_width && physical_height_ == physical_height &&
        logical_width_ == next_width && logical_height_ == next_height) {
        return;
    }
    physical_width_ = physical_width;
    physical_height_ = physical_height;
    logical_width_ = next_width;
    logical_height_ = next_height;
    mark_dirty(Invalidation::Layout);
}

void UiRoot::set_dpi_scale(f32 scale) {
    const f32 next = std::max(0.25f, scale);
    if (dpi_scale_ == next) {
        return;
    }
    dpi_scale_ = next;
    logical_width_ = physical_width_ / dpi_scale_;
    logical_height_ = physical_height_ / dpi_scale_;
    mark_dirty(Invalidation::Layout);
}

void UiRoot::set_text_measurer(const TextMeasurer* measurer) {
    if (context_.text == measurer) {
        return;
    }
    context_.text = measurer;
    mark_dirty(Invalidation::Layout);
}

void UiRoot::update(f32 delta_seconds) {
    if (root_ != nullptr) {
        root_->for_each([delta_seconds](Widget& widget) {
            widget.tick_bindings();
            widget.update_animation(delta_seconds);
        });
    }
    validate_focus();
    if (layout_dirty_) {
        layout_now();
    }
    if (paint_dirty_) {
        paint_now();
    }
}

void UiRoot::rebuild() {
    mark_dirty(Invalidation::Layout);
    update(0.0f);
}

void UiRoot::mark_dirty(Invalidation reason) {
    if (has_flag(reason, Invalidation::Layout) || has_flag(reason, Invalidation::ChildOrder) ||
        has_flag(reason, Invalidation::Visibility)) {
        layout_dirty_ = true;
        // The root is the entry point of measure/arrange. A viewport, DPI, or
        // text-measurer change reaches this method without passing through the
        // widget's own invalidate(), so dirty the root explicitly or the cached
        // desired size would survive a logical-size change.
        if (root_ != nullptr) {
            root_->measure_dirty_ = true;
            root_->arrange_dirty_ = true;
        }
    }
    paint_dirty_ = true;
}

void UiRoot::layout_now() {
    context_.dpi_scale = dpi_scale_;
    context_.viewport = {logical_width_, logical_height_};
    if (root_ != nullptr) {
        root_->measure(context_);
        root_->arrange({0.0f, 0.0f, logical_width_, logical_height_});
    }
    layout_dirty_ = false;
    paint_dirty_ = true;
    ++layout_generation_;
}

void UiRoot::paint_now() {
    draw_list_.clear();
    draw_list_.set_scale(dpi_scale_);
    draw_list_.set_viewport({0.0f, 0.0f, logical_width_, logical_height_});
    if (root_ != nullptr) {
        root_->paint(draw_list_, 1.0f, {0.0f, 0.0f, logical_width_, logical_height_});
    }
    paint_dirty_ = false;
    ++paint_generation_;
}

Widget* UiRoot::hit_test(Vec2 logical_point) {
    if (root_ == nullptr) {
        return nullptr;
    }
    return root_->hit_test(logical_point, {0.0f, 0.0f, logical_width_, logical_height_});
}

void UiRoot::update_hover(Widget* target) {
    if (hovered_ == target) {
        return;
    }
    if (hovered_ != nullptr) {
        hovered_->set_hovered(false);
    }
    hovered_ = target;
    if (hovered_ != nullptr) {
        hovered_->set_hovered(true);
    }
}

bool UiRoot::pointer_move(Vec2 physical_position) {
    const Vec2 point = to_logical(physical_position);
    PointerEvent event;
    event.position = point;
    if (captured_ != nullptr) {
        captured_->on_pointer_move(event);
        return true;
    }
    Widget* target = hit_test(point);
    update_hover(target);
    if (target != nullptr) {
        target->on_pointer_move(event);
    }
    return target != nullptr;
}

bool UiRoot::pointer_down(PointerButton button, Vec2 physical_position) {
    if (captured_ != nullptr) {
        return false;
    }
    const Vec2 point = to_logical(physical_position);
    Widget* target = hit_test(point);
    update_hover(target);
    if (target == nullptr) {
        return false;
    }
    if (target->focusable()) {
        set_focus(target);
    }
    PointerEvent event;
    event.position = point;
    event.button = button;
    const bool handled = target->on_pointer_down(event);
    if (!handled) {
        return false;
    }
    captured_ = target;
    captured_button_ = button;
    if (!target->pressed()) {
        target->set_pressed(true);
    }
    return true;
}

bool UiRoot::pointer_up(PointerButton button, Vec2 physical_position) {
    (void)button;
    if (captured_ == nullptr) {
        return false;
    }
    Widget* target = captured_;
    captured_ = nullptr;
    PointerEvent event;
    event.position = to_logical(physical_position);
    event.button = captured_button_;
    const bool handled = target->on_pointer_up(event);
    target->set_pressed(false);
    return handled || target != nullptr;
}

bool UiRoot::pointer_wheel(f32 amount, Vec2 physical_position) {
    const Vec2 point = to_logical(physical_position);
    Widget* target = hit_test(point);
    if (target == nullptr) {
        target = hovered_;
    }
    PointerEvent event;
    event.position = point;
    event.wheel = amount;
    while (target != nullptr) {
        if (target->on_pointer_wheel(event)) {
            return true;
        }
        target = target->parent();
    }
    return false;
}

bool UiRoot::key_down(const KeyEvent& event) {
    if (focused_ != nullptr && focused_->on_key_down(event)) {
        return true;
    }
    switch (event.key) {
    case input::Key::Left:
        return navigate(NavDirection::Left);
    case input::Key::Right:
        return navigate(NavDirection::Right);
    case input::Key::Up:
        return navigate(NavDirection::Up);
    case input::Key::Down:
        return navigate(NavDirection::Down);
    case input::Key::Enter:
    case input::Key::Space:
        return navigate(NavDirection::Accept);
    case input::Key::Tab:
        return focus_next(event.shift);
    case input::Key::Escape:
        return navigate(NavDirection::Back);
    default:
        break;
    }
    return false;
}

bool UiRoot::key_up(const KeyEvent& event) {
    return focused_ != nullptr && focused_->on_key_up(event);
}

bool UiRoot::navigate(NavDirection direction) {
    switch (direction) {
    case NavDirection::Accept:
        return accept();
    case NavDirection::Back:
        if (action_handler_) {
            action_handler_("back");
            return true;
        }
        return false;
    case NavDirection::Previous:
        return focus_next(true);
    case NavDirection::Next:
        return focus_next(false);
    case NavDirection::Left:
    case NavDirection::Right:
    case NavDirection::Up:
    case NavDirection::Down:
        return focus_direction(direction);
    }
    return false;
}

bool UiRoot::accept() {
    if (focused_ == nullptr) {
        return false;
    }
    return focused_->accept();
}

void UiRoot::set_focus(Widget* widget) {
    if (widget != nullptr && !valid_focus_target(widget)) {
        return;
    }
    if (focused_ == widget) {
        return;
    }
    if (focused_ != nullptr) {
        focused_->set_focused(false);
    }
    focused_ = widget;
    if (focused_ != nullptr) {
        focused_->set_focused(true);
    }
    mark_dirty(Invalidation::Paint);
}

std::vector<Widget*> UiRoot::focus_order() const {
    std::vector<Widget*> result;
    if (root_ != nullptr) {
        root_->for_each([&result](Widget& widget) {
            if (valid_focus_target(&widget)) {
                result.push_back(&widget);
            }
        });
    }
    return result;
}

bool UiRoot::focus_next(bool backward) {
    const std::vector<Widget*> order = focus_order();
    if (order.empty()) {
        set_focus(nullptr);
        return false;
    }
    const auto iterator = std::find(order.begin(), order.end(), focused_);
    if (iterator == order.end()) {
        set_focus(backward ? order.back() : order.front());
        return true;
    }
    const isize index = static_cast<isize>(std::distance(order.begin(), iterator));
    const isize count = static_cast<isize>(order.size());
    const isize next = backward ? (index - 1 + count) % count : (index + 1) % count;
    set_focus(order[static_cast<usize>(next)]);
    return true;
}

bool UiRoot::focus_direction(NavDirection direction) {
    const std::vector<Widget*> order = focus_order();
    if (order.empty()) {
        set_focus(nullptr);
        return false;
    }
    if (focused_ == nullptr) {
        set_focus(order.front());
        return true;
    }
    Vec2 axis;
    switch (direction) {
    case NavDirection::Left:
        axis = {-1.0f, 0.0f};
        break;
    case NavDirection::Right:
        axis = {1.0f, 0.0f};
        break;
    case NavDirection::Up:
        axis = {0.0f, -1.0f};
        break;
    case NavDirection::Down:
        axis = {0.0f, 1.0f};
        break;
    default:
        return false;
    }
    const Vec2 origin = focused_->geometry().center();
    Widget* best = nullptr;
    f32 best_score = std::numeric_limits<f32>::max();
    for (Widget* candidate : order) {
        if (candidate == focused_) {
            continue;
        }
        const Vec2 delta = candidate->geometry().center() - origin;
        const f32 primary = delta.x * axis.x + delta.y * axis.y;
        if (primary <= 1.0f) {
            continue;
        }
        const Vec2 lateral{delta.x - axis.x * primary, delta.y - axis.y * primary};
        const f32 secondary = std::sqrt(lateral.x * lateral.x + lateral.y * lateral.y);
        const f32 score = primary + secondary * 0.75f;
        if (score < best_score) {
            best_score = score;
            best = candidate;
        }
    }
    if (best == nullptr) {
        return false;
    }
    set_focus(best);
    return true;
}

void UiRoot::pointer_capture_lost() {
    if (captured_ != nullptr) {
        captured_->set_pressed(false);
    }
    captured_ = nullptr;
}

void UiRoot::notify_subtree_detached(const Widget* subtree) {
    if (subtree == nullptr) {
        return;
    }
    const auto belongs_to_subtree = [subtree](const Widget* widget) {
        for (const Widget* current = widget; current != nullptr; current = current->parent()) {
            if (current == subtree) {
                return true;
            }
        }
        return false;
    };

    bool changed = false;
    if (hovered_ != nullptr && belongs_to_subtree(hovered_)) {
        hovered_->set_hovered(false);
        hovered_ = nullptr;
        changed = true;
    }
    if (focused_ != nullptr && belongs_to_subtree(focused_)) {
        focused_->set_focused(false);
        focused_ = nullptr;
        changed = true;
    }
    if (captured_ != nullptr && belongs_to_subtree(captured_)) {
        captured_->set_pressed(false);
        captured_ = nullptr;
        changed = true;
    }
    if (changed) {
        mark_dirty(Invalidation::Paint);
    }
}

void UiRoot::validate_focus() {
    if (focused_ != nullptr && !valid_focus_target(focused_)) {
        focused_->set_focused(false);
        focused_ = nullptr;
    }
    if (hovered_ != nullptr && (!paints(hovered_->visibility()) || !hovered_->enabled())) {
        hovered_->set_hovered(false);
        hovered_ = nullptr;
    }
}

void UiRoot::trigger_action(std::string_view action) const {
    if (action_handler_) {
        action_handler_(action);
    }
}

void UiRoot::clear_states() {
    hovered_ = nullptr;
    focused_ = nullptr;
    captured_ = nullptr;
}

} // namespace whale::facet
