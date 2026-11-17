# ShaderLens

A ShaderGlass-style shader overlay for Windows, designed around one idea: **effects attach to a specific
window**. Point it at Roblox, Minecraft or any other app and the shader follows that window. It moves and
resizes with it, hides when you minimize or alt-tab, and comes back when you return. The rest of your
desktop stays untouched.

```
ShaderLens roblox
ShaderLens minecraft-java --preset crt-arcade
ShaderLens --process notepad.exe --preset retro-pixel --show-when visible
```

## How it works

```
 game window ──► Windows.Graphics.Capture ──► crop to client area ──► shader passes ──► overlay window
 (untouched)     (that window's own surface)    (D3D11 copy)          (HLSL, N passes)   (click-through,
                                                                                         pinned over the game)
        ▲                                                                                      │
        └──── WinEvent hooks: move / resize / minimize / focus / close ◄──────────────────────┘
```

* **Capture**: Windows.Graphics.Capture (the same API OBS uses for "window capture") on the target HWND.
  It returns that window's own composed image, so the overlay on top of it is never captured back.
* **Overlay**: a borderless `WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE` window with a
  flip-model swap chain. Mouse and keyboard go straight through to the game.
* **Tracking**: out-of-context `SetWinEventHook` listeners, plus a 100 ms safety poll.
* **No injection**: nothing is loaded into the game process and no game memory is read. That's the same
  approach as OBS and ShaderGlass, which keeps it out of anti-cheat territory. Still no guarantee: every
  game sets its own rules.

## Building

Requires Visual Studio 2022 or newer with **Desktop development with C++** (CMake and Ninja are included).

```bat
build.bat              :: Release -> build\Release\ShaderLens.exe
build.bat Debug
```

`shaders\`, `presets\`, `effects\`, `profiles\` and `settings.ini` are copied next to the exe. Edit them there while
it runs: changes apply instantly.

**Sharing it as one file.** `ShaderLens.exe` (about 1.5 MB) also works on its own: the shaders,
presets, effects, profiles and `settings.ini` are built into it. With no `shaders\` folder next to
it, it unpacks them to `%LOCALAPPDATA%\ShaderLens` on start (that's also where its log, screenshots
and saved profiles go; the tray menu's **Open ShaderLens folder** opens it). A newer exe updates the
files there that were never edited and leaves edited ones alone. On its own it has everything except
the large optional add-ons, which report themselves as unavailable: Intel XeSS (`libxess.dll`),
NVIDIA DLSS (`streamline\`) and the Remove UI AI fill (`onnxruntime.dll`, `DirectML.dll`, `models\`).
Put those next to the exe to add them back. A copy for sending is kept in `share\`. Windows
SmartScreen warns about it because it isn't code-signed: **More info → Run anyway**.

## Using it

| Way to start | What happens |
|---|---|
| Double-click `ShaderLens.exe` (no arguments) | Watches for **any** game that has a profile and attaches when one is running (the focused one first); goes back to watching when it closes |
| `ShaderLens roblox` | Uses only `profiles\roblox.ini`: waits for Roblox and attaches |
| Tray menu or settings panel → **Attach to window** | Attach to any window by hand; the panel shows this list whenever nothing is attached |
| `ShaderLens --launch "C:\Games\Foo.exe" --preset vivid` | Starts the game, attaches to its window, quits when it closes |
| `ShaderLens --list-windows` | Shows exe / class / title of every window, for writing profiles |
| `ShaderLens --validate` | Compiles every preset and prints shader errors |

**Show modes** (`--show-when`):
* `foreground` (default): the effect is visible only while the game has focus.
* `visible`: whenever the game is on screen; stays stacked directly above it.
* `always`: topmost while the game isn't minimized.

**Hotkeys** (edit in `settings.ini`): `Ctrl+Alt+O` settings panel · `Ctrl+Alt+S` toggle ·
`Ctrl+Alt+←/→` previous/next preset · `Ctrl+Alt+R` reload · `Ctrl+Alt+P` screenshot of the shaded image ·
`Ctrl+Alt+Q` quit.

## Settings panel

Press `Ctrl+Alt+O` in game (or use the tray menu → **Settings panel...**):

<img src="docs/panel.png" width="340" alt="ShaderLens settings panel with the cinematic preset">

* The panel opens at the left edge of the game and takes focus, so the game releases the mouse
  (Minecraft pauses itself; Roblox frees the cursor). The effect stays on screen so you see every
  change live.
* Drag the title bar to move it and drag an edge or the bottom-right corner to resize it. It always
  stays inside the game window: it moves with the game, shrinks to fit if the game gets smaller,
  hides while the game is minimised, and comes back where you left it. Like the overlay, it follows
  the **Show** setting: with "Whenever the game is visible" (the default), other apps you switch to
  cover it just as they cover the game.
* **Effect**: on/off, preset, when to show the overlay, opacity, FPS cap.
* **+ Add effect** stacks extra effects on top of the preset (or on their own, with preset None):
  Bloom, Colour grade, CRT screen, Film look, Retro pixels, Sharpen, NVIDIA DLSS, Intel XeSS. They run
  after the preset, top of the list first; the arrows reorder them and × removes one. Each effect
  gets its own group of sliders under Parameters. Effects stay on when you switch presets. An effect
  the preset already runs is greyed out, or marked "(also in the preset)" if you switch to such a
  preset later. **Save to profile** remembers them (`effects = bloom, film`), and **Save as preset**
  builds them into the new preset.
* **Parameters**: one slider per `#pragma parameter`, grouped by shader pass and generated
  automatically, so new shaders get controls for free. Changed values turn amber; **Reset** returns
  to the preset's value. Ctrl+click a slider to type an exact number.
