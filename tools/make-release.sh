#!/bin/sh
# Builds (unless --no-build is passed) and packages clean, asset-free release
# archives (Linux + Windows) into dist/ for GitHub Releases.
#
# Never includes data/, saves/, source/, or any GOG installer.
#
# Usage:
#   tools/make-release.sh                       # build all + package
#   tools/make-release.sh --no-build            # package existing binaries
#   tools/make-release.sh --version v1.0        # custom version label
set -eu

tools=$(dirname "$(readlink -f "$0")")
root=$(dirname "$tools")

do_build=1
version=""

while [ $# -gt 0 ]; do
    case "$1" in
        --no-build)
            do_build=0
            shift
            ;;
        --version)
            [ $# -ge 2 ] || { echo "error: --version needs a value" >&2; exit 2; }
            version="$2"
            shift 2
            ;;
        -h|--help)
            sed -n '2,10p' "$0"
            exit 0
            ;;
        *)
            echo "usage: $0 [--no-build] [--version LABEL]" >&2
            exit 2
            ;;
    esac
done

if [ -z "$version" ]; then
    if git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        version=$(git -C "$root" describe --tags --always 2>/dev/null || date +%Y-%m-%d)
    else
        version=$(date +%Y-%m-%d)
    fi
fi

if [ "$do_build" -eq 1 ]; then
    "$tools/build-all.sh"
fi

required="
Carmageddon-Launcher
Carmageddon-Launcher.exe
dethrace
dethrace.exe
SDL2.dll
Carmageddon
Carmageddon-SplatPack
dethrace.ini
README.md
tools/import_gog.py
tools/carma_txt.py
tools/cue_extract.py
LICENSE
tools/launcher/vendor/LICENSE-DejaVu
tools/launcher/vendor/LICENSE-Ogg-Vorbis
"

for f in $required; do
    if [ ! -f "$root/$f" ]; then
        echo "error: missing required file: $f (run tools/build-all.sh first?)" >&2
        exit 1
    fi
done

pkg_name="Carmageddon-MaxPack-${version}"
dist="$root/dist"
stage_parent=$(mktemp -d)
trap 'rm -rf "$stage_parent"' EXIT
stage="$stage_parent/$pkg_name"

mkdir -p "$stage/tools" "$dist"

# Binaries & scripts
install -m 755 "$root/Carmageddon-Launcher" "$stage/Carmageddon-Launcher"
install -m 755 "$root/dethrace" "$stage/dethrace"
install -m 755 "$root/Carmageddon" "$stage/Carmageddon"
install -m 755 "$root/Carmageddon-SplatPack" "$stage/Carmageddon-SplatPack"
install -m 755 "$root/Carmageddon-Launcher.exe" "$stage/Carmageddon-Launcher.exe"
install -m 755 "$root/dethrace.exe" "$stage/dethrace.exe"
install -m 644 "$root/SDL2.dll" "$stage/SDL2.dll"

# Config, docs, helper script, licenses
install -m 644 "$root/dethrace.ini" "$stage/dethrace.ini"
install -m 644 "$root/README.md" "$stage/README.md"
install -m 755 "$root/tools/import_gog.py" "$stage/tools/import_gog.py"
install -m 755 "$root/tools/carma_txt.py" "$root/tools/cue_extract.py" "$stage/tools/"
install -m 644 "$root/LICENSE" "$stage/LICENSE"
install -m 644 "$root/tools/launcher/vendor/LICENSE-DejaVu" "$root/tools/launcher/vendor/LICENSE-Ogg-Vorbis" "$stage/"

tar_out="$dist/${pkg_name}.tar.gz"
zip_out="$dist/${pkg_name}.zip"
rm -f "$tar_out" "$zip_out"

echo "== Creating $tar_out"
tar -C "$stage_parent" -czf "$tar_out" "$pkg_name"

echo "== Creating $zip_out"
if command -v zip >/dev/null 2>&1; then
    (cd "$stage_parent" && zip -q -r "$zip_out" "$pkg_name")
else
    python3 - "$stage_parent" "$pkg_name" "$zip_out" <<'PY'
import os, sys, zipfile
base, name, out = sys.argv[1], sys.argv[2], sys.argv[3]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
    for r, _, fs in os.walk(os.path.join(base, name)):
        for fn in sorted(fs):
            full = os.path.join(r, fn)
            zf.write(full, os.path.relpath(full, base))
PY
fi

(cd "$dist" && sha256sum "${pkg_name}.tar.gz" "${pkg_name}.zip" > SHA256SUMS.txt)

echo ""
echo "Packaged files:"
tar -tzf "$tar_out" | sed 's/^/  /'
echo ""
ls -lh "$tar_out" "$zip_out" "$dist/SHA256SUMS.txt"
