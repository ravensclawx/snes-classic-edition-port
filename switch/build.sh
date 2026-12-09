#!/bin/bash
# Builds clover-snes.nro for Nintendo Switch homebrew inside devkitPro's
# devkitA64 container (nothing is installed on the host):
#
#   podman run --rm -v "$PWD":/w:Z -w /w docker.io/devkitpro/devkita64 switch/build.sh
#
# Output: engine/build-switch/clover-snes.nro. Then switch/stage.sh lays out an
# SD card folder (with your own firmware files, which never go in the .nro).
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
ARCH="-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE"

# 0. Sources, pinned.
fetch() {  # dir url commit
  if [ ! -d "$1/.git" ]; then
    git init -q "$1" && git -C "$1" remote add origin "$2"
    git -C "$1" fetch -q --depth 1 origin "$3" && git -C "$1" checkout -q FETCH_HEAD
  fi
}
fetch engine/third_party/luajit21 https://github.com/LuaJIT/LuaJIT.git b82d612fe6d4d9901e63cb9fb9d7ddd201b03180
fetch engine/third_party/snes9x https://github.com/libretro/snes9x.git f79edacc82d318420d463403b02bd7f4c2582566

# 1. LuaJIT 2.1, interpreter only: homebrew has no easy executable memory,
#    and the menu runs fine on the ARM64 interpreter. buildvm runs on the
#    (64-bit) host, so the host compiler builds it.
if [ ! -f engine/third_party/luajit21/src/libluajit.a ]; then
  make -C engine/third_party/luajit21/src -j"$(nproc)" libluajit.a \
    HOST_CC="gcc" CROSS=aarch64-none-elf- TARGET_SYS=Other BUILDMODE=static \
    TARGET_CFLAGS="$ARCH -ffunction-sections -fdata-sections" \
    XCFLAGS="-DLUAJIT_DISABLE_JIT -DLUAJIT_USE_SYSMALLOC -DLUAJIT_DISABLE_PROFILE -DLUAJIT_SECURITY_PRNG=0"
fi

# 2. snes9x as a static libretro core (no dlopen on Switch).
if [ ! -f engine/third_party/snes9x/libretro/snes9x_libretro_libnx.a ]; then
  make -C engine/third_party/snes9x/libretro platform=libnx -j"$(nproc)"
fi

# 3. The app.
"$DEVKITPRO"/portlibs/switch/bin/aarch64-none-elf-cmake -S engine -B engine/build-switch \
  -DCMAKE_BUILD_TYPE=Release
make -C engine/build-switch -j"$(nproc)"
ls -la engine/build-switch/clover-snes.nro
