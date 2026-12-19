-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam Strike Camera probe (ini cam_probe = 1 only; gc_inject.lua appends it LAST): a SECOND gun camera indicator next to gc_cam_b.lua, render_target = 9 (texture "mfd9", material "render_target_10"),
-- placed 14 m behind the aircraft origin (aft of the tail), 1 m below it, looking forward (see the camera block below).
-- dcs_guncam.dll tells the two cameras apart by the global gc_role below ("STRIKE"); the HUD camera (gc_cam_b.lua) has none.
-- Same recipe as gc_cam_b.lua / gc_cam_common.lua (positions in aircraft coordinates x forward, y up, z right; angles in RADIANS, like the HUD camera's camera.elevation).
dofile(LockOn_Options.common_script_path .. "devices_defs.lua")
dofile(LockOn_Options.common_script_path .. "ViewportHandling.lua")
if log and log.write then log.write("GC_PROBE", log.INFO, "gc_cam_s.lua loaded (strike camera, render_target 9, gc_role STRIKE): the engine created the second ccGunCamera indicator") end
gc_role = "STRIKE"
render_target = 9
-- ccGunCamera's gun-sight overlay draws indicator #gun_sight_index into the render target; the engine default 0 would paint indicator #0 over the strike picture. -1 = no overlay.
gun_sight_index = -1
-- camera (read by gc_cam_common.lua). 14 m behind the aircraft origin (aft of the tail), 1 m below it, looking FORWARD, pitched 3 deg UP (a NEGATIVE camera.elevation looks down, so +3 is up).
GC_CAM_POS  = {-14.0, -1.0, 0.0}
GC_CAM_ELEV = 3 * 0.017453292519943295
GC_CAM_FOV  = nil   -- nil = the shared default of gc_cam_common.lua (the F-16C SightCamera 16 mm film / 30 mm lens)
GC_PAGE = "@GC_DIR@gc_cam_s_page.lua"
GC_LEFT = false
dofile("@GC_DIR@gc_cam_common.lua")
-- camera.azimuth (5 deg, radians like camera.elevation): an experimental yaw field; delete this line when it is not needed.
camera.azimuth = 5 * 0.017453292519943295
