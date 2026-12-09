# Conker's Bad Fur Day for PiDen (CBFD-Recompiled, OpenGL ES 2 host)

A native build of Conker's Bad Fur Day for the Raspberry Pi Zero 2 W (Cortex-A53, 512 MB, VideoCore IV, Mesa vc4
GLES 2.0 only, SDL2 KMSDRM, no desktop). The game's MIPS code is **statically recompiled to C from the owner's ROM**
at build time (N64Recomp), run by the N64ModernRuntime, and drawn by our own small renderer that interprets the
F3DEX2CBFD display lists and draws with strict GLES 2.0 (GLSL ES 1.00). RT64 (needs Vulkan/GL 4.5), RecompFrontend
and RmlUi (the launcher) are not used.

**The program built here contains recompiled game code and reads the ROM at run time. It is for the owner's personal
use only and must never be redistributed. Nothing derived from the ROM is, or may ever be, in this repository.**
`ports/conker/` holds only our code: patches against pinned upstream commits, new sources, build scripts, docs.

## Upstreams, pinned commits, licences

| Part | Source | Pin | Licence |
|---|---|---|---|
| CBFD-Recompiled (game config, symbols, hooks, host code, mods) | https://github.com/sciaschi/CBFD-Recompiled | `d5818e0fcd23803ad0fac6a46e439c5da3255696` | MIT |
| N64Recomp (recompiler, submodule) | https://github.com/N64Recomp/N64Recomp | `ffb39cdad1da5de07eaaa48bd1db4a89a7986771` | MIT |
| N64ModernRuntime (librecomp, ultramodern, RSP interpreter, sse2neon; submodule) | https://github.com/N64Recomp/N64ModernRuntime | `cdf5abbd5026fef5c364c676e4667c45e42b6863` | **GPLv3** (COPYING) |
| PiDen bridge (`bridge/piden_bridge.c`) | this repository | - | this repository's licence |
| Our sources in `host/`, `cmake/`, `tools/`, `build.sh` | this directory | - | MIT, same as CBFD (several files are trimmed copies of CBFD host code) |

GLideN64 (GPL) was read as a reference for RDP behaviour only; no code was copied. RT64's patch
(`recomp/rt64.patch` of CBFD, MIT) was the reference for the CBFD lighting and texgen maths.

What the GPL means here: the program statically links N64ModernRuntime, so a *binary* is a combined work under GPLv3.
Our patch `patches/n64modernruntime-piden.patch` is a modification of GPLv3 code and is therefore GPLv3 as well; it
may be published (this repository carries it, which is fine). Our own host sources and the CBFD patch are MIT and can
be combined with GPLv3 code. Distributing a binary would require offering the complete corresponding source under GPLv3
including this directory; but such a binary also contains recompiled game code, which can never be distributed, so
the practical rule is: build it yourself, from your own ROM, for yourself. PiDen does not ship it.

## What was changed

- `patches/cbfd-piden.patch` (on CBFD): two `#if` guards so the code that exists for RT64 builds (frame-effect hook
  skipping) also applies to ours.
