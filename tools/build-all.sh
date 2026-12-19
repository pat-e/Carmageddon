#!/bin/sh
# Rebuilds everything and copies the results into the package folder:
#   dethrace            + Carmageddon-Launcher      (Linux)
#   dethrace.exe        + Carmageddon-Launcher.exe  + SDL2.dll  (Windows 10+, 64-bit)
#
# Needs: cmake, gcc, SDL2 (Linux), and for Windows the mingw-w64-gcc package.
# Usage:  tools/build-all.sh            (both)
#         tools/build-all.sh linux      (Linux only)
#         tools/build-all.sh windows    (Windows only)
set -eu

tools=$(dirname "$(readlink -f "$0")")
root=$(dirname "$tools")
src="$root/source"
sdl_win="$tools/windows/sdl2/x86_64-w64-mingw32"
jobs=$(nproc 2>/dev/null || echo 4)
what=${1:-all}

CFLAGS_LAUNCHER="-O2 -Wall -Wno-unused-function -Wno-format-truncation"

build_linux() {
    echo "== Linux: dethrace"
    cmake -S "$src" -B "$src/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "$src/build" -j "$jobs"
    install -m 755 "$src/build/dethrace" "$root/dethrace"

    echo "== Linux: launcher"
    # shellcheck disable=SC2046
    gcc $CFLAGS_LAUNCHER -o "$root/Carmageddon-Launcher" "$tools/launcher/launcher.c" \
        $(sdl2-config --cflags --libs) -lm
}

build_windows() {
    echo "== Windows: dethrace.exe"
    cmake -S "$src" -B "$src/build-windows" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$tools/windows/mingw-w64-x86_64.cmake" >/dev/null
    cmake --build "$src/build-windows" -j "$jobs"
    install -m 755 "$src/build-windows/dethrace.exe" "$root/dethrace.exe"

    echo "== Windows: launcher"
    x86_64-w64-mingw32-gcc $CFLAGS_LAUNCHER -I"$sdl_win/include/SDL2" \
        -o "$root/Carmageddon-Launcher.exe" "$tools/launcher/launcher.c" \
        -L"$sdl_win/lib" -lmingw32 -lSDL2main -lSDL2 -mwindows -lshell32 -lm
    install -m 644 "$sdl_win/bin/SDL2.dll" "$root/SDL2.dll"
}

case "$what" in
    linux) build_linux ;;
    windows) build_windows ;;
    all) build_linux; build_windows ;;
    *) echo "usage: $0 [linux|windows|all]" >&2; exit 2 ;;
esac
echo "Done. Results are in $root"
