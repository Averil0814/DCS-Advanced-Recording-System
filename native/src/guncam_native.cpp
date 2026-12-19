// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// dcs_guncam.dll - Lua 5.1 C module. luaopen_dcs_guncam returns { init, trigger, stop, status, shutdown, key_down }.
//   init(cfg) -> true | nil, err        cfg: size fps bitrate crop_cx crop_cy crop_h post_fx preroll log_path
//   trigger(path, seconds) -> true | nil, err
//   postfx(gunfire, level) -> true     0..1 post-processing inputs
//   init(cfg) also takes rt_probe rt_names rt_watch rt_secs probe_dir (render-target probe, off unless rt_probe = 1), rec_extra ("RT[:label],..."; one extra mp4 per target) and rec_extra_fx
//   init(cfg) also takes gopro_fps (15 / 24 / 30 / 60, default 30: the GoPro files' own frame rate), gopro_bitrate gopro_max_height, gopro_rec gopro_cams (1..3) gp1_crop gp2_crop gp3_crop ("x0,y0,x1,y1", 0..1): the cockpit GoPro cells as extra mp4 <hud name>-GP<n>.mp4 (crops of screenColorBuffer; off unless gopro_rec = 1)
//   joy_down(guid, n) -> bool            DirectInput8 background, n is 1-based
//   status() -> "idle"|"rec", frames, path
//   key_down(vk) -> bool (only while a DCS window is foreground)
//   inject{log_path=, targets={ {match=, chunk=}, ... }} -> true | nil, err   every target appends ITS OWN chunk to the chunks whose path contains `match`
//   event(name) -> true, thread id | nil, err                    raise a cockpit event, e.g. "gun_cam_start"
//   arg_get(n) -> number | nil, err         arg lab (ini arg_lab = 1): cockpit draw argument n 0..1999, fault-guarded (a fault disables the lab for the session)
//   arg_set(n, value) -> true | nil, err    set cockpit draw argument n
//   view_rules({{arg, main_value, gopro_value}, ...}) -> true | nil, err   arg lab `view` rules (<= 4; {} clears): writes each arg after every viewport camera call (gopro_value for GoPro viewports, else main_value)
//   skip_rules({count, ...}, mode, {x0, y0, x1, y1} | nil, {W, H} | nil, {nth, ...} | nil, {W, H} | nil [, ...]) -> true | nil, err   arg lab draw filter + census (skipdraw / skiprect / skipmode / skipsize / skipnth / drawcensus ...), see guncam_drawfilter.cpp
//   compose_census(frames 0..10, label [, "key=value ..."]) -> true | nil, err   arg lab `composecensus`: logs the compositing calls of the next <frames> frames; edge triggered on the label, 0 frames withdraws
//   compose_rules("<one composerule per line>") -> true | nil, err   arg lab `composerule`: skip / grab compositing calls (see guncam_drawfilter.cpp); empty string = clear
//   vp_rect(n, x, y, w, h) / vp_rect(n) -> true | nil, err   arg lab `vprect` (experimental, n 1..3 = GoPro cell); vp_rect(n) restores. Also vp_poke(n, offset, kind 0 int | 1 float, value | nil) and vp_dump(n, label | ""): see guncam.h
//   hud_status() -> "off"|"wait"|"run"|"done"                  HUD overlay cycle (ini hud_probe = 1); the hook records the whole "run" phase
//   vt_probe([force_mode]) -> true, "applied"|"pending" | nil, err   gun camera hook (ini vt_probe = 1); refused unless every build check holds. force_mode (ini, 0 = log only) forces the camera mode before it initializes.
//   cam_probe(on, dir) -> boolean       1 = camera probe timeline (ini cam_probe = 1; guncam_campr.cpp), 0 = stop
//   strike_arm(seconds) -> boolean      arm the strike camera for N s and re-raise gun_cam_start; false = no strike camera registered
//   set_cam(role, x, y, z, yaw, pitch, roll, fov) -> boolean   external camera pose, role "EXT1" | "EXT2" (ini strike_on); ABSOLUTE in the aircraft body frame: origin = model origin, metres, x forward, y up, z right;
//                                                                yaw deg + toward the right wing, pitch deg + up, roll deg + right wing down, intrinsic order yaw, pitch, roll; fov = horizontal field of view deg, clamped 10..140. false = not configured / bad value
//   ext_write(n, offset, kind, x, y, z) -> boolean   LAB: write three floats (kind 0) / doubles (kind 1) into the EXT<n> camera object at a byte offset; guncam.log `ext:` lines (diag = 1)
//   set_gopro(n, x, y, z, yaw, pitch, roll, fov) -> boolean   cockpit GoPro cell n = 1..3: camera pose, applied live; x y z metres in the cell's own axes (x forward, y up, z right); yaw deg + toward the right wing, pitch + up, roll + right wing down; fov = horizontal deg, clamped 10..140. false = bad value / hook refused
//   gopro_config{gopro_rec, gopro_cams, gopro_fps, gopro_max_height, gopro_bitrate, gp1_crop..gp3_crop} -> true | nil, why   live GoPro settings for the NEXT recording (init() keys; absent = default); refused while a recording runs
//   gopro_hide(on) -> boolean           gphide switch (ini gopro_hide, arg lab `gphide 0|1`): 1 = the three GoPro cells are hidden from the screen and recorded from our own textures (default), 0 = everything as before; false = not 0 / 1 / boolean
//   gopro_out_size(n) -> w, h           GoPro n (1..3): the mp4 size of its latest recording this session (the log's `rec gopro: ... out=WxH`), 0, 0 = not recorded yet
//   gopro_hide_main(n) -> boolean       arg lab `gphidemain n`: which composite Draw (call order, 1..4) stays on the screen as the main view, 0 = automatic; false = n not 0..4
//   gopro_site(mode) -> boolean         arg lab `gpsite 0|1|2`: the mouse pick over the stacked cells: 0 = pose override too (cockpit cannot be clicked), 1 = engine output, 2 = the main view's camera (default); false = mode not 0..2
//   gopro_off(mask) -> boolean          arg lab `gpoff 0..7` (experimental): bit k-1 = GoPro cell k is switched off; false = mask not 0..7
//   gopro_off_mode(0..3) -> boolean     arg lab experiment: how a masked cell is switched off (0..3); live; false = not 0..3
//   log_mute(0|1) -> boolean            arg lab `logmute`: 1 = logf drops every line except those starting "flicker:"; false = not 0 / 1
//   fps_cap(n) -> boolean               arg lab `fpscap`: 0 = off, 10..240 = the Present hook waits (QPC) so frames come at most n a second; false = any other n
//   frame_dump(n) -> boolean            arg lab `framedump`: the next n (1..600) frames: a ~480 px wide backbuffer picture + a CSV row each, written to %TEMP%/guncam_flicker/<stamp>/ afterwards; false = bad n / a dump is running / no folder
//   gopro_hide_state() -> number        0 idle, 1 installing hooks, 2 learning, 3 locked (the log's `gphide: decision:` line says whether it hides), 4 back-off after a failed attempt, 5 failed
//   gopro_enable(mode) -> boolean       0 = no override, 1 = cells by fov marker (default after the first set_gopro), 2 = by address order; false = mode not 0 / 1 / 2
//   set_cam_rec(role, on) -> boolean    does a weapon release record that camera (default on; takes effect from the next release); false = role not configured
//   strike_view(seconds) -> boolean     render the external cameras for N s WITHOUT recording (settings-panel live preview); false = none registered / event not raised
//   preview(rt_name, path, max_px [, x0, y0, x1, y1]) -> boolean   next Present: that render target ("test" = a counter gradient) as PNG, long side <= max_px, written to path.tmp then renamed; true = queued
#include <windows.h>
#include <cstdio>
#include <cstring>
#include "guncam.h"

