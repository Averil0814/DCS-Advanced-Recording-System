<#
  GunCam installer. Windows PowerShell 5.1 / PowerShell 7. ASCII-only on purpose (5.1 misreads BOM-less UTF-8).
  The Chinese notes written into the ini block are \uXXXX escapes in this file, decoded at install time (see $cmU); the ini itself is UTF-8 without BOM.

  install.ps1            hook -> Saved Games\DCS\Scripts\Hooks\GunCam_hook.lua
                         dcs_guncam.dll + guncam.ini -> Saved Games\DCS\Scripts\GunCam\  (an existing guncam.ini is kept: it is your settings)
                         Files it overwrites are copied first (not our own earlier copies: the hashes of what we installed are in _guncam_backups\installed.txt) to Saved Games\DCS\_guncam_backups\<stamp>\. DCS must be closed.
  install.ps1 -Restore   remove the installed files, then put back the files of the newest backup folder.
  -SavedGames <dir>      the Saved Games folder that holds DCS (default: the registry's).
  -Dll <file>            dcs_guncam.dll to install (default: native\build\Release\dcs_guncam.dll; build it with the cmake commands in README.md).
  -Aircraft <id>         set up the aircraft that has a table file aircraft\<id>.ini (what the block contains, the shadow files, the head rules: see that file); -Stage2F16 = -Aircraft F16, -Stage2F18 = -Aircraft F18.
  -Stage2F18             the same for the stock F/A-18C (FA-18C_hornet); excludes -Stage2F16 (one block, the header names the aircraft; switching aircraft resets the per-aircraft keys
                         hud_clone_*, hud_fov, hud_elev, hud_shift_y, hud_size_mul, hud_asp, hud_mask_mul, rec_extra, rec_extra_fx and release_seconds to the new aircraft's defaults, everything else you tuned is kept).
                         Multi-source recording: rec_extra = LMDI_Bake:LDDI,RMDI_Bake:RDDI,AMPCD_Bake:AMPCD (the three cockpit displays are recorded next to the HUD video, <hud name>-LDDI.mp4 ...),
                         release_seconds = 45 (a drop of the station count starts / extends a 45 s recording); all three keep a hand-tuned value on re-install.
  -Stage2F16             the same for the stock F-16C.
  -Panel                 ALSO install the settings panel (separate from -Stage2F16 / -Stage2F18): panel\hook\GunCamPanel_hook.lua -> Saved Games\DCS\Scripts\Hooks\,
                         panel\lua\*.lua -> Saved Games\DCS\Scripts\GunCam\panel\lua\, panel\web\** (subfolders kept) -> Saved Games\DCS\Scripts\GunCam\panel\web\. A missing panel source file aborts BEFORE anything is changed.
                         Without the flag the panel files are not touched (neither installed nor removed). The panel may keep its own block in guncam.ini between `; GC_PANEL begin` and `; GC_PANEL end`:
                         a later install never rewrites it; -Restore removes the panel files and that block.
  -Strike                ALSO switch the external cameras on: writes strike_on = 2 (EXT1 + EXT2, a weapon release records <hud name>-EXT1.mp4 / -EXT2.mp4 for strike_seconds) and installs probe\gc_cam_e1/e2*.lua;
                         only together with -Stage2F18. Without -Strike an existing strike_on / ext1_* / ext2_* value is kept and a fresh install gets strike_on = 0 (off). cam_probe = 1 wins over strike_on.
  -GoPro                 ALSO set up the cockpit GoPro cameras (F/A-18C): only together with -Stage2F18. The block gets gopro_cams = 3, gopro_rec = 1 (each recording also writes <hud name>-GP1..GP3.mp4), gopro_head = 1, gopro_visor = 1, arg_lab = 1,
                         gopro_hide = 1 (the GoPro cells are taken off the screen; a first install writes 1, a re-install keeps your value);
                         monitor\Advanced_Recording_System_GoPro_full.lua + Advanced_Recording_System_GoPro_full1.lua / Advanced_Recording_System_GoPro_full2.lua (the same with 1 / 2 GoPro cells) -> Saved Games\DCS\Config\MonitorSetup\ (only these three names and their earlier GunCam_GoPro_* names; -Restore deletes them);
                         build\gopro_head\Cockpit_F-18C.EDM (+ its .edm.ilv / .edm.lua) -> Scripts\GunCam\shape\ (a missing source is a warning, not an error). gp1_* .. gp3_* and gp1_crop .. gp3_crop survive a re-install.
  The aircraft install copies probe\*.lua -> Saved Games\DCS\Scripts\GunCam\probe\ (the folder path is written into them) and appends one marked block (GC_PROBE begin/end) to the installed guncam.ini
  (the keys come from aircraft\<id>.ini; guncam.ini is copied to Saved Games\DCS\_guncam_probe_backups\<stamp>\ first). Nothing is written under the DCS install folder.
  Hand-tuned values survive a re-install: when the installed guncam.ini already has one of hud_clone_*, hud_fov, hud_elev, rt_gamma, post_fx_level (anywhere in the file; the last line is the effective one),
  that value is written into the new block, and only missing keys get the defaults. Without the flag the aircraft parts are removed again; -Restore removes everything.
#>
param([switch]$Restore, [string]$SavedGames = '', [string]$Dll = '', [switch]$SkipDcsCheck, [switch]$Stage2F16, [switch]$Stage2F18, [switch]$Panel, [switch]$Strike, [switch]$GoPro, [string]$Aircraft = '')
$ErrorActionPreference = 'Stop'

if ($Stage2F16 -and $Stage2F18) { Write-Host '-Stage2F16 and -Stage2F18 exclude each other: pick one aircraft.'; exit 1 }
if ($Stage2F16) { $Aircraft = 'F16' } elseif ($Stage2F18) { $Aircraft = 'F18' }
if ($Aircraft -and $Aircraft -notmatch '^[A-Za-z0-9_-]+$') { Write-Host '-Aircraft: the id is the file name of aircraft\<id>.ini (letters, digits, _ and -).'; exit 1 }
# the aircraft table (aircraft\<id>.ini): `ini = <line>` = the lines of the GC_PROBE block (in order); every other `key = value` is a plain entry (shape, label ...)
$tbl = @{}; $tblIni = @()
if ($Aircraft -and -not $Restore) {
    $tblFile = Join-Path $PSScriptRoot "aircraft\$Aircraft.ini"
    if (-not (Test-Path -LiteralPath $tblFile -PathType Leaf)) { Write-Host "Missing: aircraft\$Aircraft.ini (no table for this aircraft). Nothing was installed or changed."; exit 1 }
    foreach ($tl in (Get-Content -LiteralPath $tblFile)) {
        if ($tl -match '^\s*ini\s*=\s*(.*?)\s*$') { $tblIni += $Matches[1] }
        elseif ($tl -match '^\s*([A-Za-z0-9_.]+)\s*=\s*([^;]*?)\s*(;.*)?$') { $tbl[$Matches[1]] = $Matches[2] }
    }
}
$shapeNames = if ($tbl.ContainsKey('shape')) { @($tbl['shape'] -split '\s*,\s*') } else { @() }   # [0] = the cockpit stand-in with the head (build\gopro_head), [1] = the visor shadow (build\gopro_visor)
if ($Panel -and -not $Restore -and -not $Aircraft) { Write-Host '-Panel needs an aircraft stage: use -Stage2F18 -Panel (or -Stage2F16 -Panel). Nothing was installed or changed.'; exit 1 }

if ($Strike -and -not $Restore -and -not ($tblIni -contains 'strike_on = @STRIKE@')) { Write-Host '-Strike needs an aircraft whose table has the strike_on line (F18): use -Stage2F18 -Strike. Nothing was installed or changed.'; exit 1 }

if ($GoPro -and -not $Restore -and -not $tbl.ContainsKey('shape')) { Write-Host '-GoPro needs an aircraft whose table has a shape entry (F18): use -Stage2F18 -GoPro. Nothing was installed or changed.'; exit 1 }

if (-not $SkipDcsCheck -and (Get-Process -Name DCS -ErrorAction SilentlyContinue)) {
    Write-Host 'DCS.exe is running. Close DCS completely, then run this again.'
    exit 1
}

# Saved Games: registry first (it can be redirected), then the default folder. DCS, else DCS.openbeta, else DCS (created).
$sg = (Get-ItemProperty -LiteralPath 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders' -ErrorAction SilentlyContinue).'{4C5C32FF-BB9D-43b0-B5B4-2D72E54EAAA4}'
if (-not $sg) { $sg = Join-Path $env:USERPROFILE 'Saved Games' }
$root = if ($SavedGames) { $SavedGames } else { [Environment]::ExpandEnvironmentVariables($sg) }
$dcs  = Join-Path $root 'DCS'
if (-not (Test-Path -LiteralPath $dcs) -and (Test-Path -LiteralPath (Join-Path $root 'DCS.openbeta'))) { $dcs = Join-Path $root 'DCS.openbeta' }

$hooks  = Join-Path $dcs 'Scripts\Hooks'
$gcDir  = Join-Path $dcs 'Scripts\GunCam'
$bakDir = Join-Path $dcs '_guncam_backups'
$dstHook = Join-Path $hooks 'GunCam_hook.lua'
$dstDll  = Join-Path $gcDir 'dcs_guncam.dll'
$dstIni  = Join-Path $gcDir 'guncam.ini'
$srcIni  = Join-Path $PSScriptRoot 'guncam.ini'
$probeBak  = Join-Path $dcs '_guncam_probe_backups'
$iniBeginRe = '; GC_PROBE begin \((?:tools/guncam/)?install\.ps1 -Stage2([A-Za-z0-9_-]+), removed by -Restore\)'   # any aircraft's block header (F16 / F18 / a table id)
$iniBegin = '; GC_PROBE begin (install.ps1 -Stage2' + $Aircraft + ', removed by -Restore)'
$ac = $Aircraft
$acKeys = 'hud_clone_thick', 'hud_clone_line_thick', 'hud_clone_text_thick', 'hud_clone_text_ab', 'hud_clone_fuzz', 'hud_fov', 'hud_elev', 'hud_shift_y', 'hud_size_mul', 'hud_asp', 'hud_mask_mul', 'rec_extra', 'rec_extra_fx', 'release_seconds', 'strike_on', 'gopro_rec', 'ext1_pos', 'ext1_rot', 'ext1_fov', 'ext1_rec', 'ext2_pos', 'ext2_rot', 'ext2_fov', 'ext2_rec'   # per-aircraft: reset when the aircraft changes
$iniEnd   = '; GC_PROBE end'
$panelBegin = '; GC_PANEL begin'   # the settings panel's own ini block: never rewritten by the GC_PROBE logic below, kept after it
$panelEnd   = '; GC_PANEL end'
$panelRe    = '(?s)\r?\n?' + [regex]::Escape($panelBegin) + '.*?' + [regex]::Escape($panelEnd) + '[ \t]*'
$dstPanelHook = Join-Path $hooks 'GunCamPanel_hook.lua'
$dstPanelDir  = Join-Path $gcDir 'panel'
$srcPanel = Join-Path $PSScriptRoot 'panel'
$srcPanelHook = Join-Path $srcPanel 'hook\GunCamPanel_hook.lua'
$srcPanelLua  = Join-Path $srcPanel 'lua'
$srcPanelWeb  = Join-Path $srcPanel 'web'
$probeFiles = 'gc_ping.lua', 'gc_inject.lua', 'gc_cam_common.lua', 'gc_cam_b.lua', 'gc_cam_b_page.lua', 'gc_cam_page_common.lua', 'gc_hud_index.lua', 'gc_hud_clone_init.lua', 'gc_hud_page_wrap.lua', 'gc_cam_s.lua', 'gc_cam_s_page.lua', 'gc_cam_e1.lua', 'gc_cam_e1_page.lua', 'gc_cam_e2.lua', 'gc_cam_e2_page.lua', 'gc_mainpanel.lua'   # the injection Lua files, installed into Scripts\GunCam\probe\; gc_mainpanel.lua is the gopro_head = 1 main panel chunk the hook dofile()s (editable, no DCS restart); external cameras (gc_cam_e*) are registered only when guncam.ini says strike_on >= 1; gc_cam_s* only with cam_probe = 1
$retiredProbeFiles = 'gc_cam_a.lua', 'gc_cam_a_page.lua', 'gc_view.lua', 'gc_view_page.lua', 'gc_view_w.lua', 'gc_view_w_page.lua', 'gc_view_page_common.lua'   # retired probe files: removed from the installed probe folder
$gcProbe = Join-Path $gcDir 'probe'
$srcArgLab = Join-Path $PSScriptRoot 'probe\arg_lab.txt'   # ini arg_lab = 1: command file of the live argument lab; copied only when the installed one is missing (hand edits survive a re-install)
$dstShapeDir = Join-Path $gcDir 'shape'   # gopro_visor = 1: the hook mounts this folder (visor model copy from build\gopro_visor, made by probe\make_visor_blank.py)
$srcShapeEdm = if ($shapeNames.Count -ge 2) { Join-Path $PSScriptRoot ('build\gopro_visor\' + $shapeNames[1]) } else { '' }   # gopro_visor = 1: the visor shadow of the aircraft's table (made by probe\make_visor_blank.py)
$gpLayouts = 'Advanced_Recording_System_GoPro_full.lua', 'Advanced_Recording_System_GoPro_full1.lua', 'Advanced_Recording_System_GoPro_full2.lua'   # -GoPro: the three monitor layouts (full1 / full2 = full with 1 / 2 GoPro cells, full = every cell full screen, needs gphide) (monitor\ -> Config\MonitorSetup\); -Restore deletes exactly these names
$gpLayoutsOld = 'GunCam_GoPro_full.lua', 'GunCam_GoPro_full1.lua', 'GunCam_GoPro_full2.lua'   # the earlier names of the same three layouts: removed together with the current ones
$dstMonitor = Join-Path $dcs 'Config\MonitorSetup'
$srcHeadDir = Join-Path $PSScriptRoot 'build\gopro_head'   # -GoPro: Cockpit_F-18C.EDM (the cockpit stand-in with the pilot's head) + its .edm.ilv / .edm.lua go to Scripts\GunCam\shape
$manifest = Join-Path $bakDir 'installed.txt'   # SHA256 of every file we installed; those are never backed up again
function Hash([string]$f) { (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash }
# drop our marked block (the line break before it too; the file is byte-identical to before it was appended) from a text file; plain UTF-8 without BOM, line endings untouched
function Remove-Block([string]$f, [string]$b, [string]$e, [switch]$Re) {
    if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { return $false }
    $t = [IO.File]::ReadAllText($f)
    $n = [regex]::Replace($t, '(?s)\r?\n?' + $(if ($Re) { $b } else { [regex]::Escape($b) }) + '.*?' + [regex]::Escape($e) + '[ \t]*', '')
    if ($n -eq $t) { return $false }
    [IO.File]::WriteAllText($f, $n, (New-Object Text.UTF8Encoding($false)))
    return $true
}

# Settings the user tunes by hand in the INSTALLED ini: -Stage2F16 keeps their current value (the effective one: the guncam.ini parsers let a LATER duplicate win, so the last line in the file) instead of
# writing the block default over it. Read BEFORE the old block is dropped (the value may sit inside it); only keys that already exist are kept, the rest get the defaults below / the hook's.
$keepKeys = 'hud_clone_thick', 'hud_clone_line_thick', 'hud_clone_text_thick', 'hud_clone_text_ab', 'hud_clone_fuzz', 'hud_fov', 'hud_elev', 'hud_shift_y', 'hud_size_mul', 'hud_asp', 'hud_mask_mul', 'rt_gamma', 'post_fx_level', 'rec_extra', 'rec_extra_fx', 'release_seconds', 'aircraft_only', 'cam_probe', 'strike_seconds', 'strike_on', 'ext1_pos', 'ext1_rot', 'ext1_fov', 'ext1_rec', 'ext2_pos', 'ext2_rot', 'ext2_fov', 'ext2_rec', 'gopro_head', 'gopro_visor', 'arg_lab', 'gopro_rec', 'gp1_crop', 'gp2_crop', 'gp3_crop', 'gp1_pos', 'gp1_rot', 'gp1_fov', 'gp2_pos', 'gp2_rot', 'gp2_fov', 'gp3_pos', 'gp3_rot', 'gp3_fov', 'gopro_bitrate', 'gopro_max_height', 'gopro_fps', 'gopro_hide'
function Get-KeptIni([string]$text) {
    $kept = [ordered]@{}
    foreach ($line in ($text -split "`r?`n")) {
        if ($line -match '^\s*([A-Za-z0-9_]+)\s*=\s*([^;#\s]+)' -and $keepKeys -contains $Matches[1]) { $kept[$Matches[1]] = $Matches[2] }   # no break: the last one wins
    }
    return $kept
}

# the aircraft ini block (this one and any older one) + our probe folder
function Remove-F16Probe {
    if (Remove-Block $dstIni $iniBeginRe $iniEnd -Re) { Write-Host "Removed the GC_PROBE block from $dstIni" }
    $dAc = Join-Path $gcDir 'aircraft'
    if (Test-Path -LiteralPath $dAc) { Remove-Item -LiteralPath $dAc -Recurse -Force; Write-Host "Removed: $dAc" }
    if (Test-Path -LiteralPath $gcProbe) {
        foreach ($f in ($probeFiles + $retiredProbeFiles + 'arg_lab.txt')) { $x = Join-Path $gcProbe $f; if (Test-Path -LiteralPath $x -PathType Leaf) { Remove-Item -LiteralPath $x -Force; Write-Host "Removed: $x" } }
        foreach ($x in (Get-ChildItem -LiteralPath $gcProbe -Filter 'gc_hud_pg_*.lua' -File -ErrorAction SilentlyContinue)) { Remove-Item -LiteralPath $x.FullName -Force; Write-Host "Removed: $($x.FullName)" }   # generated by gc_hud_clone_init.lua in game
        if (-not (Get-ChildItem -LiteralPath $gcProbe -Force)) { Remove-Item -LiteralPath $gcProbe -Force }
    }
}

# the settings panel (install.ps1 -Panel): hook + Scripts\GunCam\panel\ (lua + web)
function Remove-PanelFiles {
    if (Test-Path -LiteralPath $dstPanelHook -PathType Leaf) { Remove-Item -LiteralPath $dstPanelHook -Force; Write-Host "Removed: $dstPanelHook" }
    if (Test-Path -LiteralPath $dstPanelDir) { Remove-Item -LiteralPath $dstPanelDir -Recurse -Force; Write-Host "Removed: $dstPanelDir" }
}

if ($Restore) {
    Remove-F16Probe
    Remove-PanelFiles
    if (Test-Path -LiteralPath $dstShapeDir) { Remove-Item -LiteralPath $dstShapeDir -Recurse -Force; Write-Host "Removed: $dstShapeDir" }   # gopro_visor shadow EDM + the gopro_head cockpit stand-in
    foreach ($f in ($gpLayouts + $gpLayoutsOld)) { $x = Join-Path $dstMonitor $f; if (Test-Path -LiteralPath $x -PathType Leaf) { Remove-Item -LiteralPath $x -Force; Write-Host "Removed: $x" } }
    if ((Test-Path -LiteralPath $dstMonitor) -and -not (Get-ChildItem -LiteralPath $dstMonitor -Force)) { Remove-Item -LiteralPath $dstMonitor -Force }   # only when nothing else is in it
    foreach ($f in $dstHook, $dstDll, $dstIni) { if (Test-Path -LiteralPath $f -PathType Leaf) { Remove-Item -LiteralPath $f -Force; Write-Host "Removed: $f" } }
    $last = if (Test-Path -LiteralPath $bakDir) { Get-ChildItem -LiteralPath $bakDir -Directory | Sort-Object Name | Select-Object -Last 1 } else { $null }
    if ($last) {
        New-Item -ItemType Directory -Force -Path $hooks, $gcDir | Out-Null
        foreach ($p in @(@('GunCam_hook.lua', $hooks), @('dcs_guncam.dll', $gcDir), @('guncam.ini', $gcDir))) {
            $b = Join-Path $last.FullName $p[0]
            if (Test-Path -LiteralPath $b -PathType Leaf) { Copy-Item -LiteralPath $b -Destination $p[1] -Force; Write-Host ("Restored: " + (Join-Path $p[1] $p[0])) }
        }
        Write-Host "Backup used: $($last.FullName)"
        if (Remove-Block $dstIni $panelBegin $panelEnd) { Write-Host "Removed the GC_PANEL block from $dstIni" }   # a backed-up ini may still carry the panel's block
        Remove-Item -LiteralPath $last.FullName -Recurse -Force
    } else { Write-Host 'No backup folder: nothing to put back.' }
    Remove-Item -LiteralPath $manifest -Force -ErrorAction SilentlyContinue
    if ((Test-Path -LiteralPath $bakDir) -and -not (Get-ChildItem -LiteralPath $bakDir -Force)) { Remove-Item -LiteralPath $bakDir -Force }   # nothing left to restore from: no empty shell folder
    if (Test-Path -LiteralPath $probeBak) { Remove-Item -LiteralPath $probeBak -Recurse -Force }   # only guncam.ini copies taken by -Stage2F16/-Stage2F18 (the user's own files are in _guncam_backups); videos and Logs\guncam.log are never touched
    if ((Test-Path -LiteralPath $gcDir) -and -not (Get-ChildItem -LiteralPath $gcDir -Force)) { Remove-Item -LiteralPath $gcDir -Force }
    Write-Host 'DCS Advanced Recording System removed. Your recordings and guncam.log were kept.'
    exit 0
}

$srcHook = Join-Path $PSScriptRoot 'hook\GunCam_hook.lua'
if (-not $Dll) { $Dll = Join-Path $PSScriptRoot 'native\build\Release\dcs_guncam.dll' }
if (-not (Test-Path -LiteralPath $Dll -PathType Leaf)) {
    Write-Host "dcs_guncam.dll not found: $Dll"
    Write-Host 'Put dcs_guncam.dll next to this script (or pass -Dll <file>).'
    exit 1
}
foreach ($f in $srcHook, $srcIni) { if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { Write-Host "Missing: $f"; exit 1 } }
if ($Aircraft) {
    foreach ($f in ($probeFiles + 'arg_lab.txt')) { if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot "probe\$f") -PathType Leaf)) { Write-Host "Missing: probe\$f"; exit 1 } }
}
if ($GoPro) { foreach ($f in $gpLayouts) { if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot "monitor\$f") -PathType Leaf)) { Write-Host "Missing: monitor\$f"; exit 1 } } }
if ($Panel) {   # all panel sources must be there BEFORE anything is changed
    $pm = @()
    if (-not (Test-Path -LiteralPath $srcPanelHook -PathType Leaf)) { $pm += 'panel\hook\GunCamPanel_hook.lua' }
    if (-not (Get-ChildItem -LiteralPath $srcPanelLua -Filter '*.lua' -File -ErrorAction SilentlyContinue)) { $pm += 'panel\lua\*.lua' }
    if (-not (Get-ChildItem -LiteralPath $srcPanelWeb -Recurse -File -ErrorAction SilentlyContinue)) { $pm += 'panel\web\**' }
    if ($pm.Count -gt 0) {
        Write-Host ('-Panel: panel source files missing under ' + $srcPanel + ': ' + ($pm -join ', '))
        Write-Host 'Nothing was installed or changed.'
        exit 1
    }
}

