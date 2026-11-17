#pragma once

#include "whale/facet/Observable.h"

#include <string>
#include <string_view>
#include <unordered_map>

namespace whale::facet {

// Named observable values. Documents bind widget properties to these names, so
// gameplay code never needs to know the widget tree. Missing names are created
// with a caller-supplied default; existing values are preserved.
class DataContext {
public:
    [[nodiscard]] StringProperty& string(std::string_view name, std::string initial = {});
    [[nodiscard]] FloatProperty& number(std::string_view name, f32 initial = 0.0f);
    [[nodiscard]] BoolProperty& boolean(std::string_view name, bool initial = false);
    [[nodiscard]] ColorProperty& color(std::string_view name, const Color& initial = Color{});

    [[nodiscard]] const StringProperty* find_string(std::string_view name) const;
    [[nodiscard]] const FloatProperty* find_number(std::string_view name) const;
    [[nodiscard]] const BoolProperty* find_boolean(std::string_view name) const;
    [[nodiscard]] const ColorProperty* find_color(std::string_view name) const;

    [[nodiscard]] FloatProperty* find_number(std::string_view name);
    [[nodiscard]] StringProperty* find_string(std::string_view name);

    void clear();

private:
    [[nodiscard]] static std::string key(std::string_view name) { return std::string(name); }

    std::unordered_map<std::string, StringProperty> strings_;
    std::unordered_map<std::string, FloatProperty> numbers_;
    std::unordered_map<std::string, BoolProperty> booleans_;
    std::unordered_map<std::string, ColorProperty> colors_;
};

} // namespace whale::facet
