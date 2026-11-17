#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace whale::facet {

// Geometry is expressed in logical UI units. The root divides the physical
// framebuffer by the DPI scale before layout, so a 100x40 button occupies the
// same visual size at 100% and 150%.
struct Thickness {
    f32 left = 0.0f;
    f32 top = 0.0f;
    f32 right = 0.0f;
    f32 bottom = 0.0f;

    constexpr Thickness() = default;
    constexpr Thickness(f32 uniform) : left(uniform), top(uniform), right(uniform), bottom(uniform) {}
    constexpr Thickness(f32 horizontal, f32 vertical)
        : left(horizontal), top(vertical), right(horizontal), bottom(vertical) {}
    constexpr Thickness(f32 l, f32 t, f32 r, f32 b) : left(l), top(t), right(r), bottom(b) {}

    [[nodiscard]] constexpr f32 horizontal() const { return left + right; }
    [[nodiscard]] constexpr f32 vertical() const { return top + bottom; }
    [[nodiscard]] constexpr bool operator==(const Thickness&) const = default;
};

struct Rect {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 width = 0.0f;
    f32 height = 0.0f;

    constexpr Rect() = default;
    constexpr Rect(f32 x_value, f32 y_value, f32 width_value, f32 height_value)
        : x(x_value), y(y_value), width(width_value), height(height_value) {}

    [[nodiscard]] static constexpr Rect from_min_max(f32 min_x, f32 min_y, f32 max_x, f32 max_y) {
        return {min_x, min_y, std::max(0.0f, max_x - min_x), std::max(0.0f, max_y - min_y)};
    }

    [[nodiscard]] constexpr f32 right() const { return x + width; }
    [[nodiscard]] constexpr f32 bottom() const { return y + height; }
    [[nodiscard]] constexpr Vec2 center() const { return {x + width * 0.5f, y + height * 0.5f}; }
    [[nodiscard]] constexpr bool empty() const { return width <= 0.0f || height <= 0.0f; }

    [[nodiscard]] constexpr bool contains(Vec2 point) const {
        return point.x >= x && point.y >= y && point.x < right() && point.y < bottom();
    }

    [[nodiscard]] constexpr bool intersects(const Rect& other) const {
        return x < other.right() && other.x < right() && y < other.bottom() && other.y < bottom();
    }

    [[nodiscard]] constexpr Rect intersect(const Rect& other) const {
        const f32 min_x = std::max(x, other.x);
        const f32 min_y = std::max(y, other.y);
        const f32 max_x = std::min(right(), other.right());
        const f32 max_y = std::min(bottom(), other.bottom());
        return from_min_max(min_x, min_y, max_x, max_y);
    }

    [[nodiscard]] constexpr Rect inset(const Thickness& amount) const {
        return {x + amount.left, y + amount.top,
                std::max(0.0f, width - amount.horizontal()),
                std::max(0.0f, height - amount.vertical())};
    }

    [[nodiscard]] constexpr Rect inset(f32 amount) const { return inset(Thickness(amount)); }

    [[nodiscard]] constexpr Rect expanded(f32 amount) const {
        return {x - amount, y - amount, width + amount * 2.0f, height + amount * 2.0f};
    }

    [[nodiscard]] constexpr Rect translated(Vec2 delta) const {
        return {x + delta.x, y + delta.y, width, height};
    }

    [[nodiscard]] constexpr Rect scaled_around(Vec2 pivot, f32 scale) const {
        return {pivot.x + (x - pivot.x) * scale, pivot.y + (y - pivot.y) * scale, width * scale,
                height * scale};
    }

    [[nodiscard]] constexpr bool operator==(const Rect&) const = default;
};

struct Color {
    f32 r = 1.0f;
    f32 g = 1.0f;
    f32 b = 1.0f;
    f32 a = 1.0f;

    constexpr Color() = default;
    constexpr Color(f32 red, f32 green, f32 blue, f32 alpha = 1.0f)
        : r(red), g(green), b(blue), a(alpha) {}

    [[nodiscard]] static constexpr Color from_rgba8(u8 red, u8 green, u8 blue, u8 alpha = 255) {
        return {static_cast<f32>(red) / 255.0f, static_cast<f32>(green) / 255.0f,
                static_cast<f32>(blue) / 255.0f, static_cast<f32>(alpha) / 255.0f};
    }

    [[nodiscard]] static Color from_hex(u32 rgb, f32 alpha = 1.0f) {
        return {static_cast<f32>((rgb >> 16) & 0xffu) / 255.0f,
                static_cast<f32>((rgb >> 8) & 0xffu) / 255.0f,
                static_cast<f32>(rgb & 0xffu) / 255.0f, alpha};
    }

    [[nodiscard]] constexpr Color with_alpha(f32 alpha) const { return {r, g, b, alpha}; }
    [[nodiscard]] constexpr Color operator*(f32 scalar) const { return {r * scalar, g * scalar, b * scalar, a}; }
    [[nodiscard]] constexpr Color operator*(const Color& other) const {
        return {r * other.r, g * other.g, b * other.b, a * other.a};
    }
    [[nodiscard]] constexpr bool operator==(const Color&) const = default;
};