* **Compare**: split view with the original game image on the left; drag the split point.
* **Performance**: shader GPU time (timestamp queries), game and overlay frame rates, image size.
* **Save**:
  * **Save to profile** writes the preset, overlay settings and `[params]` into this game's profile,
    keeping your comments. Without a profile, **Create profile** makes one for the attached window
    (matched by exe + window class).
  * **Save as default for all games** writes the same settings to `settings.ini`. If this game's
    profile still sets some of them itself, the panel tells you which ones keep winning for it.
  * **Save as preset** writes a new `.preset` with the current values, which then shows up in the
    preset list and hotkey cycling.
* Close with `Esc`, `Ctrl+Alt+O` or ×. Focus goes back to the game. Clicking the game or
  alt-tabbing away leaves it open.

The panel is a separate small window, not part of the overlay. The overlay has to stay click-through
across the whole game, so only the panel's own rectangle ever catches the mouse, and the panel never
shows up in the captured image or in screenshots.

Run `ShaderLens --help` for every option. Settings resolve in this order:
built-in defaults → `settings.ini` → profile → command line.

`settings.ini` holds the defaults for every game: preset, show mode, opacity, FPS cap and a
`[params]` section. The shipped game profiles only say which window to attach to, so they inherit
those defaults. Add `[overlay]`, `[shader]` or `[params]` to a profile (or use **Save to profile**
in the panel) to give one game its own look.

## Profiles

```ini
description = Minecraft: Java Edition

[target]                     ; every given field must match; wildcards * ? and a|b alternatives
process = javaw.exe|java.exe
class = GLFW30
title = Minecraft*
auto_attach = true           ; false = only used when asked for by name, not on double-click

[overlay]
show_when = visible          ; foreground | visible (default) | always
on_exit = wait               ; wait for the game to come back, or quit
opacity = 100                ; <100 blends the effect with the original image

[shader]
preset = crt-classic
effects = film, bloom        ; optional: effects\<name>.preset stacked after the preset, in order

[launch]                     ; optional
launch = C:\path\to\game-or-launcher.exe
launch_args =

[params]                     ; override any shader parameter
SCANLINE_STRENGTH = 0.35
```

## Writing shaders

Plain HLSL (pixel shader, `ps_5_0`). Parameters use RetroArch's syntax and become floats automatically:

```hlsl
#include "lens.hlsli"
#pragma parameter STRENGTH "Effect strength" 0.5 0.0 1.0 0.05

float4 main(VSOut i) : SV_Target
{
    float3 c = Source.Sample(Sampler, i.uv).rgb;
    return float4(lerp(c, 1.0 - c, STRENGTH), 1);
}
```

Available inputs: `Source` (previous pass), `Original` (the image entering this preset or added
effect: the game image for the preset; whatever came before for an effect), `SourceSize`, `OriginalSize`,
`OutputSize`, `ViewportSize` (each `w, h, 1/w, 1/h`), `FrameCount`, `Time`, `PassIndex`, and the samplers
`Sampler` (per pass), `LinearSampler` and `PointSampler`. Helpers: `Luma`, `ToLinear`, `ToGamma`, `Hash12`.

Presets use slangp-style keys, so RetroArch users will recognise them:

```ini
shaders = 2
shader0 = ../shaders/bloom-extract.hlsl
scale_type0 = source        ; source | viewport | absolute (also scale_type_x0 / _y0)
scale0 = 0.5
filter_linear0 = true
float_framebuffer0 = false  ; true = RGBA16F intermediate
shader1 = ../shaders/bloom-combine.hlsl
scale_type1 = viewport
BLOOM_INTENSITY = 0.6       ; parameter override
```

