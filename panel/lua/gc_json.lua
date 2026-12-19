-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- gc_json.lua: minimal JSON for the GunCam panel page <-> hook bridge. Trimmed encode / decode.
-- Plain Lua 5.1. decode raises on bad JSON; null -> M.NULL. Objects with no keys encode as [] (the page never relies on that).
local M = {}
M.NULL = setmetatable({}, { __tostring = function() return "null" end })
local NULL = M.NULL

local ESC = { ['"'] = '\\"', ["\\"] = "\\\\", ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t" }
local function enc_str(s)
    return '"' .. (tostring(s):gsub('[%c"\\]', function(c) return ESC[c] or string.format("\\u%04x", c:byte()) end)) .. '"'   -- bytes >= 128 (UTF-8) pass through
end

local function encode(v)
    local t = type(v)
    if v == NULL or v == nil then return "null" end
    if t == "string" then return enc_str(v) end
    if t == "boolean" then return tostring(v) end
    if t == "number" then
        if v ~= v or v == math.huge or v == -math.huge then return "null" end
        if v == math.floor(v) and math.abs(v) < 1e15 then return string.format("%d", v) end
        return string.format("%.10g", v)
    end
    if t ~= "table" then return "null" end
    if next(v) == nil or v[1] ~= nil then
        local o = {}
        for i = 1, #v do o[i] = encode(v[i]) end
        return "[" .. table.concat(o, ",") .. "]"
    end
    local keys = {}
    for k in pairs(v) do keys[#keys + 1] = tostring(k) end
    table.sort(keys)
    local o = {}
    for _, k in ipairs(keys) do
        local x = v[k]
        if x == nil then x = v[tonumber(k)] end
        o[#o + 1] = enc_str(k) .. ":" .. encode(x)
    end
    return "{" .. table.concat(o, ",") .. "}"
end
M.encode = encode

local function utf8_char(cp)
    if cp < 0x80 then return string.char(cp) end
    if cp < 0x800 then return string.char(0xC0 + math.floor(cp / 64), 0x80 + cp % 64) end
    if cp < 0x10000 then return string.char(0xE0 + math.floor(cp / 4096), 0x80 + math.floor(cp / 64) % 64, 0x80 + cp % 64) end
    return string.char(0xF0 + math.floor(cp / 262144), 0x80 + math.floor(cp / 4096) % 64, 0x80 + math.floor(cp / 64) % 64, 0x80 + cp % 64)
end

local UNESC = { b = "\b", f = "\f", n = "\n", r = "\r", t = "\t", ['"'] = '"', ["\\"] = "\\", ["/"] = "/" }
function M.decode(s)
    local pos = 1
    local function perr(m) error("json: " .. m .. " at " .. pos, 0) end
    local function ws() pos = s:find("%S", pos) or (#s + 1) end
    local value
    local function str()
        local out, i = {}, pos + 1
        while true do
            local j = s:find('["\\]', i)
            if not j then perr("unterminated string") end
            out[#out + 1] = s:sub(i, j - 1)
            if s:sub(j, j) == '"' then pos = j + 1 return table.concat(out) end
            local c = s:sub(j + 1, j + 1)
            if UNESC[c] then out[#out + 1] = UNESC[c] i = j + 2
            elseif c == "u" then
                local h = s:match("^%x%x%x%x", j + 2)
                if not h then perr("bad \\u escape") end
                local cp = tonumber(h, 16)
                i = j + 6
                if cp >= 0xD800 and cp < 0xDC00 then
                    local lo = s:match("^\\u(%x%x%x%x)", i)
                    lo = lo and tonumber(lo, 16)
                    if lo and lo >= 0xDC00 and lo < 0xE000 then cp = 0x10000 + (cp - 0xD800) * 1024 + (lo - 0xDC00) i = i + 6 end
                end
                out[#out + 1] = utf8_char(cp)
            else perr("bad escape") end
        end
    end
    function value()
        ws()
        local c = s:sub(pos, pos)
        if c == "{" then
            local o = {}
            pos = pos + 1 ws()
            if s:sub(pos, pos) == "}" then pos = pos + 1 return o end
            while true do
                ws()
                if s:sub(pos, pos) ~= '"' then perr("object key expected") end
                local k = str()
                ws()
                if s:sub(pos, pos) ~= ":" then perr("':' expected") end
                pos = pos + 1
                o[k] = value()
                ws()
                local d = s:sub(pos, pos)
                pos = pos + 1
                if d == "}" then return o end
                if d ~= "," then perr("',' or '}' expected") end
            end
        elseif c == "[" then
            local a = {}
            pos = pos + 1 ws()
            if s:sub(pos, pos) == "]" then pos = pos + 1 return a end
            while true do
                a[#a + 1] = value()
                ws()
                local d = s:sub(pos, pos)
                pos = pos + 1
                if d == "]" then return a end
                if d ~= "," then perr("',' or ']' expected") end
            end
        elseif c == '"' then return str()
        elseif s:sub(pos, pos + 3) == "true" then pos = pos + 4 return true
        elseif s:sub(pos, pos + 4) == "false" then pos = pos + 5 return false
        elseif s:sub(pos, pos + 3) == "null" then pos = pos + 4 return NULL end
        local num = s:match("^-?%d+%.?%d*[eE]?[+-]?%d*", pos)
        if not num or num == "" then perr("value expected") end
        pos = pos + #num
        return tonumber(num) or perr("bad number")
    end
    local v = value()
    ws()
    if pos <= #s then perr("trailing characters") end
    return v
end

return M
