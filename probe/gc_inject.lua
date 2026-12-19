-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam injection script for the gun camera and the HUD clone. Runs INSIDE the aircraft's Cockpit\Scripts\device_init.lua: dcs_guncam.dll appends `if indicators then dofile(".../gc_inject.lua") end` to that chunk in memory
-- (ini inject = 1, installed by install.ps1). No aircraft file is edited.
-- Registers one camera indicator (render target 8 -> mfd8) appended after the aircraft's own indicators (their indices are unchanged), with an orange frame at the bottom right as a visual check.
-- The camera mode is set by the dll (options.plugins[...].gunCamera), so nothing here touches `options`; the only options line left is read-only, for comparison with the dll's log lines.
local D = "@GC_DIR@"
local LOGFILE = D .. "../../../Logs/guncam.log"   -- Saved Games\DCS\Logs\guncam.log (the hook log); best effort
local function say(m)
	if log and log.write then log.write("GC_PROBE", log.INFO, m) end
	pcall(function()
		local f = io.open(LOGFILE, "a")
		if f then f:write("GC_PROBE ", m, "\n") f:close() end
	end)
end
say("gc_inject.lua running inside device_init.lua; probe dir " .. D)

local mig = type(options) == "table" and type(options.plugins) == "table" and options.plugins["MiG-15bis"]
say("Q1 cockpit state: options is " .. type(options) .. ", options.plugins[MiG-15bis].gunCamera = " .. tostring(type(mig) == "table" and mig.gunCamera))

-- ini hud_clone = 1: a SECOND HUD indicator ("clone": the recording symbology is drawn separately from the pilot HUD). Its init file is OUR wrapper (gc_hud_clone_init.lua), which loads the stock HUD init with thicker strokes and purposes = {BAKE} (not drawn in the cockpit).
-- The real HUD entry is never touched; the clone is appended after the camera so every existing index stays. Settings are handed over through gc_hud_index.lua (written here at every cockpit load; other Lua states dofile it).
local function ini_num(key, default)
	local f = io.open(D .. "../guncam.ini", "r")
	if not f then return default end
	local v = default
	for line in f:lines() do
		local s = line:match("^%s*" .. key .. "%s*=%s*(%-?[%d%.]+)")
		if s then v = tonumber(s) or v end
	end
	f:close()
	return v
