#!/bin/bash
# Cross-compile Link's Awakening DX Remake Utility for Miyoo Mini / Mini Plus
# (ARM Cortex-A7 + NEON) and package a 100% asset-free OnionOS release zip!
set -e

REPO="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$REPO/build-miyoo}"
DIST="${2:-$REPO/dist}"

TC="${MIYOO_TOOLCHAIN:-$HOME/toolchain/miyoomini-toolchain}"
CROSS="$TC/bin/arm-linux-gnueabihf-"
SDL2_INC="${MIYOO_SDL2_INCLUDE:-$HOME/SDL2-2.0.20/include}"
SDL2_LIB="${MIYOO_SDL2_LIB:-$HOME/miyoo-sdl2/lib}"

if [ ! -x "${CROSS}gcc" ]; then
    echo "error: Miyoo toolchain not found at $TC (set MIYOO_TOOLCHAIN)" >&2
    exit 1
fi

mkdir -p "$OUT/obj" "$DIST"

ARCH=(-O3 -mcpu=cortex-a7 -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -ffast-math -ftree-vectorize)
INC=(-I"$REPO/runtime/include" -I"$REPO/runtime/src" -I"$REPO/src" -I"$SDL2_INC")
DEFS=(-DGB_HAS_SDL2 -DGB_PLATFORM_LINUX "-DGBRT_WINDOW_TITLE=\"Link's Awakening DX Remake\"")

for f in gbrt interpreter ppu audio hwtrace menu_gui_stubs asset_viewer_stubs; do
    "${CROSS}gcc" "${ARCH[@]}" -std=gnu11 -w "${DEFS[@]}" "${INC[@]}" \
        -c "$REPO/runtime/src/$f.c" -o "$OUT/obj/$f.o"
done

for f in main rom_loader la_controls; do
    "${CROSS}gcc" "${ARCH[@]}" -std=gnu11 -w "${DEFS[@]}" "${INC[@]}" \
        -c "$REPO/src/$f.c" -o "$OUT/obj/$f.o"
done

"${CROSS}g++" "${ARCH[@]}" -std=gnu++17 -w "${DEFS[@]}" "${INC[@]}" \
    -c "$REPO/src/platform_sdl.cpp" -o "$OUT/obj/platform_sdl.o"

"${CROSS}g++" -o "$OUT/ladx" "$OUT"/obj/*.o \
    -L"$SDL2_LIB" -lSDL2 -lEGL -lGLESv2 -lm -ldl -lpthread \
    -static-libstdc++ -static-libgcc \
    "-Wl,--enable-new-dtags,-rpath,\$ORIGIN/lib:/mnt/SDCARD/.tmp_update/lib/parasyte:/mnt/SDCARD/.tmp_update/lib" -s

file "$OUT/ladx"
ls -lh "$OUT/ladx"

# Stage clean OnionOS Ports package (ZERO copyrighted ROMs or saves!)
STAGE="$DIST/onionos-stage"
rm -rf "$STAGE"
GAME_DIR="$STAGE/Roms/PORTS/Games/ladx-remake"
SHORT_DIR="$STAGE/Roms/PORTS/Shortcuts/Action"
mkdir -p "$GAME_DIR/lib" "$GAME_DIR/overlays" "$GAME_DIR/saves" "$SHORT_DIR"

install -m 755 "$OUT/ladx" "$GAME_DIR/ladx"
install -m 644 "$REPO/packaging/onionos/Roms/PORTS/Games/ladx-remake/controls.cfg" "$GAME_DIR/controls.cfg"
install -m 644 "$REPO/packaging/onionos/Roms/PORTS/Games/ladx-remake/README.txt" "$GAME_DIR/README.txt"
install -m 755 "$REPO/packaging/onionos/Roms/PORTS/Shortcuts/Action/ladx-remake.port" "$SHORT_DIR/ladx-remake.port"

if [ -f "$SDL2_LIB/libSDL2-2.0.so.0" ]; then
    install -m 755 "$SDL2_LIB/libSDL2-2.0.so.0" "$GAME_DIR/lib/libSDL2-2.0.so.0"
    ln -sf libSDL2-2.0.so.0 "$GAME_DIR/lib/libSDL2.so"
fi

ZIP_OUT="$DIST/LADX-Miyoo-Remake-OnionOS.zip"
rm -f "$ZIP_OUT"
python3 - "$STAGE" "$ZIP_OUT" << 'PY'
import os, sys, zipfile
stage, zout = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(zout, "w", zipfile.ZIP_DEFLATED) as zf:
    for root, dirs, files in os.walk(stage):
        for fn in sorted(files):
            full = os.path.join(root, fn)
            rel  = os.path.relpath(full, stage).replace("\\", "/")
            zf.write(full, rel)
        for dn in sorted(dirs):
            full = os.path.join(root, dn)
            if not os.listdir(full):
                rel = os.path.relpath(full, stage).replace("\\", "/") + "/"
                zf.writestr(rel, "")
print("[OK] Packaged clean OnionOS release:", zout)
PY
ls -lh "$ZIP_OUT"
