-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam camera indicator: what the gun camera indicators share (dofile'd by gc_cam_b.lua after it sets GC_PAGE and GC_LEFT).
-- The camera reads camera.pos / elevation / fov / aspect_ratio from this state. options_source is deliberately NOT set here: the engine default is used,
-- and its options entry is made by dcs_guncam.dll in the engine's own options chunk (it is not reachable from a cockpit state).
-- camera.pos is in aircraft coordinates (x forward, y up, z right).
indicator_type = indicator_types.COMMON
page_subsets   = {GC_PAGE}
pages          = {{1}}
init_pageID    = 1
screenspace_scale = 4

-- default camera: slightly ahead of and above the aircraft origin, 16 mm film / 30 mm lens
camera = {
	pos = GC_CAM_POS or {3.692, 0.733, 0.0},   -- GC_CAM_POS only on the F/A-18C (gc_cam_b.lua, from gc_hud_index.lua); absent = the F-16C position
	fov = GC_CAM_FOV or (2 * math.atan(0.5 * 12.7 / 30.0)),   -- GC_CAM_FOV (rad) only when the HUD clone is on (ini hud_fov, gc_cam_b.lua)
	elevation = GC_CAM_ELEV,   -- nil (field absent) unless the HUD clone is on (gc_cam_b.lua)
}

update_screenspace_diplacement(1, GC_LEFT, 0)   -- square viewport at the lower left (true) or right (false) edge of the screen
dedicated_viewport_arcade = dedicated_viewport
