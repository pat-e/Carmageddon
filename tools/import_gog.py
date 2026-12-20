#!/usr/bin/env python3
"""Import original Carmageddon / Splat Pack CDs or GOG Max Pack into data/.

Select a mounted or installed game folder, ISO/BIN/CUE/GOG image, or GOG
offline .exe (requires innoextract). See --help for options.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

from carma_txt import decode_line, encode_line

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


def extract_iso_data(img_path, dst_game_dir, *, standalone=False):
    """Keep game wrappers for standalone images, merge GOG defaults under DATA."""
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
            if len(rel_parts) > 12 or length > 4 * 1024 * 1024:
                raise RuntimeError("Invalid ISO directory")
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
                name = raw_name.decode("latin-1").split(";")[0].rstrip(".").upper()
                if not name or any(c in name for c in "/\\:\0") or name.endswith(" "):
                    raise RuntimeError("Invalid filename in disc image")
                parts = rel_parts + [name]
                offset = int(parts[0] in WRAPPERS)
                if offset and not standalone:
                    continue
                inner = parts[offset:]
                if inner and inner[0] not in ("DATA", "CUTSCENE"):
                    continue
                if inner[:2] in (["DATA", "SAVEGAME"], ["DATA", "PATHS.TXT"]):
                    continue
                if flags & 2:
                    walk(flba, flen, parts)
                elif len(inner) > 1:
                    out_parts = parts[:offset] + (["DATA"] if inner[0] == "CUTSCENE" else []) + inner
                    out_path = os.path.join(dst_game_dir, *out_parts)
                    os.makedirs(os.path.dirname(out_path), exist_ok=True)
                    if os.path.exists(out_path):
                        os.chmod(out_path, 0o644)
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


def copy_loose_data(src_data_dir, dst_data_dir, *, videos=False):
    """Recursively copy loose DATA/ files, never touching SAVEGAME/."""
    copied = 0
    for root, dirs, files in os.walk(src_data_dir):
        rel = os.path.relpath(root, src_data_dir)
        # Skip SAVEGAME directory to protect existing player saves
        dirs[:] = [d for d in dirs if not (rel == "." and d.upper() == "SAVEGAME")]
        target_dir = dst_data_dir if rel == "." else os.path.join(dst_data_dir, rel.upper())
        os.makedirs(target_dir, exist_ok=True)
        for fn in files:
            if fn.lower().endswith(".numpad-orig"):
                continue
            if (rel == "." and fn.upper() == "SAVEGAME") or (videos and not fn.upper().endswith(".SMK")):
                continue
            src = os.path.join(root, fn)
            if rel == "." and fn.upper() == "PATHS.TXT" and not Path(src).read_bytes().strip(b"@ \t\r\n\0"):
                continue
            dst = os.path.join(target_dir, fn.upper())
            if os.path.exists(dst):
                os.chmod(dst, 0o644)
            shutil.copy2(src, dst)
            os.chmod(dst, 0o644)
            copied += 1
    return copied


def music_track(directory, num):
    """Prefer Vorbis, as in miniaudio. GOG's short silent files are stubs."""
    for ext in ("ogg", "wav"):
        track = find_ci(directory, f"Track{num:02d}.{ext}")
        if not track or not os.path.isfile(track):
            continue
        if os.path.getsize(track) >= MIN_REAL_TRACK_BYTES:
            return Path(track)
        # A low-complexity CD track can compress below 64 KiB. Check the
        # final Ogg page's PCM sample count before discarding it as a stub.
        if ext == "ogg":
            data = Path(track).read_bytes()
            page = data.rfind(b"OggS")
            if page >= 0 and len(data) >= page + 27 and data[page + 5] & 4:
                if int.from_bytes(data[page + 6:page + 14], "little", signed=True) >= 441000:
                    return Path(track)
    return None


