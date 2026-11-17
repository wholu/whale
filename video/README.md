# whale_video — cinematic timeline and frame export

`whale_video` authors a deterministic Sequencer timeline from a small JSON spec,
inspects it frame by frame, and exports a numbered PNG sequence plus a JSON
manifest. It is built only in graphics builds because the PNG writer lives in
`whale_golden_support`; the timeline and exporter themselves (`whale_cinematic`)
are graphics-free and also build headless.

## Workflow

```sh
# 1. Author a 2-second / 60 fps shot from the example spec.
whale_video author --spec video/example.cinematic.json --out shot.seq

# 2. Check ticks, camera poses, and event counts before rendering.
whale_video inspect --sequence shot.seq --fps 60

# 3a. Export deterministic placeholder frames (no renderer needed).
whale_video export --sequence shot.seq --out shot_frames --fps 60 --frames 120

# 3b. Export real frames from a GPU renderer / DCC command.
whale_video export --sequence shot.seq --out shot_frames --fps 60 --frames 120 \
    --render-cmd 'my_renderer --frame {index} --out "{out}"'

# 4. Mux to MP4 (requires ffmpeg on PATH, or pass --ffmpeg <path>).
whale_video export --sequence shot.seq --out shot_frames --fps 60 --frames 120 \
    --audio shot.wav --ffmpeg ffmpeg --mp4 shot.mp4
```

## Commands

- `author --spec <json> --out <sequence.json>` creates a camera entity plus one
  transform binding, keys every camera transform, adds a camera cut covering the
  shot (so `camera_pose()` is populated), keys `set_visibility` events, and keys
  audio cues. `fps`, `duration_seconds`, `name`, `camera.keys[]`,
  `visibility[]`, and `audio[]` are read from the spec. See
  `video/example.cinematic.json`.
- `inspect --sequence <seq> [--fps 60] [--frames N]` prints one line per frame:
  `index tick time camera(x,y,z,yaw,pitch) events=N audio=N`. Without `--frames`
  the count is derived from the sequence duration at the requested fps.
- `export --sequence <seq> --out <dir> [--fps 60] [--width 1280] [--height 720]
  [--frames N] [--audio <wav>] [--ffmpeg <path>] [--mp4 <file>]
  [--render-cmd <template>] [--diagnose-losses]` evaluates each frame, applies
  visibility events, writes the PNG sequence and `manifest.json`, and optionally
  muxes with ffmpeg. `--ffmpeg` and `--mp4` must be given together.

`--diagnose-losses` is opt-in. By default the first failed frame stops the
export with `whale_video: <reason>`. With the flag, a lost render command, a
missing/empty PNG, or a failed frame write is counted by reason instead of
aborting; the manifest and mux are still written and include `planned_frames`,
`missing_frames`, `missing_frame_reasons`, `failure_cause`, a delivered
`frame_count`, and `mp4_status` (`partial` when an ffmpeg output covers gaps).
The exit code is still non-zero and the cause is appended after the usual
`whale_video:` prefix.

Bad arguments, unreadable files, and parse errors print `whale_video: <reason>`
on stderr and return a non-zero exit code.

## Frames and manifest

Frames are named `frame_%05d.png` inside `--out`, e.g. `frame_00000.png`,
`frame_00001.png`, … . The exporter's `start_frame` is added to the frame index
when naming, and the same value is passed to ffmpeg as `-start_number`, so the
first file always matches what ffmpeg expects. The default `start_frame` for the
CLI is 0.

`manifest.json` records `format`, `fps`, `width`, `height`, `frame_count`,
`audio`, and a `frames` array with each frame's `index`, `tick`, `time`, optional
`camera` pose (`x`, `y`, `z`, `yaw`, `pitch` in radians), `events`, and
`audio_cues`.

## ffmpeg dependency

`ffmpeg` is **not** bundled. The mux step shells out via `std::system` to the
configured executable (`--ffmpeg`, default `ffmpeg`) with roughly:

```
ffmpeg -y -framerate 60 -start_number 0 -i out/frame_%05d.png \
  -i shot.wav -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest shot.mp4
```

Without `--audio`, the audio input, `-c:a aac`, and `-shortest` are omitted.
Callers that only want frames can omit both `--ffmpeg` and `--mp4`. The WAV is
passed straight through: authored WAV bytes are already RIFF/WAVE.

## `--render-cmd` vs. the built-in placeholder

- With `--render-cmd`, the tool substitutes `{index}` (frame number), `{tick}`
  (absolute sequence tick), `{time}` (clip-relative seconds), and `{out}` (the
  target PNG path), then runs the command. **The command is responsible for
  writing the PNG at `{out}`.** The tool verifies the file exists and counts it;
  it does not call `write_frame`. This is the path for real GPU frames.
- Without `--render-cmd`, the tool synthesizes a deterministic gradient plus a
  moving bar via `VideoExporter::make_placeholder_frame`. It is a placeholder /
  test source, not a rendered shot: it exists so the whole pipeline can be
  exercised on a headless machine and in unit tests.

## Visibility gap

Whale has no boolean `Visible` component. Visibility is stored as the empty
`VisibleTag` / `HiddenTag` components, and `CinematicTimeline::apply_visibility`
toggles those tags when the payload entity resolves in the replay scene. A
payload such as `42:0` uses a scene-local entity handle; entity names are also
accepted (`Hero:0`, `visible=false`). If no entity matches, the decision is
still counted and reported in the export summary, but no scene state changes.
The CLI builds a minimal replay scene from the sequence's bindings by name so
the camera pose resolves; for render commands that need the full authored
scene, the renderer must apply its own visibility rules.

## Generated output

`video/.gitignore` ignores `frames/`, `*.mp4`, and `*.wav` generated by the
workflow above.
