#pragma once

#include "whale/core/Config.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace whale {

namespace detail {

// Counts allocations made by the convolution's realtime-owned buffers. Stateless and always
// equal, so it is a drop-in allocator for the vectors process() touches. The counter lets a
// portable test prove that process() does not allocate after prepare/set_impulse_response.
inline std::atomic<u64> g_audio_convolution_allocations{0};

template<typename T> struct CountingAllocator {
    using value_type = T;

    CountingAllocator() noexcept = default;
    template<typename U> CountingAllocator(const CountingAllocator<U>&) noexcept {}

    [[nodiscard]] T* allocate(std::size_t count) {
        g_audio_convolution_allocations.fetch_add(1, std::memory_order_relaxed);
        return std::allocator<T>{}.allocate(count);
    }
    void deallocate(T* pointer, std::size_t count) noexcept {
        std::allocator<T>{}.deallocate(pointer, count);
    }

    template<typename U> [[nodiscard]] bool operator==(const CountingAllocator<U>&) const noexcept {
        return true;
    }
    template<typename U> [[nodiscard]] bool operator!=(const CountingAllocator<U>&) const noexcept {
        return false;
    }
};

} // namespace detail

[[nodiscard]] inline u64 audio_convolution_allocation_count() noexcept {
    return detail::g_audio_convolution_allocations.load(std::memory_order_relaxed);
}
inline void reset_audio_convolution_allocation_count() noexcept {
    detail::g_audio_convolution_allocations.store(0, std::memory_order_relaxed);
}

// Short impulse responses use a direct FIR (zero latency). Longer responses use
// uniform partitioned overlap-save: the impulse response is split into blocks of
// kAudioConvolutionBlockFrames taps, every block is transformed once at upload
// time, and the input history is kept as a frequency-domain delay line.
//
// Processing is intentionally realtime-safe after prepare()/set_impulse_response:
// no allocation, lock, file I/O, or logging happens in process(). The
// partitioned path is overlap-save with an FFT size of 2 * block, so a block of
// input is only complete after block frames have arrived. Callers therefore
// observe kAudioConvolutionBlockFrames of latency on that path; direct-mode
// responses report zero latency. Dry/wet inserts should either use wet=1 or
// compensate for the reported latency.
//
// The impulse response is the authored asset, not a normalized preset: there is
// no implicit energy or peak normalization, so a unit delta response is exactly
// unity gain. Use the effect's gain control for level matching.
inline constexpr u32 kAudioConvolutionBlockFrames = 256;
inline constexpr u32 kAudioConvolutionDirectMaxFrames = kAudioConvolutionBlockFrames;
inline constexpr u32 kAudioConvolutionMaxIrFrames = 48000; // one second at 48 kHz
inline constexpr u32 kAudioConvolutionMaxChannels = 2;

class AudioConvolution {
public:
    AudioConvolution() = default;
    ~AudioConvolution() = default;

    AudioConvolution(const AudioConvolution&) = delete;
    AudioConvolution& operator=(const AudioConvolution&) = delete;
    AudioConvolution(AudioConvolution&&) noexcept = default;
    AudioConvolution& operator=(AudioConvolution&&) noexcept = default;

    // Main thread only. Sizes the FFT tables and clears all history. The IR is
    // kept as sample data, so a sample-rate change only re-prepares the tables.
    bool prepare(u32 sample_rate, u32 max_ir_frames = kAudioConvolutionMaxIrFrames);

    // Main thread only. `interleaved` is mono or stereo at the prepared rate.
    // Frames beyond kAudioConvolutionMaxIrFrames are rejected. Mono IRs are
    // applied to both input channels; a stereo IR convolves each channel with
    // its matching IR channel. A null, empty, too-long, or otherwise invalid
    // response clears the engine, which then renders silence (callers fall back
    // to dry); it never leaves a stale response active.
    bool set_impulse_response(const f32* interleaved, u32 frames, u32 channels);
    // Main thread only. Decodes a mono/stereo WAV from disk and installs it as
    // the response, resampling linearly if the file rate differs from the
    // prepared rate, and truncating to kAudioConvolutionMaxIrFrames. A failed
    // load clears the engine exactly like an invalid in-memory response.
    bool set_impulse_response_file(const std::string& path);

