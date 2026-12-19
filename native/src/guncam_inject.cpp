// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// F-16C Lua injection (native part), off unless the hook asks (ini inject = 1). Two things:
//  1. inject_install: inline detour of lua_load; when the chunk being loaded matches a target (a file path substring) the reader is wrapped and that target's own chunk is delivered once. Nothing else is touched.
//     Safety: the prologue bytes are compared before anything is written (mismatch -> logged, stays off); patched once, never unpatched, this dll is pinned.
//     The patch is written while other threads might be inside the prologue; it runs from the hook script at DCS start, when only the main thread loads Lua.
//  2. raise_event: calls the cockpit module's global-event function with an empty parameter list; the gun camera only draws between the events "gun_cam_start" and "gun_cam_end", the hook sends the start every few seconds.
//     ABI assumed (MSVC std::string layout, empty vector zeroed); the function's first bytes are checked.
#include "guncam.h"
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace gc {
namespace {

const unsigned char LUA_LOAD_PROLOGUE[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x49, 0x8B, 0xD9, 0x48, 0x8B, 0xF9};
const unsigned char DGE_PROLOGUE[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
const char* DGE_NAME = "?distribute_global_event@cockpit@@YAXAEBV?$basic_string@D@ed@@AEBV?$HeapVector@UDynamicParam@Graphics@@@@@Z";

typedef const char* (*Reader)(void* L, void* ud, size_t* sz);
typedef int (*LoadFn)(void* L, Reader rd, void* ud, const char* chunkname);

struct Tgt { std::string match; std::string payload; };   // payload = "\n" + chunk
struct Inj {
    std::atomic<bool> installed{false};
    std::mutex mu;                       // install only
    std::vector<Tgt> targets;            // substring targets: lowercase, forward slashes
    LoadFn orig = nullptr;               // the trampoline
    std::atomic<int> logged{0};
};
Inj& inj() { static Inj* x = new Inj; return *x; }

struct Wrap { Reader rd; void* ud; int st; const Tgt* t; };   // st: 0 original reader running, 1 emit chunk next, 2 done, 3 pass-through only (bytecode)

const char* wrapReader(void* L, void* ud, size_t* sz) {
    Wrap* w = (Wrap*)ud;
    if (w->st == 0) {
        const char* p = w->rd(L, w->ud, sz);
        if (p && *sz) {
            if ((unsigned char)p[0] == 0x1B) w->st = 3;   // precompiled chunk: never append text to it
            return p;
        }
        w->st = 1;
    }
    if (w->st == 1) {
        w->st = 2;
        *sz = w->t->payload.size();
        return w->t->payload.c_str();
    }
    *sz = 0;
    return nullptr;
}

std::string norm(const char* name) {
    std::string s = name ? name : "";
    for (char& c : s) c = c == '\\' ? '/' : (char)std::tolower((unsigned char)c);
    if (!s.empty() && (s[0] == '@' || s[0] == '=')) s.erase(0, 1);
    return s;
}

int hookLoad(void* L, Reader rd, void* ud, const char* name) {
    Inj& I = inj();
    size_t nl = name ? strlen(name) : 0;
    std::string n = nl < 1024 ? norm(name) : std::string();   // a text chunk's name is the whole text: never copy / lowercase that
    const Tgt* hit = nullptr;
    for (const Tgt& t : I.targets) {
        if (t.match.empty()) continue;
        if (n.find(t.match) != std::string::npos) { hit = &t; break; }
    }
    bool dev = n.find("device_init") != std::string::npos || n.find("padlock") != std::string::npos;
    if ((hit || dev) && I.logged.fetch_add(1) < 96) {
        if (nl < 200) logf("inject: lua_load L=%p chunkname '%s'%s", L, name ? name : "(null)", hit ? " -> target, chunk appended" : "");
        else logf("inject: lua_load L=%p chunkname '%.60s...' (%zu chars)%s", L, name, nl, hit ? " -> target, chunk appended" : "");
    }
    if (dev && !hit && n.find("device_init") != std::string::npos) {   // log each distinct device_init chunk name once, whatever the line cap above says
        static std::mutex mu;
        static std::vector<std::string> seen;
        bool fresh = false;
        {
            std::lock_guard<std::mutex> l(mu);
            if (seen.size() < 64 && std::find(seen.begin(), seen.end(), n) == seen.end()) { seen.push_back(n); fresh = true; }
        }
        if (fresh) logf("inject: device_init chunk is NOT a target (no aircraft matched this name): '%.200s'", name ? name : "(null)");
    }
    bool mainpanel = hit && hit->match.find("mainpanel_init") != std::string::npos;   // the gopro_head remap target: it must not arm the HUD probe or trigger the vt probe, only the device_init targets do
    if (hit && !mainpanel) hud_note_inject_hit();   // the next gun camera initialize() belongs to the F-16C HUD clone (inert unless the HUD probe is on)
    if ((hit && !mainpanel) || dev) vt_probe_pending();   // let a pending vtable probe apply now that the cockpit module is loaded
    if (!hit) return I.orig(L, rd, ud, name);
    Wrap w{rd, ud, 0, hit};
    return I.orig(L, wrapReader, &w, name);
}

std::string hex16(const unsigned char* p) {
    char b[64];
    for (int i = 0; i < 16; i++) snprintf(b + i * 3, 4, "%02X ", p[i]);
    return b;
}

struct EdStr { union { char buf[16]; char* ptr; }; size_t size, cap; };   // MSVC std::string, SSO only
struct EdVec { void* a; void* b; void* c; void* d; };

typedef void (*DgeFn)(const EdStr*, const EdVec*);
bool callDge(DgeFn f, const EdStr* s, const EdVec* v) {   // plain function: __try cannot live next to C++ objects
    __try { f(s, v); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

typedef float (*ArgGetFn)(int);
typedef void (*ArgSetFn)(int, float);
bool callArgGet(ArgGetFn f, int a, float* out) { __try { *out = f(a); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool callArgSet(ArgSetFn f, int a, float v) { __try { f(a, v); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }

std::atomic<bool> g_arg_dead{false};
// the export for set / get, or null + err; ed_cockpit_get_draw_argument has no bounds check of its own, so the number is limited here (the setter checks itself)
FARPROC arg_export(bool set, int arg, std::string& err, const char* module) {
    if (g_arg_dead) { err = "arg lab disabled for this session after an earlier fault"; return nullptr; }
    if (arg < 0 || arg > 1999) { err = "argument number out of range 0..1999"; return nullptr; }
    HMODULE m = GetModuleHandleA(module ? module : "CockpitBase.dll");
    if (!m) { err = "CockpitBase.dll is not loaded"; return nullptr; }
    const char* n = set ? "ed_cockpit_set_draw_argument" : "ed_cockpit_get_draw_argument";
    FARPROC fn = GetProcAddress(m, n);
    if (!fn) err = std::string(n) + " export not found";
    return fn;
}
void arg_fault(const char* what, int arg) { if (!g_arg_dead.exchange(true)) logf("arg_lab: exception inside %s(%d): arg lab disabled for this session", what, arg); }

}  // namespace

bool cockpit_arg_get(int arg, float& value, std::string& err, const char* module) {
    FARPROC fn = arg_export(false, arg, err, module);
    if (!fn) return false;
    if (!callArgGet((ArgGetFn)fn, arg, &value)) { arg_fault("ed_cockpit_get_draw_argument", arg); err = "exception inside ed_cockpit_get_draw_argument, arg lab disabled"; return false; }
    return true;
}

bool cockpit_arg_set(int arg, float value, std::string& err, const char* module) {
    FARPROC fn = arg_export(true, arg, err, module);
    if (!fn) return false;
    if (!callArgSet((ArgSetFn)fn, arg, value)) { arg_fault("ed_cockpit_set_draw_argument", arg); err = "exception inside ed_cockpit_set_draw_argument, arg lab disabled"; return false; }
    return true;
}

namespace {

// ---- `view` rules: per-viewport cockpit argument writes ----
const unsigned char VCC_PROLOGUE[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55};   // expected prologue bytes of the camera function, compared before patching
const char* VCC_NAME = "?ViewportCalcCamera@@YAXAEBUsmViewport@@AEBV?$wPosition3@N@@AEAMAEAV2@2@Z";
typedef void (*VccFn)(const void*, const void*, void*, void*, void*);

struct ViewState {
    std::mutex mu;                    // rules + diagnostics window
    std::mutex imu;                   // install only
    std::atomic<bool> installed{false};
    std::atomic<bool> dead{false};
    std::atomic<int> nrules{0};
    VccFn orig = nullptr;
    ViewRule rules[4];
    int n = 0;
    bool err_logged = false;
    ULONGLONG t0 = 0;
    int calls[2] = {0, 0};            // main / gopro
    const void* vps[16]; int nvp = 0;
    DWORD tids[16]; int ntid = 0;
    void* ras[16]; int cls[16]; int nra = 0;
    int bymod[3] = {0, 0, 0};         // Visualizer / CockpitBase / other
    std::string failMod, failErr;     // a permanent refusal (export missing / prologue differs) of that module: later calls answer false silently (a dragged panel calls set_gopro every frame)
};
ViewState& view() { static ViewState* x = new ViewState; return *x; }

int classify_ra(void* ra) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ra, &m) || !m) return 2;
    char p[MAX_PATH] = {0};
    GetModuleFileNameA(m, p, MAX_PATH);
    std::string s = p;
    size_t k = s.find_last_of("\\/");
    if (k != std::string::npos) s.erase(0, k + 1);
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s == "visualizer.dll" ? 0 : (s == "cockpitbase.dll" ? 1 : 2);
}

bool readFlags(const void* vp, unsigned* out) {   // plain function: __try cannot live next to C++ objects
    __try { *out = *(const unsigned*)((const char*)vp + 0x44); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void viewWork(unsigned flags, const void* vp, void* ra) {
    ViewState& V = view();
    bool gp = (flags & 0x10) != 0;
    std::lock_guard<std::mutex> l(V.mu);
    ULONGLONG now = GetTickCount64();
    if (now - V.t0 >= 1000) {
        if (V.t0 != 0 && diag()) logf("view lab: last %llu ms: calls main=%d gopro=%d, viewports=%d, threads=%d, return-address modules: Visualizer=%d CockpitBase=%d other=%d (%d distinct return addresses)",
                            now - V.t0, V.calls[0], V.calls[1], V.nvp, V.ntid, V.bymod[0], V.bymod[1], V.bymod[2], V.nra);
        V.t0 = now;
        V.calls[0] = V.calls[1] = 0; V.nvp = V.ntid = V.nra = 0; V.bymod[0] = V.bymod[1] = V.bymod[2] = 0;
    }
    V.calls[gp ? 1 : 0]++;
    bool seen = false;
    for (int i = 0; i < V.nvp; i++) if (V.vps[i] == vp) { seen = true; break; }
    if (!seen && V.nvp < 16) V.vps[V.nvp++] = vp;
    DWORD tid = GetCurrentThreadId();
    seen = false;
    for (int i = 0; i < V.ntid; i++) if (V.tids[i] == tid) { seen = true; break; }
    if (!seen && V.ntid < 16) V.tids[V.ntid++] = tid;
    int c = -1;
    for (int i = 0; i < V.nra; i++) if (V.ras[i] == ra) { c = V.cls[i]; break; }
    if (c < 0) {
        c = classify_ra(ra);
        if (V.nra < 16) { V.ras[V.nra] = ra; V.cls[V.nra++] = c; }
    }
    V.bymod[c]++;
    for (int i = 0; i < V.n; i++) {
        std::string e;
        if (!cockpit_arg_set(V.rules[i].arg, gp ? V.rules[i].gopro_v : V.rules[i].main_v, e) && !V.err_logged) { V.err_logged = true; logf("view lab: arg %d write failed: %s", V.rules[i].arg, e.c_str()); }
    }
}

bool viewGuard(const void* vp, void* ra) {
    unsigned flags = 0;
    if (!readFlags(vp, &flags)) return false;
    __try { viewWork(flags, vp, ra); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool goproGuard(const void* vp, void* hfov, void* out, void* vfov, const void* ra) {   // plain function: __try cannot live next to C++ objects
    __try { gopro_apply(vp, hfov, out, vfov, ra); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---- `vprect` / `vppoke` / `vpdump` (EXPERIMENT, contract in guncam.h): 4-byte fields of the engine's smViewport rewritten BEFORE the original runs ----
// Locking: the mutex is only held around plain state; every touch of engine memory is a tiny __try function without locks and without C++ objects.
enum { VP_NF = 12, VP_RECT = 5, VP_DUMP = 0x100, VP_RESTORE_MS = 5000 };
void (*g_vpGap)() = nullptr;   // tests only (vp_test_gap): called while vpBefore holds runMu, between the engine write and the bookkeeping
const int VP_RECT_OFF[VP_RECT] = {0x00, 0x04, 0x08, 0x0C, 0x14};
const char* const VPN[4] = {"main", "GP1", "GP2", "GP3"};
std::atomic<int> g_vpActive{0};      // fields wanted / awaiting restore + pending dumps: the hook does nothing at all while 0
std::atomic<bool> g_vpDead{false};   // the smViewport pointer itself was unreadable
struct VpField {
    bool used = false, want = false, restore = false, dead = false, announced = false, haveOrig = false, haveLast = false, isF = false;
    int off = 0;
    uint32_t val = 0, orig = 0, lastw = 0, seenv = 0;   // seenv = what the engine left there (read just before our last write)
    const void* ovp = nullptr;                          // the smViewport the orig was read from
    ULONGLONG restoreAt = 0;                            // when the command was withdrawn (restore pending): a restore nobody comes for within VP_RESTORE_MS is dropped
    unsigned wr = 0, ovr = 0;
};
struct VpSlot {
    VpField f[VP_NF];                                   // 0..4 = vprect (x y w h aspect), 5.. = vppoke
    char dumpLabel[32] = {0}, lastLabel[32] = {0};
    bool dumpPend = false, rejected = false;
    const void* vp = nullptr;
    unsigned calls = 0, wr = 0, ovr = 0;                // per diagnostics window
    ULONGLONG since = 0;
};
struct VpSeen { const void* vp; int x, y, w, h; };
struct VpState {
    std::mutex mu;
    std::mutex runMu;   // one vpBefore at a time from the first look at the plan to the end of the bookkeeping: the engine write (vpRun, outside mu) and the "original value" record must not interleave with another call on the same smViewport
    const void* mainVp = nullptr; ULONGLONG mainSeen = 0; bool mainIgn = false;   // slot 0 belongs to the first main-view viewport seen (the engine has more than one)
    VpSlot s[4];
    VpSeen seen[16]; int nseen = 0, extW = 0, extH = 0;   // first sight of every smViewport (before any write of ours): the extent = the screen
    bool haveMain = false;
    ULONGLONG t0 = 0;
};
VpState& vps() { static VpState* x = new VpState; return *x; }
void vpRecount(VpState& P) {   // caller holds P.mu
    int a = 0;
    for (VpSlot& S : P.s) { if (S.dumpPend) a++; for (VpField& f : S.f) if (f.used && !f.dead) a++; }
    g_vpActive.store(a);
}
struct VpPeek { int x, y, w, h; float fov, asp; unsigned flags; };
bool vpPeek(const void* vp, VpPeek* o) {
    __try {
        const char* p = (const char*)vp;
        o->x = *(const int*)p; o->y = *(const int*)(p + 4); o->w = *(const int*)(p + 8); o->h = *(const int*)(p + 12);
        o->fov = *(const float*)(p + 0x10); o->asp = *(const float*)(p + 0x14); o->flags = *(const unsigned*)(p + 0x44);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct VpOp { int idx, off, mode; uint32_t val, expect; };   // mode 1 = write val when different; mode 2 = restore: write val only while the field still holds expect (what we wrote last)
struct VpPlan { int n; VpOp op[VP_NF]; };
struct VpRes { int done; uint32_t before[VP_NF], after[VP_NF]; bool wrote[VP_NF]; };
bool vpWrite32(char* a, uint32_t v) {   // called inside vpRun's __try: writable page or VirtualProtect and put back
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(a, &mi, sizeof mi)) return false;
    const bool w = (mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0 && !(mi.Protect & PAGE_GUARD);
    DWORD old = 0;
    if (!w && !VirtualProtect(a, 4, PAGE_READWRITE, &old)) return false;
    *(volatile uint32_t*)a = v;
    if (!w) VirtualProtect(a, 4, old, &old);
    return true;
}
bool vpRun(char* vp, const VpPlan& p, VpRes& r) {   // false: r.done = the op that faulted (read, or write refused)
    __try {
        for (int i = 0; i < p.n; i++) {
            r.done = i; r.wrote[i] = false;
            volatile uint32_t* a = (volatile uint32_t*)(vp + p.op[i].off);
            const uint32_t cur = *a;
            r.before[i] = r.after[i] = cur;
            const bool go = p.op[i].mode == 1 ? cur != p.op[i].val : (cur == p.op[i].expect && cur != p.op[i].val);
            if (go) {
                if (!vpWrite32((char*)a, p.op[i].val)) return false;
                r.after[i] = *a; r.wrote[i] = true;
            }
        }
        r.done = p.n;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool vpRead(const void* vp, unsigned char* b, int n, int* got) {
    *got = 0;
    __try {
        for (int i = 0; i + 4 <= n; i += 4) { *(uint32_t*)(b + i) = *(const volatile uint32_t*)((const char*)vp + i); *got = i + 4; }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void vpFmt(char* o, size_t n, bool isF, uint32_t v) {
    if (isF) { float f; memcpy(&f, &v, 4); snprintf(o, n, "%.6g (0x%08X)", (double)f, v); }
    else snprintf(o, n, "%d (0x%08X)", (int)v, v);
}
void vpRectText(char* o, size_t n, const uint32_t* v) { float a; memcpy(&a, &v[4], 4); snprintf(o, n, "x=%d y=%d w=%d h=%d asp=%.4f", (int)v[0], (int)v[1], (int)v[2], (int)v[3], (double)a); }
void vpDumpLog(int slot, const char* label, const void* vp, unsigned flags, const unsigned char* b, int got) {
    logf("vpdump %s [%s] vp=%p flags=0x%X, %d of %d bytes readable", label, VPN[slot], vp, flags, got, VP_DUMP);
    for (int o = 0; o < got; o += 0x40) {
        const int m = (got - o < 0x40 ? got - o : 0x40) / 4;
        for (int kind = 0; kind < 3; kind++) {
            char line[512];
            int k = snprintf(line, sizeof line, "vpdump %s +0x%02X %s:", label, o, kind == 0 ? "hex" : kind == 1 ? "i32" : "f32");
            for (int i = 0; i < m; i++) {
                uint32_t u; memcpy(&u, b + o + 4 * i, 4);
                float f; memcpy(&f, &u, 4);
                if (kind == 0) k += snprintf(line + k, sizeof line - k, " %08X", u);
                else if (kind == 1) k += snprintf(line + k, sizeof line - k, " %d", (int)u);
                else k += snprintf(line + k, sizeof line - k, " %.6g", (double)f);
            }
            logf("%s", line);
        }
    }
}
struct VpOut { char l[8][480]; int n = 0; };
void vpSay(VpOut& o, const char* fmt, ...) {
    if (o.n >= 8) return;
    va_list ap; va_start(ap, fmt); vsnprintf(o.l[o.n++], sizeof o.l[0], fmt, ap); va_end(ap);
}
void vpBefore(const void* vp) {
    VpState& P = vps();
    VpPeek pk;
    if (!vpPeek(vp, &pk)) { if (!g_vpDead.exchange(true)) logf("vp lab: smViewport %p unreadable: vprect / vppoke / vpdump disabled for this session", vp); return; }
    int slot = vp_slot_of(pk.flags, pk.fov);
    VpPlan plan; plan.n = 0;
    VpOut out;
    bool dump = false;
    char label[32] = {0};
    std::unique_lock<std::mutex> runL(P.runMu);
    {
        std::lock_guard<std::mutex> l(P.mu);
        const ULONGLONG now = GetTickCount64();
        bool known = false;
        for (int i = 0; i < P.nseen; i++) if (P.seen[i].vp == vp) { known = true; break; }
        if (!known && P.nseen < 16) {
            P.seen[P.nseen++] = VpSeen{vp, pk.x, pk.y, pk.w, pk.h};
            if (pk.x + pk.w > P.extW) P.extW = pk.x + pk.w;
            if (pk.y + pk.h > P.extH) P.extH = pk.y + pk.h;
        }
        if (slot == 0) {   // pin the main slot to ONE smViewport: with several unflagged ones every field would keep only the last one's original value
            if (!P.mainVp || now - P.mainSeen > VP_RESTORE_MS) { P.mainVp = vp; P.mainIgn = false; }   // a pin nobody called for 5 s was destroyed: take the new one
            if (P.mainVp == vp) { P.mainSeen = now; P.haveMain = true; }
            else {
                slot = -1;
                if (!P.mainIgn) { P.mainIgn = true; vpSay(out, "vp lab: a second smViewport without the 0x10 flag (%p) is ignored: the main slot is pinned to %p", vp, P.mainVp); }
            }
        }
        if (slot >= 0) {
            VpSlot& S = P.s[slot];
            S.calls++; S.vp = vp;
            if (S.dumpPend) { dump = true; memcpy(label, S.dumpLabel, sizeof label); S.dumpPend = false; memcpy(S.lastLabel, label, sizeof label); }
            bool rectOk = true;
            if (S.f[0].used && S.f[0].want && !S.f[0].dead) {
                const long long x = (int)S.f[0].val, y = (int)S.f[1].val, w = (int)S.f[2].val, h = (int)S.f[3].val;
                if (S.rejected) rectOk = false;
                else if (!P.haveMain && now - S.since < 3000) rectOk = false;   // the main view defines the screen: wait for it (3 s), then go on unchecked
                else if (P.haveMain && (x + w > P.extW || y + h > P.extH)) {
                    S.rejected = true; rectOk = false;
                    vpSay(out, "vprect %s: REFUSED %lldx%lld at %lld,%lld: it reaches beyond the %dx%d extent of the smViewports seen at first sight; nothing written (re-issue the command to try again)", VPN[slot], w, h, x, y, P.extW, P.extH);
                }
            }
            for (int i = 0; i < VP_NF; i++) {
                VpField& f = S.f[i];
                if (!f.used || f.dead) continue;
                if (f.want) { if (i < VP_RECT && !rectOk) continue; plan.op[plan.n++] = VpOp{i, f.off, 1, f.val, 0}; }
                else if (f.restore && f.haveOrig && f.ovp == vp) plan.op[plan.n++] = VpOp{i, f.off, 2, f.orig, f.lastw};
            }
        }
        if (now - P.t0 >= 1000) {   // one diagnostics line a second per slot that has a command: what the engine left there (read just before our write)
            bool dropped = false;
            for (int n = 0; n < 4; n++) for (VpField& f : P.s[n].f) if (f.used && f.restore && !f.want && now - f.restoreAt > VP_RESTORE_MS) {   // a restore that no call of its viewport came for: dropped, so the hook can go back to doing nothing
                vpSay(out, "vp lab: %s +0x%X: pending restore dropped, that viewport was not called for 5 s (the engine's value stays as we left it)", VPN[n], f.off);
                f.used = false; f.restore = false; f.haveOrig = false; f.haveLast = false; dropped = true;
            }
            if (dropped) vpRecount(P);
            if (P.t0 != 0) for (int n = 0; n < 4; n++) {
                VpSlot& S = P.s[n];
                bool any = false;
                for (VpField& f : S.f) any = any || (f.used && !f.dead && f.want);
                if (!any) continue;
                char t[200] = "";
                size_t k = 0;
                if (S.f[0].used) { uint32_t v[5] = {S.f[0].seenv, S.f[1].seenv, S.f[2].seenv, S.f[3].seenv, S.f[4].seenv}; vpRectText(t, sizeof t, v); k = strlen(t); }
                for (int i = VP_RECT; i < VP_NF && k < 150; i++) if (S.f[i].used) { k += snprintf(t + k, sizeof t - k, " +0x%X=0x%08X", S.f[i].off, S.f[i].seenv); }
                vpSay(out, "vp lab: %s vp=%p last second: calls=%u writes=%u engine_rewrote=%u%s; engine left: %s", VPN[n], S.vp, S.calls, S.wr, S.ovr, S.rejected ? " (vprect REFUSED: beyond the extent)" : "", S.vp ? t : "(no viewport with this marker seen yet: needs flags 0x10 | 0x2 and fov 1.0n for a cell)");
                S.calls = S.wr = S.ovr = 0;
            }
            P.t0 = now;
        }
    }
    for (int i = 0; i < out.n; i++) logf("%s", out.l[i]);
    out.n = 0;
    if (dump) {
        unsigned char b[VP_DUMP];
        int got = 0;
        vpRead(vp, b, VP_DUMP, &got);
        vpDumpLog(slot, label, vp, pk.flags, b, got);
    }
    if (plan.n == 0) return;
    VpRes res;
    memset(&res, 0, sizeof res);
    const bool ok = vpRun((char*)vp, plan, res);
    if (g_vpGap) g_vpGap();
    const int done = ok ? plan.n : res.done;
    {
        std::lock_guard<std::mutex> l(P.mu);
        VpSlot& S = P.s[slot];
        uint32_t rb[VP_RECT] = {0}, ra[VP_RECT] = {0};   // rect group: before / readback, for its one log line
        bool rectEvt = false, rectRestored = false, rectKept = false;
        for (int i = 0; i < done; i++) {
            VpField& f = S.f[plan.op[i].idx];
            f.seenv = res.before[i];
            const bool inRect = plan.op[i].idx < VP_RECT;
            if (inRect) { rb[plan.op[i].idx] = res.before[i]; ra[plan.op[i].idx] = res.after[i]; }
            bool evt = false;
            if (plan.op[i].mode == 1) {
                if (!f.haveOrig || f.ovp != vp) { f.orig = res.before[i]; f.haveOrig = true; f.ovp = vp; f.haveLast = false; f.announced = false; }
                else if (f.haveLast && res.before[i] != f.lastw) { f.ovr++; S.ovr++; }
                f.lastw = plan.op[i].val; f.haveLast = true;   // what was written, not what the field says now (the command may have been edited meanwhile)
                if (!f.want && !f.restore) { f.used = true; f.restore = true; f.restoreAt = GetTickCount64(); }   // the command was withdrawn while this call ran: the value we just wrote still has to go back
                if (res.wrote[i]) { f.wr++; S.wr++; }
                if (!f.announced) { f.announced = true; evt = true; }
            } else {
                evt = true;
                const bool kept = res.before[i] != plan.op[i].expect;   // the engine changed it since our write: we left it alone
                f.used = false; f.restore = false; f.haveOrig = false; f.haveLast = false;
                if (inRect) { rectRestored = true; rectKept = rectKept || kept; }
                else if (kept) { char a[48]; vpFmt(a, sizeof a, f.isF, res.before[i]); vpSay(out, "vppoke %s +0x%X: NOT restored, the engine changed it meanwhile (left alone): now %s", VPN[slot], f.off, a); evt = false; }
            }
            if (inRect) rectEvt = rectEvt || evt;
            else if (evt) {
                char a[48], b2[48];
                vpFmt(a, sizeof a, f.isF, res.before[i]); vpFmt(b2, sizeof b2, f.isF, res.after[i]);
                vpSay(out, "vppoke %s +0x%X %s: before %s, readback %s%s", VPN[slot], f.off, plan.op[i].mode == 1 ? "applied" : "restored", a, b2, (plan.op[i].mode == 1 && res.after[i] != f.val) ? " (DIFFERS from the value written: not stored)" : "");
            }
        }
        if (rectEvt) {
            char a[120], b2[120];
            vpRectText(a, sizeof a, rb); vpRectText(b2, sizeof b2, ra);
            vpSay(out, "vprect %s %s: before %s, readback %s%s", VPN[slot], rectRestored ? "restored" : "applied", a, b2, rectKept ? " (some fields NOT restored: the engine changed them meanwhile)" : "");
        }
        if (!ok && done < plan.n) {
            VpField& f = S.f[plan.op[done].idx];
            f.dead = true;
            vpSay(out, "vp lab: %s +0x%X: access fault or write refused: this command is disabled for the session", VPN[slot], f.off);
        }
        vpRecount(P);
    }
    runL.unlock();
    for (int i = 0; i < out.n; i++) logf("%s", out.l[i]);
}
void vpGuard(const void* vp) {
    try { vpBefore(vp); } catch (...) { if (!g_vpDead.exchange(true)) logf("vp lab: exception, vprect / vppoke / vpdump disabled for this session"); }
}

void hookVcc(const void* vp, const void* a, void* b, void* c, void* d) {
    ViewState& V = view();
    void* ra = _ReturnAddress();
    if (g_fd_on.load(std::memory_order_relaxed)) g_fd_cam.fetch_add(1, std::memory_order_relaxed);   // `framedump`: camera interception calls per frame
    if (g_vpActive.load(std::memory_order_relaxed) != 0 && !g_vpDead.load(std::memory_order_relaxed)) vpGuard(vp);   // before the original: it then computes with the new rectangle / aspect
    V.orig(vp, a, b, c, d);   // the original first: its outputs cannot depend on our writes, and the value we leave is the newest one when the caller goes on to draw
    if (V.nrules.load() != 0 && !V.dead.load() && !viewGuard(vp, ra) && !V.dead.exchange(true)) logf("view lab: exception inside the ViewportCalcCamera hook: view rules disabled for this session");
    if ((gopro_active() || gopro_off_work()) && !goproGuard(vp, b, c, d, ra)) gopro_fault();   // the GoPro pose override has its own fault latch: a fault there leaves the view rules alone
}

}  // namespace

bool viewport_detour(std::string& err, const char* module) {   // installed once, never removed; shared by the view rules and the GoPro pose override
    ViewState& V = view();
    std::lock_guard<std::mutex> l(V.imu);
    if (!V.installed) {
        const char* mn = module ? module : "Visualizer.dll";
        if (V.failMod == mn) { err = V.failErr; return false; }
        HMODULE m = GetModuleHandleA(mn);
        if (!m) { err = std::string(mn) + " is not loaded"; return false; }
        unsigned char* fn = (unsigned char*)GetProcAddress(m, VCC_NAME);
        if (!fn) { err = std::string("ViewportCalcCamera export not found in ") + mn + ", view rules ignored"; logf("view lab: %s", err.c_str()); V.failMod = mn; V.failErr = err; return false; }
        if (memcmp(fn, VCC_PROLOGUE, 16) != 0) { err = "ViewportCalcCamera prologue differs: " + hex16(fn) + "(expected " + hex16(VCC_PROLOGUE) + "), view rules ignored"; logf("view lab: %s", err.c_str()); V.failMod = mn; V.failErr = err; return false; }
        unsigned char* tr = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!tr) { err = "VirtualAlloc failed"; return false; }
        memcpy(tr, fn, 16);
        unsigned char jb[14] = {0xFF, 0x25, 0, 0, 0, 0};
        void* back = fn + 16;
        memcpy(jb + 6, &back, 8);
        memcpy(tr + 16, jb, 14);
        FlushInstructionCache(GetCurrentProcess(), tr, 64);
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&hookVcc, &self)) { VirtualFree(tr, 0, MEM_RELEASE); err = "cannot pin the dll"; return false; }
        V.orig = (VccFn)tr;
        unsigned char patch[14] = {0xFF, 0x25, 0, 0, 0, 0};
        void* h = (void*)&hookVcc;
        memcpy(patch + 6, &h, 8);
        DWORD old = 0;
        if (!VirtualProtect(fn, 16, PAGE_EXECUTE_READWRITE, &old)) { err = "VirtualProtect failed"; return false; }
        memcpy(fn, patch, 14);
        VirtualProtect(fn, 16, old, &old);
        FlushInstructionCache(GetCurrentProcess(), fn, 16);
        V.installed = true;
        logf("view lab: ViewportCalcCamera detoured (%s+0x%llx), %d rule(s)", mn, (unsigned long long)(fn - (unsigned char*)m), V.n);
    }
    return true;
}

bool viewport_rules(const ViewRule* rules, int n, std::string& err, const char* module) {
    ViewState& V = view();
    if (V.dead) { err = "view rules disabled for this session after an earlier fault"; return false; }
    if (n < 0 || n > 4) { err = "1..4 view rules"; return false; }
    for (int i = 0; i < n; i++) if (rules[i].arg < 0 || rules[i].arg > 1999) { err = "argument number out of range 0..1999"; return false; }
    {
        std::lock_guard<std::mutex> l(V.mu);
        for (int i = 0; i < n; i++) V.rules[i] = rules[i];
        V.n = n;
        V.t0 = 0; V.calls[0] = V.calls[1] = 0; V.nvp = V.ntid = V.nra = 0; V.bymod[0] = V.bymod[1] = V.bymod[2] = 0;
        V.err_logged = false;
    }
    if (n == 0) { V.nrules = 0; return true; }
    if (!viewport_detour(err, module)) { V.nrules = 0; return false; }
    V.nrules = n;
    return true;
}

int vp_slot_of(unsigned flags, float fov) {
    if (!(flags & 0x10)) return 0;
    if (!(flags & 2)) return -1;   // the marker is only the cell's own fov with useAbsoluteFOV (same rule as gpCell)
    for (int n = 1; n <= 3; n++) if (std::fabs((double)fov - (1.0 + 0.01 * n)) <= 0.002) return n;
    return -1;
}

namespace {
void vpSet(VpField& f, int off, uint32_t bits, bool isF) {   // caller holds the mutex; an older orig / restore state of the same field is kept
    if (!f.used) f = VpField();
    f.used = true; f.want = true; f.restore = false; f.dead = false; f.announced = false;
    f.off = off; f.val = bits; f.isF = isF;
}
void vpClear(VpField& f) {   // caller holds the mutex
    if (!f.used) return;
    f.want = false;
    if (f.haveOrig && !f.dead) { f.restore = true; f.restoreAt = GetTickCount64(); } else { f.used = false; f.restore = false; }
}
uint32_t vpFloatBits(double v) { float f = (float)v; uint32_t u; memcpy(&u, &f, 4); return u; }
}  // namespace

bool vp_rect(int n, bool on, int x, int y, int w, int h, std::string& err, const char* module) {
    if (n < 1 || n > 3) { err = "vprect: n must be 1..3"; return false; }
    if (on) {
        if (x < 0 || y < 0 || x > 7680 || y > 4320) { err = "vprect: x 0..7680 and y 0..4320"; return false; }
        if (w < 16 || w > 3840 || h < 16 || h > 2160 || (w & 1) || (h & 1)) { err = "vprect: width 16..3840 and height 16..2160, both even"; return false; }
        if (!viewport_detour(err, module)) return false;
    }
    VpState& P = vps();
    {
        std::lock_guard<std::mutex> l(P.mu);
        VpSlot& S = P.s[n];
        if (on) {
            const uint32_t v[VP_RECT] = {(uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, vpFloatBits((double)w / (double)h)};
            for (int i = 0; i < VP_RECT; i++) vpSet(S.f[i], VP_RECT_OFF[i], v[i], i == 4);
            S.rejected = false; S.since = GetTickCount64();
        } else for (int i = 0; i < VP_RECT; i++) vpClear(S.f[i]);
        vpRecount(P);
    }
    if (on) logf("vprect %s: command %d,%d %dx%d (aspect %.4f) set; written before every ViewportCalcCamera call of that viewport", VPN[n], x, y, w, h, (double)w / h);
    else logf("vprect %s: command withdrawn, the first-seen values go back at that viewport's next call", VPN[n]);
    return true;
}

bool vp_poke(int n, int off, bool is_float, double value, bool on, std::string& err, const char* module) {
    if (n < 0 || n > 3) { err = "vppoke: n must be 0..3"; return false; }
    if (off < 0 || off >= 0x100 || (off & 3)) { err = "vppoke: offset must be a multiple of 4 below 0x100"; return false; }
    if (off >= 0x68) { err = "vppoke: offsets from 0x68 on are outside the 0x68-byte smViewport"; logf("vppoke %s +0x%X refused: %s", VPN[n], off, err.c_str()); return false; }
    if (off == 0x10 || off == 0x44) { err = "vppoke: +0x10 (fov marker) and +0x44 (flags) identify the GoPro cell and may not be written"; logf("vppoke %s +0x%X refused: %s", VPN[n], off, err.c_str()); return false; }
    uint32_t bits = 0;
    if (on) {
        if (!std::isfinite(value)) { err = "vppoke: value is not a number"; return false; }
        if (is_float) { if (std::fabs(value) > 3.0e38) { err = "vppoke: float out of range"; return false; } bits = vpFloatBits(value); }
        else { if (value != std::floor(value) || value < -2147483648.0 || value > 4294967295.0) { err = "vppoke: integer out of range -2147483648..4294967295"; return false; } bits = (uint32_t)(long long)value; }
        if (!viewport_detour(err, module)) return false;
    }
    VpState& P = vps();
    {
        std::lock_guard<std::mutex> l(P.mu);
        VpSlot& S = P.s[n];
        int k = -1, freeI = -1;
        for (int i = VP_RECT; i < VP_NF; i++) { if (S.f[i].used && S.f[i].off == off) { k = i; break; } if (!S.f[i].used && freeI < 0) freeI = i; }
        if (k < 0 && on) k = freeI;
        if (k < 0) { if (on) { err = "vppoke: at most 7 pokes per viewport"; return false; } return true; }
        if (on) vpSet(S.f[k], off, bits, is_float); else vpClear(S.f[k]);
        vpRecount(P);
    }
    if (on) logf("vppoke %s +0x%X: command %s %g set; written before every ViewportCalcCamera call of that viewport", VPN[n], off, is_float ? "f32" : "i32", value);
    else logf("vppoke %s +0x%X: command withdrawn, the first-seen value goes back at that viewport's next call", VPN[n], off);
    return true;
}

void vp_test_gap(void (*fn)()) { g_vpGap = fn; }

bool vp_dump(int n, const char* label, std::string& err, const char* module) {
    if (n < 0 || n > 3) { err = "vpdump: n must be 0..3"; return false; }
    const std::string lb = label ? label : "";
    if (lb.size() > 24) { err = "vpdump: label at most 24 characters"; return false; }
    for (char c : lb) if (!std::isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.') { err = "vpdump: label characters A-Z a-z 0-9 _ - ."; return false; }
    if (!lb.empty() && !viewport_detour(err, module)) return false;
    VpState& P = vps();
    {
        std::lock_guard<std::mutex> l(P.mu);
        VpSlot& S = P.s[n];
        if (lb.empty()) { S.dumpPend = false; S.lastLabel[0] = 0; }
        else if (strcmp(S.lastLabel, lb.c_str()) == 0 && !S.dumpPend) return true;   // edge triggered: this label already fired
        else { memcpy(S.dumpLabel, lb.c_str(), lb.size() + 1); S.dumpPend = true; }
        vpRecount(P);
    }
    if (!lb.empty()) logf("vpdump %s: label '%s' armed, dumps 0x%X bytes at that viewport's next call", VPN[n], lb.c_str(), VP_DUMP);
    return true;
}

bool inject_install(const std::vector<InjTarget>& targets, const char* module, std::string& err) {
    Inj& I = inj();
    std::lock_guard<std::mutex> l(I.mu);
    if (I.installed) { logf("inject: already installed (patched once, never again)"); return true; }
    std::vector<Tgt> ts;
    for (const InjTarget& t : targets) {
        if (t.chunk.empty() || t.chunk.size() > 65536) { err = "chunk empty or larger than 64 KB"; return false; }
        std::string m = norm(t.match.c_str());
        if (!m.empty()) ts.push_back({m, "\n" + t.chunk});
    }
    if (ts.empty()) { err = "no target chunknames"; return false; }
    HMODULE m = GetModuleHandleA(module ? module : "lua.dll");
    if (!m) { err = std::string(module ? module : "lua.dll") + " is not loaded"; return false; }
    unsigned char* fn = (unsigned char*)GetProcAddress(m, "lua_load");
    if (!fn) { err = "lua_load export not found"; return false; }
    if (memcmp(fn, LUA_LOAD_PROLOGUE, 16) != 0) { err = "lua_load prologue differs: " + hex16(fn) + "(expected " + hex16(LUA_LOAD_PROLOGUE) + "), injection stays off"; return false; }

    unsigned char* tr = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tr) { err = "VirtualAlloc failed"; return false; }
    memcpy(tr, fn, 16);
    unsigned char jb[14] = {0xFF, 0x25, 0, 0, 0, 0};            // jmp [rip+0]; qword
    void* back = fn + 16;
    memcpy(jb + 6, &back, 8);
    memcpy(tr + 16, jb, 14);
    FlushInstructionCache(GetCurrentProcess(), tr, 64);

    // pin first: the detour must outlive any FreeLibrary
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&hookLoad, &self)) { VirtualFree(tr, 0, MEM_RELEASE); err = "cannot pin the dll"; return false; }

    I.targets = ts;
    I.orig = (LoadFn)tr;

    unsigned char patch[14] = {0xFF, 0x25, 0, 0, 0, 0};
    void* h = (void*)&hookLoad;
    memcpy(patch + 6, &h, 8);
    DWORD old = 0;
    if (!VirtualProtect(fn, 16, PAGE_EXECUTE_READWRITE, &old)) { err = "VirtualProtect failed"; return false; }
    memcpy(fn, patch, 14);   // bytes 14..15 stay as they were: never executed (the jump leaves at byte 0)
    VirtualProtect(fn, 16, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, 16);
    I.installed = true;
    logf("inject: lua_load detoured (%zu target(s))", ts.size());
    return true;
}

bool inject_installed() { return inj().installed; }

bool raise_event(const std::string& name, std::string& err, const char* module) {
    static std::atomic<int> checked{0};   // 0 unchecked, 1 ok, 2 refused
    if (name.empty() || name.size() > 15) { err = "event name must be 1..15 characters"; return false; }
    HMODULE m = GetModuleHandleA(module ? module : "CockpitBase.dll");
    if (!m) { err = "CockpitBase.dll is not loaded"; return false; }
    unsigned char* fn = (unsigned char*)GetProcAddress(m, DGE_NAME);
    if (!fn) { err = "distribute_global_event export not found"; return false; }
    if (memcmp(fn, DGE_PROLOGUE, 16) != 0) {
        if (checked.exchange(2) != 2) logf("event: distribute_global_event prologue differs: %s(expected %s), events stay off", hex16(fn).c_str(), hex16(DGE_PROLOGUE).c_str());
        err = "distribute_global_event prologue differs";
        return false;
    }
    EdStr s{};
    memcpy(s.buf, name.c_str(), name.size() + 1);
    s.size = name.size();
    s.cap = 15;
    EdVec v{};
    if (!callDge((DgeFn)fn, &s, &v)) { err = "exception inside distribute_global_event"; return false; }
    if (checked.exchange(1) == 0) logf("event: '%s' distributed", name.c_str());
    return true;
}

}  // namespace gc
