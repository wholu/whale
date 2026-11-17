# HRIR dataset — model_v1

This directory holds the shipped HRIR dataset: `manifest.json` plus four mono
16-bit PCM WAVs per direction (`hrir_<index>_ll.wav`, `_lr.wav`, `_rl.wav`,
`_rr.wav`).

## Provenance

- **Modeled, not measured.** Every impulse response is synthesized by
  `whale::synthesize_hrir_irs` (the Woodworth ITD, ILD and elevation early-reflection
  model also used by `AudioHrtfIr`). The coefficients are deterministic and
  synthetic; they are **not** a measurement of any person, manikin, room or
  loudspeaker, and are not individualised.
- **No third-party data is redistributed.** No SADIE, ResonanceAudio or
  other measured HRTF set was read or copied. No third-party baked-asset
  pattern was consulted; none of its data lives here.
- The manifest records this explicitly as `"provenance": "modeled"`.
  `whale::load_hrir_manifest` rejects `"measured"` and any manifest whose WAV
  paths escape this directory, so the engine cannot silently ingest foreign
  measured data through this loader.

## Contents

| Field | Value |
| --- | --- |
| Version | 1 |
| Sample rate | 48000 Hz |
| IR length | 256 frames (~5.33 ms) |
| Grid | 24 azimuths (0..345 degrees, step 15) x 3 elevations (-30/0/30 degrees) |
| Directions | 72 |
| Channels | LL / LR / RL / RR, mono 16-bit PCM WAV |

Azimuths above 180 degrees are stored in canonical `[-180, 180]` form
(345 degrees becomes -15 degrees) so the directional model's azimuth clamp does
not fold them onto the hard-right response. The bake order is deterministic:
elevation outer loop (-30, 0, 30), azimuth inner loop (0..345 step 15).

## Regeneration

Build the `whale_hrir_bake` tool, then from the repository root run:

```sh
whale_hrir_bake assets/hrir/model_v1
```

The tool creates the directory if needed and is idempotent: re-running it
rewrites the same WAVs and the same `manifest.json`. The dataset is consumed by
`whale::load_hrir_manifest` and `whale::AudioHrirDataset::set_nearest`; the
default mixer still uses `AudioHrtfLite`, so shipping these files changes no
runtime audio behavior until a caller opts in.
