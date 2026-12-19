-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam HUD camera: a gun camera indicator, render_target = 8 (texture "mfd8", material "render_target_9"), a number no stock indicator uses.
dofile(LockOn_Options.common_script_path .. "devices_defs.lua")
dofile(LockOn_Options.common_script_path .. "ViewportHandling.lua")
if log and log.write then log.write("GC_PROBE", log.INFO, "gc_cam_b.lua loaded (candidate B, orange, render_target 8): the engine created the ccGunCamera indicator") end
render_target = 8
-- ini hud_clone = 1: the camera's built-in gun-sight overlay draws the indicator of index gun_sight_index into this render target. gc_inject.lua appended the thick-stroke HUD clone
-- and wrote its list position + the alignment numbers to gc_hud_index.lua (-1 / the shipped file = no clone: leave every field at the engine's defaults).
-- Alignment: the overlay rect is centred on the HUD origin (rect width = 2*W*size px, height = 2*W*size*aspect; the dll writes the aspect, ini hud_asp) and the boresight is above it,
-- so the camera looks GC_HUD_ELEV_DEG below the boresight (default derived in gc_inject.lua): rect centre = image centre = the HUD origin.
GC_HUD_INDEX = -1
dofile("@GC_DIR@gc_hud_index.lua")
GC_CAM_ELEV, GC_CAM_FOV, GC_CAM_POS = nil, nil, nil
if GC_HUD_AC == "F18" and GC_HUD_CAM_X and GC_HUD_CAM_Y then GC_CAM_POS = {GC_HUD_CAM_X, GC_HUD_CAM_Y, GC_HUD_CAM_Z or 0} end   -- F/A-18C profile (gc_inject.lua)
if GC_HUD_INDEX >= 0 then
	gun_sight_index = GC_HUD_INDEX
	gun_sight_overlay_shift_x = 0
	gun_sight_overlay_shift_y = GC_HUD_SHIFT_Y or 0
	gun_sight_overlay_size = GC_HUD_SIZE or 0.51
	GC_CAM_ELEV = (GC_HUD_ELEV_DEG or 0) * 0.017453292519943295
	if GC_HUD_FOV_DEG then GC_CAM_FOV = GC_HUD_FOV_DEG * 0.017453292519943295 end   -- ini hud_fov: the camera fov; gc_inject.lua derived gun_sight_overlay_size from it
end
GC_PAGE = "@GC_DIR@gc_cam_b_page.lua"
GC_LEFT = false
dofile("@GC_DIR@gc_cam_common.lua")
