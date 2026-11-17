#include "whale/facet/DataContext.h"

namespace whale::facet {

StringProperty& DataContext::string(std::string_view name, std::string initial) {
    auto [iterator, inserted] = strings_.try_emplace(key(name), std::move(initial));
    (void)inserted;
    return iterator->second;
}

FloatProperty& DataContext::number(std::string_view name, f32 initial) {
    auto [iterator, inserted] = numbers_.try_emplace(key(name), initial);
    (void)inserted;
    return iterator->second;
}

BoolProperty& DataContext::boolean(std::string_view name, bool initial) {
    auto [iterator, inserted] = booleans_.try_emplace(key(name), initial);
    (void)inserted;
    return iterator->second;
}

ColorProperty& DataContext::color(std::string_view name, const Color& initial) {
    auto [iterator, inserted] = colors_.try_emplace(key(name), initial);
    (void)inserted;
    return iterator->second;
}

const StringProperty* DataContext::find_string(std::string_view name) const {
    const auto iterator = strings_.find(key(name));
    return iterator == strings_.end() ? nullptr : &iterator->second;
}

const FloatProperty* DataContext::find_number(std::string_view name) const {
    const auto iterator = numbers_.find(key(name));
    return iterator == numbers_.end() ? nullptr : &iterator->second;
}

const BoolProperty* DataContext::find_boolean(std::string_view name) const {
    const auto iterator = booleans_.find(key(name));
    return iterator == booleans_.end() ? nullptr : &iterator->second;
}

const ColorProperty* DataContext::find_color(std::string_view name) const {
    const auto iterator = colors_.find(key(name));
    return iterator == colors_.end() ? nullptr : &iterator->second;
}

FloatProperty* DataContext::find_number(std::string_view name) {
    const auto iterator = numbers_.find(key(name));
    return iterator == numbers_.end() ? nullptr : &iterator->second;
}

StringProperty* DataContext::find_string(std::string_view name) {
    const auto iterator = strings_.find(key(name));
    return iterator == strings_.end() ? nullptr : &iterator->second;
}

void DataContext::clear() {
    strings_.clear();
    numbers_.clear();
    booleans_.clear();
    colors_.clear();
}

} // namespace whale::facet
