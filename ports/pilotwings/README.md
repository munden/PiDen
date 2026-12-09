# Pilotwings 64 for PiDen (`ports/pilotwings/`)

A native Pilotwings 64 for the Raspberry Pi Zero 2 W: SDL2 + **OpenGL ES 2.0** (Mesa vc4, GLSL ES 1.00), SDL2
audio, the PiDen bridge. No Vulkan, no desktop, no network at run time, no launcher GUI. The program is called
`pilotwings-pi.arm64` (`pilotwings-pi.x86_64` for the PC build).

It is **not** a from-scratch port. It is [Birdman64](https://github.com/NoahVl/Birdman64) (the game's C code from
the community decompilation, compiled natively, running on a small OS/libultra replacement, with the display lists
and the audio microcode interpreted on the CPU) with its window/GPU/audio front end replaced by `crates/pw64-pi`:
a GLES 2.0 renderer for Birdman64's renderer-agnostic `Frame`, an SDL2 front end and the PiDen bridge.

## What is in the program, and what that means for you

- The program contains the decompiled game code, compiled in (the decompilation is reconstructed from the ROM).
  **Personal use only; do not distribute the built program.** Nothing from the ROM is in this repository, and the
  build never copies the ROM anywhere (it only checks its SHA-1 if you pass it).
- The **ROM is needed at every start** (`PIDEN_ROM`, the US ROM, SHA-1 `ec771aedf54ee1b214c25404fb4ec51cfd43191a`):
  models, textures, text, audio banks and display lists are read from it while the game runs. Nothing is extracted
  or stored besides the save file.

## Upstreams (pinned) and licences

| What | Where | Pinned | Licence |
| --- | --- | --- | --- |
| Birdman64 v1.5.1 | https://github.com/NoahVl/Birdman64 | `014a0cce63d1fcef9e535efa2caa991c74de4af1` | MIT |
| Pilotwings64Decomp | https://github.com/gcsmith/Pilotwings64Decomp | `2529dabfb5f5776818e78d06f7976631d1823fbe` | MIT (the decompiled sources are derived from the game, see above) |
| zig 0.16.0 (C compiler for the decomp C) | PyPI wheel `ziglang==0.16.0`, SHA-256 `9fcda73f...556342b` checked by `build.sh` | | MIT |
| `crates/pw64-pi/`, `patches/`, `tools/`, `build.sh` | this repository | | MIT (same as PiDen) |

`bridge/piden_bridge.c` (PiDen, MIT) is linked as is; `build.rs` compiles it. Birdman64's licence text is copied to
`LICENSE-Birdman64.txt` next to the built program.

The fallback upstream (danielgomesvieira2000/pilotwings-64-recomp) was not needed: Birdman64 builds with plain
cargo plus a C compiler, runs on aarch64 (it ships an arm64 Android build, so the 64-bit-clean address-space code
is real), and its HLE `Frame` was easy to put behind a GLES 2 back end.

## What changed against upstream

`patches/0001-gles2-build-without-wgpu.patch` (small, builds against the pinned commit):

- `Cargo.toml`: the workspace only lists the crates this build needs (no winit, wgpu, egui, cpal, btleplug, rfd;
  the Android winit git fork patch is gone, so there is no git dependency).
- `pw64-gfx`: the wgpu renderer is behind a `wgpu` feature (on by default); the interpreter and `Frame` stay.
- `pw64-audio`: the cpal output is behind a `cpal` feature (on by default); the audio HLE stays.
- `pw64-cbuild`: the C for aarch64 is compiled with `-mcpu=cortex-a53 -mno-outline-atomics` (the A53 has no LSE).

`Cargo.lock` is a trimmed lock file (the dependency closure of this build only; `build.sh` uses `--locked`).

`crates/pw64-pi/` is new code (about 2,400 lines of Rust, one C file linked):

