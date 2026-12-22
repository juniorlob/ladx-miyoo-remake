#!/bin/bash
# Build native desktop executable (Linux / WSL / macOS / MSYS2) for local play & automated testing.
# Only requires SDL2 (PNG & ZIP/DEFLATE decoding are built-in via src/tiny_deflate_png.h!).
set -e

REPO="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$REPO/build-desktop}"
mkdir -p "$OUT"

if command -v sdl2-config >/dev/null 2>&1; then
    SDL_CFG="sdl2-config"
elif [ -x "$HOME/sdl2-prefix/usr/bin/sdl2-config" ]; then
    SDL_CFG="$HOME/sdl2-prefix/usr/bin/sdl2-config"
else
    echo "error: sdl2-config not found (install libsdl2-dev)" >&2
    exit 1
fi

SDL_PREFIX="$("$SDL_CFG" --prefix)"
SDL_CF=($("$SDL_CFG" --cflags))
SDL_LF=($("$SDL_CFG" --libs))
[ -d "$SDL_PREFIX/include" ] && SDL_CF+=("-I$SDL_PREFIX/include")
[ -d "$SDL_PREFIX/include/x86_64-linux-gnu" ] && SDL_CF+=("-I$SDL_PREFIX/include/x86_64-linux-gnu")

RPATH_FLAGS=()
if [ -d "$SDL_PREFIX/lib/x86_64-linux-gnu" ]; then
    SDL_LF=("-L$SDL_PREFIX/lib/x86_64-linux-gnu" "-Wl,--allow-shlib-undefined" "-Wl,-rpath,$SDL_PREFIX/lib/x86_64-linux-gnu" "-Wl,-rpath-link,$SDL_PREFIX/lib/x86_64-linux-gnu" "${SDL_LF[@]}")
elif [ -d "$SDL_PREFIX/lib" ]; then
    RPATH_FLAGS+=("-Wl,-rpath,$SDL_PREFIX/lib" "-Wl,--allow-shlib-undefined")
fi

COMMON_INC=(-I"$REPO/runtime/include" -I"$REPO/runtime/src" -I"$REPO/src" "${SDL_CF[@]}")
DEFS=(-DGB_HAS_SDL2 -DGB_PLATFORM_LINUX "-DGBRT_WINDOW_TITLE=\"Link's Awakening DX - Miyoo Remake\"")

for f in gbrt interpreter ppu audio hwtrace menu_gui_stubs asset_viewer_stubs; do
    gcc -O3 -std=gnu11 -Wall -Wno-unused-function "${DEFS[@]}" "${COMMON_INC[@]}" \
        -c "$REPO/runtime/src/$f.c" -o "$OUT/$f.o"
done

for f in main rom_loader la_controls; do
    gcc -O3 -std=gnu11 -Wall -Wno-unused-function "${DEFS[@]}" "${COMMON_INC[@]}" \
        -c "$REPO/src/$f.c" -o "$OUT/$f.o"
done

g++ -O3 -std=gnu++17 -Wall -Wno-unused-function "${DEFS[@]}" "${COMMON_INC[@]}" \
    -c "$REPO/src/platform_sdl.cpp" -o "$OUT/platform_sdl.o"

g++ -o "$OUT/ladx" "$OUT"/*.o "${SDL_LF[@]}" "${RPATH_FLAGS[@]}" -lm -ldl -lpthread
echo "[OK] Built desktop binary: $OUT/ladx"
