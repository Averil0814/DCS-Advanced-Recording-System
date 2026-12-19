-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam HUD clone page wrapper. Runs in every PAGE state of the clone (a fresh Lua state per page chunk), because the stroke settings must be hooked there. gc_hud_clone_init.lua points every page_subsets entry at a generated gc_hud_pg_<i>.lua = `GC_PG_ORIG = [[stock page]]` + dofile of this file.
-- Plain Lua 5.1 only (no pcall / setmetatable). Settings come from gc_hud_index.lua (written by gc_inject.lua from guncam.ini): GC_HUD_K (hud_clone_thick), GC_HUD_FUZZ (hud_clone_fuzz), GC_HUD_TEXT_THICK (hud_clone_text_thick = text stroke multiplier, 0 = stock font).
--   stroke thickness x K and fuzziness x FUZZ for the symbol lines; a thick copy of the HUD text font only when text_thick > 0 (registered in the cockpit state by gc_inject.lua, mirrored here); otherwise the stock font stays: text must never disappear.
GC_HUD_K, GC_HUD_FUZZ, GC_HUD_TEXT_THICK, GC_HUD_TEXT_AB, GC_HUD_AC, GC_HUD_MASK_MUL = 1, 1, 0, 0, nil, nil
dofile("@GC_DIR@gc_hud_index.lua")
-- aircraft profile (gc_hud_index.lua, written by gc_inject.lua; absent = the F-16C). F/A-18C: the line multiplier is applied when materials.lua returns, and the text font is the registry entry fonts["HUD_FONT_MATERIAL"] (copied, never mutated).
local F18 = (GC_HUD_AC == "F18")
local FD_NAME, FR_NAME = F18 and "font_stroke_MDG" or "font_stroke_HUD", F18 and "HUD_FONT_MATERIAL" or "font_stroke_HUD"   -- description name / `fonts` registry name of the stock HUD text font
local FD_T_NAME, FR_T_NAME = F18 and "font_stroke_MDG_T" or "font_stroke_HUD_T", F18 and "HUD_FONT_MATERIAL_T" or "font_stroke_HUD_T"   -- the thick copies
local K = GC_HUD_K or 1
local FUZZ = GC_HUD_FUZZ or 1
-- F/A-18C only (ini hud_mask_mul): size factor of the clone's HUD clipping masks (four FOV circles and two combiner-glass polygons): the cockpit HUD is seen from the pilot's eye, the gun camera has none. 1 = stock masks.
local MASKK = (F18 and type(GC_HUD_MASK_MUL) == "number" and GC_HUD_MASK_MUL > 1) and GC_HUD_MASK_MUL or 1
local TK = (type(GC_HUD_TEXT_THICK) == "number") and GC_HUD_TEXT_THICK or 0   -- text stroke multiplier; 0 = stock font
local TEXT = TK > 0
local AB = TEXT and GC_HUD_TEXT_AB == 1   -- A/B hedge: element-level font split (see ab_thick); the stock font is always registered, so some text is always visible
local real_dofile = dofile
local hits = { s = 0, f = 0, p = 0, m = 0, q = 0, g = 0 }

-- dcs.log only: the page states run in parallel and an io append to guncam.log from all of them raced ("being used by another process" errors)
local function say(m) if type(log) == "table" and log.write then log.write("GC_PROBE", log.INFO, m) end end

local function thick_font()
	if type(fontdescription) == "table" and type(fontdescription[FD_NAME]) == "table" and fontdescription[FD_T_NAME] == nil then
		local f, g = fontdescription[FD_NAME], {}
		for k, v in pairs(f) do g[k] = v end
		g.thickness = (f.thickness or (F18 and 0.8 or 0.25)) * TK
		fontdescription[FD_T_NAME] = g
	end
end
local function ends(p, s) return string.sub(p, -string.len(s)) == s end
local function lowp(p) local q = string.gsub(p, string.char(92), "/") return string.lower(q) end   -- F/A-18C only: case-insensitive, forward slashes
local function ends18(p, s) local q = lowp(p) return string.sub(q, -string.len(s)) == s end
local function hooked(p) return ends(p, "symbology_defs.lua") or ends(p, "StrokesDefs.lua") or ends(p, "fonts.lua") or ends(p, "materials.lua") or ends(p, "HUD_Page_defs.lua") or (F18 and ends18(p, "avq32_specifics.lua")) or (MASKK > 1 and (ends(p, "elements_defs.lua") or ends(p, "IndicatorBorderTools.lua"))) end
-- A/B split by element NAME: THICK = the velocity / left-hand side readouts, STOCK = everything else (the global `stroke_font` is switched around each addStrokeText call).
local AB_THICK = { "HUD_Velocity", "HUD_VelScale", "HUD_Window_VelScale", "HUD_Window2_", "HUD_Window3_", "HUD_Window4_", "HUD_Window5_", "HUD_Window7_", "HUD_Window8_", "HUD_Window15_" }
local function ab_thick(name)
	if type(name) ~= "string" then return false end
	for i = 1, #AB_THICK do
		if string.sub(name, 1, string.len(AB_THICK[i])) == AB_THICK[i] then return true end
	end
	return false
