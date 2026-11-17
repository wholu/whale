/*
 * Hand-written C header for rust/audio_tools_wasm_ffi/crates/audio-ffi.
 * Counterpart of the `#[unsafe(no_mangle)] extern "C"` exports in src/lib.rs.
 *
 * ABI contract (item 8):
 *   - Calling convention: platform-default C ("C" in Rust; cdecl on x86).
 *   - Scalars only: uint32_t / int32_t from <stdint.h>, float = IEEE-754
 *     binary32. No Rust/C++ types, no enums with Rust layout, no exceptions.
 *   - `WhaleAudioMixer` is opaque; only Rust allocates/frees it.
 *   - Every fallible function returns an int32_t status; 0 is success and
 *     negative values are documented below. Nothing unwinds into C++.
 *   - `process` is allocation-free and must be called outside any lock that
 *     waits on allocation. Sources are borrowed, never copied.
 */
#ifndef WHALE_AUDIO_FFI_H
#define WHALE_AUDIO_FFI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bump whenever a signature, status code or layout changes. */
#define WHALE_AUDIO_ABI_VERSION 1

/** Status codes returned by int32_t-returning functions. */
#define WHALE_AUDIO_STATUS_OK 0
#define WHALE_AUDIO_STATUS_NULL_POINTER (-1)
#define WHALE_AUDIO_STATUS_OUT_OF_RANGE (-2)
#define WHALE_AUDIO_STATUS_PANIC (-3)

/** Fixed capacities (mirrored from the Rust core). */
#define WHALE_AUDIO_MAX_VOICES 16
#define WHALE_AUDIO_MAX_BLOCK_FRAMES 128

/** Opaque mixer handle. Never inspect or allocate this type in C. */
typedef struct WhaleAudioMixer WhaleAudioMixer;

uint32_t whale_audio_abi_version(void);
uint32_t whale_audio_mixer_size(void);
uint32_t whale_audio_max_voices(void);
uint32_t whale_audio_max_block_frames(void);

/** Returns a live handle, or NULL on panic. Pair with _destroy. */
WhaleAudioMixer *whale_audio_mixer_create(void);

/** Frees a handle from _create. NULL is a no-op; do not call twice. */
void whale_audio_mixer_destroy(WhaleAudioMixer *mixer);

/** Set listener xyz. Non-finite floats are treated as 0. */
int32_t whale_audio_mixer_set_listener(WhaleAudioMixer *mixer,
                                       float x, float y, float z);

/** Set voice xyz. Voice index must be < WHALE_AUDIO_MAX_VOICES. */
int32_t whale_audio_mixer_set_position(WhaleAudioMixer *mixer,
                                       uint32_t voice,
                                       float x, float y, float z);

/** Set linear gain in [0, 4]; non-finite becomes 0 (silence). */
int32_t whale_audio_mixer_set_gain(WhaleAudioMixer *mixer,
                                   uint32_t voice,
                                   float gain);

/**
 * Borrow `frames` mono f32 samples as a voice source; no copy is made.
 * The caller must keep `src` alive and stationary while the voice is active.
 * `looping` is 0 or 1. `src` may be NULL only when `frames == 0`.
 */
int32_t whale_audio_mixer_set_source(WhaleAudioMixer *mixer,
                                     uint32_t voice,
                                     const float *src,
                                     uint32_t frames,
                                     int32_t looping);

/** Activate (`active != 0`) or deactivate (`active == 0`) a voice. */
int32_t whale_audio_mixer_set_active(WhaleAudioMixer *mixer,
                                     uint32_t voice,
                                     int32_t active);

/**
 * Realtime mix into caller-owned buffers. Writes min(frames, 128) f32s to
 * each of `left`/`right`, which must have that much writable storage.
 * Allocation-free; returns WHALE_AUDIO_STATUS_OK on success.
 */
int32_t whale_audio_mixer_process(WhaleAudioMixer *mixer,
                                  float *left,
                                  float *right,
                                  uint32_t frames);

/** CRC-32 (IEEE 802.3) of `len` bytes; 0 for NULL with non-zero len. */
uint32_t whale_audio_crc32(const uint8_t *bytes, uint32_t len);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* WHALE_AUDIO_FFI_H */
