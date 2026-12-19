# DCS Advanced Recording System (ARS)

An auto-recording add-on for DCS World. It currently works only on the F/A-18C. Features: HUD recording, MFDs, TGP, external cameras (like the F-100D one), and up to 3 live GoPro cameras.

https://www.youtube.com/watch?v=2loBhwfTX2E
https://www.youtube.com/shorts/zzchDn1WM2k


## Design trade-offs

There is no way around it: live multi-GoPro views cost performance. Every extra GoPro view means DCS renders one more picture, so of course it costs frames. On my PC (DCS 2.9.33, 1080p + DLSS, RTX 3060 12GB), 0 / 1 / 3 GoPro views give about 80 / 46 / 24 FPS.



## Risks (important! read carefully!)

- It works by hooking and modifying DCS in memory (the engine's Lua loading and its Direct3D 11 drawing), and it reads and writes some internal engine data. It does not change any file in the DCS install folder.
- 20 seconds after a mission starts, it turns on DCS's own "update instrument screens every frame" runtime option, and puts it back when the mission ends (`rt_every_frame = 1` in `guncam.ini`; set 0 to turn it off).
- Any DCS update can break it.
- Not tested: anti-cheat, multiplayer servers, servers that enforce the integrity check (IC).
- `-GoPro` mode will definitely break IC.

## Requirements

- DCS World **2.9.34.31370**
- Windows 10 / 11 (N editions need the Media Feature Pack).
- F/A-18C: it is the only aircraft that works for now.

## Install

1. Download the latest zip from **Releases** on the right (**not** the green Code button: that is the source code, with no DLL, and it will not install).
   Close DCS. Unzip to somewhere **outside** the DCS folder.
2. Double-click `Install.cmd`.

   To add features: open a terminal in that folder and put the options after the name, for example `Install.cmd -Panel -GoPro`

   | Option | What it does | Aircraft |
   |---|---|---|
   | `-Panel` | Settings panel | All |
   | `-GoPro` | Cockpit GoPro views (**breaks IC**) | F/A-18C |
   | `-Strike` | External weapon cameras | F/A-18C |

3. **Only if you installed `-GoPro`**: in DCS Options > System > Monitors, pick `Advanced Recording System GoPro` (`x1` = 1 camera, `x2` = 2 cameras, no tag = 3), then restart DCS.
   This layout draws the GoPro views on every flight (very heavy on performance), so switch back to your normal layout when you are not using them.



### Show the pilot's head in the GoPro views (optional, needs Python 3)

After `Install.cmd -GoPro` it works as is, but the GoPro views have **no pilot head**. To get the head:

1. Open a terminal in the unzipped folder and run these two lines (replace `<your DCS>` with your DCS install path, for example `E:\DCS World`):
   ```
   python -I probe\make_head_shadow.py "<your DCS>\Mods\aircraft\FA-18C\Cockpit\Shape\Cockpit_F-18C.EDM"
   python -I probe\make_visor_blank.py "<your DCS>\Mods\aircraft\FA-18C\Cockpit\Shape\pilot_F18_visor_sprt.edm"
   ```
2. Run `Install.cmd -GoPro` again (add your other options).

Integrity check (IC): it breaks IC (red shield).

## Use


**When it records**

| Trigger | How long |
|---|---|
| Pull the trigger (first stage) | 3 s before the trigger → 10 s after the last shot |
| Fire a missile, drop a bomb, jettison a tank | 45 s (to turn off: set `release_seconds = 0` in `guncam.ini`) |
| Manual: LCtrl + LShift + R (the DCS window must be in front) | Press again to stop; 1 hour max |

**Where files go**

`Saved Games\DCS\GunCam\<mission date>\`, one set of files per recording:

| File name | Content | Needs |
|---|---|---|
| `GUN-HH-MM-SS.mp4` | HUD | — |
| ending `-LDDI` `-RDDI` `-AMPCD` | The three cockpit displays | On by default |
| ending `-GP1` ~ `-GP3` | GoPro views | `-GoPro` |
| ending `-EXT1` `-EXT2` | External weapon cameras (recording starts when the weapon leaves the rail) | `-Strike` |

**Changing settings**

- Settings panel: press Ctrl + Shift + F7 in game (needs `-Panel`). Every setting says when it takes effect.
- Without the panel, edit `Saved Games\DCS\Scripts\GunCam\guncam.ini` directly.
- To record in aircraft other than the F/A-18C: change `aircraft_only = 1` to `0` (untested).

## Known limits

VR is untested. Only the F/A-18 has this feature for now.
If the GoPro head rules cannot work out your render size (the log says `head: skipsize auto: cannot derive`), add a line `skipsize = WxH` to `guncam.ini` (for example `skipsize = 1280x720`).

## Reporting problems

Attach `Saved Games\DCS\Logs\guncam.log` (set `diag = 1` in `guncam.ini` first).

## Uninstall

Before uninstalling, set DCS Options > System > Monitors back to a normal layout (the Advanced Recording System GoPro layout files get deleted). Then run `Uninstall.cmd`.

## For developers

- Build requirements: Windows 10 / 11, Visual Studio 2022 (or Build Tools) with the "Desktop development with C++" workload (MSVC and the Windows SDK are included), CMake 3.16 or newer.
- Build: `cmake -S native -B native\build -G "Visual Studio 17 2022" -A x64`, then `cmake --build native\build --config Release`. The DLL is `native\build\Release\dcs_guncam.dll` (static CRT, no vcredist needed). Use this when there is no `dcs_guncam.dll` next to `Install.cmd`; you can also copy it next to `Install.cmd`.

### Adding this system to another aircraft

Each aircraft has one config file in `aircraft\` (currently `F18.ini` and `F16.ini`; the fields are explained in the comments of `F18.ini`).

1. Copy `F16.ini` and rename it to `<aircraft id>.ini` (for example `F15E.ini`).
2. Change these two lines:
   - `type`: the DCS aircraft name (for example `F-16C_50`). With `aircraft_only = 1` it decides whether to record.
   - `device_init`: part of the aircraft's cockpit script path, all lowercase, with `/` (for example `f-16c/cockpit/scripts/device_init.lua`).

   Lines starting with `ini = ...` are the default values written into `guncam.ini` at install time; adjust as needed.
3. Pick how far you want to go:

   | You want | What to do |
   |---|---|
   | Record only the screens | `hud_family = none`, `ini = hud_clone = 0`; no coding |
   | HUD recording | If the HUD is the same kind as an existing aircraft: `hud_family = F16` or `F18`; no coding. A different kind: add a new branch in `probe\gc_*.lua` |
   | Pilot's head in the GoPro views | Needs `mainpanel_init`, `shape`, `head.*` rules, plus a stand-in cockpit model. `make_head_shadow.py` only knows the F/A-18C for now; other aircraft need the script changed |

4. Test: run `Install.cmd -Aircraft <aircraft id>`, fly a sortie, and check `Saved Games\DCS\Logs\guncam.log`.
5. When you open a PR, attach a snippet of `guncam.log` recorded with `diag = 1`.

## AI Disclosure & Disclaimer

The code for this project was written with AI assistance ("vibe coding"). All of the code has been personally reviewed by the author, who is a junior software engineer, and several experienced senior players served as closed-alpha testers. Rendering and behaviour may still differ from the actual game, so feedback is welcome in our Discord server: https://discord.gg/gGY8nNKJUA

Not affiliated with Eagle Dynamics. Author: Averil0814.

License: MIT License, see `LICENSE`. Anyone who reuses or modifies this code must keep the original author's (Averil0814) copyright notice and the full license text.

<!-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門 -->
