// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// F-16C HUD "clone" drawn into the gun camera's render target: a second HUD indicator appended by the cockpit Lua is drawn through the gun camera's overlay with a configurable aspect (ini hud_asp).
// Every engine call is under SEH; only objects armed by the F-16C injection are touched, every other gun camera runs its original.
#include "guncam.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace gc {

const char* hud_variant_name(int v) { return v == HUD_T ? "T" : (v == HUD_DONE ? "done" : "-"); }

HudScan hud_scan_rgba(const uint8_t* p, int w, int h) {
    HudScan s;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++, p += 4) {
            int r = p[0], g = p[1], b = p[2];
            if (g > 150 && g > r + 40 && g > b + 40) {
                if (!s.px++) { s.x0 = s.x1 = x; s.y0 = s.y1 = y; }
                s.x0 = std::min(s.x0, x); s.x1 = std::max(s.x1, x); s.y0 = std::min(s.y0, y); s.y1 = std::max(s.y1, y);
            }
        }
    return s;
}

namespace {

struct Var {
    std::vector<int> px;
    int mx = -1, bb[4] = {-1, -1, -1, -1};
    long draws = 0;
    int exc = 0;
    bool started = false, summ = false;
    int pngs = 0;
    ULONGLONG t0 = 0, t1 = 0;
};
struct Base { bool have = false; int idx = -1; float sx = 0, sy = 0, size = 0.25f, asp = 1.5f; };
struct HudFld { bool ok = false; unsigned char b5f8 = 0; uint64_t q48 = 0, q50 = 0, q568 = 0, q570 = 0; uint32_t d618 = 0; };

struct H {
    std::mutex mu;
    std::atomic<bool> on{false}, aborted{false}, armed{false};
    int secs = 40;
    double asp = 0;
    std::atomic<int> cur{-1};
    std::atomic<ULONGLONG> fake{0}, tStart{0}, tChange{0}, tCycle0{0}, tEnd{0};
    Var v;
    std::atomic<void*> orig{nullptr};
    std::atomic<void*> ours[4];
    std::atomic<long> draws{0};
    std::atomic<int> rtw{0}, rth{0}, excTotal{0};
    bool verdict = false;
    // engine-thread private
    Base base;
    bool indDumped = false, cloneChecked = false;
    int cloneIdx = -1, realIdx = -1;
    void* cloneObj = nullptr;
    void* realObj = nullptr;
    std::string realKey0;
    ULONGLONG nextKeyChk = 0;
    H() { for (auto& o : ours) o = nullptr; }
};
H& hs() { static H* x = new H(); return *x; }

ULONGLONG nowMs() { H& h = hs(); ULONGLONG f = h.fake; return f ? f : GetTickCount64(); }
bool isOurs(void* o) { H& h = hs(); for (auto& p : h.ours) if (p.load() == o) return true; return false; }

// ---- engine memory (SEH, POD) ----
template <class T> bool rd(const void* base, size_t off, T& out) {
    __try { out = *(const T*)((const char*)base + off); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template <class T> bool wr(void* base, size_t off, T val) {
    __try { *(T*)((char*)base + off) = val; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
float asF(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
double asD(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }

// screen / window size read from engine data
bool screenWH(int& W, int& Hh) {
    static void** var = nullptr;
    if (!var) { HMODULE m = GetModuleHandleA("Inter.dll"); if (m) var = (void**)GetProcAddress(m, "?cockpitMTHandler@@3PEAVICockpitMT@@EA"); }
    if (!var) return false;
    void* o = nullptr;
    if (!rd(var, 0, o) || !o) return false;
    return rd(o, 0x4b8, W) && rd(o, 0x4bc, Hh);
}
void* hudObj(void* self, long idx) {
    void *ctx = nullptr, *b = nullptr, *e = nullptr, *o = nullptr;
    if (idx < 0 || !rd(self, 0x18, ctx) || !ctx || !rd(ctx, 0xb0, b) || !rd(ctx, 0xb8, e) || !b || e < b) return nullptr;
    if ((size_t)idx >= (size_t)((char*)e - (char*)b) / 8) return nullptr;
    if (!rd(b, (size_t)idx * 8, o) || o == self) return nullptr;
    return o;
}
long listLen(void* self) {
    void *ctx = nullptr, *b = nullptr, *e = nullptr;
    if (!rd(self, 0x18, ctx) || !ctx || !rd(ctx, 0xb0, b) || !rd(ctx, 0xb8, e) || !b || e < b) return -1;
    return (long)(((char*)e - (char*)b) / 8);
}
HudFld snap(void* hud) {
    HudFld f;
    if (!hud) return f;
    f.ok = rd(hud, 0x5f8, f.b5f8) && rd(hud, 0x48, f.q48) && rd(hud, 0x50, f.q50) && rd(hud, 0x568, f.q568) && rd(hud, 0x570, f.q570) && rd(hud, 0x618, f.d618);
    return f;
}
void putBack(void* hud, const HudFld& f) {
    if (!hud || !f.ok) return;
    wr(hud, 0x5f8, f.b5f8); wr(hud, 0x48, f.q48); wr(hud, 0x50, f.q50); wr(hud, 0x568, f.q568); wr(hud, 0x570, f.q570); wr(hud, 0x618, f.d618);
}

// ---- engine calls: the original in its own tiny SEH function (no C++ objects inside) ----
int filt(EXCEPTION_POINTERS* ep, unsigned* code, void** addr) { *code = ep->ExceptionRecord->ExceptionCode; *addr = ep->ExceptionRecord->ExceptionAddress; return EXCEPTION_EXECUTE_HANDLER; }
typedef uint64_t (*Fn4)(void*, void*, void*, void*);
unsigned callOrig(Fn4 f, void* a, void* b, void* c, void* d, uint64_t* r, void** addr) {
    unsigned code = 0;
    __try { *r = f(a, b, c, d); return 0; } __except (filt(GetExceptionInformation(), &code, addr)) { return code ? code : 1; }
}
// module-relative location of a vtable (POD, SEH)
void whereVt(void* obj, char* out, int n) {
    snprintf(out, n, "?");
    __try {
        void* vt = *(void**)obj;
        HMODULE m = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)vt, &m) && m) {
            char path[MAX_PATH] = "";
            GetModuleFileNameA(m, path, MAX_PATH);
            const char* base = strrchr(path, '\\');
            snprintf(out, n, "%s+0x%llX", base ? base + 1 : path, (unsigned long long)((char*)vt - (char*)m));
        } else snprintf(out, n, "%p(no module)", vt);
    } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(out, n, "(unreadable)"); }
}

// class name of an engine object; empty when anything is not as expected
void rttiName(void* obj, char* out, int n) {
    out[0] = 0;
    __try {
        void** vt = *(void***)obj;
        const char* col = (const char*)vt[-1];
        if (*(const uint32_t*)col != 1) return;
        const char* base = col - *(const uint32_t*)(col + 20);
        strncpy_s(out, n, base + *(const uint32_t*)(col + 12) + 16, _TRUNCATE);
        for (char* p = out; *p; p++) if ((unsigned char)*p < 32 || (unsigned char)*p > 126) { *p = 0; break; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
}
// purposes list of an indicator -> "100" / "0,1"; np = count (-1 unreadable)
int purposesOf(void* o, char* out, int n) {
    out[0] = 0;
    const char *pb = nullptr, *pe = nullptr;
    if (!rd(o, 0x540, pb) || !rd(o, 0x548, pe) || !pb || pe < pb || (size_t)(pe - pb) > 64 || ((pe - pb) & 3)) return -1;
    int np = (int)((pe - pb) / 4);
    for (int k = 0; k < np && k < 8; k++) { int pv = 0; rd(pb, (size_t)k * 4, pv); size_t l = strlen(out); snprintf(out + l, n - l, "%s%d", k ? "," : "", pv); }
    return np;
}
bool isBakeOnly(void* o) { char p[64]; return purposesOf(o, p, sizeof p) == 1 && strcmp(p, "100") == 0; }
// the aircraft HUD classes (F-16C, F/A-18C); not the MDI / helmet classes
bool isHudClass(void* o) { char nm[96]; rttiName(o, nm, sizeof nm); return strstr(nm, "ccHUD_F16") != nullptr || strstr(nm, "ccHUD_AVQ32_F18") != nullptr; }

// key fields of an indicator as one string: the real HUD's string must not change
std::string keyOf(void* o) {
    if (!o) return "(none)";
    char wh[160], pur[64], b[600];
    whereVt(o, wh, sizeof wh);
    unsigned char type = 0; int rt = -9; double vp[4] = {0, 0, 0, 0};
    rd(o, 0x46c, type); rd(o, 0x470, rt);
    for (int k = 0; k < 4; k++) { uint64_t q = 0; rd(o, 0x558 + 8 * k, q); vp[k] = asD(q); }
    int np = purposesOf(o, pur, sizeof pur);
    HudFld f = snap(o);
    if (f.ok) snprintf(b, sizeof b, "vtable=%s type=%u render_target=%d purposes(%d)=[%s] viewport=%g,%g,%g,%g +0x5f8=%u +0x48=%g +0x50=%g +0x568=%g +0x570=%g +0x618=%g", wh, (unsigned)type, rt, np, pur, vp[0], vp[1], vp[2], vp[3], (unsigned)f.b5f8, asD(f.q48), asD(f.q50), asD(f.q568), asD(f.q570), asF(f.d618));
    else snprintf(b, sizeof b, "vtable=%s type=%u render_target=%d purposes(%d)=[%s] viewport=%g,%g,%g,%g (HUD fields unreadable)", wh, (unsigned)type, rt, np, pur, vp[0], vp[1], vp[2], vp[3]);
    return b;
}
// every ccHUD_F16 in the list: [real HUD, clone]; real = the first one that is not purposes [100]
void scanHuds(void* self, std::vector<int>& hits) {
    long n = listLen(self);
    for (long i = 0; i < n && i < 48; i++) {
        void* o = nullptr;
        void *ctx = nullptr, *b = nullptr;
        rd(self, 0x18, ctx); rd(ctx, 0xb0, b);
        if (!b || !rd(b, (size_t)i * 8, o) || !o || o == self) continue;
        if (isHudClass(o)) hits.push_back((int)i);
    }
}

// ---- logging of the gun camera / the indicator list ----
void logGunCam(void* self, const char* when) {
    int idx = 0; uint32_t shx = 0, shy = 0, size = 0, asp = 0; uint64_t fov = 0;
    rd(self, 0x6c8, idx); rd(self, 0x6cc, shx); rd(self, 0x6d0, shy); rd(self, 0x6d4, size); rd(self, 0x348, asp); rd(self, 0x340, fov);
    logf("hud: gun cam (%s) this=%p gun_sight_index(+0x6c8)=%d shift_x(+0x6cc)=%g shift_y(+0x6d0)=%g size(+0x6d4)=%g aspect(+0x348)=%g fov(+0x340)=f%g/d%g indicators=%ld",
         when, self, idx, asF(shx), asF(shy), asF(size), asF(asp), asF((uint32_t)fov), asD(fov), listLen(self));
}
void logIndicators(void* self) {
    long n = listLen(self);
    if (n < 0) { logf("hud: ind[]: the indicators list is not readable"); return; }
    void *ctx = nullptr, *b = nullptr;
    rd(self, 0x18, ctx); rd(ctx, 0xb0, b);
    for (long i = 0; i < n && i < 48; i++) {
        void* o = nullptr;
        if (!rd(b, (size_t)i * 8, o) || !o) { logf("hud: ind[%ld] null", i); continue; }
        char cls[96]; rttiName(o, cls, sizeof cls);
        logf("hud: ind[%ld] obj=%p rtti=%s%s %s", i, o, cls, o == self ? " (THIS gun camera)" : "", keyOf(o).c_str());
    }
}

// ---- scheduler (locked): ONE variant T ----
void beginVar(H& h, ULONGLONG now) {
    h.cur = HUD_T; h.tStart = now; h.tChange = now;
    h.v.started = true; h.v.t0 = now; h.v.t1 = 0;
    logf("hud set: T start t=%.1fs (thick-stroke HUD clone in the render target, %d s)", (now - h.tCycle0) / 1000.0, h.secs);
}
void summary(H& h) {
    Var& v = h.v;
    int med = -1;
    if (!v.px.empty()) { std::vector<int> s = v.px; std::sort(s.begin(), s.end()); med = s[s.size() / 2]; }
    char bb[64] = "none";
    if (v.mx > 0) snprintf(bb, sizeof bb, "%d,%d,%d,%d", v.bb[0], v.bb[1], v.bb[2], v.bb[3]);
    logf("hud set: T summary: clone_index=%d samples=%d hud_px max=%d median=%d bbox(max)=%s draws=%ld exceptions=%d", h.cloneIdx, (int)v.px.size(), v.mx, med, bb, v.draws, v.exc);
    v.summ = true;
}
void flush(H& h, ULONGLONG now) {
    if (!h.v.started || h.v.summ) return;
    if (h.v.t1 != 0 && now - h.v.t1 >= 700) summary(h);
    if (h.v.summ && !h.verdict) {
        h.verdict = true;
        if (h.v.mx >= HUD_OK_PX) logf("hud set: RESULT clone drawn: max hud_px=%d (>= %d)%s", h.v.mx, HUD_OK_PX, h.aborted ? " [cycle aborted]" : "");
        else logf("hud set: RESULT no HUD in the render target: max hud_px=%d (< %d)%s", h.v.mx, HUD_OK_PX, h.aborted ? " [cycle aborted]" : "");
    }
}
void stepLocked(H& h, ULONGLONG now) {
    if (h.cur == HUD_T && now - h.tStart >= (ULONGLONG)h.secs * 1000ULL) {
        h.v.t1 = now;
        logf("hud set: T end t=%.1fs samples=%d draws=%ld exceptions=%d", (now - h.tCycle0) / 1000.0, (int)h.v.px.size(), h.v.draws, h.v.exc);
        h.cur = HUD_DONE; h.tEnd = now;
        logf("hud set: cycle done t=%.1fs (the overlay stays on for the rest of the mission)", (now - h.tCycle0) / 1000.0);
    }
    if (h.cur >= 0) flush(h, now);
}
void startCycle(H& h, ULONGLONG now) {
    if (h.cur != -1) return;
    std::lock_guard<std::mutex> l(h.mu);
    if (h.cur != -1) return;
    h.tCycle0 = now;
    logf("hud set: cycle start (the camera renders; %d s)", h.secs);
    beginVar(h, now);
}
void abortCycle(H& h, const char* why) {
    std::lock_guard<std::mutex> l(h.mu);
    if (h.aborted.exchange(true)) return;
    ULONGLONG now = nowMs();
    if (h.cur == HUD_T) h.v.t1 = now;
    h.cur = HUD_DONE; h.tEnd = now;
    logf("hud set: cycle ABORTED (%s): gun_sight_index = -1 for the rest of the mission", why);
}

// ---- the clone: which object is it, is it what the Lua meant ----
void checkClone(H& h, void* self) {
    h.cloneChecked = true;
    std::vector<int> hits;
    scanHuds(self, hits);
    std::string hl;
    for (int i : hits) hl += (hl.empty() ? "" : ",") + std::to_string(i);
    int luaIdx = h.base.idx;
    int found = -1;
    const char* why = nullptr;
    if (luaIdx < 0) why = "the camera indicator got no gun_sight_index from the Lua (clone not registered, or gc_hud_index.lua = -1)";
    else {
        void* o = hudObj(self, luaIdx);
        if (!o) why = "gun_sight_index points at no indicator";
        else if (!isHudClass(o)) { static char w[160]; char nm[96]; rttiName(o, nm, sizeof nm); snprintf(w, sizeof w, "the indicator at gun_sight_index is not a HUD class (ccHUD_F16 / ccHUD_AVQ32_F18); its RTTI is '%s'", nm); why = w; }
        else if (!isBakeOnly(o)) why = "the ccHUD_F16 at gun_sight_index is not purposes [100]: that is the REAL HUD, refusing to draw it";
        else { found = luaIdx; h.cloneObj = o; }
    }
    char cls[96] = "", pur[64] = "";
    if (found >= 0) { rttiName(h.cloneObj, cls, sizeof cls); purposesOf(h.cloneObj, pur, sizeof pur); }
    for (int i : hits) if (i != found && hudObj(self, i) && !isBakeOnly(hudObj(self, i))) { h.realIdx = i; h.realObj = hudObj(self, i); break; }
    if (found >= 0 && h.realIdx >= 0) logf("hud: CLONE index=%d rtti=%s purposes=[%s] obj=%p; real HUD index=%d obj=%p; all ccHUD_F16 indices by RTTI scan: [%s]; indicators=%ld", found, cls, pur, h.cloneObj, h.realIdx, h.realObj, hl.c_str(), listLen(self));
    else if (found >= 0) { why = "no real (non-BAKE) ccHUD_F16 found next to the clone: unexpected list, not drawing"; found = -1; }
    if (found < 0) logf("hud: CLONE MISSING: %s; ccHUD_F16 indices by RTTI scan: [%s]; Lua gun_sight_index=%d; indicators=%ld. gun_sight_index = -1, the recording runs without HUD", why ? why : "?", hl.c_str(), luaIdx, listLen(self));
    h.cloneIdx = found;
    if (h.realObj) { h.realKey0 = keyOf(h.realObj); logf("hud: real HUD key fields at the first draw (clone exists): %s", h.realKey0.c_str()); }
}
void realCheck(H& h, const char* when) {
    if (!h.realObj) return;
    std::string k = keyOf(h.realObj);
    if (k == h.realKey0) logf("hud: real HUD key fields %s: UNCHANGED", when);
    else logf("hud: real HUD key fields %s: CHANGED: was [%s] now [%s]", when, h.realKey0.c_str(), k.c_str());
}

uint64_t drawOurs(H& h, Fn4 orig, void* self, void* a2, void* a3, void* a4, int cc, long n) {
    if (!h.base.have) {
        h.base.have = true;
        uint32_t t = 0;
        rd(self, 0x6c8, h.base.idx);
        if (rd(self, 0x6cc, t)) h.base.sx = asF(t);
        if (rd(self, 0x6d0, t)) h.base.sy = asF(t);
        if (rd(self, 0x6d4, t)) h.base.size = asF(t);
        if (rd(self, 0x348, t)) h.base.asp = asF(t);
        logGunCam(self, "first draw");
    }
    if (!h.indDumped) {
        h.indDumped = true;
        logIndicators(self);
        checkClone(h, self);
        h.nextKeyChk = nowMs() + 10000;
    }
    int W = 0, Hh = 0;
    bool wh = screenWH(W, Hh) && W > 0 && Hh > 0;
    int rtw = h.rtw, rth = h.rth;
    if (rtw <= 0 || rth <= 0) { rtw = rth = 1024; }
    if (!wh) { W = rtw; Hh = rth; }
    if (h.aborted) cc = HUD_DONE;
    const bool draw = (cc == HUD_T || cc == HUD_DONE) && !h.aborted && h.cloneIdx >= 0;   // after the window (done) the clone STAYS on: a trigger recording may start any time in the mission
    float aspBefore = h.base.asp;
    if (draw) {
        wr(self, 0x6c8, h.cloneIdx);
        if (h.asp > 0) { uint32_t t = 0; if (rd(self, 0x348, t)) aspBefore = asF(t); wr(self, 0x348, (float)h.asp); }
    } else wr(self, 0x6c8, -1);
    HudFld before = snap(draw ? h.cloneObj : nullptr);
    LARGE_INTEGER q0, q1, fq;
    QueryPerformanceCounter(&q0);
    uint64_t r = 0; void* oaddr = nullptr;
    unsigned oc = callOrig(orig, self, a2, a3, a4, &r, &oaddr);
    QueryPerformanceCounter(&q1);
    QueryPerformanceFrequency(&fq);
    if (draw && h.asp > 0) wr(self, 0x348, aspBefore);   // hand the aspect back as we found it
    HudFld after = snap(draw ? h.cloneObj : nullptr);
    long nv = 0;
    if (cc == HUD_T) { std::lock_guard<std::mutex> l(h.mu); nv = ++h.v.draws; }
    if (n <= 3 || (n % 300 == 0 && diag()) || nv == 1 || oc) {
        int idx = -9; uint32_t shx = 0, shy = 0, size = 0, asp = 0;
        rd(self, 0x6c8, idx); rd(self, 0x6cc, shx); rd(self, 0x6d0, shy); rd(self, 0x6d4, size); rd(self, 0x348, asp);
        double a = (double)W * asF(size), b = a * (h.asp > 0 ? h.asp : asF(asp));
        logf("hud: draw #%ld this=%p thread=%lu set=%s W=%d H=%d%s rt=%dx%d gun_sight_index=%d shift_x=%g shift_y=%g size=%g aspect_written=%g rect(px)=%g,%g,%g,%g clone=%p call=%.0fus original_exc=0x%X",
             n, self, GetCurrentThreadId(), hud_variant_name(cc), W, Hh, wh ? "" : "(unknown: RT size used)", rtw, rth, idx, asF(shx), asF(shy), asF(size), draw && h.asp > 0 ? h.asp : 0.0,
             (asF(shx) + 1) * W / 2 - (double)(int)a, (asF(shy) + 1) * Hh / 2 - (double)(int)b, 2.0 * (int)a, 2.0 * (int)b, draw ? h.cloneObj : nullptr, 1e6 * (double)(q1.QuadPart - q0.QuadPart) / (double)fq.QuadPart, oc);
        if (draw) logf("hud: draw #%ld clone fields before: +0x5f8=%u +0x48=%g +0x50=%g +0x568=%g +0x570=%g +0x618=%g | after: +0x5f8=%u +0x48=%g +0x50=%g +0x568=%g +0x570=%g +0x618=%g", n,
                       (unsigned)before.b5f8, asD(before.q48), asD(before.q50), asD(before.q568), asD(before.q570), asF(before.d618), (unsigned)after.b5f8, asD(after.q48), asD(after.q50), asD(after.q568), asD(after.q570), asF(after.d618));
    }
    ULONGLONG now = nowMs();
    if (h.cloneChecked && cc == HUD_T && diag() && now >= h.nextKeyChk) { h.nextKeyChk = now + 10000; realCheck(h, "during the cycle"); }
    if (oc) {   // the engine's own function crashed inside the overlay call: the failsafe
        logf("hud: EXCEPTION in draw_to_render_target: code=0x%08X address=%p variant=%s (clone fields put back, gun_sight_index = -1)", oc, oaddr, hud_variant_name(cc));
        putBack(draw ? h.cloneObj : nullptr, before);
        wr(self, 0x6c8, -1);
        if (cc == HUD_T) { std::lock_guard<std::mutex> l(h.mu); h.v.exc++; }
        h.excTotal++;
        abortCycle(h, "exception inside draw_to_render_target");
    }
    return r;
}

uint64_t Tdraw(void* self, void* a2, void* a3, void* a4) {
    H& h = hs();
    Fn4 orig = (Fn4)h.orig.load();
    if (!orig) return 0;
    if (!h.on || !isOurs(self)) return orig(self, a2, a3, a4);   // not ours: straight through
    ULONGLONG now = nowMs();
    long n = ++h.draws;
    startCycle(h, now);
    hud_tick();
    return drawOurs(h, orig, self, a2, a3, a4, h.cur, n);
}

}  // namespace

void hud_configure(int on, double asp, int secs) {
    H& h = hs();
    h.asp = asp > 0 && asp < 10 ? asp : 0;
    h.secs = secs < 1 ? 1 : (secs > 60 ? 60 : secs);
    h.on = on != 0;
}
bool hud_enabled() { return hs().on; }
void hud_set_original(void* o) { hs().orig = o; }
void* hud_thunk() { return (void*)&Tdraw; }
void hud_set_clock(unsigned long long ms) { hs().fake = ms; }
void hud_force_start() { H& h = hs(); if (h.on) startCycle(h, nowMs()); }
void hud_set_rt_size(int w, int h) { hs().rtw = w; hs().rth = h; }

void hud_note_inject_hit() { H& h = hs(); if (h.on) h.armed = true; }

void hud_after_init(void* self) {
    H& h = hs();
    if (!h.on || !h.armed.exchange(false)) return;
    for (auto& p : h.ours) { void* e = nullptr; if (p.compare_exchange_strong(e, self)) break; }
    logf("hud: registered ccGunCamera this=%p (armed by the F-16C device_init injection); other gun cameras are left alone", self);
    logGunCam(self, "initialize");
    // the clone is appended AFTER the camera in the Lua list, so it does not exist yet at initialize
    std::vector<int> hits;
    scanHuds(self, hits);
    std::string hl;
    for (int i : hits) hl += (hl.empty() ? "" : ",") + std::to_string(i);
    logf("hud: at the camera's initialize(): indicators=%ld, ccHUD_F16 indices by RTTI scan [%s] (the clone is created after the camera: expected one entry here, two at the first draw)", listLen(self), hl.c_str());
    for (int i : hits) { void* o = hudObj(self, i); if (o) logf("hud: ccHUD_F16 index %d key fields before the clone exists: %s", i, keyOf(o).c_str()); }
}
void hud_note_cam(void* self) {
    H& h = hs();
    if (h.on && h.cur == -1 && isOurs(self)) startCycle(h, nowMs());
}
void hud_reset() {
    H& h = hs();
    std::lock_guard<std::mutex> l(h.mu);
    if (h.cur >= 0) {   // the mission ended mid-cycle: say so, flush what we have
        ULONGLONG now = nowMs();
        if (h.v.started && !h.v.summ) { if (!h.v.t1) h.v.t1 = now; summary(h); }
        logf("hud set: mission ended (cycle %s)", h.cur == HUD_DONE ? "was done" : "cut short");
    }
    if (h.realObj && h.cloneChecked) realCheck(h, "at the mission end");
    h.armed = false; h.aborted = false; h.cur = -1; h.excTotal = 0; h.verdict = false;
    for (auto& p : h.ours) p = nullptr;
    h.v = Var();
    h.base = Base(); h.indDumped = false; h.cloneChecked = false; h.cloneIdx = -1; h.realIdx = -1; h.cloneObj = h.realObj = nullptr; h.realKey0.clear(); h.draws = 0;
}
const char* hud_state() {
    H& h = hs();
    if (!h.on) return "off";
    int c = h.cur;
    if (c == -1) return "wait";
    if (c == HUD_DONE) return nowMs() - h.tEnd >= 1500 ? "done" : "run";
    return "run";
}
void hud_tick() {
    H& h = hs();
    if (!h.on || h.cur == -1) return;
    std::lock_guard<std::mutex> l(h.mu);
    stepLocked(h, nowMs());
}
int hud_sample_tag() {
    H& h = hs();
    int c = h.cur;
    if (!h.on || c != HUD_T) return -1;
    return nowMs() - h.tChange < 250 ? -1 : c;   // the render target still shows the previous frame for a moment
}
void hud_sample(int tag, const HudScan& s) {
    H& h = hs();
    if (tag != HUD_T) return;
    std::lock_guard<std::mutex> l(h.mu);
    Var& v = h.v;
    v.px.push_back(s.px);
    if (s.px > v.mx) { v.mx = s.px; v.bb[0] = s.x0; v.bb[1] = s.y0; v.bb[2] = s.x1; v.bb[3] = s.y1; }
}
bool hud_png_due(std::string& tag) {   // three labelled PNGs per cycle: at 25 / 50 / 75 % of the window
    H& h = hs();
    if (!h.on || h.cur != HUD_T) return false;
    std::lock_guard<std::mutex> l(h.mu);
    if (h.v.pngs >= 3 || nowMs() - h.tStart < (ULONGLONG)(h.v.pngs + 1) * h.secs * 250ULL) return false;
    h.v.pngs++;
    tag = hud_variant_name(HUD_T);
    return true;
}
long hud_draw_count() { return hs().draws; }
std::string hud_crc_text(int tag, const HudScan& s) {
    H& h = hs();
    if (!h.on) return "";
    char b[200], bb[48] = "none";
    if (s.px > 0) snprintf(bb, sizeof bb, "%d,%d,%d,%d", s.x0, s.y0, s.x1, s.y1);
    snprintf(b, sizeof b, " hud_px=%d hud_bbox=%s set=%s draws=%ld", s.px, bb, tag >= 0 ? hud_variant_name(tag) : "-", (long)h.draws);
    return b;
}

}  // namespace gc
