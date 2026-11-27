# AGENTS.md - working agreement for PulseForge

This file tells an automated agent (or a new contributor) how this repository is
built, tested and changed. Keep it up to date: if a change alters a workflow,
update this file in the same commit.

## What this is

PulseForge is a C++20 audio-reactive video synthesiser. Audio is decoded through
the ffmpeg **command line tool** (never linked libraries), analysed on the CPU,
turned into a flow graph of blocks that render through OpenGL render targets, and
exported by piping raw RGBA frames back into ffmpeg. The editor uses raylib with
an immediate-mode widget toolkit (`src/ui/Widgets.*`) plus a few widgets drawn by
the bundled CrystalGUI library (`../crystalgui`).

## Build

Toolchain used on the development machine (Windows, MinGW-w64 + Ninja):

```powershell
cmake -S I:\Goggs\Works\c++\PulseForge -B I:\Goggs\Works\c++\PulseForge\build -G Ninja `
      -DCMAKE_BUILD_TYPE=Release `
      -DCMAKE_CXX_COMPILER=D:/Qt/Tools/mingw1120_64/bin/g++.exe `
      -DCMAKE_MAKE_PROGRAM=D:/Qt/Tools/Ninja/ninja.exe
cmake --build I:\Goggs\Works\c++\PulseForge\build --parallel 8
```

- CrystalGUI is picked up from `../crystalgui` unless `third_party/crystalgui`
  exists; override with `-DCRYSTALGUI_DIR=...`.
- ffmpeg/ffprobe are located on `PATH` (`PF_FFMPEG_EXE`/`PF_FFPROBE_EXE` cache
  entries) and baked into the binary as defaults.
- Binaries land in `build/bin` (`PulseForge.exe`, `pf_selftest.exe`,
  `pf_probe.exe`, `pf_stage.exe`, `pf_export_probe.exe`, `pf_migrate.exe`). The
  app expects `resource/` and `assets/` next to the executable, or beside the
  working directory.
- The startup banner prints the version and the build time. The `build_stamp`
  target runs `cmake/BuildStamp.cmake` on every build to rewrite
  `build/generated/build_stamp.h` (`PF_BUILD_STAMP`), which is why the app
  relinks even when no source changed; `main.cpp` includes it when present and
  falls back to `__DATE__ " " __TIME__` otherwise (an IDE project, a quick g++
  run). Change the version string in `main.cpp` itself.
- Full rebuild: add `--clean-first`. Warnings are on (`-Wall -Wextra`) but there
  are a few known, accepted ones (an unused helper in `Registry.cpp`/`Project.cpp`
  and the vendored `jar_mod.h`).
- CrystalGUI hard-wires ASan/UBSan into its Debug library. PulseForge appends
  `-fno-sanitize=all` to that external target because some MinGW installations
  lack `libasan`/`libubsan`; without the override Debug executables fail on
  `__asan_*`. PulseForge's own sources remain uninstrumented in Debug.

### Profiling

The app carries compile-time profiling probes whose depth is a build argument, so
a release build keeps none of them:

```powershell
cmake -S . -B build_prof -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPF_PROFILE_LEVEL=3
```

- `0` (default) - nothing at all: the probes expand to `((void)0)` and
  `src/core/Profile.cpp` compiles to an empty object, so no timers, strings or
  symbols survive into the binary.
- `1` - frame phases: layout, transport, pipeline render, live audio, UI draw and
  swap, printed every five seconds and once at the end next to the renderer's own
  numbers.
- `2` - + the per-panel breakdown of the UI draw (palette, canvas, timeline,
  preview, inspector, top bar, status bar, chrome, dialogs).
- `3` - + a ranking of the blocks by evaluation time.

The probes are the macros in `src/core/Profile.h` - `PF_PROFILE_PHASE`,
`PF_PROFILE_PANEL`, `PF_PROFILE_NODE`, `PF_PROFILE_FRAME` - so adding one to a
scope costs nothing at level 0. A profiling build also honours
`PF_PROFILE_SECONDS=<s>` (stop and print the summary) and `PF_PROFILE_AUTOPLAY=1`
(play straight away), which between them run a session unattended. Reports divide
by *frames*, not by samples: a phase can be probed more than once per frame (the
live audio work sits on both sides of the pipeline render).

What the sessions showed (i5-10400F / GTX 1660 Ti, 2K window,
`templates/demo.pforge`) and what has been done about it:

| part of the frame | first measured | now | why |
| --- | --- | --- | --- |
| top bar | 2.95 ms | 0.02 ms | `ffmpeg::available()` walked the PATH on every call (1.77 ms each, twice per frame); the answer is cached |
| CrystalGUI chrome | 2.2 ms | 0.49 ms | each button box was a full-window SDF quad that could not batch; the app draws the boxes itself now |
| canvas | 1.9 ms | 0.6 ms | the block frames/ports/labels and the links are cached in a target and blitted until their key changes |
| pipeline, paused | 0.25 ms | 0.25 ms | already cheap |
| pipeline, playing | 2.7 ms | 1.85 ms | the audio-rate region is compiled (see below); what is left is per-sample block work (`Value` traffic, a few `runtimeState` state reads, the DAC's shared_ptr output) |
| whole frame | 7.7 ms | 1.9 ms paused / 3.5 ms playing | at the default 60 fps cap that is ~3.5%/7% of one core, measured at ~21% before the cap alone |

Do not put `ffmpeg::available()`-style probing or non-batchable per-item shader
passes on a per-frame path.

- The audio-rate region is **compiled once per frame**, not once per sample:
  `compileRegion` (Graph.cpp) resolves the nodes, their input sources and the
  ADC/DAC channel plumbing into `RegionStep`s, allocates the scratch once, and the
  sample loop then draws from one `EvalContext` instead of copying it per sample
  (the evaluators only read it). Measured win: 2.7 -> 2.1 ms before the publishing
  fix below.
- At profile level 3 the ranking reports `Audio-rate region` and each step inside
  it. The `trap_crow.pforge` four-Ringbuffer chain measured roughly 11.6 ms per
  frame in Debug before the typed-value pass and 2.8 ms after it. Keep Scalar
  copies on `Value::setScalar`, cache frame constants in typed Node fields, and
  do not rebuild Audio `shared_ptr` outputs or write `runtimeState` per sample.
- Blocks inside a region must not publish their readouts per sample. The editor
  only ever sees the frame's final values, so the loop clears
  `Node::publishReadouts` for every sample but the last; `publishEffective`, the
  meter's `db`/`vu`/`needle`, the LFO's `phase`, the automation's `pos`, the
  filter's `filter.rate`, the Guard's `blocked` and the ADC/DAC channel readouts
  all check it. Movement *state* uses typed Node fields for the meter, filter and
  Ringbuffer and keeps running per sample; the map is synchronized only for the
  final sample. A new publish inside a region needs the same treatment, or it
  becomes a string-keyed map write per sample.
- The canvas control layer (block frames, headers, titles, ports, labels, badges,
  links, group frames) is cached in `UiState::canvasCache`; `canvasControlKey` is
  an FNV-1a over the view transform, the theme colours, every block's position,
  size, title, ports and *parameters* (a Sticky Note's height follows its text)
  and every link, plus the hovered port and the drag state (both decide cached
  details: the cable highlight and the group drop target). The live layer (block
  visuals, footers, hover tooltip, drag preview, panel header) is drawn every
  frame above the cached blit. Add anything drawn in the control layer to that
  key, or it will go stale; a render-scaled pass (the hyper-resolution export)
  skips the cache because the target is a different size.
- The canvas layers by `nodeLayerKey` (GraphCanvasWidget.cpp), not by the order
  of `Graph::nodes`: a block's key is its own id (the block added later draws on
  top), and a group frame's key is half a step below its lowest member, so the
  frame stays behind everything it owns while two overlapping groups layer by
  their members' ids. `canvasLayerOrder` is shared by the control layer, the
  live pass and `groupAtPoint` (which is also the drag's drop target), so what is
  drawn on top is what a click finds. Because the cached control layer is
  blitted as one image under the live pass, a block's visual and footer would
  always paint over every other block; the live pass therefore repaints the
  frames of the blocks above it over the overlap (`drawNodeFrame`, the same
  routine the control layer uses), scissored to the intersection. Group frames
  are skipped there: they are translucent containers, and repainting them would
  double their tint. Measured cost of the extra intersection scan on
  `templates/demo.pforge`: canvas 0.60 -> 0.67 ms, and it only redraws when
  blocks actually overlap.

## Tests and verification

Run the self test after every change; it is the single source of truth for
"the app still works":

```powershell
build\bin\pf_selftest.exe "I:\Goggs\Goggsmusic\identity Project\identity_01.flac"
```

It covers decode -> analysis -> in-process rendering -> export -> probe, plus
specific regressions: math/matrix blocks, project save/load round trip, project
metadata, preference theme-palette dictionaries and old dark/light migration,
normalized slider detents, block alignment/adjacency/grid snapping, stable
cycle-aware Group ordering, text editing (caret, selection, clipboard), Shader
metadata ports/names/types/Scalar ranges, legacy port fallback, malformed
metadata fallback and `shader.pass` migration, per-family encoder arguments and the
audio matching rules, legacy Audio Output migration, ADC/DAC conversion, and the
exclusive Audio Output routing (processed, dry and silent exports, plus the
dead-end ADC branch rate/publication, Ringbuffer seconds-vs-samples, deterministic
phase-offset modulation, Digital/Waveform meter and DAC -> Dynamics continuity
cases,
monitor's source/silent/processed decisions). The Math checks include Lerp/Clamp
(port values versus Inspector fallbacks) and the Transform block's
pass-through/zoom/translation, and the Shader check compiles every bundled shader.
Automation's Slice mode is checked numerically (holds the first/last
value outside the window and mirrors when reversed), the easing matrix checks
all family/mode ids and project round trips, the Loop check asserts the
published normalized phase, and malformed hand-edited keys are normalized on
load. Trigger coverage checks Scalar mixing, rising-edge threshold semantics,
Ringbuffer Clean/Reset Phase, Modulo Counter wrap/normalization, the Filter
impulse, Guard and Beat Pulse outputs, and state reset. Amount / VCA checks the
dB gain range, cube-root blend and dry/wet amount; project schema version 2
migrates version 1 linear gain, Amount above 1 and the retired Curve exponent.
Schema version 3 stores metadata-driven Shader port indexes; version 1/2 Shader
links are first mapped from legacy inferred ports to metadata bindings by stable
binding name.
The Pure Function sample checks typed Scalar/Vector/Matrix/Color component
lane expansion and repacking, the reserved pair schema, Math-only membership,
pair-removal side effects, project round trips, feedback rejection, Noise's
Modulation category and Scalar audio-rate transparency through ADC/DAC.
An ADC/DAC rewire sample verifies the monitor route key changes when a
passthrough bridge becomes a processed path and that the same-frame DAC window
is invalidated by the compiled-region topology hash. The Sorting check
covers the group's layered order (compacted depths, row rules), the member list
parsing/formatting and a Sticky Note/Group project round trip. It also checks
the Picture block (a BMP with a red top and blue bottom decodes the right way
up), the Textbox (white glyph over a kept Layer) and that a two frame gif
advances with the timeline, and the meter's ballistics (a VU that averages and
releases slowly, while Digital and Waveform modes stay raw). The Self Reference
check paints
a known pattern into the window, captures it, and asserts the image is upright,
absent before the first capture and handed out without a copy. It also checks
that a processed Analysis input measures the same window in preview and export
(and that the passthrough bridge accepts an inline meter but not a processor),
and that the preview starts from a fresh window after an export. It also checks
the ADC -> DAC
Unity round trip (bit-exact), the per-sample audio-rate tanh chain, stereo
left/right separation, live frame-window reuse, and the input-driven Spectrum
Analyzer (silent / precomputed / live). It also checks that a Spectrum preset
change rebuilds its ports/parameters and re-matches the links by name, that a
migrated Geometry element actually draws, that the waveform display fills the
bar and its rolling history reaches the export span, that a Dynamics feeding an
ADC -> DAC region stays continuous across a high-refresh preview, and that a
modulated Dynamics pre-gain ramps instead of stepping. The modulation-input
check covers the LFO frequency, Beat Pulse tempo, Signal Filter cutoff,
Ringbuffer speed and Automation offset ports - the Beat Pulse one measures the
period the block fires at rather than pinning an absolute beat length, so
retuning BPM x division does not break it - and the filter check asserts the
response plot follows the audio rate inside an ADC -> DAC region and the frame
rate outside one. The Automation curve check asserts the drag bounds a key is
clamped to (the neighbouring key times, 0/1 at the ends, never an inverted
range). The Blend check renders a component-wise formula matrix for all eight
modes, including both branches of Overlay, verifies Overlay is the default and
asserts that a patched Opacity port overrides the Inspector value. The Morph Mask
check round-trips its anchor/tangent region, verifies the default white/black/red
star, convexity/scale/smoothness/interpolation semantics, modulation ports,
collinear-spur/shared-vertex filtering, self-intersecting even-odd coverage and
the two-pass blur. When NVENC is
usable it also renders a real GPU export.

It writes `selftest_output.mp4`, `selftest_project.pforge`,
`selftest_legacy.pforge`, `selftest_legacy_audio.pforge`,
`selftest_dynamics.pforge`, `selftest_dynamics.mp4`, `selftest_dry_source.wav`,
`selftest_dry.mp4`, `selftest_dac.mp4`, `selftest_silent.mp4`,
`selftest_media.mp4` and (when GPUs are available) `selftest_nvenc.mp4` into the
current directory - delete them when you are done.

The first part of `pf_selftest` is the isolated sample suite
(`tools/regression_samples.cpp`). It generates one `.pforge` per defect in
`build/regression_samples/projects/`, loads each sample back from disk, and runs
the remaining samples after a failure. Every case writes its own detailed log in
`build/regression_samples/logs/<case>.log`; the list of invariants is maintained
in `tests/REGRESSION_SAMPLES.md`. The suite owns and clears only those two
generated directories. Add a new case for each reproduced defect, keep one bug
per case (parameter matrices are fine for one class of bug), and include concrete
measurements plus graph/audio-region timing in the log.

Other tools:

- `pf_stage.exe <audio> <stage> <out.png> [time] [width] [height]` - renders one
  pipeline stage (`--help` is not implemented; the stage numbers are documented
  at the top of `tools/stage_dump.cpp`).
- `pf_stage.exe <project.pforge> <out.png> [time] [width] [height]` - renders one
  full-size frame of a real project (defaults to its video size) and dumps every
  intermediate Image as `node_<id>_<kind>.png`, which is the quickest way to
  compare a migrated project against an older export.
- `pf_export_probe.exe <project.pforge> <out> [start] [end] [audio] [ui|nofaststart|noaudio]`
  - runs the real export path headlessly and prints render, PBO readback, pipe
  write, NVENC, and UI-callback timings.
- `pf_probe.exe` - OpenGL/readback probe for render-target experiments.
- `pf_migrate.exe <project.pforge> [...]` - loads projects through the current
  migrations and rewrites them in place, keeping `<name>.pforge.bak`.

### Verifying the UI

The window never takes focus in this environment, so real mouse/keyboard input
cannot be injected. Use the off-screen capture mode instead:

```powershell
PulseForge.exe --shot out.png --size 2000x1200 --shot-frames 40 `
    [--shot-rect X,Y,W,H] [project.pforge|audio.wav]
```