Built-in presets: **None** (the default: no overlay at all, so no added latency), `crt-classic`,
`crt-arcade`, `vivid`, `sharpen`, `retro-pixel`, `cinematic` (6-pass bloom/grade/grain), and
`passthrough` (draws the overlay with no effect; useful for testing). None is built in rather than a
file: use `preset = none` in an INI or `--preset none`, pick **None (off)** in the panel or tray
menu, or reach it with `Ctrl+Alt+←/→`. ShaderLens keeps tracking the game while on None, so
picking a preset shows the effect instantly.

**Effects** (`effects\*.preset`) are presets in the same format that the panel's **+ Add effect**
stacks after the preset. Two extra keys name them in the menu: `name = Film look` and
`description = ...` (shown as a tooltip). Drop a new file in `effects\` and it appears in the menu
the next time you open it. `ShaderLens --validate` compiles every preset and effect.

## NVIDIA DLSS (`builtin:dlss`)

Presets can include NVIDIA DLSS as a step, using the public
[Streamline SDK 2.14.16](https://github.com/NVIDIA-RTX/Streamline). No ReShade and no injection
into the game are involved. Try `dlss` (DLSS only) or `dlss-vivid` (DLSS, then sharpen + colour).

```ini
shaders = 2
shader0 = builtin:dlss
dlss_preset0 = K                 ; J, K (default), L or M
shader1 = ../shaders/sharpen.hlsl
```

**How it works.** A game gives DLSS its real motion vectors and depth. ShaderLens only has the
finished frame, so `shaders\dlss-guides.hlsl` makes its own:
- **Motion vectors:** coarse-to-fine block matching against the previous frame.
- **Trust mask:** marks where those vectors are unreliable (bad matches or sharp disagreement
  between neighbours), so DLSS uses the current frame there instead of history.
- **Depth:** a flat stand-in, since no real depth exists.

DLSS then runs in DLAA mode (full resolution, no upscaling) and the result continues through the
rest of the preset.

**Requirements:** a GeForce RTX GPU and a recent driver. NVIDIA's signed runtime ships in
`streamline\` next to the exe, and ShaderLens checks the signature before loading it. Without it
(or with `streamline = false` in `settings.ini`), DLSS steps pass the image through unchanged and
the panel says why.

**Limits:** estimated motion is never as good as a game's own. Fast motion, repeating textures and
transparent effects can ghost or shimmer, and the two "Motion" sliders in the panel tune the
estimator. The panel's Performance section shows whether DLSS is running.

**DLSS 5 (neural rendering):** `dlss_neural_renderingN = true` is reserved for it. NVIDIA's
changelog lists a `sl.dlss_nr` plugin from Streamline 2.14, but the public SDK doesn't ship its
header, guide or DLLs yet, so ShaderLens reports it as unavailable and runs DLAA. When NVIDIA
publishes that API, it plugs into this same step.

Licensing: Streamline is MIT (`third_party\streamline\LICENSE.txt`); `nvngx_dlss.dll` may be
shipped inside an application under `nvngx_dlss.license.txt`.

## Intel XeSS (`builtin:xess`)

`builtin:xess` runs Intel XeSS Super Resolution (SDK 3.0.2) with the same estimated motion as the
DLSS step. Try the `xess` or `xess-vivid` presets. It works on any Direct3D 12 GPU, not just Intel:
XeSS's own Direct3D 11 path only supports Intel Arc, so ShaderLens runs XeSS's Direct3D 12 version
on a private device and shares textures with its Direct3D 11 renderer (`src/XessBridge.cpp`).
`xess_qualityN = aa` (default, native resolution) up to `ultra_performance` sets the internal
resolution; the panel has a live quality selector. `libxess.dll` ships next to the exe (Intel
Simplified Software License, `third_party\xess\LICENSE.txt`).

## Remove UI (translucent game UI)

Takes see-through UI panels out of the image, without touching the game. The Remove UI part of
the settings panel shows a live preview of the game: drag a box around each group of panels.

**How it works.** A translucent panel is the game image blended with a panel colour:
`seen = (1 - opacity) * scene + opacity * colour`. Once opacity and colour are known, the blend is
reversed exactly, so you get the real scene back, not a guess.
- **Measuring a panel.** The world continues across a panel's edge, so a pixel just outside it
  (seen clean) and one just inside (seen through the panel) usually show the same surface. Each
  such pair is a sample of the blend. ShaderLens keeps a few seconds of pairs and fits the blend
  with RANSAC, which ignores the pairs where the surface didn't continue. Measured values are saved
  in the profile, so later sessions work straight away. Moving the camera gives it more variety
  to measure from.
- **Rows of bars.** A long box (a row or column) is cut into sections at the straight edges that
  run across it, so each bar is measured on its own (its own opacity and colour), and the gaps
  between bars, measured as "no panel", are left untouched. Bars that change colour are followed
  within a few seconds. A cut must run through the box's outermost rows, so text and icons inside
  a bar don't cut it; sections that measure the same are joined again.
- **Boxes next to each other** (bars right under a top bar): where the strip just outside one box
  is inside another, that strip is un-blended with the other box's measurement before it is
  used (text there is skipped), so neighbouring panels don't throw each other off. **Box both.**
  If only the top bar is boxed, its edge samples land on the bars below and it measures slowly
  or not at all.
- **Recolour the panel** (per box): instead of only removing the panel, draw a new one in your own
  colour and opacity over the recovered game; with *Keep the text* the text stays on top. *Use this
  look for all boxes* copies it to every box. Only parts measured as see-through are recoloured.
- **Nearly solid panels** (over ~85% opacity) are left as drawn: almost nothing of the game shows
  through, and un-blending would multiply every error. The same goes for faint ones (under ~8%).
- **Standing still:** an edge sample is only kept when the picture there has changed since the
  last one, and samples where the outside moves but the inside doesn't (text) are dropped, so a
  still camera can't produce a false measurement.
- **Blend model:** some games blend UI in linear light rather than on the screen values. Both are
  fitted and the one the edge samples agree with is used. If a panel still comes out a little
  bright or washed out, lower that box's **Strength** slider.
- **Solid parts** (text, outlines, icons) can't be un-blended. They're the pixels the panel model
  can't explain, which marks them precisely. Turn on *Show detected text* to see them in red.
- **Filling them:** the **AI fill** runs MI-GAN (Picsart AI Research, MIT) through ONNX Runtime +
  DirectML on a background thread, only on tiles that contain text. Results take a few frames, so
  each one is slid to match the camera's movement since. When the view has changed too much (a
  fast turn), a fast non-AI fill is used for those frames instead.

Profile keys (written by *Save to profile*):

```ini
[ui_remove]
enabled = true
ai_fill = true
box0 = 0.0417 0.7037 0.4375 0.2222        ; x y width height, 0..1 of the game's client area
box0_sections = x 0.18 0.25 0.43          ; long boxes: axis, then where each later section starts
box0_measured = 1 0 0.5 0.5 0.5 0.06 0.06 0.06  ...  ; per section: state (1 panel, 2 none), linear, gain rgb, offset rgb
box0_strength = 0.9                       ; optional: take out a bit less than measured
box0_recolour = 0.6 0.05 0.1 0.35         ; optional: new panel opacity, then colour r g b (0..1)
box0_manual = 0.5 0.12 0.12 0.12          ; optional: opacity and colour set by hand instead
box0_keep_text = true                     ; optional: keep text/icons as drawn, remove only the background
```

**Keep the text:** a per-box option that shows text, icons and outlines exactly as the game drew
them and removes only the see-through background (no AI needed for those boxes). Boxes are drawn
full size over the game with *Draw boxes on the game*; edges near the window's border stay on it.

**Limits:** one box should cover panels that share one look; gradients or panels that fade in and
out won't un-blend cleanly. The AI fill invents what it never saw: thin text fills well, big solid
icons less so. The AI files (`onnxruntime.dll`, `DirectML.dll`, `models\migan_pipeline_v2.onnx`,
about 63 MB) are optional: without them Remove UI uses the non-AI fill.

## Source layout

| File | Role |
|---|---|
| `src/App.cpp` | Main loop: find target → capture → crop → render → present |
| `src/AppUi.cpp` | Tray menu, hotkeys, preset cycling, profile hot-reload |
| `src/AppPanel.cpp` | Settings panel UI (ImGui widgets), open/close and focus handoff |
| `src/AppPanelSave.cpp` | Save to profile, create profile, save as preset |
| `src/Panel.cpp` | Panel window, swap chain, ImGui context, DPI scaling, off-screen snapshot |
| `src/GpuTimer.h` | Non-blocking GPU timestamp queries for the Performance readout |
| `src/Streamline.cpp` | Loads NVIDIA Streamline (signature-checked, manual hooking), DLSS support check |
| `src/DlssPass.cpp` | `builtin:dlss`: guide passes, DLSS constants/tags/evaluate, neural-rendering slot |
| `shaders/dlss-guides.hlsl` | Motion estimation, trust mask: the inputs DLSS normally gets from a game |
| `third_party/streamline` | Streamline 2.14.16 headers + the DLSS runtime DLLs |
| `src/XessPass.cpp`, `src/XessBridge.cpp` | `builtin:xess`: guide passes + the D3D11/D3D12 bridge that runs XeSS |
| `src/UiRemover.cpp` | Remove UI: panel measurement (RANSAC), un-blend, text detection, fills |
| `shaders/ui-remove.hlsl` | Remove UI shader passes |
| `src/NeuralFill.cpp` | AI fill worker: ONNX Runtime + DirectML + MI-GAN on tiles around text |
| `third_party/onnxruntime`, `directml`, `migan` | ONNX Runtime 1.24.4, DirectML 1.15.4, MI-GAN model (+ licences) |
| `src/Capture.cpp` | Windows.Graphics.Capture session for one HWND |
| `src/TargetTracker.cpp` | WinEvent hooks, client-area geometry, show/hide rules |
| `src/Overlay.cpp` | Click-through overlay window and swap chain |
| `src/ShaderChain.cpp` | Preset parser, HLSL compiler (`#pragma parameter`), multi-pass renderer |
| `src/WindowFinder.cpp` | Window enumeration and wildcard matching |
| `src/Config.cpp` | settings/profile/CLI merging, hotkey parsing, `--help` text |
| `src/DataDir.cpp` | Where data lives (next to the exe, or `%LOCALAPPDATA%` for the lone exe) and unpacking the built-in files |
| `src/Ini.cpp` | INI reader, plus the comment-preserving editor used by the Save buttons |
| `third_party/imgui` | Dear ImGui 1.92.9b (MIT, see its `LICENSE.txt`): core + Win32/DX11 backends |
| `tests/` | `run_tests.bat` builds and runs the INI editor unit tests |