| File | |
| --- | --- |
| `src/main.rs` | startup, window and ES 2.0 context (KMSDRM or X11), render size, game thread, main loop, leaving |
| `src/hle.rs` | game-thread side: display lists to `Frame`s, a bounded queue to the render thread (as upstream's window) |
| `src/gles.rs` | the GLES 2.0 renderer (below) |
| `src/shadergen.rs` | generates GLSL ES 1.00 for the N64 combiner / blender / fog / alpha test |
| `src/gl.rs`, `src/sdl.rs` | hand-written GLES 2 and SDL2 function tables (no `gl`/`sdl2` crates) |
| `src/audio.rs` | SDL audio output: a resampling ring buffer fed by the audio HLE |
| `src/bridge.rs`, `build.rs` | FFI to `bridge/piden_bridge.c`, which `build.rs` compiles in |

Dependencies of the program: `libc` and `cc` (build), libSDL2 and libc at run time. Nothing else (the arm64 binary
`NEEDED` list is `libSDL2-2.0.so.0`, `libm`, `libgcc_s`, `libc`, the loader). It needs glibc 2.34 or newer.

### The GLES 2.0 back end

- One render target per N64 framebuffer address (RGBA texture + FBO), one depth renderbuffer (24 bit when
  `GL_OES_depth24` exists, else 16), cleared per task. Copies between framebuffers are blits.
- N64 reversed depth is mapped to window depth `1-d` with `LEQUAL`; decals use polygon offset
  (`PW64_DECAL_UNITS`). No `gl_FragDepth`, no stencil.
- Combiner, blender, fog, alpha test (`discard`), 2-cycle mode: generated per distinct state, `precision highp`
  where the driver has it, 3 attributes (+1 for texture rectangles; limit 8), 2 varyings (+1 for rectangles; limit 8), no
  derivatives, no integer ops, no dynamic indexing. Programs are cached by key (31 programs were built in a whole
  menu-to-flight run); uniforms are only re-sent when they change.
- Textures: lossless uploads from the interpreter's decoded images (LA / 5551 / 8888), NPOT tiles padded to power
  of two with hardware repeat / mirror / clamp (`CLAMP_TO_EDGE`, `REPEAT`, `MIRRORED_REPEAT`), hardware mip chains
  (`LINEAR_MIPMAP_NEAREST`, or `PW64_TRILINEAR=1`), an LRU budget (`PW64_TEX_MB`, default 48 MB; a whole flight used
  2.4 MB). Vertices are drawn with `glDrawArrays` from one streamed buffer, so there are no index buffers (and no
  16-bit index limit) at all.
- Widescreen (Hor+) and fill-view are placed exactly like upstream's wgpu renderer (ported); the VI's black top
  row / right column are drawn at present time.
- No heap churn per frame: frames come back through a pool, the vertex buffer is `STREAM_DRAW` and reused, state is
  cached.

Dropped or simplified against the wgpu renderer (all honest, all visible only in detail):

- **Per-pixel LOD / 3-point filter**: plain bilinear with hardware mips (`LOD_FRACTION` fixed at 0 for the combiner).
- **MSAA**: none.
- **Depth-image shadow volumes**: the game's glider/pilot shadow needs `gl_FragDepth` or a stencil trick. Both
  draws of the volume are skipped, so there is **no shadow on the ground**. (Without the skip a big dark trapezoid
  appeared under the glider, see "Verification".)
- Texture packs, PNG dumps, HUD edit mode, split screen, the settings overlay, save transfer, BLE pads, touch:
  not in this build.

## Building

On an x86_64 Ubuntu 24.04 / Debian 13 PC:

```sh
sudo tools/host-setup.sh                         # aarch64 gcc + arm64 SDL2 (needed for --cross), once
rustup target add aarch64-unknown-linux-gnu      # Rust 1.98 or newer
ports/pilotwings/build.sh --cross  OUTDIR [ROM]  # -> OUTDIR/pilotwings-pi.arm64, features, BUILD-INFO.txt, LICENSE-Birdman64.txt
ports/pilotwings/build.sh --native OUTDIR [ROM]  # -> OUTDIR/pilotwings-pi.x86_64 (same GLES 2 back end), needs libsdl2-dev
PW_SMOKE=1 ports/pilotwings/build.sh --native OUTDIR ROM   # also boots it for 5 s under xvfb + Mesa and prints GL_VERSION
```

`OUTDIR/work/` holds the fetched sources and the cargo target dir (`PW_WORK` moves it). Network needed while
building: github.com (two shallow fetches), crates.io, pypi.org and files.pythonhosted.org (zig). A full build from
an empty work dir takes about a minute on a PC after the first crate download. `OUTDIR/features` contains the
word `gles2`. Install `OUTDIR/pilotwings-pi.arm64` into `PIDEN_DATA/games/pilotwings/`.

The build was run end to end here for both modes (the cross output is a 1.9 MB stripped `ELF aarch64`).

## Running

Environment read by the program (everything PiDen sets works as in `docs/ARCHITECTURE.md`):

| Variable | |
| --- | --- |
| `PIDEN_ROM` (older `PGR_ROM`, `PW64_ROM`, or the first argument) | the ROM |
| `PIDEN_GAME_DIR` | saves go to `$PIDEN_GAME_DIR/saves/pw64.eep` (older `PGR_SAVE_DIR` overrides the folder) |
| `PIDEN_RES` / `PG_RENDER_RES`, `PIDEN_FILTER` / `PG_RENDER_FILTER` | render size `WxH` or a line count, `nearest`; unset = the screen's own size |
| `PIDEN_RUN`, `PIDEN_BINDINGS`, `PIDEN_HOME_HOLD_MS`, `PIDEN_HOME_COMBO` | the bridge (remote channel, bindings, home combo) |

Toggles (all optional; each one was run, see "Verification"):

| Variable | Effect |
| --- | --- |
| `PW64_FPS=30` (30..240) | present rate. The game is time-driven (dt), so 30 means half the GL work at the same game speed; audio is unaffected. Default 60. |
| `PW64_WIDESCREEN=auto/0/RATIO` | Hor+ widescreen. Default `auto`: on when the render size is wider than 4:3, with that aspect. `0` forces 4:3 (pillarbox). |
| `PW64_FILL=1` | fill view: world views without the letterbox bars |
| `PW64_INFINITE_LOD=1`, `PW64_INFINITE_VIEW=1` | always the most detailed models / no distance culling (2.4x the vertices) |
| `PW64_MIPS=0`, `PW64_TRILINEAR=1` | mip maps off / trilinear |
| `PW64_NEAREST=1` | hard pixels when scaling (like `PIDEN_FILTER=nearest`) |
| `PW64_TEX_MB`, `PW64_DECAL_UNITS`, `PW64_VOLUME` | texture budget (48), polygon-offset units (1.0), audio gain (1.0) |
| `PW64_VSYNC=0` | no swap interval (default 1) |
| `PW64_WINDOW=WxH` | a window of that size instead of fullscreen (tests on a PC) |
| `PW64_STATS=1` | every 2 s: fps, draws/s, vertices and interpreter ms per task, texture memory, RSS, CPU per thread |
| `PW64_DUMP_DRAWS=N` | print every draw call of the Nth task (debugging) |
| `PW64_EXIT_AFTER_FRAMES=N`, `PW64_MAX_RETRACES=N` | stop after N presented frames / N VI retraces |

Leaving: the home combo (Guide, or Start+Back, held `PIDEN_HOME_HOLD_MS`, default 1500) via the bridge, `q` on the
remote channel, SIGTERM/SIGINT, closing the window. The game thread is parked at its next retrace before the
process exits with status 0 (the EEPROM file is written by the game when it saves; it is never half-written by us).
Input: every SDL game controller and the keyboard through the bridge (the bindings file applies); the game is
single-player, so all pads are merged into controller 1.

## Verification (what was actually run, here, on x86_64)

Mesa llvmpipe in real ES 2.0 mode under Xvfb: `MESA_GLES_VERSION_OVERRIDE=2.0 LIBGL_ALWAYS_SOFTWARE=1`, an ES 2.0
profile context requested from SDL. The program prints `OpenGL ES 2.0 Mesa 25.2.8`, `GLSL OpenGL ES GLSL ES 1.0.16`.
A bad ES 3 call or GLSL 3 construct would have failed there; every shader compiled.

- Title screen, file select, vehicle/class, pilot select, briefing, test description and **flight** (hang
  glider, banking with the stick) were reached through the remote channel (`tools/drive.py`, `p` lines) and looked
  at; they match the upstream wgpu renderer's frames under lavapipe (same framing, colours, HUD, text, fog, water,
  terrain textures, the radar).
