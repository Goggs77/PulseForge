# PulseForge

A programmable, lightweight, fast, audio-reactive video synthesiser. Load any audio file ffmpeg can
read, patch a flow graph of DSP, modulation, timing, shader and geometry blocks,
watch it render live, then export it to any container/codec ffmpeg supports.

![Project Example](./docs/Overlay.png)

## Developmental Notes

This project is built with deepseek-flash under manual supervision and tuning.
The GUI is unpolished but usable, at least.
I've not extensively experimented with the Shader block, let me know if there's bugs.
The app is still in early stages, so expect minor bugs and glitches.

## Contents

- [What it does](#what-it-does)
- [Requirements](#requirements)
- [Building](#building)
- [Running](#running)
- [The editor](#the-editor)
- [The block reference](#the-block-reference)
- [Writing shaders](#writing-shaders)
- [Exporting](#exporting)
- [Project files](#project-files)
- [How it works](#how-it-works)
- [Verification](#verification)

## What it does

- **Any\* input format.** Audio is decoded through ffmpeg, so wav/mp3/flac/ogg/
  m4a/opus/aiff/... all work, at any sample rate and with up to 8 channels. The clip is
  decoded once to 32-bit float for analysis and preview, **at the rate it was
  recorded at** (nothing is resampled on import). Files above 100 MB,
  192 kHz, or 512 MB of decoded 32-bit PCM are rejected with an explanation, and
  the export rate is a project setting that defaults to 48 kHz.
- **Imported audio keeps its quality.** The import sets the export encoder and
  bitrate to match the source (mp3 stays libmp3lame at the same kbps, flac stays
  flac, opus stays libopus in containers that carry it...). When this ffmpeg
  build has no encoder for the source, the decoded audio is converted to AAC
  **in memory** at the best bitrate the format carries and that stream is copied
  out during export, so nothing is encoded twice. The conversion itself is
  deferred to the first export that can mux the result: decoding and analysing an
  imported clip takes a fraction of a second, the AAC encode takes seconds, so
  neither importing nor opening a project pays for it.
- **Visualized Programmable pipeline.** A flow graph of blocks with typed ports.
  Connections are type-checked and cycles are rejected.
  A **Trigger** is a distinct graph-port intent but a Scalar alias at runtime, so
  trigger pulses can be mixed with ordinary Scalar nodes. Trigger inputs fire on
  the rising edge from `< 1` to `>= 1`.
- **GPU rendering.** Blocks render through OpenGL 3.3 render targets. Shader
  blocks run your own `.glsl` files, while Spectrum uses one of the built-in
  effects or one of the migrated Geometry elements (radial bars, bar spectrum,
  waveform ring, waveform line).
- **Real automation.** Every automation block owns a keyframed curve edited in
  the Inspector over an opaque waveform bed, with a unipolar (0..1) / bipolar
  (-1..1) switch, and drive any scalar input, including other modulation blocks.
- **Real export.** Frames are rendered off-screen at the project resolution and
  piped to ffmpeg as raw RGBA, so MP4/H.264, WebM/VP9, MKV, MOV and AVI all work
  with a single code path. The soundtrack is whatever is patched into the
  **Audio Output** terminal: a direct link from the Audio Source muxes the
  original file with its matched encoder, while a Dynamics, ADC/DAC or any
  other processing chain is rendered by the graph first. An unconnected Audio
  Output exports a silent video.
- **Drag and drop.** Drop an audio file or a `.pforge` project onto the window.
  Audio above 100 MB compressed, above 192 kHz, or above 512 MB decoded is
  refused with an explanation,
  I guess realtime for this kind of quality is absurd,
  but you can remove this for experiments.
- **Preferences.** A preferences dialog holds the theme palette and the GUI
  scaling factor, the async audio loading switch and the editor frame cap, next
  to the project's own information and metadata.

## Requirements

- Windows with an OpenGL 3.3 capable GPU (developed and verified on a GTX 1660 Ti).
- MinGW-w64 GCC 11 or newer or MSVC.
- CMake 3.20+ and Ninja.
- `ffmpeg` and `ffprobe` on `PATH` (the WinGet build is picked up automatically).
- [CrystalGUI](https://github.com/anstropleuton/crystalgui) sources, including
  its raylib submodule. The build looks for `third_party/crystalgui` first and
  then for the sibling checkout `../crystalgui`.

## Building

You may want to install FFMpeg and FFProbe first if you haven't.

```powershell
cd build
cmake -S .. -B . -G Ninja
cmake --build . --parallel
```

The executable lands in `build/bin/PulseForge.exe`. The post-build step copies
`assets/` (shader presets), `templates/` (project templates) and the CrystalGUI `resource/` folder (fonts and the
box shader) next to it, because CrystalGUI resolves those relative to the
working directory.

Useful cache options:

| Option | Default | Meaning |
| --- | --- | --- |
| `CRYSTALGUI_DIR` | `../crystalgui` | Where the CrystalGUI checkout lives |
| `PF_BUILD_APP` | `ON` | Build the editor |
| `PF_BUILD_TOOLS` | `ON` | Build the diagnostic tools (`pf_selftest`, `pf_probe`, `pf_stage`) |

## Running

The editor prints its version banner and the time the binary was built when it
starts (the `build_stamp` build step refreshes that stamp on every build).

```powershell
cd build/bin
./PulseForge.exe                     # start empty, then load audio
./PulseForge.exe yourTrack.flac          # start with audio loaded
./PulseForge.exe project.pforge      # open a saved project
./PulseForge.exe --shot out.png track.wav           # off-screen capture of the editor
./PulseForge.exe --size 2560x1440 --shot ui.png     # capture at a specific size
./PulseForge.exe --shot panel.png --shot-rect 0,80,640,480  # capture a region
```

The `--shot` mode renders the whole editor into an off-screen target and writes
a PNG, which is how the UI is regression-checked without a human at the screen;
`--hidden` keeps the window out of the way and `--size WxH` picks the capture
resolution. `--shot-frames N` and `--shot-delay S` decide how long to wait
before capturing (useful when the layout is being exercised). The optional
`--shot-rect X,Y,W,H` crops the result using final screenshot pixels with a
top-left origin; when omitted, the full capture is written. The rectangle is
clamped to the captured image.

The window opens at a size derived from the monitor - on a 2560x1440 display
it opens at 2201x1267, centred. Everything in the layout is recomputed from the
window size every frame, so dragging the window edge reflows the editor live:
2K and 4K screens simply get more canvas, a bigger preview and a taller
inspector.

Startup and **File > New** load `template.pforge` from next to
`PulseForge.exe` (or the working directory and the `templates/`) when it exists, so the default
pipeline can be edited without rebuilding. If the template is missing or
invalid, the built-in demo pipeline is used instead.

## The editor

<img width="2550" height="1384" alt="image" src="https://github.com/user-attachments/assets/6ddb7960-de6d-4af4-bacc-06f1f930f17b" />

Interaction:

- **Palette** - click a block to add it to the canvas.
- **Canvas** - drag a block by its header, drag from an output port to an input
  port of the same colour (Scalar and Trigger are interchangeable), right-click
  an input port to disconnect,
  wheel to zoom, middle-drag (or space+drag) to pan, `Del` to delete the
  selected block. Blocks that carry a live signal draw it in their own body:

  | Block | In-block display |
  | --- | --- |
  | Audio Source | 0.1 s waveform window following the playhead |
  | Spectrum Analyzer | logarithmic spectrum, dry signal behind, gained + gated signal in front |
  | Frequency Band | scrolling input/output bar with current-value markers |
  | LFO | one cycle of the waveform with a pivot travelling along it |
  | Automation | the keyframed curve with a pivot travelling along it |
  | Modulo Counter | a ring divided into *Modulus* sections with the active value highlighted |

  The previews read the same analysis and evaluation results the renderer uses,
  so what they show is what drives the video. They are deliberately cheap: the
  spectrum is reduced to 64 columns, the band keeps a 48 sample history, curves
  are sampled at 72 points, and each series is emitted as a single batched draw.
- **Preview** - play/pause, stop, loop, and a resolution scale that only affects
  the interactive preview, never the export.
- **Timeline** - click/drag in the ruler or waveform to scrub. Every Automation
  gets a scrolling lane that graphs its curve and keys; Loop repeats are shown,
  and Slice gains two frame-snapped Start/Finish handles.
- **Inspector** - with a block selected it shows that block's parameters grouped
  by section; with nothing selected it shows project metadata (resolution, frame
  rate, duration, output format) and the audio file. Resolution uses exact
  numeric entry rather than sliders. `Automation` blocks show their curve over
  the corresponding audio section: click to add a key, drag to move (a key stops
  at the key before and after it, so a drag never reorders the curve), and
  right-click a key to edit its exact time/value, delete it, or choose the
  incoming segment's easing. Easing families are Linear, Quadratic, Cubic, Sine,
  Exponential and Spring (plus Step for legacy projects), with IN, OUT and INOUT
  modes where applicable.

Shortcuts: `Space` play/pause, `Ctrl+S` save, `Ctrl+O` open, `Ctrl+N` new,
`Ctrl+E` export, `Ctrl+,` (or `F2`) preferences, `Del` delete block,
`F5` reload shaders from disk, `H` help.

The window title shows the project name and adds `*` while there are unsaved
changes.

### Preferences

The **Prefs** button (or `Ctrl+,`) opens a dialog with:

- **Theme palette** - Immaterial is the default; Dark and Light are also built
  in. *New palette* copies the active colours into a user palette; its 16 colour
  fields use the same HSV picker as block colours. User palettes are saved as a
  dictionary in `pulseforge_preferences.json`.
- **GUI scaling** - 0.75x to 2x. Every widget metric, panel size and label is
  multiplied by it, which is also the knob for making the text larger or
  smaller.
- **Snap dragged blocks to grid** - on by default. Block edge/centre alignment
  and nearby adjacency snapping still run when this is off; holding **Alt**
  temporarily bypasses every block snap.
- **Async audio loading** - on by default. Decoding, analysing and measuring an
  imported clip happens on a worker thread, so the graph appears immediately and
  the timeline and the preview stay greyed out ("Loading audio...") until the
  clip is ready. Dropping another file abandons the old decode without waiting
  for it. Turn it off to load inline instead.
- **Live audio routing** - Source/Processed/Silent routing and ADC/DAC topology
  changes are reclassified while transport runs. Rewiring between ADC and DAC
  restarts only the monitor source needed by the new route and resumes at the
  current playhead; stopping playback is not required.
- **Editor frame cap** - 0 to 240 fps, 60 by default. The editor redraws itself
  every frame (it is immediate mode), so this is the knob that decides how much
  CPU and GPU it may spend; 0 lets it run as fast as its work allows.
- **Block state** - *Reset all state* pauses playback, clears Ringbuffer contents
  and phase, Filter memory, Trigger edge history, Beat Pulse history, Modulo
  Counter values, meter histories and renderer feedback. Parameters and unsaved
  project edits are preserved.
- **Project information and metadata** - project name, target resolution,
  target frame rate, duration (following the audio or fixed), output container,
  codec pair, quality (CRF), audio bitrate, output sample rate (48 kHz by
  default) and encoder preset.

Appearance settings are written to `pulseforge_preferences.json` next to the
executable when *Save preferences* is pressed. The list is taller than the
dialog at the default GUI scaling, so it scrolls (wheel or the bar on the right)
while the Save and Close buttons stay pinned at the bottom.

The selected palette is stored as `themePalette`; user palettes live under
`themePalettes`, keyed by name. The legacy `defaultDarkTheme` field is still
written and is migrated to Dark or Light when an older preferences file is
opened.

### Editor behaviour worth knowing

- **Sliders** can be dragged, or **double-clicked** to type an exact value.
  Whatever you enter is clamped to the slider's range and the handle jumps to
  match. Pointer drags use each slider's normalized percentage detents; hold
  **Alt** while dragging for the unsnapped value. Typed values always bypass the
  detents. Logarithmic frequency sliders snap in their log-scaled position
  rather than in raw Hz.
- **Knobs** are compact rotary controls with a title above the dial and an exact
  value box below it. Drag vertically on the dial to change the value: up
  increases and down decreases. The pointer is hidden during the drag, other
  controls stay inactive, and releasing restores the pointer at its original
  position. Double-click a knob to restore its block default.
- **Dragged blocks** align their edges and centres to nearby blocks, snap to
  consistent nearby spacing, and fall back to the 32-unit canvas grid when it
  is enabled. A block-derived snap disables the grid for the whole position so
  the axes cannot jump between two different snap systems. Dragged Groups ignore
  their own children as snap targets. Hold **Alt** while dragging to suspend
  snapping.
- **Text boxes** edit like a normal field (caret, selection, word jumps,
  clipboard) and **Ctrl+Z** undoes a typing run or a discrete edit. The Sticky
  Note's box is multi-line: Enter breaks a line, Up/Down move across the wrapped
  lines, and pasted text keeps its line breaks.
- **File parameters have a Browse button** right under the path box (a picture, a
  font, a shader), using that parameter's own extension filter; the Shader block
  still has *Reload shaders* for a file you edited on disk.
- **Frequency sliders are logarithmic**: the Low/High Hz controls in Frequency
  Band map the track the way the ear and the analysis bands divide the
  spectrum, and their readouts are whole Hz instead of scientific notation.
- **GPU encoding is available per project**: the Output section's *Video* row
  lists the encoders this ffmpeg build carries for the chosen container, with
  the GPU families marked (NVENC, Quick Sync, AMF) next to the CPU ones. The
  choice is stored in the project file (`output.videoCodec`) and each family
  gets the right quality options (CRF for x264/x265/SVT-AV1, `-cq` for NVENC,
  `-global_quality` for Quick Sync, `-qp_i/-qp_p` for AMF). Before a GPU export
  starts the encoder is probed once; if the machine cannot run it, you are
  offered the software fallback instead of a failed render.
- **The audio encoder is a project setting too**: the Output section's *Audio*
  row offers the encoders the container can mux and this ffmpeg build carries
  (AAC, Opus, Vorbis, FLAC, ALAC, MP3, AC-3, E-AC-3, PCM). Importing audio picks
  the matching encoder automatically - with one exception: a PCM file imported
  into a Matroska project becomes **FLAC** instead of raw PCM, because many
  players decode PCM-in-MKV to silence (and it is twice the size). Matroska now
  defaults to AAC for the same compatibility reason; FLAC and Opus are one click
  away when you want them.
- **Dropdown lists** scroll with the wheel and show a scroll bar when the
  enumeration is longer than the box; options never spill outside it. The row
  of the current value is marked when the list opens, so the marker is never
  the pick of another dropdown.
- **While a dialog or list is open**, everything behind it stops responding to
  clicks and hover, including the CrystalGUI chrome buttons.
- **Preview playback follows the Audio Output**: a direct link from the Audio
  Source streams the decoded clip, a processed chain (Dynamics, ADC -> DAC, ...)
  is rendered live one video frame at a time and streamed in sub-buffers sized
  to the larger of one video frame and the real device period (detected once; two
  are prefilled before playback), and an unconnected Audio Output plays silence
  while the video keeps running. The audio chain follows
  the video frame clock, so rewiring the graph or moving a slider is heard
  immediately and the Spectrum Analyzer analyses the same freshly rendered
  window; a slow display has the skipped frames rendered in order so the stream
  stays continuous, and seeking or looping restarts it at the new position.
- **Starting an export reminds you** when the configured audio bitrate is far
  below the imported file (below 80%), with the source and target rates spelled
  out; *Continue* renders anyway and *Cancel* returns to the dialog.
- **Inspector descriptions** are drawn with the same atlas-backed font as the
  rest of the UI and wrap to the panel width, with the height measured instead
  of estimated - they stay readable (and complete) at every GUI scale. The same
  applies to dialog messages and the help overlay, which scrolls when it does
  not fit.
- **Color fields** open an HSV picker: a hue/saturation wheel with a pivot, a
  black-to-full-value bar with its own pivot, and RGB/HSV boxes underneath that
  stay in sync with the pivots in both directions. *Select* keeps the colour,
  *Cancel* (or Escape) restores the previous one, and clicking anywhere else
  behaves like *Select*.
- **Vector ports widen automatically**: a Vector2 or Vector3 output can be
  plugged into a Vector4 input, with the missing components filled with 0, and
  Vector2 into Vector3 the same way.

## The block reference

### Source

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| Audio Source | - | Audio | Emits the project's decoded clip |

### Timing

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| Time Source | - | Time, Frame, Progress, Beat | Video timing: seconds, frame index, 0..1 progress, beat phase |
| Beat Pulse | Tempo, Decay, Offset | Pulse, Trigger | Decaying envelope plus a one-evaluation Trigger on each musical division; the tempo input shifts the rate by octaves, decay scales and offset nudges the phase (0.25 s per unit) |

### DSP

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| Spectrum Analyzer | Audio | Analysis, Level, Onset, Bass, Mid, Treble | Analyses its own Audio input: the imported clip uses its whole-file analysis, a processed stream (Dynamics, DAC, ...) is measured live every frame, and an unconnected input outputs silence |
| Frequency Band | Analysis | Value | Log-frequency range with average/peak/sum, shaping and attack/release |
| Envelope Follower | Scalar | Scalar | Attack/release, threshold, gain, floor |
| Curve / Remap | Scalar | Scalar | Input range to output range with power, smoothstep and clamping |
| Dynamics | Audio, Pre-gain, Threshold, Ratio, Attack, Release, Post-gain | Audio | Zero-latency single-band compressor / downward expander with an optional 0 dBFS limiter (Hard Clip or Soft Clip and independent attack/release). The block draws dry and wet loudness in a 4:3 dBFS graph; the modulation ports follow the usual conventions (levels scale by `1 + input`, threshold adds 24 dB per unit, times shift by octaves). Pre-gain and Post-gain ramp from the value the previous window ended on, so a modulation step is a continuous amplitude change instead of a click |
| ADC | Audio | left, right, ... | Starts an audio-rate region: every downstream Scalar branch processes each audio sample, even when it does not reach a DAC. Non-Scalar consumers receive the final sample at video rate. `Channels` defaults to 2 (left/right) and can be 1..8 |
| DAC | left, right, ... | Audio | Converts per-channel Scalar streams back to Audio at the audio rate and terminates its sample-rate branch. An unconnected channel follows the first connected one, so legacy single-port chains stay dual-mono. `Channels` defaults to 2 |

### Math

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| Constant | - | Scalar | Fixed value |
| Arithmetic | A, B | Result | add, subtract, multiply, divide, min, max, modulo, with gain/offset |
| Lerp | A, B, Factor | Out | Mixes two Scalars (0 = A, 1 = B). Each port falls back to its Inspector value when nothing is connected, so it works as a constant, a crossfader or a modulation target |
| Clamp | In, Min, Max | Out | Restricts a Scalar to a range, -1..1 by default. Min/Max accept their own inputs, are ordered (a Min above Max still works) and fall back to the Inspector |
| Power | Base, Exponent | Result | Negative bases keep their sign instead of becoming NaN |
| Exponential | X | Result | e^x, 2^x or 10^x |
| Logarithm | X | Result | ln, log2 or log10, with an input floor |
| Trigonometry | X | Sin, Cos, Tan | radians/turns/degrees, frequency and phase |
| Hyperbolic | X | Sinh, Cosh, Tanh | tanh doubles as a soft clipper |
| Inverse Trig | X | Asin, Acos, Atan | input clamped for arcsin/arccos, output in radians/turns/degrees |
| Vector2 | X, Y | Vector2, X, Y | components are also exposed as scalars |
| Vector3 | X, Y, Z | Vector3, X, Y, Z | |
| Vector4 | X, Y, Z, W | Vector4, X, Y, Z, W | |
| Matrix | Row 0..3 (Vector4) | Matrix | 2x2, 3x3 or 4x4, edited as a grid of numeric boxes; a connected Vector4 row overwrites that row |
| Determinant | Matrix | Determinant, Trace | of the top-left 2x2/3x3/4x4 block |

Arithmetic, Automation, Matrix and Determinant show a symbol in the middle of
their block (`+`, `-`, `x`, `/`, `<=`, `>=`, `%`, `0..1`, `+/-`, `3x3`) so the
pipeline can be read without opening the inspector.

The output stage of Arithmetic, Power, Exponential and Logarithm is gain and
offset only: they do not bound their result. Bound a signal with the **Clamp**
block, whose Min and Max accept modulation of their own.

Vector and matrix outputs are consumed by the `uVector2/3/4` and `uMatrix`
inputs of a **Shader** block whose file declares them, and by the **Position**
input on **Geometry**.

### Modulation

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| LFO | Phase, Frequency, Amplitude, Offset | Value | sine/triangle/saw/square/random, free-running or tempo-synced; the frequency input shifts by octaves, amplitude scales and offset is added |
| Noise | - | Scalar | Value noise, sample & hold or pink-ish, 0..1. It is a Modulation source because its implicit time/random state means it is not a pure Math function |
| Automation | Depth, Offset | Value | Keyframed curve edited in the Inspector; unipolar 0..1 or bipolar -1..1, with modulatable depth/offset. The curve is drawn over the matching audio section. Every automation has a timeline lane showing its curve and keys: full-timeline curves span the ruler, Loop shows repeated cycles, and Slice draws a colour-coded Start..Finish window with two draggable handles. Before Start the output holds the curve's first value, after Finish its last one, and a Start dragged past the Finish plays the curve backwards. Slice takes precedence over Loop |
| Amount / VCA | In, Amount, Gain, Offset | Out | Crossfades the dry input with a wet chain: Gain in dB (`-96 dB` acts as `-inf`, maximum `+36 dB`), a blend towards signed `cbrt(x)`, offset, then optional quantising. Amount `0` is fully dry and `1` fully wet; Gain and Offset only affect the wet branch |
| Ringbuffer | In, Speed, Phase offset, Clean, Reset Phase | Input, Average, Buffer | Records the scalar into an O(1) loop buffer. At video rate *Size* is 2..1024 samples; on an ADC-driven branch it switches to *Size (s)* and allocates `seconds x sample rate`. *Speed* is loops/second with octave modulation; *Phase offset* shifts the read head. Clean zeroes and restarts the stored signal; Reset Phase sets the internal read phase to zero while leaving Inspector parameters untouched |
| Signal Filter | In, Cutoff, Resonance, Impulse | Out | Zero-latency RBJ biquad in low pass, high pass or band pass. On ADC-driven branches it processes every audio sample; outside one it filters modulation at video rate. Triggering Impulse adds +1 to exactly one filtered sample, giving the filter's discrete impulse response |
| Modulo Counter | Step | Value | Retains an integer in `0..modulus-1`. A rising Trigger edge adds one and wraps at the Inspector-only *Modulus* value (2..64). The block draws the modulus as ring sections with the current integer in the centre |

Modulated parameters are live: the inspector handles (and the Signal Filter's
response plot, the Ringbuffer's read marker, and so on) follow the value the block
actually used, so an LFO visibly moves the control it is patched into. Dragging a
slider shows its base value while the drag lasts, then returns to the modulated
readout. The Signal Filter's plot follows the rate as well as the value: its
frequency axis and pivot use the rate the filter last ran with, not the frame rate.

### Debug

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| VU / Digital Meter | In | Out | Pure pass-through. The **VU** mode is an averaging meter with analog ballistics: the rectified signal is integrated (about 100 ms up, 300 ms down, stretched to ~1.2 s by the Release knob) with 0 VU = **-18 dBFS** and a peak-hold tick. **Value graph** ignores the release and draws the raw signal and filled area; **Waveform** draws the same raw history as a line without the shaded area |
| Guard | In | Out, NaN, +Inf, -Inf | Silences non-finite scalars: NaN and +/-Inf become 0. Three lamps flash for +Inf, -Inf and NaN. The matching Trigger outputs stay at 1 while that abnormal value is present and 0 otherwise |

### Render

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| Spectrum | per preset (see below) | Image | Draws the analysis with a built-in shader effect or a migrated Geometry element. Every preset has its own ports and Inspector parameters; changing the preset rebuilds both and re-matches the input links by port name. Scale is quantised and feedback stays at the base resolution, so a modulating Scale does not reallocate the render/feedback targets every frame |
| Shader | declared by `@pf-port` metadata | Image | Applies a `.glsl` file to the incoming image. Its named, typed ports and Scalar ranges come from serialized comments; files without valid metadata use the executable uniforms as a legacy fallback. Compile errors are reported on the block |
| Blend | A, B, Opacity | Image | Cross fade, add, screen, multiply, difference, standard overlay, min and max. Overlay is the default; Opacity blends towards B or the selected effect, and a connected Scalar port overrides the slider |
| Morph Mask | Convex S, Scale, Smoothen S, Interpolation, Boundary thickness, Blur | Image | Generates a closed cubic point/tangent region with convexity, scale, tangent smoothness, adjustable interpolation resolution, three colours and post-blur. The Inspector edits anchors/tangent handles and uses compact knob grids for numeric controls; the region itself has no input port |
| Post FX | Image, 8 scalars | Image | Bloom, chromatic aberration, vignette, grain, scanlines, feedback, saturation, hue |
| Transform | Image, Matrix, Amount, Offset X/Y | Image | Applies a Matrix as a 2D affine transform: the top-left 2x2 is the linear part, rows 0/1 of the 3rd column are the translation (the 4th column of a 4x4 grid works too). Amount blends the matrix towards the identity and the pre-offset moves the image before the matrix acts, so a rotation or scale pivots anywhere; areas sampling outside the source fade to black |
| Picture | Aspect, Width, Opacity | Image | Draws a picture file centred in the frame. `Raw` keeps the file's own pixel size, `Preserve height` / `Preserve width` fit the block's aspect ratio without distorting and `Stretch` forces the region. Aspect (width/height), Width (fraction of the frame) and Opacity are Scalar inputs as well as Inspector values. Stills (png, jpg, bmp, tga, psd, hdr, pnm, ...) load through raylib; gif/apng/webp are decoded frame by frame with ffmpeg and loop at the file's own rate, capped at 2048 px and 96 frames |
| Textbox | Layer, Fg opacity, Bg opacity | Image | Draws text inside a region of the frame (X/Y/W/H as fractions) over the optional Layer image. The font is the editor's CrystalGUI font unless a .ttf/.otf is picked, and both the foreground and background colours carry their own opacity, each with a Scalar input |
| Self Reference | - | Image | The editor's own window as an Image, trailing the graph by one frame to prevent feedback. Preview updates once per video frame; export updates the editor capture at up to 30 Hz so a large mirror cannot starve NVENC. During an export the dimmed progress overlay is deliberately left out of the capture. *Hyper resolution for export* (1..4) renders the whole editor at that multiple of the window size, so a Transform that zooms into the mirror keeps its detail; the preview never pays that extra pass |
| Geometry | Layer, Scale, Rotation, X, Y | Image | Primitives only: circle, ring, polygon grid, sparks, orbit, text. Spectrum and waveform visuals live in the Spectrum block; old projects with those Geometry shapes migrate to the matching Spectrum elements on load, parameters included |

**Morph Mask** stores up to 12 ordered anchors and one tangent vector per anchor.
The Inspector shows the evaluated closed boundary plus draggable anchor/tangent
handles and Add/Delete point actions. `Convex S` blends every anchor toward the
geometry's filtered convex hull while preserving point count and leaving tangent
vectors untouched. Near-duplicate vertices, short edges and collinear spurs are
ignored, and the hull is resampled as a same-count ring so pinched shapes such as
two lobes sharing a vertex stay convex. `Scale` then scales anchors and tangent
vectors around the geometry or screen centre; `Smoothen S` scales tangent influence
during the closed cubic interpolation, with zero producing straight segments.
`Interpolation smoothness` selects 1 to 100 segments per anchor-to-anchor
interpolation. The numeric morph, boundary-thickness and blur values have Scalar
modulation ports; the region itself does not. Those numeric controls use compact
knobs, with the four morph knobs arranged side by side. The rendered mask uses separate
interior/exterior colours, an optional coloured boundary with pixel thickness,
and a two-pass Gaussian blur. Self-intersecting borders are filled with even-odd
coverage using a stencil-inversion parity mask, so crossing loops do not leave
uncovered regions.

### Output

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| Video Output | Image | - | Terminal block; whatever reaches it is previewed and exported |
| Audio Output | Audio | - | Terminal block; the signal connected here is the only audio the export carries. Unconnected exports a silent video |

### Sorting

| Block | Inputs | Outputs | Notes |
| --- | --- | --- | --- |
| Sticky Note | - | - | A note with no ports and no effect on the render. Its text is edited in a large wrapped box in the Inspector (Enter breaks a line), and the block grows with the text - never smaller than its default size |
| Group | - | - | Owns blocks: drop one inside to add it (the frame highlights while you drag over it), drag it out to remove it. Members are re-arranged in layers that follow the chain and move with the frame; `Depth tolerance` merges that many neighbouring depths into one layer, and groups cannot be nested |
| Pure Function | typed input/output pairs | corresponding typed outputs | An acyclic Math container with internal Scalar `Input` and `Output` blocks. Drag a Scalar, Vector2/3/4, Matrix or Color port onto **Drag here to apply function** to add a matching pair. The value is unpacked into components, every component runs through the internal Math graph, and the results are repacked. Dragging an SDT input to the reserved target creates the opposite consumer pair. Removing an input link removes its paired output and outgoing links; removing output links keeps the pair |

Sorting blocks draw as greyscale cards instead of a category colour: a light
card with deep grey text on the dark theme, a dark card with light grey text on
the light theme. A Group keeps the translucent container look (a quarter
transparent heading over a semi transparent body) so its frame never hides the
pipeline; a Sticky Note's card is almost opaque, because a comment has to stay
readable in either theme.

The Group's arrangement is derived from the graph, not from where the blocks
happened to sit:

- a block's **depth** is its longest flow rank after feedback cycles are
  collapsed into strongly connected components. The walk covers the whole graph,
  including paths entering and leaving the group;
- each depth that actually occurs is one **column**, left to right, and empty
  depths are compacted away; `Depth tolerance` widens a layer to
  `tolerance + 1` consecutive depths (0 and 1 share a layer at 1, then 2 and 3),
  which never cascades the way a transitive merge would;
- internal links and paths through blocks outside the Group form stable visual
  clusters, keeping related branches together and ordering upstream clusters
  before downstream ones;
- rows inside a column are sorted by cluster, then depth, then the existing
  member-list order. Breaking a connection can merge or split clusters without
  reversing unrelated members or changing any graph/block IDs;
- the frame is sized from the arranged members, so it grows and shrinks with
  them, and the member list heals itself: a deleted block, a nested group or an
  id already claimed by another group is dropped from the `Members` text.

**Pure Function** uses the same derived layout but is a semantic boundary, not
just a visual container. Its two permanent internal Scalar blocks are `Input`
(one output) and `Output` (one input-only sink); only Math-category blocks can join, and Noise lives under
Modulation so it cannot introduce implicit time or random state. Scalar values
use one lane, Vector2/3/4 use two/three/four lanes, Color uses four normalized
RGBA lanes, and Matrix uses sixteen row-major lanes. Each lane evaluates the same
Input -> Math -> Output graph, then the matching external pair repacks the result.
Feedback is rejected across both the internal Math graph and the container
boundary; no implicit one-frame or one-sample delay exists.

Overlapping blocks layer by their id - the block added later draws on top, and
that includes its in-block visual (a spectrum, a meter, a curve) and its footer:
they are clipped behind any block that layers above them instead of always
painting over every other block's body. A Group's frame is a container, so it
draws just below its lowest-numbered member: it stays behind everything it owns,
and two overlapping groups layer by their members' ids rather than by the ids of
the groups themselves.

## Writing shaders

The **Shader** block points at a `.glsl` file (the file picker in the inspector
writes the path into the block) and applies it to the incoming image. A shader
declares its public interface with serialized comments:

```glsl
// @pf-ports v1
// @pf-port {"name":"Image","type":"image","binding":"uPrev"}
// @pf-port {"name":"Audio analysis","type":"analysis","binding":"analysis"}
// @pf-port {"name":"Zoom","type":"scalar","binding":"uUser[0]","min":0.25,"max":4,"default":1,"step":0.01}
// @pf-port {"name":"Tint","type":"color","binding":"uColorA"}
```

The block uses those declarations in order for the graph port labels and the
Inspector. Scalar ports become sliders with the specified `min`, `max`, optional
`default` and `step`; colour ports use the existing colour picker and accept an
optional `#RRGGBB` or `#RRGGBBAA` default. Image,
Analysis, vector and matrix ports show their name and type without creating
unused value controls. Supported types are `image`, `analysis`, `scalar`,
`color`, `vec2`, `vec3`, `vec4` and `matrix`.

`@pf-ports v1` marks the file as metadata-driven. A file may declare that marker
with no port lines to expose no inputs. Files with no marker fall back to the
old scanner, which discovers executable references to `uPrev`, `uInput2`,
`uUser[0..7]`, `uColorA/B`, `uVector2/3/4`, `uMatrix`, analysis uniforms and
`uBeat`. Malformed metadata also falls back to that scanner and reports a
warning instead of breaking the block.

Changing the file (or pressing *Reload shaders*) rebuilds the ports and their
Inspector controls. Links are remapped by their stable `binding`, so changing a
display name does not detach a cable. Shader feedback is enabled automatically
when executable source references `uFeedback` or `pfFeedback`; there is no
standalone feedback toggle. Project schema version 3 saves metadata-driven port
indexes; older projects have their inferred Shader port indexes migrated to the
new bindings before connections are loaded.

If the file does **not** start with `#version`, the PulseForge preamble is
prepended, so the body only needs a `main()` that writes `finalColor`.

Three ready-to-copy templates live in `assets/shaders`: `passthrough.glsl`
(documents the preamble), `scale.glsl` (zooms about the centre through
`uUser[0]`) and `rotation.glsl` (spins about the centre, aspect-corrected,
through `uUser[0]`). Pick one in a Shader block and its `uUser[0]` port shows up
for modulation.

`assets/shaders/bitcrush.glsl` is a complete metadata-driven effect as well:
it divides the incoming image into independently sampled cells. Pre-jitter moves
the dry-image sample point inside each cell; post-jitter moves the resulting
coloured cell in output space so cells can overlap or leave opaque gaps. It can
freeze or animate both random patterns and cross-fades the crushed result over
the dry image.

`assets/shaders/modulo_counter.glsl` renders the segmented Modulo Counter ring
as a standalone image. Its background, inactive/active colours, inner radius,
thickness and circle-to-polygon morph are all configurable; modulus and current
value remain Scalar modulation ports and are rounded before rendering.

```glsl
// assets/shaders/my_effect.glsl
// @pf-ports v1
// @pf-port {"name":"Image","type":"image","binding":"uPrev"}
// @pf-port {"name":"Audio analysis","type":"analysis","binding":"analysis"}
// @pf-port {"name":"Drive","type":"scalar","binding":"uUser[0]","min":0,"max":1,"default":0.25}
// @pf-port {"name":"Deep","type":"color","binding":"uColorA"}
// @pf-port {"name":"Bright","type":"color","binding":"uColorB"}
void main() {
    vec2 uv = pfUv();                       // (0,0) top-left, (1,1) bottom-right
    vec3 src = pfPrev(uv).rgb;              // upstream image
    float mag = pfSpectrum(uv.x);           // 1D log-frequency spectrum, 0..1
    float wave = pfWave(uv.x);              // 1D waveform, -1..1
    vec3 col = src + mix(uColorA.rgb, uColorB.rgb, mag) * mag;
    col += uBass * 0.5 + uUser[0] * 0.25;   // scalar ports land in uUser[]
    finalColor = vec4(col, 1.0);
}
```

Available in the preamble:

| Kind | Names |
| --- | --- |
| Samplers | `uPrev`, `uInput2`, `uFeedback` (previous frame of this block), `uSpectrum`, `uWaveform`, `texture0` |
| Timing | `uTime`, `uFrame`, `uDuration`, `uProgress` |
| Audio | `uBass`, `uMid`, `uTreble`, `uLevel`, `uOnset`, `uBeat` |
| User | `uUser[8]`, `uColorA`, `uColorB`, `uColorC`, `uVector2`, `uVector3`, `uVector4`, `uMatrix` |
| Helpers | `pfUv()`, `pfPrev()`, `pfInput2()`, `pfFeedback()`, `pfSpectrum()`, `pfSpectrumBand()`, `pfWave()`, `pfRotate()`, `pfHash()`, `pfNoise()`, `pfFbm()`, `pfHsv2Rgb()` |

Shaders that declare `#version` themselves are compiled verbatim, which is the
escape hatch for porting existing GLSL (see
`assets/shaders/minimal_selfcontained.glsl`).

Built-in effects live on the **Spectrum** block (Analysis in, Image out):
`passthrough`, `solid`, `gradient`, `plasma`, `radial_spectrum`, `bars`,
`waveform_scope`, `spectrogram`, `tunnel`, `kaleidoscope`, `starfield`, `bloom`,
`chromatic`, `feedback_trail` and `vignette`. `blend` and `postfx` are internal
effects used by their own blocks.

Spectrum also carries the four Geometry elements, drawn with the original
Geometry code: `radial_bars`, `bar_spectrum`, `waveform_ring` and
`waveform_line`. They expose Scale / Rotation / X / Y / Position / Colour plus
the element's own shape parameters (count, radius, thickness, spin, ...).
The waveform elements show +/-40 ms around the playhead across the whole bar. A
live Analysis window (a processed chain such as a DAC) only carries one video
frame at a time, so the block accumulates a rolling history of it: the preview
reaches the same span the export draws instead of clamping to a flat line at
the ends of a shorter buffer.

Each Spectrum preset decides the block's ports and Inspector parameters, so the
shader effects show `Scale`/`Feedback`/`Colour A/B` plus their own modulation
inputs (a shader's `Speed`, `Complexity`, ...), while the Geometry elements show
`Scale`/`Rotation`/`X`/`Y`/`Position`/`Colour A/B`. Changing the preset rebuilds
both and carries the links over by port name; a link into a port the new preset
does not have is dropped.

Projects saved before the split keep loading: a `shader.pass` node with a file
becomes a Shader block (its ports rebuilt from the file, links re-matched by
name), one without a file becomes Spectrum and is wired to the project's
Spectrum Analyzer. An old `geom.primitives` node with shape 3..6 (Radial Bars,
Bar Spectrum, Waveform Ring, Waveform Line) becomes a Spectrum block with the
matching element preset, keeping its count/radius/thickness/spin/colour values.

Shader files are hot-reloadable: edit and press `F5` (or use *Reload shaders* in
the inspector).

## Exporting

The export dialog shows the exact ffmpeg command before running and follows the
same GUI scaling as the rest of the editor, including its progress overlay. Frames are
rendered into an off-screen target, read back through a double-buffered pixel
buffer object so the GPU copy of frame *n* overlaps with the CPU upload of frame
*n-1*, and written into ffmpeg's stdin as `rawvideo rgba`. Nothing is written to
disk in between.

While an export runs the timeline playhead and the preview scrub bar follow it
frame by frame (the playhead returns to where you left it when the run ends), so
the editor itself shows how far the render is. The progress line separates graph
render, PBO readback wait, ffmpeg pipe write and editor-callback time, which makes
feed starvation distinguishable from NVENC load.

Container presets:

| Container | Video | Audio | Notes |
| --- | --- | --- | --- |
| mp4 | libx264 (CRF) | aac | `+faststart` |
| webm | libvpx-vp9 | libopus | row-mt, cpu-used 2 |
| mkv | libx264 | libopus | |
| mov | libx264 | aac | `+faststart` |
| avi | mpeg4 (qscale) | libmp3lame | |

The **Audio Output** block decides the soundtrack. A direct link from the Audio
Source is taken from the original file with `-ss <trim start>`, so it is encoded
exactly once. Anything else (Dynamics, DAC, a processed chain) makes the graph
render the track first: it is evaluated once before the video starts, one video
frame at a time so modulations apply, and the result is written to a temporary
32-bit float WAV that ffmpeg muxes. A missing or unconnected Audio Output exports
no audio track at all (`-an`). Audio padding targets the exact video duration
with `apad=whole_dur=...` and an output `-t`; this avoids the unbounded mux queue
created by bare `apad -shortest`.
The preview monitor plays the same route, so what you hear while editing is what
the export will mux.

`pf_selftest` exercises this path end to end:

```powershell
cd build/bin
./pf_selftest.exe                       # synthesises a test wav, exports, probes the result
./pf_selftest.exe track.flac out.mp4 10 1920 1080
```

## Project files

`.pforge` files are JSON (written by a small in-tree writer/parser, no external
dependency):

```json
{
  "application": "PulseForge",
  "version": 2,
  "name": "Untitled",
  "video":  { "width": 1920, "height": 1080, "fps": 60, "useAudioDuration": true, "duration": 30 },
  "output": { "container": "mp4", "videoCodec": "libx264", "audioCodec": "aac", "crf": 18, "preset": "medium", "audioSampleRate": 48000 },
  "media":  { "path": "track.flac", "duration": 231.4, "sampleRate": 48000, "channels": 2,
              "codec": "flac", "bitRate": 912000, "transcodedAac": false },
  "view":   { "panX": 40, "panY": 40, "zoom": 1, "selectedNode": 10, "playhead": 12.5 },
  "blocks": [ { "id": 1, "kind": "src.audio", "x": 0, "y": 60, "enabled": true, "params": {} } ],
  "connections": [ { "from": 1, "fromPort": 0, "to": 2, "toPort": 0 } ]
}
```

Media paths are stored relative to the project file when possible, so moving
the project and its audio together keeps working. Blocks are stored by their
registry kind, and unknown parameters are ignored, so older files keep loading
when a block gains new parameters.

Projects saved before the Audio Output block existed are upgraded on load: an
Audio Output is added at the end of the chain the previous exporter used (the
last Dynamics in the path, or the Audio Source for a dry project). `pf_migrate`
does the same for files on disk, in place, and keeps the previous revision as a
`.bak`.

This project does not yet have multi-output support but allows having multiple
outputs in projects, be careful.

## How it works

```
src/
  core/    Port, Node, Graph, Registry, Project, Json   - the pipeline model
  dsp/     AudioClip, Fft, Analysis                     - decode, FFT, band analysis
  render/  Renderer, ShaderLibrary, Geometry, FrameReadback, Palette
  export/  FFmpeg (process + pipes), Exporter           - encode and mux
  ui/      App, GraphCanvas, Timeline, Inspector, Preview, Browser, Widgets, Theme
tools/     pf_selftest, pf_export_probe, pf_stage, pf_probe, pf_migrate - verification helpers
```

Evaluation is a topological walk over the graph. Each block receives its inputs
as `Value`s (tagged unions of scalar/colour/text/audio/analysis/image) and writes
its outputs into the node, which downstream blocks read. Image values are shared
pointers to render targets owned by the renderer's pool, which is recycled at the
end of each frame.

An **ADC -> ... -> DAC** path changes that walk: Inspired by plugdata,
the evaluator compiles the region between them and runs its pure-Scalar blocks 
(Math, Modulation, Timing, Debug) once per audio sample instead of once per video
frame, so a multiply or a `tanh` shapes the waveform itself. 
Scalar processors feeding the region also run at audio rate; window producers
such as the Spectrum Analyzer and Dynamics stay at video rate and hold their 
value inside the region. Nodes downstream of the region are evaluated after the
sample loop with the last sample, which is the downsample back to video rate.

The bridge is multi-channel: ADC emits one Scalar stream per channel
(left/right/..., two by default), the blocks between it and DAC process each
channel per sample, and DAC writes the channels back interleaved. Preview runs
the region for the current video frame as it is displayed and streams the
samples directly; export runs the same per-frame pass offline, so both stay on
the video clock. A window producer that feeds the region (Dynamics) snaps its
render window to the same video frame, so the repeated display ticks of one
frame reuse a single contiguous buffer; restarting it on every tick used to
punch periodic zero-fills into the preview. The monitor streams whichever node
drives the Audio Output (a DAC or a block such as Dynamics), matching what the
export muxes.

A Unity ADC whose channels reach a DAC untouched - directly or through meters -
is recognised as a **copy of the imported clip**. The examination is purely
structural, so a Spectrum Analyzer or any other block reading elsewhere in the
graph keeps seeing the rendered signal (the graph always runs live during an
export); only the muxing changes: export uses the original file with its matched
encoder and playback plays the decoded clip, instead of rendering and
re-encoding the whole region. Anything that can change a sample - a Math or
Modulation block in the path, an RMS/Peak ADC, a channel mismatch, or a DAC clamp
that would bite material peaking above full scale - puts the region back on the
normal audio-rate path.

Preview and export also measure the **same Analysis window** for a processed
input: the analyzer keeps a short history of whatever reaches its port, so the
one-video-frame window of a live chain is not zero-padded into a different
reading - which used to make a Frequency Band modulation react in the preview and
barely move in the export.

Analysis is computed once per media load, in parallel across all cores: FFT
frames (default 2048/512) are reduced to 64 log-spaced bands plus per-frame rms,
level, spectral flux and onset, with a per-band auto-level pass so quiet material
still animates.

A **Spectrum Analyzer** whose Audio input is not the decoded clip (a Dynamics or
DAC chain, for example) analyses a live FFT window for the current video frame
instead, so the spectrum always belongs to the signal on its port.

Rendering uses raylib's render targets with two deliberate deviations, both
verified experimentally (see `docs/RENDERING_NOTES.md`):

1. after `BeginTextureMode` the projection is replaced with
   `rlOrtho(0, w, 0, h, 0, 1)`, which puts the visual top at texture coordinate
   `v = 0` so shaders sample upstream images upright and `glReadPixels` returns
   rows top-down (exactly what `rawvideo` wants - no flip on export);
2. backface culling is disabled, because flipping the projection reverses
   triangle winding and raylib would otherwise cull every quad.

The GUI is built on **CrystalGUI**: its crystalline light/dark themes supply the
colour derivation, and its retained scene graph provides the top bar and block
palette buttons with their hover/held transitions and event dispatch. The
editor's own panels (canvas, timeline, inspector, preview, dialogs) are
immediate-mode widgets drawn with raylib inside the rectangles the app lays out.

Three things learned from the library are worth recording, since the app works
around all three:

- `CguiTextElementData.text` stores the pointer it is given - label strings must
  outlive the node tree. The app therefore draws chrome captions itself rather
  than creating label nodes.
- CrystalGUI's label component renders glyphs incorrectly in this build (letters
  come out as neighbouring glyphs), and node names are reset when instances sync
  from the template, so the palette binds each button to its block kind through
  a side table rather than through the node name.
- Absolute transformations are in screen coordinates, not parent-relative, and
  the root node paints a full-window background. Chrome is therefore rebuilt
  when the window resizes and only the chrome subtrees are drawn.

Text rendering uses four Inter atlases (13/18/27/42 px) with mipmaps and
trilinear filtering, and always picks the atlas closest to the requested size,
which is what keeps the labels crisp instead of scaling one small atlas.

## Verification

```powershell
cd build/bin
./pf_selftest.exe      # decode -> analyse -> render -> export -> probe + project round trip
./pf_probe.exe         # documents the render-target orientation rules
./pf_stage.exe selftest_input.wav 3 stage.png 1.5   # one frame of a named pipeline stage
./pf_stage.exe my.pforge frame.png 65.45            # one full-size frame of a real project
./pf_export_probe.exe my.pforge probe.mp4 0 30     # phase-timed headless export
./pf_migrate.exe my.pforge                          # rewrite a project in the current format
./PulseForge.exe --shot ui.png selftest_input.wav   # headless UI capture
```

`pf_selftest` first generates, reloads and runs 47 isolated regression projects,
one defect per project. Their `.pforge` files and per-case profiling logs are
kept in `build/regression_samples/projects/` and
`build/regression_samples/logs/`; [the sample index](tests/REGRESSION_SAMPLES.md)
lists each invariant. A failure does not stop later samples.

The remaining integration run writes `selftest_output.mp4` which can be inspected with
`ffprobe`, and `pf_stage` prints the mean colour of every intermediate block so a
broken stage is obvious at a glance.

`pf_selftest` additionally walks one of each Math block through a chain
(constant -> arithmetic -> power -> exponential -> logarithm -> trigonometry ->
hyperbolic -> inverse trigonometry -> Vector2/3/4 -> Matrix -> Determinant),
asserts every connection is accepted, and checks the numeric results, so a
regression in the type system or the maths shows up immediately. It also checks
Lerp/Clamp port-versus-Inspector fallbacks, that a connected port takes over,
and that the Transform block passes an Image through, zooms it with a 2x matrix
and moves it with the matrix translation column.
