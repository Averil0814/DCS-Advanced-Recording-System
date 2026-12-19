-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam hook: records a HUD gun-camera mp4 when the player fires (any aircraft). Installed by install.ps1
-- as Saved Games\DCS\Scripts\Hooks\GunCam_hook.lua; settings in Saved Games\DCS\Scripts\GunCam\guncam.ini; native module
-- Saved Games\DCS\Scripts\GunCam\dcs_guncam.dll (Lua C module: init/trigger/stop/status/shutdown/key_down).
-- Trigger: the player's FIRST-stage trigger binding (resolved per aircraft from DCS's own Input.Data module, else from Saved Games\DCS\Config\Input\<unit>\*\*.diff.lua;
-- joystick buttons polled with joy_down, keyboard / mouse with key_down). Pressed = trigger(), held = extended every poll.
-- Fallback when no binding is found: net.dostring_in("export") reads LoGetPayloadInfo(): cannon shells + sum of Stations[].count; any decrease = fired.
-- The same export call also returns the vertical G for the post-processing extension.
-- Any error: logged to Logs\guncam.log and this hook disables itself for the rest of the session. It never throws into DCS.
local TAG = "GunCam"
local VERSION = "DCS Advanced Recording System v0.1"   -- the only place the version string is defined
local VK_LCONTROL, VK_LSHIFT, VK_R = 0xA2, 0xA0, 0x52
local POLL = 1 / 30         -- seconds (real time) between button polls / post-fx updates
local PAYLOAD_POLL = 0.1    -- seconds between export reads (payload + G)
local MANUAL_SECONDS = 3600 -- hotkey recording length; pressing the hotkey again stops it

local function writedir() return (lfs and lfs.writedir and lfs.writedir()) or "" end
local DIR = writedir() .. [[Scripts\GunCam\]]
local LOG = writedir() .. [[Logs\guncam.log]]
local PROBE_DIR = writedir() .. [[GunCam\probe]]
local LAB_FILE, LAB_MAX = DIR .. [[probe\arg_lab.txt]], 16   -- ini arg_lab = 1: command file / command cap of the live argument lab, see lab_step()

local function say(msg)
    pcall(function()
        local f = io.open(LOG, "a")
        if f then f:write(os.date("%Y-%m-%d %H:%M:%S "), TAG, " ", msg, "\n") f:close() end
    end)
end

-- Global handed to the settings-panel hook (GunCamPanel_hook.lua, install.ps1 -Panel). One table for the whole session: the fields are refreshed in place, never replaced.
-- mod = the dll's function table (nil until it is loaded), cfg = the table the recorder runs on (same reference), ini_path = the installed guncam.ini, log = this file's log function.
GUNCAM_BRIDGE = { mod = nil, cfg = nil, ini_path = DIR .. "guncam.ini", log = say }
-- DCS may give every Hooks file its own global table (the panel hook then cannot see a plain global written here): the SAME table is also published as package.loaded.GUNCAM_BRIDGE, the one table all hook files share
if type(package) == "table" and type(package.loaded) == "table" then package.loaded.GUNCAM_BRIDGE = GUNCAM_BRIDGE end

-- read inside the export environment; answer "shells|stationcount|G" or "" when the player is not in an aircraft
local EXPORT_CODE = [[
local p = LoGetPayloadInfo and LoGetPayloadInfo()
if type(p) ~= "table" then return "" end
local n = 0
if type(p.Stations) == "table" then for _, s in pairs(p.Stations) do n = n + (s.count or 0) end end
return tostring(p.Cannon and p.Cannon.shells or 0) .. "|" .. tostring(n)
]]