[[nodiscard]] constexpr Color lerp(const Color& a, const Color& b, f32 t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
            a.a + (b.a - a.a) * t};
}

[[nodiscard]] constexpr f32 lerp(f32 a, f32 b, f32 t) {
    return a + (b - a) * t;
}

struct Anchors {
    Vec2 minimum{0.0f, 0.0f};
    Vec2 maximum{0.0f, 0.0f};

    constexpr Anchors() = default;
    constexpr Anchors(Vec2 min_value, Vec2 max_value) : minimum(min_value), maximum(max_value) {}

    [[nodiscard]] static constexpr Anchors top_left() { return {{0.0f, 0.0f}, {0.0f, 0.0f}}; }
    [[nodiscard]] static constexpr Anchors fill() { return {{0.0f, 0.0f}, {1.0f, 1.0f}}; }
    [[nodiscard]] static constexpr Anchors bottom_right() { return {{1.0f, 1.0f}, {1.0f, 1.0f}}; }
    [[nodiscard]] static constexpr Anchors center() { return {{0.5f, 0.5f}, {0.5f, 0.5f}}; }

    [[nodiscard]] constexpr bool stretches_horizontal() const { return minimum.x != maximum.x; }
    [[nodiscard]] constexpr bool stretches_vertical() const { return minimum.y != maximum.y; }
    [[nodiscard]] constexpr bool operator==(const Anchors& other) const {
        return minimum.x == other.minimum.x && minimum.y == other.minimum.y &&
               maximum.x == other.maximum.x && maximum.y == other.maximum.y;
    }
};

// Canvas offsets. For a stretched axis right/bottom are margins; otherwise they
// are the child size, matching the anchor + offset + alignment model.
struct Offsets {
    f32 left = 0.0f;
    f32 top = 0.0f;
    f32 right = 0.0f;
    f32 bottom = 0.0f;

    constexpr Offsets() = default;
    constexpr Offsets(f32 l, f32 t, f32 r, f32 b) : left(l), top(t), right(r), bottom(b) {}
    [[nodiscard]] static constexpr Offsets position_size(Vec2 position, Vec2 size) {
        return {position.x, position.y, size.x, size.y};
    }
    [[nodiscard]] constexpr bool operator==(const Offsets&) const = default;
};

enum class Visibility : u8 {
    Visible,
    // Painter-visible, but children and self ignore pointer hits.
    HitTestInvisible,
    // Self ignores pointer hits; children still receive them.
    SelfHitTestInvisible,
    // Painted nowhere and laid out as if zero-sized.
    Collapsed,
    // Not painted and not hit tested, but layout still reserves its size.
    Hidden,
};

[[nodiscard]] constexpr bool is_visible(Visibility value) {
    return value == Visibility::Visible || value == Visibility::HitTestInvisible ||
           value == Visibility::SelfHitTestInvisible || value == Visibility::Hidden;
}

[[nodiscard]] constexpr bool paints(Visibility value) {
    return value == Visibility::Visible || value == Visibility::HitTestInvisible ||
           value == Visibility::SelfHitTestInvisible;
}

[[nodiscard]] constexpr bool hit_tests_self(Visibility value) {
    return value == Visibility::Visible || value == Visibility::SelfHitTestInvisible;
}

[[nodiscard]] constexpr bool hit_tests_children(Visibility value) {
    return value == Visibility::Visible || value == Visibility::HitTestInvisible ||
           value == Visibility::SelfHitTestInvisible;
}

enum class Axis : u8 { Horizontal, Vertical };

enum class Align : u8 { Start, Center, End, Stretch };

enum class TextAlign : u8 { Left, Center, Right };

enum class TextVerticalAlign : u8 { Top, Center, Bottom };

enum class Easing : u8 {
    Linear,
    InQuad,
    OutQuad,
    InOutQuad,
    InCubic,
    OutCubic,
    InOutCubic,
    OutBack,
};

[[nodiscard]] f32 apply_easing(Easing easing, f32 t);

// Reason flags for the retained invalidation pipeline.
enum class Invalidation : u32 {
    None = 0,
    Paint = 1u << 0,
    // Recompute desired size and arrangement.
    Layout = 1u << 1,
    // A child was added or removed: measure and arrange.
    ChildOrder = 1u << 2,
    // Visibility changed: layout and paint.
    Visibility = 1u << 3,
};

[[nodiscard]] constexpr Invalidation operator|(Invalidation a, Invalidation b) {
    return static_cast<Invalidation>(static_cast<u32>(a) | static_cast<u32>(b));
}
constexpr Invalidation& operator|=(Invalidation& a, Invalidation b) {
    a = a | b;
    return a;
}
[[nodiscard]] constexpr bool has_flag(Invalidation value, Invalidation flag) {
    return (static_cast<u32>(value) & static_cast<u32>(flag)) != 0u;
}

} // namespace whale::facet
