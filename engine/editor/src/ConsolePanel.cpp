#include "whale/editor/EditorContext.h"

#include "whale/core/Log.h"
#include "whale/editor/ConsoleLog.h"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {
namespace {

class ConsolePanel final : public Panel {
public:
    ConsolePanel() {
        log_add_sink(&ConsolePanel::on_log, this);
    }

    ~ConsolePanel() override {
        log_remove_sink(&ConsolePanel::on_log);
    }

    const char* name() const override { return console_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.console) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.console)) {
            ImGui::End();
            return;
        }

        ImGui::Checkbox("Info", &show_info_);
        ImGui::SameLine();
        ImGui::Checkbox("Warn", &show_warn_);
        ImGui::SameLine();
        ImGui::Checkbox("Error", &show_error_);
        ImGui::SameLine();
        ImGui::Checkbox("Auto-scroll", &autoscroll_);
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            log_.clear();
        }
        ImGui::SetNextItemWidth(110.0f);
        if (ImGui::DragInt("Max", &max_lines_, 100.0f, static_cast<int>(ConsoleLog::kMinLines),
                           static_cast<int>(ConsoleLog::kMaxLines))) {
            log_.set_max_lines(clamp_console_line_count(max_lines_));
        }
        ImGui::SameLine();
        if (ImGui::Button("Copy")) {
            const std::string text = join_filtered(filtered_copy());
            ImGui::SetClipboardText(text.c_str());
        }
        ImGui::SameLine();
        if (ImGui::Button("Copy Vis")) {
            if (console_cached_view_enabled()) {
                // Shares the draw path's cached slice; only the clipper range is
                // materialized. Uses the same (draw) filter as the visible lines.
                const ConsoleFilteredView view = log_.view(view_filter());
                const ConsoleLineRange range =
                    console_visible_range(static_cast<i32>(view.size()), last_line_height_,
                                          last_scroll_y_, last_view_height_, 2);
                std::string text;
                if (range.end > range.begin) {
                    const std::vector<ConsoleLine> visible = view.slice(
                        static_cast<usize>(range.begin), static_cast<usize>(range.end - range.begin));
                    for (const ConsoleLine& line : visible) {
                        text += format_line(line);
                        text.push_back('\n');
                    }
                }
                ImGui::SetClipboardText(text.c_str());
            } else {
                const std::vector<ConsoleLine> filtered = filtered_copy();
                const ConsoleLineRange range =
                    console_visible_range(static_cast<i32>(filtered.size()), last_line_height_,
                                          last_scroll_y_, last_view_height_, 2);
                std::string text;
                for (i32 index = range.begin; index < range.end; ++index) {
                    text += format_line(filtered[static_cast<usize>(index)]);
                    text.push_back('\n');
                }
                ImGui::SetClipboardText(text.c_str());
            }
        }
        ImGui::SameLine();
        search_.Draw("Filter", -160.0f);
        ImGui::Separator();

        // Gate OFF: snapshot under the log mutex, then filter and draw without
        // holding it (byte-identical legacy path). Gate ON: ConsoleLog keeps a
        // revision-tagged cached filtered view and only the clipper's range is
        // touched per frame. The legacy snapshot stays alive for its pointers.
        const bool use_cached_view = console_cached_view_enabled();
        std::vector<ConsoleLine> lines;
        std::vector<const ConsoleLine*> filtered;
        ConsoleFilteredView view;
        if (use_cached_view) {
            view = log_.view(view_filter());
        } else {
            lines = log_.snapshot();
            filtered.reserve(lines.size());
            for (const ConsoleLine& line : lines) {
                if (line.level == LogLevel::Trace || line.level == LogLevel::Debug) {
                    continue;
                }
                if ((line.level == LogLevel::Warn && !show_warn_) ||
                    (line.level == LogLevel::Error && !show_error_) ||
                    (line.level == LogLevel::Info && !show_info_) ||
                    line.level == LogLevel::Fatal) {
                    continue;
                }
                const std::string text = line.category + ": " + line.text;
                if (!search_.PassFilter(text.c_str())) {
                    continue;
                }
                filtered.push_back(&line);
            }
        }

        if (ImGui::BeginChild("##console_output", ImVec2(0.0f, -ImGui::GetFrameHeightWithSpacing()))) {
            const f32 line_height = ImGui::GetTextLineHeightWithSpacing();
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(use_cached_view ? view.size() : filtered.size()),
                          line_height);
            while (clipper.Step()) {
                if (use_cached_view) {
                    const usize first = static_cast<usize>(clipper.DisplayStart);
                    const usize count = static_cast<usize>(clipper.DisplayEnd - clipper.DisplayStart);
                    const std::vector<ConsoleLine> visible = view.slice(first, count);
                    for (const ConsoleLine& line : visible) {
                        // The view is an advisory superset: keep the per-line
                        // visibility check authoritative even when cached.
                        if (!passes_current_filter(line)) {
                            continue;
                        }
                        ImGui::TextColored(level_color(line.level), "%s", format_line(line).c_str());
                    }
                } else {
                    for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                        const ConsoleLine& line = *filtered[static_cast<usize>(index)];
                        ImGui::TextColored(level_color(line.level), "%s", format_line(line).c_str());
                    }
                }
            }
            if (autoscroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) {
                ImGui::SetScrollHereY(1.0f);
            }
            last_scroll_y_ = ImGui::GetScrollY();
            last_view_height_ = ImGui::GetWindowHeight();
            last_line_height_ = line_height;
        }
        ImGui::EndChild();

        ImGui::SetNextItemWidth(-1.0f);
        const bool submitted = ImGui::InputTextWithHint(
            "##command", "command (help, stat, new, open, save, reset, quit)", command_,
            sizeof(command_), ImGuiInputTextFlags_EnterReturnsTrue);
        if (submitted) {
            if (context.command) {
                context.command(command_);
            }
            command_[0] = '\0';
        }
        ImGui::End();
    }

    void log_line(LogLevel level, std::string_view category, std::string_view message, f64 timestamp) {
        log_.push(level, category, message, timestamp);
    }