- The shot follows a Self Reference's *Hyper resolution for export*: with the
  block set to 2 the PNG comes out at twice the `--size`, which is the way to
  inspect that pass (chrome boxes included) without running an export.
- `--shot-rect X,Y,W,H` crops to a rectangle in final screenshot pixels with a
  top-left origin. It is optional and defaults to the full captured image; the
  rectangle is clamped to that image, including a hyper-resolution capture.
- Verify visually with a screenshot plus a numeric check (crop + `ffmpeg
  signalstats`, or `volumeDetect` on exported audio) rather than by eye alone.
- Drive UI state through data where possible (a test `.pforge`, a preferences
  file, command line arguments). If a temporary env-gated hook is unavoidable,
  remove it before committing and grep for `TEMPORARY`/`getenv` afterwards.
- Never leave screenshots, probe files or converted media in `build/bin`, and
  never delete the user's own exports (`output.mp4`, `*.mkv`, `*.webm`,
  `10.*`) or project files.

## Layout

```
src/core     Port/Param model, Node/Graph, Registry (block catalogue), Project
             (metadata + JSON), Json, TextEdit (shared single-line editor)
src/dsp      ffmpeg decode, FFT, analysis, preview audio stream
src/render   OpenGL renderer, shader library, geometry, frame readback
src/export   ffmpeg child process, exporter (frames in, video out)
src/ui       App shell, GraphCanvas, Inspector, Timeline, Preview, dialogs,
             immediate-mode widgets and the theme
tools        pf_selftest, pf_probe, pf_stage, pf_export_probe, pf_migrate
assets       bundled .glsl shaders reachable as "assets/shaders/x.glsl"
docs         rendering notes and the README overlay image
```

