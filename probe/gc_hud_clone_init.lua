-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam HUD clone init file (the second HUD indicator gc_inject.lua registers). It runs in the CLONE's own indicator Lua state (the real HUD has another state: nothing here reaches it).
-- It loads the stock HUD init unchanged, sets purposes = {BAKE}, and points every page_subsets entry at a generated page file (gc_hud_pg_<i>.lua) that loads gc_hud_page_wrap.lua first.
-- Plain Lua 5.1 only (no pcall / setmetatable in indicator states). A mistake here must not crash: every step checks types first.
-- Output: log.write (dcs.log) plus a guarded io.open append to Logs\guncam.log (path from gc_hud_index.lua).
GC_HUD_INDEX, GC_HUD_K, GC_HUD_ORIG, GC_HUD_LOG, GC_HUD_AC = -1, 1, nil, nil, nil
dofile("@GC_DIR@gc_hud_index.lua")
local K = GC_HUD_K or 1
local LINEK, FUZZ = GC_HUD_LINE_K or 1, GC_HUD_FUZZ or 1
local TK = (type(GC_HUD_TEXT_THICK) == "number") and GC_HUD_TEXT_THICK or 0   -- hud_clone_text_thick: text stroke multiplier (0 = stock font)
local TEXT = TK > 0
local FR_T_NAME = (GC_HUD_AC == "F18") and "HUD_FONT_MATERIAL_T" or "font_stroke_HUD_T"   -- the thick text font as the engine looks it up (the fonts registry key); F/A-18C profile: gc_hud_index.lua

local function say(m)
	if type(log) == "table" and log.write then log.write("GC_PROBE", log.INFO, m) end
	if type(io) == "table" and io.open and type(GC_HUD_LOG) == "string" then
		local f = io.open(GC_HUD_LOG, "a")
		if f then f:write("GC_PROBE ", m, "\n") f:close() end
	end
end

say("clone: init wrapper running, k=" .. tostring(K) .. ", stock init " .. tostring(GC_HUD_ORIG) .. ", log channel " .. ((type(log) == "table" and log.write) and "log.write" or "none") .. ((type(io) == "table" and io.open) and "+io" or ""))
if GC_HUD_AC then say("clone: aircraft profile " .. tostring(GC_HUD_AC) .. " (stock init " .. tostring(GC_HUD_ORIG) .. ")") end
if type(GC_HUD_ORIG) == "string" then dofile(GC_HUD_ORIG) end

purposes = {(type(render_purpose) == "table" and render_purpose.BAKE) or 100}
if TEXT and type(opacity_sensitive_materials) == "table" then opacity_sensitive_materials[#opacity_sensitive_materials + 1] = FR_T_NAME end
-- indicator-level shader line settings: the one line-width knob that lives in THIS state (experimental).
local st0, sf0 = shaderLineDefaultThickness, shaderLineDefaultFuzziness
if type(shaderLineDefaultThickness) == "number" then shaderLineDefaultThickness = shaderLineDefaultThickness * LINEK end
if type(shaderLineDefaultFuzziness) == "number" then shaderLineDefaultFuzziness = shaderLineDefaultFuzziness * FUZZ end
say("clone: shaderLineDefaultThickness " .. tostring(st0) .. " -> " .. tostring(shaderLineDefaultThickness) .. " (x" .. tostring(LINEK) .. "), shaderLineDefaultFuzziness " .. tostring(sf0) .. " -> " .. tostring(shaderLineDefaultFuzziness) .. " (x" .. tostring(FUZZ) .. "), text_thick=" .. tostring(TEXT) .. " (font x" .. tostring(TK) .. "), stroke k=" .. tostring(K))

local wrapped, failed = 0, 0
if type(page_subsets) == "table" and type(io) == "table" and io.open then
	for i, p in pairs(page_subsets) do
		if type(p) == "string" then
			local out = "@GC_DIR@gc_hud_pg_" .. tostring(i) .. ".lua"
			local f = io.open(out, "w")
			if f then
				-- fail open: DCS's io returns nothing from write / close, so the only failure we act on is io.open(out, "w") == nil.
				-- A broken clone page only spoils the recording overlay (never the cockpit HUD) and the read-back below (diagnostic only) shows it in the log.
				local body = "GC_PG_ORIG = [[" .. p .. "]]\ndofile(\"@GC_DIR@gc_hud_page_wrap.lua\")\n"
				f:write(body)
				f:close()
				page_subsets[i] = out
				wrapped = wrapped + 1
				local r = io.open(out, "r")
				if not r then say("clone: pg " .. tostring(i) .. " readback open failed")
				else
					local got = r:read("*a")
					r:close()
					if got == body then say("clone: pg " .. tostring(i) .. " readback ok")
					else say("clone: pg " .. tostring(i) .. " readback mismatch (len " .. tostring(type(got) == "string" and string.len(got) or got) .. " vs " .. string.len(body) .. ")") end
				end
			else failed = failed + 1 end
		end
	end
end
say("clone: init done: purposes={" .. tostring(purposes[1]) .. "}, page_subsets wrapped " .. wrapped .. " (write failed " .. failed .. ")" .. ((wrapped == 0) and " -> NO thick strokes (page files not wrapped)" or ""))
