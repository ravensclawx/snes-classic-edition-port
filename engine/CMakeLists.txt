cmake_minimum_required(VERSION 3.24)
project(clover_snes LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET ON)
FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
FetchContent_Declare(stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG master
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(json)
FetchContent_GetProperties(stb)
if(NOT stb_POPULATED)
  FetchContent_Populate(stb)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)

# LuaJIT 2.0 (vendored): the menu ships LuaJIT 2.0 bytecode, which 2.1 can't
# load. CLOVER_LUAJIT21 links the system LuaJIT 2.1 instead and runs the
# decompiled sources, as the Switch build must (2.0 has no ARM64 backend).
option(CLOVER_LUAJIT21 "Use system LuaJIT 2.1 and Lua sources" OFF)
if(NINTENDO_SWITCH)
  # Prebuilt by switch/build.sh: LuaJIT 2.1 (interpreter only) and snes9x.
  add_custom_target(luajit)
  set(LUAJIT_INC ${CMAKE_SOURCE_DIR}/third_party/luajit21/src)
  set(LUAJIT_LIB ${LUAJIT_INC}/libluajit.a)
elseif(CLOVER_LUAJIT21)
  pkg_check_modules(LUAJIT21 REQUIRED IMPORTED_TARGET luajit)
  add_custom_target(luajit)
  set(LUAJIT_LIB PkgConfig::LUAJIT21)
  set(LUAJIT_INC "")
else()
  set(LUAJIT_DIR ${CMAKE_SOURCE_DIR}/third_party/luajit)
  set(LUAJIT_LIB ${LUAJIT_DIR}/src/libluajit.a)
  set(LUAJIT_INC ${LUAJIT_DIR}/src)
  add_custom_command(OUTPUT ${LUAJIT_LIB}
    COMMAND make -C ${LUAJIT_DIR} -j8 BUILDMODE=static
    WORKING_DIRECTORY ${LUAJIT_DIR}
    COMMENT "Building LuaJIT 2.0")
  add_custom_target(luajit DEPENDS ${LUAJIT_LIB})
endif()

set(CLOVER_DEFAULT_ROOTFS "${CMAKE_SOURCE_DIR}/../reference/rootfs" CACHE PATH "Extracted SNES Classic firmware root")
if(NINTENDO_SWITCH)
  # A plain variable: as a PATH cache entry "sdmc:/" would become "/w/sdmc:/".
  set(CLOVER_DEFAULT_ROOTFS "sdmc:/switch/clover-snes/rootfs")
endif()
set(CLOVER_DEFAULT_CORE "/usr/lib/libretro/snes9x_libretro.so" CACHE FILEPATH "libretro SNES core")

add_executable(clover-snes
  src/main.cpp
  src/gfx/renderer.cpp
  src/gfx/stb_impl.cpp
  src/platform/input.cpp
  src/platform/audio.cpp
  src/clover/scene.cpp
  src/clover/resources.cpp
  src/clover/scene_render.cpp
  src/clover/require.cpp
  src/clover/bind.cpp
  src/clover/bind_world.cpp
  src/clover/bind_res.cpp
  src/clover/bind_sys.cpp
  src/clover/runtime.cpp
  src/clover/font.cpp
  src/clover/text.cpp
  src/emu/retro_core.cpp
  src/mcp/mcp.cpp
  src/mcp/game.cpp)
add_dependencies(clover-snes luajit)
target_include_directories(clover-snes PRIVATE src ${stb_SOURCE_DIR} ${LUAJIT_INC} third_party/libretro)
target_compile_definitions(clover-snes PRIVATE
  CLOVER_DEFAULT_ROOTFS="${CLOVER_DEFAULT_ROOTFS}"
  CLOVER_DEFAULT_CORE="${CLOVER_DEFAULT_CORE}")
target_compile_options(clover-snes PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter)
if(NINTENDO_SWITCH)
  # Everything lives on the SD card; Nintendo's files are never in the .nro.
  target_compile_definitions(clover-snes PRIVATE CLOVER_STATIC_CORE
    CLOVER_DEFAULT_DATA="sdmc:/switch/clover-snes/data")
  # snes9x's libnx build expects RetroArch to supply libretro-common.
  set(LRC ${CMAKE_SOURCE_DIR}/third_party/snes9x/libretro/libretro-common)
  add_library(retrocommon STATIC
    ${LRC}/compat/compat_strl.c ${LRC}/compat/compat_strcasestr.c ${LRC}/compat/compat_posix_string.c
    ${LRC}/compat/fopen_utf8.c ${LRC}/string/stdstring.c ${LRC}/encodings/encoding_utf.c
    ${LRC}/encodings/encoding_deflate.c ${LRC}/encodings/encoding_crc32.c ${LRC}/streams/file_stream.c ${LRC}/streams/file_stream_transforms.c
    ${LRC}/vfs/vfs_implementation.c ${LRC}/file/file_path.c ${LRC}/file/file_path_io.c ${LRC}/time/rtime.c)
  target_include_directories(retrocommon PRIVATE ${LRC}/include ${LRC}/..)
  target_compile_definitions(retrocommon PRIVATE HAVE_LIBNX SWITCH=1 __LIBRETRO__ HAVE_ZLIB)
  target_link_libraries(clover-snes PRIVATE
    ${CMAKE_SOURCE_DIR}/third_party/snes9x/libretro/snes9x_libretro_libnx.a retrocommon z
    PkgConfig::SDL2 ${LUAJIT_LIB} nlohmann_json::nlohmann_json m)
  nx_generate_nacp(clover-snes.nacp NAME "SNES Classic Edition Port" AUTHOR "ravensclawx" VERSION "1.0.0")
  nx_create_nro(clover-snes NACP clover-snes.nacp)
else()
  target_link_libraries(clover-snes PRIVATE PkgConfig::SDL2 ${LUAJIT_LIB} nlohmann_json::nlohmann_json ${CMAKE_DL_LIBS} m)
  # LuaJIT on x86-64 needs the executable to export symbols for C modules.
  target_link_options(clover-snes PRIVATE -Wl,-E)
endif()