`ShaderLens --panel-snapshot panel.png` renders the settings panel off-screen to an image without
showing it or taking focus. Handy for docs and for checking UI changes.

## Known limits

* **Exclusive fullscreen** games can't be overlaid by any normal window. Use borderless/windowed mode.
  (Roblox and Minecraft both run windowed or borderless by default.)
* About **one frame of added latency** (capture → shade → compose), same as ShaderGlass.
* **High refresh rates need Windows 11 24H2 or newer.** Windows' capture API throttles to about 60
  updates/s by default; ShaderLens asks for every frame (`MinUpdateInterval`), which older Windows
  versions ignore. The log prints `Rates: game N fps, overlay N fps` so you can check.
* HDR games are captured as 8-bit SDR for now.
* Windows 10 shows a yellow capture border; Windows 11 hides it.

## Roadmap

1. ~~In-game settings panel~~ (done; see above). Possible extras: keyboard-only mode that leaves the
   game focused, per-pass enable toggles.
2. **RetroArch shader import**: compile `.slangp`/`.slang` at runtime with glslang + SPIRV-Cross → HLSL,
   giving access to the whole libretro shader library (ShaderGlass does this conversion offline).
   Needs `PassOutputN`, `OriginalHistoryN`, `FeedbackN`, and LUT textures.
