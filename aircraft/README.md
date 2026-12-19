# aircraft\ - one table per supported aircraft

`inject_aircraft = F18` in `guncam.ini` selects `aircraft\F18.ini` (file name without `.ini`). `install.ps1 -Stage2F18` / `-Stage2F16` (or `-Aircraft <id>`) copies the tables to `Saved Games\DCS\Scripts\GunCam\aircraft\` and writes the table's `ini =` lines into the `GC_PROBE` block of `guncam.ini`.
Only one aircraft is active at a time. If the selected table is missing the hook logs it and uses `F16.ini`; if that is missing too, injection is switched off (one log line).

## Adding an aircraft

1. Copy `F18.ini` or `F16.ini`, fill `type` (the DCS unit type, compared by `aircraft_only`) and `device_init` (lower case, forward slashes: the part of the cockpit script's path the hook matches).
2. Only want screen / render-target recording: `hud_family = none` and `ini = hud_clone = 0`. No Lua needed.
3. HUD clone: pure data only if the aircraft's HUD belongs to an existing family (`F16`, `F18`). Another HUD needs a new branch in `probe\gc_*.lua` - that is code, not a table entry.
4. GoPro head: needs `mainpanel_init`, `shape` and `head.*` rules, and a stand-in cockpit EDM that you generate from your own DCS files with `probe\make_head_shadow.py`. Test it before you trust it.
5. If you send a pull request, attach a `guncam.log` excerpt with `diag = 1`.

<!-- Copyright (c) 2026 Averil0814 -->
<!-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門 -->