end
local clone_on = ini_num("hud_clone", 0) == 1
local strike_on = ini_num("cam_probe", 0) == 1   -- ini cam_probe = 1: ALSO register the Strike Camera probe indicator (gc_cam_s.lua, render_target 9); 0 / absent = nothing below changes
local ext_n = ini_num("strike_on", 0)   -- ini strike_on = 1 / 2: ALSO register the external cameras EXT1 (mfd9) / EXT2 (mfd10); 0 / absent = nothing below changes
ext_n = (ext_n >= 2) and 2 or ((ext_n >= 1) and 1 or 0)   -- 0 / 1 / 2
-- aircraft profile: the injected chunk sets the global GC_AC = "F18" before it dofile()s this file; absent = the F-16C values below.
local AC = (GC_AC == "F18") and "F18" or "F16"
local HUD_CLASS = (AC == "F18") and "F18::ccHUD_AVQ32_F18" or "F16::ccHUD_F16"
local HUD_SHORT = (AC == "F18") and "ccHUD_AVQ32_F18" or "ccHUD_F16"
-- the HUD text font: the stock font description is copied under a new name (never mutated; some fonts are shared by several displays)
local FD_NAME   = (AC == "F18") and "font_stroke_MDG" or "font_stroke_HUD"
local FR_NAME   = (AC == "F18") and "HUD_FONT_MATERIAL" or "font_stroke_HUD"
local FD_T_NAME = (AC == "F18") and "font_stroke_MDG_T" or "font_stroke_HUD_T"
local FR_T_NAME = (AC == "F18") and "HUD_FONT_MATERIAL_T" or "font_stroke_HUD_T"
say("aircraft profile " .. AC .. ": HUD class " .. HUD_CLASS .. " (GC_AC=" .. tostring(GC_AC) .. ")")
local K, FOV, SIZE, SHIFT_Y, ELEV = 4, 20.2, 0.3770, -0.0383, -6
local TEXTAB = 0   -- ini hud_clone_text_ab (1 = A/B hedge: velocity-side readouts use the thick font, the rest keep the stock font; only with hud_clone_text_thick > 0)
local MASKMUL = 1   -- ini hud_mask_mul (F/A-18C only, 1..3, default 1.3): size factor of the clone's FOV-circle masks and combiner-glass polygons, applied in gc_hud_page_wrap.lua; 1 = stock
local LINEK, FUZZ, TEXTK = 1, 1, 0   -- ini hud_clone_line_thick (line width factor), hud_clone_fuzz (edge softness factor), hud_clone_text_thick (text stroke multiplier; 0 = stock font)
-- alignment: the overlay size is derived from the camera fov so that HUD pixels per degree match the outside view at any fov (aspect, ini hud_asp, makes the pixels square).
local HUD_X_PX_PER_MIL = 3.81
-- the HUD symbol bounding box relative to the HUD origin sets the default fov and elevation: the tighter axis fills 92 % of the frame, the camera looks at the box centre; the overlay shift puts the HUD origin where its direction lands.
local BB_L, BB_R, BB_UP, BB_DOWN, BORESIGHT_MIL, MIL_TO_DEG = 118, 118, 94, 107, 98, 0.0572957795
-- F/A-18C defaults: derived from the HUD's visible area (the union of four field-of-view circles about the HUD origin, which sits 4 deg below the boresight); the overlay scale is a first estimate and hud_size_mul corrects it.
local F18_ORIGIN_BELOW_FRL_DEG, F18_FILL = 4, 0.99
local F18_VX, F18_VTOP, F18_VBOT = 2.28 + 5.86, 2.11 + 5.44, -(3 + 5.86)
if AC == "F18" then BORESIGHT_MIL = F18_ORIGIN_BELOW_FRL_DEG / MIL_TO_DEG end
local function r1(x) return math.floor(x * 10 + 0.5) / 10 end
local function r4(x) return math.floor(x * 10000 + 0.5) / 10000 end
local function f18_fov0() return r1(2 * math.deg(math.atan(math.tan(math.rad(math.max(F18_VX, (F18_VTOP - F18_VBOT) / 2))) / F18_FILL))) end
local function f18_elev0() return r1(-F18_ORIGIN_BELOW_FRL_DEG + (F18_VTOP + F18_VBOT) / 2) end
local function px_per_mil(fov_deg) return 512 / math.tan(fov_deg * 0.017453292519943295 / 2) / 1000 end
local function size_for_fov(fov_deg) return r4(px_per_mil(fov_deg) / (2 * HUD_X_PX_PER_MIL)) end
if clone_on then
	local s_fit = math.min(0.92 * 1024 / (BB_L + BB_R), 0.92 * 1024 / (BB_UP + BB_DOWN))
	local elev0 = r1(((BB_UP - BB_DOWN) / 2 - BORESIGHT_MIL) * MIL_TO_DEG)
	local k0, fov0, line0 = 4, 20.2, 1
	if AC == "F18" then k0, fov0, elev0, line0 = 9, f18_fov0(), f18_elev0(), 28 end
	K, FOV, ELEV = ini_num("hud_clone_thick", k0), ini_num("hud_fov", fov0), ini_num("hud_elev", elev0)
	if FOV < 5 then FOV = 5 end
	if FOV > 40 then FOV = 40 end
	SIZE = size_for_fov(FOV)
	local mul = ini_num("hud_size_mul", 1)   -- the user's correction of the HUD-vs-scenery scale (both aircraft); 1 = the derived size, numerically unchanged
	if mul < 0.5 then mul = 0.5 elseif mul > 2 then mul = 2 end
	if mul ~= 1 then SIZE = r4(SIZE * mul) end
	-- the overlay rect centre has to sit at the HUD origin (above the image centre by the boresight and elevation offsets); ini hud_shift_y is only a trim added on top
	SHIFT_Y = r4(-((-BORESIGHT_MIL - ELEV / MIL_TO_DEG) * px_per_mil(FOV)) / 512 + ini_num("hud_shift_y", 0))
	if K < 1 then K = 1 end
	if K > 40 then K = 40 end
	if AC == "F18" then MASKMUL = ini_num("hud_mask_mul", 1.3) if MASKMUL < 1 then MASKMUL = 1 elseif MASKMUL > 3 then MASKMUL = 3 end end
	LINEK, FUZZ, TEXTK = ini_num("hud_clone_line_thick", line0), ini_num("hud_clone_fuzz", 1), ini_num("hud_clone_text_thick", 0)
	TEXTAB = (ini_num("hud_clone_text_ab", 0) == 1) and 1 or 0
	if AC == "F18" and TEXTAB == 1 then   -- the A/B element names (HUD_Velocity..., HUD_WindowN_...) are F-16C specific
		TEXTAB = 0
		say("hud_clone_text_ab = 1 is F-16C specific (its element names): treated as 0 on the F/A-18C")
	end
	if LINEK < 0.5 then LINEK = 0.5 end
	if LINEK > 40 then LINEK = 40 end
	if FUZZ < 0.2 then FUZZ = 0.2 end
	if FUZZ > 3 then FUZZ = 3 end
	if TEXTK <= 0 then TEXTK = 0 elseif TEXTK < 0.5 then TEXTK = 0.5 elseif TEXTK > 40 then TEXTK = 40 end   -- 0 = stock text font; the font copy's thickness is 0.25 x TEXTK (independent of the line K)
