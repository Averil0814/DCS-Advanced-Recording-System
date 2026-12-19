-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- gc_hotkey.lua: guncam.ini "panel_open = <key>" lines = extra keys that open / close the GunCam panel (Ctrl+Shift+F7 stays built in).
-- Small ini parser for the panel_open key. Plain Lua 5.1, no DCS API.
-- Syntax: "F11" | "Ctrl+Shift+F10" | "JOY_BTN5" | "JOY_BTN5 @ part-of-device-name". A bad line is reported in errs and skipped, never raises.
local M = {}
M.KEY = "panel_open"
M.KB_MODS = { ctrl = "LCtrl", lctrl = "LCtrl", rctrl = "RCtrl", shift = "LShift", lshift = "LShift", rshift = "RShift", alt = "LAlt", lalt = "LAlt", ralt = "RAlt", win = "LWin", lwin = "LWin", rwin = "RWin" }
function M.parseOpen(v)   -- -> { key, mods, dev, joy, text } | nil, reason
    local bind, dev = v:match("^(.-)%s*@%s*(.+)$")
    bind = bind or v
    local toks = {}
    for tk in (bind .. "+"):gmatch("%s*([^+]-)%s*%+") do if tk ~= "" then toks[#toks + 1] = tk end end
    if #toks == 0 then return nil, "empty binding" end
    local key, mods = toks[#toks], {}
    for i = 1, #toks - 1 do
        local m = M.KB_MODS[toks[i]:lower()]
        if not m then return nil, "unknown modifier '" .. toks[i] .. "' (Ctrl / Shift / Alt / Win)" end
        mods[#mods + 1] = m
    end
    if key:upper():find("^JOY_") then key = key:upper() end
    return { key = key, mods = mods, dev = dev, joy = (dev ~= nil) or key:find("^JOY_") ~= nil, text = v }
end
function M.iniRead(path)   -- -> text | nil, reason
    local ok, s = pcall(function() local f = assert(io.open(path, "rb")) local x = f:read("*a") f:close() return x end)
    if ok then return s end
    return nil, s
end
function M.iniParse(text, maxOpen)   -- -> { opens = {spec...}, errs = { {text, why}... } }
    local r = { opens = {}, errs = {} }
    maxOpen = maxOpen or 4
    for line in tostring(text or ""):gmatch("[^\r\n]+") do
        line = line:gsub("^%s+", ""):gsub("%s+$", "")
        if line ~= "" and line:sub(1, 1) ~= ";" and line:sub(1, 1) ~= "#" then
            line = line:gsub("%s[;#].*$", "")
            local k, v = line:match("^([%w_]+)%s*=%s*(.-)%s*$")
            if k and k:lower() == M.KEY and v ~= "" then
                local spec, why = M.parseOpen(v)
                if not spec then r.errs[#r.errs + 1] = { text = v, why = tostring(why) }
                elseif #r.opens >= maxOpen then r.errs[#r.errs + 1] = { text = v, why = "more than " .. maxOpen .. " panel_open lines" }
                else r.opens[#r.opens + 1] = spec end
            end
        end
    end
    return r
end
return M
