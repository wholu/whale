#include "whale/audio/graph/GraphRuntime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <utility>

namespace whale::sgraph {

GraphRuntime::GraphRuntime(u32 sample_rate, u32 max_block_frames, u32 max_voices)
    : sample_rate_(sample_rate),
      max_block_frames_(std::clamp(max_block_frames, 1u, kGraphMaxBlockFrames)),
      max_voices_(std::clamp(max_voices, 1u, kGraphMaxVoices)) {
    slots_.reserve(max_voices_);
    for (u32 index = 0; index < max_voices_; ++index) {
        slots_.push_back(std::make_unique<VoiceSlot>());
    }
    mix_buffer_.assign(static_cast<usize>(max_block_frames_) * kGraphChannels, 0.0f);
    voice_buffer_.assign(static_cast<usize>(max_block_frames_) * kGraphChannels, 0.0f);
}

GraphRuntime::~GraphRuntime() {
    collect();
    instances_.clear();
    programs_.clear();
    retired_programs_.clear();
    clear_gated_retired_programs();
}

bool GraphRuntime::add_program(const GraphAsset& asset, std::string* error) {
    GraphProgram compiled;
    if (!compile_graph(asset, sample_rate_, max_block_frames_, compiled, error)) {
        return false;
    }
    auto program = std::make_unique<GraphProgram>(std::move(compiled));
    for (auto& existing : programs_) {
        if (existing->name == program->name) {
            if (graph_program_retirement_enabled()) {
                // Explicit publication boundary. Count every live instance that
                // captured the outgoing program pointer BEFORE moving it out of
                // the live table, then swap in the new program. No builder /
                // previous-owner temporary of the outgoing program survives
                // this point; new voices will capture `program`.
                const GraphProgram* outgoing = existing.get();
                u32 captured = 0;
                for (const auto& entry : instances_) {
                    if (entry.second != nullptr && entry.second->program_ptr() == outgoing) {
                        ++captured;
                    }
                }
                graph_program_retirement_detail::note_retirement(captured);
                gated_retired_programs_.push_back(RetiredProgram{std::move(existing), captured});
                existing = std::move(program);
                if (captured == 0) {
                    // No voice can observe the old program, so reclaim it here
                    // on the game thread: repeated no-voice reloads never grow.
                    reclaim_retired_program_at(gated_retired_programs_.size() - 1);
                }
            } else {
                // Gate OFF: byte-identical historical push-only handoff.
                retired_programs_.push_back(std::move(existing));
                existing = std::move(program);
            }
            return true;
        }
    }
    if (programs_.size() >= kGraphMaxNodes) {
        if (error != nullptr) {
            *error = "too many graph programs";
        }
        return false;
    }
    programs_.push_back(std::move(program));
    return true;
}

bool GraphRuntime::reload_program(const GraphAsset& asset, std::string* error) {
    // Same path as add_program. An active instance keeps its captured program
    // pointer; with the retirement gate on it is retired with one ref per
    // capturing voice and reclaimed when the last one drains via collect().
    // With the gate off it stays alive in the push-only list until teardown.
    return add_program(asset, error);
}

const GraphProgram* GraphRuntime::find_program(std::string_view name) const noexcept {
    for (const auto& program : programs_) {
        if (program != nullptr && program->name == name) {
            return program.get();
        }
    }
    return nullptr;
}

void GraphRuntime::set_sample(std::string uri, const AudioClip* clip) {
    samples_.set(std::move(uri), clip);
}

GraphVoiceHandle GraphRuntime::play(std::string_view program_name, u64 seed) {
    const GraphProgram* program = find_program(program_name);
    if (program == nullptr) {
        return {};
    }
    VoiceSlot* slot = nullptr;
    u32 slot_index = kGraphInvalidIndex;
    for (u32 index = 0; index < max_voices_; ++index) {
        u8 expected = 0;
        if (slots_[index]->state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel,
                                                         std::memory_order_relaxed)) {
            slot = slots_[index].get();
            slot_index = index;
            break;
        }
    }
    if (slot == nullptr) {
        return {};
    }

    auto instance = std::make_unique<GraphInstance>(*program, max_block_frames_, samples_, seed);
    GraphInstance* raw = instance.get();
    instances_.emplace(raw, std::move(instance));

