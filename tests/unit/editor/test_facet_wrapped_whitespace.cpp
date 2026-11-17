#include "whale/facet/Controls.h"
#include "whale/facet/DataContext.h"
#include "whale/facet/Document.h"
#include "whale/facet/Panels.h"
#include "whale/facet/Text.h"
#include "whale/facet/UiRoot.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::facet;

namespace {

// Restores the process-wide gate on scope exit; counters are reset on entry so
// each case observes only its own decisions.
struct GateGuard {
    explicit GateGuard(bool enabled) : previous_(wrapped_whitespace_gate()) {
        reset_wrapped_whitespace_counters();
        set_wrapped_whitespace_gate(enabled);
    }
    ~GateGuard() { set_wrapped_whitespace_gate(previous_); }
    GateGuard(const GateGuard&) = delete;
    GateGuard& operator=(const GateGuard&) = delete;

private:
    bool previous_;
};

bool near(f32 actual, f32 expected, f32 epsilon = 1.0e-4f) {
    return std::fabs(actual - expected) <= epsilon;
}

// Build a two-byte UTF-8 sequence without out-of-range char literals.
std::string two_byte_utf8(u32 lead, u32 continuation) {
    std::string result;
    result.push_back(static_cast<char>(static_cast<unsigned char>(lead)));
    result.push_back(static_cast<char>(static_cast<unsigned char>(continuation)));
    return result;
}

f32 trailing_width(std::string_view line) {
    usize tail = line.size();
    while (tail > 0) {
        const unsigned char character = static_cast<unsigned char>(line[tail - 1]);
        if (character == ' ' || character == '\t' || character == '\n' || character == '\r' ||
            character == '\v' || character == '\f') {
            --tail;
        } else {
            break;
        }
    }
    MonospaceTextMeasurer measurer;
    return measurer.measure("body", 16.0f, line.substr(tail)).size.x;
}

std::vector<DrawCommand> text_commands(const UiRoot& ui) {
    std::vector<DrawCommand> result;
    for (const DrawCommand& command : ui.draw_list().commands()) {
        if (command.kind == DrawKind::Text) {
            result.push_back(command);
        }
    }
    return result;
}

struct Fixture {
    UiRoot ui;
    TextBlock* block = nullptr;

    void build(std::string text, f32 wrap_width, TextAlign align) {
        auto canvas = std::make_unique<CanvasPanel>("root");
        auto node = std::make_unique<TextBlock>(std::move(text), "label");
        WidgetStyle style = default_text_style();
        style.text.align = align;
        node->set_style(style);
        node->set_wrap_width(wrap_width);
        block = node.get();
        Slot slot;
        slot.anchors = Anchors::fill();
        slot.auto_size = false;
        canvas->add_child(std::move(node), slot);
        ui.set_root(std::move(canvas));
        ui.set_viewport(400.0f, 200.0f);
        ui.rebuild();
    }
};

} // namespace

// (1) Gate OFF keeps the legacy full-width rect, align and measurement, and
// leaves all three counters untouched. Flipping the gate must not alter the
// wrapped line strings or the measured size.
TEST_CASE(facet_wrapped_whitespace_gate_off_parity) {
    GateGuard guard(false);
    Fixture fixture;
    fixture.build("alpha beta   ", 200.0f, TextAlign::Right);

    const auto commands = text_commands(fixture.ui);
    REQUIRE(commands.size() == 1u);
    // wrap_text normalises the trailing space run; assert against the produced
    // line, not the authored literal.
    CHECK(commands[0].text.starts_with("alpha beta"));
    CHECK(commands[0].text.find_first_not_of(" \t") != std::string::npos);
    CHECK(commands[0].text_align == TextAlign::Right);
    CHECK(near(commands[0].rect.x, 0.0f));
    CHECK(near(commands[0].rect.width, 400.0f));
    CHECK(near(fixture.block->desired_size().x,
               MonospaceTextMeasurer{}.measure("body", 16.0f, commands[0].text).size.x));
    CHECK(wrapped_lines_adjusted() == 0u);
    CHECK(trailing_spaces_detected() == 0u);
    CHECK(rtl_last_logical() == 0u);

    const Vec2 size_off = fixture.block->desired_size();
    const std::string line_off = commands[0].text;
    set_wrapped_whitespace_gate(true);
    fixture.ui.rebuild();
    const auto gated = text_commands(fixture.ui);
    REQUIRE(gated.size() == 1u);
    CHECK(gated[0].text == line_off);
    CHECK(near(fixture.block->desired_size().x, size_off.x));
    CHECK(near(fixture.block->desired_size().y, size_off.y));
}