## Conventions and invariants

- C++20, four-space indentation, ~100 column lines, `pf` namespace, no
  exceptions in engine code, `#include` order kept as it is in each file.
- Blocks live in `Registry.cpp`. A `NodeDef` carries kind/category/label/
  description/inputs/outputs/params/evaluate. When a kind is **renamed**, add an
  alias to `Registry::modernKindFor` *and* a migration in `Project::fromJson`;
  keep `Project::resetToDefault` on the current kinds. `shader.pass` ->
  `render.spectrum` / `render.shader` is the reference example.
- Ports: types are checked by `portTypeCompatible` (Vec2 widens to Vec3/Vec4 with
  zero fill; Color and Vec4 interchange by normalizing/quantizing channels). A
  node's effective ports are `Node::inputPorts()/outputPorts()`;
  blocks whose ports follow their configuration store them in
  `Node::dynamicInputs`. A `PortDesc::key` is a stable binding identity when the
  visible `name` can be customised; link remapping compares keys before names.
  Never index `def->inputs` directly - use the accessors.
- `PortType::Trigger` is a distinct graph intent but a Scalar alias at runtime:
  `isScalarLikePort` must be used anywhere Scalar propagation, audio-rate region
  construction or conversion is decided. Trigger values are not clamped; the
  edge is exactly `previous < 1 && current >= 1`. Each Trigger input calls
  `Node::triggerStruck(port, inputs)` beside exactly one state action, which keeps
  previous-value history per input port. Trigger outputs publish 1 or 0 through
  normal Scalar `Value` payloads.
- Modulation inputs are **appended** to a block's input list: saved projects store
  links by port index, so inserting a port in the middle would re-target them.
  The convention for the value is: rates/frequencies multiply by `2^input`
  (octaves), levels multiply by `(1 + input)` and offsets add the input.