    u32 generation = slot->generation.load(std::memory_order_relaxed) + 1u;
    if (generation == 0) {
        generation = 1;
    }
    slot->instance.store(raw, std::memory_order_release);
    slot->generation.store(generation, std::memory_order_release);
    slot->order = next_order_++;

    Command command;
    command.type = CommandType::Play;
    command.slot = slot_index;
    command.generation = generation;
    command.instance = raw;
    if (!commands_.push(command)) {
        slot->instance.store(nullptr, std::memory_order_release);
        slot->state.store(0, std::memory_order_release);
        instances_.erase(raw);
        return {};
    }
    return GraphVoiceHandle{slot_index, generation};
}

void GraphRuntime::stop(GraphVoiceHandle voice) {
    if (!voice.valid() || voice.slot >= max_voices_) {
        return;
    }
    VoiceSlot& slot = *slots_[voice.slot];
    if (slot.generation.load(std::memory_order_acquire) != voice.generation) {
        return;
    }
    Command command;
    command.type = CommandType::Stop;
    command.slot = voice.slot;
    command.generation = voice.generation;
    command.instance = nullptr;
    (void)commands_.push(command);
}

bool GraphRuntime::set_parameter(GraphVoiceHandle voice, std::string_view name, f32 value) noexcept {
    if (!voice.valid() || voice.slot >= max_voices_) {
        return false;
    }
    VoiceSlot& slot = *slots_[voice.slot];
    if (slot.generation.load(std::memory_order_acquire) != voice.generation) {
        return false;
    }
    GraphInstance* instance = slot.instance.load(std::memory_order_acquire);
    return instance != nullptr && instance->set_parameter(name, value);
}

bool GraphRuntime::set_parameter(GraphVoiceHandle voice, u32 index, f32 value) noexcept {
    if (!voice.valid() || voice.slot >= max_voices_) {
        return false;
    }
    VoiceSlot& slot = *slots_[voice.slot];
    if (slot.generation.load(std::memory_order_acquire) != voice.generation) {
        return false;
    }
    GraphInstance* instance = slot.instance.load(std::memory_order_acquire);
    return instance != nullptr && instance->set_parameter(index, value);
}

f32 GraphRuntime::parameter(GraphVoiceHandle voice, std::string_view name) const noexcept {
    if (!voice.valid() || voice.slot >= max_voices_) {
        return 0.0f;
    }
    const VoiceSlot& slot = *slots_[voice.slot];
    if (slot.generation.load(std::memory_order_acquire) != voice.generation) {
        return 0.0f;
    }
    GraphInstance* instance = slot.instance.load(std::memory_order_acquire);
    return instance != nullptr ? instance->parameter(name) : 0.0f;
}

void GraphRuntime::drain_commands() noexcept {
    Command command;
    while (commands_.pop(command)) {
        if (command.slot >= max_voices_) {
            continue;
        }
        VoiceSlot& slot = *slots_[command.slot];
        if (command.type == CommandType::Play) {
            slot.instance.store(command.instance, std::memory_order_release);
            slot.generation.store(command.generation, std::memory_order_release);
            slot.state.store(2, std::memory_order_release);
        } else {
            GraphInstance* retired = slot.instance.exchange(nullptr, std::memory_order_acq_rel);
            slot.state.store(0, std::memory_order_release);
            if (retired != nullptr) {
                retire_instance(retired);
            }
        }
    }
}

void GraphRuntime::retire_instance(GraphInstance* instance) noexcept {
    if (instance == nullptr) {
        return;
    }
    // Audio thread: only enqueue. The captured reference is released later, on
    // the game thread, by collect() - never here (no free/alloc/lock in process).
    (void)retired_ring_.push(instance);
}

void GraphRuntime::release_retired_program_ref(const GraphProgram* program) noexcept {
    if (program == nullptr) {
        return;
    }
    for (usize index = 0; index < gated_retired_programs_.size(); ++index) {
        RetiredProgram& retired = gated_retired_programs_[index];
        if (retired.program.get() != program) {
            continue;
        }
        if (retired.refs != 0) {
            --retired.refs;
            graph_program_retirement_detail::note_release();
        }
        if (retired.refs == 0) {
            reclaim_retired_program_at(index);
        }
        return;
    }
}

void GraphRuntime::reclaim_retired_program_at(usize index) noexcept {
    gated_retired_programs_.erase(gated_retired_programs_.begin() + static_cast<isize>(index));
    graph_program_retirement_detail::note_reclaim();
}