    // Main thread only. Returns the engine to the dry (silent) state.
    void clear_impulse_response() noexcept;
    // v2: release the partition/delay-line capacity retained by a previously
    // loaded IR while keeping the engine usable. Clears the IR first, then
    // shrink-to-fits every frequency-domain buffer. The FFT tables are small
    // and shared, so they stay. Safe to call repeatedly.
    void release_impulse_response_memory() noexcept;

    // Clears input history, output queues, and FFT delay lines. The IR stays.
    void reset() noexcept;

    // Audio thread. Processes one channel of mono input into mono output for an
    // arbitrary frame count. Every channel keeps an independent history, so
    // call with channel 0 and 1 for a stereo stream.
    void process(const f32* input, f32* output, u32 frames, u32 channel) noexcept;

    [[nodiscard]] bool ready() const noexcept { return ready_; }
    [[nodiscard]] bool prepared() const noexcept { return prepared_; }
    [[nodiscard]] u32 sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] u32 impulse_frames() const noexcept { return ir_frames_; }
    [[nodiscard]] u32 impulse_channels() const noexcept { return ir_channels_; }
    // Zero on the direct path, otherwise the number of partitioned blocks.
    [[nodiscard]] u32 partition_count() const noexcept { return partitions_; }
    [[nodiscard]] bool direct_mode() const noexcept { return direct_; }
    [[nodiscard]] u32 latency_frames() const noexcept { return latency_frames_; }
    // Sum of retained buffer capacities, for budget tests and diagnostics.
    [[nodiscard]] usize allocated_bytes() const noexcept;

private:
    using SampleVector = std::vector<f32, detail::CountingAllocator<f32>>;

    static constexpr u32 kBlock = kAudioConvolutionBlockFrames;
    static constexpr u32 kFftSize = kBlock * 2u;
    static constexpr u32 kBinCount = kBlock + 1u;

    void build_tables() noexcept;
    void rebuild_impulse() noexcept;
    void process_direct(const f32* input, f32* output, u32 frames, u32 channel) noexcept;
    void process_block(u32 channel) noexcept;
    void fft(f32* re, f32* im, bool inverse) const noexcept;

    u32 sample_rate_ = 48000;
    u32 max_ir_frames_ = kAudioConvolutionMaxIrFrames;
    u32 ir_frames_ = 0;
    u32 ir_channels_ = 0;
    u32 partitions_ = 0;
    u32 latency_frames_ = kAudioConvolutionBlockFrames;
    bool prepared_ = false;
    bool ready_ = false;
    bool direct_ = false;

    std::vector<f32> ir_; // interleaved copy of the authored IR

    // [channel][partition][bin]
    std::vector<f32> h_re_;
    std::vector<f32> h_im_;

    // [channel][partition][bin] circular frequency-domain delay line.
    SampleVector fdl_re_;
    SampleVector fdl_im_;
    std::array<u32, kAudioConvolutionMaxChannels> fdl_pos_{};
    std::array<SampleVector, kAudioConvolutionMaxChannels> previous_block_;
    std::array<SampleVector, kAudioConvolutionMaxChannels> pending_;
    std::array<u32, kAudioConvolutionMaxChannels> pending_count_{};
    std::array<SampleVector, kAudioConvolutionMaxChannels> output_queue_;
    std::array<u32, kAudioConvolutionMaxChannels> output_pos_{};
    std::array<u32, kAudioConvolutionMaxChannels> output_count_{};

    // Direct FIR history, [channel][tap]. Only used when direct_ is true.
    std::array<SampleVector, kAudioConvolutionMaxChannels> direct_history_;
    std::array<u32, kAudioConvolutionMaxChannels> direct_pos_{};

    std::vector<u32> bit_reverse_;
    std::vector<f32> twiddle_cos_;
    std::vector<f32> twiddle_sin_;

    // Scratch reused by every channel; process() is single-threaded.
    SampleVector fft_re_;
    SampleVector fft_im_;
    SampleVector acc_re_;
    SampleVector acc_im_;
};

} // namespace whale
