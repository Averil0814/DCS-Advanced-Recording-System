// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// Vtable thunks for the gun camera (ccGunCamera): they read and log engine state and return the original's result untouched; the opt-in fields (force_mode, keep_rolling, render_outside, hud_probe) are the only writes.
// All engine memory is read under SEH. Applied only when every module check holds (time stamp + size, expected function addresses); otherwise nothing is written.
#include "guncam.h"
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace gc {
namespace {

typedef uint64_t (*Fn4)(void*, void*, void*, void*);
const int SLOT_INIT = 2, SLOT_DRAW = 9, SLOT_UPDATE = 13, SLOT_EVENT = 16, SLOT_CAM = 21;
const int LUA_GLOBALS = -10002;
const char* DISP_NAME = "?globalDispatcher@@3PEAVIDispatcher@@EA";

struct V {
    std::mutex mu;
    std::atomic<bool> enabled{false}, applied{false}, refused{false};
    std::atomic<int> force{0};            // spec.force_mode, atomic: the engine thread reads it while a test (or a restart) sets it
    std::atomic<int> keep{0}, fps{30}, outside{0};   // spec.keep_rolling / rt_fps / render_outside, same reason
    VtSpec spec;
    HMODULE base = nullptr;
    void** vt = nullptr;
    Fn4 oInit = nullptr, oUpdate = nullptr, oEvent = nullptr, oCam = nullptr;
    bool camHooked = false, drawHooked = false;
    Fn4 oDraw = nullptr;
    // evidence for the "rt crc" log line (written by the update / camera thunks)
    std::atomic<ULONGLONG> lastUpdTick{0};
    std::atomic<unsigned> lastState{0}, last48c{0};
    std::atomic<int> last6b8{-1}, last6bc{0};   // -1 until the camera was asked for its first frame
    std::atomic<long> nUpd{0}, nCam{0};
    // cadence evidence (`rt cadence:` log line): per-interval accumulators, reset by vt_cadence_take()
    std::mutex cadMu;
    long cCamNew = 0, cMtSteps = 0, cUpdOver = 0, cUpd = 0, cCam = 0;
    double cMtLast = -1, cMtMaxStepMs = 0;
    int cUpdGapMaxMs = 0;
    long long cUpdLast = 0;
    bool mtOk = false;
};
V& v() { static V* x = new V; return *x; }

// ---- Lua 5.1 API, resolved by name at use ----
struct LuaApi {
    bool ok = false;
    int (*gettop)(void*) = nullptr;
    void (*settop)(void*, int) = nullptr;
    void (*pushstring)(void*, const char*) = nullptr;
    void (*rawget)(void*, int) = nullptr;
    int (*type)(void*, int) = nullptr;
    double (*tonumber)(void*, int) = nullptr;
    const char* (*tolstring)(void*, int, size_t*) = nullptr;
    // only needed by the writing thunk
    bool wok = false;
    void (*createtable)(void*, int, int) = nullptr;
    void (*pushvalue)(void*, int) = nullptr;
    void (*pushnumber)(void*, double) = nullptr;
    void (*rawset)(void*, int) = nullptr;
};
const LuaApi& lua() {
    static LuaApi a;
    if (!a.ok) {
        HMODULE m = GetModuleHandleA("lua.dll");
        if (!m) return a;
        a.gettop = (decltype(a.gettop))GetProcAddress(m, "lua_gettop");
        a.settop = (decltype(a.settop))GetProcAddress(m, "lua_settop");
        a.pushstring = (decltype(a.pushstring))GetProcAddress(m, "lua_pushstring");
        a.rawget = (decltype(a.rawget))GetProcAddress(m, "lua_rawget");
        a.type = (decltype(a.type))GetProcAddress(m, "lua_type");
        a.tonumber = (decltype(a.tonumber))GetProcAddress(m, "lua_tonumber");
        a.tolstring = (decltype(a.tolstring))GetProcAddress(m, "lua_tolstring");
        a.ok = a.gettop && a.settop && a.pushstring && a.rawget && a.type && a.tonumber && a.tolstring;
        a.createtable = (decltype(a.createtable))GetProcAddress(m, "lua_createtable");
        a.pushvalue = (decltype(a.pushvalue))GetProcAddress(m, "lua_pushvalue");
        a.pushnumber = (decltype(a.pushnumber))GetProcAddress(m, "lua_pushnumber");
        a.rawset = (decltype(a.rawset))GetProcAddress(m, "lua_rawset");
        a.wok = a.ok && a.createtable && a.pushvalue && a.pushnumber && a.rawset;
    }
    return a;
}
const char* tname(int t) {
    static const char* n[] = {"nil", "boolean", "lightuserdata", "number", "string", "table", "function", "userdata", "thread"};
    return (t >= 0 && t <= 8) ? n[t] : "?";
}
void app(char* out, int n, const char* fmt, ...) {
    int l = (int)strlen(out);
    if (l >= n - 1) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + l, n - l, fmt, ap);
    va_end(ap);
}

// globals[name] as a string ("" when it is not one). POD only (SEH).
void readGlobalString(void* L, const char* name, char* out, int n) {
    out[0] = 0;
    const LuaApi& A = lua();
    if (!L || !A.ok) return;
    int top = 0;
    __try {
        top = A.gettop(L);
        A.pushstring(L, name);
        A.rawget(L, LUA_GLOBALS);
        if (A.type(L, -1) == 4) { const char* s = A.tolstring(L, -1, nullptr); if (s) { strncpy_s(out, n, s, _TRUNCATE); } }
        A.settop(L, top);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        __try { A.settop(L, top); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// globals[name] as a number (false when it is not one). POD only (SEH).
bool readGlobalNumber(void* L, const char* name, double& out) {
    const LuaApi& A = lua();
    if (!L || !A.ok) return false;
    int top = 0;
    bool ok = false;
    __try {
        top = A.gettop(L);
        A.pushstring(L, name);
        A.rawget(L, LUA_GLOBALS);
        if (A.type(L, -1) == 3) { out = A.tonumber(L, -1); ok = true; }
        A.settop(L, top);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
        __try { A.settop(L, top); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return ok;
}

// options.plugins[src].gunCamera on Lua state L: the type of every step (and the number at the end), read-only
void readGunCamera(void* L, const char* src, char* out, int n) {
    out[0] = 0;
    const LuaApi& A = lua();
    if (!L) { app(out, n, "(no Lua state)"); return; }
    if (!A.ok) { app(out, n, "(lua.dll api not found)"); return; }
    int top = 0;
    __try {
        top = A.gettop(L);
        A.pushstring(L, "options");
        A.rawget(L, LUA_GLOBALS);
        int t = A.type(L, -1);
        app(out, n, "options=%s", tname(t));
        if (t == 5) {
            A.pushstring(L, "plugins");
            A.rawget(L, -2);
            t = A.type(L, -1);
            app(out, n, " plugins=%s", tname(t));
            if (t == 5) {
                A.pushstring(L, src);
                A.rawget(L, -2);
                t = A.type(L, -1);
                app(out, n, " [%s]=%s", src, tname(t));
                if (t == 5) {
                    A.pushstring(L, "gunCamera");
                    A.rawget(L, -2);
                    t = A.type(L, -1);
                    if (t == 3) app(out, n, " gunCamera=%g", A.tonumber(L, -1));
                    else app(out, n, " gunCamera=%s", tname(t));
                }
            }
        }
        A.settop(L, top);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        app(out, n, " (exception while reading)");
        __try { A.settop(L, top); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// options.plugins[src].gunCamera = value on Lua state L; `out` gets one phrase: what was there -> what is there now, or why nothing was done. POD only (SEH).
void writeGunCamera(void* L, const char* src, int value, char* out, int n) {
    app(out, n, "[%s] ", src);
    const LuaApi& A = lua();
    if (!L) { app(out, n, "no Lua state; "); return; }
    if (!A.wok) { app(out, n, "lua.dll write api not found; "); return; }
    int top = 0;
    __try {
        top = A.gettop(L);
        A.pushstring(L, "options");
        A.rawget(L, LUA_GLOBALS);
        int t = A.type(L, -1);
        if (t != 5) { app(out, n, "options is %s: not touched; ", tname(t)); A.settop(L, top); return; }
        A.pushstring(L, "plugins");
        A.rawget(L, -2);
        t = A.type(L, -1);
        if (t != 5) { app(out, n, "options.plugins is %s: not touched; ", tname(t)); A.settop(L, top); return; }
        A.pushstring(L, src);
        A.rawget(L, -2);
        t = A.type(L, -1);
        bool made = false;
        if (t != 5) {   // nil / anything else: a new table takes its place (stack: options, plugins, entry)
            A.settop(L, -2);
            A.createtable(L, 0, 1);
            A.pushstring(L, src);
            A.pushvalue(L, -2);
            A.rawset(L, -4);
            made = true;
            app(out, n, "entry was %s -> new table, ", tname(t));
        }
        A.pushstring(L, "gunCamera");
        A.rawget(L, -2);
        t = A.type(L, -1);
        if (t == 3) app(out, n, "gunCamera %g -> ", A.tonumber(L, -1)); else app(out, n, "gunCamera %s -> ", tname(t));
        A.settop(L, -2);
        A.pushstring(L, "gunCamera");
        A.pushnumber(L, (double)value);
        A.rawset(L, -3);
        app(out, n, "%d%s; ", value, made ? " (created)" : "");
        A.settop(L, top);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        app(out, n, "(exception while writing); ");
        __try { A.settop(L, top); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// ---- engine reads (SEH, POD) ----
template <class T> bool rd(const void* base, size_t off, T& out) {
    __try { out = *(const T*)((const char*)base + off); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template <class T> bool wr(void* base, size_t off, T val) {
    __try { *(T*)((char*)base + off) = val; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* dispatcherLua() {
    HMODULE m = GetModuleHandleA("Inter.dll");
    void** var = m ? (void**)GetProcAddress(m, DISP_NAME) : nullptr;
    if (!var) return nullptr;
    __try {
        void* d = *var;
        if (!d) return nullptr;
        void** vt = *(void***)d;
        return ((void* (*)(void*))vt[0xd0 / 8])(d);   // dispatcher call, same as the engine's own initialize()
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

struct InitInfo { void* indL = nullptr; void* dispL = nullptr; unsigned mode = 0xFFFFFFFF; bool okMode = false; char src[64]{}; char optInd[200]{}; char optDisp[200]{}; };
void collectInit(void* self, InitInfo& o) {
    o.okMode = rd(self, 0x6d8, o.mode);
    rd(self, 0x28, o.indL);
    o.dispL = dispatcherLua();
    readGlobalString(o.indL, "options_source", o.src, sizeof o.src);
    const char* eff = o.src[0] ? o.src : "MiG-15bis";   // the engine default
    readGunCamera(o.dispL, eff, o.optDisp, sizeof o.optDisp);
    readGunCamera(o.indL, eff, o.optInd, sizeof o.optInd);
}

// force_mode != 0, before the original initialize(): write gunCamera on the dispatcher's Lua state.
void preWrite(void* self, int force) {
    void* indL = nullptr;
    rd(self, 0x28, indL);
    void* dispL = dispatcherLua();
    char src[64];
    readGlobalString(indL, "options_source", src, sizeof src);
    char what[400] = "";
    writeGunCamera(dispL, "MiG-15bis", force, what, sizeof what);   // the engine default; also covers an options_source that is not readable yet
    if (src[0] && strcmp(src, "MiG-15bis") != 0) writeGunCamera(dispL, src, force, what, sizeof what);
    logf("vt: pre-write this=%p thread=%lu indicatorL(+0x28)=%p dispatcherL=%p options_source(indicator L)='%s': %s", self, GetCurrentThreadId(), indL, dispL, src, what);
}

// The indicator's Lua file sets gc_role = "STRIKE" for the second (strike) camera: registered with the camera probe, NOT a HUD camera. No gc_role: nothing registered (and a stale registration of this address is dropped).
bool registerStrike(void* self) {
    void* indL = nullptr;
    char role[16];
    rd(self, 0x28, indL);
    readGlobalString(indL, "gc_role", role, sizeof role);
    if (strcmp(role, "EXT1") == 0 || strcmp(role, "EXT2") == 0) {   // product path (ini strike_on): external camera, gun_cam_start held back until a release / strike_view
        double xrt = -1;
        readGlobalNumber(indL, "render_target", xrt);
        double lx = 0, ly = 0, lz = 0;
        const bool lok = readGlobalNumber(indL, "gc_local_x", lx) && readGlobalNumber(indL, "gc_local_y", ly) && readGlobalNumber(indL, "gc_local_z", lz);   // the Lua local pose position (gc_cam_e*.lua): the dll undoes it to recover the aircraft matrix
        const double loc[3] = {lx, ly, lz};
        campr_register_ext(self, role[3] - '1', (int)xrt, lok ? loc : nullptr);
        logf("vt: gc_role=%s this=%p render_target=%g: external camera registered (gun_cam_start held back until a release or strike_view; not treated as the HUD camera)", role, self, xrt);
        return true;
    }
    if (strcmp(role, "STRIKE") != 0) { campr_unregister(self); return false; }
    double rt = -1;
    readGlobalNumber(indL, "render_target", rt);
    campr_register_strike(self, (int)rt);
    logf("vt: gc_role=STRIKE this=%p render_target=%g: strike camera registered (gun_cam_start held back until strike_arm; not treated as the HUD camera)", self, rt);
    return true;
}

uint64_t Tinit(void* self, void* a2, void* a3, void* a4) {
    int force = v().force;
    if (force) preWrite(self, force);
    uint64_t r = v().oInit(self, a2, a3, a4);
    if (!registerStrike(self)) hud_after_init(self);   // registers the object when the F-16C injection armed it (inert otherwise)
    InitInfo o;
    collectInit(self, o);
    logf("vt: initialize this=%p thread=%lu mode(+0x6d8)=%u (0/3 hidden, 1 replay-only, else shown) indicatorL(+0x28)=%p dispatcherL=%p options_source(indicator L)='%s'",
         self, GetCurrentThreadId(), o.mode, o.indL, o.dispL, o.src);
    logf("vt: initialize this=%p  dispatcher L: %s  |  indicator L: %s", self, o.optDisp, o.optInd);
    if (force && o.okMode) {
        if (o.mode == 0) {
            bool ok = wr(self, 0x6d8, (unsigned)force);
            logf("vt: mode poked this=%p: the engine left mode(+0x6d8)=0, we wrote %d (%s)", self, force, ok ? "done" : "write failed");
        } else logf("vt: mode(+0x6d8)=%u was read by the engine itself (force_mode %d, no poke)", o.mode, force);
    }
    return r;
}

struct EvInfo { bool ok = false; char name[48]{}; };
void collectEvent(void* name, EvInfo& e) {
    size_t size = 0, cap = 0;
    const char* p = nullptr;
    if (!name || !rd(name, 0x10, size) || !rd(name, 0x18, cap)) return;
    if (cap > 15) { if (!rd(name, 0, p)) return; } else p = (const char*)name;
    if (size > 40) size = 40;
    __try { for (size_t i = 0; i < size; i++) e.name[i] = (p[i] >= 32 && p[i] < 127) ? p[i] : '?'; e.ok = true; } __except (EXCEPTION_EXECUTE_HANDLER) { e.name[0] = 0; }
}
bool firstSight(const char* name) {   // other events: each distinct name once (40 max)
    static std::mutex mu;
    static char seen[40][48];
    static int n = 0;
    std::lock_guard<std::mutex> l(mu);
    for (int i = 0; i < n; i++) if (strcmp(seen[i], name) == 0) return false;
    if (n >= 40) return false;
    strncpy_s(seen[n++], name, _TRUNCATE);
    return true;
}
uint64_t Tevent(void* self, void* name, void* a3, void* a4) {
    static std::atomic<int> gunLines{0};
    EvInfo e;
    collectEvent(name, e);
    if (e.ok) {
        bool gun = strncmp(e.name, "gun_cam", 7) == 0;
        if (gun ? (diag() && gunLines.fetch_add(1) < 300) : firstSight(e.name)) logf("vt: event '%s' this=%p thread=%lu", e.name, self, GetCurrentThreadId());
    }
    if (e.ok && campr_swallow(self, e.name)) return 0;   // gun_cam_start for the unarmed strike / external camera
    uint64_t r = v().oEvent(self, name, a3, a4);
    if (e.ok) campr_after_event(self, e.name);   // external camera: the finite window goes in AFTER the engine set its own
    return r;
}

struct UpInfo { unsigned state = 0, mode = 0, v48c = 0, v6b8 = 0, v6bc = 0; unsigned char win = 0, f4f8 = 0, f398 = 0; double t668 = 0, t6b0 = 0; int np = -1; int pur[8]{}; };
float asFloat(unsigned u) { float f; memcpy(&f, &u, 4); return f; }
void collectUpdate(void* self, UpInfo& u) {
    rd(self, 0x3a0, u.state); rd(self, 0x660, u.win); rd(self, 0x668, u.t668); rd(self, 0x6b0, u.t6b0);
    rd(self, 0x6d8, u.mode); rd(self, 0x4f8, u.f4f8); rd(self, 0x48c, u.v48c);
    rd(self, 0x398, u.f398); rd(self, 0x6b8, u.v6b8); rd(self, 0x6bc, u.v6bc);
    const char* b = nullptr; const char* e = nullptr;
    if (rd(self, 0x540, b) && rd(self, 0x548, e) && b && e >= b && (size_t)(e - b) <= 64 && ((e - b) & 3) == 0) {   // begin / end pointers of a vector<int>
        u.np = (int)((e - b) / 4);
        __try { for (int i = 0; i < u.np && i < 8; i++) u.pur[i] = ((const int*)b)[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { u.np = -2; }
    }
}
bool rateOk(void* self) {   // one line per object per second
    static std::mutex mu;
    static struct { void* o; ULONGLONG t; } tab[16];
    ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> l(mu);
    int free_ = -1;
    for (int i = 0; i < 16; i++) {
        if (tab[i].o == self) { if (now - tab[i].t < 1000) return false; tab[i].t = now; return true; }
        if (!tab[i].o && free_ < 0) free_ = i;
    }
    if (free_ < 0) free_ = (int)(now % 16);
    tab[free_] = {self, now};
    return true;
}
// keep_rolling, BEFORE the original update(): only while the gun_cam window is open. Every write is SEH-guarded, one field each.
struct Roll { void* o = nullptr; double start = -1e300; };
void rollLog(const char* msg, void* self) {   // the first few writes only
    static std::atomic<int> n{0};
    if (n.fetch_add(1) < 24) logf("vt: %s this=%p", msg, self);
}
void preRoll(void* self, int fps, bool ext = false) {   // ext = an external camera (strike_on): the window keeps its finite length so the engine ends it by itself
    unsigned char win = 0;
    if (!rd(self, 0x660, win) || win != 1) return;
    double len = 0;
    if (!ext && rd(self, 0x6b0, len) && len < 1e8 && wr(self, 0x6b0, 1e9)) rollLog("keep_rolling: window length -> 1e9 (never expires)", self);
    double t668 = 0;
    if (rd(self, 0x668, t668)) {   // a gun_cam_start moved the window start: carry the frame index on from the high-water mark instead of restarting at 0
        static std::mutex mu;
        static Roll tab[8];
        std::lock_guard<std::mutex> l(mu);
        Roll* r = nullptr;
        for (auto& e : tab) if (e.o == self) r = &e;
        if (!r) { for (auto& e : tab) if (!e.o) { r = &e; break; } if (!r) r = &tab[0]; r->o = self; r->start = -1e300; }
        if (r->start != t668) {
            r->start = t668;
            int hw = 0, base = 0;
            rd(self, 0x6b8, hw); rd(self, 0x6c0, base);
            if (hw < 0) hw = 0;
            if (base < hw && wr(self, 0x6c0, hw)) rollLog("keep_rolling: window restart, frame index base (+0x6c0) raised to the last rendered index (+0x6b8)", self);
        }
    }
    int sps = 0;
    if (fps >= 1 && fps <= 120 && rd(self, 0x678, sps) && sps != fps && wr(self, 0x678, fps)) rollLog("keep_rolling: shots_per_second (+0x678) set to rt_fps", self);
}
// render_outside, AFTER the original update(): only while a frame is wanted (state != 0).
void postOutside(void* self) {
    unsigned st = 0;
    if (!rd(self, 0x3a0, st) || st == 0) return;
    unsigned char always = 1;
    if (rd(self, 0x4f8, always) && always == 0 && wr(self, 0x4f8, (unsigned char)1)) rollLog("render_outside: render_target_always (+0x4f8) 0 -> 1", self);
    unsigned cnt = 1;
    if (rd(self, 0x48c, cnt) && cnt == 0 && wr(self, 0x48c, (unsigned)1)) rollLog("render_outside: (+0x48c) was 0 -> 1", self);
}
// model-time clock the camera pose is computed at. Read-only, SEH, -1 = not available.
typedef double (*MtFn)();
double callMt(MtFn fn) {   // SEH only (no objects in this frame)
    double t = -1;
    __try { t = fn(); } __except (EXCEPTION_EXECUTE_HANDLER) { t = -1; }
    return t;
}
double readModelTime() {
    static MtFn fn = [] { HMODULE m = GetModuleHandleA("World.dll"); return m ? (MtFn)GetProcAddress(m, "?GetModelTime@wTime@@SANXZ") : (MtFn)nullptr; }();
    return fn ? callMt(fn) : -1;
}
void cadUpdate() {   // update() thunk: gap to the previous update() call
    V& s = v();
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f);
    std::lock_guard<std::mutex> l(s.cadMu);
    if (s.cUpdLast) {
        int ms = (int)((q.QuadPart - s.cUpdLast) * 1000 / f.QuadPart);
        if (ms > s.cUpdGapMaxMs) s.cUpdGapMaxMs = ms;
        if (ms > 35) s.cUpdOver++;
    }
    s.cUpdLast = q.QuadPart;
    s.cUpd++;
}
uint64_t Tupdate(void* self, void* a2, void* a3, void* a4) {
    V& s = v();
    cadUpdate();
    if (diag() && rateOk(self)) {
        UpInfo u;
        collectUpdate(self, u);
        char pur[64] = "";
        for (int i = 0; i < u.np && i < 8; i++) app(pur, sizeof pur, "%s%d", i ? "," : "", u.pur[i]);
        logf("vt: update this=%p thread=%lu state(+0x3a0)=%u window(+0x660)=%u start(+0x668)=%.3f length(+0x6b0)=%.3f mode(+0x6d8)=%u purposes(%d)=[%s] (+0x4f8)=%u (+0x48c)=0x%X (+0x398)=%u (+0x6b8)=0x%X/%g (+0x6bc)=0x%X/%g",
             self, GetCurrentThreadId(), u.state, (unsigned)u.win, u.t668, u.t6b0, u.mode, u.np, pur, (unsigned)u.f4f8, u.v48c, (unsigned)u.f398, u.v6b8, asFloat(u.v6b8), u.v6bc, asFloat(u.v6bc));
    }
    const bool xcam = campr_role(self) >= 3;
    if (s.keep || xcam) preRoll(self, s.fps, xcam);
    uint64_t r = s.oUpdate(self, a2, a3, a4);
    if (s.outside) postOutside(self);
    unsigned st = 0, c48 = 0;
    int b8 = 0, bc = 0;
    rd(self, 0x3a0, st); rd(self, 0x48c, c48); rd(self, 0x6b8, b8); rd(self, 0x6bc, bc);
    s.lastState = st; s.last48c = c48; s.last6b8 = b8; s.last6bc = bc; s.nUpd++;
    s.lastUpdTick = GetTickCount64();
    return r;
}
uint64_t Tcam(void* self, void* a2, void* a3, void* a4) {   // camera thunk: counted only (+ the camera probe, guncam_campr.cpp)
    int role = campr_role(self);   // 1 = strike camera (not counted as the HUD camera), 2 = HUD camera while cam_probe runs, 0 = neither
    if (role == 1) { uint64_t r = v().oCam(self, a2, a3, a4); campr_cam(self, true, r); return r; }
    if (role >= 3) { uint64_t r = v().oCam(self, a2, a3, a4); campr_ext_cam(self, role - 3, r); return r; }   // external camera: pose written after the original, not counted as the HUD camera
    v().nCam++;
    {
        unsigned st = 0;
        rd(self, 0x3a0, st);
        double mt = readModelTime();
        V& s = v();
        std::lock_guard<std::mutex> l(s.cadMu);
        s.cCam++;
        if (st == 1) s.cCamNew++;
        if (mt >= 0) {
            s.mtOk = true;
            if (s.cMtLast >= 0 && mt != s.cMtLast) { s.cMtSteps++; double ms = (mt - s.cMtLast) * 1000; if (ms > s.cMtMaxStepMs) s.cMtMaxStepMs = ms; }
            s.cMtLast = mt;
        }
    }
    hud_note_cam(self);   // the cycle clock starts with the first frame of OUR camera
    uint64_t r = v().oCam(self, a2, a3, a4);
    if (role) campr_cam(self, false, r);
    return r;
}

// ---- validation: POD + SEH. 0 = all good, else a message in `msg` ----
bool checkVt(char* b, size_t size, uint32_t vt_rva, const uint32_t* rva, const int* slot, int count, char* msg, int n) {
    __try {
        void** vt = (void**)(b + vt_rva);
        for (int i = 0; i < count; i++)
            if (vt[slot[i]] != (void*)(b + rva[i])) { snprintf(msg, n, "vtable slot %d holds %p, expected module+0x%X (a previous hook, or another build)", slot[i], vt[slot[i]], rva[i]); return false; }
        char* col = (char*)vt[-1];
        if (col < b || col + 24 > b + size) { snprintf(msg, n, "vt[-1] (%p) is not inside the module: no RTTI locator", (void*)col); return false; }
        if (*(uint32_t*)col != 1) { snprintf(msg, n, "RTTI locator signature %u is not 1 (x64)", *(uint32_t*)col); return false; }
        char* td = b + *(uint32_t*)(col + 12);
        if (td < b || td + 80 > b + size) { snprintf(msg, n, "RTTI type descriptor outside the module"); return false; }
        char name[65];
        memcpy(name, td + 16, 64);
        name[64] = 0;
        if (strncmp(name, ".?AV", 4) != 0 || !strstr(name, "ccGunCamera")) { snprintf(msg, n, "RTTI name '%.40s' does not contain ccGunCamera", name); return false; }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(msg, n, "access violation while validating the vtable"); return false; }
}

void patchSlot(void** slot, void* val) {
    DWORD prot;
    if (VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &prot)) {
        InterlockedExchangePointer((void* volatile*)slot, val);
        VirtualProtect(slot, sizeof(void*), prot, &prot);
    }
}

// 0 applied, 1 refused, 2 pending
int tryApply(std::string& msg) {
    V& s = v();
    std::lock_guard<std::mutex> l(s.mu);
    HMODULE m = GetModuleHandleA(s.spec.module.c_str());
    if (s.applied && s.base == m) return 0;
    s.applied = false;
    if (!m) { msg = s.spec.module + " is not loaded yet"; return 2; }
    auto* dos = (const IMAGE_DOS_HEADER*)m;
    auto* nt = (const IMAGE_NT_HEADERS*)((const char*)m + dos->e_lfanew);
    char buf[300];
    if (nt->FileHeader.TimeDateStamp != s.spec.timestamp || nt->OptionalHeader.SizeOfImage != s.spec.size) {
        snprintf(buf, sizeof buf, "%s build differs (time stamp 0x%08X size %u, expected 0x%08X / %u): vtable probe stays off", s.spec.module.c_str(), nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage, s.spec.timestamp, s.spec.size);
        msg = buf;
        return 1;
    }
    const bool cam = s.spec.cam_rva != 0, draw = s.spec.hud_probe != 0 && s.spec.draw_rva != 0;
    uint32_t rva[5] = {s.spec.init_rva, s.spec.update_rva, s.spec.event_rva, s.spec.cam_rva, s.spec.draw_rva};
    int slot[5] = {SLOT_INIT, SLOT_UPDATE, SLOT_EVENT, SLOT_CAM, SLOT_DRAW};
    int count = 3;
    if (cam) count = 4; else if (draw) { rva[3] = rva[4]; slot[3] = slot[4]; count = 4; }   // the camera entry is optional; keep the list dense
    if (cam && draw) count = 5;
    if (!checkVt((char*)m, nt->OptionalHeader.SizeOfImage, s.spec.vt_rva, rva, slot, count, buf, sizeof buf)) { msg = std::string(buf) + ": vtable probe stays off"; return 1; }
    HMODULE self = nullptr;   // the thunks live in this dll: it is pinned for good (an engine thread may sit inside one at any time)
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&Tinit, &self)) { msg = "cannot pin the dll"; return 1; }
    void** vt = (void**)((char*)m + s.spec.vt_rva);
    s.base = m; s.vt = vt;
    s.oInit = (Fn4)vt[SLOT_INIT]; s.oUpdate = (Fn4)vt[SLOT_UPDATE]; s.oEvent = (Fn4)vt[SLOT_EVENT];
    s.camHooked = cam;
    if (cam) s.oCam = (Fn4)vt[SLOT_CAM];
    s.drawHooked = draw;
    if (draw) { s.oDraw = (Fn4)vt[SLOT_DRAW]; hud_set_original((void*)s.oDraw); }
    patchSlot(&vt[SLOT_INIT], (void*)&Tinit);
    patchSlot(&vt[SLOT_UPDATE], (void*)&Tupdate);
    patchSlot(&vt[SLOT_EVENT], (void*)&Tevent);
    if (cam) patchSlot(&vt[SLOT_CAM], (void*)&Tcam);
    if (draw) patchSlot(&vt[SLOT_DRAW], hud_thunk());
    s.applied = true;
    logf("vt: ccGunCamera vtable %s+0x%X: thunks in slots %d (initialize), %d (update), %d (event)%s%s; force_mode=%d (0 = log-only; else gunCamera written before initialize, mode poked after if still 0) keep_rolling=%d rt_fps=%d render_outside=%d (0 = no field written by update)",
         s.spec.module.c_str(), s.spec.vt_rva, SLOT_INIT, SLOT_UPDATE, SLOT_EVENT, cam ? ", 21 (camera, counted)" : "", draw ? ", 9 (draw_to_render_target: HUD clone probe 7)" : "", (int)s.force, (int)s.keep, (int)s.fps, (int)s.outside);
    return 0;
}

}  // namespace

VtSpec vt_default_spec() {
    VtSpec s;
    s.module = "CockpitBase.dll";
    s.timestamp = 0x6B214E7A; s.size = 6877184;   // CockpitBase.dll of DCS 2.9.34.31370
    s.vt_rva = 0x561380; s.init_rva = 0x4C4970; s.update_rva = 0x4C4020; s.event_rva = 0x4C3EB0; s.cam_rva = 0x4C45E0; s.draw_rva = 0x4C43B0;
    return s;
}

int vt_probe_start(const VtSpec& spec, std::string& msg) {
    V& s = v();
    {
        std::lock_guard<std::mutex> l(s.mu);
        s.spec = spec;   // every explicit start is a new request: a refusal of an earlier spec is forgotten
        s.force = spec.force_mode;
        s.keep = spec.keep_rolling; s.fps = spec.rt_fps; s.outside = spec.render_outside;
        hud_configure(spec.hud_probe != 0 && spec.draw_rva != 0, spec.hud_asp, spec.hud_secs);
        s.enabled = true;
        s.refused = false;
    }
    int r = tryApply(msg);
    if (r == 1) { s.refused = true; logf("vt: refused: %s", msg.c_str()); }
    else if (r == 2) logf("vt: pending (%s); the lua_load detour retries at the next target chunk", msg.c_str());
    return r;
}

void vt_probe_pending() {
    V& s = v();
    if (!s.enabled || s.refused) return;
    if (s.applied && GetModuleHandleA(s.spec.module.c_str()) == s.base) return;
    std::string msg;
    int r = tryApply(msg);
    if (r == 1) { s.refused = true; logf("vt: refused: %s", msg.c_str()); }
}

bool vt_probe_applied() { return v().applied; }

bool vt_cam_rendered() { V& s = v(); return s.applied && (s.nCam > 0 || s.last6b8 >= 0); }   // the camera thunk saw a call, or update() saw the frame index leave -1

long vt_cam_calls() { return v().nCam; }

void vt_cadence_take(VtCad& o) {
    V& s = v();
    std::lock_guard<std::mutex> l(s.cadMu);
    o.cam = s.cCam; o.camNew = s.cCamNew; o.upd = s.cUpd; o.updOver = s.cUpdOver; o.updGapMaxMs = s.cUpdGapMaxMs;
    o.mtOk = s.mtOk; o.mtSteps = s.cMtSteps; o.mtMaxStepMs = s.cMtMaxStepMs;
    s.cCam = s.cCamNew = s.cUpd = s.cUpdOver = s.cMtSteps = 0;
    s.cUpdGapMaxMs = 0; s.cMtMaxStepMs = 0;
}

bool vt_status(char* out, int n) {
    V& s = v();
    out[0] = 0;
    if (!s.applied) { app(out, n, "vt=off"); return false; }
    bool cam = s.lastUpdTick != 0 && GetTickCount64() - s.lastUpdTick < 2500;
    app(out, n, "cam=%d state=%u (+0x48c)=0x%X (+0x6b8)=%d (+0x6bc)=%d updates=%ld camera_calls=%ld", cam ? 1 : 0, (unsigned)s.lastState, (unsigned)s.last48c, (int)s.last6b8, (int)s.last6bc, (long)s.nUpd, s.camHooked ? (long)s.nCam : -1L);
    return true;
}

void vt_probe_remove() {
    V& s = v();
    std::lock_guard<std::mutex> l(s.mu);
    if (!s.applied) return;
    if (GetModuleHandleA(s.spec.module.c_str()) == s.base) {
        if (s.vt[SLOT_INIT] == (void*)&Tinit) patchSlot(&s.vt[SLOT_INIT], (void*)s.oInit);
        if (s.vt[SLOT_UPDATE] == (void*)&Tupdate) patchSlot(&s.vt[SLOT_UPDATE], (void*)s.oUpdate);
        if (s.vt[SLOT_EVENT] == (void*)&Tevent) patchSlot(&s.vt[SLOT_EVENT], (void*)s.oEvent);
        if (s.camHooked && s.vt[SLOT_CAM] == (void*)&Tcam) patchSlot(&s.vt[SLOT_CAM], (void*)s.oCam);
        if (s.drawHooked && s.vt[SLOT_DRAW] == hud_thunk()) patchSlot(&s.vt[SLOT_DRAW], (void*)s.oDraw);
    }
    s.applied = false;
    s.enabled = false;
    s.drawHooked = false;
    hud_configure(0, 0.0, 40);
    hud_reset();
    logf("vt: thunks removed");
}

}  // namespace gc
