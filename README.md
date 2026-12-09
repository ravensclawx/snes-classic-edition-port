# snes-classic-edition-port

An unofficial, from-scratch reimplementation of the runtime behind the Super
NES Classic Edition's home menu, in C++ and SDL2. It runs the console's **own**
menu (its Lua scripts, scenes, fonts, sounds and artwork) loaded at runtime
from a firmware dump you make from your own console. Games run through a
libretro SNES core.

It builds for:

- **Desktop Linux**: runs the firmware's LuaJIT 2.0 bytecode directly.
- **Nintendo Switch homebrew** (`.nro`): runs on LuaJIT 2.1's ARM64
  interpreter, with the snes9x core linked in.

> **No Nintendo files are in this repository**, and none are put in the build
> output. You need your own Super NES Classic and your own dump of its
> firmware. Don't share your dump, or anything made from it.

## What works

- The whole menu: first-boot language, the home row, sorting, the menu bar
  (display, options, language, legal notices, manuals), demos.
- Games through libretro, with Reset back to the menu: the suspend point
  floats in on its card, to lock into one of four slots.
- Rewind, as the console's player (canoe) does it: the replay plays forward
  from about a minute back; L/R jump between 12-second chapters, Y pauses,
  START carries on from there, B goes back.
- My Play demos, display modes (4:3, pixel perfect, CRT) and the decorative
  frames.
- Battery saves, suspend points and play time, kept between launches.
- Sound: the console's ROMs have their sound samples taken out (canoe plays
  them from a PCM section of each `.sfrom`); they're put back when a game's
  ROM is first unpacked, so any SNES core plays them.

## Your firmware dump

Extract your console's root filesystem into `reference/rootfs`. The menu lives
at `reference/rootfs/usr/share/ui/snes-usa` and the games at
`reference/rootfs/usr/share/games`. `reference/` is in `.gitignore`.

The Switch build (and a LuaJIT 2.1 desktop build) can't load LuaJIT 2.0
bytecode, so they run Lua **sources** instead. Decompile the menu's scripts
and the licences page with
[luajit-decompiler-v2](https://github.com/marsinator358/luajit-decompiler-v2),
keeping the folder layout:

```sh
R=reference/rootfs/usr/share/ui/snes-usa/resources
D=reference/decompiled
find "$R" -name '*.lua' | while read -r f; do
  o="$D/${f#"$R"/}"; mkdir -p "$(dirname "$o")"; ljdec "$f" "$o"
done
mkdir -p "$D/legal"
ljdec reference/rootfs/usr/share/legal/licenses.lua "$D/legal/licenses.lua"
```

## Desktop

You need CMake ≥ 3.24, a C++20 compiler, pkg-config, SDL2 and a libretro SNES
core. The default core is snes9x (`/usr/lib/libretro/snes9x_libretro.so`). Any
SNES core works with `--core`.

```sh
cd engine
cmake -S . -B build
make -C build -j"$(nproc)"
./build/clover-snes
```

Options:

| Option | |
|---|---|
| `--rootfs DIR` | firmware root (default `reference/rootfs`, or `$CLOVER_SNES_ROOTFS`) |
| `--data DIR` | saves and settings (default `~/.local/share/clover-snes`) |
| `--scripts DIR` | run the menu from Lua sources in `DIR` |
| `--core FILE` | libretro SNES core |
| `--fullscreen` | start fullscreen (F11 toggles) |
| `--prepare-roms` | unpack every game's ROM (sound samples put back) and quit |

`--record OUT.mp4 --timeline FILE` renders every frame at a fixed 60 fps
into ffmpeg, driven by a timeline of `FRAME BUTTON [FRAMES]` lines and an
`end FRAME` line. The frame count runs across the menu and games alike, and
the sound is recorded in step with the picture.

To build against the system's LuaJIT 2.1 instead (the same script path as the
Switch, handy for testing it), add `-DCLOVER_LUAJIT21=ON` and use a separate
build folder.

**Buttons:** the menu goes by the letters on the buttons; in a game the pad is
read by position, as on a Super NES controller (right face button A, bottom B,
top X, left Y).
**Keyboard:** arrows, Enter/Z (A), Backspace/X (B), C (X), V (Y), Q/E (L/R),
Tab (Select), Esc (Start).
**In a game:** Guide/Home or F1, or hold Select + Start for a second, is the
Reset button.

## Nintendo Switch

The build runs inside devkitPro's container, so nothing is installed on your
machine:

```sh
podman run --rm -v "$PWD":/w:Z -w /w docker.io/devkitpro/devkita64 switch/build.sh
switch/stage.sh
```

`build.sh` fetches LuaJIT 2.1 and snes9x at pinned commits, builds them, and
produces `engine/build-switch/clover-snes.nro`. `stage.sh` (which needs the
desktop build, to unpack the ROMs) lays out the SD card in `switch/sd/` from
your dump:

```
sdmc:/switch/clover-snes/
  clover-snes.nro
  rootfs/       your firmware files (menu, games, frames, rewind UI)
  decompiled/   the decompiled menu scripts and licences
  data/         saves, settings, unpacked ROMs and log.txt
```

Copy `switch/sd/` to the root of the SD card of a Switch that runs homebrew. On
an emulator such as Eden, put it in the emulator's `sdmc` folder. Run it from
the Homebrew Menu.

**In a game:** hold **Minus + Plus** for a second to Reset. The Home button
belongs to the system.

## Layout

```
engine/src/clover/    the menu runtime: scenes, animation, rendering, text, sound, Lua bindings
engine/src/platform/  SDL2 renderer, audio and input
engine/src/mcp/       the console's launcher and player: title list, game loop, suspend points, rewind
engine/src/emu/       libretro frontend (dlopen on desktop, static on Switch)
switch/               Switch build and SD card staging
```

## Third-party code

- [LuaJIT](https://luajit.org) 2.0 (vendored in `engine/third_party/luajit`) and
  2.1, MIT licence.
- [libretro](https://www.libretro.com) API header, MIT licence, and
  libretro-common (built for the Switch from snes9x's copy), MIT licence.
- [snes9x](https://github.com/libretro/snes9x), linked into the Switch build,
  under its own non-commercial licence.
- [nlohmann/json](https://github.com/nlohmann/json) and
  [stb](https://github.com/nothings/stb), fetched by CMake.
- [SDL2](https://libsdl.org), zlib licence.

## Licence

MIT (see `LICENSE`). The Switch `.nro` links snes9x, so it also comes under
snes9x's licence: free for non-commercial use, with its licence text included
(the release zip has it as `snes9x-license.txt`).

## Legal

This is an independent project and is not affiliated with or endorsed by
Nintendo. "Nintendo", "Super NES" and "Nintendo Switch" are trademarks of
Nintendo. No Nintendo code, scripts or assets are in this repository.