New-Item -ItemType Directory -Force -Path $hooks, $gcDir | Out-Null

$bak  = Join-Path $bakDir (Get-Date -Format 'yyyyMMdd-HHmmss')
$made = $false
$ours = @(if (Test-Path -LiteralPath $manifest) { Get-Content -LiteralPath $manifest })
foreach ($p in @(@($dstHook, $srcHook), @($dstDll, $Dll), @($dstIni, $srcIni))) {
    $h = if (Test-Path -LiteralPath $p[0] -PathType Leaf) { Hash $p[0] } else { $null }
    if ($h -and $h -ne (Hash $p[1]) -and $ours -notcontains $h) {
        if (-not $made) { New-Item -ItemType Directory -Force -Path $bak | Out-Null; $made = $true }
        Copy-Item -LiteralPath $p[0] -Destination (Join-Path $bak (Split-Path -Leaf $p[0])) -Force
    }
}

Copy-Item -LiteralPath $srcHook -Destination $dstHook -Force
Copy-Item -LiteralPath $Dll -Destination $dstDll -Force
$new = @((Hash $dstHook), (Hash $dstDll))
if (-not (Test-Path -LiteralPath $dstIni -PathType Leaf)) { Copy-Item -LiteralPath $srcIni -Destination $dstIni -Force; $new += Hash $dstIni } else { Write-Host 'Kept your existing guncam.ini.' }
if ($Aircraft) {
    $pb = Join-Path $probeBak (Get-Date -Format 'yyyyMMdd-HHmmss')
    New-Item -ItemType Directory -Force -Path $pb, $gcProbe | Out-Null
    $dirFwd = ($gcProbe.Replace('\', '/') + '/')   # the probe scripts carry their own absolute folder (forward slashes)
    foreach ($f in $retiredProbeFiles) { $x = Join-Path $gcProbe $f; if (Test-Path -LiteralPath $x -PathType Leaf) { Remove-Item -LiteralPath $x -Force; Write-Host "Removed (retired probe file): $x" } }
    foreach ($f in $probeFiles) {
        $t = [IO.File]::ReadAllText((Join-Path $PSScriptRoot "probe\$f")).Replace('@GC_DIR@', $dirFwd)
        [IO.File]::WriteAllText((Join-Path $gcProbe $f), $t, (New-Object Text.UTF8Encoding($false)))
    }
    $dstAcDir = Join-Path $gcDir 'aircraft'   # the aircraft tables the hook reads (inject_aircraft = <id> -> aircraft\<id>.ini)
    New-Item -ItemType Directory -Force -Path $dstAcDir | Out-Null
    foreach ($f in (Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'aircraft') -Filter '*.ini' -File)) { Copy-Item -LiteralPath $f.FullName -Destination $dstAcDir -Force }
    $dstArgLab = Join-Path $gcProbe 'arg_lab.txt'
    if (-not (Test-Path -LiteralPath $dstArgLab -PathType Leaf)) { Copy-Item -LiteralPath $srcArgLab -Destination $dstArgLab -Force }   # never overwritten: it is edited by hand between experiments
    $oldTxt = [regex]::Replace([IO.File]::ReadAllText($dstIni), $panelRe, '')   # the panel's block is not ours: never mined for kept values
    if (-not ($oldTxt -match $iniBeginRe)) { Copy-Item -LiteralPath $dstIni -Destination (Join-Path $pb 'guncam.ini') -Force }   # only the pristine text is worth keeping
    $kept = Get-KeptIni $oldTxt   # the user's hand-tuned values, before the old block goes
    $oldAc = if ($oldTxt -match $iniBeginRe) { $Matches[1] } else { '' }
    if ($oldAc -eq 'Probe') { $oldAc = 'F16' }
    if ($oldAc -and $oldAc -ne $ac) {   # another aircraft: its tuning means nothing here, the per-aircraft keys go back to the new defaults
        foreach ($k in $acKeys) { $kept.Remove($k) }
        Write-Host "The installed block was for $oldAc, this one is for ${ac}: the per-aircraft keys (hud_clone_*, hud_fov, hud_elev, hud_shift_y, hud_size_mul, hud_asp, hud_mask_mul, rec_extra, rec_extra_fx, release_seconds) are reset to the $ac defaults. Everything else you tuned is kept."
    }
    $panelTxt = [regex]::Match([IO.File]::ReadAllText($dstIni), $panelRe).Value   # held back, written again AFTER the new GC_PROBE block (a later duplicate key wins: the panel's values stay in force)
    [void](Remove-Block $dstIni $panelBegin $panelEnd)
    [void](Remove-Block $dstIni $iniBeginRe $iniEnd -Re)   # idempotent: drop an older block (any aircraft) first
    $it = [IO.File]::ReadAllText($dstIni)
    $it = [regex]::Replace($it, '(?m)^[ \t]*(rt_crc|rt_crc_secs|rt_watch)[ \t]*=[^\r\n]*(\r?\n|$)', '')   # a stray diagnostics line outside the block would stay in force (the block no longer writes rt_crc): drop it
    $ieol = if ($it.Contains("`r`n")) { "`r`n" } else { "`n" }
    $ini = @($tblIni | ForEach-Object { $_.Replace('@STRIKE@', $(if ($Strike) { '2' } else { '0' })) })   # the block lines come from aircraft\<id>.ini
    if ($Strike) { $kept.Remove('strike_on') }   # the switch beats a kept value
    if ($GoPro) {   # same: the switch beats a kept value (the gp<n>_* poses, gp<n>_crop and gopro_hide are kept: gopro_hide = 1 only on a first install)
        # gopro_head / gopro_visor = 1 only when the stand-in EDM exists (built in build\, or installed earlier); without it they are written 0, never 1 with nothing to show
        $gpHead  = if ((Test-Path -LiteralPath (Join-Path $srcHeadDir $shapeNames[0]) -PathType Leaf) -or (Test-Path -LiteralPath (Join-Path $dstShapeDir $shapeNames[0]) -PathType Leaf)) { 1 } else { 0 }
        $gpVisor = if ($shapeNames.Count -ge 2 -and ((Test-Path -LiteralPath $srcShapeEdm -PathType Leaf) -or (Test-Path -LiteralPath (Join-Path $dstShapeDir $shapeNames[1]) -PathType Leaf))) { 1 } else { 0 }
        $ini += 'gopro_cams = 3', 'gopro_rec = 1', "gopro_head = $gpHead", "gopro_visor = $gpVisor", 'arg_lab = 1', 'gopro_hide = 1'
        foreach ($k in 'gopro_rec', 'gopro_head', 'gopro_visor', 'arg_lab') { $kept.Remove($k) }
    }
    $ini = @($ini | ForEach-Object { if ($_ -match '^\s*([A-Za-z0-9_]+)\s*=' -and $kept.Contains($Matches[1])) { $Matches[1] + ' = ' + $kept[$Matches[1]] } else { $_ } })   # a key the user already has keeps its value
    $have = @($ini | ForEach-Object { if ($_ -match '^\s*([A-Za-z0-9_]+)\s*=') { $Matches[1] } })
    $left = Get-KeptIni $it   # what is left outside the old block
    foreach ($k in $kept.Keys) { if ($have -notcontains $k -and (-not $left.Contains($k) -or $left[$k] -ne $kept[$k])) { $ini += ($k + ' = ' + $kept[$k]) } }   # rt_gamma / post_fx_level have no default here: re-written only when the old block held the effective value
    # One Traditional-Chinese note above each block key (what it does, range, default, when it takes effect). install.ps1 stays ASCII-only: the text is \uXXXX escapes, decoded here;
    # '\n' separates the lines, a '====' line is a group title, an empty line is a blank line. The ini is written below as UTF-8 without BOM (the parsers only look at lines that start with a key).
    $cmU = @{
    'inject' = '\n==== \u6ce8\u5165\u8207\u651d\u5f71\u6a5f(\u4ee5\u4e0b\u5404\u9375\u5b89\u88dd\u8173\u672c\u5beb\u5165\u7684\u503c\u5c31\u662f\u63a8\u85a6\u503c) ====\n\u3010\u8981\u91cd\u958b DCS\u30111 = DCS \u555f\u52d5\u6642,hook \u5728\u8a18\u61b6\u9ad4\u5167\u628a\u6211\u5011\u7684\u651d\u5f71\u6a5f\u8207 HUD \u758a\u5716\u8173\u672c\u63a5\u5230\u6a5f\u578b\u7684\u5ea7\u8259\u521d\u59cb\u5316(\u4e0d\u6539\u4efb\u4f55\u904a\u6232\u6a94\u6848)\u30020 = \u4e0d\u6ce8\u5165\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d 0\u3002'
    'inject_aircraft' = '\u3010\u8981\u91cd\u958b DCS\u3011\u6ce8\u5165\u54ea\u4e00\u578b:F18 = \u539f\u5ee0 F/A-18C;\u5176\u4ed6\u4efb\u4f55\u503c(\u542b\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d F16)= \u539f\u5ee0 F-16C\u3002\u8981\u63db\u6a5f\u578b\u8acb\u91cd\u8dd1\u5b89\u88dd\u8173\u672c\u4e26\u6307\u5b9a\u6a5f\u578b\u65d7\u6a19,\n\u5b83\u6703\u628a\u8a72\u6a5f\u578b\u5c08\u5c6c\u7684\u9375(hud_clone_*\u3001hud_fov\u3001hud_elev\u3001hud_shift_y\u3001hud_size_mul)\u91cd\u8a2d\u6210\u65b0\u6a5f\u578b\u7684\u9810\u8a2d\u503c,\u5176\u4ed6\u4f60\u8abf\u904e\u7684\u503c\u4fdd\u7559\u3002'
    'vt_probe' = '\u3010\u8981\u91cd\u958b DCS\u30111 = \u5728\u69cd\u6a5f\u651d\u5f71\u6a5f\u4e0a\u88dd\u6514\u622a(\u53ea\u6709\u6a21\u7d44\u7248\u672c\u5c0d\u5f97\u4e0a\u624d\u6703\u88dd),\u4e0b\u9762\u5e7e\u500b\u651d\u5f71\u6a5f\u9375\u90fd\u8981\u9760\u5b83\u30020 = \u4e0d\u88dd\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d 0\u3002'
    'force_mode' = '\u3010\u8981\u91cd\u958b DCS\u3011\u5f37\u5236\u69cd\u6a5f\u651d\u5f71\u6a5f\u7684\u6a21\u5f0f\u503c(\u5beb\u9032 gunCamera \u9078\u9805);0 = \u4e0d\u5f37\u5236,\u53ea\u8a18\u9304\u30022 = \u8b93\u651d\u5f71\u6a5f\u756b\u51fa\u756b\u9762,\u5b89\u88dd\u8173\u672c\u5beb 2\u3002\u9700\u8981 vt_probe \u70ba 1\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d 0\u3002'
    'keep_rolling' = '\u3010\u8981\u91cd\u958b DCS\u30111 = \u8b93\u69cd\u6a5f\u651d\u5f71\u6a5f\u6301\u7e8c\u7522\u751f\u65b0\u756b\u9762;0 = \u7d04 5 \u79d2\u5f8c\u756b\u9762\u6703\u51cd\u7d50\u3002\u9700\u8981 vt_probe \u70ba 1\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d 0\u3002'
    'rt_fps' = '\u3010\u8981\u91cd\u958b DCS\u3011keep_rolling \u70ba 1 \u6642,\u651d\u5f71\u6a5f\u6bcf\u79d2\u66f4\u65b0\u5e7e\u5f35\u3002\u53ea\u63a5\u53d7 1..120,\u8d85\u51fa\u5c31\u4e0d\u5beb\u5165(\u7dad\u6301\u5f15\u64ce\u539f\u503c)\u3002\u9810\u8a2d 30\u3002'
    'render_outside' = '\u3010\u8981\u91cd\u958b DCS\u30111 = \u5916\u90e8\u8996\u89d2(F2)\u6642\u4e5f\u7e6a\u88fd\u651d\u5f71\u6a5f\u756b\u9762;0 = \u53ea\u5728\u5ea7\u8259\u5167\u3002\u9700\u8981 vt_probe \u70ba 1\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d 0\u3002'
    'rt_probe' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u8a3a\u65b7:1 = \u5b9a\u6642\u628a rt_names \u6307\u5b9a\u7684 render target \u5b58\u6210 PNG(\u5728 Saved Games/DCS/GunCam/probe)\u4e26\u5beb\u5c3a\u5bf8 log;\u8981\u6bcf\u79d2\u96dc\u6e4a log \u8acb\u53e6\u52a0\u4e00\u884c rt_crc = mfd8(\u9700 diag = 1 \u624d\u6703\u5370)\u30020 = \u4e0d\u5b58\u4efb\u4f55 PNG(\u542b HUD \u9031\u671f\u7684 mfd8_T \u4e09\u5f35)\u3002\u9810\u8a2d 0;\u91cd\u65b0\u5b89\u88dd\u4e00\u5f8b\u91cd\u8a2d\u70ba 0\u3002
(rec_source \u4e0d\u662f screen \u6642,\u9304\u5f71\u6a21\u7d44\u4ecd\u6703\u81ea\u884c\u555f\u52d5\u5fc5\u8981\u7684\u6a5f\u5236,\u4f46\u4e0d\u5b58 PNG \u4e5f\u4e0d\u5beb\u96dc\u6e4a\u3002)'
    'rt_names' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u8a3a\u65b7\u7528:\u8981\u5b58\u6210 PNG \u7684 render target \u540d\u55ae,\u9017\u865f\u5206\u9694(mfd8 = \u69cd\u6a5f\u651d\u5f71\u6a5f\u756b\u9762)\u3002\u9700\u8981 rt_probe \u70ba 1\u3002\u5b89\u88dd\u8173\u672c\u5beb mfd8\u3002'
    'rt_secs' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u6bcf\u9694\u5e7e\u79d2\u5b58\u4e00\u5f35 PNG\u3002\u6700\u77ed 0.2 \u79d2\u3002\u9810\u8a2d 5\u3002'
    'rt_crc' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u6bcf\u9694 rt_crc_secs \u79d2\u5c0d\u9019\u500b render target \u7b97\u4e00\u6b21\u96dc\u6e4a\u4e26\u5beb\u9032 log(\u7528\u4f86\u5224\u65b7\u756b\u9762\u6709\u6c92\u6709\u5728\u66f4\u65b0)\u3002\u7559\u7a7a = \u95dc\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d\u7559\u7a7a\u3002'
    'rt_crc_secs' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u4e0a\u4e00\u500b\u9375\u7684\u9593\u9694\u79d2\u6578,\u6700\u77ed 0.2 \u79d2\u3002\u9810\u8a2d 1\u3002'
    'rec_source' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u9304\u5f71\u756b\u9762\u7684\u4f86\u6e90:screen = \u9304\u87a2\u5e55(\u7528\u4e0a\u9762\u7684 crop_* \u88c1\u5207);\u6216 render target \u540d\u7a31,mfd8 = \u69cd\u6a5f\u651d\u5f71\u6a5f\u756b\u9762(\u542b HUD \u758a\u5716)\u3002\n\u6307\u5b9a\u7684\u76ee\u6a19\u4e0d\u53ef\u7528(\u4f8b\u5982\u5c0f\u65bc 256 \u50cf\u7d20)\u6642,\u81ea\u52d5\u9000\u56de\u9304\u87a2\u5e55\u4e26\u5beb log\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d screen\u3002'
    'probe_autorec' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u8a3a\u65b7:1 = \u9032\u4efb\u52d9\u5f8c\u81ea\u52d5\u9304\u4e00\u652f\u6e2c\u8a66\u5f71\u7247 GUN-PROBE-*.mp4,\u4e0d\u7528\u958b\u706b:\u6709 hud_clone \u6642\u9304\u4efb\u52d9\u6700\u521d\u7d04 40 \u79d2(HUD \u5206\u8eab\u7a97\u53e3,\u4e0a\u9650 90 \u79d2),\u5426\u5247\u4efb\u52d9\u958b\u59cb 20 \u79d2\u5f8c\u9304 10 \u79d2\u30020 = \u4e0d\u81ea\u52d5\u9304,\u53ea\u7531\u6273\u6a5f\u6216\u71b1\u9375(LCtrl+LShift+R)\u958b\u9304\u3002\u9810\u8a2d 0;\u91cd\u65b0\u5b89\u88dd\u4e00\u5f8b\u91cd\u8a2d\u70ba 0\u3002'
    'cam_preview' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u8a3a\u65b7:1 = \u5ea7\u8259\u756b\u9762\u53f3\u4e0b\u89d2\u986f\u793a\u6a58\u6846 + \u651d\u5f71\u6a5f\u756b\u9762\u9810\u89bd(\u9664\u932f\u7528)\u30020 = \u4e0d\u986f\u793a(\u6846\u8207\u756b\u9762\u7167\u5e38\u5efa\u7acb\u4f46\u653e\u5728\u87a2\u5e55\u5916)\u3002\u651d\u5f71\u6a5f\u756b\u9762(mfd8)\u8207 HUD \u5206\u8eab\u7684\u7e6a\u88fd\u3001\u9304\u5f71\u4f86\u6e90\u4e0d\u53d7\u5f71\u97ff\u3002\u82e5\u96b1\u85cf\u5f8c\u9304\u5f71\u8b8a\u9ed1\u6216\u51cd\u7d50,\u6539\u6210 1 \u5373\u53ef\u6062\u5fa9\u3002\u9810\u8a2d 0\u3002'
    'diag' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u8a3a\u65b7:1 = \u5370\u6bcf\u79d2\u4e00\u6b21\u7684\u8a3a\u65b7 log \u884c(rt crc / rec src / rt cadence / rt sizes / vt: update / \u6bcf 5 \u79d2\u7684 gun_cam_start / joy scan \u6309\u9215\u72c0\u614b / \u9031\u671f\u6027 hud: draw)\u30020 = \u53ea\u5370\u4e00\u6b21\u6027\u4e8b\u4ef6(\u555f\u52d5\u3001\u8a2d\u5b9a\u6458\u8981\u3001\u6309\u9215\u7d81\u5b9a\u3001\u88dd\u7f6e\u958b\u555f\u3001rec start / saved\u3001\u4efb\u4f55 failed / error)\u3002\u9810\u8a2d 0;\u91cd\u65b0\u5b89\u88dd\u4e00\u5f8b\u91cd\u8a2d\u70ba 0\u3002'
    'hud_clone' = '\n==== HUD \u758a\u5716(\u9304\u5f71\u756b\u9762\u4e0a\u7684 HUD \u5206\u8eab) ====\n\u3010\u8981\u91cd\u958b DCS\u30111 = \u5efa\u4e00\u4efd\u7c97\u7b46\u756b\u7684 HUD \u5206\u8eab,\u756b\u9032\u69cd\u6a5f\u651d\u5f71\u6a5f\u7684\u756b\u9762(\u4e0d\u5f71\u97ff\u5ea7\u8259\u88e1\u771f\u6b63\u7684 HUD)\u30020 = \u4e0d\u5efa\u3002\u9700\u8981 vt_probe \u8207 inject \u90fd\u70ba 1\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d 0\u3002\n(\u9304\u5f71\u6a21\u7d44\u5728 DCS \u555f\u52d5\u6642\u8b80\u9019\u500b\u9375;\u5ea7\u8259\u8173\u672c\u6bcf\u6b21\u9032\u5ea7\u8259\u4e5f\u6703\u8b80,\u4f46\u53ea\u6539\u5b83\u4e0d\u5920\u3002)'
    'hud_clone_thick' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u7dda\u689d\u7b46\u756b\u7c97\u7d30\u500d\u7387(\u4e58\u5728 HUD \u9801\u9762\u539f\u672c\u7684\u7dda\u689d\u7c97\u7d30\u4e0a)\u3002\u53ef\u7528\u7bc4\u570d 1..40\u3002\n\u6578\u5b57\u8d8a\u5927\u7dda\u8d8a\u7c97;\u592a\u7c97\u6642\u7a7a\u901f/\u9ad8\u5ea6\u6846\u7684\u6846\u7dda\u6703\u84cb\u4f4f\u6846\u5167\u6578\u5b57\u3002\u9810\u8a2d:F/A-18C 14,F-16C 28\u3002'
    'hud_clone_line_thick' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011shader \u7dda\u5bec\u500d\u7387\u3002\u53ef\u7528\u7bc4\u570d 0.5..40\u3002\u5728 F/A-18C \u4e0a\u8abf\u6574\u5b83\u770b\u4e0d\u51fa\u660e\u986f\u5dee\u7570,\u7dda\u7684\u7c97\u7d30\u8acb\u8abf hud_clone_thick\u3002\u9810\u8a2d:F/A-18C 20,F-16C 28\u3002'
    'hud_clone_fuzz' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u7dda\u689d\u8207\u6587\u5b57\u908a\u7de3\u7684\u6a21\u7cca(\u67d4\u908a)\u500d\u7387(\u4e58\u5728 stroke_fuzziness \u8207 shader \u7dda\u7684 fuzziness)\u30021 = \u539f\u6a23;\u8abf\u5927 = \u908a\u7de3\u66f4\u7cca,\u8abf\u5c0f = \u66f4\u92b3\u5229\u3002\u53ef\u7528\u7bc4\u570d 0.2..3\u3002\u9810\u8a2d 1\u3002'
    'hud_clone_text_thick' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u6587\u5b57\u7b46\u756b\u7c97\u7d30\u500d\u7387:\u7528\u8907\u88fd\u51fa\u4f86\u7684\u5b57\u578b,\u7c97\u7d30 = \u539f\u5b57\u578b\u7c97\u7d30 x \u9019\u500b\u503c\u30020 = \u6cbf\u7528\u539f\u5ee0\u7d30\u5b57;\u5176\u9918\u53ef\u7528\u7bc4\u570d 0.5..40\u3002\n\u6578\u5b57\u592a\u5927\u6703\u8b93 0 \u8207 8 \u7684\u5b54\u7cca\u6389\u3002\u5b57\u7684\u9ad8\u5ea6\u4e0d\u53d7\u9019\u500b\u9375\u5f71\u97ff,\u8981\u7e2e\u5c0f\u5b57\u53ea\u80fd\u8abf\u5927 hud_fov\u3002\u9810\u8a2d:F/A-18C 14,F-16C 20\u3002'
    'hud_clone_text_ab' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u53ea\u6709 F-16C \u6709\u7528:1 = \u7a7a\u901f\u5074/\u5de6\u908a\u7684\u8b80\u6578\u7528\u7c97\u5b57,\u9ad8\u5ea6/\u822a\u5411/\u53f3\u908a\u7dad\u6301\u539f\u5ee0\u5b57;0 = \u5168\u90e8\u6587\u5b57\u540c\u7c97\u7d30\u3002F/A-18C \u4e0a\u6703\u88ab\u7a0b\u5f0f\u5f37\u5236\u7576\u6210 0\u3002\u9700\u8981 hud_clone_text_thick \u5927\u65bc 0\u3002\u9810\u8a2d:F/A-18C 0,F-16C 1\u3002'
    'hud_fov' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u651d\u5f71\u6a5f\u8996\u89d2(\u5ea6)\u3002\u53ef\u7528\u7bc4\u570d 5..40\u3002\u8abf\u5927 = \u5916\u666f\u8207 HUD \u758a\u5716\u4e00\u8d77\u7e2e\u5c0f\u3001\u756b\u9762\u88dd\u9032\u66f4\u591a(HUD \u758a\u5716\u5927\u5c0f\u6703\u81ea\u52d5\u8ddf\u8457\u63db\u7b97);\u8abf\u5c0f = \u653e\u5927\u3002\u9810\u8a2d:F/A-18C 17.4,F-16C 20.2\u3002\nF/A-18C \u7684 hud_asp\u3001hud_size_mul\u3001hud_fov\u3001hud_elev \u662f\u4e00\u7d44\u642d\u914d,\u7528\u4f86\u8b93 HUD \u758a\u5716\u8207\u5916\u666f\u6bd4\u4f8b\u5c0d\u5f97\u4e0a;\u6539\u5176\u4e2d\u4e00\u500b\u6642,\u5176\u4ed6\u7684\u53ef\u80fd\u4e5f\u8981\u8ddf\u8457\u8abf\u3002'
    'post_fx' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u8207\u524d\u9762\u7684 post_fx \u540c\u540d,\u4ee5\u6700\u5f8c\u4e00\u884c(\u9019\u4e00\u884c)\u70ba\u6e96\u3002\u6c92\u6709\u5f8c\u88fd\u64f4\u5145\u6a21\u7d44\u7684\u7248\u672c\u6c92\u6709\u4f5c\u7528,1 \u6216 0 \u90fd\u662f\u4e7e\u6de8\u756b\u9762\u3002\u9810\u8a2d 1\u3002'
    'hud_asp' = '\u3010\u8981\u91cd\u958b DCS\u3011HUD \u758a\u5716\u7684\u9ad8 = \u5bec x \u9019\u500b\u503c,\u53ea\u5f71\u97ff\u5782\u76f4\u6bd4\u4f8b\u3002\u5408\u6cd5\u7bc4\u570d\u5927\u65bc 0 \u4e14\u5c0f\u65bc 10,\u8d85\u51fa\u5c31\u4e0d\u5beb\u5165(\u7dad\u6301\u5f15\u64ce\u539f\u503c)\u3002\u9810\u8a2d:F/A-18C 1.37,F-16C 1.2\u3002'
    'hud_shift_y' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011HUD \u758a\u5716\u7684\u5782\u76f4\u5fae\u8abf,\u52a0\u5728\u81ea\u52d5\u7b97\u51fa\u7684\u4f4d\u7f6e\u4e0a\u3002\u55ae\u4f4d\u662f\u534a\u5e45(1.0 = \u756b\u9762\u9ad8\u5ea6\u7684\u4e00\u534a),\u6c92\u6709\u593e\u9650;\u5f80\u54ea\u500b\u65b9\u5411\u79fb\u8acb\u81ea\u884c\u8a66\u8abf\u3002\u9810\u8a2d 0\u3002'
    'hud_elev' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u651d\u5f71\u6a5f\u4ef0\u89d2(\u5ea6),\u76f8\u5c0d\u6a5f\u982d\u57fa\u6e96\u7dda,\u6c92\u6709\u593e\u9650\u3002\u8ca0\u503c\u901a\u5e38\u662f\u93e1\u982d\u5f80\u4e0b\u770b;HUD \u758a\u5716\u4f4d\u7f6e\u6703\u4f9d\u5b83\u81ea\u52d5\u63db\u7b97\u3002\u9810\u8a2d:F/A-18C -3.9,F-16C -6.0\u3002'
    'hud_size_mul' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u53ea\u4e58 HUD \u758a\u5716\u7684\u5927\u5c0f,\u5916\u666f\u4e0d\u8b8a(\u7528\u4f86\u4fee\u6b63 HUD \u8207\u5916\u666f\u7684\u6bd4\u4f8b)\u30021.0 = \u81ea\u52d5\u7b97\u51fa\u7684\u5927\u5c0f\u3002\u53ef\u7528\u7bc4\u570d 0.5..2\u3002\u9810\u8a2d:F/A-18C 0.84,F-16C 1.0\u3002'
    'hud_mask_mul' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u53ea\u6709 F/A-18C \u7528:HUD \u5206\u8eab\u88e1\u539f\u5ee0\u300c\u5207\u6389\u7b26\u865f\u300d\u7684\u906e\u7f69(\u56db\u500b FOV \u5713 + \u5169\u584a\u73bb\u7483\u591a\u908a\u5f62)\u7684\u5927\u5c0f\u500d\u7387\u3002\u539f\u5ee0\u906e\u7f69\u662f\u7d66\u98db\u884c\u54e1\u773c\u775b\u7528\u7684,\u69cd\u6a5f\u6c92\u6709\u773c\u775b:\u6b66\u5668\u6a21\u5f0f\u7684\u822a\u5411\u5e36\u6578\u5b57(\u7d04 +8 \u5ea6)\u3001\u7a7a\u901f/\u9ad8\u5ea6\u6846\u7684\u5916\u4e0a\u89d2\u3001\u03b1 \u7b26\u865f\u5de6\u534a\u3001\u5927\u5713\u5f27\u7684\u5916\u5074\u90fd\u5728\u906e\u7f69\u5916\u800c\u88ab\u5207\u6389\u3002\n1.0 = \u539f\u5ee0\u5927\u5c0f(\u4e0d\u653e\u5927)\u3002\u53ef\u7528\u7bc4\u570d 1..3\u3002\u9810\u8a2d 3\u3002'
    'hud_set_secs' = '\u3010\u8981\u91cd\u958b DCS\u3011HUD \u5206\u8eab\u5faa\u74b0\u7684\u9577\u5ea6(\u79d2),\u53ea\u4f9b probe_autorec \u7684\u9664\u932f\u9304\u5f71\u4f7f\u7528\u3002\u53ef\u7528\u7bc4\u570d 1..60\u3002\u9810\u8a2d 40\u3002'
    'rt_every_frame' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u30111 = \u9032\u4efb\u52d9\u5f8c(\u7b49 rt_every_frame_delay \u79d2)\u628a DCS \u7684\u300c\u5100\u8868\u87a2\u5e55\u6bcf\u5e40\u66f4\u65b0\u300d\u958b\u95dc\u6253\u958b,\u4efb\u52d9\u7d50\u675f\u518d\u9084\u539f\u6210\u4f60\u81ea\u5df1\u7684\u8a2d\u5b9a;\u76ee\u7684\u662f\u8b93\u69cd\u6a5f\u651d\u5f71\u6a5f\u756b\u9762\u4e0d\u518d\u9694\u5e40\u66f4\u65b0(\u5361\u9813)\u3002\n0 = \u4e0d\u52d5\u3002\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d 0;\u5b89\u88dd\u8173\u672c\u5beb 1\u3002'
    'rec_extra' = '\n==== \u591a\u4f86\u6e90\u540c\u6642\u9304\u5f71(F/A-18C \u7684\u4e09\u500b\u5ea7\u8259\u986f\u793a\u5668,\u8207\u958b\u706b\u4ee5\u5916\u7684\u89f8\u767c) ====\n\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u984d\u5916\u9304\u5f71\u4f86\u6e90:\u9017\u865f\u5206\u9694\u7684 render target \u540d\u55ae,\u6bcf\u9805\u5beb\u6210\u300c\u540d\u7a31\u300d\u6216\u300c\u540d\u7a31:\u6a19\u7c64\u300d(\u6a19\u7c64\u7701\u7565\u6642\u7b49\u65bc\u540d\u7a31;\u4e0d\u53ef\u6709\u7a7a\u767d;\u6700\u591a 6 \u9805)\u3002\n\u6bcf\u500b\u4f86\u6e90\u5404\u51fa\u4e00\u652f mp4,\u8207 HUD \u90a3\u652f\u540c\u6642\u958b\u59cb\u3001\u540c\u6642\u7d50\u675f,\u5171\u7528 preroll\u3001fps\u3001size\u3001bitrate;\u6a94\u540d = HUD \u90a3\u652f\u7684\u6a94\u540d\u5728 .mp4 \u524d\u9762\u52a0\u300c-\u6a19\u7c64\u300d,HUD \u90a3\u652f\u7684\u6a94\u540d\u4e0d\u8b8a\u3002\n\u67d0\u4f86\u6e90\u7576\u4e0b\u4e0d\u53ef\u7528(\u4e0d\u5b58\u5728\u3001\u5c0f\u65bc 256 \u50cf\u7d20\u3001\u683c\u5f0f\u4e0d\u652f\u63f4\u3001\u8b80\u56de\u9084\u6c92\u597d)\u6642,\u8a72\u652f\u91cd\u8907\u4e0a\u4e00\u5f35\u756b\u9762(\u5f9e\u672a\u6709\u756b\u9762\u5c31\u662f\u9ed1\u5e40),\u6240\u4ee5\u5404\u652f\u5f71\u7247\u7684\u5e40\u6578\u76f8\u540c;\u67d0\u652f\u7684\u7de8\u78bc\u5668\u958b\u4e0d\u8d77\u4f86\u53ea\u6703\u5beb log \u4e26\u505c\u7528\u90a3\u4e00\u652f,HUD \u90a3\u652f\u7167\u5e38\u3002\n\u7528\u7684\u662f\u5f15\u64ce render target \u6a5f\u5236(\u8207 rec_source \u8a2d\u6210 mfd8 \u76f8\u540c,\u4e0d\u9700\u53e6\u5916\u8a2d\u5b9a)\u3002F/A-18C \u7684\u4e09\u500b\u986f\u793a\u5668:LMDI_Bake = \u5de6 DDI,RMDI_Bake = \u53f3 DDI,AMPCD_Bake = \u4e2d\u592e\u3002\n\u6c92\u6709\u9019\u500b\u9375\u3001\u7559\u7a7a\u6216\u5beb none = \u4e0d\u9304\u984d\u5916\u4f86\u6e90,\u884c\u70ba\u8207\u6c92\u6709\u9019\u500b\u529f\u80fd\u6642\u5b8c\u5168\u4e00\u6a23(\u7a0b\u5f0f\u5167\u5efa\u9810\u8a2d)\u3002\u91cd\u65b0\u57f7\u884c\u5b89\u88dd\u8173\u672c(F/A-18C \u6a21\u5f0f)\u6642\u8981\u4fdd\u6301\u95dc\u9589\u8acb\u5beb none:\u7a7a\u767d\u7684\u884c\u4e0d\u6703\u88ab\u4fdd\u7559\u3002\u8a72\u6a21\u5f0f\u5beb\u5165 LMDI_Bake:LDDI,RMDI_Bake:RDDI,AMPCD_Bake:AMPCD\u3002'
    'rec_extra_fx' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u30111 = \u984d\u5916\u4f86\u6e90\u4e5f\u5957\u7528\u9078\u7528\u7684\u5f8c\u88fd\u64f4\u5145\u6548\u679c;\u6c92\u6709\u64f4\u5145\u6a21\u7d44\u7684\u7248\u672c\u6c92\u6709\u4f5c\u7528,1 \u6216 0 \u90fd\u662f\u4e7e\u6de8\u756b\u9762\u3002\u9810\u8a2d 0\u3002'
    'release_seconds' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u5927\u65bc 0 = \u639b\u67b6(Stations)\u4e0a\u7684\u639b\u8f09\u7e3d\u6578\u6e1b\u5c11\u6642(\u767c\u5c04\u98db\u5f48\u3001\u6295\u5f48\u3001\u62cb\u6cb9\u7bb1),\u81ea\u52d5\u958b\u59cb\u9304\u5f71(\u542b\u9810\u9304)\u6216\u628a\u9032\u884c\u4e2d\u7684\u9304\u5f71\u5ef6\u9577\u5230\u9019\u9ebc\u591a\u79d2,\u4e0d\u8ad6\u6709\u6c92\u6709\u677f\u6a5f\u7d81\u5b9a;\u53ea\u770b\u639b\u67b6,\u4e0d\u770b\u6a5f\u7832\u5f48\u6578\u3002\n0 = \u95dc\u9589(\u53ea\u6709\u677f\u6a5f\u8207\u71b1\u9375\u6703\u958b\u9304)\u3002\u55ae\u4f4d\u79d2\u3002\u9810\u8a2d 0;\u5b89\u88dd\u8173\u672c\u7684 F/A-18C \u6a21\u5f0f\u5beb 45\u3002'
    'aircraft_only' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u30111 = \u53ea\u6709\u73a9\u5bb6\u958b\u7684\u662f inject_aircraft \u6307\u5b9a\u7684\u6a5f\u578b(F/A-18C)\u624d\u6703\u81ea\u52d5\u9304\u5f71;\u63db\u6210\u5176\u4ed6\u6a5f\u578b\u6642,\u6273\u6a5f\u3001\u639b\u8f09\u6295\u653e\u3001\u624b\u52d5\u71b1\u9375\u90fd\u4e0d\u52d5\u4f5c\u3002\n0 = \u4efb\u4f55\u6a5f\u578b\u90fd\u7167\u5e38\u958b\u9304,\u4f46 HUD \u5206\u8eab\u8207\u4e09\u500b\u986f\u793a\u5668\u7684\u756b\u9762\u53ea\u5728 F/A-18C \u6709,\u5176\u4ed6\u6a5f\u578b\u9304\u5230\u7684\u6703\u662f\u88c1\u5207\u904e\u7684\u756b\u9762\u6216\u9ed1\u756b\u9762\u3002\u9810\u8a2d 0;\u5b89\u88dd\u8173\u672c\u7684 F/A-18C \u6a21\u5f0f\u5beb 1\u3002'
    'cam_probe' = '\n==== Strike Camera \u63a2\u91dd(\u5be6\u9a57\u7528:\u6a5f\u8179\u671d\u4e0b\u7684\u7b2c\u4e8c\u53f0\u651d\u5f71\u6a5f,\u756b\u9032 mfd9) ====\n\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u30111 = \u63a2\u91dd\u958b\u555f:\u8a3b\u518a\u7b2c\u4e8c\u53f0\u651d\u5f71\u6a5f(\u6a5f\u8179\u4e0b\u65b9 1.5 \u516c\u5c3a\u3001\u5411\u4e0b 45 \u5ea6\u3001\u6e32\u67d3\u9032 mfd9),\u4efb\u52d9\u958b\u59cb\u6642\u555f\u52d5\u9304\u5f71\u6a21\u7d44\u5167\u5efa\u7684\u63a2\u91dd\u6642\u7a0b;\u639b\u67b6\u639b\u8f09\u6578\u6e1b\u5c11\u6642(release_seconds \u8981\u5927\u65bc 0)\u518d\u6b66\u88dd strike \u76f8\u6a5f strike_seconds \u79d2\u3002\u820a\u7248 dll \u6c92\u6709\u9019\u4e9b\u51fd\u5f0f\u6642\u53ea\u5beb log \u4e26\u7565\u904e\u30020 \u6216\u6c92\u6709\u9019\u500b\u9375 = \u5b8c\u5168\u4e0d\u52d5\u4f5c\u3002\u9810\u8a2d 0\u3002'
    'strike_seconds' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011cam_probe = 1 \u6642,\u6bcf\u6b21\u639b\u67b6\u639b\u8f09\u6578\u6e1b\u5c11\u5f8c strike \u76f8\u6a5f\u6b66\u88dd\u7684\u79d2\u6578;\u9700\u8981 release_seconds \u5927\u65bc 0\u3002\u55ae\u4f4d\u79d2\u3002\u9810\u8a2d 45\u3002'
    'strike_on' = '\n==== \u5916\u90e8\u651d\u5f71\u6a5f EXT1 / EXT2(\u6b66\u5668\u767c\u5c04\u6642\u5f9e\u6a5f\u5916\u62cd\u651d,\u5404\u5b58\u4e00\u652f <HUD \u6a94\u540d>-EXT1.mp4 / -EXT2.mp4) ====\n\u3010\u8981\u91cd\u958b DCS\u30110 = \u95dc\u9589;1 = \u53ea\u6709 EXT1(mfd9);2 = EXT1 + EXT2(mfd10,\u4e0d\u4e00\u5b9a\u5b58\u5728:\u4e0d\u5b58\u5728\u6642\u53ea\u9304 EXT1 \u4e26\u5beb log)\u3002\u639b\u67b6\u639b\u8f09\u6578\u6e1b\u5c11\u6642(release_seconds \u8981\u5927\u65bc 0)\u555f\u52d5\u5916\u90e8\u651d\u5f71\u6a5f strike_seconds \u79d2\u4e26\u9304\u5f71,\u6c92\u6709\u9810\u9304,\u6a94\u6848\u5f9e\u767c\u5c04\u90a3\u4e00\u523b\u958b\u59cb,\u539f\u59cb\u8272\u5f69;\u53ea\u958b\u706b\u6c92\u6709\u9019\u4e9b\u6a94\u6848\u3002\ncam_probe = 1 \u6642\u4ee5\u63a2\u91dd\u70ba\u6e96,\u672c\u529f\u80fd\u4e0d\u8a3b\u518a\u3002\u5b89\u88dd\u8173\u672c\u52a0 -Strike \u624d\u5beb 2,\u5426\u5247\u7b2c\u4e00\u6b21\u5b89\u88dd\u5beb 0,\u91cd\u88dd\u4fdd\u7559\u4f60\u7684\u503c\u3002\u9810\u8a2d 0\u3002'
    'ext1_pos' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011EXT1 \u4f4d\u7f6e,\u6a5f\u9ad4\u5ea7\u6a19\u3001\u516c\u5c3a\u3001\u5f9e\u6a21\u578b\u539f\u9ede\u7b97\u8d77:x \u5411\u524d\u3001y \u5411\u4e0a\u3001z \u5411\u53f3,\u5beb\u6210 x,y,z(\u9017\u865f\u524d\u5f8c\u4e0d\u53ef\u6709\u7a7a\u767d)\u3002\u9810\u8a2d -1.5,-1.6,0(\u4f30\u8a08\u503c,\u672a\u5be6\u6e2c)\u3002'
    'ext1_rot' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011EXT1 \u65b9\u5411(\u5ea6),\u5beb\u6210 yaw,pitch,roll(\u4e0d\u53ef\u6709\u7a7a\u767d),\u4f9d\u5e8f\u5957\u7528:yaw \u6b63 = \u5f80\u53f3\u7ffc\u8f49,pitch \u6b63 = \u62ac\u982d,roll \u6b63 = \u53f3\u7ffc\u4e0b\u6c89\u3002\u9810\u8a2d 180,-35,0(\u671d\u5f8c\u3001\u5411\u4e0b 35 \u5ea6\u770b\u8457\u843d\u9ede)\u3002'
    'ext1_fov' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011EXT1 \u8996\u89d2(\u5ea6,\u6c34\u5e73),\u53ef\u7528\u7bc4\u570d 10..140\u3002\u9810\u8a2d 70\u3002'
    'ext1_rec' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u30111 = \u6b66\u5668\u767c\u5c04\u6642\u9304 EXT1;0 = \u4e0d\u9304(\u767c\u5c04\u6642\u4e0d\u7522\u751f\u9019\u652f\u6a94\u6848,\u4e5f\u4e0d\u70ba\u4e86\u9304\u5f71\u555f\u52d5\u9019\u53f0\u651d\u5f71\u6a5f;\u8a2d\u5b9a\u9762\u677f\u7684\u5373\u6642\u9810\u89bd\u4e0d\u53d7\u5f71\u97ff)\u3002\u9810\u8a2d 1\u3002'
    'ext2_pos' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011EXT2 \u4f4d\u7f6e,\u6a5f\u9ad4\u5ea7\u6a19\u3001\u516c\u5c3a\u3001\u5f9e\u6a21\u578b\u539f\u9ede\u7b97\u8d77:x \u5411\u524d\u3001y \u5411\u4e0a\u3001z \u5411\u53f3,\u5beb\u6210 x,y,z(\u9017\u865f\u524d\u5f8c\u4e0d\u53ef\u6709\u7a7a\u767d)\u3002\u9810\u8a2d 1.5,-1.6,0(\u4f30\u8a08\u503c,\u672a\u5be6\u6e2c)\u3002'
    'ext2_rot' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011EXT2 \u65b9\u5411(\u5ea6),\u5beb\u6210 yaw,pitch,roll(\u4e0d\u53ef\u6709\u7a7a\u767d),\u4f9d\u5e8f\u5957\u7528:yaw \u6b63 = \u5f80\u53f3\u7ffc\u8f49,pitch \u6b63 = \u62ac\u982d,roll \u6b63 = \u53f3\u7ffc\u4e0b\u6c89\u3002\u9810\u8a2d 0,-25,0(\u671d\u524d\u3001\u5411\u4e0b 25 \u5ea6)\u3002'
    'ext2_fov' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011EXT2 \u8996\u89d2(\u5ea6,\u6c34\u5e73),\u53ef\u7528\u7bc4\u570d 10..140\u3002\u9810\u8a2d 70\u3002'
    'ext2_rec' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u30111 = \u6b66\u5668\u767c\u5c04\u6642\u9304 EXT2;0 = \u4e0d\u9304(\u767c\u5c04\u6642\u4e0d\u7522\u751f\u9019\u652f\u6a94\u6848,\u4e5f\u4e0d\u70ba\u4e86\u9304\u5f71\u555f\u52d5\u9019\u53f0\u651d\u5f71\u6a5f;\u8a2d\u5b9a\u9762\u677f\u7684\u5373\u6642\u9810\u89bd\u4e0d\u53d7\u5f71\u97ff)\u3002\u9810\u8a2d 1\u3002'
    'gopro_rec' = '\u3010\u4e0b\u6b21\u9304\u5f71\u751f\u6548\u30111 = \u6bcf\u6b21\u9304\u5f71\u53e6\u5916\u8f38\u51fa GoPro \u5404\u683c\u7684\u5f71\u7247(HUD \u90a3\u652f\u6a94\u540d\u52a0 -GP1 / -GP2 / -GP3.mp4,\u6578\u91cf\u7531 gopro_cams \u6c7a\u5b9a);\u4f86\u6e90 = \u5f15\u64ce\u7684 screenColorBuffer(Advanced Recording System GoPro \u87a2\u5e55\u7248\u9762\u7684\u6574\u500b\u756b\u9762),\u5404\u683c\u7528 gp1_crop..gp3_crop \u88c1\u51fa,\u5beb\u6210 x0,y0,x1,y1(0..1,\u5de6\u4e0a\u70ba\u539f\u9ede,\u4e0d\u53ef\u6709\u7a7a\u767d),\u9810\u8a2d\u503c\u5c31\u662f\u9762\u677f\u9810\u89bd\u7684\u4e09\u500b\u77e9\u5f62\u3002\u5f71\u7247\u5c3a\u5bf8 = \u88c1\u5207\u5340\u7684\u5be6\u969b\u50cf\u7d20(\u4e0d\u7e2e\u5c0f,\u9664\u975e\u8a2d\u4e86 gopro_max_height),\u8207 HUD \u90a3\u652f\u5171\u7528 preroll(\u9577\u5ea6 = \u79d2\u6578 x \u81ea\u5df1\u7684\u5e40\u7387);\u5e40\u7387\u7531 gopro_fps\u3001\u4f4d\u5143\u7387\u7531 gopro_bitrate \u7ba1,\u4e0d\u4f7f\u7528\u4e0a\u9762\u7684 fps / bitrate \u9019\u5169\u500b\u9375(\u8ddf\u904a\u6232\u7684 FPS \u6548\u80fd\u7121\u95dc)\u3002\u6539\u6a94\u5f8c\u4e0b\u4e00\u6b21\u9304\u5f71\u958b\u59cb\u5c31\u7528\u65b0\u503c(\u9304\u5f71\u9032\u884c\u4e2d\u4e0d\u5957\u7528)\u3002\u8981\u5728 DCS \u9078\u7528 Advanced Recording System GoPro \u87a2\u5e55\u7248\u9762\u624d\u6709\u756b\u9762\u3002\u9810\u8a2d 0\u3002'
    'gopro_bitrate' = '\u3010\u4e0b\u6b21\u9304\u5f71\u751f\u6548\u3011\u53ea\u7ba1 GoPro \u90a3\u5e7e\u652f\u5f71\u7247(-GP1 / -GP2 / -GP3.mp4)\u7684\u4f4d\u5143\u7387,\u55ae\u4f4d Mbps(1..80);0 \u6216\u6c92\u5beb = \u81ea\u52d5:\u4f9d\u8f38\u51fa\u50cf\u7d20\u6578\u7e2e\u653e(960x540 \u7d04 8\u30011280x720 \u7d04 12\u30011920x1080 \u7d04 20\u30012560x1440 \u7d04 36\u30013840x2160 80;\u4e0a\u9650 80),\u8d85\u51fa\u7bc4\u570d\u4e5f\u9000\u56de\u81ea\u52d5\u4e26\u5beb\u4e00\u884c log\u3002\u4e0d\u5f71\u97ff HUD / DDI / AMPCD / EXT \u90a3\u5e7e\u652f(\u5b83\u5011\u7528\u4e0a\u9762\u7684 bitrate)\u3002\u6539\u6a94\u5f8c\u4e0b\u4e00\u6b21\u9304\u5f71\u958b\u59cb\u5c31\u7528\u65b0\u503c\u3002\u9700\u8981 gopro_rec = 1\u3002\u9810\u8a2d 0\u3002'
    'gopro_max_height' = '\u3010\u4e0b\u6b21\u9304\u5f71\u751f\u6548\u3011GoPro \u5f71\u7247\u7684\u8f38\u51fa\u9ad8\u5ea6\u4e0a\u9650(\u50cf\u7d20,240..2160,\u53d6\u5076\u6578):\u88c1\u5207\u5340\u6bd4\u9019\u500b\u9ad8\u5c31\u7b49\u6bd4\u4f8b\u7e2e\u5c0f,\u4e0d\u6703\u653e\u5927;0 = \u4e0d\u9650\u5236,\u5f71\u7247\u5927\u5c0f = \u88c1\u5207\u5340\u7684\u5be6\u969b\u50cf\u7d20,\u4e5f\u5c31\u662f\u8ddf\u4f86\u6e90\u87a2\u5e55\u540c\u89e3\u6790\u5ea6(\u9810\u8a2d);\u8d85\u51fa\u7bc4\u570d\u9000\u56de 0\u3002\u6539\u6a94\u5f8c\u4e0b\u4e00\u6b21\u9304\u5f71\u958b\u59cb\u5c31\u7528\u65b0\u503c\u3002\u9700\u8981 gopro_rec = 1\u3002\u9810\u8a2d 0\u3002'
    'gopro_fps' = '\u3010\u4e0b\u6b21\u9304\u5f71\u751f\u6548\u3011GoPro \u5f71\u7247\u81ea\u5df1\u7684\u5e40\u7387:15 / 24 / 30 / 60(24 = \u525a 24p \u7528;\u5176\u4ed6\u503c\u9000\u56de 30 \u4e26\u5beb\u4e00\u884c log)\u3002\u8207 HUD / DDI / AMPCD / EXT \u7684 fps / high_fps \u5404\u81ea\u7368\u7acb,\u90a3\u5e7e\u652f\u7684\u5e40\u7387\u8207\u5e40\u6578\u4e0d\u53d7\u5f71\u97ff\u3002\u6539\u6a94\u5f8c\u4e0b\u4e00\u6b21\u9304\u5f71\u958b\u59cb\u5c31\u7528\u65b0\u503c(\u9304\u5f71\u9032\u884c\u4e2d\u4e0d\u5957\u7528)\u3002\u9700\u8981 gopro_rec = 1\u3002\u9810\u8a2d 30\u3002'
    'gopro_hide' = '\u3010\u4e0b\u6b21\u9304\u5f71\u751f\u6548\u30111 = \u4e09\u500b GoPro \u683c(\u7248\u9762\u7b2c 2..4 \u683c)\u4e0d\u986f\u793a\u5728\u87a2\u5e55\u4e0a,\u4f46\u7167\u5e38\u6e32\u67d3\u3001\u7167\u5e38\u9304\u5f71(\u9304\u5f71\u6a21\u7d44\u6539\u5f9e\u81ea\u5df1\u7684\u8cbc\u5716\u53d6\u756b\u9762,\u6240\u4ee5\u4e3b\u8996\u89d2\u53ef\u4ee5\u4f54\u6eff\u87a2\u5e55);0 = \u5168\u90e8\u7167\u820a\u986f\u793a\u5728\u87a2\u5e55\u4e0a,\u9304\u5f71\u5f9e\u87a2\u5e55\u88c1\u5207\u3002\u4efb\u52d9\u958b\u59cb\u8207\u6bcf\u6b21\u65b0\u9304\u5f71\u958b\u59cb\u524d\u8b80\u53d6;arg_lab \u7684 gphide 0|1 \u6307\u4ee4\u53ef\u4ee5\u7acb\u523b\u5207\u63db(\u4e0d\u5beb\u6a94)\u3002\u85cf\u683c\u5b50\u6c92\u6709\u6210\u529f\u6642(log \u6709 gphide: decision: NOT applied \u8207\u4e00\u4efd\u5831\u544a)\u756b\u9762\u7dad\u6301\u539f\u72c0\u3001\u9304\u5f71\u4ecd\u5f9e\u87a2\u5e55\u88c1\u5207\u3002\u96b1\u85cf\u7684\u683c\u5b50\u4ecd\u6703\u6e32\u67d3,GPU \u8ca0\u64d4\u4e0d\u6703\u6e1b\u5c11\u3002\u9700\u8981 gopro_cams >= 1 \u4e26\u9078\u7528 Advanced Recording System GoPro \u7248\u9762\u3002\u9810\u8a2d 1\u3002'
    'gopro_cams' = '\n==== \u5ea7\u8259 GoPro \u4e09\u6a5f\u4f4d(F/A-18C;\u5b89\u88dd\u8173\u672c\u52a0 -GoPro \u624d\u5beb 3,\u4e26\u540c\u6642\u88dd\u597d Advanced Recording System GoPro \u87a2\u5e55\u7248\u9762) ====\n\u3010\u4e0b\u6b21\u9304\u5f71\u751f\u6548\u30110 = \u95dc\u9589;1..3 = \u53ea\u9304 GoPro 1..N(\u9762\u677f\u53ef\u8abf);\u4efb\u52d9\u958b\u59cb\u6642\u628a gp1_*..gp3_* \u7684\u4f4d\u7f6e\u3001\u65b9\u5411\u3001\u8996\u89d2\u9001\u7d66\u9304\u5f71\u6a21\u7d44,\u8986\u5beb Advanced Recording System GoPro \u87a2\u5e55\u7248\u9762\u7b2c 2..4 \u683c\u7684\u93e1\u982d(\u8981\u5728 DCS \u7684\u7cfb\u7d71\u9078\u9805\u9078\u7528\u8a72\u7248\u9762)\u3002\n\u4f4d\u7f6e:\u6a5f\u9ad4\u5ea7\u6a19\u3001\u516c\u5c3a\u3001\u539f\u9ede = \u98db\u884c\u54e1\u9810\u8a2d\u773c\u9ede(x \u5411\u524d\u3001y \u5411\u4e0a\u3001z \u5411\u53f3,\u593e\u9650 \u00b11.5),\u5beb\u6210 x,y,z;\u65b9\u5411 yaw,pitch,roll(\u5ea6);fov = \u6c34\u5e73\u8996\u89d2 10..140;\u9017\u865f\u524d\u5f8c\u4e0d\u53ef\u6709\u7a7a\u767d\u3002\u9810\u8a2d\u503c\u898b guncam.ini \u7bc4\u672c\u3002\u9810\u8a2d 0\u3002'
    'rt_every_frame_delay' = '\u3010\u91cd\u9032\u4efb\u52d9\u751f\u6548\u3011\u4e0a\u4e00\u500b\u9375\u8981\u5728\u4efb\u52d9\u958b\u59cb\u5f8c\u7b49\u5e7e\u79d2\u624d\u6253\u958b\u3002\u9810\u8a2d 20\u3002'
    }
    $ini = @($ini | ForEach-Object {
        if ($_ -match '^\s*([A-Za-z0-9_]+)\s*=' -and $cmU.Contains($Matches[1])) {
            foreach ($cl in ([regex]::Unescape($cmU[$Matches[1]]) -split "`n")) { if ($cl -eq '') { '' } else { '; ' + $cl } }
        }
        $_
    })
    $ini = (@($iniBegin) + $ini + @($iniEnd)) -join $ieol
    if ($panelTxt -and $panelTxt -notmatch '^\r?\n') { $panelTxt = $ieol + $panelTxt }
    [IO.File]::WriteAllText($dstIni, $it + $ieol + $ini + $panelTxt, (New-Object Text.UTF8Encoding($false)))
    $acName = if ($tbl.ContainsKey('label')) { $tbl['label'] } else { $Aircraft }
    $new += Hash $dstIni   # the ini now carries the block: it is ours, never backed up as a user file
} else {
    # flag absent: take an earlier aircraft block and the probe folder away again
    Remove-F16Probe
    if ((Hash $dstIni) -eq (Hash $srcIni)) { $new += Hash $dstIni }
}
if ($Panel) {   # sources were checked above
    if (Test-Path -LiteralPath $dstPanelDir) { Remove-Item -LiteralPath $dstPanelDir -Recurse -Force }   # ours: no stale files of an older panel stay
    $pl = Join-Path $dstPanelDir 'lua'
    $pw = Join-Path $dstPanelDir 'web'
    New-Item -ItemType Directory -Force -Path $pl, $pw | Out-Null
    Copy-Item -LiteralPath $srcPanelHook -Destination $dstPanelHook -Force
    foreach ($f in (Get-ChildItem -LiteralPath $srcPanelLua -Filter '*.lua' -File)) { Copy-Item -LiteralPath $f.FullName -Destination $pl -Force }
    $wroot = (Resolve-Path -LiteralPath $srcPanelWeb).Path.TrimEnd('\')
    foreach ($f in (Get-ChildItem -LiteralPath $srcPanelWeb -Recurse -File)) {
        $to = Join-Path $pw $f.FullName.Substring($wroot.Length).TrimStart('\')
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
        Copy-Item -LiteralPath $f.FullName -Destination $to -Force
    }
    Write-Host "Panel installed: $dstPanelHook and $dstPanelDir"
}
if ($GoPro) {   # layouts are checked above; the cockpit stand-in is optional (a warning)
    New-Item -ItemType Directory -Force -Path $dstMonitor | Out-Null
    foreach ($f in $gpLayoutsOld) { $x = Join-Path $dstMonitor $f; if (Test-Path -LiteralPath $x -PathType Leaf) { Remove-Item -LiteralPath $x -Force; Write-Host "Removed the old layout name: $x" } }
    foreach ($f in $gpLayouts) { Copy-Item -LiteralPath (Join-Path $PSScriptRoot "monitor\$f") -Destination $dstMonitor -Force }
    Write-Host "GoPro monitor layouts installed: $dstMonitor (pick one in DCS Options > System > Monitors: 'Advanced Recording System GoPro (full size)' = 3 GoPro views, needs gphide to hide the GoPro cells (ini gopro_hide = 1); 'Advanced Recording System GoPro x1 (full size)' / 'Advanced Recording System GoPro x2 (full size)' = the same with 1 / 2 GoPro views; restart DCS afterwards. The layout is a global DCS screen setting: when you stop using GoPro, set it back to your normal layout.)"
    if (Test-Path -LiteralPath (Join-Path $srcHeadDir $shapeNames[0]) -PathType Leaf) {
        New-Item -ItemType Directory -Force -Path $dstShapeDir | Out-Null
        foreach ($f in (Get-ChildItem -LiteralPath $srcHeadDir -File | Where-Object { $_.Name -ieq $shapeNames[0] -or $_.Name -match '\.edm\.(ilv|lua)$' })) { Copy-Item -LiteralPath $f.FullName -Destination $dstShapeDir -Force }
        Write-Host "Cockpit stand-in (pilot head) installed: $dstShapeDir"
    } elseif ($gpHead -eq 0) { Write-Host "WARNING: $srcHeadDir\$($shapeNames[0]) not found: gopro_head = 0 was written (the GoPro views show no pilot head; everything else was installed). To get the head: python -I probe\make_head_shadow.py <your Cockpit_F-18C.EDM>, then run Install again with -GoPro." }
}
if (-not $srcShapeEdm) { } elseif (Test-Path -LiteralPath $srcShapeEdm -PathType Leaf) {   # gopro_visor shadow (only used when guncam.ini says gopro_visor = 1)
    New-Item -ItemType Directory -Force -Path $dstShapeDir | Out-Null
    Copy-Item -LiteralPath $srcShapeEdm -Destination $dstShapeDir -Force
    Write-Host "Visor shadow EDM installed: $dstShapeDir"
} elseif ($GoPro) { Write-Host 'Visor shadow file was not built: gopro_visor stays 0 (only needed for -GoPro). To build it: python -I probe\make_visor_blank.py <your pilot_F18_visor_sprt.edm>, then run Install again with -GoPro.' }
New-Item -ItemType Directory -Force -Path $bakDir | Out-Null
Set-Content -LiteralPath $manifest -Value (@($ours) + $new | Select-Object -Unique) -Encoding ASCII

if ($Aircraft) {   # what the player sees after Install.cmd
    Write-Host "DCS Advanced Recording System v0.1 installed for $acName."
    if ($Strike) { Write-Host '  External cameras: strike_on = 2 (EXT1 + EXT2); a weapon release also records <name>-EXT1.mp4 / -EXT2.mp4.' }
    Write-Host "  Hook:     $dstHook"
    Write-Host "  Module:   $dstDll"
    Write-Host "  Settings: $dstIni"
    if ($made) { Write-Host "  Your previous files were backed up to: $bak" }
    Write-Host 'Start DCS to use it. Videos: Saved Games\DCS\GunCam\<date>\   Log: Saved Games\DCS\Logs\guncam.log'
    Write-Host 'To remove it: double-click Uninstall.cmd.'
    exit 0
}

Write-Host "Installed: $dstHook"
Write-Host "Installed: $dstDll"
Write-Host "Settings:  $dstIni"
if ($made) { Write-Host "  previous files backed up to: $bak" }
Write-Host 'Test: start a mission, fire the cannon; videos appear in Saved Games\DCS\GunCam\<date>\. Log: Saved Games\DCS\Logs\guncam.log'
Write-Host ('Undo:  & "' + $PSCommandPath + '" -Restore')
exit 0
