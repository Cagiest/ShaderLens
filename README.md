# ShaderLens

A ShaderGlass-style shader overlay for Windows: a pane of glass over a program (over each of its
windows, if it has several) that runs its image through your shaders. It's designed around one idea: **effects attach to a specific window**. Point it at Roblox, Minecraft or any other app and the shader follows that window. It moves and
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
* **Made to keep up**: each frame is drawn the moment Windows delivers it (one GPU copy, then the
  passes) and shown without waiting for vsync, so the newest frame is always the one on screen. Each
  window is drawn on its own thread with its own GPU device, so windows never wait for each other
  or for the tray and settings panel. Those threads run at games' scheduling priority (MMCSS) and
  each GPU queue holds at most one frame.
  With preset None (or the effect off) capture stops entirely, so the game runs exactly as without
  ShaderLens. The log reports frame rates, frames that were replaced before they could be drawn, and
  how long each frame took, every 10 s for the first minute after attaching.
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
files there that were never edited and leaves edited ones alone. A copy for sending is kept in
`share\`. Windows
SmartScreen warns about it because it isn't code-signed: **More info → Run anyway**.

## Using it

| Way to start | What happens |
|---|---|
| Double-click `ShaderLens.exe` (no arguments) | Watches for **any** game that has a profile and attaches when one is running (the focused one first); goes back to watching when it closes |
| `ShaderLens roblox` | Uses only `profiles\roblox.ini`: waits for Roblox and attaches |
| Tray menu or settings panel → **Attach to window** | Attach to any window by hand. In the tray menu, tick more windows to add them and untick one to stop drawing over it; the panel shows this list whenever nothing is attached |
| `ShaderLens --launch "C:\Games\Foo.exe" --preset vivid` | Starts the game, attaches to its window, quits when it closes |
| `ShaderLens --list-windows` | Shows exe / class / title of every window, for writing profiles |
| `ShaderLens --validate` | Compiles every preset and prints shader errors |

**Show modes** (`--show-when`):
* `foreground`: the effect is visible only while the game has focus.
* `visible` (default): whenever the game is on screen; stays stacked directly above it.
* `always`: topmost while the game isn't minimized.

**Several windows at once.** Every window that matches the target gets its own pane of glass: run two
Roblox clients, or open a second browser window, and the effect appears on each, following each one
on its own. A window that opens later joins within a second, and one that closes just drops out.
All of them share one set of settings (preset, effects, parameters, show mode). The settings panel
and the screenshot hotkey act on the window you're using, and the panel moves to whichever one you
switch to. The toggle hotkey switches the effect for just that window (the panel's **On this
window**); **Enabled (all windows)** and the tray's **Effect enabled** switch all of them. Each extra
window costs one more capture, one more thread and its share of GPU time (about 1 ms per frame
for a typical preset), and never slows the others down. Windows smaller than 320×200, and dialogs or popups that belong to another window, don't
join. Started with no target, ShaderLens uses one profile at a time: the first game it finds,
plus that game's other windows.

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
  Bloom, Colour grade, CRT screen, Film look, Retro pixels, Sharpen. They run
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

## Source layout

| File | Role |
|---|---|
| `src/App.cpp` | Main loop: find the target's windows, start and stop their threads, hand them the settings |
| `src/WindowRenderer.cpp` | One window's thread and GPU device: capture → crop → render → present |
| `src/AppUi.cpp` | Tray menu, hotkeys, preset cycling, profile hot-reload |
| `src/AppPanel.cpp` | Settings panel UI (ImGui widgets), open/close and focus handoff |
| `src/AppPanelSave.cpp` | Save to profile, create profile, save as preset |
| `src/Panel.cpp` | Panel window, swap chain, ImGui context, DPI scaling, off-screen snapshot |
| `src/GpuTimer.h` | Non-blocking GPU timestamp queries for the Performance readout |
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
* About **one refresh of added latency** (the game's frame is composed, captured, shaded, then composed
  again), same as ShaderGlass. ShaderLens adds no queue on top of that unless you set `vsync = true`.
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
3. **Spatial upscaling**: render the game window at a lower internal size and scale it up with
   AMD FSR 1 (EASU+RCAS, MIT-licensed, any GPU) or Anime4K, as ordinary shader passes.
4. Per-monitor/desktop-region mode (ShaderGlass "glass" mode) using `WDA_EXCLUDEFROMCAPTURE`.
5. HDR capture (`R16G16B16A16Float` frame pool) and HDR output.
6. GPU-device-lost recovery and a shader cache for faster preset switching.

## Download

The ready-to-run build is on the [Releases](../../releases) page: one `ShaderLens.exe`, nothing else
needed. To build from source, run `build.bat` (Visual Studio with the C++ workload).

## License

ShaderLens is MIT licensed (see [LICENSE](LICENSE)). Everything in `third_party/` keeps its own license.
