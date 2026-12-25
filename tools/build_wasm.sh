#!/usr/bin/env bash
#
# Builds the browser player: build-wasm/reflash.js + reflash.wasm (+ reflash.data
# when movies are preloaded) next to a copy of web/index.html.
#
# Usage:
#   tools/build_wasm.sh [--preload-file SRC[@DEST]]... [--emsdk PATH] [--out DIR]
#
#   --preload-file /tmp/hoshi1@/hoshi1   bake the movies into MEMFS so the page
#                                        can boot /hoshi1/main.swf without a pick
#   --font PATH                          preload PATH as /fonts/<basename>; the
#                                        default is a Latin face (DejaVu), since
#                                        MEMFS has no /usr/share/fonts. Pass a
#                                        CJK face (e.g. NotoSansCJK-Regular.ttc,
#                                        ~19 MB) when the movie shows Japanese.
#   --no-fonts                           skip the default font preload
#   --emsdk /tmp/emsdk                   emsdk checkout to source (default: the
#                                        emcc already on PATH, else /tmp/emsdk)
#   --out build-wasm                     output directory (default: build-wasm)
#
# Everything else is handed to CMake. Dependencies come from Emscripten ports
# (SDL2, zlib, libpng, libjpeg, freetype); liblzma has no port, so ZWS input is
# compiled out of the Wasm build only. MP3 uses the bundled minimp3 decoder
# here, since libmpg123 has no port either.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
out="$root/build-wasm"
emsdk="${EMSDK:-/tmp/emsdk}"
preloads=()
extra_cmake=()
fonts=()
default_fonts=1

while (($# > 0)); do
  case "$1" in
    --preload-file)
      (($# >= 2)) || { echo "--preload-file needs SRC[@DEST]" >&2; exit 2; }
      preloads+=("$2")
      shift 2
      ;;
    --font)
      (($# >= 2)) || { echo "--font needs PATH" >&2; exit 2; }
      fonts+=("$2")
      shift 2
      ;;
    --no-fonts)
      default_fonts=0
      shift
      ;;
    --emsdk)
      (($# >= 2)) || { echo "--emsdk needs a path" >&2; exit 2; }
      emsdk="$2"
      shift 2
      ;;
    --out)
      (($# >= 2)) || { echo "--out needs a path" >&2; exit 2; }
      out="$2"
      shift 2
      ;;
    -h|--help)
      sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      extra_cmake+=("$1")
      shift
      ;;
  esac
done

if ! command -v emcc >/dev/null 2>&1; then
  if [[ -f "$emsdk/emsdk_env.sh" ]]; then
    # shellcheck disable=SC1091
    source "$emsdk/emsdk_env.sh" >/dev/null
  else
    echo "emcc not found; install emsdk or pass --emsdk PATH" >&2
    exit 1
  fi
fi

link_flags=()
if ((default_fonts)) && ((${#fonts[@]} == 0)); then
  for candidate in \
    /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf \
    /usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf \
    /usr/share/fonts/truetype/freefont/FreeSans.ttf; do
    if [[ -f "$candidate" ]]; then
      fonts+=("$candidate")
      break
    fi
  done
  if ((${#fonts[@]} == 0)); then
    echo "warning: no font found to preload; device-font text will not render" >&2
  fi
fi
for font in "${fonts[@]:-}"; do
  [[ -n "$font" ]] || continue
  [[ -f "$font" ]] || { echo "no such font: $font" >&2; exit 1; }
  preloads+=("$font@/fonts/$(basename "$font")")
done

for spec in "${preloads[@]:-}"; do
  [[ -n "$spec" ]] || continue
  src="${spec%@*}"
  [[ -e "$src" ]] || { echo "no such preload source: $src" >&2; exit 1; }
  link_flags+=("--preload-file" "$spec")
done

mkdir -p "$out"
cmake -S "$root" -B "$out" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="${EMSDK:-$emsdk}/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" \
  -DCMAKE_BUILD_TYPE=Release \
  -DREFLASH_WASM_LINK_FLAGS="${link_flags[*]:-}" \
  "${extra_cmake[@]:-}"

cmake --build "$out" --target reflash

cp "$root/web/index.html" "$out/index.html"

echo
echo "built:"
ls -lh "$out"/reflash.js "$out"/reflash.wasm "$out"/reflash.data 2>/dev/null || ls -lh "$out"/reflash.js "$out"/reflash.wasm
echo
echo "serve it with:  python3 -m http.server 12000 --directory $out"
