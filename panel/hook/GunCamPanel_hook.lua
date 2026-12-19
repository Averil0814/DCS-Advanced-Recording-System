-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCamPanel_hook.lua -- DCS GameGUI hook: in-game settings panel for GunCam (DCS Advanced Recording System).
-- Window + HTML page (CEF WebViewWidget, Scripts\GunCam\panel\web\index.html) + ini writer (panel\lua\gc_ini.lua). The window is hidden with a hidden skin + 1x1 instead of setVisible(false), closed deferred, with lockAllMouseInput and an edQuery bridge.
-- Install (install.ps1 -Panel): this file -> Saved Games\DCS\Scripts\Hooks\GunCamPanel_hook.lua, panel\lua\*.lua -> Scripts\GunCam\panel\lua\, panel\web\** -> Scripts\GunCam\panel\web\.
-- Open / close: ctrl+shift+F7, plus any guncam.ini "panel_open = <key>" lines (see panel\lua\gc_hotkey.lua) (LCtrl+LShift+R = GunCam recording) or create <writedir>guncam_panel_open.txt. Log prefix "GunCamPanel " in dcs.log.
-- Contract with GunCam_hook.lua (read lazily, every time: either hook may load first, either may be absent):
--   package.loaded.GUNCAM_BRIDGE (also the global GUNCAM_BRIDGE, but a Hooks file may have its own globals) = { mod = <dcs_guncam module or nil>, cfg = <the main hook's live cfg table>, ini_path = <guncam.ini>, log = <function> }
--   mod.preview(rt_name, path, max_px [, x0, y0, x1, y1]): the dll saves a thumbnail PNG of that render target next frame (rt_name "test" = a gradient that changes every call); the optional normalized crop rectangle
--   (0..1, origin top left) is used for the GoPro cells of rt "screenColorBuffer" (see GP_PREVIEW; an old dll ignores it). Absent in an old dll.
--   mod.set_cam(role, x, y, z, yaw, pitch, roll, fov) -> bool (role EXT1 | EXT2, body frame, takes effect next frame), mod.strike_view(seconds) (external cameras render, no recording),
--   strike_on = 0 | 1 | 2 (external cameras enabled), ext = { EXT1 = {x,y,z,yaw,pitch,roll,fov}, EXT2 = ... } (values at mission start). Every one may be absent (old dll / old hook).
--   mod.set_gopro(n, x, y, z, yaw, pitch, roll, fov) -> bool (n = 1..3, cockpit GoPro; body frame x forward / y up / z right, ORIGIN = the pilot's default eye point; yaw 0 = forward,
--   positive to the right wing, 180 = aft; pitch up positive; roll right wing down positive; fov = horizontal degrees 10..140).
--   gopro = { n = <GoPros switched on 0..3>, def = { [1] = {x,y,z,yaw,pitch,roll,fov}, [2] = ..., [3] = ... } (factory values) }; the current values are the ini keys gp<n>_pos / _rot / _fov,
--   read from bridge.cfg (strings "x,y,z" / "yaw,pitch,roll" / number). Every one may be absent (old dll / old hook = n 0).
--   bridge.rec_manual("start" | "stop") -> true | false, reason ("off" | "aircraft"); bridge.rec_state() -> recording?, seconds. Both may be absent (old main hook).
-- Queries answered here (page -> Lua, each reply is a JSON object): hello / get (the state) / live / poll / save / kb / close, plus rec {on} -> {ok, rec, secs, reason} (manual recording), poll answers carry rec / rec_s,
--   setCam {role, x,y,z,yaw,pitch,roll,fov}, setCamRec {role, on}, setGoPro {n, x,y,z,yaw,pitch,roll,fov} -> {ok, applied, reason ("off" | "unwired") | err}; none of them writes the ini (the page sends save on release).
-- Nothing here may break the GUI: every callback body is pcall-guarded and every missing piece is logged once and skipped (fail-open).
local TAG = "GunCamPanel"
local HOTKEY = "ctrl+shift+F7"
local KB_LOCK = true            -- lock the sim keyboard while a page text field has focus
local WIN_W, WIN_H, WIN_MARGIN = 900, 640, 40
local PREVIEW_PERIOD, PREVIEW_PX = 0.25, 320   -- ~4 Hz; the page polls at the same rate
local B64_MAX = 1500000         -- bytes: the data-URI fallback refuses a bigger PNG
-- keys GunCam_hook.lua reads from its cfg table on every frame / every fire:
-- writing GUNCAM_BRIDGE.cfg[key] takes effect immediately. Everything else only matters at mission start (the schema in web/app.js marks the same set).
local LIVE = { fire_trigger = true, hotkey = true, seconds = true, release_seconds = true, aircraft_only = true, post_fx_level = true }
local CAM_KEYS = { "x", "y", "z", "yaw", "pitch", "roll", "fov" }
local CAM_IDX = { EXT1 = 1, EXT2 = 2 }
local CAM_RT = { mfd9 = true, mfd10 = true }   -- preview render targets of the external cameras: while one is shown, strike_view keeps them rendering
local CAM_POS_MAX, CAM_ANG_MAX, CAM_FOV_MIN, CAM_FOV_MAX, VIEW_PERIOD, VIEW_SECS = 30, 360, 10, 140, 1, 3
-- GoPro preview: the page polls rt gp1..gp3; the dll gets the whole-screen render target and a normalized crop rectangle (x0, y0, x1, y1; 0..1, origin top left) = that GoPro's cell.
-- Layout 2x2: main view top left, GoPro 1 top right, GoPro 2 bottom left, GoPro 3 bottom right. Change the layout HERE only.
local GP_PREVIEW = { gp1 = { "screenColorBuffer", 0.5, 0, 1, 0.5 }, gp2 = { "screenColorBuffer", 0, 0.5, 0.5, 1 }, gp3 = { "screenColorBuffer", 0.5, 0.5, 1, 1 } }
local GP_PREVIEW_PX = 480
local GP_POS_MAX = 1.5   -- cockpit scale: +/-1.5 m around the pilot's eye point (angles and fov share the limits above)
local FALLBACK_NEEDS = "GunCam panel page could not be loaded: see dcs.log (grep GunCamPanel)"

local S = { sim = false, m = {}, shown = false, kids = {}, wv_gen = 0, wv_try = 0, open_seq = 0, t_poll = -99, seq = 0, t_prev = -99, p_on = false, p_rt = "test", t_view = -99, t_poll_seen = -99,
            mods = {}, logged = {} }

local function say(msg) pcall(function() log.write(TAG, log.INFO, TAG .. " " .. tostring(msg)) end) end
local function say_once(key, msg) if not S.logged[key] then S.logged[key] = true say(msg) end end
local function step(msg, fn, ...) say(msg) return fn(...) end   -- log BEFORE a native call, so the last log line names a crashing call
local function guard(what, fn, ...)
    local ok, e = pcall(fn, ...)
    if not ok then say("ERROR in " .. what .. ": " .. tostring(e):sub(1, 300)) end
    if S.locked and not S.shown then pcall(DCS.unlockMouseInput) S.locked = false end   -- failsafe: locked but window not shown
    return ok, e
end
local function writedir() local wd = (tostring(lfs.writedir() or ""):gsub("\\", "/")) if wd:sub(-1) ~= "/" then wd = wd .. "/" end return wd end
-- read on every use, never cached. package.loaded.GUNCAM_BRIDGE is the one place both hook files share (DCS can give each Hooks file its own globals: a plain global written by GunCam_hook.lua may be invisible here); the global is the fallback
local function bridge()
    local pl = type(package) == "table" and package.loaded
    local b = type(pl) == "table" and pl.GUNCAM_BRIDGE
    if type(b) ~= "table" then b = rawget(_G, "GUNCAM_BRIDGE") end
    return type(b) == "table" and b or nil
end
local function bridge_log(msg) local b = bridge() if b and type(b.log) == "function" then pcall(b.log, "panel: " .. msg) end end
local function ini_path()
    local b = bridge()
    if b and type(b.ini_path) == "string" and b.ini_path ~= "" then return b.ini_path end
    return ((writedir() .. "Scripts/GunCam/guncam.ini"):gsub("/", "\\"))
end
local WEB_DIR = function() return writedir() .. "Scripts/GunCam/panel/web/" end
local PREVIEW_PATH = function() return ((WEB_DIR() .. "preview.png"):gsub("/", "\\")) end

-- modules -------------------------------------------------------------------------------------------------------------
local function need(n)   -- require once; a failed require must not leave half-loaded junk in package.loaded (Lua 5.1 sentinel)
    if type(S.m[n]) == "table" then return S.m[n] end
    if package.loaded[n] ~= nil and type(package.loaded[n]) ~= "table" then package.loaded[n] = nil end
    local before = {}
    for k in pairs(package.loaded) do before[k] = true end
    local ok, m = pcall(require, n)
    ok = ok and type(m) == "table"
    if not ok then
        package.loaded[n] = nil
        for k in pairs(package.loaded) do if not before[k] then package.loaded[k] = nil end end
        say("require " .. n .. " FAIL - " .. tostring(m):sub(1, 160))
    end
    S.m[n] = ok and m or nil
    return S.m[n]
end
local function load_modules()
    local add = ".\\Scripts\\?.lua;.\\Scripts\\UI\\?.lua;.\\Scripts\\DemoScenes\\?.lua;"
    if not string.find(package.path, add, 1, true) then package.path = package.path .. ";" .. add end
    for _, n in ipairs { "Window", "Static", "Button", "Skin", "dxgui", "DCS" } do need(n) end
end
local function load_lua(name)   -- dofile <writedir>Scripts/GunCam/panel/lua/<name> inside pcall; nil when missing or broken (cached)
    if S.mods[name] then return S.mods[name] end
    local path = writedir() .. "Scripts/GunCam/panel/lua/" .. name
    if not lfs.attributes(path) then say_once("miss " .. name, "module missing: " .. path) return nil end
    local ok, m = pcall(dofile, path)
    if ok and type(m) == "table" then S.mods[name] = m return m end
    say_once("bad " .. name, "module " .. name .. " FAIL - " .. tostring(m):sub(1, 200))
    return nil
end

-- state for the page ---------------------------------------------------------------------------------------------------
local function preview_fn()   -- the dll's preview function or nil (old dll / no dll)
    local b = bridge()
    if not b or b.mod == nil then return nil end
    local ok, f = pcall(function() return b.mod.preview end)
    return (ok and type(f) == "function") and f or nil
end

local function cam_fn(name)   -- mod.<name> or nil (old dll / no dll)
    local b = bridge()
    if not b or b.mod == nil then return nil end
    local ok, f = pcall(function() return b.mod[name] end)
    return (ok and type(f) == "function") and f or nil
end
local function num(v) return type(v) == "number" and v == v and v ~= math.huge and v ~= -math.huge and v or nil end   -- finite number or nil

local function cam_state()   -- what the page needs to decide wired / unwired and to fill the external camera controls
    local b = bridge()
    local c = { set = cam_fn("set_cam") ~= nil, recset = cam_fn("set_cam_rec") ~= nil, n = 0, ext = {} }
    if b then
        c.n = num(b.strike_on) or 0
        if type(b.ext) == "table" then
            for role in pairs(CAM_IDX) do
                local e = b.ext[role]
                if type(e) == "table" then
                    local t = {}
                    for _, k in ipairs(CAM_KEYS) do t[k] = num(e[k]) end
                    t.rec = num(e.rec)   -- 0 | 1 at mission start, nil with an older main hook
                    c.ext[role] = t
                end
            end
        end
    end
    return c
end

local function gp_list(v, cnt)   -- "a,b,c" | { a, b, c } | a number (cnt 1) -> array of cnt finite numbers, or nil
    local t = {}
    if type(v) == "string" then
        for w in v:gmatch("[^,]+") do
            local x = num(tonumber((w:gsub("%s", ""))))
            if x == nil then return nil end
            t[#t + 1] = x
        end
    elseif type(v) == "table" then
        for i = 1, cnt do t[i] = num(v[i]) end
    else
        t[1] = num(v)
    end
    if t[cnt + 1] ~= nil then return nil end
    for i = 1, cnt do if t[i] == nil then return nil end end
    return t
end

local function gopro_hide_state()   -- mod.gopro_hide_state() = 0 idle / 1 installing / 2 learning / 3 locked (hidden) / 4 back-off / 5 failed; nil = old dll / not a number
    local f = cam_fn("gopro_hide_state")
    if not f then return nil end
    local ok, v = pcall(f)
    return ok and num(v) or nil
end

local function gopro_out()   -- mod.gopro_out_size(n) = the real mp4 size of GoPro n's latest recording (0, 0 = none yet). Returns {w, h, d} of GoPro 1 (d = another GoPro differs), or nil (old dll / nothing recorded yet / not numbers)
    local f = cam_fn("gopro_out_size")
    if not f then return nil end
    local function size(n) local ok, w, h = pcall(f, n) w, h = ok and num(w) or 0, ok and num(h) or 0 return w > 0 and h > 0 and { w, h } or nil end
    local a = size(1)
    if not a then return nil end
    local d = false
    for n = 2, 3 do local o = size(n) if o and (o[1] ~= a[1] or o[2] ~= a[2]) then d = true end end
    return { w = a[1], h = a[2], d = d }
end

local function postfx_state()   -- mod.postfx_built(): false = this DLL has no post-processing extension (the page hides its controls); nil = an older DLL
    local f = cam_fn("postfx_built")
    if not f then return nil end
    local ok, v = pcall(f)
    if ok then return v and true or false end
    return nil
end

local function gopro_state()   -- the cockpit GoPro part of the state; tables keyed by the STRINGS "1".."3" (partial arrays do not survive JSON)
    local b = bridge()
    local g = { set = cam_fn("set_gopro") ~= nil, n = 0, def = {}, cur = {}, hset = cam_fn("gopro_hide_state") ~= nil, hs = gopro_hide_state(), oset = cam_fn("gopro_out_size") ~= nil, out = gopro_out() }   -- out: the real video size of the latest recording (absent = none yet / old dll)
    if not b then return g end
    g.cells = num(b.gopro_cells)   -- GoPro cells of the monitor layout in force (0..3; read by the main hook when DCS starts); absent = an old main hook
    local bg = b.gopro
    if type(bg) == "table" then
        g.n = num(bg.n) or 0
        g.cells = num(bg.cells) or g.cells
        if type(bg.def) == "table" then
            for n = 1, 3 do
                local d = bg.def[n]
                if type(d) == "table" then
                    local t, all = {}, true
                    for _, k in ipairs(CAM_KEYS) do t[k] = num(d[k]) if t[k] == nil then all = false end end
                    if all then g.def[tostring(n)] = t end
                end
            end
        end
    end
    if type(b.cfg) == "table" then
        for n = 1, 3 do
            local p, r, f = gp_list(b.cfg["gp" .. n .. "_pos"], 3), gp_list(b.cfg["gp" .. n .. "_rot"], 3), gp_list(b.cfg["gp" .. n .. "_fov"], 1)
            if p or r or f then
                local t = {}
                if p then t.x, t.y, t.z = p[1], p[2], p[3] end
                if r then t.yaw, t.pitch, t.roll = r[1], r[2], r[3] end
                if f then t.fov = f[1] end
                g.cur[tostring(n)] = t
            end
        end
    end
    return g
end

local function rec_state()   -- bridge.rec_state() = recording?, seconds since it started. Returns (boolean, seconds | nil), or nil when unknown (no bridge / old main hook / it raised)
    local b = bridge()
    local f = b and b.rec_state
    if type(f) ~= "function" then return nil end
    local ok, on, secs = pcall(f)
    if not ok or type(on) ~= "boolean" then return nil end
    return on, num(secs)
end

local function state()
    local b = bridge()
    local ini = load_lua("gc_ini.lua")
    local path = ini_path()
    local file, exists = {}, false
    if ini then
        local text = ini.read(path)
        exists = text ~= nil
        file = ini.parse(text or "")
    end
    local live = {}
    if b and type(b.cfg) == "table" then
        for k in pairs(LIVE) do local v = b.cfg[k] if type(v) == "number" then live[k] = v end end
    end
    local okc, cam = pcall(cam_state)
    if not okc then say_once("cam_state", "cam_state raised: " .. tostring(cam):sub(1, 160)) bridge_log("cam_state raised: " .. tostring(cam):sub(1, 160)) cam = nil end
    local okg, gopro = pcall(gopro_state)
    if not okg then say_once("gopro_state", "gopro_state raised: " .. tostring(gopro):sub(1, 160)) bridge_log("gopro_state raised: " .. tostring(gopro):sub(1, 160)) gopro = nil end
    return { ver = 1, cam = cam, gopro = gopro, postfx = postfx_state(), open_seq = S.open_seq, bridge = b ~= nil, mod = (b ~= nil and b.mod ~= nil), pfn = preview_fn() ~= nil, ini_ok = ini ~= nil, ini_exists = exists,
             ini_path = path, file = file, live = live, hotkey = HOTKEY, err = S.err }
end

-- window ---------------------------------------------------------------------------------------------------------------
local function kb(on)   -- keyboard lock, driven by the page (focus in / out of a text field); every window-closing path calls kb(false)
    on = on == true and KB_LOCK
    if on == (S.kb == true) then return end
    S.kb = on
    say("keyboard lock: " .. (on and "on" or "off"))
    if on then pcall(DCS.lockAllKeyboardInput) else pcall(DCS.unlockKeyboardInput, true) end
end
local function set_shown(b)
    local w = S.win
    local tag = b and "show: " or "hide: "
    if b then
        step(tag .. "setBounds full", w.setBounds, w, S.bx, S.by, S.bw, S.bh)
        w:setVisible(true)
        if S.skin_def then w:setSkin(S.skin_def) end
        step(tag .. "setHasCursor(true)", w.setHasCursor, w, true)
        for _, k in ipairs(S.kids) do k:setVisible(true) end
    else
        step(tag .. "children invisible", function() for _, k in ipairs(S.kids) do k:setVisible(false) end end)   -- BEFORE shrinking
        if S.skin_hid then w:setSkin(S.skin_hid) end
        step(tag .. "setHasCursor(false)", w.setHasCursor, w, false)
        step(tag .. "setBounds 1x1", w.setBounds, w, 0, 0, 1, 1)
    end
    S.shown = b
    if b and not S.locked then S.locked = pcall(DCS.lockAllMouseInput) end
    if not b and S.locked then pcall(DCS.unlockMouseInput) S.locked = false end
    say("mouse input " .. (S.locked and "LOCKED" or "free") .. ", " .. (b and "shown" or "hidden") .. ": bounds " .. table.concat({ w:getBounds() }, ","))
end
local function hide(why)
    say("hide via " .. tostring(why))
    kb(false)
    if S.win and S.shown then set_shown(false) end
    if S.locked then pcall(DCS.unlockMouseInput) S.locked = false end
end
local function request_hide(why)   -- from any mouse / page callback: run later from onSimulationFrame (dxgui callMouseCallbacks_ crash)
    S.pend, S.pend_why = "hide", why
    say("close requested via " .. tostring(why))
end

-- webview ---------------------------------------------------------------------------------------------------------------
local function wv_loaded(how)
    if S.wv_ok then return end
    S.wv_ok = true
    say("webview loaded " .. tostring(S.wv_dir) .. "index.html OK - " .. how .. ", try " .. S.wv_try)
end
local function wv_dirs()   -- absolute Saved Games path in both slash styles (the installer puts the page there)
    local fwd = WEB_DIR()
    local bs = fwd:gsub("/", "\\")
    local c = { fwd }
    if bs ~= fwd then c[#c + 1] = bs end
    return c
end
local function wv_destroy()   -- the ONLY place the webview is removed (called from onSimulationFrame, never from a widget callback)
    local wv = S.wv
    if not wv then return end
    kb(false)
    S.wv, S.wv_ok = nil, false
    for i, k in ipairs(S.kids) do if k == wv then table.remove(S.kids, i) break end end
    step("webview teardown: removeWidget", S.win.removeWidget, S.win, wv)
    step("webview teardown: destroy", function() wv:destroy() end)
end
local function build_fallback()   -- minimal dxgui UI, only when no mount dir works: a message and a Close button
    if S.fb then return end
    S.fb = true
    local St, B, Sk = S.m.Static, S.m.Button, S.m.Skin
    if not (St and B and Sk) then return end
    pcall(function()
        local info = St.new(FALLBACK_NEEDS)
        pcall(function() info:setSkin(Sk.staticSkin()) end)
        info:setBounds(8, 8, math.max(100, S.bw - 40), 24)
        S.win:insertWidget(info)
        S.kids[#S.kids + 1] = info
        local btn = B.new("Close")
        pcall(function() btn:setSkin(Sk.buttonSkin()) end)
        btn:setBounds(8, 40, 160, 32)
        btn.onChange = function() request_hide("fallback Close button") end
        S.win:insertWidget(btn)
        S.kids[#S.kids + 1] = btn
        info:setVisible(S.shown == true)
        btn:setVisible(S.shown == true)
    end)
end

local H   -- cmd handlers, below

local function wv_start()   -- next candidate mount dir; sets S.wv_failed when none is left
    local WV = need("WebViewWidget")
    S.wv_why = S.wv_why or {}
    if not WV then S.wv_failed = true say("webview FAIL - require WebViewWidget failed") build_fallback() return end
    S.wv_dirs = S.wv_dirs or wv_dirs()
    S.wv_try = S.wv_try + 1
    local dir = S.wv_dirs[S.wv_try]
    if not dir then
        S.wv_failed = true
        say("webview FAIL - no mount dir worked: " .. table.concat(S.wv_why, " / "))
        build_fallback()
        return
    end
    if not lfs.attributes(dir .. "index.html") then
        S.wv_why[#S.wv_why + 1] = "no index.html in " .. dir
        say("webview try " .. S.wv_try .. " skipped: " .. S.wv_why[#S.wv_why])
        return wv_start()
    end
    S.wv_gen = S.wv_gen + 1
    local gen = S.wv_gen
    S.wv_ok, S.wv_hello, S.wv_t0, S.wv_dir = false, false, nil, dir
    say("webview try " .. S.wv_try .. ": WebViewWidget.new('GunCamPanel" .. gen .. "', '" .. dir .. "', 'index.html')")
    local ok, wv = pcall(WV.new, "GunCamPanel" .. gen, dir, "index.html")
    if not (ok and wv) then
        S.wv_why[#S.wv_why + 1] = "new() raised " .. tostring(wv):sub(1, 80)
        say("webview try " .. S.wv_try .. " " .. S.wv_why[#S.wv_why])
        return wv_start()
    end
    wv:setBounds(0, 0, S.wv_w, S.wv_h)
    S.win:insertWidget(wv, 0)
    S.wv = wv
    S.kids[#S.kids + 1] = wv
    wv:setVisible(S.shown == true)
    say("webview inserted: widget count " .. S.win:getWidgetCount() .. ", bounds " .. table.concat({ wv:getBounds() }, ","))
    local function cbk(what, f) local ok2, e = pcall(f) if not ok2 then say("ERROR in " .. what .. ": " .. tostring(e):sub(1, 200)) end end
    cbk("onPageLoaded", function() wv:onPageLoaded(function(...)
        if gen ~= S.wv_gen then return end
        wv_loaded("onPageLoaded event")
    end) end)
    cbk("onMountFailed", function() wv:onMountFailed(function()
        if gen ~= S.wv_gen then return end
        S.wv_why[#S.wv_why + 1] = "onMountFailed " .. dir
        say(S.wv_why[#S.wv_why])
        S.pend_wv = "onMountFailed"   -- retried from onSimulationFrame
    end) end)
    cbk("edQueryCallback", function() wv:edQueryCallback(function(qid, req, persistent)
        if gen ~= S.wv_gen then return true end
        req = tostring(req)
        local js = load_lua("gc_json.lua")
        local okd, d = false, nil
        if js then okd, d = pcall(js.decode, req) end
        local h = okd and type(d) == "table" and type(d.cmd) == "string" and H[d.cmd]
        if not h then
            say("unknown or malformed request: " .. req:sub(1, 120))
            pcall(wv.edQueryFailure, wv, qid, -1, "unknown cmd")
            return true
        end
        local okh, r = pcall(h, qid, d)
        if not okh then
            say("ERROR in handler " .. d.cmd .. ": " .. tostring(r):sub(1, 200))
            pcall(wv.edQueryFailure, wv, qid, -2, "lua error")
        else
            local oke, s = pcall(js.encode, type(r) == "table" and r or { ok = true })
            if oke then pcall(wv.edQuerySuccess, wv, qid, s) else pcall(wv.edQueryFailure, wv, qid, -3, "encode error") end
        end
        return true
    end) end)
end

-- preview ---------------------------------------------------------------------------------------------------------------
local CH = {}
do
    local a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
    for i = 0, 63 do CH[i] = a:sub(i + 1, i + 1) end
end
local function b64(s)   -- plain base64 (gsub drives the loop in C)
    local pad = (3 - #s % 3) % 3
    local r = (s .. string.rep("\0", pad)):gsub("...", function(c)
        local x, y, z = c:byte(1, 3)
        local n = x * 65536 + y * 256 + z
        return CH[math.floor(n / 262144)] .. CH[math.floor(n / 4096) % 64] .. CH[math.floor(n / 64) % 64] .. CH[n % 64]
    end)
    return pad > 0 and (r:sub(1, #r - pad) .. string.rep("=", pad)) or r
end

local function read_png_b64()   -- the fallback transport: the dll's PNG as base64 (cached per preview seq + size)
    local path = PREVIEW_PATH()
    local size = lfs.attributes(path, "size")
    if not size then return nil, "no preview file yet" end
    if size > B64_MAX then return nil, "preview file too big" end
    local key = S.seq .. "|" .. size
    if S.b64c and S.b64c.key == key then return S.b64c.v end
    local f = io.open(path, "rb")
    if not f then return nil, "cannot open preview file" end
    local data = f:read("*a")
    f:close()
    if not data or #data == 0 then return nil, "empty preview file" end
    S.b64c = { key = key, v = b64(data) }
    return S.b64c.v
end

local function view_tick(now)   -- external camera selected on the page: ask the dll to render them (no recording) about once a second; nothing else starts them from here
    if not CAM_RT[S.p_rt] or now - S.t_view < VIEW_PERIOD then return end
    S.t_view = now
    local f = cam_fn("strike_view")
    if not f then return end
    local ok, e = pcall(f, VIEW_SECS)
    if not ok then
        say_once("strike_view", "strike_view raised: " .. tostring(e):sub(1, 120))
        if not S.logged.strike_view_b then S.logged.strike_view_b = true bridge_log("strike_view raised: " .. tostring(e):sub(1, 120)) end
    end
end

local function preview_tick(now)   -- called from onSimulationFrame; not called while the sim is paused (the page says so)
    if not (S.shown and S.p_on) or now - S.t_poll_seen > 2 then return end   -- only while the window is up and the page is polling
    view_tick(now)
    if now - S.t_prev < PREVIEW_PERIOD then return end
    S.t_prev = now
    local f = preview_fn()
    if not f then return end
    local g, ok, e = GP_PREVIEW[S.p_rt]
    if g then ok, e = pcall(f, g[1], PREVIEW_PATH(), GP_PREVIEW_PX, g[2], g[3], g[4], g[5], tonumber(S.p_rt:sub(3)))   -- 8th = GoPro number: the dll shows that cell's grab (gphide) whole, else the crop; an old dll ignores the extra arguments (whole picture)
    else ok, e = pcall(f, S.p_rt, PREVIEW_PATH(), PREVIEW_PX) end
    if ok then S.seq = S.seq + 1 S.perr = nil
    else S.perr = tostring(e):sub(1, 120) say_once("preview " .. S.perr, "preview(" .. S.p_rt .. ") raised: " .. S.perr) end
end

-- page commands: each handler returns a table, which is answered as JSON ---------------------------------------------------------
H = {}
function H.kb(q, r) kb(r.on == true and S.shown) return { ok = true } end
function H.hello(q, r)
    if r.first then kb(false) end   -- a (re)loaded page has no focused field
    S.wv_hello = true
    wv_loaded("page js hello")
    local hk = tostring(r.w) .. "x" .. tostring(r.h) .. " dpr=" .. tostring(r.dpr)
    if hk ~= S.hello_key then S.hello_key = hk say("page hello " .. hk) end
    return state()
end
function H.get() return state() end
function H.close() request_hide("page close") return { ok = true } end

function H.live(q, r)   -- an edit of a live key: straight into the main hook's cfg table (nothing written to disk)
    local k, v = r.key, num(r.value)
    if type(k) ~= "string" or not LIVE[k] or not v then return { ok = false, applied = false, reason = "not a live key" } end
    local b = bridge()
    if not (b and type(b.cfg) == "table") then return { ok = true, applied = false, reason = "bridge missing" } end
    b.cfg[k] = v
    return { ok = true, applied = true }
end

local function clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end
function H.setCam(q, r)   -- {cmd="setCam", role="EXT1"|"EXT2", x,y,z,yaw,pitch,roll,fov} -> {ok, applied, reason | err}
    local role = r.role
    if type(role) ~= "string" or not CAM_IDX[role] then return { ok = false, err = "bad role" } end
    local v = {}
    for _, k in ipairs(CAM_KEYS) do
        v[k] = num(r[k])
        if v[k] == nil then return { ok = false, err = "bad " .. k } end
    end
    for _, k in ipairs { "x", "y", "z" } do v[k] = clamp(v[k], -CAM_POS_MAX, CAM_POS_MAX) end
    for _, k in ipairs { "yaw", "pitch", "roll" } do v[k] = clamp(v[k], -CAM_ANG_MAX, CAM_ANG_MAX) end
    v.fov = clamp(v.fov, CAM_FOV_MIN, CAM_FOV_MAX)
    local b = bridge()
    local f = cam_fn("set_cam")
    if not f then return { ok = true, applied = false, reason = "unwired" } end
    if (num(b.strike_on) or 0) < CAM_IDX[role] then return { ok = true, applied = false, reason = "off" } end
    local okc, res = pcall(f, role, v.x, v.y, v.z, v.yaw, v.pitch, v.roll, v.fov)
    if not okc then
        local m = "set_cam raised: " .. tostring(res):sub(1, 120)
        say_once("set_cam", m)
        if not S.logged.set_cam_b then S.logged.set_cam_b = true bridge_log(m) end
        return { ok = false, err = "set_cam failed" }
    end
    if res == false then return { ok = false, err = "set_cam refused" } end
    return { ok = true, applied = true }
end

function H.setGoPro(q, r)   -- {cmd="setGoPro", n=1..3, x,y,z,yaw,pitch,roll,fov} -> {ok, applied, reason | err}; nothing is written to the ini
    local n = num(r.n)
    if not n or n ~= math.floor(n) or n < 1 or n > 3 then return { ok = false, err = "bad n" } end
    local v = {}
    for _, k in ipairs(CAM_KEYS) do
        v[k] = num(r[k])
        if v[k] == nil then return { ok = false, err = "bad " .. k } end
    end
    for _, k in ipairs { "x", "y", "z" } do v[k] = clamp(v[k], -GP_POS_MAX, GP_POS_MAX) end
    for _, k in ipairs { "yaw", "pitch", "roll" } do v[k] = clamp(v[k], -CAM_ANG_MAX, CAM_ANG_MAX) end
    v.fov = clamp(v.fov, CAM_FOV_MIN, CAM_FOV_MAX)
    local b = bridge()
    local f = cam_fn("set_gopro")
    if not f then return { ok = true, applied = false, reason = "unwired" } end
    local g = b and b.gopro
    if (type(g) == "table" and num(g.n) or 0) < n then return { ok = true, applied = false, reason = "off" } end
    local okc, res = pcall(f, n, v.x, v.y, v.z, v.yaw, v.pitch, v.roll, v.fov)
    if not okc then
        local m = "set_gopro raised: " .. tostring(res):sub(1, 120)
        say_once("set_gopro", m)
        if not S.logged.set_gopro_b then S.logged.set_gopro_b = true bridge_log(m) end
        return { ok = false, err = "set_gopro failed" }
    end
    if res == false then return { ok = false, err = "set_gopro refused" } end
    return { ok = true, applied = true }
end

function H.setCamRec(q, r)   -- {cmd="setCamRec", role="EXT1"|"EXT2", on=0|1} -> {ok, applied, reason | err}; the switch takes effect from the next weapon release
    local role, on = r.role, r.on
    if type(role) ~= "string" or not CAM_IDX[role] then return { ok = false, err = "bad role" } end
    if on ~= 0 and on ~= 1 then return { ok = false, err = "bad on" } end
    local b = bridge()
    local f = cam_fn("set_cam_rec")
    if not f then return { ok = true, applied = false, reason = "unwired" } end
    if (num(b.strike_on) or 0) < CAM_IDX[role] then return { ok = true, applied = false, reason = "off" } end
    local okc, res = pcall(f, role, on)
    if not okc then
        local m = "set_cam_rec raised: " .. tostring(res):sub(1, 120)
        say_once("set_cam_rec", m)
        if not S.logged.set_cam_rec_b then S.logged.set_cam_rec_b = true bridge_log(m) end
        return { ok = false, err = "set_cam_rec failed" }
    end
    if res == false then return { ok = false, err = "set_cam_rec refused" } end
    return { ok = true, applied = true }
end

function H.rec(q, r)   -- {cmd="rec", on=true|false} -> {ok, rec, secs, reason}: manual recording start / stop through the main hook (same function as its hotkey, but not bound to ini hotkey); reason: "off" | "aircraft" | "unwired" | "error"
    if r.on ~= true and r.on ~= false then return { ok = false, reason = "bad on" } end
    local b = bridge()
    local f = b and b.rec_manual
    if type(f) ~= "function" then return { ok = false, reason = "unwired" } end
    local okc, ok, why = pcall(f, r.on and "start" or "stop")
    if not okc then
        local m = "rec_manual raised: " .. tostring(ok):sub(1, 120)
        say_once("rec_manual", m)
        if not S.logged.rec_manual_b then S.logged.rec_manual_b = true bridge_log(m) end
        return { ok = false, reason = "error" }
    end
    local on, secs = rec_state()
    return { ok = ok == true, rec = on, secs = secs, reason = (ok ~= true) and tostring(why or "error") or nil }
end

function H.save(q, r)   -- the Save button: only the changed keys, ini rewritten by gc_ini (temp file + rename, .panelbak)
    local ini = load_lua("gc_ini.lua")
    if not ini then return { ok = false, err = "gc_ini.lua missing or broken (reinstall GunCam)" } end
    if type(r.changes) ~= "table" then return { ok = false, err = "no changes" } end
    local ch = {}
    for k, v in pairs(r.changes) do if type(v) == "string" then ch[k] = v end end
    local path = ini_path()
    local ok, info = ini.save(path, ch)
    if not ok then
        say("save FAIL " .. path .. ": " .. tostring(info))
        bridge_log("save FAIL: " .. tostring(info))
        return { ok = false, err = tostring(info) }
    end
    local msg = "saved " .. path .. ": rewrote [" .. table.concat(info.written, ",") .. "], added to GC_PANEL [" .. table.concat(info.appended, ",") .. "]"
    if info.changed then say(msg) bridge_log(msg) end
    local b = bridge()   -- the EXT position files follow the saved ext<n>_pos now (the next cockpit load reads them)
    if b and type(b.sync_ext_pos) == "function" then pcall(b.sync_ext_pos) end
    return { ok = true, changed = info.changed, written = info.written, appended = info.appended, bak = info.bak or "" }
end

function H.poll(q, r)   -- 4 Hz from the page: preview switch / render target / transport, answered with the preview counter (+ the PNG as base64 in the fallback transport)
    S.t_poll_seen = DCS.getRealTime()
    S.p_on = r.on == true
    if type(r.rt) == "string" and r.rt:match("^[%w_]+$") and #r.rt <= 40 then S.p_rt = r.rt end
    local out = { seq = S.seq, rt = S.p_rt, open_seq = S.open_seq, shown = S.shown, bridge = bridge() ~= nil, pfn = preview_fn() ~= nil, err = S.perr, hs = gopro_hide_state(), out = gopro_out() }   -- hs / out: the GoPro-hide status and the real video size, shown live on the GoPro page
    out.rec, out.rec_s = rec_state()   -- the true recording state (hotkey / trigger / release / panel all count); absent = unknown (old main hook / no bridge)
    if r.mode == "data" and out.pfn and S.p_on then
        local d, why = read_png_b64()
        out.b64, out.why = d, why
    end
    return out
end

-- hotkey: registered on BOTH the UI window and a pristine 1x1 window that is never shown / hidden / resized (the UI window can stop receiving the hotkey after a show / hide cycle).
-- Whichever fires first wins; a duplicate within 0.4 s is ignored.
local function toggle(src)
    local now = DCS.getRealTime()
    say("hotkey fired on " .. src .. " window, shown=" .. tostring(S.shown))
    if S.t_hk and now - S.t_hk < 0.4 then say("hotkey ignored (duplicate)") return end
    S.t_hk = now
    guard("hotkey", function() if S.shown then hide("hotkey") else S.open("hotkey") end end)
end

-- guncam.ini "panel_open = <key>" lines: extra open / close keys (Ctrl+Shift+F7 stays built in, never touched).
-- one input layer (GC_kb), one action id per line, polled with Input.getInputActions only while a key is bound; re-read within ~2 s of the ini changing, and at every mission start.
local KB_LAYER, A_OPEN, MAX_OPEN = "GC_kb", 888300, 4   -- action ids 888300..888303 (pick a range other DCS mods do not use)
local function tn(In, f) local fn = In[f] if type(fn) ~= "function" then return "n/a" end local ok, r = pcall(fn) return ok and tostring(r) or "err" end

local function bind_opens(layer, opens)   -- every line -> its own action id on every matching device; returns the number of combos
    local In, U = S.m.Input, S.m["Input.Utils"]
    local okd, devs = pcall(In.getDevices)
    devs = okd and type(devs) == "table" and devs or {}
    local kbt, mst = tn(In, "getKeyboardDeviceTypeName"), tn(In, "getMouseDeviceTypeName")
    local total, reformed = 0, {}
    for i, spec in ipairs(opens) do
        local oke, ev = pcall(U.getInputEvent, spec.key)
        if not (oke and tonumber(ev)) then
            say('ini: bad key "' .. spec.text .. '" (unknown key name "' .. spec.key .. '"; keyboard: F11 A Space ...; joystick: JOY_BTN1 ...), line ignored')
        else
            local n = 0
            for _, dname in ipairs(devs) do
                local _, ty = pcall(In.getDeviceTypeName, dname)
                local isk, ism = tostring(ty) == kbt or tostring(dname) == "Keyboard", tostring(ty) == mst or tostring(dname) == "Mouse"
                local match
                if spec.joy then match = not isk and not ism and (not spec.dev or tostring(dname):lower():find(spec.dev:lower(), 1, true) ~= nil) else match = isk end
                if match then
                    local okid, id = pcall(In.getDeviceId, dname)
                    if okid then
                        local refs
                        if not spec.joy and #spec.mods > 0 then
                            refs = {}
                            for _, mname in ipairs(spec.mods) do
                                local okm, mev = pcall(U.getInputEvent, mname)
                                if okm and tonumber(mev) then
                                    local rk = tostring(id) .. ":" .. tostring(mev)
                                    if not reformed[rk] then reformed[rk] = true pcall(In.addReformer, layer, mev, id, nil) end
                                    refs[#refs + 1] = { key = mev, deviceId = id }
                                end
                            end
                        end
                        local oka = pcall(In.addKeyCombo, layer, ev, id, refs, A_OPEN + i - 1, nil, -(A_OPEN + i - 1))
                        if oka then n = n + 1 end
                    end
                end
            end
            total = total + n
            if n == 0 then say('ini: bad key "' .. spec.text .. '" (no ' .. (spec.joy and "joystick-type device" .. (spec.dev and (' containing "' .. spec.dev .. '"') or "") or "keyboard") .. " matches), line ignored") end
        end
    end
    return total
end

local function kb_unbind()
    if not S.kbon then return end
    S.kbon = false
    local In = S.m.Input
    if In then pcall(In.deleteLayer, KB_LAYER) end
end

local function kb_bind(opens)
    local In, U = need("Input"), need("Input.Utils")
    if not (In and U) then say("ini: Input / Input.Utils missing, no extra hotkey (" .. HOTKEY .. " still works)") return end
    kb_unbind()
    pcall(In.deleteLayer, KB_LAYER)   -- stale one from a previous run
    if not pcall(In.createLayer, KB_LAYER) then say("ini: createLayer failed, no extra hotkey (" .. HOTKEY .. " still works)") return end
    if bind_opens(KB_LAYER, opens) == 0 then pcall(In.deleteLayer, KB_LAYER) return end
    pcall(In.setTopLayer, KB_LAYER)
    S.kbon = true
end

local function kb_check(force)   -- mission start (force) and every 2 s: re-read guncam.ini when mtime / size changed; no panel_open line = no extra key
    local path = ini_path()
    local oka, at = pcall(lfs.attributes, path)
    local mod = (oka and type(at) == "table") and (tostring(at.modification) .. ":" .. tostring(at.size)) or "none"
    if not force and mod == S.ini_mod then return end
    S.ini_mod = mod
    local hk = load_lua("gc_hotkey.lua")
    if not (hk and hk.iniParse and hk.iniRead) then say("ini: gc_hotkey.lua missing, no extra hotkey") return end
    local text = ""
    if mod ~= "none" then
        local t, why = hk.iniRead(path)
        if not t then say("ini unreadable: " .. tostring(why):sub(1, 120)) return end
        text = t
    end
    local r = hk.iniParse(text, MAX_OPEN)
    for _, e in ipairs(r.errs) do say('ini: bad key "' .. e.text .. '" (' .. e.why .. "), line ignored") end
    local list = {}
    for _, o in ipairs(r.opens) do list[#list + 1] = o.text end
    if #r.opens == 0 then kb_unbind() else kb_bind(r.opens) end
    say("ini loaded: panel_open=" .. (#list > 0 and table.concat(list, " | ") or "(none)") .. " + " .. HOTKEY .. (S.kbon and "" or (#list > 0 and " (none could be bound)" or "")))
end

local function poll_input()   -- one getInputActions per frame, only while an ini key is bound; a key press = the same toggle as the built-in hotkey (0.4 s duplicate guard inside)
    local In = S.m.Input
    if not In then return end
    local ok, acts = pcall(In.getInputActions)
    if not (ok and type(acts) == "table") then return end
    for _, a in ipairs(acts) do
        local id = type(a) == "table" and a.action
        if type(id) == "number" and id >= A_OPEN and id < A_OPEN + MAX_OPEN then   -- down only (up is negative)
            if S.kb == true then say("ini key ignored (page text field has focus)") else toggle("ini key") end
        end
    end
end

local function build_window()
    local W, Sk = need("Window"), need("Skin")
    if not W then say("window FAIL - missing Window") return end
    local sw, sh = 1920, 1080
    local dx = S.m.dxgui
    if dx and dx.GetWindowSize then
        local ok, a, b = pcall(dx.GetWindowSize)
        if ok and tonumber(a) and tonumber(b) and a > 200 and b > 200 then sw, sh = a, b end
    end
    S.sw, S.sh = sw, sh
    S.bw, S.bh = math.min(WIN_W, sw - 2 * WIN_MARGIN), math.min(WIN_H, sh - 2 * WIN_MARGIN)
    S.bx, S.by = math.floor((sw - S.bw) / 2), math.floor((sh - S.bh) / 2)
    say("screen " .. sw .. "x" .. sh .. ", window " .. S.bw .. "x" .. S.bh .. " at " .. S.bx .. "," .. S.by)
    S.win = W.new(S.bx, S.by, S.bw, S.bh, "GunCam Settings")
    S.skin_def = S.win:getSkin()
    local ok, sk = pcall(function() return Sk.windowSkinChatMin() end)
    S.skin_hid = ok and sk or nil
    if not ok then say("Skin.windowSkinChatMin FAIL - " .. tostring(sk):sub(1, 160)) end
    S.win.onClose = function() request_hide("window X") end
    S.win:addHotKeyCallback("escape", function() if S.shown then guard("escape", hide, "escape") end end)   -- keyboard callback, not inside a mouse dispatch: hide directly
    S.win:addHotKeyCallback(HOTKEY, function() toggle("UI") end)
    S.win:setVisible(true)
    set_shown(false)
    local okh, eh = pcall(function()
        S.hk = W.new(0, 0, 1, 1, "")
        if S.skin_hid then S.hk:setSkin(S.skin_hid) end
        S.hk:setHasCursor(false)
        S.hk:addHotKeyCallback(HOTKEY, function() toggle("pristine") end)
        S.hk:setVisible(true)
    end)
    if not okh then say("pristine hotkey window FAIL - " .. tostring(eh):sub(1, 160)) end
    say("hotkey window created (press " .. HOTKEY .. ")")
end

function S.open(why)
    say("open via " .. why)
    if not S.win then build_window() end
    if not S.win then return end
    S.open_seq = S.open_seq + 1
    set_shown(true)   -- first: the webview is sized from the real client area of the full-size window
    if not S.wv_w then
        local ok, cw, ch = pcall(S.win.getClientRectSize, S.win)
        if ok and tonumber(cw) and tonumber(ch) and cw > 200 and ch > 200 then S.wv_w, S.wv_h = cw, ch else S.wv_w, S.wv_h = S.bw - 16, S.bh - 40 end
        say("page area " .. S.wv_w .. "x" .. S.wv_h)
    end
    if S.wv_gen == 0 and not S.wv_failed then guard("webview start", wv_start) end
end

-- callbacks ---------------------------------------------------------------------------------------------------------------
local cb = {}
function cb.onSimulationStart()
    guard("onSimulationStart", function()
        S.sim = true
        S.trigger = lfs.writedir() .. "guncam_panel_open.txt"
        load_modules()
        if not S.win then build_window() end   -- once per DCS session: later missions reuse the window
        guard("ini", kb_check, true)   -- guncam.ini panel_open keys (re-bound at every mission start)
        say("ready: trigger file " .. S.trigger)
    end)
end
function cb.onSimulationStop()
    guard("onSimulationStop", function()
        S.sim, S.pend, S.pend_wv, S.p_on = false, nil, nil, false
        hide()
    end)
end
function cb.onSimulationFrame()
    guard("onSimulationFrame", function()
        if not (S.sim and S.trigger) then return end
        if S.pend then local a = S.pend S.pend = nil if a == "hide" then hide(S.pend_why) end end   -- deferred out of the GUI mouse / page callback
        if S.pend_wv then   -- webview retry: widget removal / creation happens here, never inside a widget callback
            local why = S.pend_wv
            S.pend_wv = nil
            say("webview next candidate (" .. tostring(why) .. ")")
            guard("webview teardown", wv_destroy)
            guard("webview start", wv_start)
        end
        if S.kbon then guard("ini key poll", poll_input) end   -- one getInputActions per frame, only while a panel_open key is bound
        local now = DCS.getRealTime()
        if now - (S.t_ini or -99) >= 2 then S.t_ini = now guard("ini", kb_check, false) end   -- guncam.ini changes apply within ~2 s
        preview_tick(now)
        if now - S.t_poll < 1 then return end   -- 1 s poll: trigger file, page watchdog
        S.t_poll = now
        local there = lfs.attributes(S.trigger) ~= nil
        if there and not S.trig_seen then
            S.trig_seen = true
            local ok, e = pcall(os.remove, S.trigger)
            if not ok then say("could not delete trigger file: " .. tostring(e)) end
            if S.shown then hide("trigger file") else S.open("trigger file") end
        elseif not there then S.trig_seen = false end
        if S.wv and not S.wv_hello and S.shown then   -- the page's JS never said hello: next mount dir
            if not S.wv_t0 then S.wv_t0 = now
            elseif now - S.wv_t0 > 8 then S.wv_why[#S.wv_why + 1] = "8 s without js hello (onPageLoaded " .. tostring(S.wv_ok) .. ") " .. tostring(S.wv_dir) S.pend_wv = "timeout" end
        end
    end)
end

pcall(DCS.setUserCallbacks, cb)
say("hook loaded (skeleton) bridge=" .. tostring(bridge() ~= nil))
