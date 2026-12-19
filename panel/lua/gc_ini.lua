-- Copyright (c) 2026 Averil0814
-- CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
-- gc_ini.lua: read / write guncam.ini for the GunCam panel. Plain Lua 5.1, no DCS API (io / os only).
-- Parse rule = the one GunCam_hook.lua read_cfg uses: a line is `key = value` when it matches ^%s*([%w_]+)%s*=%s*([^;#%s]+); `;` starts a comment; no sections;
-- the LAST line of a key wins (so the GC_PROBE block the installer appends overrides the lines above it, and every same-name line must be rewritten together).
-- save() touches only the keys whose value really changes, keeps every other byte (CRLF, comments, UTF-8 text, layout), puts keys the file has no line for into the
-- panel's own `; GC_PANEL begin` ... `; GC_PANEL end` block at the end of the file, and writes temp file -> rename with the previous file kept once as <ini>.panelbak.
local M = {}
M.BEGIN, M.END = "; GC_PANEL begin", "; GC_PANEL end"

local function split_lines(text)   -- array of { body, eol }; the original line ending of every line is kept
    local out, pos, n = {}, 1, #text
    while pos <= n do
        local e = text:find("\n", pos, true)
        local body, eol
        if e then
            body, eol, pos = text:sub(pos, e - 1), "\n", e + 1
            if body:sub(-1) == "\r" then body, eol = body:sub(1, -2), "\r\n" end
        else
            body, eol, pos = text:sub(pos), "", n + 1
        end
        out[#out + 1] = { body, eol }
    end
    return out
end

local function active(body)   -- key, value of a line read_cfg would take, else nil
    return body:match("^%s*([%w_]+)%s*=%s*([^;#%s]+)")
end

function M.parse(text)   -- key -> raw value string, last line wins
    local t = {}
    for _, l in ipairs(split_lines(text or "")) do
        local k, v = active(l[1])
        if k then t[k] = v end
    end
    return t
end

local function readall(path)
    local f = io.open(path, "rb")
    if not f then return nil end
    local s = f:read("*a")
    f:close()
    return s
end

function M.read(path)   -- text or nil when missing
    return readall(path)
end

local function same(a, b)
    local x, y = tonumber(a), tonumber(b)
    if x and y then return math.abs(x - y) <= 1e-9 * math.max(1, math.abs(x)) end
    return tostring(a) == tostring(b)
end

-- the write itself is verified by reading the file back: the return values of write / close are not trusted (DCS io can return nil although the data was written)
local function write_verified(path, data)
    local f, err = io.open(path, "wb")
    if not f then return false, "cannot write " .. path .. ": " .. tostring(err) end
    local okw, ew = f:write(data)
    local okc, ec = f:close()
    if (okw == nil and ew) or (okc == nil and ec) then os.remove(path) return false, "write failed: " .. tostring(ew or ec) end
    if readall(path) ~= data then os.remove(path) return false, "write verification failed: " .. path end
    return true
end

-- changes: key -> value string ("" = clear). Returns true, info | false, message. info = { changed, written = {keys rewritten}, appended = {keys added to GC_PANEL}, bak }
function M.save(path, changes)
    for k, v in pairs(changes) do
        if type(k) ~= "string" or not k:match("^[%w_]+$") or #k > 64 then return false, "bad key: " .. tostring(k) end
        if type(v) ~= "string" or #v > 300 or v:find("[;#%s]") then return false, "bad value for " .. k end
    end
    local text = readall(path)
    local existed = text ~= nil
    text = text or ""
    local lines = split_lines(text)
    local eff = M.parse(text)
    local todo, n = {}, 0
    for k, v in pairs(changes) do
        local cur = eff[k]
        if cur == nil then
            if v ~= "" then todo[k], n = v, n + 1 end
        elseif not same(cur, v) then todo[k], n = v, n + 1 end
    end
    if n == 0 then return true, { changed = false, written = {}, appended = {} } end

    local eol = "\r\n"
    for _, l in ipairs(lines) do if l[2] ~= "" then eol = l[2] break end end
    local hit, written = {}, {}
    for _, l in ipairs(lines) do
        local indent, k, sep, rest = l[1]:match("^(%s*)([%w_]+)(%s*=%s*)(.*)$")
        if k and todo[k] ~= nil then
            local val = rest:match("^[^;#%s]*")
            local tail = rest:sub(#val + 1)
            local nv = todo[k]
            if val == "" and nv ~= "" and tail ~= "" then nv = nv .. " " end   -- an empty value followed by a comment: keep a space before the comment
            l[1] = indent .. k .. sep .. nv .. tail
            if not hit[k] then hit[k] = true written[#written + 1] = k end
        end
    end
    local add = {}
    for k, v in pairs(todo) do if not hit[k] and v ~= "" then add[#add + 1] = k end end
    table.sort(add)
    table.sort(written)
    if #add > 0 then
        local b, e
        for i, l in ipairs(lines) do
            if l[1] == M.BEGIN and not b then b = i elseif l[1] == M.END and b and not e then e = i end
        end
        if b and e then
            for j = #add, 1, -1 do table.insert(lines, e, { add[j] .. " = " .. todo[add[j]], eol }) end
        else
            if #lines > 0 and lines[#lines][2] == "" then lines[#lines][2] = eol end
            if #lines > 0 then lines[#lines + 1] = { "", eol } end
            lines[#lines + 1] = { M.BEGIN, eol }
            for _, k in ipairs(add) do lines[#lines + 1] = { k .. " = " .. todo[k], eol } end
            lines[#lines + 1] = { M.END, eol }
        end
    end
    local out = {}
    for i, l in ipairs(lines) do out[i] = l[1] .. l[2] end
    local data = table.concat(out)

    local tmp, bak = path .. ".panel.tmp", path .. ".panelbak"
    local ok, err = write_verified(tmp, data)
    if not ok then return false, err end
    if existed then   -- Windows rename refuses to overwrite: the old file becomes the one .panelbak, put back when the final rename fails
        os.remove(bak)
        local okb, eb = os.rename(path, bak)
        if not okb then os.remove(tmp) return false, "cannot back up " .. path .. ": " .. tostring(eb) end
    end
    local okr, er = os.rename(tmp, path)
    if not okr then
        if existed then os.rename(bak, path) end
        os.remove(tmp)
        return false, "rename failed: " .. tostring(er)
    end
    return true, { changed = true, written = written, appended = add, bak = existed and bak or nil }
end

return M
