#include "whale/core/Log.h"
#include "whale/facet/Animation.h"
#include "whale/facet/Brush.h"
#include "whale/facet/Controls.h"
#include "whale/facet/DataContext.h"
#include "whale/facet/Document.h"
#include "whale/facet/DrawList.h"
#include "whale/facet/Panels.h"
#include "whale/facet/Style.h"
#include "whale/facet/Types.h"
#include "whale/facet/UiRoot.h"
#include "whale/golden/Image.h"
#include "whale/platform/Window.h"
#include "whale/rhi/Device.h"
#include "whale/ui/FacetPainter.h"
#include "whale/ui/ImGuiLayer.h"
#include "whale/ui/UiRenderer.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace whale;
using namespace whale::facet;

struct Options {
    u32 frames = 0;
    u32 width = 1280;
    u32 height = 720;
    bool validation = kDebugBuild;
    bool facet_demo = false;
    bool facet_debug = false;
    bool force_paywall = false;
    f32 dpi = 0.0f;
    std::string screenshot;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            options.frames = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--width") == 0 && index + 1 < argc) {
            options.width = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--height") == 0 && index + 1 < argc) {
            options.height = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--dpi") == 0 && index + 1 < argc) {
            options.dpi = static_cast<f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--screenshot") == 0 && index + 1 < argc) {
            options.screenshot = argv[++index];
        } else if (std::strcmp(argv[index], "--facet-demo") == 0) {
            options.facet_demo = true;
        } else if (std::strcmp(argv[index], "--facet-debug") == 0) {
            options.facet_debug = true;
        } else if (std::strcmp(argv[index], "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argv[index], "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argv[index], "--paywall") == 0) {
            options.force_paywall = true;
        } else if (std::strcmp(argv[index], "--help") == 0 || std::strcmp(argv[index], "-h") == 0) {
            std::printf(
                "usage: whale_facet_demo [--facet-demo] [--facet-debug] [--paywall] [--frames N] "
                "[--width W] [--height H] [--dpi S] [--screenshot out.png] "
                "[--validation|--no-validation]\n"
                "  --facet-demo   start with the pause menu open\n"
                "  --facet-debug  draw orientation rulers and widget stats\n"
                "  --paywall      show the first-launch store easter egg on demand\n"
                "Controls: Esc pause/resume, arrows/tab focus, enter select, mouse, F1 debug.\n");
            std::exit(0);
        }
    }
    if (!options.screenshot.empty() && options.frames == 0) {
        options.frames = 30;
    }
    return options;
}

WidgetStyle text_style(f32 size, const Color& color, TextAlign align = TextAlign::Left,
                       TextVerticalAlign vertical = TextVerticalAlign::Center) {
    WidgetStyle style = default_text_style();
    style.text.size = size;
    style.text.color = color;
    style.text.align = align;
    style.text.vertical_align = vertical;
    return style;
}

Slot filled_slot() {
    Slot slot;
    slot.anchors = Anchors::fill();
    slot.offsets = {};
    slot.auto_size = false;
    return slot;
}

Slot rect_slot(const Rect& rect, const Anchors& anchors = Anchors::top_left(),
               Vec2 alignment = {0.0f, 0.0f}, f32 z = 0.0f) {
    Slot slot;
    slot.anchors = anchors;
    slot.offsets = Offsets::position_size({rect.x, rect.y}, {rect.width, rect.height});
    slot.alignment = alignment;
    slot.auto_size = false;
    slot.z_order = z;
    return slot;
}

Image* add_solid(Widget& parent, const std::string& name, const Rect& rect, const Color& color,
                 f32 radius = 0.0f, const Anchors& anchors = Anchors::top_left(),
                 Vec2 alignment = {0.0f, 0.0f}, f32 z = 0.0f) {
    auto image = std::make_unique<Image>(Brush::solid(color, radius), name);
    image->set_preferred_size({rect.width, rect.height});
    Image* raw = image.get();
    parent.add_child(std::move(image), rect_slot(rect, anchors, alignment, z));
    return raw;
}

TextBlock* add_text(Widget& parent, const std::string& name, const std::string& text,
                    const Rect& rect, f32 size, const Color& color,
                    TextAlign align = TextAlign::Left,
                    TextVerticalAlign vertical = TextVerticalAlign::Center,
                    const Anchors& anchors = Anchors::top_left(),
                    Vec2 alignment = {0.0f, 0.0f}, f32 z = 0.0f) {
    auto block = std::make_unique<TextBlock>(text, name);
    block->set_style(text_style(size, color, align, vertical));
    TextBlock* raw = block.get();
    parent.add_child(std::move(block), rect_slot(rect, anchors, alignment, z));
    return raw;
}

// A tiny host-side widget: the HUD bars are painted by the same DrawList as
// the retained widgets and a Value binding drives their fill. This is the
// documented extension point for project-specific visuals.
class Meter final : public Widget {
public:
    Meter(std::string name, const Color& fill, const Color& track)
        : Widget(std::move(name)), fill_(fill), track_(track) {}

    void set_fraction(f32 value) {
        const f32 clamped = std::clamp(value, 0.0f, 1.0f);
        if (fraction_ == clamped) {
            return;
        }
        fraction_ = clamped;
        invalidate(Invalidation::Paint);
    }
    [[nodiscard]] f32 fraction() const { return fraction_; }

protected:
    [[nodiscard]] Vec2 measure_self(const LayoutContext&) override { return {220.0f, 12.0f}; }