end
if GC_AB_T == nil then GC_AB_T, GC_AB_S = 0, 0 end   -- per-state counters of text elements that got the thick / the stock font
local function registered() return type(fonts) == "table" and type(fonts[FR_T_NAME]) == "table" end

if GC_PG_WRAPPED ~= true then   -- one wrapper per state (several page files may share a state)
	GC_PG_WRAPPED = true
	dofile = function(p)
		if type(p) ~= "string" or not hooked(p) then return real_dofile(p) end   -- everything else: all return values untouched
		local r = { n = 0 }
		local function pack(...) r.n = select("#", ...) for i = 1, r.n do r[i] = (select(i, ...)) end end
		pack(real_dofile(p))
		if ends(p, "symbology_defs.lua") and AB and type(addStrokeText) == "function" then   -- re-wrapped on every load of symbology_defs (it redefines addStrokeText)
			local orig = addStrokeText
			addStrokeText = function(name, ...)
				local want = stroke_font
				if want == FR_T_NAME and not ab_thick(name) then stroke_font = FR_NAME end
				local used = stroke_font
				local t = orig(name, ...)
				stroke_font = want
				if used == FR_T_NAME then GC_AB_T = GC_AB_T + 1 else GC_AB_S = GC_AB_S + 1 end
				return t
			end
		end
		if MASKK > 1 and ends(p, "symbology_defs.lua") then   -- the four FOV circles are found by the NAME PASSED to openMaskArea: the engine element is not a plain table whose .name can be read back
			if type(openMaskArea) ~= "function" then say("clone page: FOV mask: openMaskArea not found after symbology_defs.lua, circles NOT scaled")
			elseif openMaskArea ~= GC_OM_WRAP then   -- symbology_defs.lua redefines it on every load: wrap the fresh one
				local om = openMaskArea
				GC_OM_WRAP = function(level, name, ...)
					if type(name) == "string" and string.find(name, "_reflection", 1, true) then GC_FOV_NAME = name end   -- consumed by the very next set_circle
					return om(level, name, ...)
				end
				openMaskArea = GC_OM_WRAP
			end
		end
		if MASKK > 1 and ends(p, "elements_defs.lua") and type(set_circle) == "function" and set_circle ~= GC_SC_WRAP then   -- elements_defs.lua redefines set_circle on every load: wrap the fresh one
			local sc = set_circle
			GC_SC_WRAP = function(obj, r, ...)
				local nm = GC_FOV_NAME
				if nm ~= nil then
					GC_FOV_NAME = nil
					if type(r) == "number" then
						hits.q = hits.q + 1
						if hits.q <= 4 then say("clone page: FOV mask " .. nm .. " radius " .. tostring(r) .. " -> " .. tostring(r * MASKK) .. " (x" .. tostring(MASKK) .. ")") end
						r = r * MASKK
					end
				end
				return sc(obj, r, ...)
			end
			set_circle = GC_SC_WRAP
		end
		if MASKK > 1 and ends(p, "IndicatorBorderTools.lua") and type(prepareBorderVerts) == "function" and prepareBorderVerts ~= GC_PB_WRAP then   -- the two combiner-glass polygons are rescaled here: grow them around their own positions
			local pb = prepareBorderVerts
			GC_PB_WRAP = function(verts, scale)
				if type(scale) == "number" then scale = scale * MASKK end
				hits.g = hits.g + 1
				if hits.g <= 2 then say("clone page: glass polygon scale x" .. tostring(MASKK)) end
				return pb(verts, scale)
			end
			prepareBorderVerts = GC_PB_WRAP
		end
		if ends(p, "StrokesDefs.lua") and type(stroke_thickness) == "number" then
			local was, wasf = stroke_thickness, stroke_fuzziness
			stroke_thickness = stroke_thickness * K
			if type(stroke_fuzziness) == "number" then stroke_fuzziness = stroke_fuzziness * FUZZ end
			hits.s = hits.s + 1
			if hits.s <= 4 then say("clone page: StrokesDefs hit #" .. hits.s .. ": stroke_thickness " .. tostring(was) .. " -> " .. tostring(stroke_thickness) .. " (k=" .. tostring(K) .. "), stroke_fuzziness " .. tostring(wasf) .. " -> " .. tostring(stroke_fuzziness)) end
		end
		if ends(p, "fonts.lua") and TEXT then
			thick_font()
			hits.f = hits.f + 1
		end
		if ends(p, "materials.lua") and TEXT and type(fonts) == "table" and type(fonts[FR_NAME]) == "table" and type(fontdescription) == "table" and fontdescription[FD_T_NAME] ~= nil then
			local s = fonts[FR_NAME]   -- same size and material as the stock entry, only the description (thickness) differs
			fonts[FR_T_NAME] = { fontdescription[FD_T_NAME], s[2], s[3] }
			hits.m = hits.m + 1
		end
		if F18 and ends18(p, "/materials.lua") and type(fonts) == "table" and type(fonts[FR_NAME]) == "table" and type(stroke_thickness) == "number" then   -- the F/A-18C line multiplier, AFTER fonts.lua (see the header)
			local was, wasf = stroke_thickness, stroke_fuzziness
			stroke_thickness = stroke_thickness * K
			if type(stroke_fuzziness) == "number" then stroke_fuzziness = stroke_fuzziness * FUZZ end
			hits.s = hits.s + 1
			if hits.s <= 4 then say("clone page: F18 materials.lua hit #" .. hits.s .. ": stroke_thickness " .. tostring(was) .. " -> " .. tostring(stroke_thickness) .. " (k=" .. tostring(K) .. "), stroke_fuzziness " .. tostring(wasf) .. " -> " .. tostring(stroke_fuzziness) .. "; stock text font thickness stays " .. tostring(type(fontdescription) == "table" and type(fontdescription[FD_NAME]) == "table" and fontdescription[FD_NAME].thickness)) end
		end
		if F18 and ends18(p, "avq32_specifics.lua") then   -- the HUD text font name (stroke_font = MDG_font_name(HUD) = the fonts registry key)
			hits.p = hits.p + 1
			if TEXT and registered() then stroke_font = FR_T_NAME end
			if hits.p <= 1 then say("clone page: F18 AVQ32_specifics.lua loaded: stroke_font=" .. tostring(stroke_font) .. (TEXT and (registered() and " (thick copy registered in this state)" or " (thick copy NOT in this state's fonts: text stays stock)") or " (hud_clone_text_thick = 0: stock font)")) end
		end
		if ends(p, "HUD_Page_defs.lua") then
			if TEXT and registered() then stroke_font = FR_T_NAME end
			hits.p = hits.p + 1
			if TEXT and hits.p <= 1 then
				local ft = registered() and fonts[FR_T_NAME][1]
				if stroke_font == FR_T_NAME and type(ft) == "table" then
					say("clone page: TEXT THICK APPLIED: stroke_font=" .. tostring(stroke_font) .. " thickness=" .. tostring(ft.thickness) .. " (stock font " .. tostring(type(fontdescription) == "table" and type(fontdescription[FD_NAME]) == "table" and fontdescription[FD_NAME].thickness) .. ", x" .. tostring(TK) .. "), in page fonts registry=yes; line stroke_thickness=" .. tostring(stroke_thickness))
				else
					say("clone page: TEXT THICK NOT APPLIED: stroke_font=" .. tostring(stroke_font) .. " (text stays stock) - thick font in fontdescription=" .. tostring(type(fontdescription) == "table" and fontdescription[FD_T_NAME] ~= nil) .. ", in page fonts registry=" .. tostring(registered()))
				end
			end
		end
		return unpack(r, 1, r.n)
	end