def copy_music(source, dest, *, fill=False):
    dest.mkdir(parents=True, exist_ok=True)
    count = 0
    for num in range(5 if fill else 2, 9):
        if fill and music_track(dest, num):
            continue
        track = music_track(source, num)
        if not track:
            continue
        ext = track.suffix.lower()
        dst = dest / f"Track{num:02d}{ext}"
        if dst.exists():
            dst.chmod(0o644)
        shutil.copyfile(track, dst)
        stale = find_ci(dest, dst.with_suffix(".wav" if ext == ".ogg" else ".ogg").name)
        if stale and os.path.isfile(stale):
            os.chmod(stale, 0o644)
            os.unlink(stale)
        count += 1
    return count


def apply_wasd_keymap(dst_data_dir):
    """Apply the WASD keymap layout to KEYMAP_0.TXT and DKEYMAP0.TXT."""
    updated = 0
    for name in ("KEYMAP_0.TXT", "DKEYMAP0.TXT"):
        path = find_ci(dst_data_dir, name)
        if not path or not os.path.isfile(path):
            continue
        vals = [int(x) for x in Path(path).read_bytes().split()]
        if len(vals) != 67:
            raise RuntimeError(f"{path}: expected 67 keymap entries, got {len(vals)}")
        backup = path + ".numpad-orig"
        if not os.path.exists(backup):
            shutil.copy2(path, backup)
        for slot, key_name in WASD_CHANGES.items():
            vals[slot] = WASD_KEY[key_name]
        if os.path.exists(path):
            os.chmod(path, 0o644)
        with open(path, "wb") as fh:
            fh.write(b"".join(b"%d\r\n" % v for v in vals))
        updated += 1
    return updated


WRAPPERS = ("CARMA", "CARSPLAT", "SPLAT")
GAMES = {"carmageddon": ("Carmageddon", "GAME.GOG"), "splatpack": ("Splat Pack", "SPLAT.GOG")}


SECTOR = 2352


def parse_cue(path):
    """Return the data image and per-file CD-DA byte ranges, excluding pregaps."""
    tracks = {}
    image = current = pending = None
    num = 0

    def finish(end=None):
        if pending:
            slot, start = pending
            size = current.stat().st_size // SECTOR
            stop = size if end is None else end
            if start + 10 * 75 <= stop <= size:
                tracks[slot] = (current, start * SECTOR, (stop - start) * SECTOR)

    with path.open(encoding="utf-8-sig", errors="surrogateescape") as cue:
        for line in cue:
            fields = line.strip().split(None, 1)
            if len(fields) != 2:
                continue
            key, rest = fields[0].upper(), fields[1]
            if key == "FILE":
                finish()
                pending = current = None
                num = 0
                match = re.fullmatch(r'(?:"([^"]+)"|(.+?))\s+BINARY', rest, re.I)
                if match:
                    name = match[1] or match[2]
                    if not any(c in name for c in "/\\:"):
                        candidate = find_ci(path.parent, name)
                        if candidate and os.path.isfile(candidate):
                            current = Path(candidate)
                    if image is None:
                        if not current:
                            break
                        image = current
            elif key == "TRACK":
                match = re.fullmatch(r"(\d{1,2})\s+AUDIO", rest, re.I)
                num = int(match[1]) if match else 0
            elif key == "INDEX" and current:
                match = re.fullmatch(r"0?([01])\s+(\d{1,3}):(\d{1,2}):(\d{1,2})", rest)
                if not match:
                    continue
                index, minute, second, frame = map(int, match.groups())
                if second >= 60 or frame >= 75:
                    continue
                sector = (minute * 60 + second) * 75 + frame
                finish(sector)
                pending = (num, sector) if index == 1 and 2 <= num <= 8 else None
    finish()
    return image, tracks


def disc_image(path):
    if path.suffix.lower() == ".cue":
        image, tracks = parse_cue(path)
        if not image:
            raise RuntimeError("Select the data BIN directly or put it beside the CUE.")
        return image, tracks
    if path.suffix.lower() == ".bin":
        # Multi-file sets often use "Disc (Track 01).bin" and "Disc.cue".
        cues = (p for p in path.parent.iterdir() if p.suffix.lower() == ".cue" and p.is_file())
        for cue in sorted(cues, key=lambda p: p.stem.lower() != path.stem.lower()):
            try:
                image, tracks = parse_cue(cue)
                if image and image.samefile(path):
                    return path, tracks
            except OSError:
                continue
    return path, {}