    void paint_self(DrawList& list, const VisualStyle&, f32 opacity) const override {
        const Rect area = content_rect();
        if (area.empty()) {
            return;
        }
        list.add_solid(area, track_, area.height * 0.5f, opacity);
        const f32 fill_width = area.width * fraction_;
        if (fill_width > 0.5f) {
            list.add_solid({area.x, area.y, fill_width, area.height}, fill_, area.height * 0.5f,
                           opacity);
        }
    }

    void set_bound_value(f32 value) override { set_fraction(value); }
    [[nodiscard]] f32 bound_value() const override { return fraction_; }

private:
    f32 fraction_ = 1.0f;
    Color fill_;
    Color track_;
};

struct HudHandles {
    Widget* objective = nullptr;
    Meter* health = nullptr;
    Meter* ammo = nullptr;
    TextBlock* score = nullptr;
    TextBlock* ammo_text = nullptr;
};

const Color kInk = Color::from_hex(0xF4F8FF);
const Color kMuted = Color::from_hex(0x7E93B0);
const Color kAccent = Color::from_hex(0xFFB454);
const Color kMint = Color::from_hex(0x62D6A8);

std::unique_ptr<CanvasPanel> build_hud(HudHandles& handles) {
    auto canvas = std::make_unique<CanvasPanel>("HUD");
    CanvasPanel* hud = canvas.get();

    // Stylized courtyard backdrop: solid primitives keep the demo asset-free
    // while giving the translucent pause dim something meaningful to cover.
    add_solid(*hud, "Backdrop", {0.0f, 0.0f, 0.0f, 0.0f}, Color::from_hex(0x0A0E15), 0.0f,
              Anchors::fill(), {0.0f, 0.0f}, -20.0f);
    add_solid(*hud, "Horizon", {0.0f, 0.0f, 0.0f, 0.0f}, Color::from_hex(0x070A10), 0.0f,
              {{0.0f, 0.58f}, {1.0f, 1.0f}}, {0.0f, 0.0f}, -19.0f);
    add_solid(*hud, "Sun", {0.0f, 0.0f, 300.0f, 300.0f}, Color::from_hex(0x16283C), 150.0f,
              {{1.0f, 0.0f}, {1.0f, 0.0f}}, {1.0f, 0.0f}, -18.0f);
    for (int index = 0; index < 6; ++index) {
        const f32 width = 78.0f + static_cast<f32>((index * 37) % 60);
        const f32 height = 60.0f + static_cast<f32>((index * 53) % 90);
        add_solid(*hud, "Block", {-560.0f + static_cast<f32>(index) * 190.0f, 0.0f, width, height},
                  Color::from_hex(0x0C121B), 0.0f, {{0.0f, 0.62f}, {0.0f, 0.62f}},
                  {0.0f, 1.0f}, -17.0f);
    }
    add_solid(*hud, "Floor", {0.0f, 0.0f, 0.0f, 0.0f}, Color::from_hex(0x05080D), 0.0f,
              {{0.0f, 0.78f}, {1.0f, 1.0f}}, {0.0f, 0.0f}, -16.0f);

    add_solid(*hud, "Badge", {28.0f, 24.0f, 56.0f, 56.0f}, Color::from_hex(0x33506F), 12.0f);
    add_text(*hud, "BadgeText", "07", {28.0f, 24.0f, 56.0f, 56.0f}, 22.0f, kInk,
             TextAlign::Center, TextVerticalAlign::Center, Anchors::top_left(), {0.0f, 0.0f}, 2.0f);
    add_text(*hud, "Sector", "COURTYARD / SECTOR 7", {96.0f, 22.0f, 380.0f, 18.0f}, 13.0f, kMuted);
    add_text(*hud, "ScoreLabel", "SCORE", {96.0f, 42.0f, 120.0f, 14.0f}, 12.0f,
             Color::from_hex(0x6D7F97));
    TextBlock* score = add_text(*hud, "Score", "12450", {96.0f, 56.0f, 260.0f, 32.0f}, 28.0f,
                                kInk, TextAlign::Left, TextVerticalAlign::Center,
                                Anchors::top_left(), {0.0f, 0.0f}, 2.0f);
    score->add_binding({BindingTarget::Text, "hud.score", false});
    handles.score = score;

    add_text(*hud, "HealthLabel", "HEALTH", {28.0f, 92.0f, 140.0f, 14.0f}, 12.0f,
             Color::from_hex(0x6D7F97));
    auto health = std::make_unique<Meter>("Health", kMint, Color::from_hex(0x1B2430));
    health->add_binding({BindingTarget::Value, "player.health", false});
    Meter* health_raw = health.get();
    hud->add_child(std::move(health), rect_slot({28.0f, 110.0f, 260.0f, 14.0f}));
    handles.health = health_raw;

    // Objective card, animated in when the HUD appears.
    auto objective = std::make_unique<CanvasPanel>("Objective");
    CanvasPanel* objective_raw = objective.get();
    WidgetStyle card = default_panel_style();
    card.normal.background = Brush::solid(Color::from_hex(0x10151E, 0.86f), 10.0f);
    card.normal.border = Brush::solid(Color::from_hex(0x27334A), 10.0f);
    card.normal.border_width = 1.0f;
    card.padding = Thickness{};
    card.text.color = kInk;
    objective_raw->set_style(card);
    objective_raw->add_child(std::make_unique<Image>(Brush::solid(kAccent, 2.0f), "Accent"),
                             rect_slot({0.0f, 0.0f, 4.0f, 0.0f}, {{0.0f, 0.0f}, {0.0f, 1.0f}},
                                       {0.0f, 0.0f}, 2.0f));
    add_text(*objective_raw, "ObjectiveLabel", "OBJECTIVE", {18.0f, 12.0f, 300.0f, 14.0f}, 12.0f,
             kAccent);
    add_text(*objective_raw, "ObjectiveText", "Reach the east gate", {18.0f, 30.0f, 340.0f, 24.0f},
             19.0f, kInk);
    add_solid(*objective_raw, "ObjectiveBar", {18.0f, 62.0f, 300.0f, 3.0f},
              Color::from_hex(0x2D3A4E), 1.5f);
    add_solid(*objective_raw, "ObjectiveFill", {18.0f, 62.0f, 186.0f, 3.0f}, kAccent, 1.5f);
    hud->add_child(std::move(objective),
                   rect_slot({28.0f, -28.0f, 380.0f, 84.0f},
                             {{0.0f, 1.0f}, {0.0f, 1.0f}}, {0.0f, 1.0f}, 3.0f));
    handles.objective = objective_raw;

    add_text(*hud, "AmmoLabel", "AMMO", {-28.0f, -104.0f, 180.0f, 14.0f}, 12.0f,
             Color::from_hex(0x6D7F97), TextAlign::Right, TextVerticalAlign::Center,
             Anchors::bottom_right(), {1.0f, 1.0f});
    TextBlock* ammo_text = add_text(*hud, "AmmoText", "24 / 96", {-28.0f, -82.0f, 180.0f, 26.0f},
                                    24.0f, kInk, TextAlign::Right, TextVerticalAlign::Center,
                                    Anchors::bottom_right(), {1.0f, 1.0f}, 2.0f);
    ammo_text->add_binding({BindingTarget::Text, "hud.ammo", false});
    handles.ammo_text = ammo_text;
    auto ammo =
        std::make_unique<Meter>("Ammo", Color::from_hex(0x8FB4FF), Color::from_hex(0x1B2430));
    ammo->add_binding({BindingTarget::Value, "player.ammo", false});
    Meter* ammo_raw = ammo.get();
    hud->add_child(std::move(ammo),
                   rect_slot({-28.0f, -40.0f, 180.0f, 12.0f}, Anchors::bottom_right(), {1.0f, 1.0f}));
    handles.ammo = ammo_raw;

    // Crosshair and bottom hint.
    add_solid(*hud, "CrossH", {0.0f, 0.0f, 18.0f, 2.0f}, Color::from_hex(0xFFFFFF, 0.75f), 1.0f,
              Anchors::center(), {0.5f, 0.5f}, 5.0f);
    add_solid(*hud, "CrossV", {0.0f, 0.0f, 2.0f, 18.0f}, Color::from_hex(0xFFFFFF, 0.75f), 1.0f,
              Anchors::center(), {0.5f, 0.5f}, 5.0f);
    add_text(*hud, "Hint", "ESC  PAUSE", {0.0f, -6.0f, 220.0f, 16.0f}, 12.0f,
             Color::from_hex(0x6D7F97), TextAlign::Center, TextVerticalAlign::Center,
             {{0.5f, 1.0f}, {0.5f, 1.0f}}, {0.5f, 1.0f});

    return canvas;
}

