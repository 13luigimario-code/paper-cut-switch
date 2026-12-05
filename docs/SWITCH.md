# Paper Cut on Nintendo Switch (homebrew)

Paper Cut builds as a Switch homebrew app (`.nro`) for a console running Atmosphère. It plays from your own disc
image of the GameCube game, as on every other platform: nothing from the game comes with it.

> **Status: experimental, not yet built or played.** The Switch port was written without a devkitPro toolchain or a
> console to try it on. Its disc reader is tested on a computer (below), but no NRO has been compiled from this code
> yet, nor run on hardware. Expect a round of compile fixes before the first build, and tuning once it runs. What
> has and hasn't been checked is listed at the end of this page.

## Installing

1. A Switch that runs homebrew: Atmosphère, and the homebrew menu (hbmenu) or Sphaira.
2. Copy `papercut-us.nro` (or `-jp`, `-eu`, for your disc's region) to `sdmc:/switch/papercut/`.
3. Copy your disc image into `sdmc:/switch/papercut/discs/`. ISO, GCM, CISO, GCZ and RVZ (Zstandard or
   uncompressed) are read; RVZ is the smallest. To make one, see Dolphin's guide to
   [ripping games](https://dolphin-emu.org/docs/guides/ripping-games/). A WIA, WBFS, NFS or TGC image, or an RVZ
   compressed with bzip2 or LZMA, can be converted to RVZ (Zstandard) or ISO with Dolphin.
4. Start Paper Cut from the homebrew menu **in title takeover**: hold **R** while you start any game from the
   HOME menu, then choose Paper Cut. Started from the album (applet mode, about 400 MiB) it says so and stops: the
   game needs the console's full memory. (`TTYD_SWITCH_APPLET=1` in `env.txt` tries anyway.)
5. The launcher lists the disc images in `discs/`. Pick yours and play.

One NRO plays one region's discs, as on iPhone and Android. Keep the three side by side if you have discs from
more than one region.

## Where things are

Everything is in `sdmc:/switch/papercut/`:

| What | Where |
| --- | --- |
| disc images | `discs/` |
| settings, memory cards (`.gci`, interchangeable with Dolphin), quick resume | the folder itself, as on a computer's user folder |
| pipeline and texture caches | `cache/` |
| mods, texture packs, Lua scripts | `mods/` and the other folders [MODDING.md](MODDING.md) names |
| the last run's log | `log.txt` |
| a crash's report | `crash.txt` |
| switches for testing | `env.txt`: `NAME=value` lines, read at start |

## Controls

Joy-Cons (attached or detached), the Pro Controller and other controllers the console pairs work through SDL3, as
any controller does elsewhere: A, B, X, Y as the GameCube's, ZL/ZR and L/R for L, R and Z (rebindable under
Settings > Controls), the right stick as the C-stick. **−** (Minus) opens Paper Cut's settings; **− and +** held
together quit, after saving where you are, back to the HOME menu (the whole program ends, its threads with it, rather than
handing the process back to the homebrew menu). HOME suspends the game as any game; *Close* from the HOME menu saves
first too.

## Performance

At its first start Paper Cut sets the **Switch preset**, chosen for the Tegra X1:

- **Resolution**: the game drawn at 2x (960 lines) docked and 1x (480 lines) in handheld mode, then scaled to the
  screen; switching between the two is followed as it happens. Each mode's choice is kept on its own
  (`switch_res_docked`, `switch_res_handheld`; 0 is the screen's own size).
- **Frame rate**: the game always runs at 60. Battery saver is set to *On battery*, which on the Switch means
  handheld mode: there every other frame is drawn (30 a second reach the screen), docked all 60 are. Set Battery
  saver to *Off* for 60 in handheld mode too, or *Always* for 30 docked as well.
- **Effects off**: anti-aliasing, supersampling, post filters, texture upscaling, bloom, HDR, the paper effects
  (shadows, edges, physics) and rewind. Anisotropic filtering at 2x. Each can go back on under Graphics.
- **Clocks** (`switch_clocks`): 1, the default, runs the console at the fastest clocks it gives its own games (CPU
  1785 MHz, GPU 768 MHz docked and 460.8 MHz handheld, memory 1600 MHz), not an overclock; 2 the CPU's alone; 0
  leaves the system's (homebrew's slower defaults). The system's are put back when Paper Cut quits. An overclock
  tool such as sys-clk takes precedence over these.
- **Threads**: the game on core 0, the renderer on core 1, shader compiles, texture loads and caches on core 2 at a
  lower priority (libnx would otherwise start every thread on the game's core).
- **Shaders**: Dawn compiles pipelines the first time each is needed, in the background (no frame waits on one);
  a new room can show pop-in once. They are cached in `cache/`, so the second visit has none. A release can bundle
  the pipeline seed (`initial_pipeline_cache.db`, [TECHNICAL.md](TECHNICAL.md)) in the NRO's romfs, which builds
  them all at start instead.

## What isn't there

- Updates from inside the game, the launcher's other-version starts, Discord status, speech (TTS), code mods as
  libraries (Lua mods, texture packs, text packs and built-in code mods work), the second screen companion and
  online play's direct connections (relay rooms remain) — Horizon runs no other programs and loads no libraries.
- Touch controls are off by default (the console's controllers are always there).
- Wii disc images (no game needs them) and the formats under *Installing*.

## Settings and switches

| Setting (`settings.txt`) | |
| --- | --- |
| `switch_clocks` | 0 system clocks, 1 the fastest stock clocks (default), 2 the CPU's only |
| `switch_res_docked`, `switch_res_handheld` | each mode's resolution: multiples of 480 lines, 0 the screen's |
| `battery_saver` | 0 off, 1 in handheld mode (the preset), 2 always |

| `env.txt` | |
| --- | --- |
| `TTYD_SWITCH_APPLET=1` | start in applet mode anyway (expect it to run out of memory) |
| `TTYD_SWITCH_CLOCKS=0/1/2` | this run's clock profile, whatever the setting |
| `TTYD_SET_<setting>=<value>` | any setting for this run only, as on every platform |
| `AURORA_ROBUST=0` | Dawn's bounds checks off (faster shaders; a bad read may then crash the GPU) |

## Building it

The build runs on Linux (or WSL, or macOS with devkitPro) in two steps: the dependencies once, then the game.

You need devkitPro (`switch-dev`, with `switch-zlib` and `switch-zstd`), Mesa for Horizon's Vulkan driver
(NVK, [danfromtico/mesa-switch](https://github.com/danfromtico/mesa-switch): its static `libvulkan.a` in
devkitPro's portlibs), clang 18 or newer with llvm-ar and llvm-nm, CMake 3.25+, Ninja, Python 3 and git. The
[switch-dev](https://github.com/danfromtico/switch-dev) Docker image has devkitPro and Mesa ready; add a newer
clang (`.github/workflows/switch.yml` does both).

```sh
git clone --recurse-submodules <this repository> && cd paper-cut
bash tools/switch/build_deps.sh               # SDL3, abseil and Dawn for Horizon -> build-switch-deps (once)
cmake -S . -B build-switch-us -G Ninja --toolchain cmake/toolchains/switch.cmake \
      -DTTYD_VERSION=G8ME01 -DTTYD_BACKEND=aurora -DCMAKE_BUILD_TYPE=Release
ninja -C build-switch-us ttyd_nro             # build-switch-us/papercut-us.nro
```

`G8MJ01` and `G8MP01` build the Japanese and European NROs. `TTYD_SWITCH_CLANG=/path/to/clang-20` picks the
compiler. To try a build quickly, `nxlink -s build-switch-us/papercut-us.nro` sends it to the homebrew menu's
netloader and shows its log on the computer.

### How the build fits together

- **The compiler.** The game and Paper Cut are compiled with clang, as everywhere else (the RELs' and save states'
  data sections use `#pragma clang section`, and the game's scripts rely on clang's `excess-initializers` error),
  for `aarch64-none-elf` against devkitA64's own newlib, libstdc++ and libnx; devkitA64's g++ links with libnx's
  `switch.specs`. libnx's thread pointer is out of clang's reach, so clang's objects use emulated thread-locals
  (`-femulated-tls`, runtime in `port/switch/emutls_switch.c`). See `cmake/toolchains/switch.cmake`.
- **Dependencies** (`tools/switch/build_deps.sh`, built with devkitA64's GCC):
  SDL3 from devkitPro's Switch branch, with `port/switch/patches/sdl-switch-vulkan-window.patch` (a window without
  OpenGL gets no EGL surface, leaving the NWindow to Vulkan); Dawn at Aurora's pinned revision of
  [encounter/dawn](https://github.com/encounter/dawn), which supports Horizon (`DAWN_PLATFORM_SWITCH`: the NWindow
  surface through `VK_NN_vi_surface`, the driver linked in), Vulkan only, with
  `port/switch/patches/dawn-switch-no-layer-list.patch`; abseil at Aurora's pin with the Horizon changes Dawn
  carries for its own copy.
- **Aurora** gets `port/patches/aurora/0100-switch-horizon-window-surface-backends-and-threads.patch`: the window,
  the NWindow surface, Vulkan as the only backend, thread cores and priorities, robust buffer access.
- **The disc reader** is `port/switch/nod_switch.cpp`: nod's C interface (`port/switch/include/nod.h`), so Aurora's
  DVD layer builds unchanged, over ISO/GCM, CISO, GCZ and RVZ. (nod is Rust; Horizon has no Rust standard library.)
- **The platform layer**, `port/switch`: start-up (log, romfs, sockets, applet check, HOME's Close), clocks, docked
  and handheld, the preset, threads over the cores with 8 MiB stacks (`--wrap=pthread_create`), the POSIX calls
  newlib lacks, SQLite's file locks (`--wrap=fcntl`), `dlsym`/`dladdr` from the NRO's own symbol table (written into
  its romfs at link time by `tools/switch/symtab.py`; mods find the game's functions by name with it), crash reports
  from libnx's exception handler through `crash_pc.c`'s usual handlers, entropy for Mbed TLS.
- **The NRO**: `elf2nro` with a NACP ("Paper Cut (US)"), the icon (`port/switch/icon.jpg`, Paper Cut's own) and the
  romfs.

### Testing the disc reader on a computer

```sh
python3 tests/switch/make_test_discs.py build-test-discs
c++ -std=c++20 -Iport/switch/include tests/switch/nod_switch_test.cpp port/switch/nod_switch.cpp -lz -lzstd \
    -o nod_switch_test && ./nod_switch_test build-test-discs
```

`make_test_discs.py` writes a made-up GameCube disc (no game data) as ISO, CISO, GCZ and RVZ (stored, Zstandard,
and with packed junk data); the test reads every file through nod's interface, as Aurora does, and the whole disc,
and compares them with the ISO.

## Checked so far, and not yet

Checked, without devkitPro or a console:

- the disc reader: every format above, under AddressSanitizer and UndefinedBehaviorSanitizer, against a synthetic
  disc (its RVZ junk data is generated by the same algorithm the reader uses, so it checks the stepping, not a
  real disc's seeds).
- Paper Cut's C sources and the Switch layer's, preprocessed and parsed for Horizon against libnx's and devkitPro
  newlib's headers (the Aurora patch applies to the patched tree; the SDL and Dawn patches apply to their pinned
  revisions).

Not yet:

- a full compile and link with devkitA64 (C++ sources were only checked against stand-in C++ headers), and the
  dependencies' build on Horizon (abseil's Horizon changes are Dawn's, made for a newer abseil).
- anything on a console: start-up, Vulkan through NVK on the NWindow, the frame rate at each preset, the clocks,
  docking, controllers, HOME and sleep, the memory a full game takes, mods' lookups by name.
- RVZ images from Dolphin (the junk data's seeds of a real disc).

Prior art this port follows: the Twilight Princess port (Dusklight NX, and Alek's Ultimate NX Edition), which runs
Aurora and Dawn on NVK with SDL3 on libnx; [encounter/dawn](https://github.com/encounter/dawn)'s Horizon support;
devkitPro's SDL3 Switch branch; Mesa for Horizon by danfromtico and HayatoG's switch-nvk.