end
local cloneIdx, cloneWhy = -1, nil
local CLONE_ENTRY, CLONE_ORIG
if clone_on then
	local real
	for i = 1, #indicators do
		local e = indicators[i]
		if type(e) == "table" and e[1] == HUD_CLASS then real = e break end
	end
	local w = io.open(D .. "gc_hud_clone_init.lua", "r")
	if not real then cloneWhy = HUD_CLASS .. " not found in indicators"
	elseif type(real[2]) ~= "string" then cloneWhy = "the HUD entry has no init path"
	elseif not w then cloneWhy = "gc_hud_clone_init.lua is not readable"
	else
		w:close()
		cloneIdx = 0   -- provisional (>= 0 = going ahead); the real list position is known once the camera is appended
		CLONE_ENTRY = {real[1], D .. "gc_hud_clone_init.lua", real[3], real[4]}
		CLONE_ORIG = real[2]
		-- thick text: a copy of the HUD stroke font under a NEW name, registered in the cockpit state's own `fontdescription` AND `fonts` registries. The stock font is never touched. Fail open: no registry here -> text multiplier 0 = the stock font stays, text cannot vanish.
		if TEXTK > 0 then
			local fd = type(fontdescription) == "table" and fontdescription[FD_NAME]
			local fr = type(fonts) == "table" and fonts[FR_NAME]
			if type(fd) == "table" and type(fr) == "table" then
				local g = {}
				for k, v in pairs(fd) do g[k] = v end
				g.thickness = (fd.thickness or ((AC == "F18") and 0.8 or 0.25)) * TEXTK
				fontdescription[FD_T_NAME] = g
				fonts[FR_T_NAME] = {g, fr[2], fr[3]}
				local e = fonts[FR_T_NAME]
				say("TEXT THICK route=new-name: cockpit-state fonts[" .. FR_T_NAME .. "][1].thickness=" .. tostring(type(e) == "table" and type(e[1]) == "table" and e[1].thickness) .. " (stock " .. tostring(fd.thickness) .. ", x" .. tostring(TEXTK) .. "), same table in fontdescription=" .. tostring(type(e) == "table" and e[1] == fontdescription[FD_T_NAME]) .. ", stock font untouched=" .. tostring(fonts[FR_NAME][1].thickness == fd.thickness) .. ", A/B split=" .. tostring(TEXTAB))
			else
				say("TEXT THICK route=stock: no cockpit-state fonts / fontdescription[" .. FD_NAME .. "] (fonts " .. type(fonts) .. ", fontdescription " .. type(fontdescription) .. ") -> text multiplier forced to 0, text stays the stock font")
				TEXTK = 0
			end
		end
	end
	if cloneWhy then say("hud clone NOT set up: " .. cloneWhy .. " (no HUD in the recording)") end
end
local function write_cfg()
	local f = io.open(D .. "gc_hud_index.lua", "w")
	if not f then say("gc_hud_index.lua not writable: the shipped -1 stays (no HUD overlay fields)") return end
	local NL = "\n"
	f:write("GC_HUD_INDEX = " .. tostring(cloneIdx) .. NL)
	if ini_num("cam_preview", 0) == 1 then f:write("GC_PREVIEW = 1" .. NL) end   -- ini cam_preview = 1: the orange frame + camera picture at the lower right of the screen (debug); absent = hidden (the page puts both quads off-screen)
	if AC == "F18" then   -- F/A-18C only (the F-16C file stays as it was): the profile name for the clone wrapper, the camera position
		f:write("GC_HUD_AC = [[F18]]" .. NL .. "GC_HUD_CAM_X = 3.7" .. NL .. "GC_HUD_CAM_Y = 1.25" .. NL .. "GC_HUD_CAM_Z = 0" .. NL .. "GC_HUD_MASK_MUL = " .. tostring(MASKMUL) .. NL)
	end
	if cloneIdx >= 0 then
		f:write("GC_HUD_K = " .. tostring(K) .. NL .. "GC_HUD_LINE_K = " .. tostring(LINEK) .. NL .. "GC_HUD_FUZZ = " .. tostring(FUZZ) .. NL .. "GC_HUD_TEXT_THICK = " .. tostring(TEXTK) .. NL .. "GC_HUD_TEXT_AB = " .. tostring(TEXTK > 0 and TEXTAB or 0) .. NL .. "GC_HUD_FOV_DEG = " .. tostring(FOV) .. NL .. "GC_HUD_SIZE = " .. tostring(SIZE) .. NL .. "GC_HUD_SHIFT_Y = " .. tostring(SHIFT_Y) .. NL .. "GC_HUD_ELEV_DEG = " .. tostring(ELEV) .. NL .. "GC_HUD_ORIG = [[" .. CLONE_ORIG .. "]]" .. NL .. "GC_HUD_LOG = [[" .. LOGFILE .. "]]" .. NL)
	end
	f:close()
