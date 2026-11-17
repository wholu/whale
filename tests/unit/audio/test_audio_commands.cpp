#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioCommand.h"
#include "whale/audio/AudioEvents.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/SpscRing.h"
#include "test_framework.h"

#include <atomic>
#include <thread>
#include <vector>

using namespace whale;

TEST_CASE(audio_spsc_ring_order_and_wrap) {
    SpscRing<u32, 8> ring;
    CHECK(ring.empty());
    CHECK(ring.capacity() == 8);

    for (u32 value = 0; value < 8; ++value) {
        CHECK(ring.push(value));
    }
    CHECK(ring.full());
    CHECK(!ring.push(99));

    for (u32 value = 0; value < 8; ++value) {
        u32 popped = 0;
        CHECK(ring.pop(popped));
        CHECK(popped == value);
    }
    CHECK(ring.empty());

    for (u32 round = 0; round < 100; ++round) {
        for (u32 value = 0; value < 5; ++value) {
            CHECK(ring.push(round * 10u + value));
        }
        for (u32 value = 0; value < 5; ++value) {
            u32 popped = 0;
            CHECK(ring.pop(popped));
            CHECK(popped == round * 10u + value);
        }
    }
}

TEST_CASE(audio_spsc_ring_threads) {
    constexpr u32 kCount = 200000;
    SpscRing<u32, 256> ring;
    std::atomic<bool> producer_done{false};
    std::atomic<u32> consumed{0};
    u32 mismatches = 0;

    std::thread producer([&] {
        for (u32 value = 0; value < kCount; ++value) {
            while (!ring.push(value)) {
                std::this_thread::yield();
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    u32 expected = 0;
    while (true) {
        u32 value = 0;
        if (ring.pop(value)) {
            if (value != expected) {
                ++mismatches;
            }
            ++expected;
            consumed.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (producer_done.load(std::memory_order_acquire) && ring.empty()) {
            break;
        }
        std::this_thread::yield();
    }
    producer.join();
    CHECK(mismatches == 0);
    CHECK(consumed.load() == kCount);
}

TEST_CASE(audio_command_ring_backpressure) {
    AudioMixer mixer;
    u32 accepted = 0;
    for (u32 value = 0; value < 600; ++value) {
        if (mixer.submit(AudioCommand::set_master_gain(1.0f))) {
            ++accepted;
        }
    }
    CHECK(accepted == 512);
    CHECK(mixer.dropped_commands() == 88);

    // process() drains at most 256 commands per block.
    std::vector<f32> output(480 * kAudioChannels);
    CHECK(mixer.process(output.data(), 480));
    CHECK(mixer.submit(AudioCommand::set_master_gain(0.5f)));
    CHECK(mixer.process(output.data(), 480));
    CHECK_NEAR(mixer.master_gain(), 1.0, 1.0e-6);
    CHECK(mixer.process(output.data(), 480));
    CHECK_NEAR(mixer.master_gain(), 0.5, 1.0e-6);
}

TEST_CASE(audio_events_are_ordered) {
    auto clip = AudioClip::from_pcm(std::vector<f32>(480, 0.25f), 1);
    REQUIRE(clip != nullptr);
    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = false;
    REQUIRE(mixer.play(5, *clip, params));
    std::vector<f32> output(480 * kAudioChannels);
    REQUIRE(mixer.process(output.data(), 480));

    std::vector<AudioEvent> events;
    AudioEvent event;
    while (mixer.poll_event(event)) {
        events.push_back(event);
    }
    REQUIRE(events.size() >= 2);
    CHECK(events[0].type == AudioEventType::VoiceStarted);
    CHECK(events[0].source == 5);
    CHECK(events.back().type == AudioEventType::Stats);
    CHECK(events.back().stats_snapshot.frames_rendered >= 480);

    // A retire request does not report completion while a voice still holds
    // the clip; it arrives after the fade.
    REQUIRE(mixer.retire_clip(*clip));
    REQUIRE(mixer.process(output.data(), 480));
    bool retired = false;
    while (mixer.poll_event(event)) {
        if (event.type == AudioEventType::ClipRetired) {
            retired = true;
        }
    }
    CHECK(retired);
}
