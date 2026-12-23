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

add_library(reflash_core STATIC
  src/core/player.cpp
)

target_include_directories(reflash_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(MSVC)
  target_compile_options(reflash_core PRIVATE /W4 /permissive-)
else()
  target_compile_options(reflash_core PRIVATE -Wall -Wextra)
endif()

enable_testing()

add_executable(test_sanity tests/test_sanity.cpp)
target_link_libraries(test_sanity PRIVATE reflash_core)
add_test(NAME sanity COMMAND test_sanity)
