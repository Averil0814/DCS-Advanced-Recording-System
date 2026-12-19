-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam Strike Camera probe: page of the second ccGunCamera indicator (gc_cam_s.lua). Not shown on screen: gc_cam_page_common.lua puts both quads far OFF-screen unless the ini says cam_preview = 1
-- (then a BLUE frame at the lower LEFT, the HUD camera's orange one sits lower right). The picture the recorder films is the render target (mfd9 = material render_target_10) itself.
GC_COLOR = {0, 160, 255, 255}
GC_SIDE  = -1
GC_ROW   = -1
GC_MAT   = "render_target_10"
dofile("@GC_DIR@gc_cam_page_common.lua")
