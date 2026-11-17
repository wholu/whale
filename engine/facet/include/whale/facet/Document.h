#pragma once

#include "whale/facet/Animation.h"
#include "whale/facet/DataContext.h"
#include "whale/facet/Json.h"
#include "whale/facet/Panels.h"
#include "whale/facet/Style.h"
#include "whale/facet/Widget.h"

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace whale::facet {

// Versioned authoring format owned by whale. `format` is "whaleui" and this
// build accepts version 1. The JSON subset allows comments and trailing commas
// (see Json.h); unknown fields are preserved only if they belong to a known
// object, and unknown widget types are rejected rather than guessed.
class UiDocument {
public:
    static constexpr const char* kFormat = "whaleui";
    static constexpr int kVersion = 1;

    UiDocument() = default;
    UiDocument(const UiDocument&) = delete;
    UiDocument& operator=(const UiDocument&) = delete;

    bool load_from_string(std::string_view text, DataContext& constants, std::string* error = nullptr);
    bool load_from_file(const std::filesystem::path& path, DataContext& constants,
                        std::string* error = nullptr);
    bool save_to_file(const std::filesystem::path& path, std::string* error = nullptr) const;
    [[nodiscard]] std::string save_to_string() const;

    [[nodiscard]] Widget* root() const { return root_.get(); }
    [[nodiscard]] Widget* find(std::string_view name) const;
    [[nodiscard]] std::unique_ptr<Widget> take_root() { return std::move(root_); }

    [[nodiscard]] const std::string& name() const { return name_; }
    void set_name(std::string value) { name_ = std::move(value); }

    [[nodiscard]] std::map<std::string, WidgetStyle>& styles() { return styles_; }
    [[nodiscard]] const std::map<std::string, WidgetStyle>& styles() const { return styles_; }
    void add_style(std::string name, WidgetStyle style) {
        styles_.insert_or_assign(std::move(name), std::move(style));
    }

    [[nodiscard]] std::map<std::string, u64>& textures() { return textures_; }
    [[nodiscard]] const std::map<std::string, u64>& textures() const { return textures_; }

    [[nodiscard]] std::map<std::string, std::shared_ptr<Timeline>>& animations() {
        return animations_;
    }
    [[nodiscard]] const std::map<std::string, std::shared_ptr<Timeline>>& animations() const {
        return animations_;
    }

private:
    [[nodiscard]] json::Value to_json() const;
    bool from_json(const json::Value& value, DataContext& constants, std::string* error);

    std::string name_ = "untitled";
    std::map<std::string, WidgetStyle> styles_;
    std::map<std::string, u64> textures_;
    std::map<std::string, std::shared_ptr<Timeline>> animations_;
    std::unique_ptr<Widget> root_;
};

} // namespace whale::facet