private:
    static void on_log(LogLevel level, std::string_view category, std::string_view message, void* user) {
        const f64 timestamp =
            std::chrono::duration<f64>(std::chrono::system_clock::now().time_since_epoch()).count();
        static_cast<ConsolePanel*>(user)->log_line(level, category, message, timestamp);
    }

    // Filter key for the cached view. Mirrors the draw loop's level checks and
    // passes the raw ImGuiTextFilter input buffer as the search text.
    [[nodiscard]] ConsoleViewFilter view_filter() const {
        ConsoleViewFilter filter;
        if (show_info_) {
            filter.level_mask |= console_level_bit(LogLevel::Info);
        }
        if (show_warn_) {
            filter.level_mask |= console_level_bit(LogLevel::Warn);
        }
        if (show_error_) {
            filter.level_mask |= console_level_bit(LogLevel::Error);
        }
        // The legacy draw loop never filtered LogLevel::Off, so keep it in.
        filter.level_mask |= console_level_bit(LogLevel::Off);
        filter.search = search_.InputBuf;
        return filter;
    }

    // Authoritative per-line visibility check used for the cached path; the
    // cached view only decides which lines are materialized, not whether shown.
    [[nodiscard]] bool passes_current_filter(const ConsoleLine& line) const {
        if (line.level == LogLevel::Trace || line.level == LogLevel::Debug) {
            return false;
        }
        if ((line.level == LogLevel::Warn && !show_warn_) ||
            (line.level == LogLevel::Error && !show_error_) ||
            (line.level == LogLevel::Info && !show_info_) || line.level == LogLevel::Fatal) {
            return false;
        }
        const std::string text = line.category + ": " + line.text;
        return search_.PassFilter(text.c_str());
    }

    [[nodiscard]] std::vector<ConsoleLine> filtered_copy() {
        const std::vector<ConsoleLine> lines = log_.snapshot();
        std::vector<ConsoleLine> filtered;
        for (const ConsoleLine& line : lines) {
            if (line.level == LogLevel::Trace || line.level == LogLevel::Debug ||
                line.level == LogLevel::Fatal) {
                continue;
            }
            if ((line.level == LogLevel::Warn && !show_warn_) ||
                (line.level == LogLevel::Error && !show_error_)) {
                continue;
            }
            const std::string text = line.category + ": " + line.text;
            if (!search_.PassFilter(text.c_str())) {
                continue;
            }
            filtered.push_back(line);
        }
        return filtered;
    }

    [[nodiscard]] std::string join_filtered(const std::vector<ConsoleLine>& lines) const {
        std::string text;
        for (const ConsoleLine& line : lines) {
            text += format_line(line);
            text.push_back('\n');
        }
        return text;
    }

    [[nodiscard]] static std::string format_line(const ConsoleLine& line) {
        const u64 seconds = static_cast<u64>(std::max(0.0, line.timestamp));
        const u32 hour = static_cast<u32>((seconds / 3600u) % 24u);
        const u32 minute = static_cast<u32>((seconds / 60u) % 60u);
        const u32 second = static_cast<u32>(seconds % 60u);
        const char* level = "INFO";
        switch (line.level) {
        case LogLevel::Warn:
            level = "WARN";
            break;
        case LogLevel::Error:
            level = "ERROR";
            break;
        case LogLevel::Fatal:
            level = "FATAL";
            break;
        default:
            break;
        }
        char prefix[64] = {};
        std::snprintf(prefix, sizeof(prefix), "[%02u:%02u:%02u] [%-5s] ", hour, minute, second, level);
        return std::string(prefix) + line.category + ": " + line.text;
    }

    static ImVec4 level_color(LogLevel level) {
        switch (level) {
        case LogLevel::Warn:
            return ImVec4(0.96f, 0.76f, 0.32f, 1.0f);
        case LogLevel::Error:
        case LogLevel::Fatal:
            return ImVec4(0.96f, 0.42f, 0.40f, 1.0f);
        default:
            return ImVec4(0.82f, 0.85f, 0.90f, 1.0f);
        }
    }

    ConsoleLog log_;
    ImGuiTextFilter search_;
    bool show_info_ = true;
    bool show_warn_ = true;
    bool show_error_ = true;
    bool autoscroll_ = true;
    int max_lines_ = static_cast<int>(ConsoleLog::kDefaultLines);
    f32 last_scroll_y_ = 0.0f;
    f32 last_view_height_ = 0.0f;
    f32 last_line_height_ = 0.0f;
    char command_[256] = {};
};

} // namespace

std::unique_ptr<Panel> make_console_panel() {
    return std::make_unique<ConsolePanel>();
}

} // namespace whale::editor