local DEFAULTS = { enabled = 1, size = 512, fps = 15, high_fps = 0, bitrate = 5000000, seconds = 10,
                   crop_cx = 0.5, crop_cy = 0.5, crop_h = 0.5, post_fx = 1, post_fx_level = 0.045, fire_trigger = 1, hotkey = 1,
                   preroll = 3, trigger_guid = "", trigger_button = 0,
                   rt_probe = 0, rt_names = "mfd0,render_target_1", rt_watch = "", rt_secs = 5,   -- rt_*: render-target options, off unless the ini says rt_probe = 1
                   inject = 0, vt_probe = 0, force_mode = 0,   -- inject = 1 / vt_probe = 1: aircraft-specific injection options, see boot_inject() below
                   keep_rolling = 0, rt_fps = 30, render_outside = 0,   -- vt_probe only: keep the gun camera frames coming (rate rt_fps) / render the RT in F2 too, see boot_inject()
                   rt_crc = "", rt_crc_secs = 1, rec_source = "screen", rt_gamma = 2.2, probe_autorec = 0,   -- rt_crc: hash this render target every rt_crc_secs (log); rec_source: "screen" or a render target name (mfd8), frames get ^(rt_gamma/2.2); probe_autorec: one test recording 20 s after the mission start
                   inject_aircraft = "F16",   -- "F16" or "F18": which aircraft the injection targets
                   diag = 0,   -- diag = 1: per-second diagnostic log lines
                   rt_every_frame = 0, rt_every_frame_delay = 20,   -- rt_every_frame = 1: see every_frame_step() (DCS "avionics MFD every frame" switch, runtime only; delay = seconds after the mission start)
                   hud_clone = 0, hud_asp = 1.2, hud_set_secs = 40,   -- hud_clone = 1: thick-stroke HUD overlay in the camera render target (gc_inject.lua registers it); hud_asp = camera aspect; hud_set_secs = length of the recording cycle
                   rec_extra = "", rec_extra_fx = 0,   -- rec_extra = "RT[:label],..." (<= 6, no spaces; "" or "none" = off): one extra mp4 per render target next to the HUD one, named <hud name>-<label>.mp4; rec_extra_fx = 1: also apply the post effect / gunfire shake to them
                   aircraft_only = 0,   -- 1: record only while the player flies the aircraft inject_aircraft names (F18 -> FA-18C_hornet); any other type behaves like "no aircraft" (no trigger / release / hotkey / rt_every_frame)
                   release_seconds = 0,   -- > 0: a drop of the pylon / station count (Stations[].count only, not the cannon rounds) starts / extends a recording of that many seconds, with or without a trigger binding
                   strike_on = 0,   -- 0 = external cameras off; 1 = EXT1 (mfd9), 2 = EXT1 + EXT2 (mfd10): a weapon release records them (<hud name>-EXT1.mp4 ...) for strike_seconds; cam_probe = 1 wins over it
                   -- pose of each external camera in the AIRCRAFT BODY frame (the ONE place these defaults live; the dll has none): pos = x,y,z metres from the model origin (x forward, y up, z right), rot = yaw,pitch,roll degrees
                   -- (yaw + toward the right wing, pitch + up, roll + right wing down, applied in that order), fov = horizontal degrees (10..140), rec = 1: a release records this camera. NO SPACES inside pos / rot.
                   -- The default positions are estimates for the F/A-18C: EXT1 sits 1.5 m aft of the origin and 1.6 m under it, looking aft and 35 deg down; EXT2 sits 1.5 m forward, looking forward and 25 deg down.
                   ext1_pos = "-1.5,-1.6,0", ext1_rot = "180,-35,0", ext1_fov = 70, ext1_rec = 1,
                   ext2_pos = "1.5,-1.6,0", ext2_rot = "0,-25,0", ext2_fov = 70, ext2_rec = 1,
                   -- cockpit GoPro cameras (MonitorSetup layout Config\MonitorSetup\Advanced_Recording_System_GoPro_full.lua, install.ps1 -GoPro): gopro_cams = 0 (off) .. 3 = how many GoPro cells get the pose below at every mission start (mod.set_gopro).
                   -- pose in the AIRCRAFT BODY frame, origin = the pilot's default eye point: pos = x,y,z metres (x forward, y up, z right; clamped to +-1.5), rot = yaw,pitch,roll degrees (yaw + right, pitch + up, roll + right wing down), fov = horizontal degrees (10..140). NO SPACES inside pos / rot.
                   -- gopro_cams is clipped to the GoPro cells of the monitor layout DCS started with (options.lua multiMonitorSetup; markers 1.01 / 1.02 / 1.03 in the layout file, counted when this hook loads): a 1-cell layout never uses more than 1, a layout without cells none (log line `gopro: gopro_cams = .. clipped to ..`).
                   gopro_cams = 0,
                   -- gopro_rec = 1 (and gopro_cams >= 1): every recording also writes <hud name>-GP<n>.mp4 for the first gopro_cams cells, each a crop of the engine render target screenColorBuffer (the MonitorSetup GoPro layout);
                   -- gp<n>_crop = x0,y0,x1,y1 normalised 0..1 (origin top left, NO SPACES), the defaults are the panel preview's rectangles. 0 = nothing changes (the init call is the same as before).
                   gopro_rec = 0,
                   -- GoPro mp4 quality, only read with gopro_rec = 1 and used by the GP files alone: gopro_bitrate = Mbps (1..80; 0 / absent / out of range = automatic, scaled by the output pixels),
                   -- gopro_max_height = output height cap in pixels (0 = no cap: the file is as big as the crop, i.e. the source pixels; else 240..2160, made even; anything else = 0), gopro_fps = 15 / 24 / 30 / 60 (anything else = 30; the GP files' own frame rate, independent of fps / high_fps).
                   -- The three are sent to init() only when they differ from automatic / 0 / 30. gopro_rec, gopro_cams, these three and gp<n>_crop are also read again from the ini before every NEW recording (gopro_live_step), see there.
                   gopro_bitrate = 0, gopro_max_height = 0, gopro_fps = 30,
                   -- gopro_hide = 1 (default): the three GoPro cells are hidden from the screen and recorded from separate textures; 0 = the cells stay on screen and the recorder crops the screen. Sent to the dll at the mission start
                   -- (only when it differs from what the dll has) and again before every NEW recording when the ini value changed (gopro_live_step); the arg_lab command `gphide 0|1` switches it at once.
                   gopro_hide = 1,
                   gp1_crop = "0.5,0,1,0.5", gp2_crop = "0,0.5,0.5,1", gp3_crop = "0.5,0.5,1,1",
                   gp1_pos = "0.10,0.20,0", gp1_rot = "0,-30,0", gp1_fov = 125,   -- GP1: above the head, looking forward and down
                   gp2_pos = "-0.25,0.12,-0.20", gp2_rot = "10,-10,0", gp2_fov = 80,   -- GP2: behind the left shoulder
                   gp3_pos = "0.50,-0.20,-0.15", gp3_rot = "164,23,0", gp3_fov = 100,   -- GP3: front left below, looking back up at the face
                   gopro_head = 0,   -- 1 (F/A-18C, needs inject = 1; read once at DCS start): the GoPro view also shows the pilot's head (see boot_inject()); 0 = off
                   gopro_visor = 0,   -- 1 (F/A-18C, needs inject = 1; read once at DCS start): hides the visor sprite in the GoPro view (see boot_inject()); 0 = off
                   arg_lab = 0,   -- 1 (read once at DCS start): the live cockpit-argument lab, see lab_step(); 0 = no per-frame work at all
                   cam_probe = 0, strike_seconds = 45 }   -- cam_probe = 1: experimental second camera (mfd9): every station-count drop of release_seconds also arms mod.strike_arm(strike_seconds); needs a dll that has them (old build: logged, skipped)

local function read_cfg()
    local c = {}
    for k, v in pairs(DEFAULTS) do c[k] = v end
    GUNCAM_BRIDGE.cfg = c
    local f = io.open(DIR .. "guncam.ini", "r")
    if not f then return c end
    for line in f:lines() do
        local k, v = line:match("^%s*([%w_]+)%s*=%s*([^;#%s]+)")
        if k and type(DEFAULTS[k]) == "string" then c[k] = v
        elseif k and DEFAULTS[k] ~= nil and tonumber(v) then c[k] = tonumber(v) end
    end
    f:close()
    return c
end

local S = { dead = false, live = false, cfg = nil, mod = nil, base = nil, key = nil, t = -1, tp = -99, kdown = false, manual = false,
            binds = {}, bind_key = nil, gf = 0, ptype = "", tk = -99, kfail = 0, t0 = -1, autorec = false, jl = {}, tj = -99, ext_n = 0 }

local function now()
    local ok, t = pcall(DCS.getRealTime)
    return (ok and type(t) == "number") and t or os.clock()
end

-- rt_every_frame: DCS updates the avionics render targets only every SECOND frame unless the graphics option views.cockpit.avionicsMFDEveryFrame is on.
-- This switches it on at runtime (visualizer.avionicsMFDEveryFrame, nothing is written to options.lua) `delay` s after the mission start and puts the user's value back at the mission end.
-- Fail-open: any error is logged and the recording runs as before.
local function every_frame_set(on)
    return pcall(function()
        if type(visualizer) ~= "table" or type(visualizer.avionicsMFDEveryFrame) ~= "function" then error("visualizer.avionicsMFDEveryFrame is not available in this Lua state") end
        visualizer.avionicsMFDEveryFrame(on and true or false)
    end)
end
local function every_frame_user()   -- the user's own option, false when it cannot be read (DCS default)
    local ok, v = pcall(function() return options.views.cockpit.avionicsMFDEveryFrame end)
    return ok and v == true
end
local function every_frame_step(t)
    local c = S.cfg
    if c.rt_every_frame ~= 1 or S.ef_done then return end
    if not S.ef_t0 or S.ef_t0 < 0 then S.ef_t0 = t end
    if t - S.ef_t0 < c.rt_every_frame_delay then return end
    S.ef_done = true
    S.ef_was = every_frame_user()
    local ok, err = every_frame_set(true)
    S.ef_on = ok and not S.ef_was
    say("rt fix: avionicsMFDEveryFrame -> true " .. (ok and "called" or ("FAILED (" .. tostring(err) .. ")")) .. " " .. string.format("%.0f", t - S.ef_t0) .. " s after the mission start (your option: " .. tostring(S.ef_was)
        .. "); compare the `rec src` identical counts and the `rt cadence` lines before / after this line")
end
local function every_frame_restore()
    if not S.ef_on then return end
    S.ef_on = false
    local ok, err = every_frame_set(S.ef_was)
    say("rt fix: avionicsMFDEveryFrame -> " .. tostring(S.ef_was) .. " (your option) " .. (ok and "restored" or ("FAILED (" .. tostring(err) .. ")")))
end

local function shutdown()
    local m = S.mod
    every_frame_restore()
    S.live, S.base, S.key, S.manual, S.kdown, S.binds, S.bind_key, S.gf = false, nil, nil, false, false, {}, nil, 0
    if m then
        pcall(m.stop)
        pcall(m.shutdown)
    end
end

local function die(why)
    say("DISABLED: " .. tostring(why))
    S.dead = true
    shutdown()
end

local function guard(name, fn)
    if S.dead then return end
    local ok, err = pcall(fn)
    if not ok then die(name .. ": " .. tostring(err)) end
end

-- <Saved Games>\DCS\GunCam\<mission date>\GUN-HH-MM-SS.mp4 (mission date: DCS.getCurrentMission().mission.date; falls back to the system date)
local function new_path(tag)
    local date
    pcall(function()
        local m = DCS.getCurrentMission()
        local d = (m.mission or m).date
        date = string.format("%04d-%02d-%02d", d.Year, d.Month, d.Day)
    end)
    date = date or os.date("%Y-%m-%d")
    local root = writedir() .. "GunCam"
    local dir = root .. "\\" .. date
    pcall(lfs.mkdir, root)
    pcall(lfs.mkdir, dir)
    return dir .. "\\" .. os.date("GUN-" .. (tag and (tag .. "-") or "") .. "%H-%M-%S") .. ".mp4"
end

local function recording()
    local ok, st = pcall(S.mod.status)
    return ok and st == "rec"
end

local gopro_live_step   -- defined with the GoPro code below (needs gopro_crop): before every NEW recording the GoPro ini keys are looked at again
local function start_or_extend(seconds, tag)
    local fresh = not recording()
    if fresh and gopro_live_step then   -- a Lua error in the GoPro step must not take the recording (or the whole hook, die) down: the last GoPro settings stay in force
        local run_cfg = GUNCAM_BRIDGE.cfg
        local ok, err = pcall(gopro_live_step)
        GUNCAM_BRIDGE.cfg = run_cfg
        if not ok then say("gopro: live settings step failed (" .. tostring(err) .. "): the previous GoPro settings stay, the recording starts anyway") end
    end
    local path = fresh and new_path(tag) or ""
    S.mod.trigger(path, seconds)
    if fresh then S.rec_t0 = now() end   -- the panel's elapsed readout (rec_state)
end

-- ---- first-stage trigger binding ----
-- Command-name table: the lowest tier that has any binding wins; all bindings of all its commands (every device) are polled. Lowercase Lua patterns.
local TIERS = {
    { "first detent", "first stage", "1st stage", "trigger %- first", "half action" },
    { "gun trigger", "fire gun", "weapon release", "gun fire", "fire cannon", "fire machinegun", "weapon fire", "^trigger$", "trigger button" },
}
local EXCLUDE = { "safety", "select", "lantirn", "antenna", "toggle", "switch" }

local VK = { Space = 0x20, Enter = 0x0D, Tab = 0x09, Escape = 0x1B, Backspace = 0x08, Left = 0x25, Up = 0x26, Right = 0x27, Down = 0x28,
             LCtrl = 0xA2, RCtrl = 0xA3, LShift = 0xA0, RShift = 0xA1, LAlt = 0xA4, RAlt = 0xA5,
             MOUSE_BTN1 = 0x01, MOUSE_BTN2 = 0x02, MOUSE_BTN3 = 0x04, MOUSE_BTN4 = 0x05, MOUSE_BTN5 = 0x06 }
for i = 0, 9 do VK[tostring(i)] = 0x30 + i end
for i = 0, 25 do VK[string.char(65 + i)] = 0x41 + i end
for i = 1, 12 do VK["F" .. i] = 0x6F + i end
for i = 0, 9 do VK["Num" .. i] = 0x60 + i end

local GUID_PAT = "{(%x%x%x%x%x%x%x%x%-%x%x%x%x%-%x%x%x%x%-%x%x%x%x%-%x%x%x%x%x%x%x%x%x%x%x%x)}"

local function tier_of(name)
    name = tostring(name):lower()
    for _, x in ipairs(EXCLUDE) do if name:find(x, 1, true) then return nil end end
    for tier, pats in ipairs(TIERS) do
        for _, pat in ipairs(pats) do if name:find(pat) then return tier end end
    end
end

-- cmds = { { name = "...", combos = { [deviceName] = { { key = "JOY_BTN3", reformers = { "LCtrl" } }, ... } } }, ... }  (the shape Input.Data returns)
local function pick_binds(cmds)
    local best, list = 99, {}
    for _, cmd in ipairs(cmds) do
        local tier = tier_of(cmd.name)
        if tier and tier <= best and type(cmd.combos) == "table" then
            if tier < best then best, list = tier, {} end
            for dev, combos in pairs(cmd.combos) do
                for _, cb in ipairs(combos) do
                    local guid = tostring(dev):match(GUID_PAT)
                    local n = tostring(cb.key):match("^JOY_BTN(%d+)$")
                    local b
                    if guid and n then
                        -- limitation: joystick bindings with modifier buttons are skipped (modifier -> button mapping not resolved)
                        if not (cb.reformers and #cb.reformers > 0) then b = { guid = "{" .. guid .. "}", n = tonumber(n), what = cmd.name } end
                    elseif not guid and VK[cb.key] then
                        local vks, ok = {}, true
                        for _, r in ipairs(cb.reformers or {}) do
                            if VK[r] then vks[#vks + 1] = VK[r] else ok = false end
                        end
                        if ok then vks[#vks + 1] = VK[cb.key] b = { vks = vks, what = cmd.name } end
                    end
                    if b then list[#list + 1] = b end
                end
            end
        end
    end
    return list
end

local function cmds_from_input(ty)   -- DCS's own Input.Data: defaults + the user's diffs, already merged. Returns nil, why when unusable.
    local ok, D = pcall(require, "Input.Data")
    if not (ok and type(D) == "table") then return nil, "Input.Data not loadable: " .. tostring(D) end
    local ok2, name = pcall(D.getProfileNameByUnitName, ty)
    if not (ok2 and name) then return nil, "Input.Data has no profile for " .. ty end
    local ok3, list = pcall(D.getProfileKeyCommands, name)
    if not (ok3 and type(list) == "table") then return nil, "getProfileKeyCommands failed: " .. tostring(list) end
    return list, "Input.Data profile " .. tostring(name)
end

local function pick_folder(folders, ty)
    local exact, shortest, longest
    for _, f in ipairs(folders) do
        if f == ty then exact = f
        elseif f:sub(1, #ty) == ty and (not shortest or #f < #shortest) then shortest = f
        elseif ty:sub(1, #f) == f and (not longest or #f > #longest) then longest = f end
    end
    return exact or shortest or longest
end

local function dir_list(path)
    local out = {}
    pcall(function() for e in lfs.dir(path) do if e ~= "." and e ~= ".." then out[#out + 1] = e end end end)
    return out
end

-- limitation: the file fallback reads only the user's *.diff.lua (added bindings); stock default.lua bindings are not covered.
local function cmds_from_files(ty)
    local root = writedir() .. [[Config\Input\]]
    local folder = pick_folder(dir_list(root), ty)
    if not folder then return nil, "no Config\\Input folder for " .. ty end
    local cmds = {}
    for _, sub in ipairs({ "joystick", "keyboard", "mouse" }) do
        local dir = root .. folder .. "\\" .. sub .. "\\"
        for _, fn in ipairs(dir_list(dir)) do
            local dev = fn:match("^(.*)%.diff%.lua$")
            local f = dev and loadfile(dir .. fn)
            if f then
                setfenv(f, {})
                local ok, diff = pcall(f)
                if ok and type(diff) == "table" and type(diff.keyDiffs) == "table" then
                    for _, d in pairs(diff.keyDiffs) do
                        if type(d.added) == "table" then cmds[#cmds + 1] = { name = d.name, combos = { [dev] = d.added } } end
                    end
                end
            end
        end
    end
    return cmds, "files Config\\Input\\" .. folder
end

local function describe(b) return b.guid and (b.what .. " -> joy " .. b.guid .. " btn " .. b.n) or (b.what .. " -> keys " .. table.concat(b.vks, "+")) end

local function resolve_binds(ty)
    local c = S.cfg
    S.jl = {}   -- joy scan: print the initial state of every bound device again
    local src
    if c.trigger_guid ~= "" and c.trigger_button > 0 then
        S.binds, src = { { guid = c.trigger_guid, n = c.trigger_button, what = "ini override" } }, "ini"
    else
        local cmds, how = cmds_from_input(ty)
        if not cmds then
            say("Input.Data unusable (" .. tostring(how) .. "), reading diff files")
            cmds, how = cmds_from_files(ty)
        end
        S.binds = cmds and pick_binds(cmds) or {}
        src = tostring(how)
    end
    local d = {}
    for _, b in ipairs(S.binds) do d[#d + 1] = describe(b) end
    say(ty .. ": trigger bindings (" .. src .. "): " .. (#d > 0 and table.concat(d, "; ") or "none, falling back to ammo-count detection"))
end

local function binds_pressed()
    local m = S.mod
    for _, b in ipairs(S.binds) do
        if b.guid then
            if m.joy_down(b.guid, b.n) then return true end
        else
            local all = true
            for _, vk in ipairs(b.vks) do if not m.key_down(vk) then all = false break end end
            if all then return true end
        end
    end
    return false
end

-- diagnostic only: logs the pressed buttons of every bound joystick (10 Hz); one `joy scan` line per device at the start and whenever its set of pressed buttons changes.
local function joy_scan(t)
    if t >= S.tj and t - S.tj < 0.1 then return end
    S.tj = t
    local seen = {}
    for _, b in ipairs(S.binds) do
        if b.guid and not seen[b.guid] then
            seen[b.guid] = true
            local d = {}
            for n = 1, 32 do if S.mod.joy_down(b.guid, n) then d[#d + 1] = n end end
            local k = table.concat(d, ",")
            if k ~= S.jl[b.guid] then S.jl[b.guid] = k say("joy scan " .. b.guid .. " down=[" .. k .. "]") end
        end
    end
end

-- (shells, station count, aircraft type, aircraft key) of the player's aircraft, or nil when not in one / unreadable.
-- The key changes with the aircraft so a swap only resets the baseline.
local function read_payload()
    local ok, ans = pcall(net.dostring_in, "export", EXPORT_CODE)
    if not (ok and type(ans) == "string") then return nil end
    local a, b = ans:match("^(%-?[%d%.]+)|(%-?[%d%.]+)$")
    if not a then return nil end
    local ty, id = "", ""
    pcall(function() ty = tostring(DCS.getPlayerUnitType()) id = tostring(DCS.getPlayerUnit()) end)
    return tonumber(a), tonumber(b), ty, ty .. "/" .. id
end

-- ---- external cameras EXT1 / EXT2 (ini strike_on): pose + record switch from the ini, handed to the dll at every mission start ----
local function triple(s)   -- "a,b,c" -> a, b, c (numbers) or nil
    local a, b, c = tostring(s):match("^%s*([%+%-]?[%d%.]+)%s*,%s*([%+%-]?[%d%.]+)%s*,%s*([%+%-]?[%d%.]+)%s*$")
    a, b, c = tonumber(a), tonumber(b), tonumber(c)
    if a and b and c then return a, b, c end
end
-- the values in effect for both cameras (a malformed ini value falls back to the default above, logged); also what GUNCAM_BRIDGE.ext carries
local function ext_values(c)
    local ext = {}
    for n = 1, 2 do
        local p = "ext" .. n .. "_"
        local x, y, z = triple(c[p .. "pos"])
        if not x then say("strike: ini " .. p .. "pos = '" .. tostring(c[p .. "pos"]) .. "' is not x,y,z (numbers, no spaces): default used") x, y, z = triple(DEFAULTS[p .. "pos"]) end
        local yaw, pitch, roll = triple(c[p .. "rot"])
        if not yaw then say("strike: ini " .. p .. "rot = '" .. tostring(c[p .. "rot"]) .. "' is not yaw,pitch,roll (numbers, no spaces): default used") yaw, pitch, roll = triple(DEFAULTS[p .. "rot"]) end
        local fov = tonumber(c[p .. "fov"]) or DEFAULTS[p .. "fov"]
        ext["EXT" .. n] = { x = x, y = y, z = z, yaw = yaw, pitch = pitch, roll = roll, fov = math.max(10, math.min(140, fov)), rec = (tonumber(c[p .. "rec"]) or 1) ~= 0 and 1 or 0 }
    end
    return ext
end

-- The cockpit-Lua side (probe\gc_cam_e1.lua / e2.lua) reads the camera position from probe\gc_ext<n>_pos.txt, one line `x y z` (%.4f, metres, body frame). It must exist BEFORE the cockpit loads, so it is written at DCS start (boot_inject)
-- and again at every mission start (for the next one). Only the first n cameras (strike_on) are written; the same text is not written twice; a write failure is logged once and never raised (e1 / e2.lua then use their built-in defaults).
local ext_pos_sent, ext_pos_failed = {}, false
local function ext_pos_write(ext, n)
    for i = 1, n do
        local e, path = ext["EXT" .. i], DIR .. "probe\\gc_ext" .. i .. "_pos.txt"
        local text = string.format("%.4f %.4f %.4f\n", e.x, e.y, e.z)
        if ext_pos_sent[path] ~= text then
            local f = io.open(path, "w")
            if f then f:write(text) f:close() ext_pos_sent[path] = text
            elseif not ext_pos_failed then ext_pos_failed = true say("strike: cannot write " .. path .. " (the external cameras fall back to the default local position)") end
        end
    end
end
-- The panel's Save calls this (GUNCAM_BRIDGE.sync_ext_pos): the position files follow the ini at once, so the NEXT load of the cockpit Lua (LShift+R) already starts at the saved position.
-- read_cfg() replaces GUNCAM_BRIDGE.cfg (the live table the recorder runs on): put it back. Never raises (the caller is a Save button).
GUNCAM_BRIDGE.sync_ext_pos = function()
    local live = GUNCAM_BRIDGE.cfg
    local ok, err = pcall(function()
        local c = read_cfg()
        local n = c.cam_probe == 1 and 0 or math.max(0, math.min(2, math.floor(c.strike_on)))
        if n > 0 then ext_pos_write(ext_values(c), n) end
    end)
    GUNCAM_BRIDGE.cfg = live
    if not ok then say("strike: sync_ext_pos failed: " .. tostring(err)) end
end
local function ext_apply(m, ext, n)   -- set_cam + set_cam_rec for the n enabled cameras; an old dll without them: logged, skipped
    for i = 1, n do
        local role, e = "EXT" .. i, ext["EXT" .. i]
        if type(m.set_cam) ~= "function" then say("strike: this DLL has no set_cam (old build)") return end
        local ok, r = pcall(m.set_cam, role, e.x, e.y, e.z, e.yaw, e.pitch, e.roll, e.fov)
        say("strike: set_cam " .. role .. " pos=(" .. e.x .. "," .. e.y .. "," .. e.z .. ") rot=(" .. e.yaw .. "," .. e.pitch .. "," .. e.roll .. ") fov=" .. e.fov .. " -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
        if type(m.set_cam_rec) == "function" then
            local ok2, r2 = pcall(m.set_cam_rec, role, e.rec)
            say("strike: set_cam_rec " .. role .. " " .. e.rec .. " -> " .. tostring(ok2 and r2 and true or false) .. ((ok2 and r2) and "" or (" (" .. tostring(ok2 and "refused" or r2) .. ")")))
        else say("strike: this DLL has no set_cam_rec (old build)") end
    end
end

-- ---- cockpit GoPro cameras (ini gopro_cams): pose from the ini, handed to the dll at every mission start ----
local function clampn(v, lo, hi) return math.max(lo, math.min(hi, v)) end
local function gopro_values(c)   -- the poses in effect for GP1..GP3 (a malformed ini value falls back to the default above, logged); also what GUNCAM_BRIDGE.gopro.def carries (called on DEFAULTS)
    local gp = {}
    for n = 1, 3 do
        local p = "gp" .. n .. "_"
        local x, y, z = triple(c[p .. "pos"])
        if not x then say("gopro: ini " .. p .. "pos = '" .. tostring(c[p .. "pos"]) .. "' is not x,y,z (numbers, no spaces): default used") x, y, z = triple(DEFAULTS[p .. "pos"]) end
        local yaw, pitch, roll = triple(c[p .. "rot"])
        if not yaw then say("gopro: ini " .. p .. "rot = '" .. tostring(c[p .. "rot"]) .. "' is not yaw,pitch,roll (numbers, no spaces): default used") yaw, pitch, roll = triple(DEFAULTS[p .. "rot"]) end
        local fov = tonumber(c[p .. "fov"]) or DEFAULTS[p .. "fov"]
        gp[n] = { x = clampn(x, -1.5, 1.5), y = clampn(y, -1.5, 1.5), z = clampn(z, -1.5, 1.5), yaw = yaw, pitch = pitch, roll = roll, fov = clampn(fov, 10, 140) }
    end
    return gp
end
local function gopro_apply(m, gp, n)   -- set_gopro for the n enabled cells, then gopro_enable(1) (marker mode); an old dll without them: logged, skipped
    for i = 1, n do
        local e = gp[i]
        if type(m.set_gopro) ~= "function" then say("gopro: this DLL has no set_gopro (old build)") return end
        local ok, r = pcall(m.set_gopro, i, e.x, e.y, e.z, e.yaw, e.pitch, e.roll, e.fov)
        say("gopro: GP" .. i .. " pose applied pos=(" .. e.x .. "," .. e.y .. "," .. e.z .. ") rot=(" .. e.yaw .. "," .. e.pitch .. "," .. e.roll .. ") fov=" .. e.fov .. " -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    end
    if type(m.gopro_enable) == "function" then
        local ok, r = pcall(m.gopro_enable, 1)
        say("gopro: gopro_enable(1) -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    end
end

-- gphide: S.gh_sent = the last value the dll accepted (nil = never sent = the dll's own default, on), S.gh_ini = the ini value last acted on.
-- S.gh_ini = the ini value last acted on. Fail-open: an old dll without gopro_hide is logged and nothing else changes.
local function gphide_norm(v) return tonumber(v) == 0 and 0 or 1 end
local function gphide_send(v, why)
    local m = S.mod
    if type(m) ~= "table" or type(m.gopro_hide) ~= "function" then say("gphide: this DLL has no gopro_hide (old build): " .. why .. " ignored") return false end
    local ok, r = pcall(m.gopro_hide, v)
    say("gphide: " .. why .. " -> gopro_hide(" .. v .. ") " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    if ok and r then S.gh_sent = v end
    return ok and r
end
-- arg_lab `gphidemain 0..4` (mod.gopro_hide_main): which composite draw (call order) stays on the screen as the main view (0 = automatic); sent when its line is new or changed
local function gphidemain_send(v)
    local m = S.mod
    if type(m) ~= "table" or type(m.gopro_hide_main) ~= "function" then say("gphide: this DLL has no gopro_hide_main (old build): arg_lab: gphidemain " .. v .. " ignored") return false end
    local ok, r = pcall(m.gopro_hide_main, v)
    say("gphide: arg_lab: gphidemain " .. v .. " -> gopro_hide_main(" .. v .. ") " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    return ok and r
end
-- arg_lab `gpsite 0|1|2` (mod.gopro_site): which camera the mouse pick over the stacked GoPro cells uses; sent when its line is new or changed
local function gpsite_send(v)
    local m = S.mod
    if type(m) ~= "table" or type(m.gopro_site) ~= "function" then say("arg_lab: this DLL has no gopro_site (old build): gpsite " .. v .. " ignored") return false end
    local ok, r = pcall(m.gopro_site, v)
    say("arg_lab: gpsite " .. v .. " -> gopro_site(" .. v .. ") " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    return ok and r
end
-- arg_lab `gpoff 0..7` (mod.gopro_off): bit k-1 = GoPro cell k is switched off; `gpoffauto 1` derives the mask from the ini instead (see lab_gpoff_auto). Fail-open: an old dll is logged and nothing else changes.
local function gpoff_send(v, why)
    local m = S.mod
    if type(m) ~= "table" or type(m.gopro_off) ~= "function" then say("arg_lab: this DLL has no gopro_off (old build): " .. why .. " ignored") return false end
    local ok, r = pcall(m.gopro_off, v)
    say("arg_lab: " .. why .. " -> gopro_off(" .. v .. ") " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    return ok and r
end
-- arg_lab `gpoffmode 0|1|2|3` (mod.gopro_off_mode): how a masked GoPro cell is switched off. Memory only; an old dll is logged once.
local function gpoffmode_send(v)
    local m = S.mod
    if type(m) ~= "table" or type(m.gopro_off_mode) ~= "function" then say("arg_lab: this DLL has no gopro_off_mode (old build): gpoffmode " .. v .. " ignored") return false end
    local ok, r = pcall(m.gopro_off_mode, v)
    say("arg_lab: gpoffmode " .. v .. " -> gopro_off_mode(" .. v .. ") " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    return ok and r
end
-- arg_lab `logmute 0|1` / `fpscap 0|10..240` / `framedump 1..600` (mod.log_mute / fps_cap / frame_dump): each sent only when its own line is new or its value changed. An old dll is logged once.
local FLK = { logmute = { fn = "log_mute" }, fpscap = { fn = "fps_cap" }, framedump = { fn = "frame_dump" } }
local function flk_send(verb, v)
    local m = S.mod
    local fn = FLK[verb].fn
    if type(m) ~= "table" or type(m[fn]) ~= "function" then say("arg_lab: this DLL has no " .. fn .. " (old build): " .. verb .. " " .. v .. " ignored") return false end
    local ok, r = pcall(m[fn], v)
    say("arg_lab: " .. verb .. " " .. v .. " -> " .. fn .. "(" .. v .. ") " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
    return ok and r
end
local function gopro_crop(c, n)   -- gp<n>_crop as given when it is four numbers with 0 <= x0 < x1 <= 1 and 0 <= y0 < y1 <= 1, else the default (logged)
    local k = "gp" .. n .. "_crop"
    local a, b, x, y = tostring(c[k]):match("^%s*([%+%-]?[%d%.]+)%s*,%s*([%+%-]?[%d%.]+)%s*,%s*([%+%-]?[%d%.]+)%s*,%s*([%+%-]?[%d%.]+)%s*$")
    a, b, x, y = tonumber(a), tonumber(b), tonumber(x), tonumber(y)
    if a and b and x and y and a >= 0 and a < x and x <= 1 and b >= 0 and b < y and y <= 1 then return string.format("%s,%s,%s,%s", a, b, x, y) end
    say("gopro: ini " .. k .. " = '" .. tostring(c[k]) .. "' is not x0,y0,x1,y1 (0 <= x0 < x1 <= 1, 0 <= y0 < y1 <= 1, no spaces): default used")
    return DEFAULTS[k]
end

-- The GoPro quality keys as init() / mod.gopro_config take them (the same validation at the mission start and live): t gets gopro_rec = 1, gopro_cams, gp<n>_crop, and gopro_bitrate (bits/s) / gopro_max_height / gopro_fps only when
-- they differ from automatic / 0 (no cap) / 30. Returns false and leaves t empty when GoPro recording is off (gopro_rec ~= 1 or gopro_cams < 1).
local function gopro_fill(c, t)
    if not (c.gopro_rec == 1 and c.gopro_cams >= 1) then return false end
    t.gopro_rec, t.gopro_cams = 1, math.min(3, math.floor(c.gopro_cams))
    for n = 1, t.gopro_cams do t["gp" .. n .. "_crop"] = gopro_crop(c, n) end
    local gb, gh = tonumber(c.gopro_bitrate) or 0, tonumber(c.gopro_max_height) or 0
    if gb ~= 0 and not (gb >= 1 and gb <= 80) then say("gopro: ini gopro_bitrate = '" .. tostring(c.gopro_bitrate) .. "' is outside 1..80 (Mbps): automatic") gb = 0 end
    if gh ~= 0 and not (gh >= 240 and gh <= 2160) then say("gopro: ini gopro_max_height = '" .. tostring(c.gopro_max_height) .. "' is outside 0 (no cap) / 240..2160: 0 (no cap, the file is as big as the crop)") gh = 0 end
    gh = 2 * math.floor(gh / 2)
    local gf = tonumber(c.gopro_fps) or 30
    if gf ~= 15 and gf ~= 24 and gf ~= 30 and gf ~= 60 then say("gopro: ini gopro_fps = '" .. tostring(c.gopro_fps) .. "' is not 15 / 24 / 30 / 60: 30") gf = 30 end
    if gb ~= 0 then t.gopro_bitrate = math.floor(gb * 1000000 + 0.5) end   -- bits per second, like `bitrate`
    if gh ~= 0 then t.gopro_max_height = gh end
    if gf ~= 30 then t.gopro_fps = gf end
    return true
end
local function gopro_sig(t) local k = {} for key, v in pairs(t) do k[#k + 1] = key .. "=" .. tostring(v) end table.sort(k) return table.concat(k, ";") end

-- Live GoPro settings. Before every NEW recording (a trigger that starts one; extending a running one asks nothing) the ini is read again; when gopro_rec / gopro_cams / gopro_fps / gopro_max_height / gopro_bitrate /
-- gp<n>_crop differ from what the dll was last given, mod.gopro_config gets the new set and the recording about to start uses it. The dll refuses while a recording runs (then nothing is marked as applied and the next
-- recording asks again). The arg_lab command `gprec <cams> [fps] [maxh] [mbps]` (S.gprec, memory only) overrides cams / fps / max height / Mbps while the ini says gopro_rec = 1; deleting the line puts the ini values back.
-- Not live: the camera poses (gp<n>_pos / rot / fov) are applied for the cells gopro_cams named at the mission start; gopro_head / gopro_visor / the other keys keep their mission-start behaviour.
local GP_RAW = { "gopro_rec", "gopro_cams", "gopro_fps", "gopro_max_height", "gopro_bitrate", "gp1_crop", "gp2_crop", "gp3_crop" }
-- Cells of the DCS MonitorSetup in force (S.gp_cells, 0..3, read ONCE when this hook loads, see gp_layout_detect): the ONE place the GoPro count is clipped to it is gopro_effective (gopro_fill, the live step, S.gp_raw, the pose count and the panel all go through it).
local function gp_clip(cams) return math.min(math.floor(tonumber(cams) or 0), S.gp_cells or 0) end
local function gopro_effective(c)   -- the GoPro ini values with the gprec override on top (only while gopro_rec = 1), gopro_cams clipped to the layout's cells
    local e = {}
    for _, k in ipairs(GP_RAW) do e[k] = c[k] end
    local g = S.gprec
    if g and c.gopro_rec == 1 then
        e.gopro_cams = g.cams
        if g.fps then e.gopro_fps = g.fps end
        if g.maxh then e.gopro_max_height = g.maxh end
        if g.mbps then e.gopro_bitrate = g.mbps end
    end
    local want = tonumber(e.gopro_cams) or 0
    if want > (S.gp_cells or 0) then   -- (a count the ini holds above 3 is clipped to 3 by gopro_fill as before, with N = 3 nothing else changes)
        if S.gp_clipwarn ~= want then
            S.gp_clipwarn = want
            say("gopro: gopro_cams = " .. tostring(e.gopro_cams) .. " clipped to " .. gp_clip(want) .. ": the monitor layout '" .. tostring(S.gp_layout) .. "' has " .. (S.gp_cells or 0) .. " GoPro cell(s)")
        end
        e.gopro_cams = gp_clip(want)
    end
    return e
end
local function gopro_raw(e)   -- what the dll would be given, before validation (so a bad value is not logged again at every recording); GoPro off in any way = "off": edits of the other keys then change nothing
    if not (e.gopro_rec == 1 and (tonumber(e.gopro_cams) or 0) >= 1) then return "off" end
    local k = {}
    for i, key in ipairs(GP_RAW) do k[i] = tostring(e[key]) end
    return table.concat(k, "|")
end
-- GoPro cells of the monitor layout in force: options.lua graphics.multiMonitorSetup names the layout file (value = lower-case file name without .lua), searched in Saved Games\DCS\Config\MonitorSetup (user) and
-- <DCS>\Config\MonitorSetup (stock), the same two places and the same load environment as DCS's own optionsUtils.lua; N = the viewports whose FOV is the marker 1.01 / 1.02 / 1.03 (counted from 1.01 while the markers are consecutive).
-- Read once, at hook load (a layout change restarts DCS). Fail-open: any problem = N 0 and the reason in the log line; nothing is hidden, skipped or raised.
local GP_MARKS = { 1.01, 1.02, 1.03 }
local function gp_layout_name()
    local f = io.open(writedir() .. [[Config\options.lua]], "r")
    local txt = f and f:read("*a")
    if f then f:close() end
    local v = txt and txt:match('%["multiMonitorSetup"%]%s*=%s*"([^"]*)"')
    if v and v ~= "" then return v end
    local ok, g = pcall(function() return options.graphics.multiMonitorSetup end)   -- the in-memory options table, when the file has no such line
    if ok and type(g) == "string" and g ~= "" then return g end
    return "1camera", txt and "options.lua has no multiMonitorSetup" or "options.lua not readable"   -- DCS's own default
end
local function gp_layout_file(name)
    local cd = (type(lfs) == "table" and lfs.currentdir and lfs.currentdir()) or "."
    cd = tostring(cd):gsub("[\\/]+$", "")
    local want = name:lower() .. ".lua"
    for _, dir in ipairs({ writedir() .. [[Config\MonitorSetup\]], cd .. [[\Config\MonitorSetup\]], [[Config\MonitorSetup\]], [[..\Config\MonitorSetup\]] }) do
        for _, fn in ipairs(dir_list(dir)) do if fn:lower() == want then return dir .. fn end end
    end
end
local function gp_layout_count(text)
    local fn, err = loadstring(text, "=monitorsetup")
    if not fn then return nil, "does not parse: " .. tostring(err) end
    local env = { screen = { width = 1, height = 1, aspect = 1 }, math = math }
    setfenv(fn, env)
    local ok, e = pcall(fn)
    if not ok then return nil, "does not run: " .. tostring(e) end
    if type(env.Viewports) ~= "table" then return nil, "has no Viewports" end
    local seen = {}
    for _, vp in pairs(env.Viewports) do
        local fov = type(vp) == "table" and tonumber(vp.FOV)
        if fov then for i, m in ipairs(GP_MARKS) do if math.abs(fov - m) < 0.0005 then seen[i] = true end end end
    end
    local n = 0
    while seen[n + 1] do n = n + 1 end
    return n, (seen[n + 2] or seen[n + 3]) and "GoPro markers after a gap are ignored" or nil
end
local function gp_layout_detect()
    local name, why = gp_layout_name()
    local n, path = 0, gp_layout_file(name)
    if not path then why = (why and (why .. "; ") or "") .. "layout file " .. name .. ".lua not found"
    else
        local f = io.open(path, "r")
        local txt = f and f:read("*a")
        if f then f:close() end
        if not txt then why = path .. " not readable"
        else
            local c, w = gp_layout_count(txt)
            if c then n, why = c, w or why else why = path .. " " .. w end
        end
    end
    S.gp_cells, S.gp_layout, S.gp_clipwarn = n, name, nil
    local ini = read_cfg()
    say("layout: '" .. name .. "' N=" .. n .. " | ini cams=" .. tostring(ini.gopro_cams) .. " | effective " .. gp_clip(ini.gopro_cams) .. (why and (" | " .. why) or ""))
end
local ini_len, ini_warned, ini_short = 0, nil, nil  -- size of the last good ini read / the reason of the last log line (one line per reason in a bad stretch) / size of a read that looked half written
local function ini_usable()   -- read_cfg() answers DEFAULTS (gopro_rec = 0 = "GoPro off") for a missing or half-written ini: for the live step that must read as "no change", not as the user switching GoPro off
    local f = io.open(DIR .. "guncam.ini", "r")
    local txt = f and f:read("*a")
    if f then f:close() end
    local why
    if not txt then why = "cannot be opened"
    elseif #txt == 0 then why = "is empty"
    elseif #txt < ini_len / 2 and not txt:find("gopro_rec", 1, true) and #txt ~= ini_short then why = "is much shorter than at the last good read and has no gopro_rec (half written? the same size at the next recording is taken as the new ini)" end
    ini_short = txt and #txt < ini_len / 2 and not txt:find("gopro_rec", 1, true) and #txt > 0 and #txt or nil   -- the size of a short read: a second read of the same size is the user's own (deliberately slim) ini
    if why then
        if ini_warned ~= why then ini_warned = why say("gopro: guncam.ini " .. why .. ": the GoPro settings stay as they are") end
        return false
    end
    ini_warned = nil
    ini_len = #txt
    return true
end
gopro_live_step = function()
    if S.dead or not S.live or not S.mod or not S.cfg then return end
    if not ini_usable() then return end
    local run_cfg = GUNCAM_BRIDGE.cfg   -- read_cfg replaces GUNCAM_BRIDGE.cfg: the table the recorder runs on is put back
    local ini = read_cfg()
    GUNCAM_BRIDGE.cfg = run_cfg
    local gi = gphide_norm(ini.gopro_hide)
    if gi ~= S.gh_ini then S.gh_ini = gi gphide_send(gi, "ini gopro_hide = " .. gi) end   -- an edit of the ini key wins over an earlier arg_lab `gphide`; no edit = the arg_lab value stays
    local e = gopro_effective(ini)
    local raw = gopro_raw(e)
    if raw == S.gp_raw then return end
    local m, t = S.mod, {}
    gopro_fill(e, t)
    if type(m.gopro_config) ~= "function" then S.gp_raw = raw say("gopro: this DLL has no gopro_config (old build): the GoPro settings are read at the mission start only") return end
    local ok, r, why = pcall(m.gopro_config, t)
    if ok and r then
        S.gp_raw = raw
        for _, k in ipairs(GP_RAW) do S.cfg[k] = e[k] end
        say("gopro: new settings for this recording: " .. (next(t) and gopro_sig(t) or "GoPro off"))
    else
        say("gopro: new settings not applied (" .. tostring(ok and why or r) .. "), asked again at the next recording")
    end
end

-- cam_probe = 1 only (caller checks): arm the Strike Camera for strike_seconds. Fail-open: an old dll without strike_arm, or an error, is only logged; the recording above is unaffected.
local function strike_arm_step()
    local m, secs = S.mod, S.cfg.strike_seconds
    if type(m.strike_arm) ~= "function" then say("strike arm (release): this DLL has no strike_arm (old build)") return end
    local ok, r, e = pcall(m.strike_arm, secs)
    say("strike arm (release): " .. secs .. " s -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and e or r) .. ")")))
end

-- once per export read: baseline, binding resolution on aircraft change, gunfire flag; ammo-count trigger only when no first-stage binding was found
-- Aircraft table: aircraft\<id>.ini, one `key = value` file per supported aircraft (id = ini inject_aircraft; the `ini =` lines in it are install.ps1's, not read here).
-- An unknown / unreadable id falls back to F16.ini (the old default); no F16.ini either = no table: no injection, no aircraft gate.
local AC_CACHE = {}
local function read_aircraft(name)
    local f = name:match("^[%w_%-]+$") and io.open(DIR .. [[aircraft\]] .. name .. ".ini", "r")
    if not f then return nil end
    local t = { id = name }
    for line in f:lines() do
        local k, v = line:gsub(";.*$", ""):match("^%s*([%w_%.]+)%s*=%s*(.-)%s*$")
        if k and k ~= "ini" then t[k] = v end
    end
    f:close()
    if not t.type or not t.device_init then return nil end
    return t
end
local function ac_for(id)
    id = tostring(id)
    local a = AC_CACHE[id]
    if a == nil then
        a = read_aircraft(id)
        if not a then
            a = read_aircraft("F16")
            say(a and ("aircraft: aircraft\\" .. id .. ".ini is missing or invalid, using aircraft\\F16.ini") or ("aircraft: aircraft\\" .. id .. ".ini and aircraft\\F16.ini are missing or invalid: no aircraft table"))
        end
        AC_CACHE[id] = a or false
    end
    return a or nil
end
local function has_head(a) return a ~= nil and (a["head.view"] ~= nil or a["head.skipdraw"] ~= nil) end
-- GoPro head rules of the table, as arg_lab.txt lines (placed in front of the file's own text, see lab_body). head.skipsize = auto: the main viewport's render size = options.lua graphics width x height x the upscaling
-- factor; a `skipsize = WxH` line in guncam.ini wins. Only DLSS + DLSS_PerfQuality 1 = 2/3 (1920x1080 -> 1280x720) is known;
-- any other combination sends no size (the dll then only logs) and logs why. Add rows to extend.
local function head_lines(a)
    if not has_head(a) then return "" end
    local L = {}
    local function add(k) if a["head." .. k] then L[#L + 1] = k .. " " .. a["head." .. k] end end
    add("view") add("skipdraw") add("skiprect") add("skipmode")
    local sz = a["head.skipsize"]
    if sz == "auto" then
        sz = nil
        local f = io.open(DIR .. "guncam.ini", "r")
        if f then
            for line in f:lines() do local x, y = line:match("^%s*skipsize%s*=%s*(%d+)%s*[xX ]%s*(%d+)") if x then sz = x .. " " .. y end end
            f:close()
        end
        if not sz then
            local fo = io.open(writedir() .. [[Config\options.lua]], "r")
            local g = ((fo and fo:read("*a") or ""):match('%["graphics"%]%s*=%s*(%b{})')) or ""
            if fo then fo:close() end
            local w, h = tonumber(g:match('%["width"%]%s*=%s*(%d+)')), tonumber(g:match('%["height"%]%s*=%s*(%d+)'))
            local up, pq = g:match('%["Upscaling"%]%s*=%s*"([^"]*)"') or "", tonumber(g:match('%["DLSS_PerfQuality"%]%s*=%s*(%d+)'))
            local sc = (up == "DLSS" and pq == 1 and 2 / 3) or ((up == "" or up == "OFF") and 1) or nil
            if w and h and sc then sz = math.floor(w * sc + 0.5) .. " " .. math.floor(h * sc + 0.5)
            else say("head: skipsize auto: cannot derive (width " .. tostring(w) .. ", height " .. tostring(h) .. ", Upscaling '" .. up .. "', DLSS_PerfQuality " .. tostring(pq) .. "): no skipsize sent; add `skipsize = WxH` to guncam.ini if guncam.log says the head filter needs it") end
        end
        if sz then say("head: skipsize " .. sz) end
    end
    if sz then L[#L + 1] = "skipsize " .. sz end
    add("skipnth")
    return table.concat(L, "\n") .. "\n"
end
-- aircraft_only = 1 and the player is not in the injected aircraft: everything below treats it like "not in an aircraft"
local function gated()
    local c = S.cfg
    if c.aircraft_only ~= 1 then return false end
    local a = ac_for(c.inject_aircraft)
    return a ~= nil and a.type ~= S.ptype
end

local function payload_step()
    local shells, count, ty, key = read_payload()
    if not shells then S.base, S.key, S.ptype = nil, nil, "" return end   -- not in an aircraft (left the F-16C): kick_step must stop
    S.ptype = ty
    if gated() then S.base, S.key = nil, nil return end   -- wrong aircraft (aircraft_only): same path as above, no baseline, no binding resolve, no trigger
    if S.bind_key ~= key then S.bind_key = key resolve_binds(ty) end
    local b = S.base
    local same = b and S.key == key
    S.base, S.key = { shells, count }, key
    if same and shells < b[1] then S.gf = 1 end
    local fired = same and (shells < b[1] or count < b[2])
    if same and count < b[2] and S.cfg.release_seconds > 0 and not S.manual then   -- store release (any trigger setup): the cannon rounds are not part of this
        start_or_extend(S.cfg.release_seconds)
        if S.cfg.cam_probe == 1 or S.ext_n > 0 then strike_arm_step() end
    end
    -- limitation: jettisoning a tank also lowers a station count and counts as firing; filter by Stations[].weapon level1 if it matters.
    if fired and #S.binds == 0 and not S.manual and S.cfg.fire_trigger == 1 then start_or_extend(S.cfg.seconds) end
end

local function clamp01(x) return x < 0 and 0 or (x > 1 and 1 or x) end

-- post-processing extension inputs: the level input is a constant, post_fx_level (default 0.045; it does nothing without the extension module), not driven by G.
local function post_fx_step(dt)
    S.gf = clamp01(S.gf - dt / 0.5)
    if S.mod.postfx then S.mod.postfx(S.gf, clamp01(S.cfg.post_fx_level)) end
end

-- manual recording: the ONE place that starts / stops it, for the hotkey (action "toggle", src "hotkey") and the panel (GUNCAM_BRIDGE.rec_manual: "start" / "stop", src "panel").
-- The hotkey caller has already checked cfg.hotkey and gated() (hook frame); the panel does not look at cfg.hotkey but a START obeys gated() here. Returns true | false, reason ("off" = hook not running, "aircraft" = gated).
local function manual_rec(action, src)
    if src ~= "hotkey" then
        local why = not (S.live and S.mod) and "off" or (action ~= "stop" and gated()) and "aircraft" or nil   -- a stop is never refused: a running recording must be stoppable after a type change
        if why then say("rec manual: " .. src .. " refused: " .. why) return false, why end
    end
    local rec = recording()
    if action == "toggle" then action = rec and "stop" or "start" end
    if action == "stop" and rec then
        S.mod.stop()
        S.manual = false
        say("rec manual: " .. src .. " stop")
    elseif action == "start" and not rec then
        S.manual = true
        start_or_extend(MANUAL_SECONDS)
        say("rec manual: " .. src .. " start")
    end
    return true
end

local function hotkey_step()
    local m = S.mod
    local down = m.key_down(VK_LCONTROL) and m.key_down(VK_LSHIFT) and m.key_down(VK_R)
    if down and not S.kdown then manual_rec("toggle", "hotkey") end
    S.kdown = down and true or false
end

-- the panel's pair (GunCamPanel_hook.lua, via GUNCAM_BRIDGE): rec_manual("start" | "stop") -> true | false, reason; rec_state() -> recording?, seconds since it started (nil when unknown)
GUNCAM_BRIDGE.rec_manual = function(action) return manual_rec(action, "panel") end
GUNCAM_BRIDGE.rec_state = function()
    if not (S.live and S.mod) then return false end
    local on = recording()
    return on, (on and S.rec_t0) and (now() - S.rec_t0) or nil
end

local function start()
    if S.live then shutdown() end
    S.cfg = read_cfg()
    if S.cfg.enabled ~= 1 then say("enabled=0, off") return end
    if not S.mod then
        local f, err = package.loadlib(DIR .. "dcs_guncam.dll", "luaopen_dcs_guncam")
        if not f then error("dcs_guncam.dll not loadable: " .. tostring(err)) end
        S.mod = f()
        if type(S.mod) ~= "table" then error("luaopen_dcs_guncam returned no table") end
    end
    GUNCAM_BRIDGE.mod = S.mod
    local c = S.cfg
    local icfg = { size = c.size, fps = (c.high_fps == 1) and 30 or c.fps, bitrate = c.bitrate, preroll = c.preroll,
                   crop_cx = c.crop_cx, crop_cy = c.crop_cy, crop_h = c.crop_h, post_fx = c.post_fx, diag = c.diag }
    if c.rt_probe == 1 then   -- probe keys are passed only when switched on: the init call is otherwise unchanged
        icfg.rt_probe, icfg.rt_names, icfg.rt_watch, icfg.rt_secs, icfg.probe_dir = 1, c.rt_names, c.rt_watch, c.rt_secs, PROBE_DIR
        if c.rt_crc ~= "" then icfg.rt_crc, icfg.rt_crc_secs = c.rt_crc, c.rt_crc_secs end
        say("rt_probe=1: saving [" .. c.rt_names .. "], logging sizes of [" .. c.rt_watch .. "] every " .. c.rt_secs .. " s; PNGs to " .. icfg.probe_dir .. "; crc of [" .. c.rt_crc .. "] every " .. c.rt_crc_secs .. " s")
    end
    if c.rec_source ~= "screen" then   -- recorder frames from a render target (the dll starts the probe itself when rt_probe = 0); falls back to the screen crop, logged by the dll
        icfg.rec_source, icfg.rt_gamma = c.rec_source, c.rt_gamma
        say("rec_source=" .. c.rec_source .. " (gamma " .. c.rt_gamma .. "); the dll logs `rec source:` lines, and falls back to the screen crop when the target is not usable")
    end
    if c.rec_extra ~= "" and c.rec_extra ~= "none" then   -- the init call is unchanged while rec_extra is empty
        icfg.rec_extra, icfg.rec_extra_fx = c.rec_extra, c.rec_extra_fx
        say("rec_extra=" .. c.rec_extra .. " (fx " .. c.rec_extra_fx .. "): one extra mp4 per target next to the HUD one; the dll logs `rec extra:` / `rec outputs:` / `rec done:` lines")
    end
    S.gprec = nil
    S.gp_raw = gopro_raw(gopro_effective(c))   -- what the dll is given now; the live step (before each new recording) compares against it
    local gpt = {}
    local ec = gopro_effective(c)   -- gopro_cams clipped to the layout's cells (logged when it is)
    if gopro_fill(ec, gpt) then   -- the init call is unchanged otherwise
        for k, v in pairs(gpt) do icfg[k] = v end
        say("gopro_rec=1: GP1..GP" .. icfg.gopro_cams .. " recorded as <hud name>-GP<n>.mp4, crops of screenColorBuffer (" .. icfg.gp1_crop .. (icfg.gopro_cams > 1 and ("; " .. icfg.gp2_crop) or "") .. (icfg.gopro_cams > 2 and ("; " .. icfg.gp3_crop) or "") .. "); the dll logs `rec gopro:` lines")
    end
    if c.release_seconds > 0 then say("release_seconds=" .. c.release_seconds .. ": a drop of the station count starts / extends a recording of that many seconds") end
    S.ext_n = math.max(0, math.min(2, math.floor(c.strike_on)))   -- external cameras actually on (cam_probe = 1 wins: the probe's own camera is the only one registered)
    if S.ext_n > 0 and c.cam_probe == 1 then say("strike_on = " .. S.ext_n .. " ignored: cam_probe = 1 (the probe wins, the external cameras are not registered)") S.ext_n = 0 end
    if S.ext_n > 0 then
        icfg.strike_on = S.ext_n
        say("strike_on=" .. S.ext_n .. ": external cameras " .. (S.ext_n > 1 and "EXT1 (mfd9) + EXT2 (mfd10)" or "EXT1 (mfd9)") .. " record a weapon release for " .. c.strike_seconds .. " s (needs release_seconds > 0); the dll logs `rec extra:` / `strike:` lines")
    end
    local ok, err = S.mod.init(icfg)
    if not ok then error("init failed: " .. tostring(err)) end
    S.live, S.t, S.tp, S.gf, S.t0, S.autorec = true, -1, -99, 0, -1, false
    S.ef_t0, S.ef_done, S.ef_on = -1, false, false
    S.head_on = c.gopro_head == 1 and c.inject == 1 and has_head(ac_for(c.inject_aircraft))   -- the aircraft table's head rules need the lab even when the ini never asked for it
    if c.arg_lab == 1 or S.head_on then S.lab, S.headtxt = nil, nil end
    if c.arg_lab == 1 then say("arg_lab = 1: live argument lab on, commands from " .. LAB_FILE) end
    if S.head_on then say("head rules: from aircraft\\" .. ac_for(c.inject_aircraft).id .. ".ini (gopro_head = 1)" .. (c.arg_lab == 1 and "" or ", the live argument lab runs for them")) end
    say("started (fire_trigger=" .. c.fire_trigger .. " hotkey=" .. c.hotkey .. " preroll=" .. c.preroll .. ")")
    GUNCAM_BRIDGE.strike_on = S.ext_n   -- the panel reads these two (values in effect; ext holds both cameras, only the first strike_on of them are applied)
    GUNCAM_BRIDGE.ext = ext_values(c)
    if S.ext_n > 0 then ext_apply(S.mod, GUNCAM_BRIDGE.ext, S.ext_n) ext_pos_write(GUNCAM_BRIDGE.ext, S.ext_n) end
    local gp_n = math.max(0, math.min(3, math.floor(ec.gopro_cams)))   -- cockpit GoPro cells that get a pose (the panel reads n, cells and def)
    GUNCAM_BRIDGE.gopro = { n = gp_n, cells = S.gp_cells or 0, layout = S.gp_layout, def = gopro_values(DEFAULTS) }
    if gp_n > 0 then gopro_apply(S.mod, gopro_values(c), S.gp_cells) end   -- every cell the layout has gets its pose (3 for a 3-cell layout, as before; none beyond the layout): raising gopro_cams later must not record a cell with the layout's default camera
    S.gh_ini = gphide_norm(c.gopro_hide)
    if S.gh_ini ~= (S.gh_sent or 1) then gphide_send(S.gh_ini, "ini gopro_hide = " .. S.gh_ini .. " at the mission start") end   -- the dll starts on, and a send of 1 would also skip its settle time: only a real difference is sent
    if c.cam_probe == 1 then   -- Strike Camera probe: the dll starts its own schedule (a dll without it: logged, skipped)
        if type(S.mod.cam_probe) ~= "function" then say("cam_probe: this DLL has no cam_probe (old build)")
        else
            local okp, ep = pcall(S.mod.cam_probe, 1, PROBE_DIR)
            say(okp and "cam_probe: started" or ("cam_probe: call failed: " .. tostring(ep)))
        end
    end
end

-- ---- aircraft injection (ini inject = 1 / vt_probe = 1; with both 0 none of this runs) ----
-- 1. At load time of this hook, BEFORE any mission builds its cockpit: load the dll. The aircraft's Cockpit\Scripts\device_init.lua gets
--    `if indicators then dofile(probe/gc_inject.lua) end` appended in memory (no aircraft file is edited). The ini is read once per DCS start for this.
-- 2. vt_probe = 1: the dll hooks the gun camera object (force_mode / keep_rolling / render_outside, see guncam_vt.cpp); refused unless the module build matches. Without force_mode it only logs.
-- 3. While the player flies the injected aircraft: raise the engine event "gun_cam_start" every KICK_PERIOD s; the gun camera draws only after it.
-- Targets: path substrings are lowercase with forward slashes.
local KICK_PERIOD = 5       -- the camera keeps drawing 10 s after a start event, so 5 s keeps it on
local function boot_inject()
    local c = read_cfg()
    if c.inject ~= 1 and c.vt_probe ~= 1 then return end
    local bn = c.cam_probe == 1 and 0 or math.max(0, math.min(2, math.floor(c.strike_on)))   -- same rule as start(): the external cameras that will exist
    if bn > 0 then ext_pos_write(ext_values(c), bn) end   -- before any cockpit loads: gc_cam_e<n>.lua reads it
    local f, err = package.loadlib(DIR .. "dcs_guncam.dll", "luaopen_dcs_guncam")
    if not f then say("inject: dcs_guncam.dll not loadable: " .. tostring(err)) return end
    local m = f()
    if type(m) ~= "table" or not m.inject then say("inject: this dcs_guncam.dll has no inject()") return end
    S.mod = m   -- start() reuses it
    GUNCAM_BRIDGE.mod = m
    local a = c.inject == 1 and ac_for(c.inject_aircraft)
    if c.inject == 1 and not a then say("inject: OFF (no aircraft table: aircraft\\" .. tostring(c.inject_aircraft) .. ".ini and aircraft\\F16.ini are missing or invalid)") end
    if a then
        local probe = (DIR .. [[probe\gc_inject.lua]]):gsub("\\", "/")
        local fam = a.hud_family   -- F16 / none: the plain chunk; any other family names the code path in probe\gc_*.lua through GC_AC
        local chunk = (fam and fam ~= "F16" and fam ~= "none") and ('if indicators then GC_AC = "' .. fam .. '" dofile("' .. probe .. '") end') or ('if indicators then dofile("' .. probe .. '") end')
        local targets = { { match = a.device_init, chunk = chunk } }
        -- gopro_head = 1 (aircraft with a mainpanel_init in its table): the main panel chunk is a guarded dofile of probe/gc_mainpanel.lua (editable without restarting DCS).
        -- Plain Lua only (the main panel state has no pcall / setmetatable): io.open decides whether the file exists (no io = dofile directly); a missing file logs one line and does nothing else.
        if c.gopro_head == 1 and a.mainpanel_init then
            local mp = (DIR .. [[probe\gc_mainpanel.lua]]):gsub("\\", "/")
            targets[#targets + 1] = { match = a.mainpanel_init,
                chunk = 'do local p = "' .. mp .. '" local f = io and io.open and io.open(p, "r") if f then f:close() dofile(p) elseif io and io.open then if log and log.write and log.INFO then log.write("GC_PROBE", log.INFO, "gopro_head: " .. p .. " is missing, nothing applied") end else dofile(p) end end' }
        elseif c.gopro_head == 1 then
            say("inject: gopro_head = 1 ignored: aircraft\\" .. a.id .. ".ini has no mainpanel_init (inject_aircraft = " .. tostring(c.inject_aircraft) .. ")")
        end
        -- gopro_visor = 1 (aircraft with a shape entry in its table): device_init gets one more statement that mounts Scripts/GunCam/shape, where install.ps1 puts a copy of the visor model with its visibility range moved out of reach (probe/make_visor_blank.py).
        -- 0 / absent = chunk untouched.
        local visor = false
        if c.gopro_visor == 1 and a.shape then
            local shape = (DIR .. "shape"):gsub("\\", "/")
            local function lg(msg) return 'if log and log.write and log.INFO then log.write("GC_PROBE", log.INFO, "' .. msg .. '") end' end
            targets[1].chunk = chunk .. ' if mount_vfs_model_path then mount_vfs_model_path("' .. shape .. '") ' .. lg("gopro_visor: mounted " .. shape) .. ' else ' .. lg("gopro_visor: mount_vfs_model_path not available") .. ' end'
            visor = true
        elseif c.gopro_visor == 1 then
            say("inject: gopro_visor = 1 ignored: aircraft\\" .. a.id .. ".ini has no shape (inject_aircraft = " .. tostring(c.inject_aircraft) .. ")")
        end
        local ok, e = m.inject({ log_path = LOG, targets = targets })
        say(ok and ("inject: lua_load detour installed; appending " .. chunk .. " to the " .. (a.label or a.id) .. " device_init" .. (#targets > 1 and "; gopro_head = 1: appending the guarded dofile of probe/gc_mainpanel.lua to the " .. (a.label or a.id) .. " mainpanel_init" or "") .. (visor and "; gopro_visor = 1: also mounting Scripts/GunCam/shape (shadow visor sprite)" or ""))
                or ("inject: OFF (" .. tostring(e) .. ")"))
    end
    if c.vt_probe == 1 then
        if not m.vt_probe then say("vt_probe: this dcs_guncam.dll has no vt_probe()") return end
        local ok, e = m.vt_probe(c.force_mode, c.keep_rolling, c.rt_fps, c.render_outside, c.hud_clone, c.hud_asp, c.hud_set_secs, c.diag)
        say(ok and ("vt_probe: " .. tostring(e) .. " force_mode=" .. tostring(c.force_mode) .. " keep_rolling=" .. tostring(c.keep_rolling) .. " rt_fps=" .. tostring(c.rt_fps) .. " render_outside=" .. tostring(c.render_outside)
                    .. " hud_clone=" .. tostring(c.hud_clone) .. " hud_asp=" .. tostring(c.hud_asp) .. " hud_set_secs=" .. tostring(c.hud_set_secs) .. " (details in the vt: / hud: / hud set: lines)") or ("vt_probe: OFF (" .. tostring(e) .. ")"))
    end
end

-- probe_autorec = 1: one 10 s test recording 20 s (real time) after the mission start, file name GUN-PROBE-HH-MM-SS.mp4, so the camera can be checked without firing.
-- With hud_clone = 1 it instead films the WHOLE HUD overlay cycle: starts when the dll reports "run", stops when it reports "done", capped at AUTOREC_CAP s.
local AUTOREC_DELAY, AUTOREC_SECONDS, AUTOREC_CAP = 20, 10, 90
local function autorec_cycle(t)
    local m = S.mod
    local ok, st = pcall(function() return m.hud_status and m.hud_status() or "off" end)
    if not ok then st = "off" end
    if S.autorec == false and st == "run" and not recording() then
        S.autorec, S.ar_t = "run", t
        start_or_extend(AUTOREC_CAP, "PROBE")
        say("probe_autorec: recording the whole HUD variant cycle (stops at the end of the last variant, cap " .. AUTOREC_CAP .. " s)")
    elseif S.autorec == "run" and (st == "done" or st == "wait" or st == "off" or t - S.ar_t >= AUTOREC_CAP) then
        pcall(m.stop)
        S.autorec = true
        say("probe_autorec: HUD variant cycle recording stopped (" .. tostring(st) .. ", " .. string.format("%.0f", t - S.ar_t) .. " s)")
    end
end
local function autorec_step(t)
    if S.cfg.probe_autorec ~= 1 or S.autorec == true then return end
    if S.cfg.hud_clone == 1 and S.cfg.vt_probe == 1 then autorec_cycle(t) return end
    if S.t0 < 0 then S.t0 = t end
    if t - S.t0 >= AUTOREC_DELAY and not recording() then   -- a running recording (real trigger) would swallow this one: wait for idle
        S.autorec = true
        start_or_extend(AUTOREC_SECONDS, "PROBE")
        say("probe_autorec: recording " .. AUTOREC_SECONDS .. " s now (" .. AUTOREC_DELAY .. " s after the mission start)")
    end
end

local function kick_step(t)
    if S.cfg.inject ~= 1 or S.kfail >= 3 or not S.mod.event or (ac_for(S.cfg.inject_aircraft) or {}).type ~= S.ptype then return end
    if t < S.tk or t - S.tk >= KICK_PERIOD then
        S.tk = t
        local ok, e = S.mod.event("gun_cam_start")
        if not ok then
            S.kfail = S.kfail + 1
            say("event gun_cam_start failed (" .. S.kfail .. "/3): " .. tostring(e))
        else
            S.kn = (S.kn or 0) + 1
            if S.kn == 1 or S.cfg.diag == 1 then say("event gun_cam_start sent #" .. S.kn .. (type(e) == "number" and (" from thread " .. e) or "") .. " (every " .. KICK_PERIOD .. " s while flying " .. S.ptype .. "); the native probe logs `rt sizes: mfd0=.. mfd9=..` every rt_secs") end
        end
    end
end

-- ---- arg_lab = 1: live cockpit-argument lab (needs the dll's arg_get / arg_set; read once at DCS start) ----
-- Commands live in probe\arg_lab.txt, re-read at most once per second and re-parsed only when the text changed (edit while the mission runs). One per line, `;` starts a comment. Command kinds:
--   watch <arg> / set <arg> <value> / view <arg> <main> <gopro>   cockpit argument access (together at most 16 commands; read order: watches before sets)
--   skipdraw / skiprect / skipmode / skipsize / skipnth / drawcensus / skipcells / skipslots / shadowhold / shadowthr / shadowmax   D3D11 draw filter (mod.skip_rules), see guncam_drawfilter.cpp; own caps
--   logmute / fpscap / framedump   mod.log_mute / fps_cap / frame_dump
--   composecensus / composerule   mod.compose_census / compose_rules (at most 6 rules)
--   gopro / gopose / ext / extwrite / gprec / gphide / gpsite / gpoff / gpoffauto / gphidemain / gpoffmode   GoPro and external camera settings; sent only when their own line changed (a removed line does not undo it), after the ini values of the mission start
--   vprect / vppoke / vpdump   experimental viewport commands (mod.vp_rect / vp_poke / vp_dump)
local LAB_SKIP_MAX, LAB_NTH_MAX, LAB_SLOT_MAX = 48, 16, 16
local function lab_skip_line(sk, verb, body, ln, bad)
    local args = body:match("^%a+%s*(.-)$")
    local function malformed() bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" end
    if verb == "skipdraw" then
        local toks, good = {}, args ~= ""
        for t in args:gmatch("%S+") do
            local v = t:match("^%d+$") and tonumber(t)
            if v and v >= 1 and v <= 4294967295 then toks[#toks + 1] = v else good = false end
        end
        if not good then return malformed() end
        for _, v in ipairs(toks) do
            if not sk.seen[v] then
                if #sk.counts >= LAB_SKIP_MAX then bad[#bad + 1] = "line " .. ln .. ": more than " .. LAB_SKIP_MAX .. " skipdraw counts, ignored" return end
                sk.counts[#sk.counts + 1] = v
                sk.seen[v] = true
            end
        end
    elseif verb == "skiprect" then
        local a, b, c, d = args:match("^(%S+)%s+(%S+)%s+(%S+)%s+(%S+)$")
        local x0, y0, x1, y1 = tonumber(a), tonumber(b), tonumber(c), tonumber(d)
        if not (x0 and y0 and x1 and y1 and x0 >= 0 and y0 >= 0 and x1 <= 1 and y1 <= 1 and x0 < x1 and y0 < y1) then return malformed() end
        if sk.rect then bad[#bad + 1] = "line " .. ln .. ": a second skiprect, ignored" else sk.rect = { x0, y0, x1, y1 } end
    elseif verb == "composecensus" then
        local a, b = args:match("^(%d+)%s+(%-?%d+)$")
        local rest = ""
        if not a then a, b, rest = args:match("^(%d+)%s+(%-?%d+)%s+(.+)$") end
        local n, lb = tonumber(a), tonumber(b)
        if not (n and lb and n >= 1 and n <= 10 and lb >= -2147483647 and lb <= 2147483647) then return malformed() end
        local pk = {}
        for t in rest:gmatch("%S+") do pk[#pk + 1] = t end   -- the key=value words are checked by the dll (it knows the keys); here only normalised to single spaces
        if sk.cc then bad[#bad + 1] = "line " .. ln .. ": a second composecensus, ignored" else sk.cc = { n, lb, table.concat(pk, " ") } end
    elseif verb == "composerule" then
        local id, rest = args:match("^(%d+)%s+(%a.*)$")   -- the dll parses the rest; here only the id and a non-empty remainder
        id = tonumber(id)
        if not (id and id >= 1 and id <= 6) then return malformed() end
        if sk.rules[id] then bad[#bad + 1] = "line " .. ln .. ": composerule id " .. id .. " repeated, the last line wins" end
        sk.rules[id] = id .. " " .. table.concat((function() local w = {} for t in rest:gmatch("%S+") do w[#w + 1] = t end return w end)(), " ")
    elseif verb == "skipsize" or verb == "drawcensus" then
        local a, b = args:match("^(%d+)%s+(%d+)$")
        local w, h = tonumber(a), tonumber(b)
        if not (w and h and w >= 1 and h >= 1 and w <= 16384 and h <= 16384) then return malformed() end
        local key = verb == "skipsize" and "size" or "census"
        if sk[key] then bad[#bad + 1] = "line " .. ln .. ": a second " .. verb .. ", ignored" else sk[key] = { w, h } end
    elseif verb == "skipcells" then
        local v = args:match("^([01])$")
        if not v then return malformed() end
        if sk.cells then bad[#bad + 1] = "line " .. ln .. ": a second skipcells, ignored" else sk.cells = tonumber(v) end
    elseif verb == "shadowhold" then
        local v = args:match("^([01])$")
        if not v then return malformed() end
        if sk.shadow then bad[#bad + 1] = "line " .. ln .. ": a second shadowhold, ignored" else sk.shadow = tonumber(v) end
    elseif verb == "shadowthr" or verb == "shadowmax" then
        local v = args:match("^(%d+)$")
        v = v and tonumber(v)
        local hi = verb == "shadowthr" and 1000 or 60
        if not (v and v >= 1 and v <= hi) then return malformed() end
        local key = verb == "shadowthr" and "shthr" or "shmax"
        if sk[key] then bad[#bad + 1] = "line " .. ln .. ": a second " .. verb .. ", ignored" else sk[key] = v end
    elseif verb == "skipslots" then
        local toks, good = {}, args ~= ""
        for t in args:gmatch("%S+") do
            local v = t:match("^%d+$") and tonumber(t)
            if v and v <= 15 then toks[#toks + 1] = v else good = false end
        end
        if not good or #toks > LAB_SLOT_MAX then return malformed() end
        if sk.slots then bad[#bad + 1] = "line " .. ln .. ": a second skipslots, ignored" else sk.slots = toks end
    elseif verb == "skipnth" then
        local toks, good = {}, args ~= ""
        for t in args:gmatch("%S+") do
            local v = t:match("^%d+$") and tonumber(t)
            if v and v >= 1 and v <= 1000000 then toks[#toks + 1] = v else good = false end
        end
        if not good then return malformed() end
        for _, v in ipairs(toks) do
            if not sk.nseen[v] then
                if #sk.nth >= LAB_NTH_MAX then bad[#bad + 1] = "line " .. ln .. ": more than " .. LAB_NTH_MAX .. " skipnth numbers, ignored" return end
                sk.nth[#sk.nth + 1] = v
                sk.nseen[v] = true
            end
        end
    else
        local m = args:match("^(%a+)$")
        if m ~= "rect" and m ~= "all" and m ~= "none" and m ~= "nth" and m ~= "main" and m ~= "cells" then return malformed() end
        if sk.mode then bad[#bad + 1] = "line " .. ln .. ": a second skipmode, ignored" else sk.mode = m end
    end
end
local function lab_gopro_line(sk, verb, body, ln, bad)   -- gopro <n> x y z yaw pitch roll fov / gopose off|on|order
    local args = body:match("^%a+%s*(.-)$")
    local function malformed() bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" end
    if verb == "gopose" then
        local mode = ({ off = 0, on = 1, order = 2 })[args:match("^(%a+)$") or ""]
        if not mode then return malformed() end
        if sk.pose then bad[#bad + 1] = "line " .. ln .. ": a second gopose, ignored" else sk.pose = mode end
        return
    end
    local v = {}
    for t in args:gmatch("%S+") do v[#v + 1] = t:match("^[%+%-]?[%d%.]+$") and tonumber(t) or false end
    for i = 1, 8 do if not v[i] then return malformed() end end
    if #v ~= 8 or not (v[1] == 1 or v[1] == 2 or v[1] == 3) then return malformed() end
    if sk.gp[v[1]] then bad[#bad + 1] = "line " .. ln .. ": a second gopro for GP" .. v[1] .. ", ignored" return end
    sk.gp[v[1]] = { clampn(v[2], -1.5, 1.5), clampn(v[3], -1.5, 1.5), clampn(v[4], -1.5, 1.5), v[5], v[6], v[7], clampn(v[8], 10, 140) }
end
local function lab_gopro_send(L, m, sk)   -- only what changed since the last send (a comment edit must not undo what the panel set meanwhile)
    L.gsent = L.gsent or {}
    for n = 1, 3 do
        local g = sk.gp[n]
        local key = g and table.concat(g, " ")
        if key ~= L.gsent[n] then
            L.gsent[n] = key
            if g then
                if type(m.set_gopro) ~= "function" then say("arg_lab: this DLL has no set_gopro (old build), gopro lines ignored")
                else
                    local ok, r = pcall(m.set_gopro, n, g[1], g[2], g[3], g[4], g[5], g[6], g[7])
                    say("arg_lab: gopro GP" .. n .. " pose " .. key .. " -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
                end
            end
        end
    end
    if sk.pose ~= L.psent then
        L.psent = sk.pose
        if sk.pose then
            if type(m.gopro_enable) ~= "function" then say("arg_lab: this DLL has no gopro_enable (old build), gopose ignored")
            else
                local ok, r = pcall(m.gopro_enable, sk.pose)
                say("arg_lab: gopose " .. sk.pose .. " -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
            end
        end
    end
end
local function lab_ext_line(sk, verb, body, ln, bad)   -- ext <n> x y z yaw pitch roll fov / extwrite <n> <offset> <f|d> x y z
    local args = body:match("^%a+%s*(.-)$")
    local function malformed() bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" end
    local function num(t) return t:match("^[%+%-]?[%d%.]+$") and tonumber(t) or false end
    local t = {}
    for w in args:gmatch("%S+") do t[#t + 1] = w end
    local n = (t[1] == "1" or t[1] == "2") and tonumber(t[1])
    if not n then return malformed() end
    if verb == "ext" then
        local v = {}
        for i = 2, 8 do v[i - 1] = t[i] and num(t[i]) if v[i - 1] == false or v[i - 1] == nil then return malformed() end end
        if #t ~= 8 then return malformed() end
        if sk.ext[n] then bad[#bad + 1] = "line " .. ln .. ": a second ext for EXT" .. n .. ", ignored" return end
        sk.ext[n] = { v[1], v[2], v[3], v[4], v[5], v[6], clampn(v[7], 10, 140) }
        return
    end
    local off = t[2] and (t[2]:match("^%d+$") or t[2]:match("^0[xX]%x+$")) and tonumber(t[2])
    local kind = ({ f = 0, d = 1 })[t[3] or ""]
    local x, y, z = t[4] and num(t[4]), t[5] and num(t[5]), t[6] and num(t[6])
    if not (off and kind and x and y and z) or #t ~= 6 then return malformed() end
    if sk.extw then bad[#bad + 1] = "line " .. ln .. ": a second extwrite, ignored" else sk.extw = { n, off, kind, x, y, z } end
end
local function lab_ext_send(L, m, sk)   -- only what changed since the last send
    L.esent = L.esent or {}
    for n = 1, 2 do
        local e = sk.ext[n]
        local key = e and table.concat(e, " ")
        if key ~= L.esent[n] then
            L.esent[n] = key
            if e then
                if S.ext_n < n then say("arg_lab: ext " .. n .. " ignored: strike_on = " .. S.ext_n .. " (needs >= " .. n .. ")")
                elseif type(m.set_cam) ~= "function" then say("arg_lab: this DLL has no set_cam (old build), ext lines ignored")
                else
                    local ok, r = pcall(m.set_cam, "EXT" .. n, e[1], e[2], e[3], e[4], e[5], e[6], e[7])
                    say("arg_lab: ext EXT" .. n .. " pose " .. key .. " -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
                end
            end
        end
    end
    local w = sk.extw
    local wkey = w and (w[1] .. " " .. string.format("%d", w[2]) .. " " .. w[3] .. " " .. w[4] .. " " .. w[5] .. " " .. w[6])
    if wkey ~= L.wsent then
        L.wsent = wkey
        if w then
            if type(m.ext_write) ~= "function" then say("arg_lab: this DLL has no ext_write (old build), extwrite ignored")
            else
                local ok, r = pcall(m.ext_write, w[1], w[2], w[3], w[4], w[5], w[6])
                say("arg_lab: extwrite " .. wkey .. " -> " .. tostring(ok and r and true or false) .. ((ok and r) and "" or (" (" .. tostring(ok and "refused" or r) .. ")")))
            end
        end
    end
end
-- vprect / vppoke / vpdump (mod.vp_rect / vp_poke / vp_dump): sent only when their own line changed; a line that is gone = withdrawn (the dll writes the first-seen value back)
local function lab_vp_line(sk, verb, body, ln, bad)
    local args = body:match("^%a+%s*(.-)$")
    local function malformed() bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" end
    local t = {}
    for w in args:gmatch("%S+") do t[#t + 1] = w end
    local n = t[1] and t[1]:match("^%d$") and tonumber(t[1])
    if not n then return malformed() end
    if verb == "vprect" then
        if n < 1 or n > 3 then return malformed() end
        local v
        if #t == 2 and t[2] == "off" then v = false
        else
            if #t ~= 5 then return malformed() end
            v = {}
            for i = 2, 5 do v[i - 1] = t[i]:match("^%d+$") and tonumber(t[i]) if not v[i - 1] then return malformed() end end
            if v[1] > 7680 or v[2] > 4320 or v[3] < 16 or v[3] > 3840 or v[4] < 16 or v[4] > 2160 or v[3] % 2 ~= 0 or v[4] % 2 ~= 0 then return malformed() end
        end
        if sk.vr[n] ~= nil then bad[#bad + 1] = "line " .. ln .. ": a second vprect for GP" .. n .. ", ignored" return end
        sk.vr[n] = v
    elseif verb == "vpdump" then
        local lb = t[2]
        if #t ~= 2 or n > 3 or #lb > 24 or not lb:match("^[%w_%.%-]+$") then return malformed() end
        if sk.vd[n] then bad[#bad + 1] = "line " .. ln .. ": a second vpdump for viewport " .. n .. ", ignored" return end
        sk.vd[n] = lb
    else
        if #t ~= 4 or n > 3 then return malformed() end
        local h = t[2]:match("^0[xX](%x+)$") or t[2]:match("^(%x+)$")
        local off = h and #h <= 3 and tonumber(h, 16)
        local kind = ({ i = 0, f = 1 })[t[3]]
        local val
        if kind == 0 and (t[4]:match("^[%+%-]?%d+$") or t[4]:match("^0[xX]%x+$")) then val = tonumber(t[4])
        elseif kind == 1 and t[4]:match("^[%+%-]?[%d%.]+$") then val = tonumber(t[4]) end
        if not (off and off < 256 and off % 4 == 0 and kind and val) or (kind == 0 and (val < -2147483648 or val > 4294967295)) then return malformed() end
        if off >= 0x68 then bad[#bad + 1] = "line " .. ln .. ": vppoke offset 0x" .. string.format("%X", off) .. " is outside the 0x68-byte smViewport, ignored" return end
        if off == 0x10 or off == 0x44 then bad[#bad + 1] = "line " .. ln .. ": vppoke +0x" .. string.format("%X", off) .. " (" .. (off == 0x10 and "fov marker" or "flags") .. ") identifies the GoPro cell and may not be written, ignored" return end
        local key = n .. ":" .. off
        if sk.vp[key] then bad[#bad + 1] = "line " .. ln .. ": a second vppoke for viewport " .. n .. " +0x" .. string.format("%X", off) .. ", ignored" return end
        if (sk.vpn[n] or 0) >= 7 then bad[#bad + 1] = "line " .. ln .. ": more than 7 vppoke lines for viewport " .. n .. ", ignored" return end
        sk.vpn[n] = (sk.vpn[n] or 0) + 1
        sk.vp[key] = { n, off, kind, val }
    end
end
local function lab_vp_items(sk)   -- the commands of one parse in a fixed order: { key, txt (= the log text and the change signature), fn, args, clear args }
    local it, keys = {}, {}
    for n = 1, 3 do
        local r = sk.vr[n]
        if r then it[#it + 1] = { key = "r" .. n, txt = "vprect " .. n .. " " .. table.concat(r, " "), fn = "vp_rect", args = { n, r[1], r[2], r[3], r[4] }, clear = { n } } end
    end
    for k in pairs(sk.vp) do keys[#keys + 1] = k end
    table.sort(keys)
    for _, k in ipairs(keys) do
        local p = sk.vp[k]
        it[#it + 1] = { key = "p" .. k, txt = string.format("vppoke %d 0x%X %s %s", p[1], p[2], p[3] == 0 and "i" or "f", tostring(p[4])), fn = "vp_poke", args = { p[1], p[2], p[3], p[4] }, clear = { p[1], p[2] } }
    end
    for n = 0, 3 do
        local lb = sk.vd[n]
        if lb then it[#it + 1] = { key = "d" .. n, txt = "vpdump " .. n .. " " .. lb, fn = "vp_dump", args = { n, lb }, clear = { n, "" } } end
    end
    return it
end
local function lab_vp_call(L, m, i, args, txt)
    if type(m[i.fn]) ~= "function" then
        L.vpwarn = L.vpwarn or {}
        if not L.vpwarn[i.fn] then L.vpwarn[i.fn] = true say("arg_lab: this DLL has no " .. i.fn .. " (old build), vprect / vppoke / vpdump ignored") end
        return false
    end
    local ok, r, e = pcall(m[i.fn], unpack(args))
    local good = ok and r == true
    say("arg_lab: " .. txt .. " -> " .. tostring(good) .. (good and "" or (" (" .. tostring(ok and e or r) .. ")")))
    return good
end
local function lab_vp_send(L, m, sk)   -- only what changed since the last send; a command sent earlier and gone now is withdrawn
    L.vpsent = L.vpsent or {}
    local cur = {}
    for _, i in ipairs(lab_vp_items(sk)) do
        cur[i.key] = true
        local s = L.vpsent[i.key]
        if not s or s.txt ~= i.txt then
            if lab_vp_call(L, m, i, i.args, i.txt) then L.vpsent[i.key] = i end   -- a refused command is not remembered as sent: the next change of the file sends it again (never every second: this runs only when the file text changed)
        end
    end
    local gone = {}
    for k in pairs(L.vpsent) do if not cur[k] then gone[#gone + 1] = k end end
    table.sort(gone)
    for _, k in ipairs(gone) do
        local s = L.vpsent[k]
        L.vpsent[k] = nil
        lab_vp_call(L, m, s, s.clear, s.txt .. " withdrawn")
    end
end
local function lab_gphide_line(sk, body, ln, bad)   -- gphide 0|1 (see gphide_send)
    local v = body:match("^gphide%s+([01])$")
    if not v then bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" return end
    if sk.gphide then bad[#bad + 1] = "line " .. ln .. ": a second gphide, ignored" else sk.gphide = tonumber(v) end
end
local function lab_gphide_send(L, sk)   -- only when the line is new or its value changed (the same text typed again is not a change)
    if sk.gphide ~= L.ghsent then
        L.ghsent = sk.gphide
        if sk.gphide then gphide_send(sk.gphide, "arg_lab: gphide " .. sk.gphide) end
    end
end
local function lab_gphidemain_line(sk, body, ln, bad)   -- gphidemain 0..4 (see gphidemain_send)
    local v = body:match("^gphidemain%s+([0-4])$")
    if not v then bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" return end
    if sk.gphidemain then bad[#bad + 1] = "line " .. ln .. ": a second gphidemain, ignored" else sk.gphidemain = tonumber(v) end
end
local function lab_gphidemain_send(L, sk)
    if sk.gphidemain ~= L.gmsent then
        L.gmsent = sk.gphidemain
        if sk.gphidemain then gphidemain_send(sk.gphidemain) end
    end
end
local function lab_gpsite_line(sk, body, ln, bad)   -- gpsite 0|1|2 (see gpsite_send)
    local v = body:match("^gpsite%s+([0-2])$")
    if not v then bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" return end
    if sk.gpsite then bad[#bad + 1] = "line " .. ln .. ": a second gpsite, ignored" else sk.gpsite = tonumber(v) end
end
local function lab_gpsite_send(L, sk)
    if sk.gpsite ~= L.gssent then
        L.gssent = sk.gpsite
        if sk.gpsite then gpsite_send(sk.gpsite) end
    end
end
local function lab_flk_line(sk, sv, body, ln, bad)   -- logmute 0|1 / fpscap 0|10..240 / framedump 1..600 (see flk_send)
    local v = body:match("^" .. sv .. "%s+(%d+)$")
    v = v and tonumber(v)
    local ok = v ~= nil and ((sv == "logmute" and v <= 1) or (sv == "fpscap" and (v == 0 or (v >= 10 and v <= 240))) or (sv == "framedump" and v >= 1 and v <= 600))
    if not ok then bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" return end
    if sk[sv] then bad[#bad + 1] = "line " .. ln .. ": a second " .. sv .. ", ignored" else sk[sv] = v end
end
local function lab_flk_send(L, sk)   -- logmute before framedump: a muted log is in force when the dump starts
    L.flk = L.flk or {}
    for _, sv in ipairs({ "logmute", "fpscap", "framedump" }) do
        if sk[sv] ~= L.flk[sv] then
            L.flk[sv] = sk[sv]
            if sk[sv] then flk_send(sv, sk[sv]) end
        end
    end
end
local function lab_gpoffmode_line(sk, body, ln, bad)   -- gpoffmode 0|1|2|3 (see gpoffmode_send)
    local v = body:match("^gpoffmode%s+([0-3])$")
    if not v then bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" return end
    if sk.gpoffmode then bad[#bad + 1] = "line " .. ln .. ": a second gpoffmode, ignored" else sk.gpoffmode = tonumber(v) end
end
local function lab_gpoffmode_send(L, sk)
    if sk.gpoffmode ~= L.gmosent then
        L.gmosent = sk.gpoffmode
        if sk.gpoffmode then gpoffmode_send(sk.gpoffmode) end
    end
end
local function lab_gpoff_line(sk, sv, body, ln, bad)   -- gpoff 0..7 / gpoffauto 0|1 (see gpoff_send)
    local v = body:match(sv == "gpoff" and "^gpoff%s+([0-7])$" or "^gpoffauto%s+([01])$")
    if not v then bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" return end
    if sk[sv] then bad[#bad + 1] = "line " .. ln .. ": a second " .. sv .. ", ignored" else sk[sv] = tonumber(v) end
end
local function lab_gpoff_send(L, sk)   -- the explicit mask: only when the line is new or its value changed
    if sk.gpoff ~= L.gxsent then
        L.gxsent = sk.gpoff
        if sk.gpoff then gpoff_send(sk.gpoff, "gpoff " .. sk.gpoff) end
    end
end
-- gpoffauto 1 and no gpoff line: the mask comes from the ini, read at most once a second: N = gopro_cams (0 when gopro_rec = 0), cells k > N are disabled. A panel Save of the count / GoPro recording off takes effect within ~2 s,
-- no recording needed. Nothing is sent unless the mask changed. Safety: only when GoPro cells were set up at the mission start (gopro_cams > 0 then = gphide is in force); leaving auto mode sends mask 0 once.
local function lab_gpoff_auto(L, t)
    local sk = L.sk
    if not (sk and sk.gpoffauto == 1 and sk.gpoff == nil) then
        if L.goauto then
            L.goauto, L.gosent = false, nil
            if not (sk and sk.gpoff) then gpoff_send(0, "gpoffauto ended: mask 0") end   -- (an explicit gpoff line took over: its value stays)
        end
        return
    end
    local at = L.gat or -99
    if t >= at and t - at < 1 then return end
    L.gat = t
    if not ini_usable() then return end
    local run_cfg = GUNCAM_BRIDGE.cfg   -- read_cfg replaces GUNCAM_BRIDGE.cfg (same dance as gopro_live_step)
    local ini = read_cfg()
    GUNCAM_BRIDGE.cfg = run_cfg
    if ((GUNCAM_BRIDGE.gopro and GUNCAM_BRIDGE.gopro.n) or 0) == 0 then
        if not L.gonc then L.gonc = true say("arg_lab: gpoffauto: no GoPro cells were set up at the mission start (gopro_cams = 0): nothing is disabled") end
        return
    end
    local n = ini.gopro_rec == 0 and 0 or math.max(0, math.min(3, math.floor(tonumber(ini.gopro_cams) or 0)))
    local mask, bit = 0, { 1, 2, 4 }
    for k = n + 1, 3 do mask = mask + bit[k] end
    if mask ~= L.gosent then
        L.gosent, L.goauto = mask, true
        gpoff_send(mask, "gpoffauto (ini gopro_rec=" .. tostring(ini.gopro_rec) .. " gopro_cams=" .. tostring(ini.gopro_cams) .. ") mask " .. mask)
    end
end
local function lab_gprec_line(sk, body, ln, bad)   -- gprec <cams 0-3> [fps 15|24|30|60] [maxh 0|240-2160] [mbps 0, 1-80]: GoPro settings of the NEXT recording, in memory only (see gopro_live_step); not in the 16-command cap
    local t = {}
    for w in body:gmatch("%S+") do t[#t + 1] = w end
    local function num(i) return t[i] and t[i]:match("^%d+%.?%d*$") and tonumber(t[i]) end
    local cams, fps, mh, mb = num(2), num(3), num(4), num(5)
    local good = cams and cams == math.floor(cams) and cams <= 3 and #t <= 5
    if good and t[3] then good = fps == 15 or fps == 24 or fps == 30 or fps == 60 end
    if good and t[4] then good = mh and (mh == 0 or (mh >= 240 and mh <= 2160)) end
    if good and t[5] then good = mb and (mb == 0 or (mb >= 1 and mb <= 80)) end
    if not good then bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" return end
    if sk.gprec then bad[#bad + 1] = "line " .. ln .. ": a second gprec, ignored" else sk.gprec = { cams = cams, fps = fps, maxh = mh and 2 * math.floor(mh / 2) or nil, mbps = mb } end
end
local function lab_gprec_send(sk)   -- the override is only remembered here; the next recording start picks it up (gopro_live_step)
    local g = sk.gprec
    local key = g and (g.cams .. " " .. tostring(g.fps) .. " " .. tostring(g.maxh) .. " " .. tostring(g.mbps))
    local old = S.gprec and (S.gprec.cams .. " " .. tostring(S.gprec.fps) .. " " .. tostring(S.gprec.maxh) .. " " .. tostring(S.gprec.mbps))
    S.gprec = g
    if key == old then return end
    if g then say("arg_lab: gprec cams=" .. g.cams .. " fps=" .. tostring(g.fps or "ini") .. " max_height=" .. tostring(g.maxh or "ini") .. " Mbps=" .. tostring(g.mbps or "ini") .. " from the next recording (ini gopro_rec = 1 needed; memory only)")
    else say("arg_lab: gprec removed: the ini GoPro values from the next recording") end
end
local function lab_parse(text)
    local cmds, bad, n, nv = {}, {}, 0, 0
    local sk = { counts = {}, seen = {}, nth = {}, nseen = {}, gp = {}, ext = {}, rules = {}, vr = {}, vp = {}, vpn = {}, vd = {} }
    local ln = 0
    for line in (text .. "\n"):gmatch("(.-)\r?\n") do
        ln = ln + 1
        local body = line:gsub(";.*$", ""):match("^%s*(.-)%s*$")
        if body ~= "" then
            local verb, a, v = body:match("^(%a+)%s+(%d+)%s*(%S*)$")
            local val = tonumber(v)
            local va, vm, vg = body:match("^view%s+(%d+)%s+(%S+)%s+(%S+)$")
            local sv = body:match("^(%a+)")
            if sv == "skipdraw" or sv == "skiprect" or sv == "skipmode" or sv == "skipsize" or sv == "skipnth" or sv == "drawcensus" or sv == "composecensus" or sv == "composerule" or sv == "skipcells" or sv == "skipslots" or sv == "shadowhold" or sv == "shadowthr" or sv == "shadowmax" then lab_skip_line(sk, sv, body, ln, bad)
            elseif sv == "gopro" or sv == "gopose" then lab_gopro_line(sk, sv, body, ln, bad)
            elseif sv == "ext" or sv == "extwrite" then lab_ext_line(sk, sv, body, ln, bad)
            elseif sv == "vprect" or sv == "vppoke" or sv == "vpdump" then lab_vp_line(sk, sv, body, ln, bad)
            elseif sv == "gprec" then lab_gprec_line(sk, body, ln, bad)
            elseif sv == "gphide" then lab_gphide_line(sk, body, ln, bad)
            elseif sv == "gphidemain" then lab_gphidemain_line(sk, body, ln, bad)
            elseif sv == "gpsite" then lab_gpsite_line(sk, body, ln, bad)
            elseif sv == "gpoffmode" then lab_gpoffmode_line(sk, body, ln, bad)
            elseif sv == "logmute" or sv == "fpscap" or sv == "framedump" then lab_flk_line(sk, sv, body, ln, bad)
            elseif sv == "gpoff" or sv == "gpoffauto" then lab_gpoff_line(sk, sv, body, ln, bad)
            elseif va and tonumber(vm) and tonumber(vg) then
                if nv >= 4 then bad[#bad + 1] = "line " .. ln .. ": more than 4 view rules, ignored"
                elseif n < LAB_MAX then n, nv = n + 1, nv + 1 cmds[n] = { verb = "view", arg = tonumber(va), main = tonumber(vm), gopro = tonumber(vg) }
                else bad[#bad + 1] = "line " .. ln .. ": more than " .. LAB_MAX .. " commands, ignored" end
            elseif verb == "watch" and v == "" then
                if n < LAB_MAX then n = n + 1 cmds[n] = { verb = "watch", arg = tonumber(a) } else bad[#bad + 1] = "line " .. ln .. ": more than " .. LAB_MAX .. " commands, ignored" end
            elseif verb == "set" and val then
                if n < LAB_MAX then n = n + 1 cmds[n] = { verb = "set", arg = tonumber(a), val = val } else bad[#bad + 1] = "line " .. ln .. ": more than " .. LAB_MAX .. " commands, ignored" end
            else bad[#bad + 1] = "line " .. ln .. ": malformed '" .. body .. "'" end
        end
    end
    -- The GoPro experiments (gpoff / gpoffmode / gpoffauto / skipcells / skipslots / shadowhold + its numbers / skipmode cells) are written for the 3-cell layout only: with any other cell count they are refused
    -- (one log line each, nothing reaches the dll). A `gopro <n>` pose line for a cell the layout does not have is refused too.
    local N = S.gp_cells or 0
    if N ~= 3 then
        for _, k in ipairs({ { "gpoff", "gpoff" }, { "gpoffmode", "gpoffmode" }, { "gpoffauto", "gpoffauto" }, { "cells", "skipcells" }, { "slots", "skipslots" }, { "shadow", "shadowhold" }, { "shthr", "shadowthr" }, { "shmax", "shadowmax" } }) do
            if sk[k[1]] ~= nil then sk[k[1]] = nil bad[#bad + 1] = k[2] .. " refused: the monitor layout has " .. N .. " GoPro cell(s), this experiment works with 3 only; nothing changed" end
        end
        if sk.mode == "cells" then sk.mode = nil bad[#bad + 1] = "skipmode cells refused: the monitor layout has " .. N .. " GoPro cell(s), this experiment works with 3 only; nothing changed" end
        for gn = N + 1, 3 do
            if sk.gp[gn] then sk.gp[gn] = nil bad[#bad + 1] = "gopro " .. gn .. " refused: the monitor layout has " .. N .. " GoPro cell(s); nothing changed" end
        end
    end
    return cmds, bad, sk
end
local function lab_body(L, m, t)
    if t < L.tr or t - L.tr >= 1 then
        L.tr = t
        local f = io.open(LAB_FILE, "r")
        local text = f and f:read("*a") or ""
        if f then f:close() end
        if S.head_on then   -- the table's head rules come first, the file's own lines after them (a second skipmode / skipsize of the file is then logged as ignored)
            if not S.headtxt then S.headtxt = head_lines(ac_for(S.cfg.inject_aircraft)) end
            text = S.headtxt .. text
        end
        if text ~= L.text then
            L.text = text
            local cmds, bad, sk = lab_parse(text)
            local d = {}
            local rules, vkey = {}, ""
            for _, c in ipairs(cmds) do
                d[#d + 1] = c.verb .. " " .. c.arg .. (c.val and (" " .. c.val) or "") .. (c.main and (" " .. c.main .. " " .. c.gopro) or "")
                if c.verb == "view" then rules[#rules + 1] = { c.arg, c.main, c.gopro } vkey = vkey .. c.arg .. ":" .. c.main .. ":" .. c.gopro .. ";" end
            end
            local skey, skrect = "", sk.rect and table.concat(sk.rect, " ")
            if #sk.counts > 0 then d[#d + 1] = "skipdraw " .. table.concat(sk.counts, " ") end
            if sk.rect then d[#d + 1] = "skiprect " .. skrect end
            if sk.mode then d[#d + 1] = "skipmode " .. sk.mode end
            if sk.size then d[#d + 1] = "skipsize " .. sk.size[1] .. " " .. sk.size[2] end
            if #sk.nth > 0 then d[#d + 1] = "skipnth " .. table.concat(sk.nth, " ") end
            if sk.census then d[#d + 1] = "drawcensus " .. sk.census[1] .. " " .. sk.census[2] end
            if sk.cells then d[#d + 1] = "skipcells " .. sk.cells end
            if sk.slots then d[#d + 1] = "skipslots " .. table.concat(sk.slots, " ") end
            if sk.shadow then d[#d + 1] = "shadowhold " .. sk.shadow end
            if sk.shthr then d[#d + 1] = "shadowthr " .. sk.shthr end
            if sk.shmax then d[#d + 1] = "shadowmax " .. sk.shmax end
            if sk.cc then d[#d + 1] = "composecensus " .. sk.cc[1] .. " " .. sk.cc[2] .. (sk.cc[3] ~= "" and (" " .. sk.cc[3]) or "") end
            local rtxt = {}
            for id = 1, 6 do if sk.rules[id] then rtxt[#rtxt + 1] = sk.rules[id] d[#d + 1] = "composerule " .. sk.rules[id] end end
            rtxt = table.concat(rtxt, "\n")
            for gn = 1, 3 do if sk.gp[gn] then d[#d + 1] = "gopro " .. gn .. " " .. table.concat(sk.gp[gn], " ") end end
            if sk.gphide then d[#d + 1] = "gphide " .. sk.gphide end
            if sk.gphidemain then d[#d + 1] = "gphidemain " .. sk.gphidemain end
            if sk.gpsite then d[#d + 1] = "gpsite " .. sk.gpsite end
            if sk.gpoffmode then d[#d + 1] = "gpoffmode " .. sk.gpoffmode end
            for _, fv in ipairs({ "logmute", "fpscap", "framedump" }) do if sk[fv] then d[#d + 1] = fv .. " " .. sk[fv] end end
            if sk.gpoff then d[#d + 1] = "gpoff " .. sk.gpoff end
            if sk.gpoffauto then d[#d + 1] = "gpoffauto " .. sk.gpoffauto end
            if sk.pose then d[#d + 1] = "gopose " .. ({ [0] = "off", "on", "order" })[sk.pose] end
            for en = 1, 2 do if sk.ext[en] then d[#d + 1] = "ext " .. en .. " " .. table.concat(sk.ext[en], " ") end end
            if sk.extw then d[#d + 1] = "extwrite " .. table.concat(sk.extw, " ") end
            for _, vi in ipairs(lab_vp_items(sk)) do d[#d + 1] = vi.txt end
            local xc = sk.cells == 1   -- skipcells 1 (also installs the hooks and publishes the rules, like a skipdraw line)
            local yh = sk.shadow == 1   -- shadowhold 1 (same: installs the hooks and publishes the rules)
            if #sk.counts > 0 or sk.census or xc or yh then
                skey = table.concat(sk.counts, ",") .. "|" .. (skrect or "-") .. "|" .. (sk.mode or "rect") .. "|" .. (sk.size and (sk.size[1] .. "x" .. sk.size[2]) or "-") .. "|" .. table.concat(sk.nth, ",") .. "|" .. (sk.census and (sk.census[1] .. "x" .. sk.census[2]) or "-") .. (xc and ("|cells|" .. (sk.slots and table.concat(sk.slots, ",") or "-")) or "") .. (yh and ("|shadow|" .. (sk.shthr or 30) .. "|" .. (sk.shmax or 8)) or "")
            end
            d = #d > 0 and table.concat(d, ", ") or "(none)"
            for _, b in ipairs(bad) do say("arg_lab: " .. b) end
            if d ~= L.desc then say("arg_lab: commands reloaded: " .. d) end
            for _, c in ipairs(cmds) do   -- a `set` and a `view` on one argument both run: the per-frame set overwrites what the viewport writes
                if c.verb == "view" then
                    for _, c2 in ipairs(cmds) do
                        if c2.verb == "set" and c2.arg == c.arg then say("arg_lab: warning: argument " .. c.arg .. " has both a set and a view rule (both run)") break end
                    end
                end
            end
            if vkey ~= (L.vkey or "") then   -- the dll gets the rule list only when it changed (the hooks are installed lazily on the first rule)
                L.vkey = vkey
                if #rules == 0 and not L.vsent then
                elseif type(m.view_rules) ~= "function" then say("arg_lab: this DLL has no view_rules (old build), view rules ignored")
                else
                    local okc, r, e = pcall(m.view_rules, rules)
                    L.vsent = #rules > 0
                    if not okc then say("arg_lab: view_rules failed: " .. tostring(r))
                    elseif not r then say("arg_lab: view rules ignored: " .. tostring(e))
                    else say("arg_lab: view rules " .. (#rules > 0 and ("active: " .. #rules) or "cleared")) end
                end
            end
            if skey ~= (L.skey or "") then   -- skipdraw / skiprect / skipmode / skipsize / skipnth / drawcensus: the dll gets the rule only when it changed (hooks install lazily on the first one; no counts and no census clears)
                L.skey = skey
                local any = #sk.counts > 0 or sk.census ~= nil or xc or yh
                if not any and not L.ssent then
                elseif type(m.skip_rules) ~= "function" then say("arg_lab: this DLL has no skip_rules (old build), skip rules ignored")
                else
                    local okc, r, e
                    if any then okc, r, e = pcall(m.skip_rules, sk.counts, sk.mode or "rect", sk.rect, sk.size, #sk.nth > 0 and sk.nth or nil, sk.census, xc and 1 or nil, xc and sk.slots or nil, yh and 1 or nil, yh and (sk.shthr or 30) or nil, yh and (sk.shmax or 8) or nil)
                    else okc, r, e = pcall(m.skip_rules, sk.counts, "rect", nil, nil, nil, nil) end   -- clearing sends the plain default
                    L.ssent = any
                    if not okc then say("arg_lab: skip_rules failed: " .. tostring(r))
                    elseif not r then say("arg_lab: skip rules ignored: " .. tostring(e))
                    elseif not any then say("arg_lab: skip rules cleared")
                    else
                        local md = sk.mode or "rect"
                        if #sk.counts > 0 then
                            local tail
                            if md == "nth" then tail = (sk.size and sk.nth[1]) and (", size " .. sk.size[1] .. "x" .. sk.size[2] .. ", nth " .. table.concat(sk.nth, " ")) or ", needs skipsize and skipnth (diagnostics only, nothing is skipped)"
                            elseif md == "none" then tail = ""
                            elseif md == "main" or md == "cells" then tail = sk.size and (", size " .. sk.size[1] .. "x" .. sk.size[2]) or ", needs skipsize (diagnostics only, nothing is skipped)"
                            else tail = skrect and (", rect " .. skrect) or ", no skiprect (diagnostics only, nothing is skipped)" end
                            say("arg_lab: skip rules active: " .. #sk.counts .. " index count(s), mode " .. md .. tail)
                        end
                        if xc then say("arg_lab: skipcells active" .. (sk.size and (", size " .. sk.size[1] .. "x" .. sk.size[2]) or ", needs skipsize (the dll refuses it)") .. (sk.slots and (", manual slots " .. table.concat(sk.slots, " ")) or ", owner by gphide's segment clock") .. " (skipcells: lines; drops draws only with gpoffmode 1 / 3 and a gpoff mask)") end
                        if yh then say("arg_lab: shadowhold active, threshold " .. (sk.shthr or 30) .. ", at most " .. (sk.shmax or 8) .. " frame(s) in a row (shadowhold: lines; it learns 30 clean frames first and disables itself, with the reason, when the 2048x2048 pass is not one target / one contiguous run)") end
                        if sk.census then say("arg_lab: draw census active: " .. sk.census[1] .. "x" .. sk.census[2] .. " (one whole frame per second, changes logged as drawcensus: lines)") end
                    end
                end
            end
            local ckey = sk.cc and (sk.cc[1] .. ":" .. sk.cc[2] .. ":" .. sk.cc[3]) or nil
            if ckey ~= L.ckey then   -- composecensus: the dll is called when the line appears, any part of it changes or it is withdrawn (frames 0 lets the same label fire again); the dll starts a census only for a NEW LABEL and says so when it did not
                L.ckey = ckey
                if not ckey and not L.csent then
                elseif type(m.compose_census) ~= "function" then say("arg_lab: this DLL has no compose_census (old build), composecensus ignored")
                else
                    local okc, r, e = pcall(m.compose_census, sk.cc and sk.cc[1] or 0, sk.cc and sk.cc[2] or 0, sk.cc and sk.cc[3] or "")
                    L.csent = ckey ~= nil
                    if not okc then say("arg_lab: compose_census failed: " .. tostring(r))
                    elseif not r then say("arg_lab: composecensus ignored: " .. tostring(e))
                    elseif ckey then say("arg_lab: compose census started: " .. sk.cc[1] .. " frame(s), label " .. sk.cc[2] .. (sk.cc[3] ~= "" and (", " .. sk.cc[3]) or "") .. " (composecensus: lines)") end
                end
            end
            if rtxt ~= (L.rkey or "") then   -- composerule: the whole list goes to the dll whenever it changed (nothing is installed without a rule; no line = the rules are cleared)
                L.rkey = rtxt
                if rtxt == "" and not L.rsent then
                elseif type(m.compose_rules) ~= "function" then say("arg_lab: this DLL has no compose_rules (old build), composerule lines ignored")
                else
                    local okc, r, e = pcall(m.compose_rules, rtxt)
                    L.rsent = rtxt ~= ""
                    if not okc then say("arg_lab: compose_rules failed: " .. tostring(r))
                    elseif not r then say("arg_lab: composerule ignored: " .. tostring(e))
                    elseif rtxt == "" then say("arg_lab: composerule rules cleared")
                    else say("arg_lab: composerule rules sent (composerule: lines)") end
                end
            end
            lab_gopro_send(L, m, sk)
            lab_ext_send(L, m, sk)
            lab_vp_send(L, m, sk)
            lab_gprec_send(sk)
            lab_gphide_send(L, sk)
            lab_gphidemain_send(L, sk)
            lab_gpsite_send(L, sk)
            lab_gpoffmode_send(L, sk)   -- before gpoff: the mode is in force when the mask arrives
            lab_gpoff_send(L, sk)
            lab_flk_send(L, sk)
            L.sk = sk
            L.cmds, L.desc, L.last, L.lt = cmds, d, {}, {}
        end
    end
    if L.sk and (L.sk.gpoffauto or L.goauto) then lab_gpoff_auto(L, t) end   -- (no gpoff / gpoffauto line ever: no new work, no native call)
    for _, c in ipairs(L.cmds) do   -- watches first
        if c.verb == "watch" then
            local v, err = m.arg_get(c.arg)
            if v == nil then
                if L.err ~= err then L.err = err say("arg_lab: arg_get " .. c.arg .. " failed: " .. tostring(err)) end
            elseif L.last[c.arg] == nil or (math.abs(v - L.last[c.arg]) > 0.001 and t - L.lt[c.arg] >= 1) then
                L.last[c.arg], L.lt[c.arg] = v, t
                if S.cfg.diag == 1 then say(string.format("arg_lab: watch %d = %.3f", c.arg, v)) end   -- per-change line: diag only
            end
        end
    end
    for _, c in ipairs(L.cmds) do
        if c.verb == "set" then
            local ok, err = m.arg_set(c.arg, c.val)
            if not ok and L.err ~= err then L.err = err say("arg_lab: arg_set " .. c.arg .. " failed: " .. tostring(err)) end
        end
    end
end
local function lab_step()
    local L = S.lab
    if not L then
        L = { tr = -99, cmds = {}, last = {}, lt = {} }
        S.lab = L
        if type(S.mod.arg_get) ~= "function" or type(S.mod.arg_set) ~= "function" then L.dead = true say("arg_lab: this DLL has no arg_get / arg_set (old build)") end
    end
    if L.dead then return end
    local ok, e = pcall(lab_body, L, S.mod, now())
    if not ok then L.dead = true say("arg_lab: DISABLED for this session: " .. tostring(e)) end
end

say(VERSION)
local ok_lay, err_lay = pcall(gp_layout_detect)
if not ok_lay then S.gp_cells, S.gp_layout = 0, "?" say("layout: detection raised (" .. tostring(err_lay) .. "): N=0, the GoPro cells stay off") end
GUNCAM_BRIDGE.gopro_cells = S.gp_cells   -- the panel's cell count before any mission has started
local ok_boot, err_boot = pcall(boot_inject)
if not ok_boot then say("inject boot failed: " .. tostring(err_boot)) end

local cb = {}
function cb.onSimulationStart() guard("onSimulationStart", start) end
function cb.onSimulationStop()
    if S.live then guard("onSimulationStop", shutdown) end
end
function cb.onSimulationFrame()
    if S.dead or not S.live then return end
    guard("onSimulationFrame", function()
        if S.cfg.hotkey == 1 and not gated() then hotkey_step() end
        if S.cfg.arg_lab == 1 or S.head_on then lab_step() end
        local t = now()
        if t >= S.t and t - S.t < POLL then return end
        local dt = (S.t >= 0 and t > S.t) and (t - S.t) or POLL
        S.t = t
        if S.manual and not recording() then S.manual = false end
        if t < S.tp or t - S.tp >= PAYLOAD_POLL then S.tp = t payload_step() end
        if S.cfg.fire_trigger == 1 and #S.binds > 0 and not S.manual and not gated() and binds_pressed() then start_or_extend(S.cfg.seconds) end
        if S.cfg.diag == 1 and S.cfg.fire_trigger == 1 and #S.binds > 0 then joy_scan(t) end
        kick_step(t)
        if not gated() then every_frame_step(t) autorec_step(t) end
        post_fx_step(dt)
    end)
end

pcall(DCS.setUserCallbacks, cb)
