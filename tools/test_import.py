"""Asset-free importer regression tests. Run after building the Linux launcher."""
from pathlib import Path
import os
import shutil
import subprocess
import wave
import sys
import tempfile
import unittest

from carma_txt import encode_line


ROOT = Path(__file__).resolve().parents[1]
IMPORTERS = ([sys.executable, "-B", ROOT / "tools/import_gog.py"], [ROOT / "Carmageddon-Launcher", "--import-gog"])


def encoded(method, *lines):
    return b"".join(b"@" + encode_line(line, method) + b"\r\n" for line in lines)


def make_cd(root, method=1, splat=False):
    data = root / "DaTa"
    for folder in ("RaCes", "savegame", "pixelmap", "sound"):
        (data / folder).mkdir(parents=True)
    (data / "general.txt").write_bytes(encoded(method, b"0.01\t\t\t// probe"))
    (data / "races.txt").write_bytes(b"test")
    (data / "RaCes" / ("castle.txt" if splat else "cityb3.txt")).write_bytes(b"test")
    (data / "keymap_0.txt").write_bytes(b"1\r\n" * 67)
    (data / "paths.txt").write_bytes(b"\r\n")
    (data / "savegame/save0").write_bytes(b"wrong")
    (data / "pedestrn.txt").write_bytes(encoded(method, b"RO1.PIX"))
    (data / "boring.txt").write_bytes(encoded(method, b"NIK.PIX", b"RO1.PIX"))
    (data / "pixelmap/nik.pix").write_bytes(b"test")
    (data / "sound/sound.txt").write_bytes(b"test")
    (data / "sound/scream1.wav").write_bytes(b"test")
    (root / "cutscene").mkdir()
    (root / "cutscene/Mix_Intr.smk").write_bytes(b"video" * 500)
    return data


def make_image(root, raw=False):
    """Minimal ISO9660 directory records with synthetic file payloads."""
    sectors = [bytearray(2048) for _ in range(18)]
    sectors[16][:7] = b"\x01CD001\x01"

    def record(path, name):
        lba = len(sectors)
        if path.is_dir():
            sectors.append(bytearray(2048))
            entries = b"".join(record(child, child.name.encode()) for child in path.iterdir())
            sectors[lba][:len(entries)] = entries
            length = 2048
        else:
            name += b";1"
            payload = path.read_bytes()
            length = len(payload)
            sectors.extend(payload[i:i+2048].ljust(2048, b"\0") for i in range(0, length, 2048))
        rec = bytearray((34 + len(name)) & ~1)
        rec[0] = len(rec)
        rec[2:6] = lba.to_bytes(4, "little")
        rec[10:14] = length.to_bytes(4, "little")
        rec[25] = 2 if path.is_dir() else 0
        rec[32] = len(name)
        rec[33:33+len(name)] = name
        return rec

    sectors[16][156:190] = record(root, b"\0")
    if raw:
        return b"".join(bytes(16) + sector + bytes(288) for sector in sectors)
    return b"".join(sectors)


def mixed_disc(root, splat=False):
    name = "SPLAT PACK" if splat else "CARMAGEDDON"
    make_cd(root / name, splat=splat)
    binary = root / (name + ".bin")
    cue = root / (name + ".CUE")
    payload = bytearray(make_image(root / name, raw=True))
    lines = [f'FILE "{name}.BIN" BINARY', " TRACK 01 MODE1/2352", " INDEX 01 00:00:00"]

    def index(n):
        pos = len(payload) // 2352
        lines.append(f" INDEX {n:02d} {pos // 4500:02d}:{pos // 75 % 60:02d}:{pos % 75:02d}")

    tracks = {}
    for num in range(2, 6 if splat else 10):
        lines.append(f" TRACK {num:02d} AUDIO")
        index(0)
        payload.extend(bytes(2352 * 5))
        index(1)
        if num == (5 if splat else 9):
            payload.extend(bytes(2352 * 375))  # silent stub
        else:
            samples = bytes([num, 4 if splat else 1, num, 2]) * 49 + bytes(196)
            tracks[num] = samples * (6 * 751)
            payload.extend(tracks[num])
    binary.write_bytes(payload)
    cue.write_text("\n".join(lines), encoding="utf-8-sig" if splat else "utf-8")
    return cue, tracks


class ImportTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.cd = self.root / "disc"

    def imports(self, source, game="carmageddon"):
        for i, importer in enumerate(IMPORTERS):
            with self.subTest(importer=importer[0]):
                dst = self.root / f"dest{i}"
                data = dst / "data" / game / "DATA"
                (data / "SAVEGAME").mkdir(parents=True, exist_ok=True)
                save = data / "SAVEGAME/SAVE0"
                save.write_bytes(b"keep")
                ini = dst / "dethrace.ini"
                config = b"[General]\r\nGoreCheck=1\r\n BoringMode = 1 ; comment\r\n[Other]\r\nGoreCheck=1\r\n"
                ini.write_bytes(config)
                result = subprocess.run([*importer, source, "--dest", dst], text=True, capture_output=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(ini.read_bytes(), config.replace(b"1", b"0", 2))
                self.assertFalse((data / "PATHS.TXT").exists())
                self.assertEqual(save.read_bytes(), b"keep")
                self.assertEqual((data / "CUTSCENE/MIX_INTR.SMK").read_bytes(), b"video" * 500)
                self.assertEqual((data / "KEYMAP_0.TXT").read_bytes().split()[48], b"43")
                self.assertIn("For CD music", result.stdout)
                yield data, result.stdout

    def test_loose_and_reimport(self):
        rules = (b"version 1", b"test.pix\t\tdouble\t// test comment", b"end")
        src = make_cd(self.cd)
        for method in (1, 2):
            (src / "general.txt").write_bytes(encoded(method, b"0.01\t\t\t// probe"))
            (src / "RaCes/voodoo.txt").write_bytes(encoded(3 - method, *rules))
            for data, msg in self.imports(self.cd):
                self.assertEqual((data / "RACES/VOODOO.TXT").read_bytes(), encoded(method, *rules))
                self.assertIn("BORING.TXT", msg)
                self.assertEqual((data / "PEDESTRN.TXT").read_bytes(), (src / "boring.txt").read_bytes())
                (data / "GENERAL.TXT").chmod(0o444)
        self.assertEqual((src / "pedestrn.txt").read_bytes(), encoded(1, b"RO1.PIX"))

    def test_iso_and_raw_images(self):
        make_cd(self.cd / "splat", 2, True)
        for name in ("disc.iso", "disc.gog", "track one.bin", "disc.cue"):
            image = self.root / name
            if name.endswith(".cue"):
                image.write_text('FILE "Track One.BIN" BINARY\n TRACK 01 MODE1/2352\n INDEX 01 00:00:00\n')
            else:
                image.write_bytes(make_image(self.cd, raw=not name.endswith(".iso")))
            for data, _ in self.imports(image, "splatpack"):
                self.assertTrue((data / "RACES/CASTLE.TXT").is_file())

    def test_no_human_data(self):
        src = make_cd(self.cd)
        (src / "pixelmap/nik.pix").unlink()
        for ped in (b"RO1.PIX", b"ZOMBIE.PIX"):
            (src / "pedestrn.txt").write_bytes(ped)
            for data, msg in self.imports(self.cd):
                self.assertIn("blood-patched", msg)
                self.assertEqual((data / "PEDESTRN.TXT").read_bytes(), ped)

    def test_patch_and_disc_root_movies(self):
        src = make_cd(self.cd / "carma")
        (src.parent / "cutscene").rename(self.cd / "CUTSCENE")
        patch = src.parent / "BloodPatch/data"
        patch.mkdir(parents=True)
        (patch / "pedestrn.txt").write_bytes(b"NIK.PIX")
        (patch / "SAVEGAME").mkdir()
        (patch / "SAVEGAME/SAVE0").write_bytes(b"wrong")
        for data, msg in self.imports(self.cd):
            self.assertEqual((data / "PEDESTRN.TXT").read_bytes(), b"NIK.PIX")
            self.assertIn("BLOODPATCH", msg)
            self.assertNotIn("unconfirmed", msg)

    def test_unwrapped_splat_pack(self):
        make_cd(self.cd, 2, True)
        for data, _ in self.imports(self.cd, "splatpack"):
            self.assertTrue((data / "RACES/CASTLE.TXT").exists())

    def run_disc(self, importer, source, dest, *args, path="", builtin=True):
        env = dict(os.environ, PATH=path)
        env.pop("CARMAGEDDON_DISABLE_BUILTIN_VORBIS", None)
        if not builtin:
            env["CARMAGEDDON_DISABLE_BUILTIN_VORBIS"] = "1"
        result = subprocess.run([*importer, source, "--dest", dest, *args], text=True,
                                capture_output=True, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def test_audio_and_disc_order(self):
        carma, tracks = mixed_disc(self.root)
        splat, splat_tracks = mixed_disc(self.root, splat=True)
        for i, importer in enumerate(IMPORTERS):
            for reverse in (False, True):
                with self.subTest(importer=i, reverse=reverse):
                    dest = self.root / f"set{i}{reverse}"
                    first, second = (splat, carma) if reverse else (carma, splat)
                    other = "Carmageddon" if reverse else "Splat Pack"
                    msg = self.run_disc(importer, first, dest, builtin=False)
                    self.assertIn(f"Next: select your {other} CD/image to complete the set.", msg)
                    msg = self.run_disc(importer, second.with_suffix(".bin"), dest, builtin=False)
                    self.assertNotIn("Next:", msg)
                    for game, expected in (("carmageddon", tracks), ("splatpack", {**tracks, **splat_tracks})):
                        music = dest / "data" / game / "MUSIC"
                        self.assertEqual(len(list(music.iterdir())), 7)
                        for num, pcm in expected.items():
                            track = music / f"Track{num:02d}.wav"
                            with wave.open(str(track)) as wav:
                                self.assertEqual(wav.getparams()[:4], (2, 2, 44100, len(pcm) // 4))
                                self.assertEqual(wav.readframes(wav.getnframes()), pcm)
                    verify = subprocess.check_output([*IMPORTERS[0], "--verify", "--dest", dest], text=True)
                    self.assertEqual(verify.count("7 music tracks"), 2)

    def test_split_cue_and_optional_fill(self):
        make_cd(self.cd, splat=True)
        binary = self.root / "Disc (Track 01).bin"
        binary.write_bytes(make_image(self.cd, raw=True))
        pcm = b"abcd" * (44100 * 10)
        (self.root / "Song two.BIN").write_bytes(bytes(2352) + pcm)
        (self.root / "song3.bin").write_bytes(pcm[::-1])
        (self.root / "Disc.cue").write_text(
            'FILE "Disc (Track 01).bin" BINARY\n TRACK 01 MODE1/2352\n INDEX 01 00:00:00\n'
            'FILE Song two.bin BINARY\n TRACK 02 AUDIO\n INDEX 00 00:00:00\n INDEX 01 00:00:01\n'
            'file "song3.bin" binary\n track 03 audio\n pregap 00:02:00\n index 01 00:00:00\n')
        for i, importer in enumerate(IMPORTERS):
            dest = self.root / f"split{i}"
            music = dest / "data/splatpack/MUSIC"
            carma = dest / "data/carmageddon/MUSIC"
            carma.mkdir(parents=True)
            (carma / "Track05.ogg").write_bytes(b"o" * 70000)
            self.run_disc(importer, binary, dest, "--no-fill-splat-music", builtin=False)
            self.assertEqual((music / "Track02.wav").read_bytes()[44:], pcm)
            self.assertEqual((music / "Track03.wav").read_bytes()[44:], pcm[::-1])
            self.assertFalse((music / "Track05.ogg").exists())
            self.run_disc(importer, binary, dest, builtin=False)
            self.assertEqual((music / "Track05.ogg").read_bytes(), b"o" * 70000)
            (music / "Track05.ogg").write_bytes(b"p" * 70000)
            self.run_disc(importer, binary, dest, builtin=False)
            self.assertEqual((music / "Track05.ogg").read_bytes(), b"p" * 70000)

    @unittest.skipUnless(shutil.which("ffmpeg") or shutil.which("oggenc"), "no Vorbis encoder on PATH")
    def test_vorbis_and_format_switch(self):
        cue, tracks = mixed_disc(self.root, splat=True)
        for encoder in ("ffmpeg", "oggenc"):
            exe = shutil.which(encoder)
            if not exe:
                continue
            folder = self.root / encoder
            folder.mkdir()
            (folder / encoder).symlink_to(Path(exe).resolve())
            if encoder == "oggenc":
                (folder / "ffmpeg").symlink_to("/bin/false")
            for i, importer in enumerate(IMPORTERS):
                with self.subTest(importer=i, encoder=encoder):
                    dest = self.root / f"encode{i}"
                    music = dest / "data/splatpack/MUSIC"
                    self.run_disc(importer, cue, dest, builtin=False)
                    output = self.run_disc(importer, cue, dest, path=str(folder))
                    if importer == IMPORTERS[1]:
                        progress = [int(line[1:4]) for line in output.splitlines() if "Encoding CD track" in line]
                        self.assertGreater(len(set(progress)), 10)
                        self.assertEqual(progress, sorted(progress))
                    self.assertEqual(len(list(music.iterdir())), 3)
                    for num in tracks:
                        ogg = music / f"Track{num:02d}.ogg"
                        data = ogg.read_bytes()
                        self.assertTrue(data.startswith(b"OggS"))
                        self.assertIn(b"vorbis", data)
                        self.assertNotIn(b"ENCODER=Carmageddon-Launcher", data)
                        page = data.rindex(b"OggS")
                        self.assertEqual(int.from_bytes(data[page+6:page+14], "little"), len(tracks[num]) // 4)
                    self.run_disc(importer, cue, dest, builtin=False)
                    self.assertEqual(len(list(music.glob("*.wav"))), 3)
                    self.assertFalse(list(music.glob("*.ogg")))

    def test_failed_encoder_retries_as_wav(self):
        cue, tracks = mixed_disc(self.root, splat=True)
        for encoder in ("ffmpeg", "oggenc"):
            (self.root / encoder).symlink_to("/bin/false")
        for i, importer in enumerate(IMPORTERS):
            dest = self.root / f"fallback{i}"
            self.run_disc(importer, cue, dest, path=str(self.root), builtin=False)
            music = dest / "data/splatpack/MUSIC"
            self.assertFalse(list(music.glob("*.ogg")))
            for num, pcm in tracks.items():
                self.assertEqual((music / f"Track{num:02d}.wav").read_bytes()[44:], pcm)

    def check_builtin(self, dest, tracks):
        music = dest / "data/splatpack/MUSIC"
        self.assertFalse(list(music.glob("*.wav")))
        ogg = music / "Track02.ogg"
        data = ogg.read_bytes()
        self.assertTrue(data.startswith(b"OggS"))
        self.assertIn(b"\x01vorbis", data)
        self.assertIn(b"ENCODER=Carmageddon-Launcher", data)
        page = data.rindex(b"OggS")
        self.assertTrue(data[page + 5] & 4)
        self.assertEqual(int.from_bytes(data[page+6:page+14], "little"), len(tracks[2]) // 4)

        # Decode with the same stb_vorbis source used by dethrace's miniaudio backend.
        decoder = self.root / "decode"
        if not decoder.exists():
            subprocess.run(["gcc", "-I", ROOT / "source/lib/stb/include", "-x", "c", "-", "-lm", "-o", decoder],
                           check=True, text=True, input="""
                #include <stb/stb_vorbis.c>
                int main(int argc, char **argv) {
                    int channels, rate;
                    short *pcm;
                    int frames = stb_vorbis_decode_filename(argv[1], &channels, &rate, &pcm);
                    if (frames <= 0 || channels != 2 || rate != 44100) return 1;
                    fwrite(pcm, sizeof(short) * 2, frames, stdout);
                    free(pcm);
                    return 0;
                }
            """)
        pcm = subprocess.check_output([decoder, ogg])
        self.assertEqual(len(pcm), len(tracks[2]))
        for ch in range(2):
            self.assertGreater(max(memoryview(pcm).cast("h")[ch::2]), 100)

    def test_builtin_vorbis(self):
        cue, tracks = mixed_disc(self.root, splat=True)
        dest = self.root / "builtin"
        output = self.run_disc(IMPORTERS[1], cue, dest, path="")
        progress = [int(line[1:4]) for line in output.splitlines() if "Encoding CD track" in line]
        self.assertGreater(len(set(progress)), 40)
        self.assertEqual(progress, sorted(progress))
        self.check_builtin(dest, tracks)

    def test_builtin_after_broken_encoders(self):
        cue, tracks = mixed_disc(self.root, splat=True)
        dest = self.root / "retry"
        ffmpeg = self.root / "ffmpeg"
        ffmpeg.write_text('#!/bin/sh\necho ffmpeg >> "$0.log"\nexit 1\n')
        ffmpeg.chmod(0o755)
        self.run_disc(IMPORTERS[1], cue, dest, path=str(self.root))
        self.assertEqual((self.root / "ffmpeg.log").read_text().splitlines(), ["ffmpeg"] * len(tracks))
        self.check_builtin(dest, tracks)

        # Even a successful exit and >64 KiB of output can be a broken encoder.
        oggenc = self.root / "oggenc"
        oggenc.write_text('#!/bin/sh\necho oggenc >> "$0.log"\n/bin/cat > "$6"\n')
        oggenc.chmod(0o755)
        self.run_disc(IMPORTERS[1], cue, dest, path=str(self.root))
        self.assertEqual((self.root / "oggenc.log").read_text().splitlines(), ["oggenc"] * len(tracks))
        self.check_builtin(dest, tracks)

    @unittest.skipUnless(shutil.which("wine") and (ROOT / "Carmageddon-Launcher.exe").exists(),
                         "requires Wine and the Windows launcher")
    def test_windows_builtin_vorbis(self):
        cue, tracks = mixed_disc(self.root, splat=True)
        dest = self.root / "wine"
        env = dict(os.environ, WINEDEBUG="-all")
        env.pop("CARMAGEDDON_DISABLE_BUILTIN_VORBIS", None)
        # Clear the Windows PATH inside Wine, leaving the host's Wine tools available.
        def winpath(path):
            return "Z:" + str(path.resolve()).replace("/", "\\")

        result = subprocess.run(["wine", "cmd", "/c", "set", "PATH=", "&&", r".\Carmageddon-Launcher.exe",
                                 "--import-gog", winpath(cue), "--dest", winpath(dest)],
                                cwd=ROOT, env=env, capture_output=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.check_builtin(dest, tracks)

    def test_gog_folder_skips_stubs(self):
        for folder, splat in (("CARMA", False), ("CARSPLAT", True)):
            game = self.cd / folder
            make_cd(game, splat=splat)
            music = game / "MUSIC"
            music.mkdir()
            for num in range(2, 10):
                size = 4500 if num == 9 or (splat and num >= 5) else 70000
                (music / f"Track{num:02d}.ogg").write_bytes(bytes([num + 10 * splat]) * size)
        for i, importer in enumerate(IMPORTERS):
            dest = self.root / f"gog{i}"
            msg = self.run_disc(importer, self.cd, dest)
            self.assertNotIn("Next:", msg)
            music = dest / "data/splatpack/MUSIC"
            self.assertEqual(len(list(music.iterdir())), 7)
            for num in range(2, 9):
                expected = bytes([num + 10 if num < 5 else num]) * 70000
                self.assertEqual((music / f"Track{num:02d}.ogg").read_bytes(), expected)

    def test_invalid_source(self):
        for importer in IMPORTERS:
            image = self.root / "bad.iso"
            image.write_bytes(b"not an image")
            result = subprocess.run([*importer, image, "--dest", self.root], capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse((self.root / "data").exists())


if __name__ == "__main__":
    unittest.main()
