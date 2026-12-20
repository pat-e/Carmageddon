#!/bin/sh
# Rebuilds dethrace and the launcher and copies the results into the package folder:
#   Linux:   dethrace      + Carmageddon-Launcher
#   Windows: dethrace.exe  + Carmageddon-Launcher.exe  + SDL2.dll
#
# Supported environments:
#   - Windows (MSYS2 UCRT64 / MINGW64 shell): builds Windows binaries natively.
#   - Linux: builds Linux binaries natively, and can also cross-compile Windows
#            binaries with mingw-w64 if tools/windows/sdl2/ is present.
#
# Usage:
#   tools/build-all.sh            # MSYS2: windows | Linux: linux + windows
#   tools/build-all.sh linux      # Linux native only
#   tools/build-all.sh windows    # Windows (native on MSYS2, cross-compile on Linux)
#   tools/build-all.sh all        # Linux + Windows (Linux host)
set -eu

tools=$(dirname "$(readlink -f "$0")")
root=$(dirname "$tools")
src="$root/source"
sdl_win="$tools/windows/sdl2/x86_64-w64-mingw32"
jobs=$(nproc 2>/dev/null || echo 4)

is_msys2=0
case "$(uname -s)" in
    MINGW*|MSYS*) is_msys2=1 ;;
esac

if [ "$is_msys2" -eq 1 ]; then
    what=${1:-windows}
else
    what=${1:-all}
fi

# The launcher links the CD audio codecs statically. Installer unpacking is
# built into launcher.c via gog_import.h and inno_extract.h.
CFLAGS_LAUNCHER="-O2 -Wall -Wno-unused-function -Wno-format-truncation"
DETHRACE_REPO="https://github.com/dethrace-labs/dethrace.git"
DETHRACE_TAG="v0.11.0"

ensure_source() {
    if [ -f "$src/CMakeLists.txt" ]; then
        return 0
    fi
    echo "== Fetching dethrace ($DETHRACE_TAG) and applying local patches"
    git clone --depth 1 --branch "$DETHRACE_TAG" --recurse-submodules --shallow-submodules \
        "$DETHRACE_REPO" "$src"
    git -C "$src" apply "$tools/dethrace-local-changes.patch"
    git -C "$src/lib/BRender-v1.3.2" apply "$tools/brender-local-changes.patch"
}

build_launcher_audio() {
    audio="$1/launcher-audio"
    shift
    cmake -S "$tools/launcher/vendor" -B "$audio" -DCMAKE_BUILD_TYPE=Release "$@" >/dev/null
    cmake --build "$audio" -j "$jobs"
}

build_linux() {
    if [ "$is_msys2" -eq 1 ]; then
        echo "error: Linux binaries must be built on Linux (you are in MSYS2)." >&2
        exit 1
    fi
    ensure_source
    echo "== Linux: dethrace"
    cmake -S "$src" -B "$src/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "$src/build" -j "$jobs"
    install -m 755 "$src/build/dethrace" "$root/dethrace"

    echo "== Linux: launcher"
    build_launcher_audio "$src/build"
    # shellcheck disable=SC2046
    gcc $CFLAGS_LAUNCHER -o "$root/Carmageddon-Launcher" "$tools/launcher/launcher.c" \
        -I"$audio/include" "$audio/libxiph.a" \
        $(sdl2-config --cflags --libs) -lm
}

build_windows_msys2() {
    if [ -z "${MINGW_PREFIX:-}" ]; then
        echo "error: open an MSYS2 UCRT64 (recommended) or MINGW64 shell, not the plain MSYS shell." >&2
        exit 1
    fi
    ensure_source

    echo "== Windows (MSYS2 ${MSYSTEM:-MINGW}): dethrace.exe"
    if command -v ninja >/dev/null 2>&1; then
        generator=Ninja
    else
        generator="MinGW Makefiles"
    fi
    cmake -S "$src" -B "$src/build-msys2" -G "$generator" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_EXE_LINKER_FLAGS="-static-libgcc -static-libstdc++" >/dev/null
    cmake --build "$src/build-msys2" -j "$jobs"
    install -m 755 "$src/build-msys2/dethrace.exe" "$root/dethrace.exe"

    echo "== Windows (MSYS2 ${MSYSTEM:-MINGW}): launcher"
    build_launcher_audio "$src/build-msys2" -G "$generator"
    windres -I"$tools/launcher" "$tools/launcher/launcher.rc" -o "$src/build-msys2/launcher-icon.o"
    # shellcheck disable=SC2046
    gcc $CFLAGS_LAUNCHER -static-libgcc \
        -o "$root/Carmageddon-Launcher.exe" "$tools/launcher/launcher.c" \
        -I"$audio/include" "$audio/libxiph.a" \
        "$src/build-msys2/launcher-icon.o" \
        $(sdl2-config --cflags --libs) -mwindows -lshell32 -lcomdlg32 -lole32 -lm

    if [ ! -f "$MINGW_PREFIX/bin/SDL2.dll" ]; then
        echo "error: $MINGW_PREFIX/bin/SDL2.dll not found (install mingw-w64-ucrt-x86_64-SDL2)." >&2
        exit 1
    fi
    install -m 644 "$MINGW_PREFIX/bin/SDL2.dll" "$root/SDL2.dll"
}

build_windows_cross() {
    if [ ! -d "$sdl_win" ]; then
        echo "error: Windows SDL2 SDK not found in $sdl_win (see README.md 'Rebuilding')." >&2
        exit 1
    fi
    ensure_source
    echo "== Windows (cross-compile): dethrace.exe"
    cmake -S "$src" -B "$src/build-windows" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$tools/windows/mingw-w64-x86_64.cmake" >/dev/null
    cmake --build "$src/build-windows" -j "$jobs"
    install -m 755 "$src/build-windows/dethrace.exe" "$root/dethrace.exe"

    echo "== Windows (cross-compile): launcher"
    build_launcher_audio "$src/build-windows" -DCMAKE_TOOLCHAIN_FILE="$tools/windows/mingw-w64-x86_64.cmake"
    x86_64-w64-mingw32-windres -I"$tools/launcher" "$tools/launcher/launcher.rc" -o "$src/build-windows/launcher-icon.o"
    x86_64-w64-mingw32-gcc $CFLAGS_LAUNCHER -static-libgcc -I"$sdl_win/include/SDL2" \
        -o "$root/Carmageddon-Launcher.exe" "$tools/launcher/launcher.c" \
        -I"$audio/include" "$audio/libxiph.a" \
        "$src/build-windows/launcher-icon.o" \
        -L"$sdl_win/lib" -lmingw32 -lSDL2main -lSDL2 -mwindows -lshell32 -lcomdlg32 -lole32 -lm
    install -m 644 "$sdl_win/bin/SDL2.dll" "$root/SDL2.dll"
}

build_windows() {
    if [ "$is_msys2" -eq 1 ]; then
        build_windows_msys2
    else
        build_windows_cross
    fi
}

case "$what" in
    linux) build_linux ;;
    windows) build_windows ;;
    all)
        if [ "$is_msys2" -eq 1 ]; then
            build_windows_msys2
        else
            build_linux
            build_windows_cross
        fi
        ;;
    *) echo "usage: $0 [linux|windows|all]" >&2; exit 2 ;;
esac
echo "Done. Results are in $root"
