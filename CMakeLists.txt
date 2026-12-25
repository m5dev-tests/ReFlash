cmake_minimum_required(VERSION 3.20)

project(ReFlash
  VERSION 0.1.0
  DESCRIPTION "Clean-room C++20 SWF/Flash player"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# Wasm builds take every dependency from Emscripten ports (see
# tools/build_wasm.sh): SDL2, zlib, libpng, libjpeg and freetype all ship there,
# while liblzma and libmpg123 have no port, so ZWS/MP3 input is compiled out.
if(EMSCRIPTEN)
  set(REFLASH_USE_LZMA OFF CACHE BOOL "Decode LZMA-compressed (ZWS) movies" FORCE)
  set(REFLASH_BUILD_TESTS OFF CACHE BOOL "Build the test executables" FORCE)
else()
  option(REFLASH_USE_LZMA "Decode LZMA-compressed (ZWS) movies" ON)
  option(REFLASH_USE_MPG123 "Decode MP3 sounds with libmpg123 instead of the bundled minimp3 decoder" ON)
endif()
option(REFLASH_BUILD_TESTS "Build the test executables" ON)

# Every dependency is a CMake package on desktop; in Wasm they come from
# Emscripten ports, whose -sUSE_* flags install headers into the sysroot and
# link the library, so there is nothing for find_package to discover.
set(REFLASH_PORT_FLAGS "")
set(REFLASH_DEP_LIBS "")
if(EMSCRIPTEN)
  set(REFLASH_PORT_FLAGS
    -sUSE_ZLIB=1 -sUSE_LIBPNG=1 -sUSE_LIBJPEG=1 -sUSE_FREETYPE=1)
  set(FREETYPE_FOUND TRUE)
else()
  find_package(ZLIB REQUIRED)
  find_package(JPEG REQUIRED)
  find_package(PNG REQUIRED)
  find_package(Freetype QUIET)
  if(REFLASH_USE_LZMA)
    find_package(LibLZMA REQUIRED)
  endif()
  list(APPEND REFLASH_DEP_LIBS ZLIB::ZLIB JPEG::JPEG PNG::PNG)
endif()

# libmpg123 decodes the MP3 frames SWF stores in DefineSound/SoundStreamBlock.
# Debian ships no CMake config for it, so probe the header and library directly.
# There is no Wasm port, and probing would find the host's library, so skip it.
if(NOT EMSCRIPTEN)
  find_path(MPG123_INCLUDE_DIR mpg123.h PATH_SUFFIXES x86_64-linux-gnu aarch64-linux-gnu
    PATHS /usr/include /usr/local/include)
  find_library(MPG123_LIBRARY NAMES mpg123 libmpg123
    PATHS /usr/lib /usr/local/lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu)
endif()

# SDL2 for the interactive player. Debian/Ubuntu ship an sdl2-config script but
# no CMake package config, and pkg-config is not guaranteed, so probe the usual
# locations directly.
option(REFLASH_BUILD_PLAYER "Build the interactive SDL2 player (reflash)" ON)
if(REFLASH_BUILD_PLAYER)
  if(EMSCRIPTEN)
    # The SDL2 port (-sUSE_SDL=2) installs its headers in the sysroot and adds
    # the include path itself, so there is no directory to search for.
    set(SDL2_INCLUDE_DIR "")
    set(SDL2_LIBRARY "")
  else()
    find_path(SDL2_INCLUDE_DIR SDL.h
      PATH_SUFFIXES SDL2 include/SDL2
      PATHS /usr/include /usr/local/include)
    find_library(SDL2_LIBRARY NAMES SDL2 libSDL2
      PATHS /usr/lib /usr/local/lib /usr/lib/x86_64-linux-gnu)
    if(NOT SDL2_INCLUDE_DIR OR NOT SDL2_LIBRARY)
      message(STATUS "SDL2 not found: the reflash player will not be built")
      set(REFLASH_BUILD_PLAYER OFF)
    endif()
  endif()
endif()

add_library(reflash_warnings INTERFACE)
if(MSVC)
  target_compile_options(reflash_warnings INTERFACE /W4 /permissive-)
else()
  target_compile_options(reflash_warnings INTERFACE -Wall -Wextra)
endif()

add_library(reflash_core STATIC
  src/core/player.cpp
  src/avm/avm1/action.cpp
  src/avm/avm1/clip.cpp
  src/avm/avm1/shared_object.cpp
  src/swf/stream.cpp
  src/swf/tags.cpp
  src/swf/reader.cpp
  src/swf/shape.cpp
  src/swf/inflate.cpp
  src/swf/bitmap_tags.cpp
  src/swf/text_tags.cpp
  src/render/text.cpp
  src/media/image.cpp
  src/media/audio.cpp
  src/render/surface.cpp
  src/render/filter.cpp
  src/render/rasterizer.cpp
  src/render/sw/backend_sw.cpp
  src/swf/display_tags.cpp
  src/swf/sound_tags.cpp
  src/swf/action_tags.cpp
  src/swf/action_block.cpp
  src/render/displaylist.cpp
  src/avm/native/display_natives.cpp
  src/avm/native/bitmap_natives.cpp
  src/avm/native/text_natives.cpp
  src/core/gc.cpp
  src/core/name.cpp
  src/swf/abc.cpp
  src/avm/avm2/verify.cpp
  src/avm/avm2/interp.cpp
  src/core/traits.cpp
  src/core/scriptobject.cpp
  src/avm/native/natives.cpp
  src/avm/native/object_natives.cpp
  src/avm/native/array_natives.cpp
  src/avm/native/string_natives.cpp
  src/avm/native/math_natives.cpp
  src/avm/native/date_natives.cpp
)

# Tests include shared helpers from tests/support.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/tests)

target_include_directories(reflash_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(reflash_core PUBLIC REFLASH_HAVE_LZMA=$<BOOL:${REFLASH_USE_LZMA}>)

target_link_libraries(reflash_core
  PUBLIC ${REFLASH_DEP_LIBS}
  PRIVATE reflash_warnings
)
if(REFLASH_PORT_FLAGS)
  target_compile_options(reflash_core PUBLIC ${REFLASH_PORT_FLAGS})
  target_link_options(reflash_core PUBLIC ${REFLASH_PORT_FLAGS})
endif()
if(REFLASH_USE_LZMA)
  target_link_libraries(reflash_core PUBLIC LibLZMA::LibLZMA)
endif()

if(REFLASH_USE_MPG123 AND MPG123_INCLUDE_DIR AND MPG123_LIBRARY)
  target_compile_definitions(reflash_core PRIVATE REFLASH_HAVE_MPG123=1)
  target_include_directories(reflash_core PRIVATE ${MPG123_INCLUDE_DIR})
  target_link_libraries(reflash_core PRIVATE ${MPG123_LIBRARY})
  message(STATUS "MP3 audio: libmpg123")
else()
  message(STATUS "MP3 audio: bundled minimp3 decoder")
endif()

if(FREETYPE_FOUND)
  target_compile_definitions(reflash_core PRIVATE REFLASH_HAVE_FREETYPE=1)
  if(NOT EMSCRIPTEN)
    target_link_libraries(reflash_core PRIVATE Freetype::Freetype)
  endif()
endif()

add_executable(swfdump tools/swfdump.cpp)
target_link_libraries(swfdump PRIVATE reflash_core reflash_warnings)

add_executable(probe tools/probe.cpp)
target_link_libraries(probe PRIVATE reflash_core reflash_warnings)

add_executable(swfrender tools/swfrender.cpp)
target_link_libraries(swfrender PRIVATE reflash_core reflash_warnings)

if(REFLASH_BUILD_PLAYER)
  add_library(reflash_host STATIC src/host/sdl_host.cpp)
  target_include_directories(reflash_host
    PUBLIC ${SDL2_INCLUDE_DIR}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(reflash_host PUBLIC reflash_core PRIVATE ${SDL2_LIBRARY} reflash_warnings)
  if(EMSCRIPTEN)
    target_compile_options(reflash_host PUBLIC -sUSE_SDL=2)
    target_link_options(reflash_host PUBLIC -sUSE_SDL=2)
  endif()

  add_executable(reflash tools/reflash_main.cpp)
  target_link_libraries(reflash PRIVATE reflash_host reflash_core reflash_warnings)

  if(EMSCRIPTEN)
    # Browser player: reflash.js + reflash.wasm (plus reflash.data when movies
    # are preloaded), driven by web/index.html through requestAnimationFrame.
    set(REFLASH_WASM_LINK_FLAGS "" CACHE STRING
        "Extra emcc link flags for the browser player, e.g. --preload-file")
    set_target_properties(reflash PROPERTIES SUFFIX ".js" OUTPUT_NAME "reflash")
    if(REFLASH_WASM_LINK_FLAGS)
      # SHELL: keeps the string verbatim: target_link_options de-duplicates
      # plain items, which would collapse repeated --preload-file flags.
      target_link_options(reflash PRIVATE "SHELL:${REFLASH_WASM_LINK_FLAGS}")
    endif()
    target_link_options(reflash PRIVATE
      -sUSE_ZLIB=1
      -sUSE_LIBPNG=1
      -sUSE_LIBJPEG=1
      -sUSE_FREETYPE=1
      -sALLOW_MEMORY_GROWTH=1
      -sEXIT_RUNTIME=0
      -sINVOKE_RUN=0
      -sFORCE_FILESYSTEM=1
      # IDBFS backs the shared-object directory so a movie's save survives a
      # reload; it is a library, not a -s flag.
      -lidbfs.js
      -sSTACK_SIZE=8388608
      -sEXPORTED_FUNCTIONS=_main
      -sEXPORTED_RUNTIME_METHODS=FS,callMain
    )
  endif()
endif()

enable_testing()

if(REFLASH_BUILD_TESTS AND REFLASH_BUILD_PLAYER)
  add_executable(test_host tests/test_host.cpp)
  target_link_libraries(test_host PRIVATE reflash_host reflash_core reflash_warnings)
  add_test(NAME host COMMAND test_host)
  set_tests_properties(host PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
endif()

if(REFLASH_BUILD_TESTS)
add_executable(test_pacing tests/test_pacing.cpp)
target_link_libraries(test_pacing PRIVATE reflash_core reflash_warnings)
add_test(NAME pacing COMMAND test_pacing)

add_executable(test_sanity tests/test_sanity.cpp)
target_link_libraries(test_sanity PRIVATE reflash_core reflash_warnings)
add_test(NAME sanity COMMAND test_sanity)

add_executable(test_swf_reader tests/test_swf_reader.cpp)
target_link_libraries(test_swf_reader PRIVATE reflash_core reflash_warnings)
add_test(NAME swf_reader COMMAND test_swf_reader)

add_executable(test_render_sw tests/test_render_sw.cpp)
target_link_libraries(test_render_sw PRIVATE reflash_core reflash_warnings)
add_test(NAME render_sw COMMAND test_render_sw)

add_executable(test_avm2_hello tests/test_avm2_hello.cpp)
target_link_libraries(test_avm2_hello PRIVATE reflash_core reflash_warnings)
add_test(NAME avm2_hello COMMAND test_avm2_hello)

add_executable(test_avm2_natives tests/test_avm2_natives.cpp)
target_link_libraries(test_avm2_natives PRIVATE reflash_core reflash_warnings)
add_test(NAME avm2_natives COMMAND test_avm2_natives)

add_executable(test_displaylist tests/test_displaylist.cpp)
target_link_libraries(test_displaylist PRIVATE reflash_core reflash_warnings)
add_test(NAME displaylist COMMAND test_displaylist)

add_executable(test_bitmaps tests/test_bitmaps.cpp)
target_link_libraries(test_bitmaps PRIVATE reflash_core reflash_warnings)
add_test(NAME bitmaps COMMAND test_bitmaps)

add_executable(test_text tests/test_text.cpp)
target_link_libraries(test_text PRIVATE reflash_core reflash_warnings)
add_test(NAME text COMMAND test_text)

add_executable(test_filters tests/test_filters.cpp)
target_link_libraries(test_filters PRIVATE reflash_core reflash_warnings)
add_test(NAME filters COMMAND test_filters)

add_executable(test_input tests/test_input.cpp)
target_link_libraries(test_input PRIVATE reflash_core reflash_warnings)
add_test(NAME input COMMAND test_input)

add_executable(test_load_movie tests/test_load_movie.cpp)
target_link_libraries(test_load_movie PRIVATE reflash_core reflash_warnings)
add_test(NAME load_movie COMMAND test_load_movie)

add_executable(test_shared_object tests/test_shared_object.cpp)
target_link_libraries(test_shared_object PRIVATE reflash_core reflash_warnings)
add_test(NAME shared_object COMMAND test_shared_object)

add_executable(test_audio tests/test_audio.cpp)
target_link_libraries(test_audio PRIVATE reflash_core reflash_warnings)
add_test(NAME audio COMMAND test_audio)

add_executable(test_avm1 tests/test_avm1.cpp)
target_link_libraries(test_avm1 PRIVATE reflash_core reflash_warnings)
add_test(NAME avm1 COMMAND test_avm1)

endif()  # REFLASH_BUILD_TESTS
