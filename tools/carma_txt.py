#!/usr/bin/env python3
"""Decode / encode Carmageddon '@'-obfuscated .TXT data files.

Port of DecodeLine2 / EncodeLine2 from dethrace (src/DETHRACE/common/utility.c).
Lines starting with '@' are encoded; other lines are plain text.

Usage:
  carma_txt.py decode FILE [--method 1|2]     print decoded text
  carma_txt.py encode FILE OUT [--method 1|2] encode plain lines (CRLF, '@' prefix)
"""
import argparse
import struct
import sys

LONG_KEY = struct.pack(">4I", 0x6C1B995F, 0xB9CD5F13, 0xCB04200E, 0x5E1CA10E)
OTHER_KEY = struct.pack(">4I", 0x67A8D626, 0xB6DD451B, 0x327E2213, 0x15C29437)


def decode_line(b, method):
    b = bytearray(b)
    key, seed = LONG_KEY, len(b) % 16
    for i in range(len(b)):
        if i >= 2 and b[i - 1] == 0x2F and b[i - 2] == 0x2F:
            key = OTHER_KEY
        if method == 1:
            if b[i] == 0x09:
                b[i] = 0x9F
            b[i] = ((key[seed] ^ ((b[i] - 32) & 0xFF)) & 0x7F) + 32
            seed = (seed + 7) % 16
            if b[i] == 0x9F:
                b[i] = 0x09
        else:
            if b[i] == 0x09:
                b[i] = 0x80
            c = (b[i] - 32) & 0xFF
            if not c & 0x80:
                b[i] = ((c ^ (key[seed] & 0x7F)) + 32) & 0xFF
            seed = (seed + 7) % 16
            if b[i] == 0x80:
                b[i] = 0x09
    return bytes(b)


def encode_line(b, method):
    # Inverse of decode_line: the transform is a per-position XOR keyed by
    # (len % 16) and the running key switch on '//' in the *plain* text.
    b = bytearray(b)
    key, seed = LONG_KEY, len(b) % 16
    out = bytearray(b)
    for i in range(len(b)):
        if i >= 2 and b[i - 1] == 0x2F and b[i - 2] == 0x2F:
            key = OTHER_KEY
        ch = 0x80 if (method == 2 and b[i] == 0x09) else (0x9F if b[i] == 0x09 else b[i])
        c = (ch - 32) & 0xFF
        if method == 1:
            v = ((key[seed] ^ c) & 0x7F) + 32
        else:
            v = ((c ^ (key[seed] & 0x7F)) + 32) & 0xFF if not c & 0x80 else ch
        if v == (0x9F if method == 1 else 0x80):
            v = 0x09
        out[i] = v
        seed = (seed + 7) % 16
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("op", choices=["decode", "encode"])
    ap.add_argument("file")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--method", type=int, default=1, choices=[1, 2])
    a = ap.parse_args()
    data = open(a.file, "rb").read()
    lines = data.replace(b"\r\n", b"\n").split(b"\n")
    if lines and lines[-1] == b"":
        lines.pop()
    if a.op == "decode":
        for ln in lines:
            txt = decode_line(ln[1:], a.method) if ln.startswith(b"@") else ln
            sys.stdout.write(txt.decode("latin-1") + "\n")
    else:
        if not a.out:
            sys.exit("encode needs OUT")
        with open(a.out, "wb") as fh:
            for ln in lines:
                fh.write(b"@" + encode_line(ln, a.method) + b"\r\n")


if __name__ == "__main__":
    main()
