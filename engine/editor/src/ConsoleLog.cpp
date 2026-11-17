#include "whale/editor/ConsoleLog.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale::editor {

namespace {

// Re-derived from the ImGuiTextFilter grammar used by the panel (1.93.x):
// space/comma separated tokens, leading '-' excludes, quotes group a token,
// comma-separated include groups are OR-ed, matching is case-insensitive.
// No wildcard handling: current ImGui treats '*' as a literal character.
struct SearchItem {
    std::string_view needle;
    usize sequence = 0;
    bool exclude = false;
};

inline bool is_blank(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

inline char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool contains_nocase(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    for (usize offset = 0; offset + needle.size() <= haystack.size(); ++offset) {
        usize index = 0;
        while (index < needle.size() &&
               ascii_lower(haystack[offset + index]) == ascii_lower(needle[index])) {
            ++index;
        }
        if (index == needle.size()) {
            return true;
        }
    }
    return false;
}

class SearchMatcher {
public:
    explicit SearchMatcher(std::string_view filter) { build(filter); }

    [[nodiscard]] bool matches(std::string_view text) const {
        if (items_.empty()) {
            return true;
        }
        // Excludes are checked first and apply globally, like ImGui does.
        for (const SearchItem& item : items_) {
            if (item.exclude && contains_nocase(text, item.needle)) {
                return false;
            }
        }
        // Include groups are OR-ed; every include inside one group must match.
        // Empty groups (e.g. "foo,,bar") carry no item and are skipped, as in
        // ImGui, which never stores a group with no includes.
        bool any_include = false;
        for (usize sequence = 0; sequence < sequence_count_; ++sequence) {
            bool has_include = false;
            bool all = true;
            for (const SearchItem& item : items_) {
                if (item.exclude || item.sequence != sequence) {
                    continue;
                }
                has_include = true;
                any_include = true;
                if (!contains_nocase(text, item.needle)) {
                    all = false;
                    break;
                }
            }
            if (has_include && all) {
                return true;
            }
        }
        // No includes (exclusion-only filter) passes, as in ImGui.
        return !any_include;
    }

private:
    void build(std::string_view filter) {
        usize sequence = 0;
        usize position = 0;
        while (position < filter.size()) {
            // A comma always separates groups, including after a quoted token.
            if (filter[position] == ',') {
                ++sequence;
                ++position;
                continue;
            }
            if (is_blank(filter[position])) {
                ++position;
                continue;
            }

            bool exclude = false;
            if (filter[position] == '-') {
                exclude = true;
                ++position;
            }
            bool quoted = false;
            if (position < filter.size() && filter[position] == '"') {
                quoted = true;
                ++position;
            }

            const usize begin = position;
            usize end = begin;
            if (quoted) {
                while (end < filter.size() && filter[end] != '"') {
                    ++end;
                }
                position = (end < filter.size()) ? end + 1 : end;
            } else {
                while (end < filter.size() && filter[end] != ' ' && filter[end] != ',') {
                    ++end;
                }
                position = end;
            }
            if (end > begin) {
                items_.push_back(SearchItem{filter.substr(begin, end - begin), sequence, exclude});
            }
        }
        sequence_count_ = sequence + 1;
    }

    std::vector<SearchItem> items_;
    usize sequence_count_ = 1;
};

[[nodiscard]] bool matches_filter(const ConsoleLine& line, u64 level_mask,
                                  const SearchMatcher& matcher) {
    const u8 value = static_cast<u8>(line.level);
    if (value > static_cast<u8>(LogLevel::Off) || (level_mask & (1ull << value)) == 0) {
        return false;
    }
    std::string text;
    text.reserve(line.category.size() + 2u + line.text.size());
    text += line.category;
    text += ": ";
    text += line.text;
    return matcher.matches(text);
}

} // namespace

bool console_search_matches(std::string_view text, std::string_view filter) {
    return SearchMatcher(filter).matches(text);
}

void ConsoleLog::push(LogLevel level, std::string_view category, std::string_view message,
                      f64 timestamp) {
    std::lock_guard lock(mutex_);
    lines_.push_back(ConsoleLine{timestamp, level, std::string(category), std::string(message)});
    ++revision_;
    while (lines_.size() > max_lines_) {
        lines_.pop_front();
        ++first_sequence_;
        ++structure_epoch_;
    }
}

std::vector<ConsoleLine> ConsoleLog::snapshot() const {
    std::lock_guard lock(mutex_);
    return std::vector<ConsoleLine>(lines_.begin(), lines_.end());
}

usize ConsoleLog::size() const {
    std::lock_guard lock(mutex_);
    return lines_.size();
}

void ConsoleLog::clear() {
    std::lock_guard lock(mutex_);
    lines_.clear();
    ++revision_;
    ++first_sequence_;
    ++structure_epoch_;
}

void ConsoleLog::set_max_lines(usize lines) {
    std::lock_guard lock(mutex_);
    max_lines_ = std::clamp(lines, kMinLines, kMaxLines);
    ++revision_;
    ++structure_epoch_; // every set_max_lines call invalidates the cached view
    while (lines_.size() > max_lines_) {
        lines_.pop_front();
        ++first_sequence_;
        ++structure_epoch_;
    }
}

usize ConsoleLog::max_lines() const {
    std::lock_guard lock(mutex_);
    return max_lines_;
}

u64 ConsoleLog::revision() const {
    std::lock_guard lock(mutex_);
    return revision_;
}

ConsoleFilteredView ConsoleLog::view(const ConsoleViewFilter& filter) {
    if (!console_cached_view_enabled()) {
        return ConsoleFilteredView{};
    }

    std::lock_guard view_lock(view_mutex_);
    u64 revision = 0;
    u64 structure_epoch = 0;
    u64 first_sequence = 0;
    usize source_size = 0;
    std::vector<ConsoleLine> tail;
    bool can_append = false;

    // Touch the log mutex only to take a revision-tagged snapshot of state and
    // copy the unseen tail; filtering/rebuilding happens outside that lock.
    {
        std::lock_guard lock(mutex_);
        revision = revision_;
        structure_epoch = structure_epoch_;
        first_sequence = first_sequence_;
        source_size = lines_.size();
        can_append = cached_view_.valid && cached_view_.filter == filter &&
                     cached_view_.structure_epoch == structure_epoch &&
                     cached_view_.first_sequence == first_sequence &&
                     cached_view_.source_size <= source_size;
        if (can_append && source_size > cached_view_.source_size) {
            tail.assign(lines_.begin() + static_cast<isize>(cached_view_.source_size), lines_.end());
        }
    }

    const bool needs_rebuild = !can_append || cached_view_.source_size > source_size;
    if (needs_rebuild) {
        std::vector<ConsoleLine> all;
        {
            std::lock_guard lock(mutex_);
            all.assign(lines_.begin(), lines_.end());
            // Tag the rebuild with the state of the buffer actually copied.
            revision = revision_;
            structure_epoch = structure_epoch_;
            first_sequence = first_sequence_;
            source_size = all.size();
        }
        const SearchMatcher matcher(filter.search);
        cached_view_.lines.clear();
        cached_view_.lines.reserve(all.size());
        for (const ConsoleLine& line : all) {
            if (matches_filter(line, filter.level_mask, matcher)) {
                cached_view_.lines.push_back(line);
            }
        }
        cached_view_.filter = filter;
        cached_view_.revision = revision;
        cached_view_.structure_epoch = structure_epoch;
        cached_view_.first_sequence = first_sequence;
        cached_view_.source_size = source_size;
        cached_view_.valid = true;
        console_view_detail::note_rebuild();
    } else if (!tail.empty()) {
        const SearchMatcher matcher(filter.search);
        usize appended = 0;
        for (const ConsoleLine& line : tail) {
            if (matches_filter(line, filter.level_mask, matcher)) {
                cached_view_.lines.push_back(line);
                ++appended;
            }
        }
        cached_view_.source_size += tail.size();
        cached_view_.revision = revision;
        console_view_detail::note_append(appended);
    } else {
        cached_view_.revision = revision;
    }
    return ConsoleFilteredView(this);
}

usize ConsoleFilteredView::size() const {
    if (owner_ == nullptr) {
        return 0;
    }
    std::lock_guard lock(owner_->view_mutex_);
    return owner_->cached_view_.valid ? owner_->cached_view_.lines.size() : 0u;
}

std::vector<ConsoleLine> ConsoleFilteredView::slice(usize first, usize count) const {
    if (owner_ == nullptr) {
        return {};
    }
    std::lock_guard lock(owner_->view_mutex_);
    if (!owner_->cached_view_.valid) {
        return {};
    }
    const std::vector<ConsoleLine>& lines = owner_->cached_view_.lines;
    if (first >= lines.size() || count == 0) {
        return {};
    }
    const usize available = lines.size() - first;
    const usize taken = std::min(count, available);
    const auto begin = lines.begin() + static_cast<isize>(first);
    std::vector<ConsoleLine> out(begin, begin + static_cast<isize>(taken));
    console_view_detail::note_visited(taken);
    return out;
}

std::string ConsoleFilteredView::all_text() const {
    if (owner_ == nullptr) {
        return {};
    }
    std::lock_guard lock(owner_->view_mutex_);
    std::string text;
    if (!owner_->cached_view_.valid) {
        return text;
    }
    for (const ConsoleLine& line : owner_->cached_view_.lines) {
        text += line.category;
        text += ": ";
        text += line.text;
        text.push_back('\n');
    }
    return text;
}

ConsoleLineRange console_visible_range(i32 line_count, f32 line_height, f32 scroll_y,
                                        f32 viewport_height, i32 overscan) {
    ConsoleLineRange range{};
    if (line_count <= 0 || line_height <= 0.0f) {
        return range;
    }
    const i32 first = static_cast<i32>(std::floor(std::max(0.0f, scroll_y) / line_height));
    const i32 last =
        static_cast<i32>(std::ceil((std::max(0.0f, scroll_y) + std::max(0.0f, viewport_height)) /
                                   line_height));
    const i32 margin = std::max(0, overscan);
    range.begin = std::clamp(first - margin, 0, line_count);
    range.end = std::clamp(last + margin, range.begin, line_count);
    return range;
}

usize clamp_console_line_count(i32 requested) {
    const i32 clamped = std::clamp(requested, static_cast<i32>(ConsoleLog::kMinLines),
                                   static_cast<i32>(ConsoleLog::kMaxLines));
    return static_cast<usize>(clamped);
}

} // namespace whale::editor