std::unique_ptr<CanvasPanel> build_debug(UiRoot& ui) {
    auto canvas = std::make_unique<CanvasPanel>("DebugLayer");
    CanvasPanel* debug = canvas.get();
    const Color edge = Color::from_hex(0xFF4FD8, 0.9f);
    const Color label = Color::from_hex(0xFFB8F0);
    add_solid(*debug, "Top", {0.0f, 0.0f, 1280.0f, 2.0f}, edge);
    add_solid(*debug, "Bottom", {0.0f, 718.0f, 1280.0f, 2.0f}, edge);
    add_solid(*debug, "Left", {0.0f, 0.0f, 2.0f, 720.0f}, edge);
    add_solid(*debug, "Right", {1278.0f, 0.0f, 2.0f, 720.0f}, edge);
    add_text(*debug, "TL", "TL / FACET DEBUG / Y GROWS DOWN", {12.0f, 8.0f, 420.0f, 16.0f}, 12.0f,
             label);
    add_text(*debug, "TR", "TR", {900.0f, 8.0f, 368.0f, 16.0f}, 12.0f, label, TextAlign::Right);
    add_text(*debug, "BL", "BL", {28.0f, -84.0f, 260.0f, 16.0f}, 12.0f, label, TextAlign::Left,
             TextVerticalAlign::Center, {{0.0f, 1.0f}, {0.0f, 1.0f}}, {0.0f, 1.0f});
    add_text(*debug, "BR", "BR / 1280x720", {-28.0f, -84.0f, 300.0f, 16.0f}, 12.0f, label,
             TextAlign::Right, TextVerticalAlign::Center, Anchors::bottom_right(), {1.0f, 1.0f});

    // Vertical ruler with increasing Y labels proves top-left origin and that
    // text is not flipped by the UI composite.
    add_solid(*debug, "RulerY", {40.0f, 110.0f, 1.0f, 260.0f}, edge);
    for (int step = 0; step <= 6; ++step) {
        const f32 y = 110.0f + static_cast<f32>(step) * 40.0f;
        add_solid(*debug, "Tick", {36.0f, y, 9.0f, 1.0f}, edge);
        add_text(*debug, "TickLabel", std::to_string(step * 40), {52.0f, y - 8.0f, 60.0f, 16.0f},
                 11.0f, label);
    }
    TextBlock* stats = add_text(*debug, "Stats", "", {12.0f, 646.0f, 760.0f, 18.0f}, 12.0f, label);
    stats->add_binding({BindingTarget::Text, "debug.stats", false});
    (void)ui.data().string("debug.stats", "");
    (void)ui;
    return canvas;
}

