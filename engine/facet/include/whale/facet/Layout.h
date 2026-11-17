#pragma once

#include "whale/facet/Text.h"
#include "whale/facet/Types.h"

namespace whale::facet {

struct LayoutContext {
    f32 dpi_scale = 1.0f;
    // Logical viewport (physical pixels divided by dpi_scale).
    Vec2 viewport{};
    const TextMeasurer* text = nullptr;

    [[nodiscard]] Vec2 measure_text(const std::string& font, f32 size, std::string_view value) const {
        if (text == nullptr) {
            MonospaceTextMeasurer fallback;
            return fallback.measure(font, size, value).size;
        }
        return text->measure(font, size, value).size;
    }

    [[nodiscard]] f32 line_height(const std::string& font, f32 size) const {
        if (text == nullptr) {
            MonospaceTextMeasurer fallback;
            return fallback.line_height(font, size);
        }
        return text->line_height(font, size);
    }

    [[nodiscard]] WrappedText wrap(const std::string& font, f32 size, std::string_view value,
                                   f32 max_width, f32 line_spacing) const {
        if (text == nullptr) {
            MonospaceTextMeasurer fallback;
            return wrap_text(fallback, font, size, value, max_width, line_spacing);
        }
        return wrap_text(*text, font, size, value, max_width, line_spacing);
    }
};

} // namespace whale::facet