extern "C" {
struct lua_State;
typedef int (*lua_CFunction)(lua_State*);
#define LUAAPI __declspec(dllimport)
LUAAPI void lua_createtable(lua_State*, int, int);
LUAAPI void lua_getfield(lua_State*, int, const char*);
LUAAPI int lua_gettop(lua_State*);
LUAAPI void lua_pushboolean(lua_State*, int);
LUAAPI void lua_pushcclosure(lua_State*, lua_CFunction, int);
LUAAPI void lua_pushinteger(lua_State*, ptrdiff_t);
LUAAPI void lua_pushnil(lua_State*);
LUAAPI void lua_pushnumber(lua_State*, double);
LUAAPI void lua_rawgeti(lua_State*, int, int);
LUAAPI size_t lua_objlen(lua_State*, int);
LUAAPI void lua_pushstring(lua_State*, const char*);
LUAAPI void lua_setfield(lua_State*, int, const char*);
LUAAPI void lua_settop(lua_State*, int);
LUAAPI int lua_toboolean(lua_State*, int);
LUAAPI const char* lua_tolstring(lua_State*, int, size_t*);
LUAAPI double lua_tonumber(lua_State*, int);
LUAAPI int lua_type(lua_State*, int);
}
enum { T_NIL = 0, T_BOOL = 1, T_NUM = 3, T_STR = 4, T_TABLE = 5 };