// ---------------------------------------------------------------------------
// Easter egg: first-launch paywall. Nothing here gates real features — the
// whole engine ships under the WSAL-1.0 source-available license. The choice is remembered in
// .whale/facet_store.json so the modal shows only on the first launch.
// ---------------------------------------------------------------------------

enum class StoreTier : u8 { Pending, Free, Ultra };

struct StoreState {
    StoreTier tier = StoreTier::Pending;
    bool remembered = false; // a marker existed at launch
};

std::filesystem::path store_marker_path() {
    return std::filesystem::current_path() / ".whale" / "facet_store.json";
}

StoreState load_store_state() {
    StoreState state;
    std::ifstream in(store_marker_path(), std::ios::binary);
    if (!in) {
        return state;
    }
    std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (contents.find("ultra") != std::string::npos) {
        state.tier = StoreTier::Ultra;
        state.remembered = true;
    } else if (contents.find("free") != std::string::npos) {
        state.tier = StoreTier::Free;
        state.remembered = true;
    }
    return state;
}

bool save_store_state(StoreTier tier) {
    const std::filesystem::path path = store_marker_path();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out << "{\n  \"tier\": \"" << (tier == StoreTier::Ultra ? "ultra" : "free")
        << "\",\n  \"catalog_price_usd\": 0.00001,\n  \"charged_usd\": 0.0\n}\n";
    return static_cast<bool>(out);
}

struct PaywallHandles {
    Widget* overlay = nullptr;
    TextBlock* toast = nullptr;
};

// The sale is 100% real: the list price is 0.00001$ and the discount is the
// whole price. Everything was always available.
std::unique_ptr<CanvasPanel> build_paywall(const StoreState& store, PaywallHandles& handles,
                                           std::function<void()> on_free,
                                           std::function<void()> on_ultra) {
    auto canvas = std::make_unique<CanvasPanel>("Paywall");
    CanvasPanel* panel = canvas.get();

    // The modal (dim + card) is its own child so the relaunch toast below can
    // outlive it on the canvas.
    auto modal = std::make_unique<CanvasPanel>("StoreModal");
    CanvasPanel* modal_raw = modal.get();
    panel->add_child(std::move(modal), filled_slot());

    add_solid(*modal_raw, "Dim", {0.0f, 0.0f, 0.0f, 0.0f}, Color::from_hex(0x05070B, 0.74f), 0.0f,
              Anchors::fill(), {0.0f, 0.0f}, 0.0f);

    // Child rects inside a panel are relative to that panel (a CanvasPanel only
    // fills the screen at the root), so every inner coordinate below is local.
    WidgetStyle card = default_panel_style();
    card.normal.background = Brush::solid(Color::from_hex(0x10151E, 0.97f), 12.0f);
    card.normal.border = Brush::solid(Color::from_hex(0x27334A), 12.0f);
    card.normal.border_width = 1.0f;
    card.padding = Thickness{};
    card.text.color = kInk;
    auto card_panel = std::make_unique<CanvasPanel>("StoreCard");
    card_panel->set_style(card);
    CanvasPanel* card_raw = card_panel.get();
    modal_raw->add_child(std::move(card_panel), rect_slot({250.0f, 128.0f, 780.0f, 470.0f}));

    add_text(*card_raw, "Title", "whale STUDIO", {40.0f, 36.0f, 420.0f, 24.0f}, 21.0f, kInk);
    add_text(*card_raw, "Sub", "Welcome aboard! Pick a plan to get started.", {40.0f, 66.0f, 460.0f, 16.0f},
             12.0f, kMuted);

    // --- FREE offer -------------------------------------------------------
    WidgetStyle free_style = default_panel_style();
    free_style.normal.background = Brush::solid(Color::from_hex(0x0C121B, 0.92f), 10.0f);
    free_style.normal.border = Brush::solid(Color::from_hex(0x27334A), 10.0f);
    free_style.normal.border_width = 1.0f;
    free_style.padding = Thickness{};
    free_style.text.color = kInk;
    auto free_card = std::make_unique<CanvasPanel>("FreeCard");
    free_card->set_style(free_style);
    CanvasPanel* free_raw = free_card.get();
    card_raw->add_child(std::move(free_card), rect_slot({40.0f, 108.0f, 330.0f, 312.0f}));

    add_text(*free_raw, "FreeName", "FREE", {18.0f, 20.0f, 200.0f, 22.0f}, 18.0f, kInk);
    add_text(*free_raw, "FreePrice", "$0.00 / forever", {18.0f, 44.0f, 220.0f, 16.0f}, 12.0f, kMuted);
    const char* locked[][2] = {
        {"Strata", "virtual geometry"},
        {"Glint", "probe GI"},
        {"Umbra", "paged shadows"},
        {"Lux", "many lights"},
        {"Rivet", "temporal resolve"},
        {"Lamina", "layered materials"},
        {"Ember", "GPU particles"},
        {"Trellis / Keystone", "logic & slots"},
    };
    for (int index = 0; index < 8; ++index) {
        const f32 y = 74.0f + static_cast<f32>(index) * 20.0f;
        add_text(*free_raw, "Lock" + std::to_string(index),
                 std::string("[LOCKED] ") + locked[index][0], {18.0f, y, 176.0f, 16.0f}, 12.0f,
                 kInk);
        add_text(*free_raw, "LockNote" + std::to_string(index), locked[index][1],
                 {200.0f, y, 112.0f, 16.0f}, 11.0f, kMuted, TextAlign::Right);
    }
    add_text(*free_raw, "FreeNote", "The rest runs on a 'lite' pipeline (we are told).",
             {18.0f, 238.0f, 294.0f, 14.0f}, 11.0f, kMuted);
    auto free_button = std::make_unique<Button>("Start with FREE", "BuyFree");
    free_button->set_on_click(on_free);
    free_raw->add_child(std::move(free_button), rect_slot({18.0f, 262.0f, 294.0f, 36.0f}));

    // --- ULTRA offer ------------------------------------------------------
    WidgetStyle ultra_style = default_panel_style();
    ultra_style.normal.background = Brush::solid(Color::from_hex(0x141B29, 0.97f), 10.0f);
    ultra_style.normal.border = Brush::solid(kAccent, 10.0f);
    ultra_style.normal.border_width = 1.5f;
    ultra_style.padding = Thickness{};
    ultra_style.text.color = kInk;
    auto ultra_card = std::make_unique<CanvasPanel>("UltraCard");
    ultra_card->set_style(ultra_style);
    CanvasPanel* ultra_raw = ultra_card.get();
    card_raw->add_child(std::move(ultra_card), rect_slot({410.0f, 108.0f, 330.0f, 312.0f}));

    add_solid(*ultra_raw, "Badge", {0.0f, 0.0f, 330.0f, 24.0f}, kAccent, 10.0f);
    add_text(*ultra_raw, "BadgeText", "SALE - 100% OFF", {0.0f, 0.0f, 330.0f, 24.0f}, 11.0f,
             Color::from_hex(0x1A1206), TextAlign::Center);
    add_text(*ultra_raw, "UltraName", "ULTRA (LIFETIME)", {18.0f, 36.0f, 220.0f, 22.0f}, 18.0f,
             kAccent);
    add_text(*ultra_raw, "WasPrice", "list price: $0.00001", {18.0f, 62.0f, 220.0f, 14.0f}, 11.0f,
             kMuted);
    add_text(*ultra_raw, "NowPrice", "$0.00", {18.0f, 82.0f, 220.0f, 40.0f}, 34.0f, kMint);
    add_text(*ultra_raw, "UltraLine1", "Unlocks every premium feature.", {18.0f, 128.0f, 294.0f,
                                                                          16.0f},
             12.0f, kInk);
    add_text(*ultra_raw, "UltraLine2", "One payment. Forever. No subscriptions.",
             {18.0f, 148.0f, 294.0f, 16.0f}, 12.0f, kInk);
    add_text(*ultra_raw, "UltraLine3", "Heart-warranty: nothing is ever taken back.",
             {18.0f, 168.0f, 294.0f, 16.0f}, 12.0f, kInk);
    add_text(*ultra_raw, "UltraLine4", "24/7 support by reading docs/ yourself :)",
             {18.0f, 188.0f, 294.0f, 16.0f}, 12.0f, kMuted);
    auto ultra_button = std::make_unique<Button>("BUY NOW - $0.00", "BuyUltra");
    ultra_button->set_on_click(on_ultra);
    ultra_raw->add_child(std::move(ultra_button), rect_slot({18.0f, 262.0f, 294.0f, 36.0f}));

    add_text(*card_raw, "Fine", "* Nothing is actually locked. This is an Easter egg: every feature "
                                "ships in the WSAL-1.0 source and $0.00 is the real price.",
             {40.0f, 400.0f, 700.0f, 14.0f}, 11.0f, kMuted);

    // Relaunch note: what the marker said when the process started. The toast
    // lives on the canvas (outside the card) so it can outlive the modal.
    auto toast = std::make_unique<TextBlock>(
        store.tier == StoreTier::Ultra ? "ULTRA (Lifetime) activated - thanks for your $0.00!"
                                       : "You are on FREE ($0). ULTRA is on sale for $0.00, too!",
        "StoreToast");
    toast->set_style(text_style(14.0f, kAccent, TextAlign::Center));
    handles.toast = toast.get();
    panel->add_child(std::move(toast),
                     rect_slot({250.0f, 96.0f, 780.0f, 22.0f}, Anchors::top_left(), {0.0f, 0.0f}, 3.0f));

    handles.overlay = modal_raw;
    return canvas;
}