- `patches/n64modernruntime-piden.patch` (on top of CBFD's own `recomp/n64modernruntime.patch`):
  `mem_size` 48 MB instead of 512 MB (see Memory), and `RECOMP_ROM_IN_PLACE=1`: the ROM is read from where it is
  instead of being copied into the config dir (the program sets it; no copy of the ROM is ever made).
- `host/` (new): `piden_main.cpp` (trimmed upstream `main.cpp`: no RT64/launcher, signal handlers, env contract),
  `piden_host.cpp` (SDL2 window/KMSDRM, events, PiDen bridge, SDL audio, rumble), `gles2_renderer.cpp` (the
  `RendererContext`: VI-driven presentation), `f3d_interp.cpp` (display list interpreter + RDP state, TMEM, combiner),
  `gles2_backend.cpp` (strict GLES 2.0), `piden_config.cpp` (settings registry in place of the launcher tabs),
  `host/shim/` (header stand-ins).
- `build.sh`, `cmake/aarch64-pi.cmake`, `tools/runpeak.py`.

## Build (x86_64 Debian/Ubuntu PC)

    ports/conker/build.sh --cross  OUTDIR "/path/to/Conker's Bad Fur Day (USA).z64"   # aarch64 for the Pi
    ports/conker/build.sh --native OUTDIR "/path/to/Conker's Bad Fur Day (USA).z64"   # x86_64 for testing

OUTDIR must be outside the PiDen checkout (the script refuses otherwise): `OUTDIR/work` holds a copy of the ROM and
about 65 MB of recompiled C. Needs: `git cmake ninja-build python3 patch clang lld pkg-config`; for `--cross` also
`gcc-aarch64-linux-gnu g++-aarch64-linux-gnu libc6-dev-arm64-cross` and the arm64 `libsdl2-dev:arm64` (multiarch, the
recipe is GoldenPi's `PI-BUILD.md` "Host packages"); for `--native` `libsdl2-dev libgles-dev`. Network is needed only
to clone. It fetches the pinned commit, applies upstream's two patches then ours, builds N64Recomp/RSPRecomp natively,
recompiles the ROM (`recomp/recompile.py`, about 1 s), builds the three bundled mods, then the game.
Outputs: `OUTDIR/conker-pi.arm64` (`conker-pi.x86_64` for `--native`), `OUTDIR/features` (empty: no optional feature),
`OUTDIR/mods/*.nrm`, `OUTDIR/build-report.txt` (time and peak RAM per step), logs. `JOBS=N` (default 3) sets `-j`.

Compiler: clang 18.1.3 (Ubuntu) with lld, target `aarch64-linux-gnu`, `-O2 -mcpu=cortex-a53`. **`-ffp-contract=off`**
everywhere: the recompiled maths expects a separate multiply and add rounding; A53 has FMA and clang would fuse by
default. `-O2` is used rather than `-O3` (RecompiledFuncs is 63 MB of C: size and compile time). sse2neon is
N64ModernRuntime's own `thirdparty/sse2neon` (used by the RSP vector unit emulation); it is on the include path
through the runtime's CMake and built fine for aarch64.

Measured (x86_64 host, 4 cores, `-j2`): whole aarch64 build 124 s wall for 258 compile units, **largest single compiler
process 406 MB resident** (so -j3 needs about 1.2 GB); N64Recomp tools 15 s; ROM recompilation 1 s, 116 MB; mods 8 s.
Binary: 12.3 MB stripped aarch64 (12.9 MB x86_64).

## Run

    PIDEN_ROM=/path/rom.z64 PIDEN_GAME_DIR=/dir ./conker-pi.arm64 [--seconds N] [--stats]

- ROM: `PIDEN_ROM` / `PGR_ROM` / `--rom`. The program hashes it and accepts only the US ROM (`4cbadd3c4e0729dec46af64ad018050eada4f47a`).
- Data: `$PIDEN_GAME_DIR` (else `$PGR_SAVE_DIR`, else `./conker_data`): saves in `<dir>/saves/`
  (`conker.n64.us.1.0.bin`, 2 KB EEPROM, plus `.bak`), settings `general.json graphics.json sound.json`, mods in `<dir>/mods/`.
  No network is used at run time.
- Window: full screen at the desktop size (no mode switch) by default, the 4:3 picture centred with black bars, scaled
  with the chosen filter; `PIDEN_WINDOWED=1` or `CONKER_WINDOW=WxH` give a window (tests). Swaps only happen when a new
  frame may be on screen (the game makes 30 per second, the VI runs at 60), or when frame.bmp / a screenshot is due.
- Exit: `q`, SIGTERM/SIGINT/SIGHUP, SDL_QUIT/F10 and the bridge's quit request all end with status 0 after the save thread
  finished. Losing the X connection ends with one line "display connection lost" and status 1 (Xlib's own exit() used
  to run static destructors with joinable threads and abort()); an uncaught exception or terminate gives status 70 and a line.
  `tools/test-exit.sh PROGRAM ROM [MODS_DIR] [SEED_SAVE]` checks all of these and that the save file is unchanged.
- Render size `PIDEN_RES` / `PG_RENDER_RES` (`WxH`), filter `PIDEN_FILTER` / `PG_RENDER_FILTER` (`nearest`). The game picture is always
  4:3 and the render target is fitted to 4:3 (426x240 renders 320x240); it is scaled to the window by the present pass.
- Bridge: `bridge/piden_bridge.c` is compiled from `$PIDEN_HOME` (nothing copied): input, `PIDEN_RUN` remote channel, preview frame (`frame.bmp`),
  home-button quit. `q` on the remote fifo, the bridge quit request and SIGTERM/SIGINT/SIGHUP all end the game within 0.1 s.
- Debug: `CONKER_STATS=1` (stat line every 5 s), `CONKER_SHOT_EVERY=<frames>` + `CONKER_SHOT_DIR`, `CONKER_VSYNC=0|1`, `CONKER_VOLUME`,
  `CONKER_WINDOW=WxH`, `CONKER_FULLSCREEN=1`, `CONKER_PEEK=0x800D2144,...` (bytes of game memory in the stat line), `CONKER_TRACE_VI`, `CONKER_DUMP_TASK`, `CONKER_TEX_DUMP`, `CONKER_DBG_NODEPTH|NOCULL|SHADER=f|s|t`.

### Settings and mods that work without the launcher

- Mods (upstream's own, built by `build.sh` into `OUTDIR/mods/`; copy to `<dir>/mods/`): `skip_intro` (id `conker_skip_intro`, boots to the
  save-file screen), `skip_cutscenes` (`conker_skip_any_cutscene`), `cheats` (`conker_cheats`). Switch with `CONKER_MOD_SKIP_INTRO=1`,
  `CONKER_MOD_SKIP_CUTSCENES=1`, `CONKER_MOD_CHEATS=1` (0 = off; if any is set, the program writes `mods.json`, which is also what upstream's
  launcher keeps). Verified: skip_intro (the save screen appears about 15 s after start); skip_cutscenes (L = the bridge's `back` button: in the first scene after START the scene id changed from 0x18 to 0x29 about 10 s after pressing L, while without the mod it stayed 0x18 for 130 s); cheats (player health byte 3 without the mod, 6 with it; lives and wallet not checked).
- Options, `<dir>/general.json graphics.json sound.json` or env for one run: `CONKER_OPT_CONKER_DETAIL=AlwaysHighest|Original`,
  `CONKER_OPT_REMEMBER_CHEAT_CODES=On|Off`, `CONKER_OPT_MP_CHARACTERS=Original|12|16`; `sound.json`: `music_volume`, `effects_volume`,
  `speech_volume` (0..100), `sound_mode` (`Stereo|Mono|Headphones`) (loaded, effect not checked).
- skip_cutscenes: L skips a cutscene, also ones never watched; START skips the opening after ~10 s (option `skip_unskippable`, default On).
  cheats: options `infinite_health` (default On), `infinite_lives` (On), `max_cash` (Off), in `<dir>/mod_config/conker_cheats.json`.
- Do NOT work without the launcher / RT64: `show_fps`, `cutscene_aspect`, widescreen, mouse/gyro/look and aim options (`look_*`, `aim_*`; stubbed as no-ops),
  save states, texture packs, achievements, netplay.

## What works (verified on x86_64, llvmpipe forced to GLES 2.0)

`GL_VERSION "OpenGL ES 2.0 Mesa 25.2.8"`, `GLSL ES 1.0.16`. The whole path: boot, all logo screens, title, the Game 1 screen,
the opening cutscenes (throne room, Berri's room, pub), then Conker swimming in the river under player control (stick +
A drove him; reached after about 10 minutes of unskipped intro). Textures (all formats, TLUT, RGBA32 TMEM banks), the two-cycle
combiner, CPU lighting and texgen of the CBFD microcode, depth (with clears by fill), render-to-texture (the game's pause picture and
shadows), VI cropping, rumble, sound (SDL, dummy device in tests: not listened to), saves written (20 non-zero bytes after the game saved) and
left intact on reload. Tested at `PIDEN_RES` 426x240 (nearest), 320x240 and unset (640x480 window): identical picture. Clean exit via `q`
and SIGTERM in 0.1 s. aarch64 build runs under qemu-aarch64-static (llvmpipe arm64, ES 2.0, dummy audio): boots to the logos.

## Known gaps and approximations

- No grey newspaper effect, pause-screen blur, motion blur (CPU effects reading/writing the RDRAM framebuffer; the GPU path does not write back; the blur is skipped).
- No mip LOD (second texture unit uses the next tile at LOD 0), no coverage/AA, simplified blender classification (alpha blend, alpha test, fog colour approximated by mode).
- 4:3 only; the render size is fitted into 4:3.
- Main menu / "INSERT RUMBLE PAK" text appears on the Game 1 screen although a Rumble Pak is reported (also with real hardware this text may be normal; unchecked).
- Only the first minutes plus the river were looked at. Later levels, multiplayer (4 controllers), the TLB-paged code paths of other levels are not exercised.
- Possible aliasing of CPU-written textures: render targets are validated by a sampled RDRAM signature, so a texture the CPU rewrites exactly where a target was is detected only through the sample.

## Memory and performance

- RDRAM: the game uses 8 MB; `mem_size` is **48 MB** (heap 0x01000000, size 32 MB). The runtime reserves 4 GB + guards of address space with `PROT_NONE`
  (not accounted) and `mprotect`s only the 48 MB read-write. Under default heuristic overcommit (`vm.overcommit_memory=0`) a 512 MB read-write
  `mprotect` would be refused on a 512 MB board (that is why upstream's 512 MB was cut). Checked with a test program on this host (mode 0): a 40 GB read-write mmap is refused, a
  40 GB `PROT_NONE` reservation plus a 48 MB `mprotect` read-write inside it succeeds. No sysctl is needed; running a 4 GB virtual reservation needs a 64-bit kernel only. (Not run on the Pi.)
- Resident set on x86 with llvmpipe: 247 MB at the logos (25 s), peak 328 MB (VmHWM) in the cutscenes; llvmpipe's own buffers and shader JIT are included, so the Pi
  figure should be lower. The texture cache budget is 40 MB (decoded textures are RGBA8 or smaller, evicted by age). On the Pi budget about 150-200 MB plus the GPU memory split.
- Rates (x86 llvmpipe, 640x480): 60 presents/s, about 30 display lists/s (the game renders at 30 fps). Per present: logos 30-150 draws, 1-3k triangles; pub/throne
  120-350 draws, 2.6-5k triangles, 3-6k texture-state changes; river 38 draws, 700 triangles. Texture uploads: about 1200-2200 in total over several minutes, 4-7 MB (steady state almost none).
- CPU split in a busy cutscene (per-thread CPU over 10 s): graphics thread (interpreter, vertex transform, GL calls) about 15% of one x86 core, main thread 1.5%,
  the four llvmpipe rasteriser threads about 11% each (software GL, replaced by the VC4 on the Pi), game and audio threads below 1%. The recompiled game logic is cheap.
- Honest estimate for A53 at 1 GHz + VC4: the interpreter is roughly 5-8x slower per core, so a busy scene costs most of one core (the game thread
  and audio are small, so 4 cores are plenty). The limit will be the GPU side: VC4 is fine with 5k small textured triangles but not with 640x480 two-cycle shaders
  with alpha; expect 20-30 fps at 320x240 and below that at 640x480 (an estimate, not a measurement; nothing was run on a Pi).
- What to cut first: redundant texture binds and state changes (3-6k per present vs a few hundred draws: batch by state), the 60 Hz re-present of
  an unchanged frame (the game makes 30), then fog/blender variants that force an expensive shader, then render size.

## Not tested on a device

Everything on the Pi: KMSDRM windowing, EGL/GLES on vc4 (only llvmpipe ES 2.0 and qemu-user were used; vc4 limits such as texture size, 8-bit precision, `highp` in the
fragment shader, shader instruction count can still bite), real audio output and latency, the real performance numbers above, thermal behaviour, 512 MB pressure, controller input via the real
bridge devices (the remote fifo was used), the `GL_OES_depth24` path (falls back to 16 bit depth).
