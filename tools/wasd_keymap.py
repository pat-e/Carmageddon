#!/usr/bin/env python3
"""Rewrite Carmageddon keymap files (KEYMAP_0.TXT / DKEYMAP0.TXT) to a WASD
layout usable on keyboards without a numpad. Keeps a *.numpad-orig backup.

Slot numbers and key codes are taken from dethrace (src/DETHRACE/constants.h,
common/options.c gKey_defns, common/controls.c).

Usage: wasd_keymap.py GAME_DATA_DIR [GAME_DATA_DIR ...]
"""
import os
import shutil
import sys

# key codes (dethrace keycodes enum)
KEY = {"W": 43, "A": 21, "S": 39, "D": 24, "F": 26, "R": 38,
       "RETURN": 51, "F9": 99, "KP_7": 88, "X": 44, "INSERT": 64}

# slot -> (new key, what it is, old key)
CHANGES = {
    48: ("W", "Accelerate", "KP_8"),
    49: ("S", "Brake/reverse", "KP_2"),
    46: ("A", "Turn left", "KP_4"),
    47: ("D", "Turn right", "KP_6"),
    51: ("F", "Look forward", "W"),
    59: ("R", "Recover", "INSERT"),
    57: ("RETURN", "Action replay", "KP_ENTER"),
    36: ("F9", "Sound on/off", "S"),
    25: ("KP_7", "Dev 'arrow' toggle (moved off R)", "R"),
    12: ("X", "Hold wheel (keep steering angle)", "KP_5"),
    54: ("INSERT", "Pedestrians on/off", "KP_MINUS"),
}


def main():
    for data_dir in sys.argv[1:]:
        for name in ("KEYMAP_0.TXT", "DKEYMAP0.TXT"):
            path = os.path.join(data_dir, name)
            vals = [int(x) for x in open(path).read().split()]
            assert len(vals) == 67, f"{path}: expected 67 entries, got {len(vals)}"
            backup = path + ".numpad-orig"
            if not os.path.exists(backup):
                shutil.copy2(path, backup)
            for slot, (key, _, _) in CHANGES.items():
                vals[slot] = KEY[key]
            # sanity: no two standalone driving/look keys share a code
            used = {}
            for slot in (12, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 59, 62, 63, 64, 66, 34, 35, 36, 26, 58):
                if vals[slot] in used:
                    sys.exit(f"{path}: key {vals[slot]} used by slots {used[vals[slot]]} and {slot}")
                used[vals[slot]] = slot
            with open(path, "wb") as fh:
                fh.write(b"".join(b"%d\r\n" % v for v in vals))
            print(f"updated {path}")


if __name__ == "__main__":
    main()