bool is_bgra(rhi::TextureFormat format) {
    return format == rhi::TextureFormat::Bgra8Srgb || format == rhi::TextureFormat::Bgra8Unorm;
}

// The backbuffer readback is already top-down; unlike the offscreen scene
// target used by whale_pbr, it must not be flipped again.
golden::Image capture_to_image(std::span<const u8> pixels, u32 width, u32 height, bool bgra) {
    golden::Image image;
    image.width = width;
    image.height = height;
    image.rgba.resize(static_cast<usize>(width) * height * 4);
    for (u32 row = 0; row < height; ++row) {
        for (u32 x = 0; x < width; ++x) {
            const usize index = (static_cast<usize>(row) * width + x) * 4;
            const u8* texel = pixels.data() + index;
            image.rgba[index + 0] = bgra ? texel[2] : texel[0];
            image.rgba[index + 1] = texel[1];
            image.rgba[index + 2] = bgra ? texel[0] : texel[2];
            image.rgba[index + 3] = 255;
        }
    }
    return image;
}

std::filesystem::path resolve_asset_root(const char* executable) {
    const std::filesystem::path executable_path(executable != nullptr ? executable : "");
    const std::filesystem::path beside = executable_path.parent_path() / "assets";
    if (std::filesystem::exists(beside / "ui" / "facet_pause.whaleui")) {
        return beside;
    }
#if defined(WHALE_FACET_ASSET_DIR)
    const std::filesystem::path source = WHALE_FACET_ASSET_DIR;
    if (std::filesystem::exists(source / "ui" / "facet_pause.whaleui")) {
        return source;
    }
#endif
    return beside;
}