// (2) A right-aligned LTR line whose trailing spaces are part of the wrapped
// string: FacetPainter right-aligns by the full measured width, so the gate
// shifts the rect right by the whitespace width and the visible right edge
// lands on the original line rect edge. Gate OFF stays short by that width.
TEST_CASE(facet_wrapped_whitespace_right_aligned_ltr_hole) {
    GateGuard guard(false);
    Fixture fixture;
    fixture.build("alpha beta   ", 200.0f, TextAlign::Right);

    const auto legacy = text_commands(fixture.ui);
    REQUIRE(legacy.size() == 1u);
    const f32 spaces = trailing_width(legacy[0].text);
    REQUIRE(spaces > 0.0f);
    const f32 line_right = legacy[0].rect.right();
    CHECK(near(legacy[0].rect.right(), line_right));

    set_wrapped_whitespace_gate(true);
    reset_wrapped_whitespace_counters();
    fixture.ui.rebuild();
    const auto adjusted = text_commands(fixture.ui);
    REQUIRE(adjusted.size() == 1u);
    CHECK(near(adjusted[0].rect.x, legacy[0].rect.x + spaces));
    CHECK(near(adjusted[0].rect.width, legacy[0].rect.width));
    // visible right edge == adjusted rect right - spaces == original line right
    CHECK(near(adjusted[0].rect.right() - spaces, line_right));
    CHECK(adjusted[0].text == legacy[0].text);
    CHECK(adjusted[0].text_align == TextAlign::Right);
    CHECK(wrapped_lines_adjusted() == 1u);
    CHECK(trailing_spaces_detected() == 1u);
    CHECK(rtl_last_logical() == 0u);
}

// (3) Left-aligned LTR: R3 chooses the full width (whitespace side == Right),
// so the rect and the text command are unchanged under the gate.
TEST_CASE(facet_wrapped_whitespace_left_aligned_ltr_unchanged) {
    GateGuard guard(true);
    Fixture fixture;
    fixture.build("alpha beta   ", 200.0f, TextAlign::Left);

    const auto commands = text_commands(fixture.ui);
    REQUIRE(commands.size() == 1u);
    CHECK(near(commands[0].rect.x, 0.0f));
    CHECK(near(commands[0].rect.width, 400.0f));
    CHECK(commands[0].text_align == TextAlign::Left);
    CHECK(wrapped_lines_adjusted() == 0u);
    CHECK(trailing_spaces_detected() == 1u);
    CHECK(rtl_last_logical() == 0u);

    const WrappedLineMetrics metrics =
        wrapped_line_metrics("alpha beta   ", 100.48f, trailing_width("alpha beta   "));
    CHECK(metrics.side == WrappedWhitespaceSide::Right);
    CHECK(metrics.last_logical_ltr);
    CHECK(wrapped_whitespace_uses_full_width(TextAlign::Left, metrics.side));
    CHECK(!wrapped_whitespace_uses_full_width(TextAlign::Right, metrics.side));
    CHECK(wrapped_whitespace_uses_full_width(TextAlign::Center, metrics.side));
}

// (4) R1/R2: the side comes from the LAST non-whitespace code point, not the
// first one or the paragraph direction. An empty line never forms a block.
TEST_CASE(facet_wrapped_whitespace_mixed_direction_last_logical) {
    GateGuard guard(true);
    const std::string hebrew_alef = two_byte_utf8(0xD7u, 0x90u);
    const std::string rtl_leading = hebrew_alef + "alpha   "; // RTL lead, LTR tail
    const std::string rtl_trailing = std::string("alpha") + hebrew_alef + "   ";

    const WrappedLineMetrics ltr_last = wrapped_line_metrics(rtl_leading, 100.0f, 15.84f);
    CHECK(ltr_last.last_logical_ltr);
    CHECK(ltr_last.side == WrappedWhitespaceSide::Right);
    CHECK(!wrapped_whitespace_uses_full_width(TextAlign::Right, ltr_last.side));
    CHECK(std::isfinite(ltr_last.visible_width));

    const WrappedLineMetrics rtl_last = wrapped_line_metrics(rtl_trailing, 100.0f, 15.84f);
    CHECK(!rtl_last.last_logical_ltr);
    CHECK(rtl_last.side == WrappedWhitespaceSide::Left);
    CHECK(wrapped_whitespace_uses_full_width(TextAlign::Right, rtl_last.side));

    // Empty-vs-nonempty tie-break: an all-whitespace line has no last logical
    // character and defaults to LTR/None.
    const WrappedLineMetrics empty = wrapped_line_metrics("", 0.0f, 0.0f);
    CHECK(empty.side == WrappedWhitespaceSide::None);
    CHECK(empty.last_logical_ltr);
    const WrappedLineMetrics blank = wrapped_line_metrics("   ", 5.0f, 5.0f);
    CHECK(blank.side == WrappedWhitespaceSide::None);
    CHECK(blank.last_logical_ltr);

    // Painting follows the LTR tail even though the line starts with RTL.
    Fixture fixture;
    fixture.build(rtl_leading, 200.0f, TextAlign::Right);
    const auto commands = text_commands(fixture.ui);
    REQUIRE(commands.size() == 1u);
    CHECK(near(commands[0].rect.x, trailing_width(commands[0].text)));
    CHECK(wrapped_lines_adjusted() == 1u);
    CHECK(trailing_spaces_detected() == 1u);
    CHECK(rtl_last_logical() == 0u);

    // An RTL last logical character uses the full width: no rect shift.
    reset_wrapped_whitespace_counters();
    Fixture rtl_fixture;
    rtl_fixture.build(rtl_trailing, 200.0f, TextAlign::Right);
    const auto rtl_commands = text_commands(rtl_fixture.ui);
    REQUIRE(rtl_commands.size() == 1u);
    CHECK(near(rtl_commands[0].rect.x, 0.0f));
    CHECK(wrapped_lines_adjusted() == 0u);
    CHECK(trailing_spaces_detected() == 1u);
    CHECK(rtl_last_logical() == 1u);
}