3. **Upscaling overlays** (DLSS anti-aliasing is done, see above; still to do: an upscaling mode): render the game window at a lower internal size and scale it up
   to fullscreen with a spatial upscaler (AMD FSR 1 EASU+RCAS, MIT-licensed, works on any GPU) or Anime4K.
   Real DLSS/FSR 2+ need the game's motion vectors and depth, which an overlay can't get. A spatial
   upscaler is the realistic ceiling here, plus NVIDIA's driver-level NIS/RTX Video Super Resolution
   APIs where available.
4. **AI / image-generation overlays**: run an ONNX model through DirectML on the captured frame (style
   transfer, colourisation, super-resolution). Real-time is feasible for small models at reduced
   resolution. Diffusion-style generation is currently far too slow for per-frame use, but works for
   "re-imagine this screenshot" or slow, low-FPS stylisation.
5. Per-monitor/desktop-region mode (ShaderGlass "glass" mode) using `WDA_EXCLUDEFROMCAPTURE`.
6. HDR capture (`R16G16B16A16Float` frame pool) and HDR output.
7. GPU-device-lost recovery and a shader cache for faster preset switching.

## Download

The ready-to-run build is on the [Releases](../../releases) page. It includes the NVIDIA DLSS, Intel XeSS,
DirectML and ONNX Runtime files, which aren't stored in this repo because of their size. To build from source,
put those files in `third_party/<name>/bin/` (see each folder's `VERSION.txt`).

## License

ShaderLens is MIT licensed (see [LICENSE](LICENSE)). Everything in `third_party/` keeps its own license.
