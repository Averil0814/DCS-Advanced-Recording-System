-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam camera page: a screen-space page of a gun camera indicator: a solid coloured frame (visible even when the render
-- target is empty) with a fixed render-target material inset on top. Parameters (set by the wrapper page): GC_COLOR, GC_SIDE (-1 left / 1 right), GC_ROW (-1 bottom / 1 top), GC_MAT.
-- Page units: y in [-1, 1] up +, x in [-aspect, aspect]. The material is written out ("render_target_1" / "_2"), not computed from GetRenderTarget().
need_to_be_closed = true
dofile(LockOn_Options.common_script_path .. "elements_defs.lua")
SetCustomScale(1.0)
if log and log.write then log.write("GC_PROBE", log.INFO, "gc camera page loaded: frame " .. tostring(GC_COLOR[1]) .. "," .. tostring(GC_COLOR[2]) .. "," .. tostring(GC_COLOR[3]) .. " material " .. GC_MAT .. ", engine render target index " .. tostring(GetRenderTarget and GetRenderTarget() or "?")) end

-- ini cam_preview (gc_inject.lua writes GC_PREVIEW = 1 into gc_hud_index.lua; absent = 0): 1 = the frame + picture sit at the screen corner (debug); 0 = both quads are built exactly the same but far OFF-screen,
-- so the page, the texture sampling and the camera render target (mfd8, drawn by the engine regardless) are unchanged and only nothing is visible.
GC_PREVIEW = nil
dofile("@GC_DIR@gc_hud_index.lua")
local A    = LockOn_Options.screen.aspect
local HALF = 0.28
local IN   = 0.22
local CX, CY = GC_SIDE * (A - 0.32), GC_ROW * 0.68
if GC_PREVIEW ~= 1 then CX = GC_SIDE * (A + 50) end
local QUAD = {0, 1, 2, 0, 2, 3}

local function add(o)
	o.screenspace    = ScreenType.SCREENSPACE_TRUE
	o.use_mipfilter  = true
	o.additive_alpha = false
	o.collimated     = false
	Add(o)
end

local back          = CreateElement "ceMeshPoly"
back.name           = "gc_back"
back.material       = MakeMaterial(nil, GC_COLOR)
back.primitivetype  = "triangles"
back.vertices       = {{CX - HALF, CY + HALF}, {CX + HALF, CY + HALF}, {CX + HALF, CY - HALF}, {CX - HALF, CY - HALF}}
back.indices        = QUAD
add(back)

local pic        = CreateElement "ceTexPoly"
pic.name         = "gc_pic"
pic.material     = GC_MAT
pic.vertices     = {{CX - IN, CY + IN}, {CX + IN, CY + IN}, {CX + IN, CY - IN}, {CX - IN, CY - IN}}
pic.indices      = QUAD
pic.tex_coords   = {{0, 0}, {1, 0}, {1, 1}, {0, 1}}
add(pic)