- Render sizes: native, 640x480 window, 426x240 (16:9, widescreen engaged) and 320x240 `nearest` on a 1280x720
  screen: letterboxed/centred correctly. The `s 640` preview (`frame.bmp`) is correct (it includes the VI border).
- `q` (exit 0, `info` removed), SIGTERM (exit 0), home combo via the remote's Guide button held 2.5 s (exit 0),
  `info` = `pilotwings`.
- The aarch64 cross build runs under `qemu-aarch64-static` with arm64 Mesa llvmpipe: it boots to the title screen
  (about 2 fps; emulated, only a smoke test, **no performance information**).
- Found by looking: a dark trapezoid under the glider (the shadow volume layer without its depth pass) was removed
  by skipping the volume (see above); the reference has a real shadow.

Reproduce (paths are yours):

```sh
ports/pilotwings/build.sh --native /tmp/pw "$ROM"
export PIDEN_ROM="$ROM" PIDEN_GAME_DIR=/tmp/pwgame PIDEN_RUN=/tmp/pwrun MESA_GLES_VERSION_OVERRIDE=2.0 \
       LIBGL_ALWAYS_SOFTWARE=1 SDL_AUDIODRIVER=dummy PW64_STATS=1 PW64_WINDOW=640x480
xvfb-run -a -s "-screen 0 1280x720x24" sh -c '
  /tmp/pw/pilotwings-pi.x86_64 &
  python3 -s ports/pilotwings/tools/drive.py /tmp/pwrun wait:19 shot:title.bmp press:a wait:2 press:a wait:2 press:a \
      wait:2 press:a wait:2 press:a wait:2 press:a wait:3 press:a wait:8 shot:flight.bmp quit; wait'
```