namespace {

int fail(lua_State* L, const std::string& e) { lua_pushnil(L); lua_pushstring(L, e.c_str()); return 2; }

bool num(lua_State* L, const char* k, double& v) {
    lua_getfield(L, 1, k);
    int t = lua_type(L, -1);
    if (t == T_NUM) v = lua_tonumber(L, -1);
    else if (t == T_BOOL) v = lua_toboolean(L, -1);
    lua_settop(L, -2);
    return t == T_NUM || t == T_BOOL;
}

// the GoPro keys of a Lua table at stack index 1 (init(cfg) and gopro_config(cfg)); absent keys keep the Config default
void readGopro(lua_State* L, gc::Config& c) {
    double v;
    if (num(L, "gopro_rec", v)) c.gopro_rec = v != 0;   // GoPro cells recorded as <hud name>-GP<n>.mp4 (the hook sends the three keys only with gopro_rec = 1)
    if (num(L, "gopro_cams", v)) c.gopro_cams = v < 0 ? 0 : (v > 3 ? 3 : (int)v);
    if (num(L, "gopro_bitrate", v)) c.gopro_bitrate = v < 0 ? -1 : (v > 2e9 ? 2000000000 : (int)v);   // bits/s, the hook sends it only when set; init() range-checks it
    if (num(L, "gopro_max_height", v)) c.gopro_max_height = v < 0 ? -1 : (v > 1e6 ? 1000000 : (int)v);
    if (num(L, "gopro_fps", v)) c.gopro_fps = v < 0 ? -1 : (v > 1e6 ? 1000000 : (int)v);   // 15 / 24 / 30 / 60, anything else = 30 (init() says so); the hook sends it only when it is not 30
    for (int n = 1; n <= 3; n++) {   // "x0,y0,x1,y1" normalised; anything that does not parse keeps the default
        char k[16]; sprintf_s(k, "gp%d_crop", n);
        lua_getfield(L, 1, k);
        float q[4];
        if (lua_type(L, -1) == T_STR && sscanf_s(lua_tolstring(L, -1, nullptr), "%f,%f,%f,%f", &q[0], &q[1], &q[2], &q[3]) == 4) for (int i = 0; i < 4; i++) c.gp_crop[n - 1][i] = q[i];
        lua_settop(L, -2);
    }
}

// The probe is the only way to read engine render targets: init() starts it when anything needs it, a live gopro_config() that turns GoPro on starts it too (a probe that runs already: unchanged)
void ensureProbe(gc::Config c) {
    if (!c.rt_probe && (!c.rec_rt_name.empty() || !gc::all_extras(c).empty())) { c.rt_names.clear(); c.rt_watch.clear(); c.rt_crc.clear(); c.rt_probe = 1; }   // rec_source needs the probe, but then it saves / logs nothing
    if (c.rt_probe) { std::string pe; if (!gc::probe_start(c, pe)) gc::logf("probe disabled: %s", pe.c_str()); }   // never fatal for the recorder
}

int l_init(lua_State* L) {
    try {
        gc::Config c;
        if (lua_type(L, 1) != T_NIL) {
            double v;
            if (num(L, "size", v)) c.size = (int)v;
            if (num(L, "fps", v)) c.fps = (int)v;
            if (num(L, "bitrate", v)) c.bitrate = (int)v;
            if (num(L, "crop_cx", v)) c.cx = (float)v;
            if (num(L, "crop_cy", v)) c.cy = (float)v;
            if (num(L, "crop_h", v)) c.ch = (float)v;
            if (num(L, "post_fx", v)) c.post_fx = v != 0;
            if (num(L, "preroll", v)) c.preroll = (float)v;
            lua_getfield(L, 1, "log_path");
            if (lua_type(L, -1) == T_STR) c.log_path = lua_tolstring(L, -1, nullptr);
            lua_settop(L, -2);
            if (num(L, "rt_probe", v)) c.rt_probe = v != 0;
            c.rt_dump = c.rt_probe;   // a probe started only for rec_source (below) saves no PNG
            if (num(L, "diag", v)) gc::set_diag(v != 0);
            if (num(L, "rt_secs", v)) c.rt_secs = (float)v;
            lua_getfield(L, 1, "probe_dir");
            if (lua_type(L, -1) == T_STR) c.probe_dir = lua_tolstring(L, -1, nullptr);
            lua_settop(L, -2);
            lua_getfield(L, 1, "rt_names");
            if (lua_type(L, -1) == T_STR) c.rt_names = lua_tolstring(L, -1, nullptr);
            lua_settop(L, -2);
            lua_getfield(L, 1, "rt_watch");
            if (lua_type(L, -1) == T_STR) c.rt_watch = lua_tolstring(L, -1, nullptr);
            lua_settop(L, -2);
            lua_getfield(L, 1, "rt_crc");
            if (lua_type(L, -1) == T_STR) c.rt_crc = lua_tolstring(L, -1, nullptr);
            lua_settop(L, -2);
            if (num(L, "rt_crc_secs", v)) c.rt_crc_secs = (float)v;
            if (num(L, "rt_gamma", v)) c.rt_gamma = (float)v;
            lua_getfield(L, 1, "rec_source");   // "screen" (default) or an engine render target name, e.g. "mfd8"
            if (lua_type(L, -1) == T_STR) { c.rec_rt_name = lua_tolstring(L, -1, nullptr); if (c.rec_rt_name == "screen") c.rec_rt_name.clear(); }
            lua_settop(L, -2);
            lua_getfield(L, 1, "rec_extra");   // "RT[:label],..." extra render targets, one mp4 each (absent / "" / "none" = off)
            if (lua_type(L, -1) == T_STR) c.rec_extra = lua_tolstring(L, -1, nullptr);
            lua_settop(L, -2);
            if (num(L, "rec_extra_fx", v)) c.rec_extra_fx = v != 0;
            readGopro(L, c);
            if (num(L, "strike_on", v)) c.strike_on = v < 0 ? 0 : (v > 2 ? 2 : (int)v);   // external cameras EXT1 / EXT2 (the hook sends it only when > 0)
        }
        std::string err;
        if (!gc::init(c, err) || !gc::hook_install(err)) { gc::logf("init failed: %s", err.c_str()); return fail(L, err); }
        gc::joy_refresh();
        ensureProbe(c);
        lua_pushboolean(L, 1);
        return 1;
    } catch (const std::exception& e) { return fail(L, e.what()); } catch (...) { return fail(L, "exception"); }
}

// gopro_config{gopro_rec=, gopro_cams=, gopro_fps=, gopro_max_height=, gopro_bitrate=, gp1_crop= ...} -> true | nil, why   live GoPro settings for the NEXT recording (the table says everything: absent key = default);
// refused (nil, "a recording is running") while a recording runs, nothing changes then, the caller asks again at the next start
int l_gopro_config(lua_State* L) {
    try {
        if (lua_type(L, 1) != T_TABLE) return fail(L, "gopro_config needs a table");
        gc::Config c;
        readGopro(L, c);
        std::string why;
        if (!gc::gopro_configure(c, why)) return fail(L, why);
        ensureProbe(gc::config());
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_trigger(lua_State* L) {
    try {
        const char* p = lua_tolstring(L, 1, nullptr);
        std::string err;
        if (!gc::trigger(p ? p : "", lua_tonumber(L, 2), err)) { gc::logf("trigger failed: %s", err.c_str()); return fail(L, err); }
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_stop(lua_State* L) {
    try { gc::stop(); } catch (...) { gc::logf("stop exception"); }
    lua_pushboolean(L, 1);
    return 1;
}

int l_status(lua_State* L) {
    try {
        gc::Status s = gc::status();
        lua_pushstring(L, s.rec ? "rec" : "idle");
        lua_pushinteger(L, s.frames);
        lua_pushstring(L, s.path.c_str());
        return 3;
    } catch (...) { lua_pushstring(L, "idle"); lua_pushinteger(L, 0); lua_pushstring(L, ""); return 3; }
}

int l_fx(lua_State* L) {
    gc::set_fx((float)lua_tonumber(L, 1), (float)lua_tonumber(L, 2));
    lua_pushboolean(L, 1);
    return 1;
}

int l_joy_down(lua_State* L) {
    bool d = false;
    try {
        const char* g = lua_tolstring(L, 1, nullptr);
        d = g && gc::joy_down(g, (int)lua_tonumber(L, 2));
    } catch (...) {}
    lua_pushboolean(L, d);
    return 1;
}

std::string str_field_at(lua_State* L, int idx, const char* k) {
    lua_getfield(L, idx, k);
    std::string r;
    if (lua_type(L, -1) == T_STR) { size_t n = 0; const char* p = lua_tolstring(L, -1, &n); if (p) r.assign(p, n); }
    lua_settop(L, -2);
    return r;
}
std::string str_field(lua_State* L, const char* k) { return str_field_at(L, 1, k); }

int l_inject(lua_State* L) {
    try {
        if (lua_type(L, 1) != T_TABLE) return fail(L, "inject needs a table");
        std::string lp = str_field(L, "log_path");
        if (!lp.empty()) gc::set_log_path(lp);
        std::vector<gc::InjTarget> targets;
        lua_getfield(L, 1, "targets");   // array of { match =, chunk = }
        int arr = lua_gettop(L);
        if (lua_type(L, arr) != T_TABLE) return fail(L, "inject needs targets = { {match=, chunk=}, ... }");
        for (int i = 1, n = (int)lua_objlen(L, arr); i <= n; i++) {
            lua_rawgeti(L, arr, i);
            int e = lua_gettop(L);
            if (lua_type(L, e) == T_TABLE) {
                gc::InjTarget t;
                t.match = str_field_at(L, e, "match");
                t.chunk = str_field_at(L, e, "chunk");
                targets.push_back(t);
            }
            lua_settop(L, arr);
        }
        std::string err;
        if (!gc::inject_install(targets, "lua.dll", err)) { gc::logf("inject off: %s", err.c_str()); return fail(L, err); }
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_vt_probe(lua_State* L) {
    try {
        std::string msg;
        gc::VtSpec spec = gc::vt_default_spec();
        if (lua_type(L, 1) == T_NUM) spec.force_mode = (int)lua_tonumber(L, 1);
        if (lua_type(L, 2) == T_NUM) spec.keep_rolling = (int)lua_tonumber(L, 2);
        if (lua_type(L, 3) == T_NUM) spec.rt_fps = (int)lua_tonumber(L, 3);
        if (lua_type(L, 4) == T_NUM) spec.render_outside = (int)lua_tonumber(L, 4);
        if (lua_type(L, 5) == T_NUM) spec.hud_probe = (int)lua_tonumber(L, 5);   // HUD overlay variants
        if (lua_type(L, 6) == T_NUM) spec.hud_asp = lua_tonumber(L, 6);
        if (lua_type(L, 7) == T_NUM) spec.hud_secs = (int)lua_tonumber(L, 7);
        if (lua_type(L, 8) == T_NUM) gc::set_diag(lua_tonumber(L, 8) != 0);
        int r = gc::vt_probe_start(spec, msg);
        if (r == 1) return fail(L, msg);
        lua_pushboolean(L, 1);
        lua_pushstring(L, r == 0 ? "applied" : "pending");
        return 2;
    } catch (...) { return fail(L, "exception"); }
}

int l_cam_probe(lua_State* L) {   // cam_probe(on, dir): 1 = start the camera-probe timeline (guncam_campr.cpp; dir = absolute PNG folder), 0 = stop; -> boolean
    try { const char* d = lua_tolstring(L, 2, nullptr); lua_pushboolean(L, gc::campr_start(lua_type(L, 1) == T_BOOL ? lua_toboolean(L, 1) : lua_tonumber(L, 1) != 0, d ? d : "")); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_strike_arm(lua_State* L) {   // strike_arm(seconds): arm the strike camera for N s (the later deadline wins), re-raise gun_cam_start; false = no strike object registered
    try { lua_pushboolean(L, gc::campr_arm(lua_tonumber(L, 1))); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}

static bool nums(lua_State* L, int from, int to) { for (int i = from; i <= to; i++) if (lua_type(L, i) != T_NUM) return false; return true; }

int l_set_cam(lua_State* L) {   // set_cam(role, x, y, z, yaw, pitch, roll, fov) -> boolean
    try {
        const char* r = lua_type(L, 1) == T_STR ? lua_tolstring(L, 1, nullptr) : nullptr;
        lua_pushboolean(L, r && nums(L, 2, 8) && gc::campr_set_cam(r, lua_tonumber(L, 2), lua_tonumber(L, 3), lua_tonumber(L, 4), lua_tonumber(L, 5), lua_tonumber(L, 6), lua_tonumber(L, 7), lua_tonumber(L, 8)));
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_ext_write(lua_State* L) {   // ext_write(n, offset, kind, x, y, z) -> boolean: lab, writes three float (kind 0) / double (kind 1) values into the EXT<n> camera object at that byte offset
    try {
        const bool a = nums(L, 1, 6);
        lua_pushboolean(L, a && gc::campr_ext_write((int)lua_tonumber(L, 1), (int)lua_tonumber(L, 2), (int)lua_tonumber(L, 3), lua_tonumber(L, 4), lua_tonumber(L, 5), lua_tonumber(L, 6)));
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_set_gopro(lua_State* L) {   // set_gopro(n, x, y, z, yaw, pitch, roll, fov) -> boolean
    try {
        const double n = nums(L, 1, 8) ? lua_tonumber(L, 1) : 0;
        lua_pushboolean(L, n >= 1 && n <= 3 && n == (int)n && gc::gopro_set((int)n, lua_tonumber(L, 2), lua_tonumber(L, 3), lua_tonumber(L, 4), lua_tonumber(L, 5), lua_tonumber(L, 6), lua_tonumber(L, 7), lua_tonumber(L, 8)));
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_gopro_enable(lua_State* L) {   // gopro_enable(mode) -> boolean
    try {
        const double m = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1;
        lua_pushboolean(L, m >= 0 && m <= 2 && m == (int)m && gc::gopro_enable((int)m));
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_gopro_hide(lua_State* L) {   // gopro_hide(on): on = 0 | 1 | boolean
    try {
        const int ty = lua_type(L, 1);
        const double v = ty == T_BOOL ? (lua_toboolean(L, 1) ? 1 : 0) : (ty == T_NUM ? lua_tonumber(L, 1) : -1);
        const bool ok = v == 0 || v == 1;
        if (ok) gc::gopro_hide_set((int)v);
        lua_pushboolean(L, ok);
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_gopro_hide_main(lua_State* L) {   // gopro_hide_main(n): n = 0..4
    try {
        const double v = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1;
        const bool ok = v == 0 || v == 1 || v == 2 || v == 3 || v == 4;
        if (ok) gc::gopro_hide_main((int)v);
        lua_pushboolean(L, ok);
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_gopro_site(lua_State* L) {   // gopro_site(mode) -> boolean
    try { const double m = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1; lua_pushboolean(L, m >= 0 && m <= 2 && m == (int)m && gc::gopro_site((int)m)); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_gopro_off(lua_State* L) {   // gopro_off(mask) -> boolean
    try { const double m = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1; lua_pushboolean(L, m >= 0 && m <= 7 && m == (int)m && gc::gopro_off((int)m)); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_gopro_off_mode(lua_State* L) {   // gopro_off_mode(0..3) -> boolean
    try { const double m = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1; lua_pushboolean(L, m >= 0 && m <= 3 && m == (int)m && gc::gopro_off_mode((int)m)); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_log_mute(lua_State* L) {   // log_mute(0|1) -> boolean
    try { const double m = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1; lua_pushboolean(L, (m == 0 || m == 1) && gc::log_mute((int)m)); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}
int l_fps_cap(lua_State* L) {   // fps_cap(0 | 10..240) -> boolean
    try { const double m = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1; lua_pushboolean(L, (m == 0 || (m >= 10 && m <= 240)) && m == (int)m && gc::fps_cap((int)m)); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}
int l_frame_dump(lua_State* L) {   // frame_dump(1..600) -> boolean
    try { const double m = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : -1; lua_pushboolean(L, m >= 1 && m <= 600 && m == (int)m && gc::frame_dump((int)m)); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_postfx_built(lua_State* L) { lua_pushboolean(L, gc::kPostFxBuilt ? 1 : 0); return 1; }   // postfx_built() -> boolean: false in a build without the post-processing extension (the panel then hides its controls)

int l_gopro_hide_state(lua_State* L) {   // gopro_hide_state() -> number
    try { lua_pushinteger(L, (ptrdiff_t)gc::gopro_hide_state()); return 1; } catch (...) { lua_pushinteger(L, -1); return 1; }
}

int l_gopro_out_size(lua_State* L) {   // gopro_out_size(n) -> w, h   (0, 0 = n is not 1..3 / not recorded yet in this session)
    try {
        int w = 0, h = 0;
        const double n = lua_type(L, 1) == T_NUM ? lua_tonumber(L, 1) : 0;
        if (n == (int)n) gc::gopro_out_size((int)n, &w, &h);
        lua_pushinteger(L, (ptrdiff_t)w); lua_pushinteger(L, (ptrdiff_t)h); return 2;
    } catch (...) { lua_pushinteger(L, 0); lua_pushinteger(L, 0); return 2; }
}

int l_set_cam_rec(lua_State* L) {   // set_cam_rec(role, on): on = 0 | 1 | boolean
    try {
        const char* r = lua_type(L, 1) == T_STR ? lua_tolstring(L, 1, nullptr) : nullptr;
        int ty = lua_type(L, 2);
        lua_pushboolean(L, r && (ty == T_NUM || ty == T_BOOL) && gc::campr_set_cam_rec(r, ty == T_BOOL ? lua_toboolean(L, 2) != 0 : lua_tonumber(L, 2) != 0));
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_strike_view(lua_State* L) {   // strike_view(seconds)
    try { lua_pushboolean(L, gc::campr_view(lua_tonumber(L, 1))); return 1; } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_preview(lua_State* L) {   // preview(rt_name, path, max_px): the next Present saves that render target (or "test" = a counter gradient) as PNG; -> queued?
    try {
        const char* r = lua_tolstring(L, 1, nullptr);
        const char* p = lua_tolstring(L, 2, nullptr);
        float c[4];
        const bool hc = nums(L, 4, 7);   // the four optional crop numbers (normalised, origin top left); anything else = the whole picture
        if (hc) for (int i = 0; i < 4; i++) c[i] = (float)lua_tonumber(L, 4 + i);
        lua_pushboolean(L, r && p && gc::preview_request(r, p, (int)lua_tonumber(L, 3), false, hc ? c : nullptr, (int)lua_tonumber(L, 8)));   // optional 8th: GoPro 1..3 (the grab of that cell when there is one); an old caller / dll ignores it
        return 1;
    } catch (...) { lua_pushboolean(L, 0); return 1; }
}

int l_hud_status(lua_State* L) {   // "off" | "wait" | "run" | "done"
    try { lua_pushstring(L, gc::hud_state()); } catch (...) { lua_pushstring(L, "off"); }
    return 1;
}

int l_event(lua_State* L) {
    try {
        const char* n = lua_tolstring(L, 1, nullptr);
        std::string err;
        if (!gc::raise_event(n ? n : "", err)) return fail(L, err);
        lua_pushboolean(L, 1);
        lua_pushinteger(L, (ptrdiff_t)GetCurrentThreadId());
        return 2;
    } catch (...) { return fail(L, "exception"); }
}

int l_arg_get(lua_State* L) {   // arg_get(n) -> number | nil, err
    try {
        float v = 0;
        std::string err;
        if (!gc::cockpit_arg_get((int)lua_tonumber(L, 1), v, err)) return fail(L, err);
        lua_pushnumber(L, v);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_arg_set(lua_State* L) {   // arg_set(n, value) -> true | nil, err
    try {
        std::string err;
        if (!gc::cockpit_arg_set((int)lua_tonumber(L, 1), (float)lua_tonumber(L, 2), err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_view_rules(lua_State* L) {   // view_rules({ {arg, main_value, gopro_value}, ... }) -> true | nil, err   (empty table = clear)
    try {
        gc::ViewRule r[4];
        int n = (int)lua_objlen(L, 1);
        if (n > 4) return fail(L, "at most 4 view rules");
        for (int i = 0; i < n; i++) {
            lua_rawgeti(L, 1, i + 1);
            lua_rawgeti(L, -1, 1); lua_rawgeti(L, -2, 2); lua_rawgeti(L, -3, 3);
            r[i] = { (int)lua_tonumber(L, -3), (float)lua_tonumber(L, -2), (float)lua_tonumber(L, -1) };
            lua_settop(L, -5);
        }
        std::string err;
        if (!gc::viewport_rules(r, n, err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_skip_rules(lua_State* L) {   // skip_rules({counts}, mode, {x0, y0, x1, y1} | nil, {W, H} | nil, {nth...} | nil, {W, H} | nil [, skipcells 1 | nil [, {slot...} | nil]]) -> true | nil, err   (no counts and no census = clear)
    try {
        unsigned c[48], nth[16];
        int n = (int)lua_objlen(L, 1);
        if (n > 48) return fail(L, "at most 48 index counts");
        for (int i = 0; i < n; i++) {
            lua_rawgeti(L, 1, i + 1);
            double v = lua_tonumber(L, -1);
            lua_settop(L, -2);
            if (!(v >= 1 && v <= 4294967295.0)) return fail(L, "index count out of range 1..4294967295");
            c[i] = (unsigned)v;
        }
        const char* ms = lua_type(L, 2) == T_STR ? lua_tolstring(L, 2, nullptr) : "rect";
        gc::DfConfig cfg;
        cfg.mode = !strcmp(ms, "rect") ? gc::DF_RECT : !strcmp(ms, "all") ? gc::DF_ALL : !strcmp(ms, "none") ? gc::DF_NONE : !strcmp(ms, "nth") ? gc::DF_NTH : !strcmp(ms, "main") ? gc::DF_MAIN : !strcmp(ms, "cells") ? gc::DF_CELLS : -1;
        float r[4];
        if (lua_type(L, 3) == T_TABLE) {
            for (int i = 0; i < 4; i++) { lua_rawgeti(L, 3, i + 1); r[i] = (float)lua_tonumber(L, -1); lua_settop(L, -2); }
            cfg.rect = r;
        }
        auto pair = [&](int idx, int* w, int* h) {
            if (lua_type(L, idx) != T_TABLE) return;
            lua_rawgeti(L, idx, 1); *w = (int)lua_tonumber(L, -1); lua_settop(L, -2);
            lua_rawgeti(L, idx, 2); *h = (int)lua_tonumber(L, -1); lua_settop(L, -2);
        };
        pair(4, &cfg.size_w, &cfg.size_h);
        if (lua_type(L, 5) == T_TABLE) {
            int k = (int)lua_objlen(L, 5);
            if (k > 16) return fail(L, "at most 16 skipnth entries");
            for (int i = 0; i < k; i++) { lua_rawgeti(L, 5, i + 1); double v = lua_tonumber(L, -1); lua_settop(L, -2); nth[i] = v >= 1 && v <= 1e9 ? (unsigned)v : 0; }
            cfg.nth = nth; cfg.nnth = k;
        }
        pair(6, &cfg.census_w, &cfg.census_h);
        if (lua_type(L, 7) == T_NUM) cfg.xcells = lua_tonumber(L, 7) == 1;   // skipcells 1
        if (lua_type(L, 9) == T_NUM) cfg.shadow = lua_tonumber(L, 9) == 1;   // shadowhold 1 (thresholds: 10 = shadowthr, 11 = shadowmax; default 30 / 8)
        if (lua_type(L, 10) == T_NUM) { const double v = lua_tonumber(L, 10); cfg.shadow_thr = v >= 1 && v <= 1000 ? (unsigned)v : 0; }
        if (lua_type(L, 11) == T_NUM) { const double v = lua_tonumber(L, 11); cfg.shadow_max = v >= 1 && v <= 60 ? (unsigned)v : 0; }
        if (lua_type(L, 8) == T_TABLE) {   // skipslots: slot numbers 0..15 -> bit mask
            const int k = (int)lua_objlen(L, 8);
            if (k > 16) return fail(L, "at most 16 skipslots entries");
            for (int i = 0; i < k; i++) { lua_rawgeti(L, 8, i + 1); const double v = lua_tonumber(L, -1); lua_settop(L, -2); if (!(v >= 0 && v <= 15 && v == (int)v)) return fail(L, "skipslots: slot numbers are 0..15"); cfg.xslots |= 1u << (int)v; }
        }
        cfg.counts = c; cfg.n = n;
        std::string err;
        if (!gc::draw_filter_config(cfg, err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_compose_census(lua_State* L) {   // compose_census(frames 0..10, label [, "key=value ..."]) -> true | nil, err   arg lab `composecensus`: edge triggered on the label, see guncam_drawfilter.cpp
    try {
        std::string err;
        const char* ps = lua_type(L, 3) == T_STR ? lua_tolstring(L, 3, nullptr) : "";
        if (!gc::compose_census((int)lua_tonumber(L, 1), (int)lua_tonumber(L, 2), ps ? ps : "", err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_compose_rules(lua_State* L) {   // compose_rules("<one composerule per line>") -> true | nil, err   (empty string = clear); see guncam_drawfilter.cpp
    try {
        std::string err;
        const char* ts = lua_type(L, 1) == T_STR ? lua_tolstring(L, 1, nullptr) : "";
        if (!gc::compose_rules(ts ? ts : "", err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_vp_rect(lua_State* L) {   // vp_rect(n, x, y, w, h) -> true | nil, err;  vp_rect(n) withdraws. Experimental, see guncam.h
    try {
        std::string err;
        const bool on = lua_type(L, 2) == T_NUM;
        if (lua_type(L, 1) != T_NUM) return fail(L, "vp_rect: n is not a number");
        if (on && !nums(L, 2, 5)) return fail(L, "vp_rect: x y w h must all be numbers");
        if (on) for (int i = 2; i <= 5; i++) if (lua_tonumber(L, i) != (int)lua_tonumber(L, i)) return fail(L, "vp_rect: x y w h must be whole numbers");
        if (!gc::vp_rect((int)lua_tonumber(L, 1), on, on ? (int)lua_tonumber(L, 2) : 0, on ? (int)lua_tonumber(L, 3) : 0, on ? (int)lua_tonumber(L, 4) : 0, on ? (int)lua_tonumber(L, 5) : 0, err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_vp_poke(lua_State* L) {   // vp_poke(n, offset, kind 0 = int32 | 1 = float, value) -> true | nil, err;  vp_poke(n, offset) withdraws
    try {
        std::string err;
        if (lua_type(L, 1) != T_NUM || lua_type(L, 2) != T_NUM) return fail(L, "vp_poke: n and offset must be numbers");
        const bool on = lua_type(L, 4) == T_NUM;
        if (!gc::vp_poke((int)lua_tonumber(L, 1), (int)lua_tonumber(L, 2), lua_tonumber(L, 3) != 0, on ? lua_tonumber(L, 4) : 0.0, on, err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_vp_dump(lua_State* L) {   // vp_dump(n, label) -> true | nil, err;  label "" withdraws (the same label can fire again)
    try {
        std::string err;
        if (lua_type(L, 1) != T_NUM) return fail(L, "vp_dump: n is not a number");
        const char* lb = lua_type(L, 2) == T_STR ? lua_tolstring(L, 2, nullptr) : "";
        if (!gc::vp_dump((int)lua_tonumber(L, 1), lb, err)) return fail(L, err);
        lua_pushboolean(L, 1);
        return 1;
    } catch (...) { return fail(L, "exception"); }
}

int l_shutdown(lua_State* L) {
    try { gc::shutdown(); } catch (...) { gc::logf("shutdown exception"); }
    lua_pushboolean(L, 1);
    return 1;
}

int l_key_down(lua_State* L) {
    bool down = false;
    try {
        int vk = (int)lua_tonumber(L, 1);
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        down = pid == GetCurrentProcessId() && (GetAsyncKeyState(vk) & 0x8000) != 0;
    } catch (...) {}
    lua_pushboolean(L, down);
    return 1;
}

}  // namespace

extern "C" __declspec(dllexport) int luaopen_dcs_guncam(lua_State* L) {
    lua_createtable(L, 0, 32);
    struct { const char* n; lua_CFunction f; } fns[] = {{"init", l_init}, {"trigger", l_trigger}, {"stop", l_stop},
                                                         {"status", l_status}, {"shutdown", l_shutdown}, {"key_down", l_key_down}, {"postfx", l_fx}, {"joy_down", l_joy_down},
                                                         {"inject", l_inject}, {"event", l_event}, {"vt_probe", l_vt_probe}, {"hud_status", l_hud_status},
                                                         {"cam_probe", l_cam_probe}, {"strike_arm", l_strike_arm}, {"preview", l_preview},
                                                         {"set_cam", l_set_cam}, {"ext_write", l_ext_write}, {"set_gopro", l_set_gopro}, {"postfx_built", l_postfx_built}, {"gopro_enable", l_gopro_enable}, {"gopro_hide", l_gopro_hide}, {"gopro_hide_main", l_gopro_hide_main}, {"gopro_hide_state", l_gopro_hide_state}, {"gopro_site", l_gopro_site}, {"gopro_off", l_gopro_off}, {"gopro_off_mode", l_gopro_off_mode}, {"log_mute", l_log_mute}, {"fps_cap", l_fps_cap}, {"frame_dump", l_frame_dump}, {"gopro_out_size", l_gopro_out_size}, {"set_cam_rec", l_set_cam_rec}, {"strike_view", l_strike_view}, {"arg_get", l_arg_get}, {"arg_set", l_arg_set}, {"view_rules", l_view_rules}, {"skip_rules", l_skip_rules}, {"compose_census", l_compose_census}, {"compose_rules", l_compose_rules},
                                                         {"vp_rect", l_vp_rect}, {"vp_poke", l_vp_poke}, {"vp_dump", l_vp_dump}, {"gopro_config", l_gopro_config}};
    for (auto& e : fns) { lua_pushcclosure(L, e.f, 0); lua_setfield(L, -2, e.n); }
    return 1;
}

#ifdef GUNCAM_TESTS   // the plain C test surface below is only built when the local tests are present
// ---- plain C surface (no Lua involved) ----
extern "C" {
static std::string g_t_crc, g_t_rec, g_t_extra; static int g_t_extra_fx = 0, g_t_strike = 0; static int g_t_gp_br = 0, g_t_gp_mh = 720; static int g_t_gp_rec = 0, g_t_gp_cams = 0, g_t_gp_fps = 15; static float g_t_crc_secs = 1.0f, g_t_gamma = 1.5f;   // g_t_gp_fps: GoPro stays at 15 fps unless set otherwise; 0 = the Config default
__declspec(dllexport) void guncam_c_probe_opts(const char* crc_name, float crc_secs, const char* rec_source, float gamma) {   // tests: the extra keys of the NEXT guncam_c_probe
    g_t_crc = crc_name ? crc_name : ""; g_t_crc_secs = crc_secs; g_t_rec = rec_source ? rec_source : ""; g_t_gamma = gamma;
}
__declspec(dllexport) void guncam_c_rec_extra(const char* list, int fx) { g_t_extra = list ? list : ""; g_t_extra_fx = fx; }   // tests: rec_extra / rec_extra_fx of the NEXT guncam_c_init + guncam_c_probe
__declspec(dllexport) int guncam_c_init(int size, int fps, int bitrate, float cx, float cy, float ch, int post_fx, float preroll, const char* log_path, char* err, int errlen) {
    try {
        gc::Config c;
        c.size = size; c.fps = fps; c.bitrate = bitrate; c.cx = cx; c.cy = cy; c.ch = ch; c.post_fx = post_fx; c.preroll = preroll;
        if (log_path) c.log_path = log_path;
        c.rec_rt_name = g_t_rec; c.rt_gamma = g_t_gamma;   // set by guncam_c_probe_opts before the init (tests)
        c.rec_extra = g_t_extra; c.rec_extra_fx = g_t_extra_fx; c.strike_on = g_t_strike; c.gopro_rec = g_t_gp_rec; c.gopro_cams = g_t_gp_cams; c.gopro_bitrate = g_t_gp_br; c.gopro_max_height = g_t_gp_mh; if (g_t_gp_fps) c.gopro_fps = g_t_gp_fps;
        std::string e;
        if (gc::init(c, e) && gc::hook_install(e)) { gc::joy_refresh(); return 0; }
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_probe(const char* dir, const char* names, const char* watch, float secs, char* err, int errlen) {   // after guncam_c_init
    try {
        gc::Config c;
        c.rt_probe = 1; c.probe_dir = dir ? dir : ""; c.rt_names = names ? names : ""; c.rt_watch = watch ? watch : ""; c.rt_secs = secs;
        c.rt_crc = g_t_crc; c.rt_crc_secs = g_t_crc_secs; c.rec_rt_name = g_t_rec; c.rt_gamma = g_t_gamma; c.rec_extra = g_t_extra; c.rec_extra_fx = g_t_extra_fx; c.strike_on = g_t_strike; c.gopro_rec = g_t_gp_rec; c.gopro_cams = g_t_gp_cams; c.gopro_bitrate = g_t_gp_br; c.gopro_max_height = g_t_gp_mh; if (g_t_gp_fps) c.gopro_fps = g_t_gp_fps;
        std::string e;
        if (gc::probe_start(c, e)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_probe_save(const char* path, const unsigned char* px, int w, int h, int pitch, int fmt) { std::string e; try { return gc::probe_save_pixels(path, px, w, h, pitch, fmt, e) ? 0 : 1; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_trigger(const char* path, double seconds) { std::string e; try { return gc::trigger(path, seconds, e) ? 0 : 1; } catch (...) { return 2; } }
__declspec(dllexport) void guncam_c_fx(float gunfire, float buffet) { gc::set_fx(gunfire, buffet); }
__declspec(dllexport) int guncam_c_joy_down(const char* guid, int n) { try { return gc::joy_down(guid ? guid : "", n) ? 1 : 0; } catch (...) { return 0; } }
__declspec(dllexport) int guncam_c_guid_eq(const char* a, const char* b) { try { return gc::joy_guid_equal(a ? a : "", b ? b : "") ? 1 : 0; } catch (...) { return 0; } }
static std::vector<gc::InjTarget>& staged() { static std::vector<gc::InjTarget> v; return v; }
__declspec(dllexport) void guncam_c_inject_target(const char* match, const char* chunk) {   // tests: stage a target, then guncam_c_inject_go
    try { gc::InjTarget t; t.match = match ? match : ""; t.chunk = chunk ? chunk : ""; staged().push_back(t); } catch (...) {}
}
__declspec(dllexport) int guncam_c_inject_go(const char* module, char* err, int errlen) {   // tests: fake lua.dll
    try {
        std::vector<gc::InjTarget> t;
        t.swap(staged());
        std::string e;
        if (gc::inject_install(t, module, e)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_inject(const char* chunk, const char* targets_csv, const char* module, char* err, int errlen) {   // tests: one chunk for every substring target of the list
    try {
        std::string ts = targets_csv ? targets_csv : "";
        for (size_t i = 0; i <= ts.size();) { size_t j = ts.find(',', i); if (j == std::string::npos) j = ts.size(); if (j > i) guncam_c_inject_target(ts.substr(i, j - i).c_str(), chunk); i = j + 1; }
        return guncam_c_inject_go(module, err, errlen);
    } catch (...) { return 2; }
}
// gun camera hook entry (a fake host module may stand in). Returns 0 applied / 1 refused / 2 pending; the message goes to err.
static int g_vt_force = 0, g_vt_cam = 0, g_vt_keep = 0, g_vt_fps = 30, g_vt_out = 0;
__declspec(dllexport) void guncam_c_vt_force(int mode) { g_vt_force = mode; }   // the force_mode of the NEXT guncam_c_vt (a start on an applied probe only updates it)
__declspec(dllexport) void guncam_c_vt_opts(unsigned cam_rva, int keep_rolling, int rt_fps, int render_outside) { g_vt_cam = (int)cam_rva; g_vt_keep = keep_rolling; g_vt_fps = rt_fps; g_vt_out = render_outside; }   // same: camera hook switch (0 = not hooked) + the two switches
__declspec(dllexport) int guncam_c_vt_status(char* out, int n) { try { std::string t(300, 0); bool a = gc::vt_status(&t[0], (int)t.size()); strncpy_s(out, n, t.c_str(), _TRUNCATE); return a ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_vt_cadence(long* out6) { gc::VtCad c; gc::vt_cadence_take(c); out6[0] = c.cam; out6[1] = c.camNew; out6[2] = c.upd; out6[3] = c.updOver; out6[4] = c.updGapMaxMs; out6[5] = c.mtOk ? 1 : 0; return 0; }   // tests: the `rt cadence:` accumulators (reset by the call)
__declspec(dllexport) int guncam_c_crc32(const unsigned char* p, int n) { return (int)gc::crc32_bytes(p, (size_t)n); }
static unsigned g_vt_draw = 0; static double g_vt_hud_asp = 0; static int g_vt_hud_secs = 40;
__declspec(dllexport) void guncam_c_vt_hud(unsigned draw_rva, double asp, int secs) { g_vt_draw = draw_rva; g_vt_hud_asp = asp; g_vt_hud_secs = secs; }   // draw hook switch (0 = HUD overlay off) for the NEXT guncam_c_vt
__declspec(dllexport) void guncam_c_hud_clock(unsigned long long ms) { gc::hud_set_clock(ms); }
__declspec(dllexport) void guncam_c_hud_arm() { gc::hud_note_inject_hit(); }
__declspec(dllexport) void guncam_c_hud_reset() { gc::hud_reset(); }
__declspec(dllexport) void guncam_c_hud_tick() { gc::hud_tick(); }
__declspec(dllexport) int guncam_c_hud_state(char* out, int n) { strncpy_s(out, n, gc::hud_state(), _TRUNCATE); return gc::hud_enabled() ? 1 : 0; }
__declspec(dllexport) int guncam_c_hud_tag() { return gc::hud_sample_tag(); }
__declspec(dllexport) void guncam_c_hud_sample(int tag, int px, int x0, int y0, int x1, int y1) { gc::HudScan s; s.px = px; s.x0 = x0; s.y0 = y0; s.x1 = x1; s.y1 = y1; gc::hud_sample(tag, s); }
__declspec(dllexport) int guncam_c_hud_png_due(char* tag, int n) { std::string t; bool d = gc::hud_png_due(t); strncpy_s(tag, n, t.c_str(), _TRUNCATE); return d ? 1 : 0; }
__declspec(dllexport) void guncam_c_hud_rt(int w, int h) { gc::hud_set_rt_size(w, h); }
__declspec(dllexport) void guncam_c_hud_name(int v, char* out, int n) { strncpy_s(out, n, gc::hud_variant_name(v), _TRUNCATE); }
__declspec(dllexport) void guncam_c_hud_configure(int on, double asp, int secs) { gc::hud_configure(on, asp, secs); }
__declspec(dllexport) void guncam_c_hud_force_start() { gc::hud_force_start(); }   // tests: start the cycle clock without a gun camera object
__declspec(dllexport) int guncam_c_hud_scan(const unsigned char* src, int w, int h, int pitch, int fmt, float gamma, int* out5) {   // convert (gc::convert_rgba) + green scan: px x0 y0 x1 y1
    try {
        std::vector<unsigned char> rgba((size_t)w * h * 4);
        gc::convert_rgba(src, w, h, pitch, fmt, gamma, rgba.data());
        gc::HudScan s = gc::hud_scan_rgba(rgba.data(), w, h);
        out5[0] = s.px; out5[1] = s.x0; out5[2] = s.y0; out5[3] = s.x1; out5[4] = s.y1;
        return 0;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_vt(const char* module, unsigned ts, unsigned size, unsigned vt_rva, unsigned init_rva, unsigned update_rva, unsigned event_rva, char* err, int errlen) {
    try {
        gc::VtSpec s;
        s.draw_rva = g_vt_draw; s.hud_probe = g_vt_draw != 0; s.hud_asp = g_vt_hud_asp; s.hud_secs = g_vt_hud_secs;
        s.module = module ? module : ""; s.timestamp = ts; s.size = size; s.vt_rva = vt_rva; s.init_rva = init_rva; s.update_rva = update_rva; s.event_rva = event_rva; s.force_mode = g_vt_force; s.cam_rva = (unsigned)g_vt_cam; s.keep_rolling = g_vt_keep; s.rt_fps = g_vt_fps; s.render_outside = g_vt_out;
        std::string m;
        int r = gc::vt_probe_start(s, m);
        if (err) strncpy_s(err, errlen, m.c_str(), _TRUNCATE);
        return r;
    } catch (...) { return 3; }
}
__declspec(dllexport) int guncam_c_cam_probe(int on, const char* dir) { try { return gc::campr_start(on, dir ? dir : "") ? 1 : 0; } catch (...) { return 2; } }   // tests: the camera-probe timeline, driven by guncam_c_cam_clock + guncam_c_cam_tick
__declspec(dllexport) void guncam_c_cam_tick() { try { gc::campr_tick(); } catch (...) {} }
__declspec(dllexport) void guncam_c_cam_clock(unsigned long long ms) { gc::campr_set_clock(ms); }
__declspec(dllexport) void guncam_c_gopro_q(int bitrate_bps, int max_height) { g_t_gp_br = bitrate_bps; g_t_gp_mh = max_height; }   // tests: gopro_bitrate / gopro_max_height of the NEXT guncam_c_init + guncam_c_probe (defaults 0 / 720)
__declspec(dllexport) int guncam_c_gopro_out(int n, int* w, int* h) { return gc::gopro_out_size(n, w, h) ? 1 : 0; }   // tests: gopro_out_size
__declspec(dllexport) void guncam_c_gopro_fps(int fps) { g_t_gp_fps = fps; }   // tests: gopro_fps of the NEXT guncam_c_init + guncam_c_probe (the test default is 15; 0 = leave the Config default, 30)
__declspec(dllexport) int guncam_c_gopro_config(int rec, int cams, int fps, int max_height, int bitrate_bps) {   // tests: the live path (mod.gopro_config): 0 accepted / 1 refused (recording) / 2 exception; crops = the defaults
    try {
        gc::Config c;
        c.gopro_rec = rec; c.gopro_cams = cams; c.gopro_fps = fps; c.gopro_max_height = max_height; c.gopro_bitrate = bitrate_bps;
        std::string why;
        if (!gc::gopro_configure(c, why)) return 1;
        ensureProbe(gc::config());
        return 0;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_extras_copies(const char* label) { try { return gc::extras_copies(label ? label : ""); } catch (...) { return -2; } }   // tests: staging copies of one extra source since the probe started (-1 = no such source)
__declspec(dllexport) void guncam_c_gopro(int rec, int cams) { g_t_gp_rec = rec; g_t_gp_cams = cams; }   // tests: gopro_rec / gopro_cams of the NEXT guncam_c_init + guncam_c_probe (crops = the defaults)
__declspec(dllexport) void guncam_c_strike_on(int n) { g_t_strike = n; gc::campr_ext_configure(n); }   // tests: strike_on of the NEXT guncam_c_init / guncam_c_probe, and the camera count now
__declspec(dllexport) int guncam_c_set_cam(const char* role, double x, double y, double z, double yaw, double pitch, double roll, double fov) { try { return gc::campr_set_cam(role, x, y, z, yaw, pitch, roll, fov) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) void guncam_c_ext_forget() { gc::campr_ext_forget(); }   // forget the remembered camera object position
__declspec(dllexport) int guncam_c_ext_write(int n, int off, int kind, double x, double y, double z) { try { return gc::campr_ext_write(n, off, kind, x, y, z) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_set_gopro(int n, double x, double y, double z, double yaw, double pitch, double roll, double fov, const char* module) { try { return gc::gopro_set(n, x, y, z, yaw, pitch, roll, fov, module) ? 1 : 0; } catch (...) { return 2; } }   // tests: module = the fake CockpitBase.dll
__declspec(dllexport) int guncam_c_gopro_enable(int mode) { try { return gc::gopro_enable(mode) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_gopro_off(int mask) { try { return gc::gopro_off(mask) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_gopro_hide_off_token() { return gc::gopro_hide_off_token(); }   // tests only
__declspec(dllexport) int guncam_c_gopro_off_mode(int mode) { try { return gc::gopro_off_mode(mode) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_log_mute(int on) { try { return gc::log_mute(on) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_fps_cap(int n) { try { return gc::fps_cap(n) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_frame_dump(int n) { try { return gc::frame_dump(n) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_gopro_site(int mode) { try { return gc::gopro_site(mode) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_set_cam_rec(const char* role, int on) { try { return gc::campr_set_cam_rec(role, on != 0) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_strike_view(double seconds) { try { return gc::campr_view(seconds) ? 1 : 0; } catch (...) { return 2; } }
static char g_ext_fake[2][0x800];
__declspec(dllexport) void* guncam_c_ext_fake(int idx) {   // register a fake external camera object (identity aircraft matrix, position (100, 50, 200), fov 0.3 rad); returns it
    char* o = g_ext_fake[idx & 1];
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 100, 50, 200, 1}, f = 0.3f;
    memcpy(o + 0x2C0, m, 64); memcpy(o + 0x340, &f, 4);
    gc::campr_register_ext(o, idx & 1, 9 + (idx & 1));
    return o;
}
__declspec(dllexport) void guncam_c_ext_cam(int idx) { gc::campr_ext_cam(g_ext_fake[idx & 1], idx & 1, 0); }   // one Tcam call of that fake object
__declspec(dllexport) int guncam_c_strike_arm(double seconds) { try { return gc::campr_arm(seconds) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_preview_crop(const char* rt, const char* path, int max_px, float x0, float y0, float x1, float y1) { try { const float c[4] = {x0, y0, x1, y1}; return gc::preview_request(rt ? rt : "", path ? path : "", max_px, false, c) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_preview_gp(const char* rt, const char* path, int max_px, float x0, float y0, float x1, float y1, int gp) { try { const float c[4] = {x0, y0, x1, y1}; return gc::preview_request(rt ? rt : "", path ? path : "", max_px, false, c, gp) ? 1 : 0; } catch (...) { return 2; } }   // tests
__declspec(dllexport) int guncam_c_preview(const char* rt, const char* path, int max_px) { try { return gc::preview_request(rt ? rt : "", path ? path : "", max_px) ? 1 : 0; } catch (...) { return 2; } }
__declspec(dllexport) int guncam_c_vt_pending() { try { gc::vt_probe_pending(); return gc::vt_probe_applied() ? 1 : 0; } catch (...) { return 3; } }
__declspec(dllexport) void guncam_c_vt_remove() { try { gc::vt_probe_remove(); } catch (...) {} }
__declspec(dllexport) int guncam_c_event(const char* name, const char* module, char* err, int errlen) {
    try {
        std::string e;
        if (gc::raise_event(name ? name : "", e, module)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_arg_get(int arg, float* out, const char* module, char* err, int errlen) {   // tests: 0 ok / 1 refused (err) / 2 exception
    try {
        std::string e;
        if (gc::cockpit_arg_get(arg, *out, e, module)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_arg_set(int arg, float v, const char* module, char* err, int errlen) {
    try {
        std::string e;
        if (gc::cockpit_arg_set(arg, v, e, module)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_view_rules(int n, const int* args, const float* mains, const float* gopros, const char* module, char* err, int errlen) {   // tests: 0 ok / 1 refused (err) / 2 exception
    try {
        gc::ViewRule r[4];
        for (int i = 0; i < n && i < 4; i++) r[i] = { args[i], mains[i], gopros[i] };
        std::string e;
        if (gc::viewport_rules(r, n, e, module)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_compose_rules(const char* text, char* err, int errlen) { try { std::string e; bool ok = gc::compose_rules(text ? text : "", e); if (err && errlen > 0) strncpy_s(err, errlen, e.c_str(), _TRUNCATE); return ok ? 0 : 1; } catch (...) { return 2; } }   // tests: arg lab composerule
__declspec(dllexport) int guncam_c_vp_rect(int n, int on, int x, int y, int w, int h, const char* module, char* err, int errlen) {   // tests: 0 ok / 1 refused (err) / 2 exception
    try {
        std::string e;
        if (gc::vp_rect(n, on != 0, x, y, w, h, e, module)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_vp_poke(int n, int off, int is_float, double v, int on, const char* module, char* err, int errlen) {
    try {
        std::string e;
        if (gc::vp_poke(n, off, is_float != 0, v, on != 0, e, module)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_vp_dump(int n, const char* label, const char* module, char* err, int errlen) {
    try {
        std::string e;
        if (gc::vp_dump(n, label, e, module)) return 0;
        if (err) strncpy_s(err, errlen, e.c_str(), _TRUNCATE);
        return 1;
    } catch (...) { return 2; }
}
__declspec(dllexport) int guncam_c_vp_slot_of(unsigned flags, float fov) { return gc::vp_slot_of(flags, fov); }
__declspec(dllexport) long guncam_c_grab_refs(int gp) { void* t = nullptr; if (!gc::compose_grab_get(gp, &t) || !t) return -1; return (long)((unsigned long (__stdcall*)(void*))(*(void***)t)[2])(t); }   // the reference count of the texture a grab rule filled for gp (our own AddRef from compose_grab_get already given back)
__declspec(dllexport) void guncam_c_vp_test_gap(void (*fn)()) { gc::vp_test_gap(fn); }   // tests: a call-back inside the vp hook between the engine write and the bookkeeping
__declspec(dllexport) void guncam_c_set_log(const char* path) { try { gc::set_log_path(path ? path : ""); } catch (...) {} }
__declspec(dllexport) void guncam_c_stop() { try { gc::stop(); } catch (...) {} }
__declspec(dllexport) int guncam_c_status(long* frames) { gc::Status s = gc::status(); if (frames) *frames = s.frames; return s.rec ? 1 : 0; }
__declspec(dllexport) void guncam_c_shutdown() { try { gc::shutdown(); } catch (...) {} }
}
#endif  // GUNCAM_TESTS