end

GC_PING = nil
local ok, err = pcall(dofile, D .. "gc_ping.lua")
if GC_PING then
	indicators[#indicators + 1] = {"ccGunCamera", D .. "gc_cam_b.lua", nil}
	say("registered 1 indicator: ccGunCamera (render_target 8, mfd8); on-screen preview " .. (ini_num("cam_preview", 0) == 1 and "ON (orange frame, lower right; ini cam_preview = 1)" or "hidden (off-screen; ini cam_preview = 0)"))
	if cloneIdx >= 0 then
		cloneIdx = #indicators   -- 0-based position of the NEXT entry = the clone
		indicators[#indicators + 1] = CLONE_ENTRY
		say("hud clone registered: indicator " .. cloneIdx .. " (0-based) = " .. HUD_SHORT .. " with init " .. CLONE_ENTRY[2] .. " (stock init " .. CLONE_ORIG .. "), strokes x" .. tostring(K) .. " (fuzz x" .. tostring(FUZZ) .. ", shader line x" .. tostring(LINEK) .. ", text thick " .. tostring(TEXTK) .. "), camera fov " .. tostring(FOV) .. " deg -> overlay size " .. tostring(SIZE) .. ", purposes BAKE; " .. #indicators .. " indicators in all")
	end
	if strike_on then   -- appended LAST: every index above (the camera, the clone) is unchanged
		local sf = io.open(D .. "gc_cam_s.lua", "r")
		if sf then
			sf:close()
			indicators[#indicators + 1] = {"ccGunCamera", D .. "gc_cam_s.lua", nil}
			say("strike: registered ccGunCamera indicator " .. (#indicators - 1) .. " (0-based): render_target 9 (mfd9), gc_role STRIKE, init " .. D .. "gc_cam_s.lua; " .. #indicators .. " indicators in all")
		else
			say("strike: NOT registered: gc_cam_s.lua is not readable in the probe folder (re-run install.ps1 -Stage2F18 / -Stage2F16)")
		end
	end
	if ext_n > 0 then   -- ini strike_on: EXT1 (mfd9), EXT2 (mfd10), appended after everything above so no earlier index moves; EXT2 is independent of EXT1 (a failure of one leaves the other)
		if strike_on then
			say("ext: strike_on = " .. ext_n .. " ignored: cam_probe = 1 (the probe wins, the external cameras are not registered)")
		else
			for i = 1, ext_n do
				local ef = io.open(D .. "gc_cam_e" .. i .. ".lua", "r")
				if ef then
					ef:close()
					indicators[#indicators + 1] = {"ccGunCamera", D .. "gc_cam_e" .. i .. ".lua", nil}
					say("ext: registered ccGunCamera indicator " .. (#indicators - 1) .. " (0-based): render_target " .. (8 + i) .. " (mfd" .. (8 + i) .. "), gc_role EXT" .. i .. ", init " .. D .. "gc_cam_e" .. i .. ".lua; " .. #indicators .. " indicators in all")
				else
					say("ext: EXT" .. i .. " NOT registered: gc_cam_e" .. i .. ".lua is not readable in the probe folder (re-run install.ps1 -Stage2F18 -Strike)")
				end
			end
		end
	end
else
	cloneIdx = -1
	say("dofile cannot read the probe folder, nothing registered: " .. tostring(err))
	if strike_on then say("strike: NOT registered: the probe folder is not readable (see above)") end
	if ext_n > 0 and not strike_on then say("ext: NOT registered: the probe folder is not readable (see above)") end
end
GC_PING = nil
local okc, errc = pcall(write_cfg)
if not okc then say("gc_hud_index.lua step failed: " .. tostring(errc)) end
