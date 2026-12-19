-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- Advanced Recording System GoPro (full size): the three GoPro cells (GP1..GP3) are the SAME FULL-SCREEN size as the main view (cell 1); their FOV markers and flags are kept,
-- so they are drawn over the main view's area. The GunCam dll's gphide (ini gopro_hide = 1, the default; arg_lab `gphide 0|1`) takes the three GoPro cells off the screen and records them from its own textures:
-- the main view then shows full screen and every GP file is full size (1920x1080 on a 1080p screen). When gphide does not apply (guncam.log: `gphide: decision: NOT applied`) the GoPro cells stay on screen over the main view and the recording crops the screen instead (see guncam.log).
-- Installed by install.ps1 -Stage2F18 -GoPro (with the other GoPro layouts) to Saved Games\DCS\Config\MonitorSetup\Advanced_Recording_System_GoPro_full.lua. Pick it in DCS: Options > System > Monitors, then restart DCS (the layout is read at DCS start).
-- The GoPro cells' camera pose is overridden by the GunCam dll every frame (ini gp1_* .. gp3_*, or the panel); the rectangles below only fix their size, flags and FOV markers.
-- DO NOT CHANGE the FOV values 1.01 / 1.02 / 1.03: they are the markers the dll recognises the cells by (GP1 / GP2 / GP3).
-- Viewports must stay a plain positional list, the first one without any flag (the dll finds the main view by that).
_ = function(p) return p; end;
name = _('Advanced Recording System GoPro (full size)');
Description = 'Advanced Recording System: full-screen main view + three cockpit GoPro cameras, each full-screen size (needs the dll to hide them)'
Viewports =
{
     -- cell 1: main view, no flags, no eye shift, FULL SCREEN
     {
          x = 0;
          y = 0;
          width = screen.width;
          height = screen.height;
          aspect = screen.width / screen.height;
          viewDx = 0;
          viewDy = 0;
     },

     -- cell 2: GP1 (FOV marker 1.01)
     {
          x = 0;
          y = 0;
          width = screen.width;
          height = screen.height;
          aspect = screen.width / screen.height;
          viewDx = 0;
          viewDy = 0;
          useAbsoluteCockpitPositioning = true;
          useAbsoluteAnglesShift = true;
          useAbsoluteFOV = true;
          FOV = 1.01;
     },

     -- cell 3: GP2 (FOV marker 1.02)
     {
          x = 0;
          y = 0;
          width = screen.width;
          height = screen.height;
          aspect = screen.width / screen.height;
          viewDx = 0;
          viewDy = 0;
          useAbsoluteCockpitPositioning = true;
          useAbsoluteAnglesShift = true;
          useAbsoluteFOV = true;
          FOV = 1.02;
     },

     -- cell 4: GP3 (FOV marker 1.03)
     {
          x = 0;
          y = 0;
          width = screen.width;
          height = screen.height;
          aspect = screen.width / screen.height;
          viewDx = 0;
          viewDy = 0;
          useAbsoluteCockpitPositioning = true;
          useAbsoluteAnglesShift = true;
          useAbsoluteFOV = true;
          FOV = 1.03;
     }
}

UIMainView =
{
	x = 0;
	y = 0;
	width = screen.width;
	height = screen.height;
	aspect = screen.aspect;
}
GU_MAIN_VIEWPORT = Viewports[1]
