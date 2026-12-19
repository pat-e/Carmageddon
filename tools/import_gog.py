#!/usr/bin/env python3
"""Import Carmageddon Max Pack game data from a GOG.com copy into data/.

Accepts either:
  - the GOG offline Windows installer (.exe, Inno Setup) — unpacked using
    `innoextract` (no Wine or Windows required), OR
  - an already-installed GOG Carmageddon Max Pack folder (containing CARMA/
    and CARSPLAT/, e.g. "C:\\GOG Games\\Carmageddon Max Pack").

Copies only the game assets that dethrace needs (DATA/ and MUSIC/) into
<dest>/data/carmageddon and <dest>/data/splatpack, leaving out DOS executables,
DOSBox, Glide drivers, and disc images. Extracts cutscenes (*.SMK) and default
keymaps directly from GAME.GOG / SPLAT.GOG (ISO9660 inside MODE1/2352), preserves
existing DATA/SAVEGAME/ files, keeps all full Ogg Vorbis music tracks (filling
Splat Pack's 4 silent stub tracks 5-8 from Carmageddon by default), and
optionally applies the WASD keymap layout (keeping *.numpad-orig backups).

Usage:
  import_gog.py SOURCE [--dest DIR] [--no-wasd] [--no-fill-splat-music]
  import_gog.py --verify [--dest DIR]
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile

# Minimum size (bytes) for a real Ogg Vorbis music track.
# GOG's CARMA/MUSIC/Track09.ogg (4.3 KB) and CARSPLAT/MUSIC/Track05-09.ogg (4.5 KB)
# are 4-6 second silent stub files, whereas real tracks are 2.5-5 MB.
MIN_REAL_TRACK_BYTES = 65536

# WASD keymap rewrite (mirrors tools/wasd_keymap.py & dethrace constants.h)
WASD_KEY = {
    "W": 43, "A": 21, "S": 39, "D": 24, "F": 26, "R": 38,
    "RETURN": 51, "F9": 99, "KP_7": 88, "X": 44, "INSERT": 64,
}
WASD_CHANGES = {
    48: "W",       # Accelerate (was KP_8)
    49: "S",       # Brake/reverse (was KP_2)
    46: "A",       # Turn left (was KP_4)
    47: "D",       # Turn right (was KP_6)
    51: "F",       # Look forward (was W)
    59: "R",       # Recover (was INSERT)
    57: "RETURN",  # Action replay (was KP_ENTER)
    36: "F9",      # Sound on/off (was S)
    25: "KP_7",    # Dev 'arrow' toggle (was R)
    12: "X",       # Hold wheel (was KP_5)
    54: "INSERT",  # Pedestrians on/off (was KP_MINUS)
}


def find_ci(directory, name):
    """Find a child entry in `directory` matching `name` case-insensitively."""
    if not directory or not os.path.isdir(directory):
        return None
    target = name.lower()
    try:
        for entry in os.listdir(directory):
            if entry.lower() == target:
                return os.path.join(directory, entry)
    except OSError:
        return None
    return None


def find_innoextract():
    """Locate `innoextract` on PATH or next to this script / repo root."""
    exe = shutil.which("innoextract")
    if exe:
        return exe
    script_dir = os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.dirname(script_dir)
    for folder in (repo_root, script_dir):
        for cand in ("innoextract", "innoextract.exe"):
            p = os.path.join(folder, cand)
            if os.path.isfile(p):
                return p
    return None


def detect_iso_layout(fh):
    """Return (sector_size, data_offset) for a 2048-byte ISO or 2352-byte raw image."""
    for sector_size, data_offset in ((2048, 0), (2352, 16), (2352, 24)):
        fh.seek(16 * sector_size + data_offset)
        pvd = fh.read(2048)
        if len(pvd) == 2048 and pvd[0] == 1 and pvd[1:6] == b"CD001":
            return sector_size, data_offset, pvd
    return None


def extract_iso_data(img_path, dst_game_dir):
    """Extract all DATA/* files from a GAME.GOG / SPLAT.GOG disc image."""
    extracted = 0
    with open(img_path, "rb") as fh:
        layout = detect_iso_layout(fh)
        if layout is None:
            raise RuntimeError(f"{img_path}: not a recognized ISO9660 / MODE1-2352 disc image")
        sector_size, data_offset, pvd = layout

        def read_sector(lba):
            fh.seek(lba * sector_size + data_offset)
            data = fh.read(2048)
            if len(data) != 2048:
                raise RuntimeError(f"{img_path}: unexpected EOF reading sector {lba}")
            return data

        def read_extent(lba, length):
            out = bytearray()
            rem = length
            sec = lba
            while rem > 0:
                chunk = read_sector(sec)
                take = min(2048, rem)
                out.extend(chunk[:take])
                rem -= take
                sec += 1
            return bytes(out)

        root_rec = pvd[156:156 + 34]
        root_lba = struct.unpack_from("<I", root_rec, 2)[0]
        root_len = struct.unpack_from("<I", root_rec, 10)[0]

        def walk(lba, length, rel_parts):
            nonlocal extracted
            dir_bytes = read_extent(lba, length)
            pos = 0
            while pos < length:
                rec_len = dir_bytes[pos]
                if rec_len == 0:
                    pos = ((pos // 2048) + 1) * 2048
                    continue
                rec = dir_bytes[pos:pos + rec_len]
                pos += rec_len
                if len(rec) < 34:
                    continue
                flba = struct.unpack_from("<I", rec, 2)[0]
                flen = struct.unpack_from("<I", rec, 10)[0]
                flags = rec[25]
                nlen = rec[32]
                raw_name = rec[33:33 + nlen]
                if raw_name in (b"\x00", b"\x01"):
                    continue
                name = raw_name.decode("latin-1").split(";")[0].rstrip(".")
                if not name:
                    continue
                parts = rel_parts + [name]
                if flags & 2:
                    # Only descend into DATA/ (or root)
                    if len(parts) == 1 and parts[0].upper() != "DATA":
                        continue
                    if len(parts) >= 2 and parts[0].upper() == "DATA" and parts[1].upper() == "SAVEGAME":
                        continue
                    walk(flba, flen, parts)
                else:
                    if not parts or parts[0].upper() != "DATA":
                        continue
                    if len(parts) >= 2 and parts[1].upper() == "SAVEGAME":
                        continue
                    # GAME.GOG contains a blank CD-only PATHS.TXT placeholder that causes
                    # dethrace to think the game isn't fully installed ("Can't find the CD").
                    if len(parts) == 2 and parts[1].upper() == "PATHS.TXT":
                        continue
                    # Canonicalize top-level "DATA" uppercase
                    out_parts = ["DATA"] + parts[1:]
                    out_path = os.path.join(dst_game_dir, *out_parts)
                    os.makedirs(os.path.dirname(out_path), exist_ok=True)
                    with open(out_path, "wb") as out_fh:
                        rem = flen
                        sec = flba
                        while rem > 0:
                            chunk = read_sector(sec)
                            take = min(2048, rem)
                            out_fh.write(chunk[:take])
                            rem -= take
                            sec += 1
                    extracted += 1

        walk(root_lba, root_len, [])
    return extracted


def copy_loose_data(src_data_dir, dst_data_dir):
    """Recursively copy loose DATA/ files, never touching SAVEGAME/."""
    copied = 0
    for root, dirs, files in os.walk(src_data_dir):
        rel = os.path.relpath(root, src_data_dir)
        # Skip SAVEGAME directory to protect existing player saves
        dirs[:] = [d for d in dirs if not (rel == "." and d.upper() == "SAVEGAME")]
        target_dir = dst_data_dir if rel == "." else os.path.join(dst_data_dir, rel)
        os.makedirs(target_dir, exist_ok=True)
        for fn in files:
            src = os.path.join(root, fn)
            dst = os.path.join(target_dir, fn)
            shutil.copy2(src, dst)
            copied += 1
    return copied


def copy_music(src_music_dir, dst_music_dir, fallback_music_dir=None):
    """Copy real Ogg Vorbis tracks (Track02..08.ogg), skipping silent stubs.

    If `fallback_music_dir` is given (e.g. CARMA/MUSIC for Splat Pack), any
    missing or silent-stub track in Track02..08.ogg is filled from the fallback.
    """
    os.makedirs(dst_music_dir, exist_ok=True)
    own_count = 0
    filled_count = 0
    for num in range(2, 9):
        canon = f"Track{num:02d}.ogg"
        src = find_ci(src_music_dir, canon) if src_music_dir else None
        if src and os.path.isfile(src) and os.path.getsize(src) >= MIN_REAL_TRACK_BYTES:
            shutil.copy2(src, os.path.join(dst_music_dir, canon))
            own_count += 1
        elif fallback_music_dir:
            fb = find_ci(fallback_music_dir, canon)
            if fb and os.path.isfile(fb) and os.path.getsize(fb) >= MIN_REAL_TRACK_BYTES:
                shutil.copy2(fb, os.path.join(dst_music_dir, canon))
                filled_count += 1
    return own_count, filled_count


def apply_wasd_keymap(dst_data_dir):
    """Apply the WASD keymap layout to KEYMAP_0.TXT and DKEYMAP0.TXT."""
    updated = 0
    for name in ("KEYMAP_0.TXT", "DKEYMAP0.TXT"):
        path = find_ci(dst_data_dir, name)
        if not path or not os.path.isfile(path):
            continue
        vals = [int(x) for x in open(path, "r", encoding="latin-1").read().split()]
        if len(vals) != 67:
            raise RuntimeError(f"{path}: expected 67 keymap entries, got {len(vals)}")
        backup = path + ".numpad-orig"
        if not os.path.exists(backup):
            shutil.copy2(path, backup)
        for slot, key_name in WASD_CHANGES.items():
            vals[slot] = WASD_KEY[key_name]
        with open(path, "wb") as fh:
            fh.write(b"".join(b"%d\r\n" % v for v in vals))
        updated += 1
    return updated


def locate_gog_games(root_dir):
    """Locate CARMA and/or CARSPLAT directories inside a GOG folder or extract."""
    candidates = [root_dir]
    app_dir = find_ci(root_dir, "app")
    if app_dir and os.path.isdir(app_dir):
        candidates.append(app_dir)

    carma = None
    splat = None
    for base in candidates:
        c = find_ci(base, "CARMA")
        s = find_ci(base, "CARSPLAT")
        if c and os.path.isdir(c) and find_ci(c, "DATA"):
            carma = c
        if s and os.path.isdir(s) and find_ci(s, "DATA"):
            splat = s
        if carma or splat:
            break

    # Also allow pointing directly at a single CARMA/ or CARSPLAT/ directory
    if not carma and not splat and find_ci(root_dir, "DATA"):
        if find_ci(root_dir, "SPLAT.GOG") or os.path.basename(root_dir).upper() == "CARSPLAT":
            splat = root_dir
        elif find_ci(root_dir, "GAME.GOG") or os.path.basename(root_dir).upper() == "CARMA":
            carma = root_dir

    return carma, splat


def import_single_game(label, src_dir, iso_name, dst_dir, fallback_music_dir, apply_wasd):
    """Import one game (Carmageddon or Splat Pack) into dst_dir."""
    os.makedirs(dst_dir, exist_ok=True)
    dst_data = os.path.join(dst_dir, "DATA")
    dst_music = os.path.join(dst_dir, "MUSIC")

    iso_path = find_ci(src_dir, iso_name)
    iso_count = 0
    if iso_path and os.path.isfile(iso_path):
        print(f"[{label}] Extracting cutscenes & defaults from {os.path.basename(iso_path)}...")
        iso_count = extract_iso_data(iso_path, dst_dir)
    else:
        print(f"[{label}] Note: {iso_name} not found in {src_dir}; skipping disc image extraction.")

    src_data = find_ci(src_dir, "DATA")
    if not src_data or not os.path.isdir(src_data):
        raise RuntimeError(f"[{label}] DATA/ directory not found in {src_dir}")
    print(f"[{label}] Copying DATA/ files...")
    loose_count = copy_loose_data(src_data, dst_data)

    src_music = find_ci(src_dir, "MUSIC")
    print(f"[{label}] Copying MUSIC/ tracks...")
    own_tracks, filled_tracks = copy_music(src_music, dst_music, fallback_music_dir)

    # Ensure empty SAVEGAME directory exists (never deleting existing saves)
    os.makedirs(os.path.join(dst_data, "SAVEGAME"), exist_ok=True)

    wasd_count = 0
    if apply_wasd:
        wasd_count = apply_wasd_keymap(dst_data)

    music_note = f"{own_tracks} tracks"
    if filled_tracks:
        music_note += f" + {filled_tracks} filled from Carmageddon"
    wasd_note = ", WASD keymap applied" if wasd_count else ""
    print(f"[{label}] Done: {loose_count} loose DATA files, {iso_count} disc-image files, {music_note}{wasd_note}.")


def verify_install(dest_root):
    """Check that data/carmageddon and data/splatpack contain the expected assets."""
    required_files = [
        "DATA/GENERAL.TXT",
        "DATA/RACES.TXT",
        "DATA/RACES/VOODOO.TXT",
        "DATA/KEYMAP_0.TXT",
        "DATA/DKEYMAP0.TXT",
        "DATA/OPTIONS.TXT",
        "DATA/CUTSCENE/MIX_INTR.SMK",
        "MUSIC/Track02.ogg",
    ]
    all_ok = True
    for label, subdir in (("Carmageddon", "data/carmageddon"), ("Splat Pack", "data/splatpack")):
        gdir = os.path.join(dest_root, subdir)
        if not os.path.isdir(gdir):
            print(f"[MISSING] {label}: {gdir} does not exist")
            all_ok = False
            continue
        missing = []
        for rel in required_files:
            p = os.path.join(gdir, rel)
            if not os.path.isfile(p) or os.path.getsize(p) == 0:
                missing.append(rel)
        save_dir = os.path.join(gdir, "DATA", "SAVEGAME")
        if not os.path.isdir(save_dir):
            missing.append("DATA/SAVEGAME/")
        smk_dir = os.path.join(gdir, "DATA", "CUTSCENE")
        smks = [f for f in os.listdir(smk_dir) if f.upper().endswith(".SMK")] if os.path.isdir(smk_dir) else []
        music_dir = os.path.join(gdir, "MUSIC")
        tracks = [
            f for f in os.listdir(music_dir)
            if f.lower().endswith(".ogg") and os.path.getsize(os.path.join(music_dir, f)) >= MIN_REAL_TRACK_BYTES
        ] if os.path.isdir(music_dir) else []

        if missing:
            print(f"[INCOMPLETE] {label}: missing {', '.join(missing)}")
            all_ok = False
        else:
            print(f"[OK] {label}: {len(smks)} cutscenes, {len(tracks)} music tracks")
    return all_ok


def main():
    default_dest = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(
        description="Import Carmageddon Max Pack game data from a GOG installer (.exe) or installed GOG folder."
    )
    ap.add_argument(
        "source",
        nargs="?",
        help="Path to GOG setup_carmageddon_max_pack_*.exe or installed GOG Max Pack folder",
    )
    ap.add_argument(
        "--dest",
        default=default_dest,
        help=f"Package root folder where data/ will be written (default: {default_dest})",
    )
    ap.add_argument(
        "--no-wasd",
        action="store_true",
        help="Keep original numpad controls instead of applying the WASD keymap",
    )
    ap.add_argument(
        "--no-fill-splat-music",
        action="store_true",
        help="Do not fill Splat Pack's silent stub tracks (Track05-08.ogg) from Carmageddon",
    )
    ap.add_argument(
        "--verify",
        action="store_true",
        help="Verify existing data/ installation and exit",
    )
    args = ap.parse_args()

    if args.verify:
        sys.exit(0 if verify_install(args.dest) else 1)

    if not args.source:
        ap.error("SOURCE is required (path to GOG .exe installer or installed GOG folder), or pass --verify")

    src_path = os.path.abspath(args.source)
    if not os.path.exists(src_path):
        sys.exit(f"Error: source not found: {src_path}")

    tmp_dir = None
    try:
        work_dir = src_path
        if os.path.isfile(src_path):
            inno = find_innoextract()
            if not inno:
                sys.exit(
                    "Error: `innoextract` is required to unpack a GOG .exe installer directly.\n"
                    "Install innoextract (e.g. `sudo apt install innoextract` / `sudo pacman -S innoextract`),\n"
                    "or install the game with GOG / GOG Galaxy and pass the installed folder instead."
                )
            tmp_dir = tempfile.mkdtemp(prefix="carma-gog-")
            print(f"Unpacking GOG installer with {inno}...")
            res = subprocess.run(
                [inno, "--gog", "--silent", "-d", tmp_dir, src_path],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            if res.returncode != 0:
                msg = (res.stderr or res.stdout or "").strip()
                sys.exit(f"Error: innoextract failed (exit {res.returncode}): {msg}")
            work_dir = tmp_dir

        carma_src, splat_src = locate_gog_games(work_dir)
        if not carma_src and not splat_src:
            sys.exit(
                f"Error: could not find CARMA/ or CARSPLAT/ game folders inside {src_path}.\n"
                "Make sure you selected the GOG Carmageddon Max Pack installer or install directory."
            )

        apply_wasd = not args.no_wasd
        carma_music = find_ci(carma_src, "MUSIC") if carma_src else None

        if carma_src:
            import_single_game(
                "Carmageddon",
                carma_src,
                "GAME.GOG",
                os.path.join(args.dest, "data", "carmageddon"),
                fallback_music_dir=None,
                apply_wasd=apply_wasd,
            )
        if splat_src:
            import_single_game(
                "Splat Pack",
                splat_src,
                "SPLAT.GOG",
                os.path.join(args.dest, "data", "splatpack"),
                fallback_music_dir=None if args.no_fill_splat_music else carma_music,
                apply_wasd=apply_wasd,
            )

        print("\nVerifying imported data...")
        if not verify_install(args.dest):
            sys.exit(1)
        print("Import complete.")
    finally:
        if tmp_dir and os.path.isdir(tmp_dir):
            shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
