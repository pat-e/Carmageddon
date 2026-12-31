# Carmageddon (Max Pack): native Linux and Windows

Carmageddon (1997) and the Splat Pack expansion run natively on Linux and Windows 10/11
(64-bit) through [dethrace](https://github.com/dethrace-labs/dethrace) v0.11.0. dethrace is an
open-source rebuild of the game's engine. It replaces the original DOS program and reads the
original game data. The folder is self-contained: you can move it anywhere or copy it to a
Windows PC as-is.

**No copyrighted game assets are included in this repository.** Use your own original
Carmageddon or Splat Pack CD-ROM, a full installation, or
[Carmageddon Max Pack on GOG](https://www.gog.com/game/carmageddon_max_pack).

## Getting the game data

Start `./Carmageddon-Launcher` (Linux) or `Carmageddon-Launcher.exe` (Windows), click
**Import game data…**, select your source, then click **IMPORT GAME DATA**. You can also
drag the source onto the launcher. Import the games in either order. If the other game
is missing, the launcher suggests which disc to select next and reopens the image picker
in the same folder.

- **Original CD or installed DOS/Windows game** — select the mounted drive or folder
  containing `DATA/`. The importer also looks inside `CARMA/`, `SPLAT/` and `CARSPLAT/`.
  It identifies Splat Pack using the castle tracks, as dethrace does. Use a full install
  if your CD stores the game in installer archives or your installed copy lacks race files.
- **Disc image** — select an ISO9660 `.iso`, `.bin` or `.gog` with 2048-byte sectors or
  raw 2352-byte sectors. You can also select a `.cue` whose first binary file is the data
  track in the same folder, starting at sector zero. No mounting is necessary.
- **GOG Max Pack** — select the offline `setup_carmageddon_max_pack_*.exe`, installed
  Max Pack folder, or an individual game folder. Keep `GAME.GOG` and `SPLAT.GOG` beside
  their installed `DATA/` folders. These images alone can lack the tracks and sprites.

Both command-line importers accept the same sources and options.

```sh
./Carmageddon-Launcher --import-gog /path/to/disc.iso
python3 tools/import_gog.py /path/to/mounted-cd
python3 tools/import_gog.py "/path/to/Carmageddon Max Pack"
python3 tools/import_gog.py /path/to/setup_carmageddon_max_pack_1.0_gog_....exe
```

- `--no-wasd` keeps the original numpad controls.
- `--no-fill-splat-music` skips filling missing Splat Pack tracks during this import.
- `--dest DIR` writes into a different package root.
- `python3 tools/import_gog.py --verify` checks the core files of installed games
  and reports the number of videos and music tracks (Ogg or WAV). Missing optional media does not fail the check.

### Original CDs and music

For music, select **the CUE sheet** (for example, `CARMAGEDDON.CUE` or
`SPLAT PACK.CUE`) with all its BIN files in the same folder. Selecting the data BIN
also works if a sibling CUE references it. Both importers read single-BIN and split
multi-BIN discs, skip pregaps and audio shorter than ten seconds, and import tracks
02–08 into the game's `MUSIC/` folder. Mounted data tracks and ISO files lack CD audio.
The importer still copies videos from `DATA/CUTSCENE/` or `CUTSCENE/`.

For Ogg Vorbis music, the launcher tries `ffmpeg` with libvorbis, then `oggenc` on
PATH, then its built-in Vorbis encoder. No extra software is needed. If all three
fail, it saves stereo PCM WAV files (about 10 MiB per minute). The Python importer
tries the same external tools and falls back directly to WAV. Both formats play in
dethrace. Re-importing a track replaces the old format.

By default, the importer fills Splat Pack's missing tracks 05–08 from the installed
Carmageddon music, even if you import Carmageddon second. To skip this step, clear
**Fill missing Splat Pack tracks 5-8 from Carmageddon** or use `--no-fill-splat-music`.

### German robot and UK zombie editions

Some [German retail CDs](https://ogdb.eu/index.php?articleid=146&section=article)
carry both variants. A [contemporary report](https://community.fortunecity.ws/roswell/quatermass/1/old_snippets.htm)
also describes alternate pedestrian definitions. Import sets `BoringMode` and `GoreCheck`
off in the package's `dethrace.ini` for both games. This selects `PEDESTRN.TXT`,
`SOUND/SOUND.TXT` and the normal blood effects in dethrace. German language settings
are independent. The importer leaves the source disc and installation unchanged.

If the active pedestrian file is missing or starts with recognizable robot or zombie
definitions, the importer checks `BORING.TXT` for human definitions and `PIXELMAP/`
for the matching NIK sprite. When both are present it uses that file for the imported
`PEDESTRN.TXT`. Having robot sprites alongside humans is normal even in Max Pack.

These checks use filenames and definitions. They cannot identify every recolored sprite,
verify every sound, or restore missing artwork, voices or an edited intro. If humans or
sounds are missing, import your own blood-patched installation or GOG copy. You can
also place a compatible extracted patch in `BLOODPATCH/DATA/` beside the game's
`DATA/` folder before importing the folder. Both importers overlay those files when
`BLOODPATCH/DATA/PEDESTRN.TXT` exists. They never run patch executables.

### What the importer does

- Copies **only** the `DATA/` and `MUSIC/` assets that dethrace needs into
  `data/carmageddon/` and `data/splatpack/`. All DOS executables, DOSBox, Glide drivers and
  disc images are left behind.
- Extracts all 11 cutscene videos (`DATA/CUTSCENE/*.SMK`) and default keymaps directly from
  GOG's `GAME.GOG` and `SPLAT.GOG` disc images (no mounting or admin rights needed), skipping
  the blank CD-only `PATHS.TXT` placeholder in `GAME.GOG` that would otherwise trigger
  *"Can't find the Carmageddon CD"*.
- Copies all 7 Ogg Vorbis music tracks (`Track02–08.ogg`) for Carmageddon and Splat Pack's 3
  tracks (`Track02–04.ogg`), skipping GOG's 4–6 second silent stub tracks (`Track09.ogg` and
  Splat Pack's `Track05–08.ogg`). By default, Splat Pack's 4 silent slots are filled from
  Carmageddon's `Track05–08.ogg` so both games have a full 7-track soundtrack.
- Optionally switches `KEYMAP_0.TXT` and `DKEYMAP0.TXT` to WASD (keeping `*.numpad-orig`
  backups).
- Creates empty `DATA/SAVEGAME/` folders and **never overwrites existing save files** if you
  re-import later.

### Unpacking the `.exe` installer directly

- **Using an installed GOG folder** requires no extra software at all.
- **Pointing the launcher at `setup_carmageddon_max_pack_*.exe`** also needs nothing extra, on
  Linux or Windows: the launcher has a built-in Inno Setup extractor
  (`tools/launcher/inno_extract.h`, plain C with no libraries or DLLs) that reads the GOG
  installer in-process — LZMA/LZMA2 decompression, GOG Galaxy split files, SHA-1 and CRC
  checks — and unpacks only the `CARMA/` and `CARSPLAT/` `DATA/`, `MUSIC/` and `*.GOG` files
  it needs into a temporary folder, which is deleted afterwards. No Wine, Windows or
  `innoextract` is involved, and the progress bar follows the unpacking.
- **The Python helper script** (`tools/import_gog.py`) still uses
  [innoextract](https://constexpr.org/innoextract/) for `.exe` installers (an installed GOG
  folder needs nothing extra):
  - Debian / Ubuntu: `sudo apt install innoextract`
  - Arch / CachyOS: `sudo pacman -S innoextract`
  - Fedora: `sudo dnf install innoextract`

### Verifying or troubleshooting the import

A full GOG Max Pack import with default options reports `11 cutscenes, 7 music tracks` per game.
If something looks off (missing videos or music), re-running the importer over the same folder
is safe and preserves your saves.

## Starting the game

The easiest way is the **launcher**:

| System | Launcher |
|---|---|
| Linux | `./Carmageddon-Launcher` (requires `libsdl2-2.0-0` / `sdl2-compat`) |
| Windows | `Carmageddon-Launcher.exe` |

![launcher](tools/launcher/screenshot.png)

The launcher lets you:
- **import the game data** from a CD, image, installed folder or GOG installer (drag & drop works too).
- pick **Carmageddon** or **Splat Pack** and press **PLAY**. The launcher closes and the game starts
  on the same monitor the launcher was on.
- change the most useful **settings** with toggles. They are saved straight to `dethrace.ini` and
  apply to both games.
- manage **saved games**, separately for each game (see below).

You can also start the games without the launcher:

| How | Original game | Splat Pack |
|---|---|---|
| Linux, in this folder | `./Carmageddon` | `./Carmageddon-SplatPack` |
| Windows | `dethrace.exe` | `dethrace.exe --game sp` |

The Linux start scripts pass extra options through, e.g. `./Carmageddon --full-screen`, `--window`,
or `--display=1`.

## Saved games

The game has 8 save slots per game, stored in `data/<game>/DATA/SAVEGAME/SAVE0`…`SAVE7`.
In the launcher, the **Saved games** panel shows the current saves (name, rank, credits) and offers:

| Button | What it does |
|---|---|
| **Back up current saves** | Copies the current saves into a named backup. The game itself is unchanged. |
| **Reset (start fresh)** | Moves the current saves into a backup named "Before reset *date*" and empties the save slots. |
| **Restore** | Puts a backup back into the save slots. If you have current saves, they're backed up first ("Before restore *date*"). |
| **Delete** | Deletes a backup (after you confirm). |
| **Open backups folder** | Opens `saves/<game>/` in your system's file manager (also when the Windows launcher runs under Wine). |
| **Refresh** | Re-reads the backups folder, so backups you copied in or removed by hand show up. This also happens whenever you switch back to the launcher window. |

So nothing is ever lost by Reset or Restore: you always get an automatic backup first.
Backups are plain folders in `saves/carmageddon/` and `saves/splatpack/`. You can copy, rename
or archive them. Save files are the same on Linux and Windows, so a save made on one works on
the other.

(Deleting the `SAVEx` files by hand is also safe: missing or unreadable files show up as empty
slots in the game.)

## Window / fullscreen

The game starts **fullscreen** (`Windowed = 0`). Untick "Start in fullscreen" in the launcher
to start in a window instead — **1708×960** (16:9) by default with Widescreen + 3dfx enabled, or
**1280×960** (4:3) when Widescreen or 3dfx is off. If that doesn't fit on your screen, it opens
one step smaller automatically. Pick the start size under "Window size" in the launcher
(1×, 1.5×, 2×, 3×), or set `WindowScale` in `dethrace.ini`. While playing:

| Keys | Window size (Widescreen + 3dfx / 4:3) |
|---|---|
| Ctrl+Alt+1 | 854×480 / 640×480 (1×) |
| Ctrl+Alt+2 | 1280×720 / 960×720 (1.5×) |
| Ctrl+Alt+3 | 1708×960 / 1280×960 (2×) |
| Alt+Enter | fullscreen on/off |

You can also drag the window to any size.
With the **3dfx renderer** a bigger window is a real resolution increase: the 3D world is drawn
at the window's size, so edges get sharper. Menus, HUD and videos are 640×480 pictures and are
scaled up. With the software renderer everything is scaled up.

### Widescreen

On a screen wider than 4:3 (e.g. 2560×1440), the **3dfx renderer** draws the 3D view across the
whole width and you see more of the world at the sides; nothing is stretched (the vertical view
angle stays as in the original). The driver's portrait (pratcam) and its border sit cleanly at
the upper-left edge of the wide screen at their original proportions, and in the cockpit the
rear-view mirror and its frame sit cleanly at the upper-right edge. The rest of the dashboard, menus and videos stay
4:3 in the middle, and a reduced in-game view size keeps the original shape. Turn it off with
"Widescreen" in the launcher (`Widescreen = 0`) to get the original 4:3 picture with black bars.
The software renderer is always 4:3.

Fullscreen is borderless (desktop fullscreen), never exclusive. "Start in fullscreen" in the
launcher picks which one you get at start, and launching from the launcher opens the game on the
same monitor the launcher is on (multi-monitor setups). Ctrl+Alt+1/2/3 also leave fullscreen.

## View distance and car detail

In **Options → Detail**, **Scenery cut-off** controls how far you can see. **Distant** selects
50 game units (~345 m), the same value shipped with both games; Far, Nearer and Nearest still
select 30, 25 and 20, and changing unrelated options preserves a custom distance.

On clear tracks with the **3dfx renderer** (and a 24-bit OpenGL depth buffer, which the engine
now requests with 16-bit fallback), **Distant** automatically extends the forward scenery and
sky draw distance to **100 game units (~690 m)** so distant mountains and hills stop popping in.
Fog, dark, underwater, and tunnel views, software rendering, opponent recovery, and pedestrian
distance all remain at 50 units so atmosphere and gameplay stay intact.

- **Shadows → All cars** lets active cars cast shadows out to the camera's view distance.
  The original cut them off at 6 game units (about 41 m).
- **Car complexity → Always** keeps opponents' close-up models at every distance. The
  other choices still simplify distant models. Try **Usually** if a busy race slows down.
- Smoke can originate out to the view distance around your car or the car you're watching.
  The original limit was 25 units. The game can keep 64 smoke puffs, 64 sparks and 400
  skid-mark segments at once, up from 25, 32 and 100.

## Pedestrians in the distance

In the original game, pedestrians only exist in a small area around the car (about 75 m in
each direction), even though the town is drawn much further. That's why they suddenly "pop in"
as you drive. Here they are drawn **as far as the scenery** instead, so you can see them far
down the road. This is the "Far pedestrians" toggle in the launcher (`PedestrianDistance` in
`dethrace.ini`: `auto` or `original`).

- The distance follows the game's own view distance (**Options → Detail → Scenery cut-off**), so a shorter view
  distance also means fewer far-away pedestrians.
- Far-away pedestrians walk around and can be run over by opponents, just like nearby ones.
  Action replays are recorded with them too (the replay memory was enlarged for that).
  Only their shouting is limited to the original close range, so distant crowds don't use up
  sound channels.
- `original` gives you the exact 1997 behaviour.

## Smooth camera

In the original 1997 game, the outside chase camera follows every knock of the car directly and
can whip back and forth when the car is wedged, tilted, or being rammed — and collisions in
cockpit view shake the whole dashboard. **Smooth camera** (`SmoothCamera = 1`, on by default)
steadies both without touching car physics:

- **Chase camera at all speeds:** softens road bumps, kerbs, steering twitches, wall pull-ins,
  and impacts while keeping cruising distance steady and cornering responsive. Below 36 km/h,
  when tilted, or right after a hit, stronger stabilisation favours a trailing view so the
  camera stays calm even when stuck or rammed.
- **Cockpit view:** disables collision shake on the dashboard while keeping head-turn
  animations, real car pitch/roll (for loops and ramps), and power-up effects intact.
- **Original 1997 feel:** untick **Smooth camera** in the launcher (or set `SmoothCamera = 0` /
  `--smooth-camera=0`) to restore the original chase camera and cockpit impact shake 1:1.

## Main menu going back to the intro

If the main menu right after start-up is left untouched, the game plays the logos and intro
again, like a shop-display demo. The original waited 30 seconds; here it waits **2 minutes**.
Change it in the launcher ("Idle main menu replays the intro after": 30 s, 1 min, 2 min, 5 min,
Never) or with `MenuIdleTimeout` (seconds, 0 = never). The menu you open with Escape during a
career never does this. With "Videos" switched off it never happens either.

## Controls

| Key | Action | | Key | Action |
|---|---|---|---|---|
| W / S | Accelerate / brake & reverse | | Q / F / E | Look left / forward / right |
| A / D | Steer left / right | | C | Cockpit view |
| Space | Handbrake | | Tab | Map |
| R | Recover (back onto the track) | | Enter | Action replay |
| Backspace | Repair | | F9 | Sound on/off |
| X | Hold wheel (keep steering angle) | | Insert | Pedestrians on/off |
| Z | Wheelspin | | Del / End / PgDn | Buy armour / power / offense |
| Escape | Pause menu | | `` ` `` | Send message (network) |

**Menus:** arrow keys *or* W/A/S/D, Enter to select, Escape to go back.
W/A/S/D type as letters while you're editing a name field.

**Action replay:** Space pause, Backspace reverse, PgUp/PgDn rewind/fast-forward,
`,`/`.` play backward/forward, Home/End jump to start/end.

Keys can be changed in-game under **Options → Controls**.

## Settings (`dethrace.ini`)

The launcher edits these. You can also edit the file by hand; it is shared by both games and
both operating systems.

| Setting | Launcher toggle | Meaning |
|---|---|---|
| `Windowed` | Start in fullscreen (inverted) | 1 = start in a window, 0 = start fullscreen |
| `WindowScale` | Window size | Window height = 480 × this (1, 1.5, 2, 3, …; 16:9 with Widescreen + 3dfx, 4:3 otherwise); default 2 |
| `Emulate3DFX` | 3dfx renderer | 1 = smooth OpenGL "3dfx" rendering, 0 = original software look |
| `Widescreen` | Widescreen | 1 = 3D view fills wide windows/screens (default), 0 = 4:3 with black bars |
| `Antialiasing` | Anti-aliasing | Smooth polygon edges with the 3dfx renderer: 0 = off, 2, 4 (default), 8 |
| `Hires` | High resolution | 1 = 640×480, 0 = 320×200 |
| `Cutscenes` | Videos | Play the intro and in-between videos |
| `PhysicsPerFrame` | Smooth physics | Smoother car movement than the original 40 ms physics step |
| `SmoothCamera` | Smooth camera | 1 = smooth chase camera at all speeds and no cockpit impact shake (default), 0 = original 1997 camera and shake |
| `[Sound] Enabled` | Sound and music | Sound effects and music |
| `FPSLimit` | Frame-rate limit | 30/60/120/144/240, or 0 = "Monitor": as fast as the screen refreshes (vsync), e.g. 144 on a 144 Hz monitor |
| `MenuIdleTimeout` | Idle main menu replays the intro after | Seconds before the start-up menu goes back to the intro; 0 = never; default 120 |
| `PedestrianDistance` | Far pedestrians | `auto` = draw them as far as the scenery (default), `original` = only near the car |

## Folder layout

```
Carmageddon/
├── Carmageddon-Launcher                 launcher (Linux)
├── Carmageddon-Launcher.exe             launcher (Windows)
├── Carmageddon, Carmageddon-SplatPack   start scripts (Linux)
├── dethrace                             game engine (Linux)
├── dethrace.exe, SDL2.dll               game engine (Windows)
├── dethrace.ini                         settings
├── data/carmageddon/                    original game: DATA/ (incl. SAVEGAME/), MUSIC/  (created by importer, not in git)
├── data/splatpack/                      Splat Pack:    DATA/ (incl. SAVEGAME/), MUSIC/  (created by importer, not in git)
├── saves/                               save-game backups made by the launcher          (not in git)
├── source/                              dethrace source code (fetched by build-all.sh,   not in git)
└── tools/                               build script, launcher source, helper scripts
```

## Windows notes

- Copy the **whole folder** to the Windows PC (USB stick, network share, …) and run
  `Carmageddon-Launcher.exe`. Nothing has to be installed: apart from `SDL2.dll` (in the
  folder), the programs only use DLLs that are part of Windows.
- Windows SmartScreen may warn the first time because the programs aren't signed:
  "More info → Run anyway".
- Put the folder somewhere you can write to (e.g. `Documents` or `D:\Games`, not
  `C:\Program Files`), because settings and saves are stored inside it.
- The Linux files in the folder (`dethrace`, the start scripts) are simply ignored on Windows,
  and vice versa.

## What was changed compared to the original release

- **Music:** Ogg Vorbis tracks (`data/*/MUSIC/Track02–08.ogg`) are imported directly from the
  GOG Max Pack (with Splat Pack's 4 silent stub slots filled from Carmageddon by default).
  BIN/CUE imports extract CD audio automatically. The engine looks for each track as
  Ogg Vorbis first and then as PCM WAV.
- **Videos:** the cutscene videos (`DATA/CUTSCENE/*.SMK`) are extracted automatically from
  GOG's `GAME.GOG` and `SPLAT.GOG` disc images.
- **3dfx fix (non-GOG CD installs):** on mixed DOS + 1997 3dfx-patch installs where
  `DATA/RACES/VOODOO.TXT` uses a different obfuscation scheme from the rest of the files,
  the importer compares tab separators under both schemes and re-encodes the imported
  copy when it detects a mismatch with `GENERAL.TXT`.
- **Keyboard layout:** `DATA/KEYMAP_0.TXT` and `DATA/DKEYMAP0.TXT` can be switched from the
  numpad layout to the WASD layout above (done automatically during import unless disabled;
  the originals are kept as `*.numpad-orig`).
- **dethrace code (18 local changes, see `tools/dethrace-local-changes.patch`):**
  1. W/A/S/D also navigate the menus.
  2. Portable mode, on Linux and Windows: dethrace uses the `dethrace.ini` next to the program,
     and resolves relative game paths in it against the program's folder.
  3. Window size: `WindowScale` setting / `--window-scale=N` option (default 2), the
     Ctrl+Alt+1/2/3 keys (16:9 with Widescreen + 3dfx, 4:3 otherwise), and the 3dfx picture now
     follows size changes made by the program.
  4. Main-menu idle time: `MenuIdleTimeout` setting / `--menu-idle-timeout=N` (default 120 s,
     original 30 s).
  5. Pedestrian distance: `PedestrianDistance` setting / `--ped-distance=auto|original|N`
     (default `auto` = the view distance, original 11 units). To go with it, the limit on
     pedestrian sprites drawn per frame was raised from 100 to 1024, and the action-replay
     memory from 15 MB to 120 MB. The recorder splits large groups into batches of up to
     255 entries in the same frame. This prevents the “Something in the piping system
     went odd” error when a large crowd comes into view.
  6. Graphics detail and effects (see [View distance and car detail](#view-distance-and-car-detail)).
     The distance selector handles values above 35, and action replay uses the full set of
     smoke and spark slots.
  7. Anti-aliasing: `Antialiasing` setting / `--antialiasing=N` (default 4x multisampling,
     3dfx renderer only). If the graphics driver refuses, it retries with fewer samples.
  8. Crash fixes found by running a race under AddressSanitizer (these bugs are in the
     original game too):
     - Car collisions: a glancing hit against a wall or car could write past a 3-value
       vector on the stack (`GetBoundsEdge`), corrupting nearby collision data.
     - Speedometer/tachometer needle: at exactly 90° it read one entry past the cosine table.
     - Keyboard: an undefined bit shift for the highest key codes.
  9. Widescreen: `Widescreen` setting / `--widescreen=0|1` (default on, 3dfx renderer). The
     main 3D view (and its shadow pass) is drawn across the full window width with a camera
     aspect widened to match; windowed mode opens at 16:9 so widescreen works without fullscreen;
     the left-hand driver portrait (pratcam) and its border align to the upper-left edge of the
     wide screen at their original proportions, while the rest of the HUD and menus stay 4:3
     with mouse input mapped to the centered 4:3 viewport. Touches BRender's OpenGL driver
     (`lib/BRender-v1.3.2/drivers/glrend`, a git submodule, see below).
  10. Precise frame limiter: frames are scheduled on SDL's high-resolution counter. The
     original slept whole milliseconds and skipped short sleeps, so 120/144/240 were uneven or
     not limited at all. Measured on the build machine: 144.0 fps, slowest frame 7.2 ms.
  11. Multi-monitor display targeting: `--display=N` opens the game (fullscreen or windowed)
     on the requested SDL display. The launcher passes its own display index so the game
     follows the launcher on multi-monitor setups.
  12. Pedestrian animation fixes: snaps stale pedestrian animation timers instead of
     fast-forwarding through a backlog at high refresh rates (e.g. 144 Hz / "Monitor"),
     guards the stuck-pedestrian check against 0 ms frames, prevents pedestrians at blocked
     path endpoints from rapidly flickering between standing and startled every 50 ms, and
     keeps fleeing animations running across viewing-angle changes.
  13. Responsive cutscene skipping: drains keys held from the previous menu before playback
     and polls keyboard input continuously during Smacker cutscenes so tapping Enter or Space
     skips them immediately (instead of waiting for the 500 ms keyboard mouldiness timer).
  14. Cutscenes INI setting: wires `[General] Cutscenes` in `dethrace.ini` to
     `gCut_scene_override` so disabling **Videos** in the launcher (or setting
     `Cutscenes = 0`) skips the intro and pre-race cutscenes.
  15. Original CDs without `DATA/PIXELMAP/SMOKE.PIX` use the software renderer automatically.
      Other games keep the selected 3dfx setting.
  16. Smooth camera (`SmoothCamera` or `--smooth-camera=0|1`, on by default):
      - Softens road bumps, kerbs, steering changes, wall pull-ins, and impacts at all speeds
        while tracking travelled distance so cruising stays steady without drift or braking
        overshoot; uses shorter camera frame times above 100 fps.
      - Increases damping below 36 km/h, when tilted, or right after a collision, holding a
        trailing view and latching wall-slide direction to stop violent shaking when stuck or
        rammed. Works in standard action replay and leaves car physics untouched.
      - Disables collision shake on the cockpit dashboard while preserving head-turn slides,
        real car pitch and roll, and power-up effects. `SmoothCamera = 0` restores the original
        1997 chase camera and cockpit shake.
  17. Widescreen cockpits (hi-res, 3dfx renderer, wide windows only):
      - Moves the rear-view mirror and its painted frame to the upper-right edge of the wide
        screen (matching the pratcam on the left) across all 17 Carmageddon and Splat Pack
        cockpits, seamlessly filling the old mirror area in the dashboard. Unknown or modded
        cockpit names/sizes keep the original mirror position.
      - Fixes 10 of the 17 hi-res cockpits whose 638-pixel view width (instead of 640) stopped
        them from filling wide windows or left-aligning the pratcam (Screwie, Buster, Otis,
        Pitbull, Vlad, Tassle, Ivan, Dump, Doozer, Monster).
      - Fixes a BRender `rectangleFill` stride/clipping bug where, on tracks with fog or without
        a sky, the mirror's background fill painted over the top of the screen and 638-pixel
        views painted over the whole screen (even in 4:3). Touches BRender's OpenGL driver.
  18. Extended scenery draw distance & 24-bit OpenGL depth buffer: requests a 24-bit depth
      buffer for 3dfx windows (with 16-bit fallback) and automatically extends the forward
      scenery and sky draw distance to 100 units (~690 m) on clear tracks when **Scenery
      cut-off** is on **Distant (50)**. Fog, dark, underwater/tunnel views, software mode,
      custom distances, opponent recovery, and pedestrian range stay at 50 units.
- **Launcher:** new (`tools/launcher/launcher.c`).
- The original DOS programs, drivers and disc images were removed; dethrace doesn't use them.

## Rebuilding

```sh
tools/build-all.sh           # MSYS2 on Windows: Windows | Linux: Linux + Windows
tools/build-all.sh linux     # only Linux
tools/build-all.sh windows   # only Windows (native in MSYS2, or cross-compiled on Linux)
```

It builds dethrace and the launcher and copies the results into this folder. On a fresh clone
(when `source/` does not exist yet), `build-all.sh` automatically clones `dethrace` v0.11.0
(including the BRender submodule) and applies `tools/dethrace-local-changes.patch` and
`tools/brender-local-changes.patch`.

CMake downloads Xiph's libogg 1.3.5 and libvorbis 1.3.7 on the first build, checks
their SHA-256 hashes and caches the archives in `tools/.vendor-cache/` for offline
rebuilds. All three build paths link the codecs statically into the launcher.

### Build dependencies

#### Windows (MSYS2 — recommended)

Install [MSYS2](https://www.msys2.org/) and open the **MSYS2 UCRT64** terminal (do not use the
plain `MSYS` shell):

```sh
pacman -S --needed \
  mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-SDL2 \
  git perl
```

*(If you prefer the `MINGW64` environment instead of `UCRT64`, replace `ucrt-x86_64` with
`x86_64` in the package names above.)*

Then run:

```sh
tools/build-all.sh
```

`build-all.sh` automatically detects MSYS2, builds `dethrace.exe` and
`Carmageddon-Launcher.exe` (statically linking `libgcc`), and copies `SDL2.dll` from MSYS2
into the package root.

#### Debian / Ubuntu (Linux)

```sh
# Linux native build (tools/build-all.sh linux)
sudo apt install build-essential cmake git perl libsdl2-dev libgl-dev

# Optional: tools/import_gog.py helper (the launcher unpacks .exe installers by itself)
sudo apt install innoextract python3
```

#### Arch Linux / CachyOS (Linux)

```sh
# Linux native build (tools/build-all.sh linux)
sudo pacman -S base-devel cmake git perl sdl2-compat libglvnd

# Optional: tools/import_gog.py helper (the launcher unpacks .exe installers by itself)
sudo pacman -S innoextract python
```

#### Optional: cross-compiling Windows binaries from Linux

If you don't have a Windows/MSYS2 machine handy, `tools/build-all.sh windows` also supports
cross-compiling on Linux using MinGW-w64 (`sudo apt install gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64`
on Debian/Ubuntu, or `sudo pacman -S mingw-w64-gcc` on Arch/CachyOS) plus the official SDL2
MinGW development archive unpacked into `tools/windows/sdl2/` (not tracked in git):

```sh
mkdir -p tools/windows/sdl2
curl -L https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-mingw.tar.gz \
  | tar -xz --strip-components=1 -C tools/windows/sdl2
```

The CMake toolchain file is `tools/windows/mingw-w64-x86_64.cmake`.

### Packaging a release (without game data)

To build clean `.tar.gz` and `.zip` release archives (binaries, launcher, scripts, `README.md`,
the Python import, text and CD audio helpers, and license files — with **no** `data/`, `saves/`, or GOG installer):

```sh
tools/make-release.sh              # rebuilds Linux + Windows and writes dist/
tools/make-release.sh --no-build   # packages already-built binaries into dist/
```

### Updating dethrace

`source/` is a git checkout of dethrace v0.11.0 with the eighteen local changes applied
(`git diff v0.11.0` shows them on the `local-patches` branch). The widescreen and mirror-fill
changes also touch the BRender submodule (`source/lib/BRender-v1.3.2`, branch `local-patches`).
To move to a newer dethrace, check it out and run
`git apply ../tools/dethrace-local-changes.patch`, then in `source/lib/BRender-v1.3.2`
`git apply ../../../tools/brender-local-changes.patch`.

## Tools

| File | Purpose |
|---|---|
| `tools/import_gog.py` | Import original CD or GOG game data and verify `data/` |
| `tools/test_import.py` | Test both importers after building the Linux launcher, plus the Windows launcher if Wine and the EXE are available |
| `tools/build-all.sh` | Rebuild dethrace and the launcher for Linux and Windows |
| `tools/make-release.sh` | Build and package clean, asset-free `.tar.gz` and `.zip` archives into `dist/` for GitHub Releases |
| `tools/launcher/` | Launcher source (C, SDL2 + Nuklear, CD and GOG importer in `gog_import.h` and `cd_data.h`, built-in Inno Setup extractor in `inno_extract.h`, DejaVu Sans font) |
| `tools/windows/` | Windows cross-compile toolchain file and SDL2 for MinGW |
| `tools/cue_extract.py` | Split a BIN/CUE disc image into a data ISO and Ogg Vorbis music tracks |
| `tools/carma_txt.py` | Decode/encode Carmageddon's obfuscated `.TXT` data files |
| `tools/wasd_keymap.py` | Apply the WASD layout to `KEYMAP_0.TXT` / `DKEYMAP0.TXT` |
| `tools/dethrace-local-changes.patch` | The eighteen dethrace code changes |
| `tools/brender-local-changes.patch` | The widescreen and rectangle-fill fixes in BRender's OpenGL driver |

## Legal

- **No original game assets are included in this repository.** All Carmageddon and Splat Pack
  data files (graphics, models, textures, sounds, music, videos, and level/text data) remain
  copyrighted by their respective owners and must be supplied from a legally owned copy of the
  game (such as [Carmageddon Max Pack on GOG.com](https://www.gog.com/game/carmageddon_max_pack)).
- This project is an unofficial fan/community setup and is not affiliated with or endorsed by
  Stainless Games, Interplay, THQ Nordic, or GOG.
- **dethrace** (`source/`) is licensed under the **GNU General Public License v3.0** (see
  `LICENSE` / `source/LICENSE`). The launcher window and executable icons are derived from
  dethrace’s `packaging/icon_source.png` under the same license.
- The **launcher** uses SDL2 (zlib license), Nuklear (public domain / MIT), and the DejaVu
  fonts (free license, see `tools/launcher/vendor/LICENSE-DejaVu`).
- The launcher's CD audio encoder uses Xiph.Org Foundation's **libogg**, **libvorbis**
  and **libvorbisenc** under the BSD-3-Clause license. See
  `tools/launcher/vendor/LICENSE-Ogg-Vorbis` or `LICENSE-Ogg-Vorbis` in release archives.
- The launcher's built-in GOG installer extractor (`tools/launcher/inno_extract.h`) is original
  code under this repository's license and contains no third-party code. It was written from
  the Inno Setup format as documented by Daniel Scharrer's
  [innoextract](https://constexpr.org/innoextract/)
  ([GitHub](https://github.com/dscharrer/innoextract), zlib license), Igor Pavlov's
  public-domain LZMA specification, and RFC 1950/1951 (zlib/DEFLATE).
