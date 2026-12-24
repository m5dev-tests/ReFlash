# ReFlash

ReFlash is a clean-room, cross-platform SWF/Flash player written in C++20 and
released under the GNU General Public License v3.0.

The goal is a modern, portable implementation: parse SWF content, execute
ActionScript (AVM1 and AVM2), render through OpenGL or a software fallback, and
play embedded audio and video — with no code inherited from the original Flash
Player or from existing open-source players.

## Status

Early bootstrap. The repository currently contains only the build skeleton, a
minimal player interface, and a sanity test. Everything else is to be built.

## Layout

```
include/swf/     public headers
src/core/        player lifecycle and glue
src/swf/         SWF tag parsing and file format
src/avm/avm2/    ActionScript 3 virtual machine
src/avm/avm1/    ActionScript 1/2 virtual machine
src/avm/native/  native bindings exposed to ActionScript
src/render/gl/   OpenGL renderer
src/render/sw/   software renderer
src/media/       audio and video decoding
src/host/        platform windowing, input, and timing
tests/           unit tests (CTest)
tools/           developer utilities
web/             browser player page served next to the Wasm build
```

## Requirements

- CMake 3.20 or newer
- A C++20 compiler (GCC 11+, Clang 14+, or MSVC 19.30+)
- Ninja or Make (optional but recommended)

## Build and test

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build --output-on-failure
```

## Browser (WebAssembly) build

The same player compiles to WebAssembly with Emscripten. SDL2, zlib, libpng,
libjpeg and freetype come from Emscripten ports; liblzma and libmpg123 have no
port, so ZWS and MP3 input are compiled out of the Wasm build only.

```sh
tools/build_wasm.sh --preload-file ./movies@/hoshi1
python3 -m http.server 12000 --directory build-wasm
```

`--preload-file SRC[@DEST]` bakes movies into the virtual filesystem, so the
page boots `/hoshi1/main.swf` on load; without it, use the file picker.
`?movie=/path/in/memfs.swf` deep-links any preloaded movie. The page needs a
web server (Wasm and `fetch` do not work from `file://`).

## License

ReFlash is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

ReFlash is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. See the `LICENSE` file for the full text.

"Flash" and "SWF" are referenced only to describe the file format this player
interoperates with. ReFlash is not affiliated with or endorsed by Adobe Inc.