// (5) Degenerate input: empty/whitespace-only lines and non-finite widths
// produce finite metrics, and hard-break newlines are handled per line.
TEST_CASE(facet_wrapped_whitespace_degenerate_lines) {
    GateGuard guard(true);
    const WrappedLineMetrics empty = wrapped_line_metrics("", 0.0f, 0.0f);
    CHECK(empty.side == WrappedWhitespaceSide::None);
    CHECK(empty.last_logical_ltr);
    CHECK(std::isfinite(empty.visible_width));
    CHECK(near(empty.visible_width, 0.0f));

    const WrappedLineMetrics blank = wrapped_line_metrics(" \t ", 4.0f, 4.0f);
    CHECK(blank.side == WrappedWhitespaceSide::None);
    CHECK(std::isfinite(blank.visible_width));
    CHECK(near(blank.visible_width, 0.0f));

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const WrappedLineMetrics bad = wrapped_line_metrics("abc  ", nan, nan);
    CHECK(std::isfinite(bad.visible_width));
    CHECK(bad.visible_width >= 0.0f);

    Fixture fixture;
    fixture.build("one   \n\ntwo  \n", 200.0f, TextAlign::Right);
    const auto commands = text_commands(fixture.ui);
    // Empty paragraphs create no Text draw command.
    REQUIRE(commands.size() == 2u);
    CHECK(commands[0].text.starts_with("one"));
    CHECK(commands[1].text.starts_with("two"));
    CHECK(trailing_width(commands[0].text) > 0.0f);
    CHECK(trailing_width(commands[1].text) > 0.0f);
    for (const DrawCommand& command : commands) {
        CHECK(std::isfinite(command.rect.x));
        CHECK(std::isfinite(command.rect.width));
        CHECK(near(command.rect.width, 400.0f));
    }
    CHECK(near(commands[0].rect.x, trailing_width(commands[0].text)));
    CHECK(near(commands[1].rect.x, trailing_width(commands[1].text)));
    CHECK(trailing_spaces_detected() == 2u);
    CHECK(wrapped_lines_adjusted() == 2u);
    CHECK(rtl_last_logical() == 0u);
}

// (6) Document round trip keeps wrap_width + right align, and measure_self is
// byte-identical when the gate is turned on.
TEST_CASE(facet_wrapped_whitespace_document_round_trip_and_measure_parity) {
    const char* document = R"json(
    {
      "format": "whaleui",
      "version": 1,
      "styles": { "label": { "text": { "align": "right" } } },
      "root": {
        "type": "TextBlock",
        "name": "label",
        "text": "alpha beta   ",
        "wrap_width": 200,
        "style": "label"
      }
    }
    )json";

    DataContext constants;
    UiDocument parsed;
    std::string error;
    REQUIRE(parsed.load_from_string(document, constants, &error));
    TextBlock* block = static_cast<TextBlock*>(parsed.find("label"));
    REQUIRE(block != nullptr);
    CHECK(near(block->wrap_width(), 200.0f));
    CHECK(block->style().text.align == TextAlign::Right);

    const std::string saved = parsed.save_to_string();
    CHECK(saved.find("\"wrap_width\"") != std::string::npos);
    CHECK(saved.find("\"align\": \"right\"") != std::string::npos);
    UiDocument reloaded;
    REQUIRE(reloaded.load_from_string(saved, constants, &error));
    TextBlock* reloaded_block = static_cast<TextBlock*>(reloaded.find("label"));
    REQUIRE(reloaded_block != nullptr);
    CHECK(near(reloaded_block->wrap_width(), 200.0f));
    CHECK(reloaded_block->style().text.align == TextAlign::Right);

    GateGuard guard(false);
    UiRoot ui;
    ui.set_root(parsed.take_root());
    ui.set_viewport(400.0f, 200.0f);
    ui.rebuild();
    const Vec2 size_off = block->desired_size();
    const auto legacy = text_commands(ui);
    REQUIRE(legacy.size() == 1u);
    const std::string line_off = legacy[0].text;
    CHECK(wrapped_lines_adjusted() == 0u);

    set_wrapped_whitespace_gate(true);
    reset_wrapped_whitespace_counters();
    ui.rebuild();
    CHECK(near(block->desired_size().x, size_off.x));
    CHECK(near(block->desired_size().y, size_off.y));
    const auto adjusted = text_commands(ui);
    REQUIRE(adjusted.size() == 1u);
    CHECK(adjusted[0].text == line_off);
    CHECK(adjusted[0].text_align == TextAlign::Right);
    CHECK(trailing_spaces_detected() == 1u);
    CHECK(wrapped_lines_adjusted() == 1u);
}