def extract_audio(tracks, music):
    """Stage music alongside the extracted data in the temporary disc directory."""
    music.mkdir(exist_ok=True)
    for num, (image, offset, length) in tracks.items():
        wav = music / f"Track{num:02d}.wav"
        ogg = wav.with_suffix(".ogg")
        print(f"Extracting CD audio track {num:02d}...", flush=True)
        with image.open("rb") as src, wave.open(str(wav), "wb") as out:
            out.setparams((2, 2, 44100, length // 4, "NONE", "not compressed"))
            src.seek(offset)
            while length:
                chunk = src.read(min(length, 256 * 1024))
                if not chunk:
                    raise RuntimeError(f"Unexpected end of {image} in track {num:02d}")
                out.writeframesraw(chunk)
                length -= len(chunk)
        for encoder, args in (
            ("ffmpeg", ["-nostdin", "-loglevel", "error", "-y", "-i", wav, "-c:a", "libvorbis", "-q:a", "6", ogg]),
            ("oggenc", ["-Q", "-q", "6", "-o", ogg, wav]),
        ):
            exe = shutil.which(encoder)
            if not exe:
                continue
            try:
                subprocess.run([exe, *args], check=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
                if music_track(music, num) == ogg:
                    wav.unlink()
                    break
            except (OSError, subprocess.CalledProcessError):
                pass
            if ogg.exists():
                ogg.unlink()


def locate_games(root):
    games = {}
    for base in (root, find_ci(root, "app")):
        if not base:
            continue
        for folder in [find_ci(base, name) for name in WRAPPERS] + [base]:
            data = find_ci(folder, "DATA")
            if not find_ci(data, "GENERAL.TXT") or not find_ci(data, "RACES.TXT"):
                continue
            races = find_ci(data, "RACES")
            if not races or not os.path.isdir(races):
                continue
            # Same track probe as Harness_DetectGameMode, even in a renamed DOS install.
            splat = (find_ci(races, "CASTLE.TXT") or find_ci(races, "CASTLE2.TXT")
                     or find_ci(folder, "SPLAT.GOG") or os.path.basename(folder).upper() in WRAPPERS[1:])
            if find_ci(races, "CITYB3.TXT") and not find_ci(races, "CASTLE.TXT"):
                splat = False
            games.setdefault("splatpack" if splat else "carmageddon", folder)
        if games:
            break
    return games


def text_method(data):
    # Match the engine's first-line probe in utility.c (EncodeLine).
    with (data / "GENERAL.TXT").open("rb") as f:
        line = f.readline(256).rstrip(b"\r\n")
    return 1 if line.startswith(b"@") and decode_line(line[1:], 1).startswith(b"0.01\t\t") else 2


def decode_data_line(line, method):
    return decode_line(line[1:], method) if line.startswith(b"@") else line


def fix_voodoo(data, method):
    path = data / "RACES" / "VOODOO.TXT"
    if not path.is_file():
        return
    lines = path.read_bytes().splitlines(keepends=True)
    # Both schemes decode "version 1" identically. Tabs in the rules
    # become 0x80 or 0x9f when read using the wrong scheme.
    def score(m):
        return sum(decode_data_line(line.rstrip(b"\r\n"), m).split(b"//")[0].count(b"\t")
                   for line in lines if line.startswith(b"@"))

    other = 3 - method
    if score(other) > score(method):
        for i, line in enumerate(lines):
            if line.startswith(b"@"):
                body = line.rstrip(b"\r\n")
                lines[i] = b"@" + encode_line(decode_data_line(body, other), method) + line[len(body):]
        path.write_bytes(b"".join(lines))
        print("Matched VOODOO.TXT encoding to GENERAL.TXT.")


def pedestrian_type(path, method):
    if path.is_file():
        with path.open("rb") as f:
            for raw in f:
                line = decode_data_line(raw.rstrip(b"\r\n"), method).strip().upper()
                if b"ZOMB" in line or b"ROBOT" in line or re.match(rb"RO[1-8]\.PIX", line):
                    return "censored"
                if line.startswith(b"NIK.PIX"):
                    return "normal"
    return "unknown"


def select_pedestrians(data, method):
    active, alternate = data / "PEDESTRN.TXT", data / "BORING.TXT"
    kind = pedestrian_type(active, method)
    nik = (data / "PIXELMAP" / "NIK.PIX").is_file()
    if (kind == "censored" or not active.is_file()) and nik and pedestrian_type(alternate, method) == "normal":
        shutil.copyfile(alternate, active)
        print("Selected human pedestrian definitions from BORING.TXT.")
        kind = "normal"
    sound = all((data / "SOUND" / name).is_file() for name in ("SOUND.TXT", "SCREAM1.WAV"))
    if kind != "normal" or not nik or not sound:
        reason = "Robot/zombie definitions detected" if kind == "censored" else "Human pedestrian assets unconfirmed"
        print(f"{reason}. For missing humans or sounds, import a blood-patched installation or GOG Max Pack.")


def enable_normal_mode(path):
    """Only change active overrides in [General]. Both default to zero."""
    if not path.exists():
        path.write_bytes(b"[General]\nBoringMode = 0\nGoreCheck = 0\n\n[Games]\nc1 = data/carmageddon\nsp = data/splatpack\n")
        return
    general = False
    original = path.read_bytes()
    lines = original.splitlines(keepends=True)
    for i, line in enumerate(lines):
        if line.lstrip().startswith(b"["):
            general = line.lstrip().startswith(b"[General]")
        elif general:
            lines[i] = re.sub(rb"^(\s*(?:BoringMode|GoreCheck)\s*[=:]\s*)1", rb"\g<1>0", line)
    updated = b"".join(lines)
    if updated != original:
        path.write_bytes(updated)


def import_single_game(game, src_dir, dst_dir, apply_wasd, disc_root):
    label, iso_name = GAMES[game]
    dst_data = dst_dir / "DATA"
    src_data = find_ci(src_dir, "DATA")
    resolved = dst_data.resolve()
    if Path(src_data).resolve() in (resolved, *resolved.parents):
        raise RuntimeError("Choose a source separate from the destination DATA folder.")
    iso_path = find_ci(src_dir, iso_name)
    if iso_path:
        print(f"[{label}] Extracting cutscenes and defaults from {iso_name}...")
        extract_iso_data(iso_path, dst_dir)
    print(f"[{label}] Copying DATA/ files...")
    count = copy_loose_data(src_data, dst_data)
    videos = find_ci(src_dir, "CUTSCENE")
    if not videos and disc_root:
        videos = find_ci(disc_root, "CUTSCENE") or find_ci(find_ci(disc_root, "DATA"), "CUTSCENE")
    if videos:
        count += copy_loose_data(videos, dst_data / "CUTSCENE", videos=True)

    # Accept extracted patch data supplied with this game. Never run patch programs.
    patch = find_ci(find_ci(src_dir, "BLOODPATCH"), "DATA")
    if find_ci(patch, "PEDESTRN.TXT"):
        print(f"[{label}] Applying supplied BLOODPATCH/DATA files.")
        count += copy_loose_data(patch, dst_data)

    (dst_data / "SAVEGAME").mkdir(exist_ok=True)
    method = text_method(dst_data)
    fix_voodoo(dst_data, method)
    select_pedestrians(dst_data, method)
    if apply_wasd:
        apply_wasd_keymap(dst_data)
    own = copy_music(find_ci(src_dir, "MUSIC"), dst_dir / "MUSIC")
    print(f"[{label}] Copied {count} files and {own} tracks.")
    if not own:
        print("No music imported. For CD music select a CUE with its BIN files.")


def installed(root, game):
    return (root / game / "DATA" / "GENERAL.TXT").is_file()


def verify_install(dest_root, games=None):
    """Verify installed games independently. Original CDs need no Ogg or 3dfx files."""
    root = Path(dest_root) / "data"
    if games is None:
        games = [game for game in GAMES if (root / game / "DATA").is_dir()]
    if not games:
        print("No games installed.")
        return False
    ok = True
    for game in games:
        label = GAMES[game][0]
        data = root / game / "DATA"
        required = ("GENERAL.TXT", "RACES.TXT", "KEYMAP_0.TXT", "PEDESTRN.TXT")
        missing = [name for name in required if not (data / name).is_file() or not (data / name).stat().st_size]
        missing += [name for name in ("RACES", "SAVEGAME") if not (data / name).is_dir()]
        if missing:
            print(f"[INCOMPLETE] {label}: missing {', '.join(missing)}. Select a full installation or CD.")
            ok = False
        else:
            videos = len(list((data / "CUTSCENE").glob("*.SMK")))
            tracks = sum(music_track(data.parent / "MUSIC", n) is not None for n in range(2, 9))
            print(f"[OK] {label}: {videos} cutscenes, {tracks} music tracks")
    return ok


def main():
    default_dest = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(
        description="Import Carmageddon or Splat Pack from CD-ROM or GOG Max Pack."
    )
    ap.add_argument(
        "source",
        nargs="?",
        help="CD or installed folder, .iso/.bin/.cue/.gog image or GOG .exe",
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
        help="Do not fill Splat Pack's silent stub tracks (Track05-08) from Carmageddon",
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
        ap.error("provide a CD or GOG source, or pass --verify")

    src_path = os.path.abspath(args.source)
    if not os.path.exists(src_path):
        sys.exit(f"Error: source not found: {src_path}")

    audio = {}
    tmp_dir = None
    try:
        work_dir = src_path
        if os.path.isfile(src_path) and src_path.lower().endswith(".exe"):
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

        elif os.path.isfile(src_path):
            image, audio = disc_image(Path(src_path))
            parent, name = os.path.split(image)
            if name.upper() in ("GAME.GOG", "SPLAT.GOG") and find_ci(find_ci(parent, "DATA"), "RACES"):
                work_dir = parent
            else:
                tmp_dir = tempfile.mkdtemp(prefix="carma-cd-")
                print("Reading disc image...")
                extract_iso_data(image, tmp_dir, standalone=True)
                work_dir = tmp_dir

        games = locate_games(work_dir)
        if not games:
            sys.exit("Select a CD or full installation with DATA/GENERAL.TXT, RACES.TXT and RACES/. GOG images need their installed game folder.")
        root = Path(args.dest) / "data"
        if audio and tmp_dir and len(games) == 1:
            extract_audio(audio, Path(next(iter(games.values()))) / "MUSIC")
        for game, src in games.items():
            import_single_game(game, src, root / game, not args.no_wasd,
                               work_dir if len(games) == 1 and work_dir != src else None)
        if not args.no_fill_splat_music and installed(root, "splatpack"):
            filled = copy_music(root / "carmageddon/MUSIC", root / "splatpack/MUSIC", fill=True)
            if filled:
                print(f"[Splat Pack] Filled {filled} missing tracks from Carmageddon.")
        if not verify_install(args.dest, games):
            sys.exit(1)
        enable_normal_mode(Path(args.dest) / "dethrace.ini")
        print("Import complete. BoringMode and GoreCheck are off.")
        for game, (label, _) in GAMES.items():
            if game not in games and not installed(root, game):
                print(f"Next: select your {label} CD/image to complete the set.")
    except (OSError, RuntimeError, ValueError) as exc:
        sys.exit(f"Import failed: {exc}")
    finally:
        if tmp_dir and os.path.isdir(tmp_dir):
            shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