std::filesystem::path resolve_shader_root(const char* executable) {
    const std::filesystem::path executable_path(executable != nullptr ? executable : "");
    const std::filesystem::path beside = executable_path.parent_path() / "shaders";
    if (std::filesystem::exists(beside / "ui_composite.frag.spv")) {
        return beside;
    }
#if defined(WHALE_FACET_SHADER_DIR)
    const std::filesystem::path source = WHALE_FACET_SHADER_DIR;
    if (std::filesystem::exists(source / "ui_composite.frag.spv")) {
        return source;
    }
#endif
    return beside;
}

} // namespace

int main(int argc, char** argv) {
    log_init("whale-facet", LogLevel::Info);
    Options options = parse_options(argc, argv);

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("facet", "failed to initialize the platform layer");
        return 1;
    }

    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale - Facet retained UI";
    window_desc.width = options.width;
    window_desc.height = options.height;
    window_desc.resizable = options.frames == 0 && options.screenshot.empty();
    window_desc.hidden = options.frames != 0 || !options.screenshot.empty();
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("facet", "failed to create the window");
        platform::Window::shutdown();
        return 1;
    }

    rhi::Device device;
    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.application_name = "whale-facet";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("facet", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    ui::ImGuiLayer imgui;
    if (!imgui.initialize(window, device, "")) {
        WHALE_LOG_ERROR("facet", "failed to initialize the ImGui layer");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }
    ui::FacetPainter painter;
    if (!painter.initialize()) {
        WHALE_LOG_ERROR("facet", "failed to initialize the Facet painter");
        imgui.shutdown();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }
    ui::UiRenderer ui_renderer;
    if (!ui_renderer.create(device, resolve_shader_root(argv[0]))) {
        WHALE_LOG_ERROR("facet", "failed to create the UI renderer");
        imgui.shutdown();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    UiRoot ui;
    const f32 display_scale = std::max(1.0f, window.display_scale());
    // Captures are authored at 1 logical unit per framebuffer pixel so the
    // 1280x720 evidence matches the layout constants; interactive windows
    // follow the monitor scale.
    const bool headless_capture = options.frames != 0 || !options.screenshot.empty();
    const f32 ui_scale = options.dpi > 0.0f
                             ? options.dpi
                             : (headless_capture ? 1.0f : display_scale);
    ui.set_dpi_scale(ui_scale);
    ui.set_viewport(static_cast<f32>(device.width()), static_cast<f32>(device.height()));
    ui.set_text_measurer(&painter.text_measurer());

    DataContext& data = ui.data();
    (void)data.number("settings.master", 0.80f);
    (void)data.number("settings.music", 0.55f);
    (void)data.number("player.health", 0.86f);
    (void)data.number("player.ammo", 0.25f);
    (void)data.string("hud.score", "12450");
    (void)data.string("hud.ammo", "24 / 96");
    (void)data.string("menu.hint", "UP/DOWN NAVIGATE   ENTER SELECT   ESC RESUME");
    (void)data.string("debug.stats", "");

    const std::filesystem::path asset_root = resolve_asset_root(argv[0]);
    const std::filesystem::path pause_path = asset_root / "ui" / "facet_pause.whaleui";
    UiDocument document;
    std::string error;
    if (!document.load_from_file(pause_path, data, &error)) {
        WHALE_LOG_ERROR("facet", "cannot load '{}': {}", pause_path.string(), error);
        ui_renderer.destroy();
        imgui.shutdown();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }
    std::shared_ptr<const Timeline> pause_in;
    if (const auto iterator = document.animations().find("pause_in");
        iterator != document.animations().end()) {
        pause_in = iterator->second;
    }
    std::unique_ptr<Widget> pause_root = document.take_root();
    Widget* menu_panel = pause_root->find_by_name("MenuPanel");
    Button* resume_button = static_cast<Button*>(pause_root->find_by_name("Resume"));
    if (menu_panel == nullptr || resume_button == nullptr) {
        WHALE_LOG_ERROR("facet", "pause asset is missing MenuPanel or Resume");
        ui_renderer.destroy();
        imgui.shutdown();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    HudHandles hud;
    std::unique_ptr<CanvasPanel> hud_canvas = build_hud(hud);
    std::unique_ptr<CanvasPanel> debug_canvas = build_debug(ui);
    debug_canvas->set_visibility(options.facet_debug ? Visibility::Visible
                                                     : Visibility::Collapsed);

    // First-launch store easter egg (see build_paywall). On the first launch the
    // modal covers everything and is not dismissible: you must pick a plan.
    StoreState store = load_store_state();
    PaywallHandles paywall;
    std::unique_ptr<CanvasPanel> paywall_canvas =
        build_paywall(store, paywall, [&paywall, &store]() {
            if (!save_store_state(StoreTier::Free)) {
                WHALE_LOG_ERROR("facet", "store: cannot write '{}'", store_marker_path().string());
            }
            store.tier = StoreTier::Free;
            store.remembered = true;
            if (paywall.overlay != nullptr) {
                paywall.overlay->set_visibility(Visibility::Collapsed);
            }
            if (paywall.toast != nullptr) {
                paywall.toast->set_text("You are on FREE ($0). ULTRA is on sale for $0.00, too!");
                paywall.toast->set_visibility(Visibility::Visible);
            }
            WHALE_LOG_INFO("facet", "store: FREE selected (nothing was locked anyway)");
        }, [&paywall, &store]() {
            if (!save_store_state(StoreTier::Ultra)) {
                WHALE_LOG_ERROR("facet", "store: cannot write '{}'", store_marker_path().string());
            }
            store.tier = StoreTier::Ultra;
            store.remembered = true;
            if (paywall.overlay != nullptr) {
                paywall.overlay->set_visibility(Visibility::Collapsed);
            }
            if (paywall.toast != nullptr) {
                paywall.toast->set_text("ULTRA (Lifetime) activated — thanks for your $0.00!");
                paywall.toast->set_visibility(Visibility::Visible);
            }
            WHALE_LOG_INFO("facet", "store: ULTRA (Lifetime) selected — charged $0.00 of $0.00001");
        });
    const bool show_store = options.force_paywall || !store.remembered;
    // The canvas stays visible so the toast can show after a choice or on a
    // relaunch; only the modal collapses.
    paywall_canvas->set_visibility(Visibility::Visible);
    if (paywall.overlay != nullptr) {
        paywall.overlay->set_visibility(show_store ? Visibility::Visible : Visibility::Collapsed);
    }
    if (paywall.toast != nullptr) {
        paywall.toast->set_visibility(show_store || !store.remembered ? Visibility::Collapsed
                                                                     : Visibility::Visible);
    }

    auto root = std::make_unique<Overlay>("FacetRoot");
    root->add_child(std::move(hud_canvas), filled_slot());
    root->add_child(std::move(pause_root), filled_slot());
    root->add_child(std::move(debug_canvas), filled_slot());
    root->add_child(std::move(paywall_canvas), filled_slot());
    ui.set_root(std::move(root));

    // Objective slide-in: the timeline is content, so the same authored motion
    // can be replayed without rebuilding the widget.
    auto objective_in = std::make_shared<Timeline>();
    objective_in->duration = 0.45f;
    AnimationTrack slide;
    slide.property = AnimProperty::TranslationX;
    slide.keys.push_back({0.0f, -36.0f, Easing::OutCubic});
    slide.keys.push_back({0.45f, 0.0f, Easing::OutCubic});
    objective_in->tracks.push_back(slide);
    AnimationTrack fade;
    fade.property = AnimProperty::Opacity;
    fade.keys.push_back({0.0f, 0.0f, Easing::OutCubic});
    fade.keys.push_back({0.45f, 1.0f, Easing::OutCubic});
    objective_in->tracks.push_back(fade);
    hud.objective->play_animation(objective_in, false, 1.0f);

    bool paused = options.facet_demo;
    bool quit = false;
    auto set_paused = [&](bool value) {
        if (paused == value) {
            return;
        }
        paused = value;
        Widget* pause_widget = menu_panel != nullptr ? menu_panel->parent() : nullptr;
        if (pause_widget != nullptr) {
            pause_widget->set_visibility(paused ? Visibility::Visible : Visibility::Collapsed);
        }
        if (paused) {
            if (menu_panel != nullptr && pause_in != nullptr) {
                menu_panel->play_animation(pause_in, false, 1.0f);
            }
            ui.set_focus(resume_button);
        } else {
            ui.set_focus(nullptr);
        }
    };
    if (menu_panel->parent() != nullptr) {
        menu_panel->parent()->set_visibility(paused ? Visibility::Visible : Visibility::Collapsed);
    }
    if (paused) {
        if (pause_in != nullptr) {
            menu_panel->play_animation(pause_in, false, 1.0f);
        }
        ui.set_focus(resume_button);
    }

    bool hint_flip = false;
    ui.set_action_handler([&](std::string_view action) {
        if (action == "resume") {
            set_paused(false);
        } else if (action == "controls") {
            hint_flip = !hint_flip;
            data.string("menu.hint").set(hint_flip
                                             ? "MOUSE: CLICK A CONTROL OR DRAG A SLIDER"
                                             : "UP/DOWN NAVIGATE   ENTER SELECT   ESC RESUME");
        } else if (action == "quit") {
            quit = true;
        }
    });

    const bool fixed = options.frames != 0;
    const bool interactive = !fixed && options.screenshot.empty();
    std::unique_ptr<rhi::Buffer> capture_buffer;
    bool capture_recorded = false;
    if (!options.screenshot.empty()) {
        const u64 size = static_cast<u64>(device.width()) * device.height() * 4u;
        capture_buffer = device.create_buffer(nullptr, size, rhi::BufferUsage::Staging);
        if (!capture_buffer) {
            WHALE_LOG_ERROR("facet", "failed to allocate the screenshot staging buffer");
            options.screenshot.clear();
        }
    }

    if (fixed) {
        // Deterministic capture values: the same frame must not depend on the
        // wall clock or on input focus.
        data.number("player.health").set(0.86f);
        data.number("player.ammo").set(0.25f);
        data.string("hud.score").set("12450");
        data.string("hud.ammo").set("24 / 96");
    }

    bool mouse_down = false;
    f32 score_accumulator = 0.0f;
    f32 debug_accumulator = 0.0f;
    f32 sim_time = 0.0f;
    u32 rendered_frames = 0;
    const auto start = std::chrono::steady_clock::now();

    while (!window.should_close() && !quit) {
        window.poll_events(nullptr, &imgui);
        if (window.should_close()) {
            break;
        }

        u32 width = 0;
        u32 height = 0;
        if (window.consume_resize(width, height)) {
            device.resize(width, height);
            ui.set_viewport(static_cast<f32>(device.width()), static_cast<f32>(device.height()));
        }
        if (window.minimized() && !window_desc.hidden) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        imgui.begin_frame();
        const ImGuiIO& io = ImGui::GetIO();
        const f32 dt = fixed ? (1.0f / 60.0f)
                             : std::clamp(io.DeltaTime, 1.0f / 240.0f, 1.0f / 15.0f);
        sim_time += dt;

        if (interactive) {
            const f32 dpi = ui.dpi_scale();
            const Vec2 pointer{io.MousePos.x * dpi, io.MousePos.y * dpi};
            ui.pointer_move(pointer);
            const bool down = io.MouseDown[0];
            if (down && !mouse_down) {
                ui.pointer_down(PointerButton::Left, pointer);
            } else if (!down && mouse_down) {
                ui.pointer_up(PointerButton::Left, pointer);
            }
            mouse_down = down;
            if (io.MouseWheel != 0.0f) {
                ui.pointer_wheel(io.MouseWheel, pointer);
            }

            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                set_paused(!paused);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F1)) {
                Widget* layer = ui.root() != nullptr ? ui.root()->find_by_name("DebugLayer")
                                                     : nullptr;
                if (layer != nullptr) {
                    layer->set_visibility(layer->visibility() == Visibility::Visible
                                              ? Visibility::Collapsed
                                              : Visibility::Visible);
                }
            }
            if (paused) {
                const auto send_key = [&ui](input::Key value) {
                    KeyEvent event;
                    event.key = value;
                    event.shift = ImGui::GetIO().KeyShift;
                    ui.key_down(event);
                };
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
                    send_key(input::Key::Up);
                } else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
                    send_key(input::Key::Down);
                } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                    send_key(input::Key::Left);
                } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                    send_key(input::Key::Right);
                } else if (ImGui::IsKeyPressed(ImGuiKey_Tab)) {
                    send_key(input::Key::Tab);
                } else if (ImGui::IsKeyPressed(ImGuiKey_Enter)) {
                    send_key(input::Key::Enter);
                } else if (ImGui::IsKeyPressed(ImGuiKey_Space)) {
                    send_key(input::Key::Space);
                }
            }
        }

        score_accumulator += dt;
        if (interactive && score_accumulator >= 1.0f) {
            score_accumulator = 0.0f;
            const f32 health = 0.55f + 0.30f * (0.5f + 0.5f * std::sin(sim_time * 0.7f));
            data.number("player.health").set(health);
            const f32 ammo = 0.15f + 0.65f * (0.5f + 0.5f * std::sin(sim_time * 0.5f + 1.1f));
            data.number("player.ammo").set(ammo);
            char score[32]{};
            std::snprintf(score, sizeof(score), "%d",
                          12450 + static_cast<int>(sim_time * 10.0f));
            data.string("hud.score").set(score);
            char ammo_text[32]{};
            std::snprintf(ammo_text, sizeof(ammo_text), "%d / 96",
                          4 + static_cast<int>(ammo * 20.0f));
            data.string("hud.ammo").set(ammo_text);
        }

        debug_accumulator += dt;
        if (debug_accumulator >= 0.25f) {
            debug_accumulator = 0.0f;
            usize widgets = 0;
            if (ui.root() != nullptr) {
                ui.root()->for_each([&widgets](const Widget&) { ++widgets; });
            }
            char stats[256]{};
            std::snprintf(stats, sizeof(stats),
                          "layout %llu  paint %llu  cmds %zu  widgets %zu  dpi %.2f  frame %u",
                          static_cast<unsigned long long>(ui.layout_generation()),
                          static_cast<unsigned long long>(ui.paint_generation()),
                          ui.draw_list().size(), widgets, static_cast<double>(ui.dpi_scale()),
                          rendered_frames);
            data.string("debug.stats").set(stats);
        }

        ui.update(dt);
        painter.paint(ui.draw_list(), ui.dpi_scale());
        imgui.end_frame();
        ImDrawData* draw_data = imgui.draw_data();

        if (!device.begin_frame()) {
            continue;
        }
        ui_renderer.render(device.command_list(), draw_data, device.width(), device.height());

        const bool final_frame = fixed && rendered_frames + 1 >= options.frames;
        if (final_frame && capture_buffer != nullptr) {
            capture_recorded =
                device.capture_texture(device.backbuffer(), *capture_buffer);
        }
        device.end_frame();
        ++rendered_frames;

        if (fixed && rendered_frames >= options.frames) {
            break;
        }
    }

    device.wait_idle();
    const f64 elapsed =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    WHALE_LOG_INFO("facet", "rendered {} frame(s) in {:.2f}s", rendered_frames, elapsed);

    int exit_code = 0;
    if (!options.screenshot.empty()) {
        if (capture_recorded && capture_buffer != nullptr) {
            const u64 size = static_cast<u64>(device.width()) * device.height() * 4u;
            std::vector<u8> pixels(static_cast<usize>(size));
            if (capture_buffer->read(pixels.data(), size)) {
                const golden::Image image = capture_to_image(
                    pixels, device.width(), device.height(), is_bgra(device.swapchain_format()));
                std::string write_error;
                if (golden::write_png(options.screenshot, image.width, image.height, image.rgba,
                                      false, &write_error)) {
                    WHALE_LOG_INFO("facet", "wrote screenshot '{}' ({}x{})", options.screenshot,
                                 image.width, image.height);
                } else {
                    WHALE_LOG_ERROR("facet", "failed to write '{}': {}", options.screenshot,
                                  write_error);
                    exit_code = 1;
                }
            } else {
                WHALE_LOG_ERROR("facet", "failed to read the captured frame");
                exit_code = 1;
            }
        } else {
            WHALE_LOG_ERROR("facet", "failed to capture the backbuffer");
            exit_code = 1;
        }
    }

    capture_buffer.reset();
    ui.set_root(nullptr);
    ui_renderer.destroy();
    imgui.shutdown();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return exit_code;
}
