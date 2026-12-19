-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- GunCam main-panel probe (F/A-18C). Loaded by a guarded dofile that the hook (ini gopro_head = 1) appends to fa-18c/cockpit/scripts/mainpanel_init.lua when the
-- cockpit is built, so edit this file and restart the MISSION: no DCS restart. Plain Lua only (this state has no pcall / xpcall / setmetatable).
-- NOTHING here may raise (an error fails the whole mainpanel_init.lua): gauges are userdata in game, so fields are read only from real tables.
-- Everything goes to dcs.log with the prefix GC_PROBE. The diagnostics come first, the two pilot_draw assignments (known not to raise) come last.
--
-- TOGGLES (one word each; true = on, default = the behaviour before this file existed):
local EXP_DRAW_PILOT_TRUE = false   -- true: the global draw_pilot is set to true

local function say(msg)
    if log and log.write and log.INFO then log.write("GC_PROBE", log.INFO, msg) end
end

local function arr(t)   -- {a,b,c} as text; anything that is not a table: its tostring
    if type(t) ~= "table" then return tostring(t) end
    local s = ""
    for i = 1, #t do s = s .. (i > 1 and "," or "") .. tostring(t[i]) end
    return "{" .. s .. "}"
end

local function get(t, k) if rawget then return rawget(t, k) end return t[k] end

local WANT = { [540] = true, [506] = true, [507] = true, [508] = true, [509] = true, [906] = true, [907] = true, [908] = true, [909] = true }

-- diagnostics
say("gopro_head diag: draw_pilot = " .. tostring(draw_pilot))
local pd = pilot_draw
if pd == nil then
    say("gopro_head diag: pilot_draw is nil")
else
    local line = "gopro_head diag: pilot_draw type=" .. type(pd) .. " value=" .. tostring(pd)
    if type(pd) == "table" then
        line = line .. " arg_number=" .. tostring(pd.arg_number) .. " input=" .. arr(pd.input) .. " output=" .. arr(pd.output) .. " controller=" .. type(pd.controller)
    elseif type(pd) == "userdata" and getmetatable then
        local mt = getmetatable(pd)
        if type(mt) == "table" and pairs then
            local k = ""
            for key in pairs(mt) do k = k .. " " .. tostring(key) end
            line = line .. " metatable keys:" .. k
        else
            line = line .. " metatable: " .. type(mt)
        end
    end
    say(line)
end

if pairs and _G then
    local n, un, names = 0, 0, ""
    for name, v in pairs(_G) do
        local t = type(v)
        if t == "table" then
            local a = get(v, "arg_number")
            if type(a) == "number" and WANT[a] then
                n = n + 1
                say("gopro_head diag: gauge " .. tostring(name) .. " arg_number=" .. tostring(a) .. " input=" .. arr(get(v, "input")) .. " output=" .. arr(get(v, "output")))
            end
        elseif t == "userdata" then
            un = un + 1
            if un <= 60 then names = names .. " " .. tostring(name) end
        end
    end
    say("gopro_head diag: " .. n .. " global gauge table(s) with arg_number in {540,506-509,906-909}")
    say("gopro_head diag: " .. un .. " global userdata value(s)" .. (un > 60 and " (first 60)" or "") .. ":" .. names)
else
    say("gopro_head diag: pairs / _G not available, global scan skipped")
end

-- the two experiments, LAST
if pilot_draw then
    pilot_draw.input = {-1.0, 0.95, 1.0}
    pilot_draw.output = {0.0, 0.0, 1.0}
    say("gopro_head: pilot_draw remapped, <=0.95 -> 0.0")
end

if EXP_DRAW_PILOT_TRUE then
    draw_pilot = true
    say("gopro_head: EXP_DRAW_PILOT_TRUE -> draw_pilot = true")
end