end
say("clone page: wrapper active for " .. tostring(GC_PG_ORIG) .. " (k=" .. tostring(K) .. ", fuzz=" .. tostring(FUZZ) .. ", text_thick=" .. tostring(TEXT) .. ", text x" .. tostring(TK) .. ")")
if type(GC_PG_ORIG) == "string" then real_dofile(GC_PG_ORIG) end
-- end of the page load (all text elements exist): which font the text got and what the engine-facing `fonts` entry of THAT font holds
if TEXT then
	local e = type(fonts) == "table" and type(stroke_font) == "string" and fonts[stroke_font]
	local d = type(e) == "table" and e[1]
	local st = type(fonts) == "table" and type(fonts[FR_NAME]) == "table" and type(fonts[FR_NAME][1]) == "table" and fonts[FR_NAME][1].thickness
	say("clone page: TEXT THICK END: route=" .. ((stroke_font == FR_T_NAME and type(d) == "table") and "new-name" or "stock") .. ", text font=" .. tostring(stroke_font) .. ", fonts[font].thickness=" .. tostring(type(d) == "table" and d.thickness) .. ", same table as fontdescription[font]=" .. tostring(type(d) == "table" and type(fontdescription) == "table" and d == fontdescription[(stroke_font == FR_T_NAME) and FD_T_NAME or FD_NAME]) .. ", stock font thickness=" .. tostring(st) .. ", page=" .. tostring(GC_PG_ORIG))
end
if AB then say("clone page: TEXT AB split: text elements thick(font_stroke_HUD_T)=" .. tostring(GC_AB_T) .. " stock(font_stroke_HUD)=" .. tostring(GC_AB_S) .. " (thick = velocity / left-hand readouts, stock = altitude / heading / radar alt / pitch ladder / right side), page=" .. tostring(GC_PG_ORIG)) end
