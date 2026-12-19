-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam: what the cockpit state (gc_inject.lua, rewritten at every cockpit load) hands to the other Lua states: gc_cam_b.lua (the camera indicator) and gc_hud_clone_init.lua (the HUD clone's init wrapper).
-- Those are other Lua states: globals are not shared and pcall is not guaranteed there, so a file is the channel. -1 = no HUD clone: gc_cam_b.lua then sets no gun_sight_* / elevation field. This shipped copy keeps dofile() from failing.
GC_HUD_INDEX = -1
