#include "whale/input/ActionMap.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

namespace whale::input {
namespace {

constexpr usize kMaxNameLength = 1024;
constexpr usize kMaxBindingsPerAction = 256;
constexpr usize kMaxChordParts = 32;
constexpr usize kMaxActions = 4096;

void write_u8(std::vector<u8>& output, u8 value) {
    output.push_back(value);
}

void write_u16(std::vector<u8>& output, u16 value) {
    output.push_back(static_cast<u8>(value & 0xFFu));
    output.push_back(static_cast<u8>((value >> 8) & 0xFFu));
}

void write_u32(std::vector<u8>& output, u32 value) {
    for (u32 shift = 0; shift < 32; shift += 8) {
        output.push_back(static_cast<u8>((value >> shift) & 0xFFu));
    }
}

void write_f32(std::vector<u8>& output, f32 value) {
    write_u32(output, std::bit_cast<u32>(value));
}

void write_string(std::vector<u8>& output, std::string_view value) {
    write_u16(output, static_cast<u16>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

struct Reader {
    std::span<const u8> data;
    usize offset = 0;
    bool ok = true;
    std::string* error = nullptr;

    [[nodiscard]] usize remaining() const noexcept {
        return offset <= data.size() ? data.size() - offset : 0;
    }

    bool fail(const char* message) {
        ok = false;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }

    [[nodiscard]] bool read_u8(u8& value) {
        if (remaining() < 1) {
            return fail("truncated u8");
        }
        value = data[offset++];
        return true;
    }

    [[nodiscard]] bool read_u16(u16& value) {
        if (remaining() < 2) {
            return fail("truncated u16");
        }
        value = static_cast<u16>(data[offset]) | static_cast<u16>(static_cast<u16>(data[offset + 1]) << 8);
        offset += 2;
        return true;
    }

    [[nodiscard]] bool read_u32(u32& value) {
        if (remaining() < 4) {
            return fail("truncated u32");
        }
        value = static_cast<u32>(data[offset]) | (static_cast<u32>(data[offset + 1]) << 8) |
                (static_cast<u32>(data[offset + 2]) << 16) | (static_cast<u32>(data[offset + 3]) << 24);
        offset += 4;
        return true;
    }

    [[nodiscard]] bool read_f32(f32& value) {
        u32 bits = 0;
        if (!read_u32(bits)) {
            return false;
        }
        value = std::bit_cast<f32>(bits);
        if (!std::isfinite(value)) {
            return fail("non-finite float");
        }
        return true;
    }

    [[nodiscard]] bool read_string(std::string& value, const char* label) {
        u16 length = 0;
        if (!read_u16(length)) {
            return false;
        }
        if (length > kMaxNameLength) {
            return fail(label);
        }
        if (remaining() < length) {
            return fail("truncated string");
        }
        value.assign(reinterpret_cast<const char*>(data.data() + offset), length);
        offset += length;
        return true;
    }
};

bool read_source(Reader& reader, InputSource& source, u8* modifiers_out = nullptr) {
    u8 kind = 0;
    u16 code = 0;
    u8 axis = 0;
    u8 modifiers = 0;
    if (!reader.read_u8(kind) || !reader.read_u16(code) || !reader.read_f32(source.scale) ||
        !reader.read_u8(axis) || !reader.read_u8(modifiers)) {
        return false;
    }
    if (modifiers_out != nullptr) {
        *modifiers_out = modifiers;
    }
    if (kind > static_cast<u8>(SourceKind::GamepadAxis)) {
        return reader.fail("invalid source kind");
    }
    source.kind = static_cast<SourceKind>(kind);
    source.code = code;
    source.axis = axis;
    if (axis > 1) {
        return reader.fail("invalid source axis");
    }
    switch (source.kind) {
    case SourceKind::Key:
        if (code == 0 || code >= static_cast<u16>(Key::Count)) {
            return reader.fail("invalid key code");
        }
        break;
    case SourceKind::MouseButton:
        if (code >= static_cast<u16>(MouseButton::Count)) {
            return reader.fail("invalid mouse button code");
        }
        break;
    case SourceKind::GamepadButton:
        if (code >= static_cast<u16>(GamepadButton::Count)) {
            return reader.fail("invalid gamepad button code");
        }
        break;
    case SourceKind::GamepadAxis:
        if (code >= static_cast<u16>(GamepadAxis::Count)) {
            return reader.fail("invalid gamepad axis code");
        }
        break;
    case SourceKind::MouseX:
    case SourceKind::MouseY:
    case SourceKind::MouseWheel:
    case SourceKind::None:
        break;
    }
    return true;
}

} // namespace

ActionMap::ActionMap() = default;

void ActionMap::sync_observed_shape() const noexcept {
    if (observed_shape_.size() != actions_.size()) {
        return; // out-of-map direct vector edits are out of scope
    }
    for (usize index = 0; index < actions_.size(); ++index) {
        observed_shape_[index] = {actions_[index].bindings.size(), actions_[index].chords.size()};
    }
    observed_gate_epoch_ = gate_epoch_.load(std::memory_order_relaxed);
}

void ActionMap::reconcile_direct_edits() const noexcept {
    if (bulk_edit_) {
        return;
    }
    const u64 epoch = gate_epoch_.load(std::memory_order_relaxed);
    if (observed_gate_epoch_ != epoch) {
        // The switch was toggled since this map was last observed: edits made
        // while it was off are legacy edits, not pending dirty marks.
        sync_observed_shape();
        return;
    }
    if (observed_shape_.size() != actions_.size()) {
        return;
    }
    for (usize index = 0; index < actions_.size(); ++index) {
        const usize bindings = actions_[index].bindings.size();
        const usize chords = actions_[index].chords.size();
        const std::pair<usize, usize> previous = observed_shape_[index];
        const usize added = (bindings > previous.first ? bindings - previous.first : 0u) +
                            (chords > previous.second ? chords - previous.second : 0u);
        // bind*/bind_chord add one entry at a time; a direct handle-side clear
        // (or erase) is one bulk change, not one event per removed entry.
        const bool bulk_removal = bindings < previous.first || chords < previous.second;
        const usize events = added + (bulk_removal ? 1u : 0u);
        for (usize edit = 0; edit < events; ++edit) {
            ++revision_; // dirty mark, then one event per real mutation
            ++dirty_events_;
            if (dirty_observer_ != nullptr) {
                dirty_observer_(actions_[index].name, revision_);
            }
        }
    }
    sync_observed_shape();
}

void ActionMap::mark_edited(std::string_view action) noexcept {
    if (!rebind_tracking_enabled()) {
        bump_revision(); // gate-off path is byte-identical
        return;
    }
    reconcile_direct_edits();
    if (bulk_edit_) {
        return; // install_defaults coalesces all of its edits into one bump
    }
    bump_revision();
    ++dirty_events_;
    if (dirty_observer_ != nullptr) {
        dirty_observer_(action, revision_);
    }
}

void ActionMap::mark_no_op() noexcept {
    if (!rebind_tracking_enabled()) {
        return;
    }
    reconcile_direct_edits();
    ++no_op_silences_;
}

ActionDef* ActionMap::add_action(std::string_view name, ActionKind kind) {
    if (ActionDef* existing = find(name)) {
        mark_no_op();
        return existing;
    }
    mark_edited(name);
    ActionDef definition;
    definition.name = std::string(name);
    definition.kind = kind;
    actions_.push_back(std::move(definition));
    observed_shape_.push_back({0u, 0u});
    sync_observed_shape();
    return &actions_.back();
}

bool ActionMap::remove_action(std::string_view name) {
    const auto iterator = std::find_if(actions_.begin(), actions_.end(),
                                       [name](const ActionDef& action) { return action.name == name; });
    if (iterator == actions_.end()) {
        mark_no_op();
        return false;
    }
    const usize index = static_cast<usize>(iterator - actions_.begin());
    mark_edited(name);
    actions_.erase(iterator);
    if (index < observed_shape_.size()) {
        observed_shape_.erase(observed_shape_.begin() + static_cast<isize>(index));
    }
    sync_observed_shape();
    return true;
}

void ActionMap::clear() {
    mark_edited("clear");
    actions_.clear();
    observed_shape_.clear();
    sync_observed_shape();
}

ActionDef* ActionMap::find(std::string_view name) {
    for (ActionDef& action : actions_) {
        if (action.name == name) {
            return &action;
        }
    }
    return nullptr;
}

const ActionDef* ActionMap::find(std::string_view name) const {
    for (const ActionDef& action : actions_) {
        if (action.name == name) {
            return &action;
        }
    }
    return nullptr;
}

usize ActionMap::index_of(std::string_view name) const {
    for (usize index = 0; index < actions_.size(); ++index) {
        if (actions_[index].name == name) {
            return index;
        }
    }
    return static_cast<usize>(-1);
}

bool ActionMap::set_binding(std::string_view action_name, usize index, InputSource source,
                            Modifiers modifiers) {
    ActionDef* action = find(action_name);
    if (action == nullptr || index >= action->bindings.size() || !source.valid()) {
        mark_no_op();
        return false;
    }
    const ActionBinding& previous = action->bindings[index];
    if (rebind_tracking_enabled() && previous.source == source && previous.modifiers == modifiers) {
        mark_no_op(); // identical remap: no dirty mark, no rebuild, no warning
        return true;
    }
    mark_edited(action_name);
    action->bindings[index] = ActionBinding{source, modifiers};
    sync_observed_shape();
    return true;
}

bool ActionMap::add_binding(std::string_view action_name, InputSource source, Modifiers modifiers) {
    ActionDef* action = find(action_name);
    if (action == nullptr || !source.valid()) {
        mark_no_op();
        return false;
    }
    mark_edited(action_name);
    action->bindings.push_back(ActionBinding{source, modifiers});
    sync_observed_shape();
    return true;
}

bool ActionMap::remove_binding(std::string_view action_name, usize index) {
    ActionDef* action = find(action_name);
    if (action == nullptr || index >= action->bindings.size()) {
        mark_no_op();
        return false;
    }
    mark_edited(action_name);
    action->bindings.erase(action->bindings.begin() + static_cast<isize>(index));
    sync_observed_shape();
    return true;
}

bool ActionMap::clear_bindings(std::string_view action_name) {
    ActionDef* action = find(action_name);
    if (action == nullptr) {
        mark_no_op();
        return false;
    }
    if (rebind_tracking_enabled() && action->bindings.empty() && action->chords.empty()) {
        mark_no_op(); // empty clear is silent
        return true;
    }
    mark_edited(action_name);
    action->bindings.clear();
    action->chords.clear();
    sync_observed_shape();
    return true;
}

bool ActionMap::swap_bindings(std::string_view action_name, usize first, usize second) {
    ActionDef* action = find(action_name);
    if (action == nullptr || first >= action->bindings.size() || second >= action->bindings.size()) {
        mark_no_op();
        return false;
    }
    if (rebind_tracking_enabled() && first == second) {
        mark_no_op();
        return true;
    }
    mark_edited(action_name);
    std::swap(action->bindings[first], action->bindings[second]);
    sync_observed_shape();
    return true;
}

void ActionMap::install_defaults() {
    // Under the gate the whole install is one bulk edit: a clear plus many
    // add_action/bind* calls must not produce a bump per entry. Legacy keeps
    // the existing clear + per-add + final bump sequence unchanged.
    const bool bulk = rebind_tracking_enabled();
    if (bulk) {
        bulk_edit_ = true;
    }
    clear();

    const auto key_axis = [](Key key, u8 component, f32 scale) {
        InputSource source = InputSource::key(key, scale);
        source.axis = component;
        return source;
    };

    auto* move = add_action("Move", ActionKind::Axis2D);
    move->deadzone = AxisDeadzone{0.15f, 0.95f, false};
    move->normalize = true;
    move->bind(key_axis(Key::W, 1, 1.0f));
    move->bind(key_axis(Key::S, 1, -1.0f));
    move->bind(key_axis(Key::D, 0, 1.0f));
    move->bind(key_axis(Key::A, 0, -1.0f));
    move->bind(key_axis(Key::Up, 1, 1.0f));
    move->bind(key_axis(Key::Down, 1, -1.0f));
    move->bind(key_axis(Key::Right, 0, 1.0f));
    move->bind(key_axis(Key::Left, 0, -1.0f));
    move->bind_axis(GamepadAxis::LeftX, 0, 1.0f);
    move->bind_axis(GamepadAxis::LeftY, 1, 1.0f);
    {
        InputSource up = InputSource::gamepad_button(GamepadButton::DpadUp);
        up.axis = 1;
        move->bind(up);
        InputSource down = InputSource::gamepad_button(GamepadButton::DpadDown);
        down.axis = 1;
        down.scale = -1.0f;
        move->bind(down);
        InputSource right = InputSource::gamepad_button(GamepadButton::DpadRight);
        right.axis = 0;
        move->bind(right);
        InputSource left = InputSource::gamepad_button(GamepadButton::DpadLeft);
        left.axis = 0;
        left.scale = -1.0f;
        move->bind(left);
    }

    auto* look = add_action("Look", ActionKind::Axis2D);
    look->deadzone = AxisDeadzone{0.12f, 0.95f, false};
    look->deadzone_enabled = false;
    look->normalize = false;
    {
        InputSource x = InputSource::mouse_x(0.08f);
        InputSource y = InputSource::mouse_y(0.08f);
        look->bind(x);
        look->bind(y);
    }
    look->bind_axis(GamepadAxis::RightX, 0, 1.0f);
    look->bind_axis(GamepadAxis::RightY, 1, 1.0f);

    add_action("Jump")->bind_key(Key::Space).bind_gamepad(GamepadButton::South);
    add_action("Sprint")
        ->bind_key(Key::LeftShift)
        .bind_key(Key::RightShift)
        .bind_gamepad(GamepadButton::LeftShoulder);
    add_action("Fire")
        ->bind(InputSource::mouse_button(MouseButton::Left))
        .bind(InputSource::gamepad_axis(GamepadAxis::RightTrigger));
    add_action("AltFire")
        ->bind(InputSource::mouse_button(MouseButton::Right))
        .bind(InputSource::gamepad_axis(GamepadAxis::LeftTrigger));
    add_action("Interact")->bind_key(Key::E).bind_gamepad(GamepadButton::West);
    add_action("Pause")->bind_key(Key::Escape).bind_gamepad(GamepadButton::Start);
    add_action("Submit")->bind_key(Key::Enter).bind_gamepad(GamepadButton::South);
    add_action("Cancel")->bind_key(Key::Escape).bind_gamepad(GamepadButton::East);

    // A chord example: Ctrl+Shift+S. Chords are explicit so they do not
    // collide with a plain S binding.
    auto* screenshot = add_action("Screenshot");
    screenshot->bind_chord({InputSource::key(Key::S)},
                           modifier_mask(ModifierCtrl) | modifier_mask(ModifierShift));

    if (bulk) {
        bulk_edit_ = false;
        sync_observed_shape();
        mark_edited("install_defaults"); // one dirty event, one revision bump
    } else {
        bump_revision();
    }
}

bool ActionMap::serialize(std::vector<u8>& output) const {
    if (actions_.size() > kMaxActions) {
        return false;
    }
    for (const ActionDef& action : actions_) {
        if (action.name.empty() || action.name.size() > kMaxNameLength ||
            action.bindings.size() > kMaxBindingsPerAction || action.chords.size() > kMaxBindingsPerAction ||
            !std::isfinite(action.press_threshold) || !std::isfinite(action.deadzone.inner) ||
            !std::isfinite(action.deadzone.outer) || !std::isfinite(action.smoothing_tau) ||
            !std::isfinite(action.repeat.initial_delay) || !std::isfinite(action.repeat.interval)) {
            return false;
        }
        for (const ActionBinding& binding : action.bindings) {
            if (!std::isfinite(binding.source.scale) || !binding.source.valid()) {
                return false;
            }
        }
        for (const ChordBinding& chord : action.chords) {
            if (chord.parts.empty() || chord.parts.size() > kMaxChordParts || !std::isfinite(chord.scale)) {
                return false;
            }
            for (const InputSource& part : chord.parts) {
                if (!std::isfinite(part.scale) || !part.valid()) {
                    return false;
                }
            }
        }
    }

    output.clear();
    write_u32(output, kMagic);
    write_u16(output, kVersion);
    write_u16(output, static_cast<u16>(actions_.size()));

    for (const ActionDef& action : actions_) {
        write_string(output, action.name);
        write_u8(output, static_cast<u8>(action.kind));
        write_f32(output, action.press_threshold);
        write_f32(output, action.deadzone.inner);
        write_f32(output, action.deadzone.outer);
        u8 flags = 0;
        if (action.deadzone.per_axis) {
            flags |= 1u << 0;
        }
        if (action.normalize) {
            flags |= 1u << 1;
        }
        if (action.repeat.enabled) {
            flags |= 1u << 2;
        }
        if (action.deadzone_enabled) {
            flags |= 1u << 3;
        }
        write_u8(output, flags);
        write_f32(output, action.smoothing_tau);
        write_f32(output, action.repeat.initial_delay);
        write_f32(output, action.repeat.interval);

        write_u16(output, static_cast<u16>(action.bindings.size()));
        for (const ActionBinding& binding : action.bindings) {
            write_u8(output, static_cast<u8>(binding.source.kind));
            write_u16(output, binding.source.code);
            write_f32(output, binding.source.scale);
            write_u8(output, binding.source.axis);
            write_u8(output, binding.modifiers);
        }

        write_u16(output, static_cast<u16>(action.chords.size()));
        for (const ChordBinding& chord : action.chords) {
            write_u8(output, chord.modifiers);
            write_u8(output, chord.axis);
            write_f32(output, chord.scale);
            write_u16(output, static_cast<u16>(chord.parts.size()));
            for (const InputSource& part : chord.parts) {
                write_u8(output, static_cast<u8>(part.kind));
                write_u16(output, part.code);
                write_f32(output, part.scale);
                write_u8(output, part.axis);
                write_u8(output, 0);
            }
        }
    }
    return true;
}

bool ActionMap::deserialize(std::span<const u8> data, std::string* error) {
    Reader reader{data, 0, true, error};
    u32 magic = 0;
    u16 version = 0;
    u16 count = 0;
    if (!reader.read_u32(magic) || !reader.read_u16(version) || !reader.read_u16(count)) {
        return false;
    }
    if (magic != kMagic) {
        return reader.fail("bad magic");
    }
    if (version != kVersion) {
        return reader.fail("unsupported version");
    }
    if (count > kMaxActions) {
        return reader.fail("too many actions");
    }

    std::vector<ActionDef> parsed;
    parsed.reserve(count);
    for (u16 action_index = 0; action_index < count; ++action_index) {
        ActionDef action;
        if (!reader.read_string(action.name, "invalid action name") || action.name.empty()) {
            return false;
        }
        u8 kind = 0;
        u8 flags = 0;
        if (!reader.read_u8(kind)) {
            return false;
        }
        if (kind > static_cast<u8>(ActionKind::Axis2D)) {
            return reader.fail("invalid action kind");
        }
        action.kind = static_cast<ActionKind>(kind);
        if (!reader.read_f32(action.press_threshold) || !reader.read_f32(action.deadzone.inner) ||
            !reader.read_f32(action.deadzone.outer) || !reader.read_u8(flags) ||
            !reader.read_f32(action.smoothing_tau) || !reader.read_f32(action.repeat.initial_delay) ||
            !reader.read_f32(action.repeat.interval)) {
            return false;
        }
        action.deadzone.per_axis = (flags & (1u << 0)) != 0;
        action.normalize = (flags & (1u << 1)) != 0;
        action.repeat.enabled = (flags & (1u << 2)) != 0;
        action.deadzone_enabled = (flags & (1u << 3)) != 0;
        if (action.press_threshold < 0.0f || action.press_threshold > 1.0f || action.deadzone.inner < 0.0f ||
            action.deadzone.outer < 0.0f || action.smoothing_tau < 0.0f ||
            action.repeat.initial_delay < 0.0f || action.repeat.interval < 0.0f) {
            return reader.fail("invalid action parameters");
        }

        u16 binding_count = 0;
        if (!reader.read_u16(binding_count) || binding_count > kMaxBindingsPerAction) {
            return reader.fail("invalid binding count");
        }
        action.bindings.reserve(binding_count);
        for (u16 binding_index = 0; binding_index < binding_count; ++binding_index) {
            InputSource source;
            u8 modifiers = 0;
            if (!read_source(reader, source, &modifiers)) {
                return false;
            }
            if (source.kind == SourceKind::None) {
                return reader.fail("empty binding source");
            }
            action.bindings.push_back(ActionBinding{source, modifiers});
        }

        u16 chord_count = 0;
        if (!reader.read_u16(chord_count) || chord_count > kMaxBindingsPerAction) {
            return reader.fail("invalid chord count");
        }
        action.chords.reserve(chord_count);
        for (u16 chord_index = 0; chord_index < chord_count; ++chord_index) {
            ChordBinding chord;
            u16 part_count = 0;
            if (!reader.read_u8(chord.modifiers) || !reader.read_u8(chord.axis) ||
                !reader.read_f32(chord.scale) || !reader.read_u16(part_count)) {
                return false;
            }
            if (chord.axis > 1 || part_count == 0 || part_count > kMaxChordParts) {
                return reader.fail("invalid chord");
            }
            chord.parts.reserve(part_count);
            for (u16 part_index = 0; part_index < part_count; ++part_index) {
                InputSource part;
                if (!read_source(reader, part)) {
                    return false;
                }
                if (part.kind == SourceKind::None) {
                    return reader.fail("empty chord part");
                }
                chord.parts.push_back(part);
            }
            action.chords.push_back(std::move(chord));
        }
        parsed.push_back(std::move(action));
    }

    if (reader.remaining() != 0) {
        return reader.fail("trailing bytes");
    }

    mark_edited("deserialize");
    actions_ = std::move(parsed);
    observed_shape_.assign(actions_.size(), std::pair<usize, usize>{0u, 0u});
    sync_observed_shape();
    return true;
}

bool ActionMap::save_to_file(const std::string& path, std::string* error) const {
    std::vector<u8> data;
    if (!serialize(data)) {
        if (error != nullptr) {
            *error = "binding data exceeds serialization limits";
        }
        return false;
    }
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        if (error != nullptr) {
            *error = "failed to open file for writing";
        }
        return false;
    }
    stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!stream) {
        if (error != nullptr) {
            *error = "failed to write bindings";
        }
        return false;
    }
    return true;
}

bool ActionMap::load_from_file(const std::string& path, std::string* error) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        if (error != nullptr) {
            *error = "failed to open bindings file";
        }
        return false;
    }
    const std::streampos end = stream.tellg();
    if (end < 0) {
        if (error != nullptr) {
            *error = "failed to query bindings size";
        }
        return false;
    }
    std::vector<u8> data(static_cast<usize>(end));
    stream.seekg(0, std::ios::beg);
    if (!data.empty()) {
        stream.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!stream) {
            if (error != nullptr) {
                *error = "failed to read bindings";
            }
            return false;
        }
    }
    return deserialize(data, error);
}

} // namespace whale::input