(`drive.py` is standard-library Python; `shot:` writes the 24-bit BMP the web remote would get.)

## Numbers (x86_64 container, llvmpipe; not the Pi)

- Program: 1.93 MB (aarch64) / 1.99 MB (x86_64), stripped, fat LTO.
- Flight (hang glider, Holiday Island): about 310 draw calls and 8,000-11,500 vertices per frame, 59 tasks/s,
  436 textures = 2.4 MB of GL texture memory, uploads almost only on scene changes, 31 shader programs in a whole run.
  Menus: 80-120 draws.
- Memory: 143 MB RSS at 426x240 of which 76 MB is the mapped Mesa/LLVM software rasteriser (not on the Pi); the program's
  own anonymous memory is 67 MB (heap about 41 MB: the ROM, caches, queues; 8 MB RDRAM). Flight at 640x480 under llvmpipe: 185 MB.
- CPU (one core = 100%), flight, 60 fps: game thread (C game logic + display-list interpreter) 5-6%, of which the
  interpreter is 0.6-0.9 ms per task (about 4-5%), so the decomp's own logic is about 1% or less; main thread (GL
  submission, texture upload, present) 12-21% = 2-3.5 ms per frame (llvmpipe's raster threads, 75-87%, do not exist on the Pi).

## Estimate for a Pi Zero 2 W (1.0-1.3 GHz Cortex-A53, VideoCore IV) — NOT measured

A53 per-clock throughput is roughly a quarter to a sixth of the desktop core used here, so scale the CPU numbers
by about 5-6: interpreter 4-5 ms per frame, game logic about 1-3 ms (both on the game thread), GL submission
roughly 12-20 ms per frame on the main thread (the vc4 driver validates every draw; ~300 draws with state changes).
They run on different cores, so the frame time is set by the main thread: **expect about 30-45 fps in busy flight and
60 in menus at 426x240 or 320x240, a little less at 640x480** (the GPU is not the limit at those sizes: roughly 0.3-0.9 Mpixel per
frame with 2-3x overdraw). Treat this as a guess until it has run on the device.

What to cut first, in this order: (1) `PW64_FPS=30` (halves submission and interpretation, game speed unchanged);
(2) a smaller render size (`PIDEN_RES=426x240` or `320x240`); (3) merge neighbouring draws with equal state in
`hle.rs`/`gles.rs` (many draws are 6-36 vertices; not done yet) and skip depth-less alpha overlays far away;
(4) `PW64_MIPS=0` (saves mip generation on uploads); (5) keep `PW64_INFINITE_*` off (default).

## Known gaps

- No glider/pilot shadow on the ground (see above); other small differences: no per-pixel LOD, bilinear instead of
  the N64's 3-point filter, no MSAA.
- Single player only (split screen is not in this build).
- Audio goes through SDL at 48 kHz with a simple linear resampler and a ring buffer; underruns are counted but only
  the dummy device was used here (no sound was heard).
- Rumble, gyro, touch: none.

## Untested on the device

Everything above was run on x86_64 (native, and the aarch64 build under qemu). **Not run on a real Pi:** the KMSDRM
window/context path (`SDL_WINDOW_FULLSCREEN_DESKTOP`, ES 2.0 profile, swap interval), the Mesa vc4 shader compiler on
these shaders (they compile on Mesa's GLSL ES front end, which vc4 shares, but vc4's backend limits are unchecked),
`GL_OES_depth24` availability (the code falls back to 16-bit depth, which may show z-fighting), real frame rates and memory,
real audio output and underruns, physical controllers and the Guide-button home combo, a mid-flight leave during a save.
