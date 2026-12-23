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

find_package(ZLIB REQUIRED)
find_package(LibLZMA REQUIRED)
find_package(JPEG REQUIRED)
find_package(PNG REQUIRED)
find_package(Freetype QUIET)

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
  src/swf/stream.cpp
  src/swf/tags.cpp
  src/swf/reader.cpp
  src/swf/shape.cpp
  src/swf/inflate.cpp
  src/swf/bitmap_tags.cpp
  src/swf/text_tags.cpp
  src/render/text.cpp
  src/media/image.cpp
  src/render/surface.cpp
  src/render/filter.cpp
  src/render/rasterizer.cpp
  src/render/sw/backend_sw.cpp
  src/swf/display_tags.cpp
  src/swf/action_tags.cpp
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

target_link_libraries(reflash_core
  PUBLIC ZLIB::ZLIB LibLZMA::LibLZMA
  PRIVATE reflash_warnings JPEG::JPEG PNG::PNG
)

if(FREETYPE_FOUND)
  target_compile_definitions(reflash_core PRIVATE REFLASH_HAVE_FREETYPE=1)
  target_link_libraries(reflash_core PRIVATE Freetype::Freetype)
endif()

add_executable(swfdump tools/swfdump.cpp)
target_link_libraries(swfdump PRIVATE reflash_core reflash_warnings)

add_executable(swfrender tools/swfrender.cpp)
target_link_libraries(swfrender PRIVATE reflash_core reflash_warnings)

enable_testing()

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

add_executable(test_avm1 tests/test_avm1.cpp)
target_link_libraries(test_avm1 PRIVATE reflash_core reflash_warnings)
add_test(NAME avm1 COMMAND test_avm1)