- Ports that *are* the value rather than a modulation of it (Lerp's
  A/B/Factor, Clamp's In/Min/Max, Transform's Amount and pre-offset, Blend's
  Opacity, Amount / VCA's Amount) follow the other convention: a connected
  Scalar port replaces the
  matching Inspector value and `publishEffective` makes the slider follow it,
  while an unconnected port falls back to the Inspector. `scalarOrParam` in
  `Registry.cpp` is the helper; keep both directions working so a block is
  usable with or without patch cables.
- Blend mode indices are project data and must remain stable: Cross fade, Add,
  Screen, Multiply, Difference, Overlay, Min, Max. Overlay is index 5 and the
  default. It uses the standard conditional formula (`2AB` below 0.5, otherwise
  `1 - 2(1-A)(1-B)`); Min and Max blend from A towards the selected effect by
  Opacity rather than ignoring it.
- Morph Mask's `ParamKind::Region` persists ordered anchor and tangent-vector
  arrays. Morph order is fixed: each anchor blends toward the closest point on
  the geometry's convex hull (point count preserved, tangents untouched),
  geometry/screen-centred scale (tangents scale too), then cubic tangent
  influence controlled by smoothness. `interpolation` selects 1..100 tessellation
  segments per anchor pair. Tessellation happens in `core/MorphMask`; the renderer
  rasterises the triangle fan into a stencil-backed coverage mask with stencil
  inversion parity, composites interior/exterior colours from it, draws boundary
  strokes, then optionally runs horizontal and vertical Gaussian blur passes. The
  parity pass is required for self-intersecting borders; ear-clipped fill silently
  misses loop regions.
  Scalar ports
  expose Convex S, Scale, Smoothen S, Interpolation, Boundary thickness and Blur;
  never expose the stored region itself as a modulation port. Do not move
  region/tangent data into transient Node fields or let convexification alter the
  tangent vectors. Convex hull filtering uses scale-relative duplicate, short-edge
  and near-collinear tolerances; targets are resampled as a same-count ring along
  the filtered hull so spike spurs and lobes sharing a vertex cannot leave the
  convex result pinched or non-convex.
- Amount / VCA is a dry/wet processor, not two gain stages. Amount is clamped
  to 0..1 and mixes the untouched input with the wet chain. Wet processing is
  dB gain (`-96 dB` = mute, maximum `+36 dB`; connected Gain adds 24 dB per
  unit), a 0..1 blend towards signed `cbrt(x)`, offset, then optional
  quantization clamped to -1..1. Quantize step 1 therefore emits only -1, 0 or
  1. Project schema version 1 linear Gain is migrated to dB on load; the old
  Curve exponent has no equivalent and migrates to an unshaped wet path.
- Math blocks shape their output with `applyOutputShape` (gain and offset) and
  carry **no clamp of their own**: bounding a value is the Clamp block's job,
  whose Min/Max are ports. Do not re-add Clamp min/max parameters to `math.*`;
  the retired keys an older project still carries are ignored on load (the
  loader walks the node's own parameters) and dropped on the next save.
- A block that modulates a parameter **publishes the value it actually used**
  through `Node::publishEffective(key, value)`. The inspector slider and the
  in-block previews follow it (`Node::effectiveParam`) so an LFO visibly moves
  the control instead of leaving it on the base value; the inspector falls back
  to the base value while that slider is being dragged (`ui::sliderDragging`).
- Automation's **Slice mode** maps the curve onto the Start..Finish window in
  `ctx.time` (the same base as the timeline ruler): `(time - start)/(finish -
  start)` clamped to 0..1, so outside the window the output holds the curve's
  first or last value and a Start past the Finish mirrors the curve (a negative
  span). `evalAutomation` publishes `runtimeState["pos"]` after Slice or Loop
  mapping; both the in-block pivot and Inspector playhead must use that
  published phase. The timeline draws one lane for every Automation
  (`TimelineWidget.cpp`), graphing the curve and its keys in every mode:
  full-timeline spans the ruler, Loop draws repeated cycle domains, and Slice
  adds a colour-coded region with two draggable handles. Dragging writes the
  `start`/`finish` params, snapped to video frames,
  and `UiState::sliceDragNode`/`sliceDragEnd` carry the drag between frames. The
  `sliceColor` param colours the lane and its handles so several slices stay
  apart, and a slice is drawn from `min(start, finish)` so a reversed one still
  fills the lane it covers. The lane list scrolls (`UiState::timelineScroll`,
  wheel anywhere under the timeline header or the scroll bar to the right of the
  lanes), so more automations than the panel is tall stay reachable; the lanes
  are scissored to their viewport and a lane that is half scrolled out only
  takes clicks on its visible part. Lane names that still match the block label
  get the block id appended ("Automation #17"), because several automations
  usually share the default name. Slice and Loop are mutually exclusive in
  practice: the slice mapping wins when both are on.
- The Inspector **curve editor** (`ui::curveEditor`, Widgets.cpp) keeps a dragged
  key between its neighbours: the drag clamps the key's time to
  `curveKeyBounds(curve, index)` (Port.cpp), which is the previous and next key
  time, or 0/1 at the ends. Without it the release sort could reorder the keys
  under the pointer and hand the drag to another key. Loaded curves pass through
  `normalizeCurve`, which sorts keys, clamps finite time/value data into 0..1 and
  maps unknown easing ids to Linear; `evalCurve` then uses a binary search,
  including in the audio-rate loop. Right-clicking a key opens the deferred
  foreground key editor for exact time/value, deletion and the incoming
  segment's easing. `CurveEasingFamily` covers Linear, Quadratic, Cubic, Sine,
  Exponential, Spring and Step; the first five directional families support IN,
  OUT and INOUT. Legacy ids 0..4 retain their original meanings. The editor draws
  an opaque waveform bed for the automation domain (Slice, one Loop cycle, or
  the full timeline) and maps popup times back through the same signed domain.
  Curve drawing and hit-testing must honor both `inputBlocked()` and the
  enclosing Inspector scroll viewport. The Slice handles on the timeline are
  *not* bounded like key drags - a Start dragged past the Finish has to stay
  possible.
- The **Preferences** dialog's rows scroll (`UiState::preferencesScroll`) the
  same way the Inspector's do: the view is scissored above the pinned Save and
  Close buttons, the wheel is read after the rows are laid out and the bar sits
  in the right margin. At the default GUI scaling the full section list is
  taller than the dialog, which is what used to push the output settings behind
  the footer. Opening the dialog resets the offset. Its *Reset all state* button
  calls `resetAllBlockState`: playback pauses, every `Node::resetSignalState`
  runs, monitor/rendered buffers are discarded, and renderer-owned feedback is
  cleared. Serialized parameters and the project dirty flag stay untouched.
- Every dialog rectangle, inset and control height goes through `ui::s()`.
  This includes the export settings dialog and the frozen progress overlay;
  text helpers scale their font size themselves, so only layout geometry needs
  the explicit wrapper.
- Text fields and text areas restore the enclosing scroll clip after drawing
  their own caret/content scissor. Raylib's scissor is not stack-based; ending an
  inner clip must not leave the rest of a scrolling dialog unclipped.
- Deferred popups (`drawPopups`) run after every dialog and its dim overlay.
  They are interactive modal content, not background chrome, so opening a
  dropdown or colour picker inside Preferences must place it in the foreground.
- `ui::floatField` snapshots its value before keyboard/mouse processing; its
  return value is how callers (including the HSV picker's RGB/HSV boxes) learn
  that an Enter commit or focus-loss commit changed the number.
- Theme palettes are `core/Preferences.h`'s `ThemePalette`: the 16 colours the
  editor's `ui::Theme` consumes. Dark and Light are snapshots of CrystalGUI's
  crystalline themes, so changes there flow into the built-in defaults;
  Immaterial is defined in `Theme.cpp` and is the default for new preferences.
  Built-ins are read-only in Preferences; *New palette* copies the active one
  and edits it through `ui::colorField`.
  User palettes are saved as the `themePalettes` object in
  `pulseforge_preferences.json`, keyed by name, while `themePalette` selects the
  active one. `defaultDarkTheme` is retained for old-file migration.
- Do not paint editor surfaces with `palette::background()` or the other static
  render-palette defaults. Those belong to video/block semantics; editor clears
  and themeable UI use the active `ui::theme()` palette. `canvasControlKey`
  already hashes the theme colours, so a palette change invalidates its cache.
- Blocks-tab rows stay left-aligned and recompute their individual widths every
  layout pass from `paletteButtonWidth`. Each row blends from its normal right
  margin to a scaled gap left of the moving highlighted thumb over one row
  height using smoothstep; do not replace this with a Boolean overlap test,
  which makes the width jump. `scrollbarThumb` is the shared thumb geometry used
  by both the control and the button layout, so wheel and scrollbar drags update
  widths in the same frame.
  Wheel scrolling adds velocity to `gPaletteScrollVelocity`, decays it with
  `kPaletteScrollFriction`, and stops it at the bounds. Direct scrollbar drag
  clears that velocity and keeps the existing immediate pointer tracking. Other
  button groups keep their own fixed layout for now.
- New blocks use `core/GraphPlacement.h` to place their real node bounds near
  the visible canvas centre. The helper converts screen pan to world offset
  through the current zoom and clamps the block inside the viewport (or centres
  it when extreme zoom makes it larger than the viewport); spawning must never
  treat pan pixels as world units directly.
- Canvas block dragging uses `core/Snapping`: edge/centre alignment and
  gap-based nearby adjacency are always tried first. If either axis gets a
  block-derived snap, grid snapping is disabled on both axes for that frame;
  mixing a block snap with a grid snap caused diagonal jitter. The 32-world-unit
  grid applies only when there are no block snaps.
  `Preferences::snapBlocksToGrid` controls it, and holding either Alt key
  bypasses every positional snap. A dragged Group excludes its own members from
  snap targets, otherwise it can chase its derived child geometry.
- Slider pointer drags snap in normalized track position through
  `Param::snapPercent` and `snapSliderFraction`. Existing absolute `step` values
  become equivalent percentage grids in `makeParam`; logarithmic sliders use
  their log position. Alt bypasses the detent and typed entry never snaps.
- `ui::knob` is the compact rotary editor used by Morph Mask and every
  `ParamKind::Float` in the Math and DSP Inspector categories. The title is
  above the dial and an exact `floatField` sits below it. Press-drag accumulates
  vertical mouse motion into normalized value position (up increases, down
  decreases), hides the cursor, and makes `inputBlocked()` true so no other
  component can react. Releasing restores the cursor to the press position.
  Double-click resets to the block definition's default. Keep logarithmic
  mapping, step/snap behavior and modulation-following display consistent with
  `ui::slider`; use `knobDragging` rather than `sliderDragging`. The generic
  Inspector groups consecutive float parameters from the same parameter group
  into four columns when space permits, otherwise two or one; enums, switches,
  integer steppers and other parameter kinds keep their existing controls. An
  optional knob unit is appended to the resting value only; entering edit mode
  shows the numeric buffer without the unit. Plain Math/DSP Gain knobs are
  linear multipliers (`x`); Dynamics pre/post-gain knobs use `dB`.
- Parameters are `ParamKind` values with an optional `logarithmic` flag (used for
  the Frequency Band and Signal Filter Hz sliders) and an optional
  `valueFormat` for the readout (`"%.0f Hz"`, `"%.2f Hz"`); an empty
  `valueFormat` falls back to `%.3g`, or `%.0f Hz` for logarithmic parameters.
- A block's live content can take mouse input of its own: mark it in
  `nodeVisualHasPivot()` and implement `nodeVisualPivotDrag()` (the Signal
  Filter's cutoff/resonance pivot is the reference). The canvas hit-tests the
  visual rect before the node drag, and `drawNodeVisual` is scissored to the
  block body so nothing can spill out.
- New categories need nothing beyond `def.category`: the palette, its captions
  and the graph accent colour are generated from the registry ("Debug" is the
  most recent public addition). `NodeDef::paletteVisible` hides internal support
  blocks such as Pure Function Input/Output from palette enumeration.
- **Sorting** (`sort.sticky`, `sort.group`, `sort.pure_function`) is drawn by
  the canvas instead of the generic block path: Sticky/Group have no ports while
  Pure Function has semantic typed ports and evaluates its child Math graph.
  They shade as greyscale cards that contrast against the theme - a light card with deep
  grey ink on the dark theme, a dark card with light grey ink on the light
  theme - and they never show the "category + ms" footer. A Group keeps the
  translucent container look (a quarter-transparent heading over a
  semi-transparent body), while a Sticky Note asks `sortingColours(..., true)`
  for an almost opaque card: a translucent card turned the note's own ink
  unreadable against the dark theme, and a comment has to be readable.
  A group's frame is *derived*: `groupFrame` sizes it from the arranged
  members and `layoutGroup` writes their positions every frame in
  `syncGroups`, so the arrangement is never a saved user layout - only the
  `members` id list is persisted (a text parameter). The drop rules live in the
  canvas: a block dropped with its centre inside a frame joins it, one dropped
  outside leaves, groups never nest (a group id in a member list is pruned), and
  `syncGroups` also drops ids of deleted blocks and of blocks another group
  already claims. The layered order itself (`blockDepth` + `groupLayerOrder` in
  `core/Sorting.cpp`) is pure graph logic so the selftest can check it: columns
  are the compacted depths, rows sort by depth, connected-port count and id.
  Keep the geometry (`nodeWidth`/`nodeTotalHeight`) in the UI and the ordering
  in core - the split is what makes the layout testable without a canvas.
  `sortingColours` in `NodeVisuals.cpp` is the single source for the card and
  ink shades, so the canvas and the note text can never drift apart.
  Group flow (`core/Sorting.cpp`) collapses graph cycles with SCCs, computes
  longest-path ranks across the whole graph, clusters members connected by
  internal or external paths, and uses member-list order as the final stable
  tie-break. Sorting is visual only: it never changes block ids or project
  ordering, and breaking a link must not reshuffle unrelated members.
  A group's `depthTolerance` widens a layer to `tolerance + 1` consecutive
  depths (`band = depth / (tolerance + 1)`, bands compacted into columns): a
  quantised merge, never a transitive one, or every depth in a chain would
  collapse into the first layer.
- **Pure Function** lives in `core/PureFunction` and is the only Group-derived
  block with graph semantics. Its permanent `pure.input`/`pure.output` blocks
  are Scalar-only and hidden from the palette; `Input` exposes one output and
  `Output` is an input-only sink. External pairs persist in the
  hidden `ports` text parameter with stable ids; each pair has the same SDT type
  on its input and output. Scalar has one component, Vector2/3/4 has two/three/
  four, Color has normalized RGBA components, and Matrix has 16 row-major
  components. For every component the container injects the scalar through
  `Input`, evaluates its member Math subgraph, reads `Output`, and repacks the
  external value. Scalar carriers are forwarded through the container so
  ADC -> Pure Function -> DAC remains audio-rate.
  Only Math-category blocks join; Noise is Modulation because it depends on
  implicit time. All boundary-crossing links except container input/output links
  are invalid, and `Graph::canConnect` rejects every internal or expanded-cycle
  feedback. Dragging an SDT output or input onto the reserved target adds the
  matching pair; right-clicking a pair input removes the pair and every outgoing
  link from its output, while removing output links never removes the pair. The
  reserved target is highlighted only while its port is hovered.
- Sizes *inside* a block's live content (text, handles, strokes) are derived from
  the body rect through `visualFont`/`visualHandle`/`visualStroke`/`visualInset`,
  so they scale with the canvas zoom exactly like the block and never clip.
  `drawNodeVisual` scissorstamps its own body and therefore ends the caller's
  scissor: the canvas re-establishes its viewport clip right after the call.
- Any block with retained memory must clear it in `Node::resetSignalState`; this
  includes Trigger previous values, Beat Pulse cell history, Filter state,
  Ringbuffer contents/phase, Meter history and Modulo Counter state. Exporter
  audio/video passes call that reset, and the Preferences action uses the same
  path so preview, export and manual reset cannot disagree.
- `Exporter::audioRouteIdentity` is the live-monitor invalidation key. It must
  include the `AudioRoute` classification as well as the terminal source,
  because rewiring between ADC and DAC can switch Source and Processed while the
  Audio Output and DAC ids remain unchanged. Separately,
  `evaluateAudioRegion` hashes the compiled region's node parameters, port
  schemas, links and processing order into the DAC window key; ADC source
  identity alone is insufficient and causes stale same-frame buffers.
- UI text goes through the atlas helpers: `ui::drawText`, `drawTextClipped`,
  `drawTextWrapped`/`textWrappedHeight`. Do not use CrystalGUI's
  `CguiDrawTextPro`; it renders thin strokes and wraps with a guessed line count.
- CrystalGUI draws the chrome buttons, but **the app owns their input**
  (`updateChromeInput` in `App.cpp` hit-tests the cached rects). Its event
  dispatch used to fire the wrong block's callback. Leave
  `canHandleMouseEvents = false` on chrome nodes.
- Text entry uses the one shared editor (`src/core/TextEdit.*` plus the glue in
  `Widgets.cpp`). A press that ends an edit must be followed by an
  `gEdit.active() && gEdit.id == id` check before the buffer is read, otherwise
  the field commits an empty string.
- A `Param` marked `multiline` (the Sticky Note's text) is edited with
  `ui::textArea`: the same shared editor, but Enter inserts a newline instead of
  finishing the edit, Up/Down walk the *wrapped* lines, and the box scrolls
  vertically with the caret. `layoutEditLines` is the single layout used by the
  drawing, the caret and mouse placement - keep them on it, or clicking will
  land between two different wrap models.
- Caret, selection and click x positions inside a wrapped line are measured from
  that line's own start (`editColumnX`), never from the buffer start: a caret on
  the second line otherwise inherits the width of the lines above it and is
  drawn off the box (that was "the caret moves down but not left after Enter").
- `TextEditKeys::allowNewlines` decides whether Enter finishes the edit or breaks
  the line, and whether a paste keeps its newlines; single-line fields still
  strip them. `TextEditState::remember`/`undo` give Ctrl+Z one step per typing
  run (consecutive typed characters share it) or per discrete edit, with the
  line break as its own step; the undo stack is capped at 64 entries.
- Any `ParamKind::File` parameter draws a Browse button under its path box; the
  dialog's `node-file` purpose writes the chosen path into
  `BrowserState::paramKey` on the selected node, using the parameter's `hint` as
  the extension filter.
- `Node::pushHistory` keeps the newest sample at the *back* of the buffer and
  `Node::historyAt` walks back from there (position 1 = newest, 0 = oldest).
  It used to index from the front, which mirrored every in-block diagram and
  made the digital meter's readout show the oldest retained sample.
- Audio preview: raylib streams through a double buffer.
  `SetAudioStreamBufferSizeDefault` sets the *sub-buffer* size and
  `UpdateAudioStream` must write exactly one sub-buffer (2048 frames) per call,
  primed after `PlayAudioStream`; anything shorter is zero-filled and sounds like
  periodic silence.
- Import decodes at the source sample rate and preserves 1..8 source channels.
  `ffmpeg::decodeAudioFloat` takes the target channel count explicitly; do not
  restore a hard-coded `-ac 2`. The 100 MB compressed-file guard is only the
  first check: `MediaMetadata.h` also estimates decoded 32-bit PCM and the shared
  decoder has a hard output-byte cap, because a small compressed file can expand
  to gigabytes of samples. Project-open refreshes duration/rate/channel/codec/
  bitrate/file-size with `applyMediaProbe` instead of trusting stale saved media
  metadata, while preserving the AAC conversion intent.
- Import decodes at the source sample rate. `chooseAudioEncoder`
  (`core/Project.cpp`) matches the export codec and bitrate to the source; PCM
  sources become FLAC inside Matroska (players otherwise output silence), and a
  source with no matching encoder is converted to AAC **in memory** and copied on
  export. That conversion is deferred (`prepareEmbeddedAudio`, App.cpp): it is
  planned on import/open and encoded on the first export whose container can mux
  it, because it costs seconds on a long file - measured at 6-7 s for the 48 s
  demo clip, against ~0.4 s for decode + analysis + peak - and neither browsing
  nor playback needs it. `project.audio.transcodedAac` is the saved *intent*;
  `AudioClip::hasTranscodedAudio()` is the bytes, which may not exist yet, so
  checks that only need the plan (the export quality reminder) use the flag.
- **Async audio loading** (Preferences, default on) moves decode + analysis +
  peak + timeline overview onto a worker (`UiState::AudioLoadTask`,
  `startAudioLoad`/`pollAudioLoad` in App.cpp). `core/AsyncJob.h` owns the future
  and keeps abandoned jobs alive until they finish; replacing a load must never
  join the old decoder on the UI thread. The main thread polls, hands the buffer
  to `AudioClip::adopt`, and then runs the completion step (`onDone`) -
  project-open and import each pass their own. While
  a load is in flight `UiState::audioLoading` greys the timeline and the preview
  (`ui::blockRegion` makes their widgets ignore the mouse, and the panels draw a
  "Loading audio..." overlay); play and export refuse to start. The loader never
  runs during an export, and the project's own path (`.pforge`) still installs
  the graph immediately - only the clip waits.
- Audio and Analysis are explicit data dependencies. Blocks must read
  `in[port]`, not fall back to `ctx.audio`, `ctx.analysis`, global feature
  uniforms, or a previously uploaded analysis texture. Shader files use
  `// @pf-ports v1` plus one JSON `// @pf-port` line per public input. Metadata is
  authoritative in declaration order and supplies the visible name, port type,
  stable binding and (for Scalars) required `min`/`max` plus optional
  `default`/`step`. Colour ports accept optional `#RRGGBB`/`#RRGGBBAA`
  defaults. Missing metadata uses the legacy source scanner; malformed
  metadata logs a warning and also falls back. The scanner ignores comments and
  quoted literals and recognizes spaced `uUser [ n ]`. Shader ports and controls
  are rebuilt from metadata, and unconnected Scalar/colour values are serialized
  as normal node parameters.
- `AnalysisData::coversTime` is the single validity check for a connected
  analysis. A window's valid span is `[originTime, originTime + duration)`;
  comparing a playhead directly to `duration` breaks every live FFT window whose
  origin is later in the clip and freezes processed Spectrum displays.
- The timeline audio overview maps each column through
  `Project::audioOverviewBucketAt`, using the same trim start as playback. A
  manual project duration shorter than the clip therefore zooms into the start
  of the waveform, while a longer duration leaves a flat post-audio tail;
  never stretch all overview buckets across the full timeline unconditionally.
- The Audio-rate planner builds independent components from Scalar-connected
  ADC/DAC nodes. Components can run at different rates, while one component that
  actually merges different sample-rate sources is an error.
  `Graph::lastAudioRateRegions*` and `Graph::lastAudioRateMs` are runtime
  diagnostics for logs. Scheduling condenses each component to one DAG node, so
  frame-rate processors between two ADC domains run in topological order rather
  than after both regions.
- Export always goes through `Exporter::buildCommand`. Quality options are
  per-family (`-crf` for x264/x265/SVT-AV1, `-cq` for NVENC, `-global_quality`
  for Quick Sync, `-qp_i/-qp_p` for AMF). Audio is padded to the explicit output
  duration and bounded with `-t`. GPU encoders are probed with
  `ffmpeg::canRunVideoEncoder` before a run, and
  `exportPathForContainer` keeps the file extension in step with the container.
- The export's soundtrack is **exclusively** the signal wired into `out.audio`.
  A direct link from `src.audio` muxes the media file with its matched encoder;
  any other source node must fill `Node::audioRenderOutput`/`audioRenderFrames`
  while the graph is evaluated forward (Dynamics, DAC). `Exporter` renders that
  path one video frame at a time with the renderer detached (so modulation still
  applies), writes it to a temporary 32-bit float WAV and muxes that; the render
  pass then reuses the same buffer through `audioRenderKey`. A missing or
  unconnected Audio Output exports no audio track. Keep the per-frame window
  logic contiguous so this path stays sample-exact, and keep `buildCommand`'s
  `audioSeek` at 0 for the rendered WAV (it already starts at the export offset).
  The per-frame collector owns its assembled samples and zero-fills any source
  gap after EOF, so fixed-duration videos keep a full-length soundtrack. Do not
  clamp `ctx.audioTime` in offline rendering. The video pass sets
  `EvalContext::audioOutputAlreadyRendered`; ADC/DAC components that cannot reach
  Video Output are then skipped instead of being rendered a second time.
  `buildCommand`'s `muteAudio` flag is what turns an empty override into `-an`;
  without it the empty path would fall back to the media file.
- Export progress carries separate `renderMs`, `readbackMs`, `pipeWriteMs` and
  `callbackMs` measurements. Use `pf_export_probe` to distinguish graph rendering,
  PBO completion, ffmpeg pipe backpressure and editor redraw cost; do not infer
  the bottleneck from overall GPU utilization alone.
- `Exporter::progressText` is the single label formatter for export progress.
  The processed-audio pre-pass reports sample throughput (`sps`, two decimals)
  and its ETA in seconds; video encoding continues to use frame FPS.
- Muxed exports use `apad=whole_dur=<video duration>` plus a matching output
  `-t`; do not restore bare `-af apad` with `-shortest`. That open-ended pair
  lets ffmpeg retain gigabytes of raw frames while NVENC falls behind and
  starves the render/readback chain.
- `Exporter::audioRoute` also reports `Source` for a **passthrough bridge**: a
  Unity ADC whose channels reach a DAC that feeds the Audio Output untouched.
  `passthroughSourcePort` walks each DAC input back and accepts only transparent
  blocks in between - `dbg.meter` passes its value through untouched, so a
  `ADC -> meters -> DAC` chain still qualifies - then requires the ADC to be
  Unity, its Audio input to be `src.audio`, and the channel count to match. The
  check is deliberately **structural**: it never looks at consumers, because a
  Spectrum Analyzer hanging off the DAC must keep reading the rendered graph
  (which always runs live, even when the muxing is skipped). The only measured
  condition is the conservative clamp guard (`MediaRef::peak <= 1`, derived and
  re-measured on import and project open because it is not saved). Dropping any
  condition silently changes the exported audio.
- Monitor playback follows the route live: `prepareMonitorAudio` starts
  `AudioClip::startLiveStream` for a processed chain and the app pushes the DAC
  window after every preview render, so rewiring the Audio Output or editing a
  parameter is heard on the next displayed frame. `Exporter::renderOutputAudio`
  remains the offline per-frame renderer used by export.
- Rendered Audio buffers are windows with their own absolute `startFrame`, not
  necessarily whole clips. When Dynamics receives a DAC window it must subtract
  the source `startFrame` before indexing samples or measuring loudness. Its
  cache key also excludes the growing source length; including that length made
  the offline pass restart Dynamics every frame. Keep both rules for any audio
  processor downstream of DAC or Dynamics, or the signal becomes silence.
- A node's rendered audio buffer is only valid for the pass that filled it.
  `Exporter::resetRenderedAudio` is called at the end of the audio pre-pass, at
  the end of a run and when the monitor starts a processed stream: an export
  leaves whole-track buffers whose windows the preview's reuse check would accept
  as fresh, and the monitor would then never be handed a new sample again (the
  app went silent after an export).
- The editor follows an export in its own indicators: `performExport` sets
  `state.playhead` from `ExportProgress::videoTime` (before the redraw throttle,
  so the bars show the frame actually rendering) and restores the previous
  playhead afterwards. Keep the closing `ExportProgress` call reporting
  `videoTime = end`, or the bar would jump back to zero on the last callback and
  a Self Reference capture records that glitch.
- The export also follows into `state.frameContext` (`time`, `frame`,
  `duration`, `audioTime` through `Project::audioTimeAt`, `audio`, `analysis`):
  the in-block previews read that context, so without it the Audio Source
  waveform and the LFO/automation pivots freeze at wherever the preview left
  them and a Self Reference capture of the mirror shows a static UI while the
  video moves. Any new in-block visual must read `state.frameContext` (not
  `GetTime()`) to get the same treatment.
- ADC descendants define **audio-rate regions**, not just ADC -> DAC paths.
  `buildAudioRatePlan` propagates sample rate through every enabled pure-Scalar
  branch whether or not it reaches a DAC, then pulls in pure-Scalar producers
  feeding those branches. DAC writes audio and terminates that branch;
  non-Scalar consumers are the downsampling boundary and run afterwards with
  the final sample of the video frame. Window producers (Spectrum Analyzer,
  Dynamics) keep frame-rate evaluation and hold their values inside a region.
  Regions are evaluated even while preview is paused, so parameter edits and
  published diagnostics stay live. `EvalContext::audioRate`/
  `audioSampleRate` and `rateOf()`/`dtOf()` are how rate-aware blocks pick
  timing; do not read `ctx.fps` directly in a block that can sit in a region.
- A rate-aware block's *visuals* follow the same rule: `evalSignalFilter`
  publishes the rate it ran with in `Node::runtimeState["filter.rate"]`, and
  `NodeVisuals::filterRate` (the response plot and the pivot drag) reads it,
  falling back to `ctx.fps` before the first evaluation. An in-block frequency
  axis drawn from `ctx.fps` would show a frame-rate Nyquist over an audio-rate
  signal. `runtimeState` is evaluation scratch - never serialise the key.
- ADC/DAC are multi-channel: the `channels` parameter (1..8, default 2) builds
  dynamic Scalar ports named left/right/ch3... via
  `Registry::applyChannelPorts` (`Node::dynamicOutputs` for ADC,
  `Node::dynamicInputs` for DAC). `Graph::evaluate` re-syncs them when the
  parameter changes and drops links to ports that no longer exist. A DAC
  channel with no link follows the first connected channel, so a legacy
  single-port chain stays dual-mono instead of losing a side.
- Audio sources inside a region are explicit: `sampleAdcNode` and `evalAdc`
  never fall back to `ctx.audio` when the Audio input is unconnected, because
  that is silence. Keep the graph walk tied to the actual Audio Output path.
- Audio-rate blocks must stay O(1) per sample. Ringbuffer keeps a
  `Node::ringValues` ring with `ringSum`/`ringHead` and only refreshes its
  visual history once per video frame; do not reintroduce per-sample O(N) sums
  or full-buffer shifts. Its `size` parameter is in samples outside a region
  and `sizeSeconds` is the active capacity at audio rate; the Inspector shows
  only the applicable slider. `ringPhase` is private typed state; the visible
  Phase offset parameter and appended modulation port shift the read position
  without following or replacing the advancing phase. Entering an audio region,
  or changing sample rate, resets the running phase to zero so newly connected
  buffers start together instead of inheriting an arbitrary video-rate phase.
  Dynamics uses a linear-domain static curve
  (`detector^exponent * factor`) instead of a log10 + pow pair per sample.
- The VU meter integrates the rectified signal with time-constant ballistics
  (`dtOf(ctx)` based, so it reads the same at 24 fps, 240 fps and inside an
  audio-rate region): ~100 ms rising and 0.3-1.2 s falling through the Release
  knob, with 0 VU at -18 dBFS. Digital and Waveform modes must stay raw - no
  averaging or release. Value graph fills the history area; Waveform draws only
  the signal line without the shaded fill. Both keep the history push at video
  rate inside a region.
- Dynamics applies pre-gain and post-gain outside the compressor's ballistics,
  so both must ramp across a rendered window (`DynamicsSettings::rampGains` with
  the `...DbStart` values `evalDynamics` keeps in `runtimeState`) whenever the
  window continues the previous one. A frame-rate modulation or slider move is
  otherwise a per-window gain step, which is audible as cracking. Threshold and
  ratio need no ramp because the detector/gain followers already smooth them.
- Resolution-modulating blocks must not reallocate targets per frame: Spectrum
  quantises the modulated scale and keeps its feedback texture at the base
  scale, and `Renderer::acquire` caps the target pool at 12 with LRU eviction.
- `fx.transform` reads its Matrix port as a 2D affine map: `uMatrix[row][column]`
  is exactly the row-major grid the Matrix block's Inspector shows, the top-left
  2x2 is the linear part and the translation is rows 0/1 of the 3rd column plus
  the 4th (so a 3x3 homogeneous grid and a 4x4 OpenGL-style grid both
  translate). Amount blends the matrix towards the identity and the scalars are
  a pre-offset applied before the matrix acts, which is what lets a rotation or
  scale pivot anywhere. The inverse mapping in the `transform` builtin and the
  README table describe the same layout - change both together.
- `assets/shaders` ships copy-me templates (`passthrough.glsl`, `scale.glsl`,
  `rotation.glsl`) beside the preset shaders and `bitcrush.glsl`, which
  demonstrates separate pre-jitter cell sampling and post-jitter placement,
  overlap ordering with opaque gaps, freeze/live randomness and wet/dry mixing.
  `modulo_counter.glsl` mirrors the counter ring with three colour controls,
  configurable annulus geometry, circle/polygon morphing and rounded Scalar
  modulus/value ports.
  Every bundled file declares its public interface with
  `@pf-port` comments; the selftest compiles all of them through the Shader block
  and checks their metadata. The Shader Inspector shows
  only the file selector, reload action and declared ports: Scalar/colour ports
  get value controls, other types get a name/type row. `scale` and feedback are
  internal state, not visible parameters; feedback turns on automatically when
  executable source references `uFeedback` or `pfFeedback`. Links remap by stable
  binding, so editing a display name does not break a saved cable.
- The **Picture** and **Textbox** blocks keep their GPU resources in the
  Renderer, not in core: `Renderer::picture` caches one texture per frame per
  block id (reloaded when the path changes, unloaded in `shutdown`), and
  `Renderer::textFont` caches custom .ttf atlases. The editor hands over the
  TTFs its own atlases are built from with `setDefaultFonts`, so a Textbox can
  rasterise at the size the video needs instead of upscaling a fixed atlas
  (CrystalGUI's font by default). Stills load through raylib first and ffmpeg is
  the fallback; `ffmpeg::decodeImageSequence` scales to the cap *before*
  decoding and bounds frames and bytes, because `-f rawvideo` is uncompressed -
  never feed it an unbounded image. Animated frames are picked with
  `ctx.time * file fps`, so preview and export show the same frame. The Textbox
  wraps text with its own small core-side wrapper (the UI one is not reachable
  from core) and always draws at least the first line, so a region shorter than
  one line still shows something.
- **Self Reference** (`render.selfref`) hands out `Renderer::screenCapture()`,
  the framebuffer the editor is currently drawing into. Keep the three
  properties that make it usable:
  *lazy*: `captureEditorFrame` (App.cpp) checks `graphNeedsScreenCapture` first
  and runs at most once per **video** frame (`UiState::lastCaptureFrame`), so the
  mirror moves at the project's frame rate instead of jittering with the display
  refresh; a graph without the block pays nothing and the export keeps its
  ~12 Hz progress redraw (when a mirror *is* present the export redraws every
  frame, which is what keeps the exported mirror smooth);
  *cheap*: `refreshScreenCapture` reuses one texture and blits framebuffer to
  framebuffer (no CPU readback), flipping the rows so v = 0 is the visual top
  like every other target, and it restores raylib's tracked FBO bindings;
  *stable*: the capture is taken **after** `drawEditor` and **before** the export
  dim/progress overlay, so the grey-out never enters the pipeline, and the block
  therefore trails the graph by one frame - that lag is what prevents the mirror
  from feeding back into itself, so do not "fix" it by capturing before the
  graph runs. During an export the preview pane is fed the frame the exporter
  just rendered, so the editor (and its mirror) shows the pipeline live. Export
  UI redraws are throttled to 30 Hz when a mirror exists and 10 Hz otherwise;
  swapping the full editor every exported frame serialized GPU readback and
  starved NVENC.
- **Hyper resolution** (`render.selfref`'s `hyper` parameter, 1..4) is what keeps
  a mirror sharp when a Transform zooms into it: `Graph::renderCaptureScale()`
  resolves the largest enabled Self Reference's factor and
  `captureEditorScaled` (App.cpp) draws the whole editor again into
  `UiState::editorTarget` at that multiple of the window, then blits that into
  the capture. Layout, `Theme::renderScale`, the canvas zoom (`ui::sWorld` is the
  world-space counterpart that deliberately ignores it) and the lazily loaded
  large font atlases all follow the factor, so the frame is the window's layout
  with more pixels. Two rules: the preview never runs this pass (it is export
  only, so the cost stays opt-in), and the chrome boxes are drawn by the app's own
  `drawChromeBoxes` rather than by CrystalGUI - the library's box element fills a
  window-sized quad (mirrored or dropped in a target of another size) and cannot
  batch, so every pass uses the app's boxes. `--shot` follows the factor too,
  which is how the pass can be inspected without an export.
- Layout metrics come in two kinds, each with its helper in Theme.h: logical
  (`ui::s`, GUI scale x render scale) and the graph's world space (`ui::sWorld`,
  GUI scale only - the canvas zoom carries the rest). `ui::pixelText` only undoes
  the render scale for text derived from already-scaled geometry. Panel offsets
  must follow GUI scale too; keeping them in raw pixels made the Inspector
  header and sections collide at high preference scaling.
  `visualFont`/`visualInset`/`visualHandle`/`visualStroke` scale their pixel
  clamps with the render scale for the same reason - a clamped font would stop
  growing while its block kept scaling.
- Geometry (`geom.primitives`) owns primitives only and must not read
  `ctx.audio`/`ctx.analysis`. Spectrum and waveform shapes are
  `render.spectrum` effects; `Project::fromJson` converts old Geometry shapes
  3..6 (Radial Bars, Bar Spectrum, Waveform Ring, Waveform Line) to the
  Spectrum element presets `radial_bars`/`bar_spectrum`/`waveform_ring`/
  `waveform_line`, which run the original `geometry::drawSpectrumElement` code
  and keep the old count/radius/thickness/spin/colour parameters. The migration
  remaps the old Scale input to the Spectrum Scale port and wires the project
  analyzer to the Analysis input. `remapGeometryShape` shifts the remaining
  primitive enum values (old 7..10 -> new 3..6). Keep `pf_migrate` in step, and
  never reintroduce Analysis/Audio inputs or global-analysis use in Geometry.
- Spectrum's preset decides the block's schema: `Registry::spectrumSchemaFor`
  builds the ports and Inspector parameters (shader presets add their own
  `uUser[i]` modulation ports, the Geometry elements add Rotation/X/Y/Position
  and shape parameters), and `Registry::applySpectrumPreset` rebuilds a node
  when the preset changes, preserving values of keys the new preset also has.
  `Graph::addNodeWithId` and `Project::fromJson` apply it on creation/load, and
  `Graph::evaluate` re-syncs it through `runtimeState["spectrum.preset"]`.
  Because links are index-based, the sync re-matches the node's input links by
  port name and drops the ones whose port is gone. Append new presets at the
  end of `Registry::spectrumPresetNames()` (shader effect indices must not
  shift), and make every per-preset shader parameter actually read its
  `uUser[slot]` (`pfParam(slot, fallback)` for positive-only values).
- The Spectrum waveform display maps +/-40 ms around the playhead across the
  whole bar. A whole-file source is sampled directly, but a live analysis (the
  analyzer of a processed chain) only carries one video frame of source at a
  time, so `Node::pushWaveHistory` accumulates the last ~0.12 s in the block's
  rolling `waveHistory` and the display maps that instead. Without it the
  preview showed a short window stretched (and, before the buffer was clipped,
  clamped to a flat line at both ends) while the export - whose rendered buffer
  covers the whole track - showed the full span. Keep the two paths producing
  the same window, and reset the ring when the incoming window does not
  continue it (a seek or a rewired source).
- DAC output buffers are prepared per video frame by `prepareDacBuffer`, which
  keeps the same `audioRenderKey` reuse/append rules as the exporter and never
  mutates a buffer currently streamed by the monitor. Rendered buffers record
  where their first sample sits with `AudioBuffer::startFrame`.
  `Value::carrier` remains only as the fallback for a DAC outside a detected
  region (a frame-rate Scalar applied to a waveform).
- The Spectrum Analyzer is input-driven: it emits no Analysis when its Audio
  port is unconnected, uses `ctx.analysis` only when that port is exactly the
  decoded clip and the playhead is inside its duration, and otherwise measures
  a live window with `analyzeWindow`. Past the source EOF it publishes silence;
  clamping to the last analysis frame made fixed-length videos keep reacting to
  stale audio.
  `analyzeWindow` ends at the current video frame's end, so the analysis matches
  the samples the region produced in the same evaluation. A processed input
  reaches this block one video frame at a time, which is shorter than the FFT
  window, so the analyzer first pushes what it receives into the node's
  `waveHistory` and analyses the last `fftSize` samples of that history: without
  it the preview zero-padded most of the window and a Frequency Band modulation
  read differently from the export, which sees the whole rendered buffer.
  `AnalysisData::originTime` maps that window in time, and
  `AnalysisData::source` feeds the Spectrum block's spectrum/waveform textures
  through `Renderer::uploadAnalysisTextures`. `analysisFrom` treats a connected
  Analysis port as authoritative instead of falling back to the project clip.
- Monitor playback follows the Audio Output live: `AudioClip::startLiveStream` /
  `pushLiveWindow` queue each video frame's rendered window. The sub-buffer is
  sized to at least one video frame's sample count *and* the real device
  sub-buffer (`detectStreamSubBufferFrames` probes it, because raylib silently
  raises a small request to the device period and zero-fills the remainder of
  every update); two sub-buffers are prefilled before playback so the device
  cannot drain the ring between video frames. The app pushes the DAC buffer right after
  `renderPreviewFrame`, and `catchUpLiveAudio` renders any project frames a slow
  display skipped, in order. The region quantises its window to `ctx.frame` so a
  high-refresh display reuses the same window instead of advancing stateful
  blocks several times per project frame. A frame-rate window producer that
  feeds the region (Dynamics) quantises the same way, otherwise every display
  tick restarts its buffer at a slightly later `startFrame` and the ADC reads
  past the end of it - which is audible as periodic zero-fills even though the
  export is clean. `pushLiveAudioWindow` streams the window of whichever node
  drives the Audio Output (DAC or Dynamics), matching the exporter's sink walk.
  Export still renders the same per-frame pass offline and muxes the resulting
  track.
- `Project::ensureAudioOutput` upgrades files saved before `out.audio` existed,
  wiring it to the end of the chain the old exporter followed; `pf_migrate`
  applies the same migration to files on disk. Keep both paths working whenever
  the Audio Output or the audio chain changes.
- `Project::resetToDefault(const ShaderLibrary *)` loads `template.pforge` next
  to the executable (with the current working directory as a second candidate):
  the template is the editable default pipeline used by startup and *File >
  New*. It clears `filePath` so the new document is unsaved, and the built-in
  pipeline remains the fallback when the template is missing or invalid.
  `newProject` passes the renderer's ShaderLibrary so Shader blocks derive their
  ports, and clears stale preview media when the template has no audio.
- Project files are JSON (`<name>.pforge`); a UTF-8 BOM is tolerated. Audio and
  video encoder choices are project metadata (`output.audioCodec`,
  `output.videoCodec`), so keep them round-tripping through `Project::toJson`/
  `fromJson`.
- Logging: `SetTraceLogLevel(LOG_WARNING)` is active, so use
  `TraceLog(LOG_WARNING, ...)` for anything a scripted run should be able to see.

### Audio stream sizing (raylib 5.6-dev, raudio 1.1, miniaudio 0.11)

PulseForge uses the CrystalGUI submodule's raylib (`raylib.h`: major 5, minor 6,
patch 0, `RAYLIB_VERSION "5.6-dev"`), whose audio layer is raudio 1.1 on
miniaudio 0.11. On Windows miniaudio selects **WASAPI shared mode** by default;
the device period is chosen by the OS/driver and is not exposed through
raylib's public API.

- `SetAudioStreamBufferSizeDefault(N)` only *requests* a sub-buffer size.
  `LoadAudioStream` allocates a 2x ring (`sizeInFrames = subBufferSize*2`) and
  raises `subBufferSize` to `AUDIO.System.device.playback.internalPeriodSizeInFrames`
  when `N` is smaller. `AudioStream.buffer` is opaque, so the effective size
  cannot be queried.
- `UpdateAudioStream(stream, data, frameCount)` copies `frameCount` frames into
  one sub-buffer and **zero-fills the remaining `subBufferSize - frameCount`**
  frames. Feeding a frame-sized chunk smaller than the real sub-buffer is
  audible as periodic silence and dropped audio; this was the October 2026
  preview bug.
- Measured on the development machine (44.1/48 kHz WASAPI): with a 1024-frame
  request, writing 1537 frames succeeds but 2049 warns `STREAM: Attempting to
  write too many frames to buffer`, so the real sub-buffer is ~1537-2048 frames
  (about 40 ms; ~1920 frames at 48 kHz). `detectStreamSubBufferFrames` in
  `src/dsp/AudioClip.cpp` exploits that warning: it installs a trace-log
  callback, loads throwaway streams with `defaultSize = 1`, binary-searches the
  largest writable frame count and caches the result per sample rate. If the
  warning text changes, it falls back to 16384 frames and logs a warning rather
  than feeding a too-small buffer.
- `AudioClip` streams at `max(one video frame's samples, detected device
  sub-buffer)`, prefills two sub-buffers for live playback and feeds exactly the
  detected size. The buffered (direct Audio Source) stream uses
  `max(2048, detected)` for the same reason.
- Do not "fix" an underrun by feeding smaller chunks (that zero-fills), and do
  not try to read `AudioStream.buffer` (it is not public). Re-measure the
  warning string and period handling when raylib/raudio/miniaudio is upgraded.
- **Device-wise config is not required.** The period is probed per process and
  sample rate, so another machine or output device adapts on first playback.
  Live playback re-probes on every Play (the buffered direct-source stream
  reuses the cached value), so switching the default output device while the
  app is running is picked up on the next Play. A user-facing buffer override
  could be added later, but correctness does not depend on a per-device table.

## Commits

Conventional commit subjects (`feat:`, `fix:`, `docs:`, `chore:`), one subsystem
per commit, no build output or generated media. `build/` and diagnostics are
already ignored by `.gitignore`. Update `README.md`/`AGENTS.md` in the commit
that changes the behaviour they describe.