void GraphRuntime::clear_gated_retired_programs() noexcept {
    if (gated_retired_programs_.empty()) {
        return;
    }
    u64 remaining_refs = 0;
    for (const RetiredProgram& retired : gated_retired_programs_) {
        remaining_refs += retired.refs;
    }
    if (remaining_refs != 0) {
        graph_program_retirement_detail::old_program_refs_counter().fetch_sub(
            remaining_refs, std::memory_order_relaxed);
        graph_program_retirement_detail::releases_counter().fetch_add(remaining_refs,
                                                                      std::memory_order_relaxed);
    }
    graph_program_retirement_detail::retired_programs_counter().fetch_sub(
        static_cast<u64>(gated_retired_programs_.size()), std::memory_order_relaxed);
    gated_retired_programs_.clear();
}

void GraphRuntime::process(f32* interleaved, u32 frames) noexcept {
    if (interleaved == nullptr && frames > 0) {
        return;
    }
    if (frames == 0) {
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    drain_commands();

    u32 offset = 0;
    f32 block_peak = 0.0f;
    while (offset < frames) {
        const u32 block = std::min(frames - offset, max_block_frames_);
        const usize sample_count = static_cast<usize>(block) * kGraphChannels;
        std::fill(mix_buffer_.begin(), mix_buffer_.begin() + static_cast<isize>(sample_count), 0.0f);

        for (u32 index = 0; index < max_voices_; ++index) {
            VoiceSlot& slot = *slots_[index];
            if (slot.state.load(std::memory_order_acquire) != 2) {
                continue;
            }
            GraphInstance* instance = slot.instance.load(std::memory_order_acquire);
            if (instance == nullptr) {
                continue;
            }
            instance->render(voice_buffer_.data(), block);
            for (usize sample = 0; sample < sample_count; ++sample) {
                mix_buffer_[sample] += voice_buffer_[sample];
            }
        }

        f32* destination = interleaved + static_cast<usize>(offset) * kGraphChannels;
        for (usize sample = 0; sample < sample_count; ++sample) {
            const f32 value = graph_clamp_finite(graph_sanitize(mix_buffer_[sample]), -1.0f, 1.0f);
            destination[sample] = value;
            block_peak = std::max(block_peak, std::fabs(value));
        }
        offset += block;
    }

    const auto end = std::chrono::steady_clock::now();
    const f32 elapsed_ms =
        static_cast<f32>(std::chrono::duration<double, std::milli>(end - start).count());
    last_block_ms_.store(elapsed_ms, std::memory_order_relaxed);
    f32 peak_ms = peak_block_ms_.load(std::memory_order_relaxed);
    if (elapsed_ms > peak_ms) {
        peak_block_ms_.store(elapsed_ms, std::memory_order_relaxed);
    }
    last_peak_.store(block_peak, std::memory_order_relaxed);
    if (block_peak > peak_.load(std::memory_order_relaxed)) {
        peak_.store(block_peak, std::memory_order_relaxed);
    }
    blocks_.fetch_add(1, std::memory_order_relaxed);
}

void GraphRuntime::collect() {
    GraphInstance* instance = nullptr;
    while (retired_ring_.pop(instance)) {
        if (instance != nullptr && !gated_retired_programs_.empty()) {
            // Exactly one captured reference per drained voice, released on the
            // game thread. The last release reclaims the retired program and
            // drops the retired count. With the gate off this list is empty,
            // so the historical behavior is untouched.
            release_retired_program_ref(instance->program_ptr());
        }
        instances_.erase(instance);
    }
}

u32 GraphRuntime::active_voices() const noexcept {
    u32 active = 0;
    for (const auto& slot : slots_) {
        if (slot->state.load(std::memory_order_acquire) != 0) {
            ++active;
        }
    }
    return active;
}

GraphRuntimeStats GraphRuntime::stats() const noexcept {
    GraphRuntimeStats result;
    result.logical_voices = max_voices_;
    result.active_voices = active_voices();
    result.retired_instances = static_cast<u32>(retired_ring_.size());
    result.blocks = blocks_.load(std::memory_order_relaxed);
    result.last_block_ms = last_block_ms_.load(std::memory_order_relaxed);
    result.peak_block_ms = peak_block_ms_.load(std::memory_order_relaxed);
    result.last_peak = last_peak_.load(std::memory_order_relaxed);
    result.peak = peak_.load(std::memory_order_relaxed);
    return result;
}

} // namespace whale::sgraph
