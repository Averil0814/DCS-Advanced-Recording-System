-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam external camera EXT2 (ini strike_on >= 2; gc_inject.lua appends it after EXT1): a gun camera indicator, render_target = 10 (texture "mfd10", material "render_target_11"); mfd10 may not exist, the dll then records EXT1 only.
-- dcs_guncam.dll tells it apart by gc_role = "EXT2": gun_cam_start is held back until a weapon release / strike_view, and the live pose (set_cam) is written into the camera struct after every Tcam call.
-- The LOCAL pose below carries the camera's real body-frame position (x forward, y up, z right, metres) ON PURPOSE: the engine draws the own-aircraft model from the indicator's Lua local pose. The dll reads gc_local_x/y/z from this Lua state at registration, undoes it to get the aircraft matrix back and then applies the set_cam pose (guncam_campr.cpp).
-- Position source: probe\gc_ext2_pos.txt (one line `x y z`, written by the hook from guncam.ini ext2_pos); missing / bad -> the default below, which MUST equal DEFAULTS ext2_pos in GunCam_hook.lua.
dofile(LockOn_Options.common_script_path .. "devices_defs.lua")
dofile(LockOn_Options.common_script_path .. "ViewportHandling.lua")
if log and log.write then log.write("GC_PROBE", log.INFO, "gc_cam_e2.lua loaded (external camera EXT2, render_target 10, gc_role EXT2): the engine created the indicator") end
gc_role = "EXT2"
render_target = 10
-- the gun-sight overlay would paint indicator #gun_sight_index (default 0) into the picture; -1 = no overlay = no HUD symbology
gun_sight_index = -1
-- cockpit Lua: no pcall / setmetatable / coroutine; every line must run without error
gc_local_x, gc_local_y, gc_local_z = 1.5, -1.6, 0.0
local gc_src = "default"
local gc_f = io and io.open and io.open("@GC_DIR@gc_ext2_pos.txt", "r")
if gc_f then
    -- the cockpit sandbox has no io.read("*n") (error: not supported): read everything, parse by hand
    local gc_txt = gc_f:read("*a")
    gc_f:close()
    local sa, sb, sc = string.match(gc_txt or "", "^%s*(%S+)%s+(%S+)%s+(%S+)")
    local a, b, c = tonumber(sa), tonumber(sb), tonumber(sc)
    if type(a) == "number" and type(b) == "number" and type(c) == "number" and math.abs(a) <= 100 and math.abs(b) <= 100 and math.abs(c) <= 100 then
        gc_local_x, gc_local_y, gc_local_z = a, b, c
        gc_src = "file"
    end
end
if log and log.write then log.write("GC_PROBE", log.INFO, "gc_cam_e2.lua local pose from " .. gc_src .. ": " .. gc_local_x .. " " .. gc_local_y .. " " .. gc_local_z) end
GC_CAM_POS  = {gc_local_x, gc_local_y, gc_local_z}
GC_CAM_ELEV = nil
GC_CAM_FOV  = nil
GC_PAGE = "@GC_DIR@gc_cam_e2_page.lua"
GC_LEFT = false
dofile("@GC_DIR@gc_cam_common.lua")
