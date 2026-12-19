#!/usr/bin/env python3
"""Split a single-file BIN/CUE CD image.

- MODE1/2352 data tracks -> <out>/TrackNN.iso (2048-byte user data per sector)
- AUDIO tracks            -> <out>/TrackNN.ogg (Ogg Vorbis via ffmpeg)

Usage: cue_extract.py IMAGE.CUE OUT_DIR [--quality Q]
"""
import argparse
import os
import re
import subprocess
import sys

SECTOR = 2352


def msf(s):
    m, sec, f = (int(x) for x in s.split(":"))
    return (m * 60 + sec) * 75 + f


def parse_cue(path):
    tracks, binfile = [], None
    with open(path, encoding="latin-1") as fh:
        for line in fh:
            line = line.strip()
            if m := re.match(r'FILE\s+"(.+)"\s+BINARY', line, re.I):
                binfile = os.path.join(os.path.dirname(path), m.group(1))
            elif m := re.match(r"TRACK\s+(\d+)\s+(\S+)", line, re.I):
                tracks.append({"num": int(m.group(1)), "mode": m.group(2).upper(), "idx": {}})
            elif m := re.match(r"INDEX\s+(\d+)\s+(\d+:\d+:\d+)", line, re.I):
                tracks[-1]["idx"][int(m.group(1))] = msf(m.group(2))
    return binfile, tracks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cue")
    ap.add_argument("out")
    ap.add_argument("--quality", default="6", help="Vorbis quality (-q:a), default 6 (~192 kbit/s)")
    a = ap.parse_args()

    binfile, tracks = parse_cue(a.cue)
    total = os.path.getsize(binfile) // SECTOR
    os.makedirs(a.out, exist_ok=True)

    for i, t in enumerate(tracks):
        start = t["idx"][1]
        if i + 1 < len(tracks):
            nxt = tracks[i + 1]["idx"]
            end = nxt.get(0, nxt[1])
        else:
            end = total
        n = end - start
        name = f"Track{t['num']:02d}"
        with open(binfile, "rb") as fh:
            fh.seek(start * SECTOR)
            if t["mode"] == "AUDIO":
                dst = os.path.join(a.out, name + ".ogg")
                p = subprocess.Popen(
                    ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
                     "-f", "s16le", "-ar", "44100", "-ac", "2", "-i", "-",
                     "-c:a", "libvorbis", "-q:a", a.quality, dst],
                    stdin=subprocess.PIPE)
                left = n * SECTOR
                while left:
                    chunk = fh.read(min(left, SECTOR * 1024))
                    if not chunk:
                        break
                    p.stdin.write(chunk)
                    left -= len(chunk)
                p.stdin.close()
                if p.wait() != 0:
                    sys.exit(f"ffmpeg failed on {name}")
                print(f"{name}: audio {n / 75:7.1f}s -> {dst}")
            elif t["mode"] == "MODE1/2352":
                dst = os.path.join(a.out, name + ".iso")
                with open(dst, "wb") as out:
                    for _ in range(n):
                        out.write(fh.read(SECTOR)[16:16 + 2048])
                print(f"{name}: data {n} sectors -> {dst}")
            else:
                print(f"{name}: skipping unsupported mode {t['mode']}")


if __name__ == "__main__":
    main()
