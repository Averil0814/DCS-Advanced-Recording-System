// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// D3D11 draw-call filter and GoPro-cell hiding (gphide): hooks the context's draw / copy calls, skips or redirects selected draws, and keeps copies of the cell pictures for the recorder.
#define CINTERFACE
#define COBJMACROS
#define D3D11_NO_HELPERS   // the CD3D11_* helper structs call methods that do not exist in the C-style interfaces
#include "guncam.h"
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <tlhelp32.h>
#include <dxgi.h>

static_assert(offsetof(ID3D11DeviceContextVtbl, DrawIndexed) == 12 * sizeof(void*), "d3d11.h: DrawIndexed is vtable slot 12");
static_assert(offsetof(ID3D11DeviceContextVtbl, DrawIndexedInstanced) == 20 * sizeof(void*), "d3d11.h: DrawIndexedInstanced is vtable slot 20");
static_assert(offsetof(ID3D11DeviceContextVtbl, Draw) == 13 * sizeof(void*) && offsetof(ID3D11DeviceContextVtbl, DrawInstanced) == 21 * sizeof(void*), "d3d11.h: Draw / DrawInstanced are vtable slots 13 / 21");
static_assert(offsetof(ID3D11DeviceContextVtbl, CopySubresourceRegion) == 46 * sizeof(void*) && offsetof(ID3D11DeviceContextVtbl, CopyResource) == 47 * sizeof(void*) && offsetof(ID3D11DeviceContextVtbl, ResolveSubresource) == 57 * sizeof(void*), "d3d11.h: CopySubresourceRegion / CopyResource / ResolveSubresource are vtable slots 46 / 47 / 57");
static_assert(offsetof(ID3D11DeviceContextVtbl, Dispatch) == 41 * sizeof(void*), "d3d11.h: Dispatch is vtable slot 41");

namespace gc {

bool draw_filter_decide(int mode, bool has_rect, const float rect[4], float vx, float vy, float vw, float vh, float tw, float th) {
    if (mode == DF_NONE || !has_rect || !rect) return false;   // diagnostics only / no rule
    if (mode == DF_ALL) return true;
    if (!(tw > 0.f) || !(th > 0.f) || !(vw > 0.f) || !(vh > 0.f)) return false;   // unknown geometry: never skip on a guess
    const float tol = 0.02f + 1e-6f;   // the 1e-6 absorbs float rounding of exactly-0.02 edges
    return std::fabs(vx / tw - rect[0]) <= tol && std::fabs(vy / th - rect[1]) <= tol && std::fabs((vx + vw) / tw - rect[2]) <= tol && std::fabs((vy + vh) / th - rect[3]) <= tol;
}

// mode nth: an eligible draw has a colour target of EXACTLY the skipsize (a depth-only pass, a mirror or a shadow map is never eligible)
bool draw_filter_eligible(bool has_colour, unsigned tw, unsigned th, int size_w, int size_h) {
    return has_colour && size_w > 0 && size_h > 0 && tw == (unsigned)size_w && th == (unsigned)size_h;
}
// is the 1-based occurrence number in the skipnth list (an empty list never hits)
bool draw_filter_nth_hit(unsigned occurrence, const unsigned* nth, int nnth) {
    if (occurrence == 0 || !nth) return false;
    for (int i = 0; i < nnth; i++) if (nth[i] == occurrence) return true;
    return false;
}
// mode cells: see guncam.h
int draw_filter_cells_slot(uintptr_t* tab, int* n, uintptr_t rt) {   // tab holds 8: a 5th..8th target is remembered and counted (the frame then had n != 4 targets) but never gets a slot
    for (int i = 0; i < *n; i++) if (tab[i] == rt) return i < 4 ? i : -1;
    if (*n >= 8) return -1;
    tab[*n] = rt;
    const int s = (*n)++;
    return s < 4 ? s : -1;
}
// fail-open: only with gpoffmode 1 / 3 (token bit 3: the engine still runs all four viewports; modes 0 / 2 exclude the cells themselves) and only when the PREVIOUS frame had exactly 4 render targets (main view + 3 cells)
bool draw_filter_cells_decide(int slot, int off_token, int prev_n) { return prev_n == 4 && ((off_token >> 3) & 1) && slot >= 1 && slot <= 3 && ((off_token >> (slot - 1)) & 1) != 0; }

// `skipcells` (see guncam.h): the frame table of the eligible render targets, the verdict, the per-segment counters
int draw_filter_xslot(XFrame& f, uintptr_t rt, unsigned w, unsigned h, unsigned fmt) {
    for (int i = 0; i < f.n; i++) if (f.t[i].rt == rt) return i;
    if (f.n >= XC_MAXRT) { f.over++; return -1; }
    XRt& r = f.t[f.n];
    r = XRt();
    r.rt = rt; r.w = w; r.h = h; r.fmt = fmt;
    return f.n++;
}
int draw_filter_xcells_decide(int tok, bool clockOk, int clock, const int segGp[4], unsigned slots, int slot, bool immediate, bool prevSync) {
    if (!immediate) return XC_DEFERRED;                  // the clock and the frame table belong to the immediate context
    if (!((tok >> 3) & 1)) return XC_GPOFF_MODE;         // gpoffmode 0 / 2: the engine excludes the cells itself, nothing is left to drop
    if (!(tok & 7)) return XC_GPOFF_MASK0;               // no cell masked
    if (slots) {                                         // manual: the listed targets of the frame table, whoever they belong to
        if (slot < 0 || slot >= XC_MAXRT) return XC_SLOT_NONE;
        return ((slots >> slot) & 1) ? XC_SKIP : XC_NOT_LISTED;
    }
    if (!clockOk || !segGp) return XC_NO_CLOCK;          // gphide is not locked in the interleaved layout: nobody can say whose draw this is
    if (!prevSync) return XC_NO_SYNC;                    // the clock of the previous frame did not reach the end (gphide tolerates a few such frames): this frame's clock may be stuck too
    if (clock < 0 || clock > 3) return XC_CLOCK_RANGE;   // after the last composite call (UI ...)
    const int gp = segGp[clock];
    if (gp == 0) return XC_MAIN;                         // the main view: never touched
    if (gp < 1 || gp > 3) return XC_NO_CLOCK;
    return ((tok >> (gp - 1)) & 1) ? XC_SKIP : XC_NOT_MASKED;
}
void draw_filter_xrecord(XFrame& f, int slot, int clock, bool skipped) {
    if (slot < 0 || slot >= f.n) return;
    XRt& r = f.t[slot];
    r.n++;
    r.seg[clock >= 0 && clock <= 3 ? clock : 4]++;
    if (skipped) r.skipped++;
}
std::string draw_filter_xowner(const XRt& r, const int segGp[4], bool clockOk) {
    if (!clockOk || !segGp) return "?";
    int seg = -1, nseg = 0;
    for (int k = 0; k < 4; k++) if (r.seg[k]) { seg = k; nseg++; }
    if (nseg == 0) return "?";
    if (nseg > 1) return "mixed";
    const int gp = segGp[seg];
    return gp == 0 ? "main" : gp >= 1 && gp <= 3 ? "GP" + std::to_string(gp) : "?";
}
const char* draw_filter_xwhy(int code) {
    switch (code) {
        case XC_SKIP: return "skipped";
        case XC_DEFERRED: return "deferred context";
        case XC_GPOFF_MODE: return "gpoffmode is not 1 or 3";
        case XC_GPOFF_MASK0: return "gpoff mask is 0";
        case XC_NO_CLOCK: return "no usable segment clock (gphide must be locked, interleaved layout)";
        case XC_CLOCK_RANGE: return "clock past the last cell";
        case XC_MAIN: return "main view";
        case XC_NOT_MASKED: return "cell not masked";
        case XC_SLOT_NONE: return "manual: no slot (table full)";
        case XC_NOT_LISTED: return "manual: slot not listed";
        case XC_NO_SYNC: return "previous frame out of sync";
        default: return "?";
    }
}

// mode main: see guncam.h. The main view is told by the identity of its render target; the learning / lock / relearn state is kept per index count (fixed table, 48 counts).
namespace {
const int MAXIC = 48;
struct IcSt {
    unsigned ic = 0;
    bool used = false, drew = false;             // drew: this frame had an eligible draw of this count
    uintptr_t first = 0, cand = 0, locked = 0;   // this frame's first target of this count / the target that was first in the last `streak` frames that drew / the locked main target
    int streak = 0, miss = 0, altStreak = 0;
    uintptr_t alt = 0;                           // locked: the other pointer that was first in the last `altStreak` frames that drew (the locked one was never first meanwhile)
    bool seenLocked = false;                     // the locked target got an eligible draw of this count this frame
    unsigned relearn = 0, skipMain = 0, passOther = 0, noMain = 0, rehome = 0, logSkip = 0, logPass = 0;
};
struct MainSt {
    IcSt ic[MAXIC];
    int nic = 0;
    unsigned frames = 0, noDraw = 0;             // noDraw: frames without any eligible draw of any count
    bool anyDraw = false;
    MainInfo logPrev = {}; ULONGLONG logT = 0;   // the once-a-second log line (tick) reports differences to this
    // diagnostics of the current one-second window: which index counts were drawn into which eligible target (pointer identity across counts), how often a target was the frame's first, and one frame's draw order
    struct RtSt { uintptr_t rt; unsigned n[8]; unsigned firstN; };
    RtSt rts[8] = {}; int nrts = 0; unsigned ics[8] = {}; int nics = 0;
    struct Ev { unsigned char ic, rt; };
    Ev ev[40] = {}; int nev = 0; bool sampling = false, armed = true;   // armed: the next frame start begins the sample
    uintptr_t frameFirst = 0;
};
std::mutex g_mm;   // never held while another lock is taken or a COM call is made
MainSt g_ms;
MainInfo infoLocked(const MainSt& s) {   // all counts together: locked = every count seen is locked; rt / streak / miss = the first count's; the counters are sums
    MainInfo m = {};
    m.frames = s.frames; m.noMain = s.noDraw;
    bool all = s.nic > 0;
    for (int i = 0; i < s.nic; i++) {
        const IcSt& c = s.ic[i];
        if (!c.locked) all = false;
        m.relearn += c.relearn; m.skipMain += c.skipMain; m.passOther += c.passOther; m.noMain += c.noMain; m.rehome += c.rehome;
    }
    m.locked = all;
    if (s.nic > 0) { const IcSt& c = s.ic[0]; m.rt = c.locked ? c.locked : c.cand; m.streak = c.streak; m.miss = c.miss; }
    return m;
}
}  // namespace

void draw_filter_main_reset() { std::lock_guard<std::mutex> l(g_mm); g_ms = MainSt(); }
bool draw_filter_main_draw(uintptr_t rt, unsigned ic) {
    if (!rt) return false;
    std::lock_guard<std::mutex> l(g_mm);
    MainSt& s = g_ms;
    {   // diagnostics (bounded tables: 8 targets, 8 index counts, 40 draws of the sample frame)
        int a = 0, b = 0;
        while (a < s.nics && s.ics[a] != ic) a++;
        if (a == s.nics && s.nics < 8) s.ics[s.nics++] = ic;
        while (b < s.nrts && s.rts[b].rt != rt) b++;
        if (b == s.nrts && s.nrts < 8) { s.rts[s.nrts] = MainSt::RtSt{rt, {0}, 0}; s.nrts++; }
        if (a < s.nics && b < s.nrts) {
            s.rts[b].n[a]++;
            if (!s.frameFirst) s.rts[b].firstN++;
            if (s.sampling && s.nev < 40) s.ev[s.nev++] = MainSt::Ev{(unsigned char)a, (unsigned char)b};
        }
    }
    if (!s.frameFirst) s.frameFirst = rt;
    s.anyDraw = true;
    int k = 0;
    while (k < s.nic && s.ic[k].ic != ic) k++;
    if (k == s.nic) { if (s.nic >= MAXIC) return false; s.ic[s.nic].used = true; s.ic[s.nic].ic = ic; s.nic++; }
    IcSt& c = s.ic[k];
    c.drew = true;
    if (!c.first) c.first = rt;
    if (rt == c.locked) c.seenLocked = true;
    const bool skip = rt == (c.locked ? c.locked : c.first);   // not locked yet: this count's first target of the frame counts as the main view
    (skip ? c.skipMain : c.passOther)++;
    return skip;
}
void draw_filter_main_frame() {
    std::lock_guard<std::mutex> l(g_mm);
    MainSt& s = g_ms;
    s.frames++;
    if (!s.anyDraw) s.noDraw++;
    for (int i = 0; i < s.nic; i++) {
        IcSt& c = s.ic[i];
        if (c.drew) {   // a frame without any eligible draw of this count neither extends nor breaks anything
            if (c.locked) {
                if (c.seenLocked) c.miss = 0;
                else {
                    c.noMain++;
                    if (++c.miss >= DF_MAIN_LOST) { c.locked = c.cand = c.alt = 0; c.streak = c.miss = c.altStreak = 0; c.relearn++; }
                }
                if (c.locked) {   // escape hatch
                    if (c.first == c.locked) c.altStreak = 0;
                    else if (c.first == c.alt) { if (++c.altStreak >= DF_MAIN_REHOME) { c.locked = c.cand = c.alt; c.alt = 0; c.altStreak = c.streak = c.miss = 0; c.relearn++; c.rehome++; } }
                    else { c.alt = c.first; c.altStreak = 1; }
                }
            } else if (c.first == c.cand) { if (++c.streak >= DF_MAIN_LOCK) { c.locked = c.cand; c.miss = 0; } }
            else { c.cand = c.first; c.streak = 1; }
        }
        c.first = 0; c.seenLocked = false; c.drew = false;
    }
    s.anyDraw = false; s.frameFirst = 0;
    if (s.sampling) s.sampling = false;   // the frame that just ended was the sample
    else if (s.armed) { s.sampling = true; s.armed = false; }   // the next whole frame is
}
MainInfo draw_filter_main_info() { std::lock_guard<std::mutex> l(g_mm); return infoLocked(g_ms); }
bool draw_filter_main_ic_info(unsigned ic, MainInfo* out) {
    std::lock_guard<std::mutex> l(g_mm);
    const MainSt& s = g_ms;
    for (int i = 0; i < s.nic; i++) if (s.ic[i].ic == ic) {
        const IcSt& c = s.ic[i];
        *out = MainInfo{c.locked != 0, c.locked ? c.locked : c.cand, c.streak, c.miss, c.relearn, c.skipMain, c.passOther, s.frames, c.noMain, c.rehome};
        return true;
    }
    return false;
}
// Present thread, once a second while the mode is on: diagnostic lines (counts are per window except relearn / rehome; rt = locked target, or the candidate while learning)
static void mainTick() {
    ULONGLONG now = GetTickCount64();
    MainInfo m, p;
    ULONGLONG ms;
    MainSt snap;
    {
        std::lock_guard<std::mutex> l(g_mm);
        if (!g_ms.logT) { g_ms.logT = now; return; }
        if (now - g_ms.logT < 1000) return;
        ms = now - g_ms.logT; g_ms.logT = now;
        p = g_ms.logPrev;
        m = infoLocked(g_ms);
        g_ms.logPrev = m;
        snap = g_ms;   // a copy: logged after the lock is dropped
        for (int i = 0; i < g_ms.nic; i++) { g_ms.ic[i].logSkip = g_ms.ic[i].skipMain; g_ms.ic[i].logPass = g_ms.ic[i].passOther; }
        g_ms.nrts = g_ms.nics = g_ms.nev = 0; g_ms.sampling = false; g_ms.armed = true;
    }
    if (!diag()) return;   // the per-second lines below are diag-only (the window state above is reset either way)
    int nl = 0;
    for (int i = 0; i < snap.nic; i++) nl += snap.ic[i].locked != 0;
    logf("skipdraw main: %llu ms frames=%u skipMain=%u passOther=%u noMainFrames=%u locked=%d/%d relearn=%u rehome=%u", ms, m.frames - p.frames, m.skipMain - p.skipMain, m.passOther - p.passOther, m.noMain - p.noMain, nl, snap.nic, m.relearn, m.rehome);
    char b[480];   // per index count (8 a line): L = locked, learning = still taking each frame's first target; the last 6 hex digits of the pointer; skip / pass = draws skipped / let through in the window
    int k = 0;
    for (int i = 0; i < snap.nic; i++) {
        const IcSt& c = snap.ic[i];
        if (k == 0) k = snprintf(b, sizeof b, "skipdraw main ic:");
        const uintptr_t pt = c.locked ? c.locked : c.cand;
        if (c.locked) k += snprintf(b + k, sizeof b - k, " ic%u=L:%06llX:skip=%u:pass=%u:miss=%d:rl=%u:rh=%u", c.ic, (unsigned long long)(pt & 0xFFFFFF), c.skipMain - c.logSkip, c.passOther - c.logPass, c.miss, c.relearn, c.rehome);
        else k += snprintf(b + k, sizeof b - k, " ic%u=learning:%06llX:streak=%d:skip=%u:pass=%u:rl=%u:rh=%u", c.ic, (unsigned long long)(pt & 0xFFFFFF), c.streak, c.skipMain - c.logSkip, c.passOther - c.logPass, c.relearn, c.rehome);
        if ((i % 8) == 7 || i + 1 == snap.nic || k > (int)sizeof b - 120) { logf("%s", b); k = 0; }
    }
    const uintptr_t lockedRt = snap.nic > 0 && snap.ic[0].locked ? snap.ic[0].locked : 0;
    for (int i = 0; i < snap.nrts; i++) {   // one line per eligible target seen in the window: its letter in the order line below, whether it is the first count's locked one, how often it was the frame's first, draws per index count
        char r[400];
        int q = snprintf(r, sizeof r, "skipdraw main rt: %c %p%s first=%u |", 'A' + i, (void*)snap.rts[i].rt, lockedRt && snap.rts[i].rt == lockedRt ? " LOCKED" : "", snap.rts[i].firstN);
        for (int a = 0; a < snap.nics && q > 0 && q < (int)sizeof r - 24; a++) q += snprintf(r + q, sizeof r - q, " ic%u=%u", snap.ics[a], snap.rts[i].n[a]);
        logf("%s", r);
    }
    if (snap.nev > 0) {   // the draw order of one whole frame: index count, target letter
        char o[480];
        int q = snprintf(o, sizeof o, "skipdraw main order:");
        for (int i = 0; i < snap.nev && q > 0 && q < (int)sizeof o - 24; i++) q += snprintf(o + q, sizeof o - q, " %u:%c", snap.ics[snap.ev[i].ic], 'A' + snap.ev[i].rt);
        logf("%s", o);
    }
}

namespace {

const int MAXC = 48, MAXT = 8, MAXTID = 16, MAXNTH = 16, MAXRT = 8, MAXSEQ = 16;

// size_w/size_h = `skipsize`; nth = `skipnth`; census = this is the variant published for the census frame (every draw takes the slow path)
struct Rules { uint64_t mask; int n; unsigned counts[MAXC]; int mode; bool has_rect; float rect[4]; int size_w, size_h; int nnth; unsigned nth[MAXNTH]; bool census; int cw, ch; bool xcells; unsigned xslots; bool yshadow; unsigned ythr, ymax; };
// a rule edit publishes new immutable Rules and never frees the old ones (a draw thread may still read them)
std::atomic<const Rules*> g_rules{nullptr};
std::atomic<bool> g_dead{false};
std::mutex g_imu;                      // install + rule publish
std::atomic<bool> g_installed{false};
bool g_force_fail = false;
std::atomic<unsigned> g_frame{0};      // Presents seen: draws between Present k and k+1 belong to frame k
std::atomic<unsigned> g_occ[MAXC];     // mode nth: eligible draws seen this frame, per watched count (index = position in Rules::counts); reset at every Present
std::atomic<int> g_gh_offTok{0};       // gpoff -> gphide: mask | mode << 3 (gopro_hide_off); any change = learn again at once; mask 7 with mode 0 / 2 (flag 0x200 on every cell) = nothing to hide, idle (also read by mode cells)
// mode cells (skipmode cells): this frame's eligible render targets in order of their first draw (slot 0 = main view), and per slot the draws seen / skipped since the last log line
std::mutex g_cellsMu;
uintptr_t g_cellsTab[8];
int g_cellsN = 0;
std::atomic<int> g_cellsPrevN{0};   // render targets the previous frame had (cellsTick): the decision needs exactly 4
std::atomic<unsigned> g_cellsSeen[4], g_cellsSkipped[4];
// `skipcells` (draw_filter_xcells_decide): the GoPro number of each segment of the locked gphide signature (set at the lock, before clockOk), the frame table of the eligible targets (current / previous frame), the per-second verdict counters
std::atomic<int> g_gh_segGp[4] = {{-1}, {-1}, {-1}, {-1}};
std::atomic<bool> g_gh_prevSync{false};   // gphide: the frame that just ended was in sync (the clock reached the end); set by ghLockedFrame, true at the lock; skipcells drops nothing while it is false
std::mutex g_xMu;
XFrame g_xCur, g_xPrev;
std::atomic<unsigned> g_xWhy[XC_N];

// ---- gphide shared state (the section "gopro hide" further down explains it): read by the draw filter below and by the hooks ----
enum { GS_OFF = 0, GS_INSTALL = 1, GS_LEARN = 2, GS_LOCKED = 3, GS_WAIT = 4, GS_FAILED = 5 };
std::atomic<int> g_gh_state{GS_OFF};
std::atomic<bool> g_gh_on{true};         // gopro_hide_set(): the on / off switch (default on)
std::atomic<int> g_gh_clock{0};          // locked: composite calls matched so far this frame = the segment index of a draw issued now (0 = main view, 1..3 = GP1..3, 4 = after the last cell); reset at every Present
std::atomic<bool> g_gh_clockOk{false};   // the clock may decide the head filter: locked, and every segment holds its own scene draws (layout "interleaved")
std::atomic<int> g_gh_mainK{0};          // the locked signature's mainK: the main view is the segment that ends with composite call mainK (its scene draws are issued while the clock reads mainK)
inline int ghBits() { return g_gh_on.load(std::memory_order_relaxed) ? (g_gh_state.load(std::memory_order_relaxed) == GS_LEARN ? 4 : g_gh_state.load(std::memory_order_relaxed) == GS_LOCKED ? 8 : 0) : 0; }   // bits of g_cc_hot: 4 = trace every draw, 8 = match the learned composite calls

// ---- drawcensus ----
enum { CS_IDLE = 0, CS_REC = 1 };
std::mutex g_cmu;                      // census state + the published rule pair (lock order: g_imu, then g_cmu)
std::atomic<bool> g_census_on{false};
int g_cw = 0, g_ch = 0, g_cstate = CS_IDLE;
ULONGLONG g_cnext = 0;
std::map<unsigned, unsigned> g_ccur, g_cprev;
bool g_have_prev = false;
unsigned g_cdraws = 0;
const Rules* g_rules_norm = nullptr;   // what g_rules points to outside a census frame
const Rules* g_rules_cen = nullptr;    // mask = all ones, census = true: the one frame per second whose every draw is measured

void censusAdd(unsigned ic) {
    std::lock_guard<std::mutex> l(g_cmu);
    if (g_cstate != CS_REC) return;
    g_ccur[ic]++;
    g_cdraws++;
}

struct Th { int k1 = 0, k2 = 0; };   // decoded thunk: impl pointer at this+k1, the impl's `this` = this+k2
int g_nA = 0, g_nB = 0;                // installed targets per strategy

struct Tup { UINT tw, th; float vx, vy, vw, vh; int col; unsigned n; uintptr_t rt[MAXRT]; int nrt; bool rtover; };
struct Diag { unsigned calls = 0, skipped = 0, c[2][2] = {{0, 0}, {0, 0}}; /* [call type][context type] */ DWORD tid[MAXTID]; int ntid = 0; Tup tup[MAXT]; int ntup = 0; unsigned other = 0; uintptr_t seq[MAXSEQ]; int nseq = 0; };
struct DState { std::mutex mu; unsigned counts[MAXC]; int n = 0; Diag d[MAXC]; ULONGLONG t0 = 0; int size_w = 0, size_h = 0; unsigned sample_frame = 0; };
DState& dst() { static DState* x = new DState; return *x; }

struct Probe { float vx, vy, vw, vh; UINT tw, th; int col; uintptr_t rt; unsigned fmt; };
void yDraw(ID3D11DeviceContext* c, const Probe& p);   // shadowhold, defined after t_fwd

// Viewport + render-target size (+ the target texture's pointer, a plain identity) of the context's CURRENT state. Plain function (SEH; no objects with destructors). Every acquired reference is released.
bool queryState(ID3D11DeviceContext* c, Probe* p, int* ctxType) {
    __try {
        memset(p, 0, sizeof *p);
        UINT nvp = 1;
        D3D11_VIEWPORT vp;
        memset(&vp, 0, sizeof vp);
        ID3D11DeviceContext_RSGetViewports(c, &nvp, &vp);
        if (nvp >= 1) { p->vx = vp.TopLeftX; p->vy = vp.TopLeftY; p->vw = vp.Width; p->vh = vp.Height; }
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rtv, &dsv);
        ID3D11Resource* res = nullptr;
        UINT mip = 0;
        if (rtv) {
            D3D11_RENDER_TARGET_VIEW_DESC d;
            memset(&d, 0, sizeof d);
            ID3D11RenderTargetView_GetDesc(rtv, &d);
            if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) mip = d.Texture2D.MipSlice;
            else if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) mip = d.Texture2DArray.MipSlice;
            ID3D11RenderTargetView_GetResource(rtv, &res);
            p->col = 1;
        } else if (dsv) {   // no colour target (shadow / depth-only pass): the depth texture's size
            D3D11_DEPTH_STENCIL_VIEW_DESC d;
            memset(&d, 0, sizeof d);
            ID3D11DepthStencilView_GetDesc(dsv, &d);
            if (d.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D) mip = d.Texture2D.MipSlice;
            else if (d.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY) mip = d.Texture2DArray.MipSlice;
            ID3D11DepthStencilView_GetResource(dsv, &res);
        }
        if (res) {
            D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
            ID3D11Resource_GetType(res, &dim);
            if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                D3D11_TEXTURE2D_DESC td;
                memset(&td, 0, sizeof td);
                ID3D11Texture2D_GetDesc((ID3D11Texture2D*)res, &td);
                p->tw = td.Width >> mip; p->th = td.Height >> mip; p->fmt = (unsigned)td.Format;
                if (p->tw == 0) p->tw = 1;
                if (p->th == 0) p->th = 1;
            }
            p->rt = (uintptr_t)res;
            ID3D11Resource_Release(res);
        }
        if (rtv) ID3D11RenderTargetView_Release(rtv);
        if (dsv) ID3D11DepthStencilView_Release(dsv);
        *ctxType = ID3D11DeviceContext_GetType(c) == D3D11_DEVICE_CONTEXT_IMMEDIATE ? 0 : 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void emitLocked(DState& D, ULONGLONG now) {   // one line per watched count that was seen (caller holds D.mu); msg buffer of logf is 512 bytes, so the line stays well below that
    for (int i = 0; i < D.n; i++) {
        const Diag& g = D.d[i];
        if (!g.calls) continue;
        char b[480];
        int k = snprintf(b, sizeof b, "skipdraw: ic=%u %llu ms calls=%u skipped=%u DI imm=%u def=%u INST imm=%u def=%u threads=%d", D.counts[i], now - D.t0, g.calls, g.skipped, g.c[0][0], g.c[0][1], g.c[1][0], g.c[1][1], g.ntid);
        if (g.nseq > 0) {   // one sample frame: the eligible-size draws in order, each target texture named by its first appearance (A, B, ...)
            uintptr_t seen[MAXSEQ];
            int ns = 0;
            k += snprintf(b + k, sizeof b - k, " seq");
            for (int q = 0; q < g.nseq && k < (int)sizeof b - 200; q++) {
                int l = 0;
                while (l < ns && seen[l] != g.seq[q]) l++;
                if (l == ns) seen[ns++] = g.seq[q];
                k += snprintf(b + k, sizeof b - k, " %c", 'A' + l);
            }
        }
        k += snprintf(b + k, sizeof b - k, " |");
        for (int t = 0; t < g.ntup && k > 0 && k < (int)sizeof b - 64; t++) {
            k += snprintf(b + k, sizeof b - k, " %ux%u %g,%g,%g,%g c%d x%u", g.tup[t].tw, g.tup[t].th, g.tup[t].vx, g.tup[t].vy, g.tup[t].vw, g.tup[t].vh, g.tup[t].col, g.tup[t].n);
            if (D.size_w > 0 && g.tup[t].col && (int)g.tup[t].tw == D.size_w && (int)g.tup[t].th == D.size_h) k += snprintf(b + k, sizeof b - k, " rt%d%s", g.tup[t].nrt, g.tup[t].rtover ? "+" : "");   // distinct target textures seen at the eligible size
            k += snprintf(b + k, sizeof b - k, ";");
        }
        if (g.other && k > 0 && k < (int)sizeof b - 24) snprintf(b + k, sizeof b - k, " +%u other", g.other);
        logf("%s", b);
    }
    for (int i = 0; i < D.n; i++) D.d[i] = Diag();
    D.t0 = now;
    D.sample_frame = g_frame.load() + 1;   // the next whole frame is the sample whose draw order the next line shows
}

void record(unsigned ic, int kind, int ctxType, const Probe& p, bool skipped) {
    DState& D = dst();
    std::lock_guard<std::mutex> l(D.mu);
    ULONGLONG now = GetTickCount64();
    if (D.t0 == 0) D.t0 = now;
    else if (now - D.t0 >= 1000) emitLocked(D, now);
    int i = 0;
    while (i < D.n && D.counts[i] != ic) i++;
    if (i == D.n) return;   // rules changed under us
    Diag& g = D.d[i];
    g.calls++;
    if (skipped) g.skipped++;
    g.c[kind][ctxType]++;
    DWORD tid = GetCurrentThreadId();
    int t = 0;
    while (t < g.ntid && g.tid[t] != tid) t++;
    if (t == g.ntid && g.ntid < MAXTID) g.tid[g.ntid++] = tid;
    int u = 0;
    while (u < g.ntup && !(g.tup[u].tw == p.tw && g.tup[u].th == p.th && g.tup[u].vx == p.vx && g.tup[u].vy == p.vy && g.tup[u].vw == p.vw && g.tup[u].vh == p.vh && g.tup[u].col == p.col)) u++;
    if (u == g.ntup) {
        if (g.ntup < MAXT) { Tup& n = g.tup[g.ntup++]; n = Tup{p.tw, p.th, p.vx, p.vy, p.vw, p.vh, p.col, 0, {0}, 0, false}; }
        else { g.other++; u = -1; }
    }
    if (u >= 0) {
        Tup& n = g.tup[u];
        n.n++;
        if (p.rt) {
            int q = 0;
            while (q < n.nrt && n.rt[q] != p.rt) q++;
            if (q == n.nrt) { if (n.nrt < MAXRT) n.rt[n.nrt++] = p.rt; else n.rtover = true; }
        }
    }
    if (D.size_w > 0 && p.col && (int)p.tw == D.size_w && (int)p.th == D.size_h && D.sample_frame == g_frame.load() && g.nseq < MAXSEQ) g.seq[g.nseq++] = p.rt;
}

// The matching-count path: 1 = skip the draw, 0 = forward, -1 = fault (an SEH fault is caught by guardedMatch). In a census frame EVERY draw arrives here.
int onMatch(ID3D11DeviceContext* c, UINT ic, int kind, const Rules* r) {
    try {
        int idx = -1;
        for (int i = 0; i < r->n; i++) if (r->counts[i] == ic) { idx = i; break; }   // the bloom mask has false positives
        if (idx < 0 && !r->census && r->mode != DF_CELLS && !r->xcells && !r->yshadow) return 0;
        Probe p;
        int ct = 0;
        if (!queryState(c, &p, &ct)) return -1;
        if (r->census && p.col && (int)p.tw == r->cw && (int)p.th == r->ch) censusAdd(ic);
        if (r->mode == DF_CELLS) {   // every draw arrives here (mask all ones): an eligible one (colour target of exactly skipsize) belongs to the slot of its render target; the masked cells' draws are dropped
            if (!draw_filter_eligible(p.col != 0, p.tw, p.th, r->size_w, r->size_h)) return 0;
            int slot;
            { std::lock_guard<std::mutex> l(g_cellsMu); slot = draw_filter_cells_slot(g_cellsTab, &g_cellsN, p.rt); }
            const bool skip = draw_filter_cells_decide(slot, g_gh_offTok.load(), g_cellsPrevN.load(std::memory_order_relaxed));
            if (slot >= 0) { g_cellsSeen[slot]++; if (skip) g_cellsSkipped[slot]++; }
            return skip ? 1 : 0;
        }
        if (r->yshadow && ct == 0) yDraw(c, p);   // shadowhold: counts the draws into the 2048x2048 target, acts when its pass ends
        if (r->xcells && ct == 0 && draw_filter_eligible(p.col != 0, p.tw, p.th, r->size_w, r->size_h)) {   // skipcells: whose draw is it (segment clock / manual slot), and is that cell masked? The main view's draws are never dropped here
            int why, clk = g_gh_clock.load(std::memory_order_relaxed);
            int seg[4];
            for (int k = 0; k < 4; k++) seg[k] = g_gh_segGp[k].load(std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> l(g_xMu);
                const int slot = draw_filter_xslot(g_xCur, p.rt, p.tw, p.th, p.fmt);
                why = draw_filter_xcells_decide(g_gh_offTok.load(), g_gh_clockOk.load(std::memory_order_relaxed), clk, seg, r->xslots, slot, true, g_gh_prevSync.load(std::memory_order_relaxed));
                draw_filter_xrecord(g_xCur, slot, clk, why == XC_SKIP);
            }
            g_xWhy[why]++;
            if (why == XC_SKIP) return 1;
        }
        if (idx < 0) return 0;
        bool skip;
        if (r->mode == DF_NTH) {
            bool el = draw_filter_eligible(p.col != 0, p.tw, p.th, r->size_w, r->size_h);
            unsigned occ = el ? g_occ[idx].fetch_add(1, std::memory_order_relaxed) + 1 : 0;   // 1-based, counts every eligible draw whether it is skipped or not
            skip = el && draw_filter_nth_hit(occ, r->nth, r->nnth);
        } else if (r->mode == DF_MAIN) {
            // gphide locked and every segment holds its own scene draws: the main view is segment 0 of the composite clock, whatever the sizes / texture sharing; a draw with no colour target (shadow / depth pass) is never touched
            if (ct == 0 && g_gh_clockOk.load(std::memory_order_relaxed)) skip = p.col != 0 && g_gh_clock.load(std::memory_order_relaxed) == g_gh_mainK.load(std::memory_order_relaxed);
            else skip = draw_filter_eligible(p.col != 0, p.tw, p.th, r->size_w, r->size_h) && draw_filter_main_draw(p.rt, ic);
        } else skip = draw_filter_decide(r->mode, r->has_rect, r->rect, p.vx, p.vy, p.vw, p.vh, (float)p.tw, (float)p.th);
        record(ic, kind, ct, p, skip);
        return skip ? 1 : 0;
    } catch (...) { return -1; }
}

bool guardedMatch(ID3D11DeviceContext* c, UINT ic, int kind, const Rules* r) {
    if (g_dead.load(std::memory_order_relaxed)) return false;
    int res = -1;
    __try { res = onMatch(c, ic, kind, r); }
    __except (EXCEPTION_EXECUTE_HANDLER) { res = -1; }
    if (res < 0) {
        if (!g_dead.exchange(true)) logf("skipdraw: exception inside the draw filter: filter disabled for this session (hooks only forward)");
        return false;
    }
    return res == 1;
}

// ---- compose census (`composecensus <frames> <label> [key=value ...]`): records the destination / source textures of compositing calls for a few frames; nothing runs until commanded ----
enum { M_DI = 0, M_DII, M_D, M_DINST, M_CR, M_CSR, M_RS, M_DISP, M_COUNT };   // M_DISP (Dispatch): hooked ONLY on behalf of gphide (installHooks withDisp), never by the census / rules
struct Meth { const char* name; int vslot; int nstack; };   // nstack = stack arguments of the x64 call (this + 4 register arguments are not counted)
const Meth kM[M_COUNT] = {{"DrawIndexed", 12, 0}, {"DrawIndexedInstanced", 20, 2}, {"Draw", 13, 0}, {"DrawInstanced", 21, 1}, {"CopyResource", 47, 0}, {"CopySubresourceRegion", 46, 5}, {"ResolveSubresource", 57, 2}, {"Dispatch", 41, 0}};
enum { CC_OFF = 0, CC_ARMED = 1, CC_REC = 2 };
std::atomic<int> g_cc_state{CC_OFF};   // ARMED = waiting for the next Present (the first recorded frame starts there)
std::atomic<int> g_cc_hot{0};          // WHAT THE HOOKS READ (one relaxed load): bit 0 = the census records, bit 1 = composerules exist, bit 4 (16) = `framedump` is counting draws (guncam_flicker.cpp); ccHot() recomputes it after every change of either (and once per Present: heals a race)
std::atomic<bool> g_cc_fault{false}, g_cc_pending{false}, g_cinstalled{false};
std::atomic<int> g_cc_frames{0}, g_cc_done{0}, g_cc_label{0};
std::atomic<unsigned> g_cc_seq{0};     // events of the current frame so far (all hooked calls)
bool g_cc_have = false;                // edge trigger memory (g_imu): a command with this label was accepted and not withdrawn since
const int CC_MAXL = 400, CC_DEST = 16, CC_FIRST = 32, CC_MAXD = 8;
thread_local bool t_fwd = false;       // set while a hooked call is forwarded (or our own grab copy runs): a second hook further down the same call chain must not decide / count again

// ===================== shadowhold: puts back the last good content of the 2048x2048 target when a frame has clearly fewer draws (fail-open; immediate context, under g_yMu) =====================
const unsigned Y_SIZE = 2048, Y_LEARN = 30;
const int Y_RING = 16;
struct YSt {
    bool on = false;
    unsigned thr = 30, maxHold = 8;
    // the frame
    ID3D11Texture2D* cur = nullptr;   // a reference to the first 2048x2048 target of the frame, released at the frame end
    D3D11_TEXTURE2D_DESC curDesc;
    bool curCol = false, inRun = false, passEnded = false;
    unsigned n = 0, runs = 0, other = 0;
    // the history
    unsigned ring[Y_RING];
    int nring = 0, ringPos = 0;
    ID3D11Texture2D* good = nullptr;
    ID3D11Device* goodDev = nullptr;   // identity only (no reference): the device `good` was made on
    D3D11_TEXTURE2D_DESC goodDesc;
    bool goodValid = false;
    unsigned hold = 0, streak = 0;    // hold: frames in a row put back; streak: clean frames in a row (learning progress)
    bool bad = false, seen = false, ever = false;   // seen: a 2048x2048 target was drawn since the last report line; ever: since the rule was published
    char why[160];
    // the per-second report
    unsigned frames = 0, held = 0, saved = 0, forced = 0, minN = 0xFFFFFFFFu, lastRef = 0, curFmt = 0, otherMax = 0;   // otherMax: the most draws a frame went into any OTHER 2048x2048 target since the last report line
    bool lastCol = false;
};
YSt g_y;
std::mutex g_yMu;

unsigned yRef(const YSt& y) { unsigned m = 0; for (int i = 0; i < y.nring; i++) if (y.ring[i] > m) m = y.ring[i]; return m; }
void yDefer(ID3D11Texture2D* t);   // hands a texture of ours to the Present thread's dropDrain (defined with g_dropQ)
void yBad(YSt& y, const char* why) {
    if (y.bad) return;
    y.bad = true;
    snprintf(y.why, sizeof y.why, "%s", why);
    if (y.good) { ID3D11Texture2D_Release(y.good); y.good = nullptr; }
    y.goodValid = false;
    logf("shadowhold: DISABLED (fail-open, nothing is touched any more): %s", why);
}
void yReset(bool on, unsigned thr, unsigned maxHold) {   // a rule publish: everything learned is forgotten
    ID3D11Texture2D *oldCur, *oldGood;   // the textures were made / referenced on the render thread: the rule publish (Lua thread) must not Release them itself, the Present thread does (dropDrain)
    std::lock_guard<std::mutex> l(g_yMu);
    oldCur = g_y.cur; oldGood = g_y.good;
    g_y = YSt();
    yDefer(oldCur); yDefer(oldGood);
    memset(&g_y.curDesc, 0, sizeof g_y.curDesc); memset(&g_y.goodDesc, 0, sizeof g_y.goodDesc); memset(g_y.ring, 0, sizeof g_y.ring); g_y.why[0] = 0;
    g_y.on = on; g_y.thr = thr; g_y.maxHold = maxHold;
}
bool yDescEq(const D3D11_TEXTURE2D_DESC& a, const D3D11_TEXTURE2D_DESC& b) { return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format && a.ArraySize == b.ArraySize && a.MipLevels == b.MipLevels && a.SampleDesc.Count == b.SampleDesc.Count; }
// SEH leaves (no objects with destructors): the render target / depth view's texture with a reference for the caller, the copy texture, a CopyResource
bool yGrab(ID3D11DeviceContext* c, ID3D11Texture2D** out, D3D11_TEXTURE2D_DESC* d, bool* col) {
    __try {
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rtv, &dsv);
        ID3D11Resource* res = nullptr;
        if (rtv) { ID3D11RenderTargetView_GetResource(rtv, &res); *col = true; }
        else if (dsv) { ID3D11DepthStencilView_GetResource(dsv, &res); *col = false; }
        if (rtv) ID3D11RenderTargetView_Release(rtv);
        if (dsv) ID3D11DepthStencilView_Release(dsv);
        if (!res) return false;
        D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        ID3D11Resource_GetType(res, &dim);
        if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) { ID3D11Resource_Release(res); return false; }
        *out = (ID3D11Texture2D*)res;
        ID3D11Texture2D_GetDesc(*out, d);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
ID3D11Device* yDevOf(ID3D11Texture2D* t) {   // the device pointer of a texture (identity only: the reference is given back at once)
    __try {
        ID3D11Device* d = nullptr;
        ID3D11Texture2D_GetDevice(t, &d);
        if (d) ID3D11Device_Release(d);
        return d;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
long yMakeCopy(ID3D11Texture2D* like, const D3D11_TEXTURE2D_DESC& d, ID3D11Texture2D** out) {   // 0 = ok, else the HRESULT (or -1 for a fault)
    __try {
        ID3D11Device* dev = nullptr;
        ID3D11Texture2D_GetDevice(like, &dev);
        if (!dev) return -1;
        D3D11_TEXTURE2D_DESC n = d;
        n.Usage = D3D11_USAGE_DEFAULT; n.BindFlags = 0; n.CPUAccessFlags = 0; n.MiscFlags = 0;
        const HRESULT hr = ID3D11Device_CreateTexture2D(dev, &n, nullptr, out);
        ID3D11Device_Release(dev);
        return SUCCEEDED(hr) && *out ? 0 : (hr ? (long)hr : -1);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool yCopy(ID3D11DeviceContext* c, ID3D11Texture2D* dst, ID3D11Texture2D* src) {
    __try { ID3D11DeviceContext_CopyResource(c, (ID3D11Resource*)dst, (ID3D11Resource*)src); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// the first draw that is not into the target after a run of draws into it: the pass is over (caller holds g_yMu)
void yPassEnd(ID3D11DeviceContext* c, YSt& y) {
    y.passEnded = true;
    if (!y.cur) return;
    if (y.curDesc.SampleDesc.Count != 1 || (y.curDesc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE)) { yBad(y, "the 2048x2048 target is multisampled / a cube map: no plain copy"); return; }
    ID3D11Device* dev = yDevOf(y.cur);
    if (!y.good || !yDescEq(y.goodDesc, y.curDesc) || dev != y.goodDev) {   // the first pass, another texture description, or another device (a device reset: the old copy belongs to the old one)
        if (y.good) { ID3D11Texture2D_Release(y.good); y.good = nullptr; }
        y.goodValid = false;
        const long hr = yMakeCopy(y.cur, y.curDesc, &y.good);
        if (hr) { char b[120]; snprintf(b, sizeof b, "cannot create a copy texture like the 2048x2048 target (format %u, %u slice(s), %u mip(s), error 0x%08lX)", (unsigned)y.curDesc.Format, y.curDesc.ArraySize, y.curDesc.MipLevels, hr); y.good = nullptr; yBad(y, b); return; }
        y.goodDesc = y.curDesc; y.goodDev = dev;
    }
    const unsigned ref = yRef(y);
    const bool armed = y.streak >= Y_LEARN && y.goodValid;
    const bool dip = armed && y.n + y.thr < ref;
    t_fwd = true;
    bool ok;
    if (dip && y.hold < y.maxHold) {   // put the last good content back: this frame's shadow map is the old one
        ok = yCopy(c, y.cur, y.good);
        if (ok) { y.hold++; y.held++; }
    } else {
        if (dip) { y.forced++; y.nring = 0; y.ringPos = 0; }   // held long enough: the new level is the normal one now
        ok = yCopy(c, y.good, y.cur);
        if (ok) {
            y.goodValid = true; y.hold = 0; y.saved++;
            y.ring[y.ringPos] = y.n; y.ringPos = (y.ringPos + 1) % Y_RING; if (y.nring < Y_RING) y.nring++;
        }
    }
    t_fwd = false;
    if (!ok) yBad(y, "a fault inside CopyResource");
}
void yDraw(ID3D11DeviceContext* c, const Probe& p) {
    std::lock_guard<std::mutex> l(g_yMu);
    YSt& y = g_y;
    if (!y.on || y.bad) return;
    if (p.tw == Y_SIZE && p.th == Y_SIZE) {
        if (!y.cur) {
            bool col = false;
            if (!yGrab(c, &y.cur, &y.curDesc, &col)) { y.cur = nullptr; yBad(y, "the 2048x2048 target is not a plain Texture2D"); return; }
            y.curCol = col;
            if ((uintptr_t)y.cur != p.rt) { yBad(y, "internal: the 2048x2048 target changed while it was looked up"); return; }
        }
        if ((uintptr_t)y.cur != p.rt) {   // another 2048x2048 target: not ours, but its first draw ends the pass of the tracked one
            y.other++;
            if (y.inRun) { y.inRun = false; if (y.runs == 1) yPassEnd(c, y); }
            return;
        }
        y.n++;
        if (!y.inRun) { y.runs++; y.inRun = true; }
        return;
    }
    if (y.inRun) { y.inRun = false; if (y.runs == 1) yPassEnd(c, y); }
}

struct CcCfg { bool stage; int ndst; unsigned dw[CC_MAXD], dh[CC_MAXD]; bool hasMaxv; unsigned maxv, srvmin, skip; int lines; unsigned minw; };
const CcCfg kCcDefault = {false, 0, {0}, {0}, false, 0, 0, 0, 150, 320};
std::atomic<const CcCfg*> g_cc_cfg{&kCcDefault};   // a command publishes a new immutable CcCfg and never frees the old one (a hook may still read it)

struct CTex { uintptr_t p; unsigned w, h, fmt, mips; bool stg; };   // p = 0: nothing bound; stg: a STAGING texture (CPU read-back copies: never a compositing destination)
struct CEv { unsigned char m, ctx; bool hasVp, hasBox; CTex dst, src[4]; float vp[4]; unsigned cnt, inst, dx, dy, box[6], n, seq; };
struct CDest { unsigned w, h, fmt, n; };
struct CStageX { CEv last; unsigned seq1; unsigned nm[M_COUNT]; };   // mode=stage: ev[i] = the first event of stage i, st[i] = its last event, its last sequence number and the events per method
struct CFirst { uintptr_t p; unsigned w, h, fmt, seq; };            // the first event (passing the filters) into each destination texture
struct CcBuf { CEv ev[CC_MAXL]; CStageX st[CC_MAXL]; int n; unsigned total, trunc; CDest dest[CC_DEST]; int nd; unsigned destOther; CFirst first[CC_FIRST]; int nf; unsigned all; uintptr_t lastDst; bool started, curListed; };
CcBuf g_ccA, g_ccB;
CcBuf* g_ccw = &g_ccA;                 // hooks write here under g_ccmu; the Present thread swaps it out once a frame
CcBuf* g_cco = &g_ccB;
std::mutex g_ccmu;                     // memory only: never held across a D3D / engine / log call

void ccReset(CcBuf* b) { memset(b, 0, sizeof *b); }
bool eqTex(const CTex& a, const CTex& b) { return a.p == b.p && a.w == b.w && a.h == b.h && a.fmt == b.fmt; }
bool sameEv(const CEv& a, const CEv& b) {   // (method, context, destination, sources, viewport / copy position + box): the counts of the draw and the sequence number are not part of the identity
    if (a.m != b.m || a.ctx != b.ctx || a.hasVp != b.hasVp || a.hasBox != b.hasBox || a.dx != b.dx || a.dy != b.dy || !eqTex(a.dst, b.dst)) return false;
    for (int i = 0; i < 4; i++) if (!eqTex(a.src[i], b.src[i]) || a.vp[i] != b.vp[i]) return false;
    for (int i = 0; i < 6; i++) if (a.box[i] != b.box[i]) return false;
    return true;
}
void ccHot();
inline void ccSet(int s) { g_cc_state.store(s); ccHot(); }

// ---- parameters of composecensus ----
bool numTok(const std::string& v, unsigned long maxv, unsigned long* out) {   // plain decimal digits only, at most 9 of them
    if (v.empty() || v.size() > 9) return false;
    for (char ch : v) if (ch < '0' || ch > '9') return false;
    unsigned long x = strtoul(v.c_str(), nullptr, 10);
    if (x > maxv) return false;
    *out = x;
    return true;
}
bool sizeTok(const std::string& v, unsigned* w, unsigned* h) {   // "WxH", both 1..16384
    size_t x = v.find('x');
    unsigned long a, b;
    if (x == std::string::npos || !numTok(v.substr(0, x), 16384, &a) || !numTok(v.substr(x + 1), 16384, &b) || !a || !b) return false;
    *w = (unsigned)a; *h = (unsigned)b;
    return true;
}
std::vector<std::string> splitOn(const std::string& s, const char* seps) {
    std::vector<std::string> v;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find_first_of(seps, i);
        if (j == std::string::npos) j = s.size();
        if (j > i) v.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return v;
}
bool parseCcParams(const std::string& text, CcCfg* c, std::string& err) {
    *c = kCcDefault;
    bool minwSet = false, seen[7] = {false, false, false, false, false, false, false};
    static const char* const keys[7] = {"mode", "dst", "maxv", "srvmin", "skip", "lines", "minw"};
    for (const std::string& t : splitOn(text, " \t\r\n")) {
        size_t eq = t.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= t.size()) { err = "'" + t + "' is not key=value"; return false; }
        const std::string k = t.substr(0, eq), v = t.substr(eq + 1);
        int ki = -1;
        for (int i = 0; i < 7; i++) if (k == keys[i]) ki = i;
        if (ki < 0) { err = "unknown parameter '" + k + "' (mode, dst, maxv, srvmin, skip, lines, minw)"; return false; }
        if (seen[ki]) { err = "parameter '" + k + "' given twice"; return false; }
        seen[ki] = true;
        unsigned long x = 0;
        if (ki == 0) { if (v == "detail") c->stage = false; else if (v == "stage") c->stage = true; else { err = "mode must be detail or stage, not '" + v + "'"; return false; } }
        else if (ki == 1) {
            for (const std::string& q : splitOn(v, ",")) {
                unsigned w, h;
                if (c->ndst >= CC_MAXD) { err = "dst takes at most 8 sizes"; return false; }
                if (!sizeTok(q, &w, &h)) { err = "dst needs WxH sizes (1..16384), not '" + q + "'"; return false; }
                c->dw[c->ndst] = w; c->dh[c->ndst++] = h;
            }
            if (!c->ndst) { err = "dst needs WxH[,WxH...]"; return false; }
        }
        else if (ki == 2) { if (!numTok(v, 1000000000, &x)) { err = "maxv needs a number >= 0, not '" + v + "'"; return false; } c->hasMaxv = true; c->maxv = (unsigned)x; }
        else if (ki == 3) { if (!numTok(v, 16384, &x)) { err = "srvmin needs a width 0..16384, not '" + v + "'"; return false; } c->srvmin = (unsigned)x; }
        else if (ki == 4) { if (!numTok(v, 1000000, &x)) { err = "skip needs a number 0..1000000, not '" + v + "'"; return false; } c->skip = (unsigned)x; }
        else if (ki == 5) { if (!numTok(v, CC_MAXL, &x) || x < 1) { err = "lines needs 1..400, not '" + v + "'"; return false; } c->lines = (int)x; }
        else { if (!numTok(v, 16384, &x)) { err = "minw needs a width 0..16384, not '" + v + "'"; return false; } c->minw = (unsigned)x; minwSet = true; }
    }
    if (!minwSet && c->ndst) c->minw = 0;   // an explicit destination list is not cut by the 320 default
    return true;
}
bool dstOk(const CcCfg* cf, const CTex& d) {
    if (d.w < cf->minw) return false;
    if (!cf->ndst) return true;
    for (int i = 0; i < cf->ndst; i++) if (d.w == cf->dw[i] && d.h == cf->dh[i]) return true;
    return false;
}

void ccAdd(const CEv& e, const CcCfg* cf) {   // an event that passed the filters
    std::lock_guard<std::mutex> l(g_ccmu);
    CcBuf& b = *g_ccw;
    b.total++;
    int d = 0;
    while (d < b.nd && !(b.dest[d].w == e.dst.w && b.dest[d].h == e.dst.h && b.dest[d].fmt == e.dst.fmt)) d++;
    if (d < b.nd) b.dest[d].n++;
    else if (b.nd < CC_DEST) b.dest[b.nd++] = CDest{e.dst.w, e.dst.h, e.dst.fmt, 1};
    else b.destOther++;
    int f = 0;
    while (f < b.nf && b.first[f].p != e.dst.p) f++;
    if (f == b.nf && b.nf < CC_FIRST) b.first[b.nf++] = CFirst{e.dst.p, e.dst.w, e.dst.h, e.dst.fmt, e.seq};
    if (b.total <= cf->skip) return;
    if (cf->stage) {
        const bool fresh = !b.started || e.dst.p != b.lastDst;   // a new run of events into one destination texture
        b.started = true; b.lastDst = e.dst.p;
        if (fresh) {
            if (b.n >= cf->lines) { b.trunc++; b.curListed = false; return; }
            b.ev[b.n] = e; b.ev[b.n].n = 1;
            CStageX& s = b.st[b.n++];
            s.last = e; s.seq1 = e.seq; memset(s.nm, 0, sizeof s.nm); s.nm[e.m] = 1;
            b.curListed = true;
        } else if (b.curListed) { CStageX& s = b.st[b.n - 1]; s.last = e; s.seq1 = e.seq; s.nm[e.m]++; }
        return;
    }
    if (b.n > 0 && sameEv(b.ev[b.n - 1], e)) { b.ev[b.n - 1].n++; return; }
    if (b.n >= cf->lines) { b.trunc++; return; }
    b.ev[b.n] = e;
    b.ev[b.n++].n = 1;
}

// ---- gathering (plain functions, SEH guarded, no objects with destructors; every acquired reference is released; no lock is held) ----
void texOf(ID3D11Resource* res, UINT idx, bool subres, CTex* t) {   // idx = mip level of a view, or (subres) a subresource index
    memset(t, 0, sizeof *t);
    if (!res) return;
    t->p = (uintptr_t)res;
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    ID3D11Resource_GetType(res, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    ID3D11Texture2D_GetDesc((ID3D11Texture2D*)res, &td);
    UINT mip = subres ? (td.MipLevels ? idx % td.MipLevels : 0) : idx;
    t->w = td.Width >> mip; t->h = td.Height >> mip;
    if (!t->w) t->w = 1;
    if (!t->h) t->h = 1;
    t->fmt = (unsigned)td.Format;
    t->mips = td.MipLevels;
    t->stg = td.Usage == D3D11_USAGE_STAGING;
}

int gatherDraw(ID3D11DeviceContext* c, CEv* e, const CcCfg* cf, UINT cnt) {   // 1 = recorded, 0 = not interesting (no target / filtered out), -1 = fault
    __try {
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rtv, nullptr);
        if (!rtv) return 0;
        D3D11_RENDER_TARGET_VIEW_DESC d;
        memset(&d, 0, sizeof d);
        ID3D11RenderTargetView_GetDesc(rtv, &d);
        UINT mip = 0;
        if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) mip = d.Texture2D.MipSlice;
        else if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) mip = d.Texture2DArray.MipSlice;
        ID3D11Resource* res = nullptr;
        ID3D11RenderTargetView_GetResource(rtv, &res);
        if (res) { texOf(res, mip, false, &e->dst); ID3D11Resource_Release(res); }
        ID3D11RenderTargetView_Release(rtv);
        if (!dstOk(cf, e->dst)) return 0;
        if (cf->hasMaxv && cnt > cf->maxv) return 0;
        e->ctx = ID3D11DeviceContext_GetType(c) == D3D11_DEVICE_CONTEXT_IMMEDIATE ? 0 : 1;
        UINT nvp = 1;
        D3D11_VIEWPORT vp;
        memset(&vp, 0, sizeof vp);
        ID3D11DeviceContext_RSGetViewports(c, &nvp, &vp);
        if (nvp >= 1) { e->hasVp = true; e->vp[0] = vp.TopLeftX; e->vp[1] = vp.TopLeftY; e->vp[2] = vp.Width; e->vp[3] = vp.Height; }
        ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, nullptr};
        ID3D11DeviceContext_PSGetShaderResources(c, 0, 4, sv);
        for (int i = 0; i < 4; i++) {
            if (!sv[i]) continue;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd;
            memset(&sd, 0, sizeof sd);
            ID3D11ShaderResourceView_GetDesc(sv[i], &sd);
            UINT sm = 0;
            if (sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) sm = sd.Texture2D.MostDetailedMip;
            else if (sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) sm = sd.Texture2DArray.MostDetailedMip;
            ID3D11Resource* sr = nullptr;
            ID3D11ShaderResourceView_GetResource(sv[i], &sr);
            if (sr) { texOf(sr, sm, false, &e->src[i]); ID3D11Resource_Release(sr); }
            ID3D11ShaderResourceView_Release(sv[i]);
        }
        if (cf->srvmin) {
            bool any = false;
            for (int i = 0; i < 4; i++) any = any || (e->src[i].p && e->src[i].w >= cf->srvmin);
            if (!any) return 0;
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int gatherCopy(ID3D11DeviceContext* c, ID3D11Resource* dst, UINT dsub, ID3D11Resource* src, UINT ssub, const D3D11_BOX* box, CEv* e, const CcCfg* cf) {   // the resources are the call's own arguments: no reference is taken
    __try {
        texOf(dst, dsub, true, &e->dst);
        if (!dstOk(cf, e->dst)) return 0;
        texOf(src, ssub, true, &e->src[0]);
        if (box) { e->hasBox = true; e->box[0] = box->left; e->box[1] = box->top; e->box[2] = box->front; e->box[3] = box->right; e->box[4] = box->bottom; e->box[5] = box->back; }
        e->ctx = ID3D11DeviceContext_GetType(c) == D3D11_DEVICE_CONTEXT_IMMEDIATE ? 0 : 1;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void ccFault() { ccSet(CC_OFF); g_cc_fault = true; }   // logged by the Present thread
void ccDraw(ID3D11DeviceContext* c, int m, UINT cnt, UINT inst) {
    CEv e;
    memset(&e, 0, sizeof e);
    e.seq = g_cc_seq.fetch_add(1, std::memory_order_relaxed) + 1;   // numbered before any filter
    const CcCfg* cf = g_cc_cfg.load(std::memory_order_acquire);
    int r = gatherDraw(c, &e, cf, cnt);
    if (r < 0) { ccFault(); return; }
    if (r == 0) return;
    e.m = (unsigned char)m; e.cnt = cnt; e.inst = inst; e.n = 1;
    ccAdd(e, cf);
}
void ccCopy(ID3D11DeviceContext* c, int m, ID3D11Resource* dst, UINT dsub, UINT dx, UINT dy, ID3D11Resource* src, UINT ssub, const D3D11_BOX* box) {
    CEv e;
    memset(&e, 0, sizeof e);
    e.seq = g_cc_seq.fetch_add(1, std::memory_order_relaxed) + 1;
    const CcCfg* cf = g_cc_cfg.load(std::memory_order_acquire);
    int r = gatherCopy(c, dst, dsub, src, ssub, box, &e, cf);
    if (r < 0) { ccFault(); return; }
    if (r == 0) return;
    e.m = (unsigned char)m; e.dx = dx; e.dy = dy; e.n = 1;
    ccAdd(e, cf);
}
// one overload per hooked method (the argument types tell them apart); DrawIndexed / DrawIndexedInstanced call ccDraw themselves
inline void ccRec(ID3D11DeviceContext* c, UINT vc, UINT sv) { (void)sv; ccDraw(c, M_D, vc, 0); }
inline void ccRec(ID3D11DeviceContext* c, UINT vc, UINT ni, UINT sv, UINT si) { (void)sv; (void)si; ccDraw(c, M_DINST, vc, ni); }
inline void ccRec(ID3D11DeviceContext* c, ID3D11Resource* dst, ID3D11Resource* src) { ccCopy(c, M_CR, dst, 0, 0, 0, src, 0, nullptr); }
inline void ccRec(ID3D11DeviceContext* c, ID3D11Resource* dst, UINT dsub, UINT dx, UINT dy, UINT dz, ID3D11Resource* src, UINT ssub, const D3D11_BOX* box) { (void)dz; ccCopy(c, M_CSR, dst, dsub, dx, dy, src, ssub, box); }
inline void ccRec(ID3D11DeviceContext* c, ID3D11Resource* dst, UINT dsub, ID3D11Resource* src, UINT ssub, DXGI_FORMAT f) { (void)f; ccCopy(c, M_RS, dst, dsub, 0, 0, src, ssub, nullptr); }
inline void ccRec(ID3D11DeviceContext*, UINT, UINT, UINT) {}   // Dispatch: not part of the census

// ---- compose rules (`composerule`): a matching compositing call can be skipped and / or its source texture copied into a texture of ours for the recorder ----
// The grab copy goes down the normal vtable with t_fwd set, so no hook of the chain re-enters the rules. Immediate context only: on a deferred context a match is only counted.
const int MAXR = 6;
struct CRule { int id, act, meth, gp, srcslot; bool hasVp, hasAt, hasSrc; unsigned dw, dh, sw, sh, atx, aty; float vp[4]; };   // act: bit 0 = skip, bit 1 = grab; meth: M_* or -1 = any
struct CRules { int n; CRule r[MAXR]; unsigned mask; };   // mask: bit M_* = some rule is interested in that method
std::atomic<const CRules*> g_crules{nullptr};   // immutable, never freed (a hook may still read it)
struct RCnt { std::atomic<unsigned> matched, skipped, grabbed, deferred, failed; };
RCnt g_rc[MAXR + 1];
std::atomic<bool> g_roff[MAXR + 1], g_rdefLog[MAXR + 1];   // g_roff: the rule was switched off after its grab texture could not be created
struct Grab { ID3D11Texture2D* tex; ID3D11Device* dev; UINT w, h; DXGI_FORMAT f; unsigned frame; };   // raw pointers on purpose: nothing is Released at process exit / DLL unload (the device may be gone by then); the texture holds its device
struct RLast { uintptr_t p; unsigned w, h, fmt; };
Grab g_grab[4];                        // index gp 1..3
bool g_gh_owned[4] = {false, false, false, false};   // g_rmu: the slot's texture is gphide's (a rule edit must not drop it)
RLast g_rlast[MAXR + 1];
std::mutex g_rmu;                      // memory only: the grab slots, the last-source notes. The only COM calls made while it is held are AddRef on OUR texture (a counter bump that keeps the slot's texture alive for the reader)
std::atomic<bool> g_rule_fault{false};
std::atomic<bool> g_rr_pending{false};
const CRules* g_rr_wanted = nullptr;   // g_imu: rules waiting for the Present thread to install the hooks

bool methodByName(const std::string& n, int* m) {
    static const struct { const char* n; int m; } t[] = {{"Draw", M_D}, {"DrawInstanced", M_DINST}, {"DrawIndexed", M_DI}, {"DrawIndexedInstanced", M_DII}, {"CopyResource", M_CR}, {"CopySubresourceRegion", M_CSR}, {"any", -1}};
    for (auto& e : t) if (n == e.n) { *m = e.m; return true; }
    return false;
}
bool numList(const std::string& v, int n, double* out) {   // n comma separated finite numbers
    std::vector<std::string> p = splitOn(v, ",");
    if ((int)p.size() != n || (int)std::count(v.begin(), v.end(), ',') != n - 1) return false;
    for (int i = 0; i < n; i++) { char* end = nullptr; out[i] = strtod(p[i].c_str(), &end); if (!end || *end || p[i].empty() || !std::isfinite(out[i])) return false; }
    return true;
}
// text = one rule per line: `<id 1-6> <skip|grab|skipgrab> method=.. dst=WxH [vp=x,y,w,h] [at=x,y] [src=WxH] [srcslot=0-3] [gp=1-3]`. A repeated id: the last line wins. All or nothing.
bool parseRules(const std::string& text, CRules* out, std::string& err) {
    memset(out, 0, sizeof *out);
    CRule byId[MAXR + 1];
    bool have[MAXR + 1] = {false};
    int ln = 0;
    for (const std::string& line : splitOn(text, "\n")) {
        ln++;
        std::vector<std::string> tk = splitOn(line, " \t\r");
        if (tk.empty()) continue;
        const std::string at = "line " + std::to_string(ln) + ": ";
        CRule r;
        memset(&r, 0, sizeof r);
        r.meth = -2; r.gp = 0;
        unsigned long id = 0;
        if (tk.size() < 2 || !numTok(tk[0], MAXR, &id) || id < 1) { err = at + "needs `<id 1-6> <skip|grab|skipgrab> method=.. dst=WxH ...`"; return false; }
        r.id = (int)id;
        if (tk[1] == "skip") r.act = 1; else if (tk[1] == "grab") r.act = 2; else if (tk[1] == "skipgrab") r.act = 3;
        else { err = at + "the action must be skip, grab or skipgrab, not '" + tk[1] + "'"; return false; }
        bool hasDst = false, seen[7] = {false};
        static const char* const keys[7] = {"method", "dst", "vp", "at", "src", "srcslot", "gp"};
        for (size_t i = 2; i < tk.size(); i++) {
            const std::string& t = tk[i];
            size_t eq = t.find('=');
            if (eq == std::string::npos || eq == 0 || eq + 1 >= t.size()) { err = at + "'" + t + "' is not key=value"; return false; }
            const std::string k = t.substr(0, eq), v = t.substr(eq + 1);
            int ki = -1;
            for (int q = 0; q < 7; q++) if (k == keys[q]) ki = q;
            if (ki < 0) { err = at + "unknown key '" + k + "' (method, dst, vp, at, src, srcslot, gp)"; return false; }
            if (seen[ki]) { err = at + "key '" + k + "' given twice"; return false; }
            seen[ki] = true;
            unsigned long x = 0;
            double d[4];
            if (ki == 0) { if (!methodByName(v, &r.meth)) { err = at + "method must be Draw, DrawInstanced, DrawIndexed, DrawIndexedInstanced, CopyResource, CopySubresourceRegion or any, not '" + v + "'"; return false; } }
            else if (ki == 1) { if (!sizeTok(v, &r.dw, &r.dh)) { err = at + "dst needs WxH, not '" + v + "'"; return false; } hasDst = true; }
            else if (ki == 2) { if (!numList(v, 4, d)) { err = at + "vp needs x,y,w,h, not '" + v + "'"; return false; } for (int q = 0; q < 4; q++) r.vp[q] = (float)d[q]; r.hasVp = true; }
            else if (ki == 3) { if (!numList(v, 2, d) || d[0] < 0 || d[1] < 0 || d[0] > 16384 || d[1] > 16384 || d[0] != std::floor(d[0]) || d[1] != std::floor(d[1])) { err = at + "at needs x,y (whole pixels), not '" + v + "'"; return false; } r.atx = (unsigned)d[0]; r.aty = (unsigned)d[1]; r.hasAt = true; }
            else if (ki == 4) { if (!sizeTok(v, &r.sw, &r.sh)) { err = at + "src needs WxH, not '" + v + "'"; return false; } r.hasSrc = true; }
            else if (ki == 5) { if (!numTok(v, 3, &x)) { err = at + "srcslot needs 0..3, not '" + v + "'"; return false; } r.srcslot = (int)x; }
            else { if (!numTok(v, 3, &x) || x < 1) { err = at + "gp needs 1..3, not '" + v + "'"; return false; } r.gp = (int)x; }
        }
        if (r.meth == -2) { err = at + "method= is required"; return false; }
        if (!hasDst) { err = at + "dst=WxH is required"; return false; }
        if ((r.act & 2) && !r.gp) { err = at + "grab / skipgrab need gp=1..3"; return false; }
        const bool drawM = r.meth < 0 || r.meth < M_CR, copyM = r.meth < 0 || r.meth >= M_CR;
        if (r.hasVp && !drawM) { err = at + "vp= only fits Draw-class methods (or any)"; return false; }
        if (r.hasAt && r.meth != M_CSR && r.meth != -1) { err = at + "at= only fits CopySubresourceRegion (or any)"; return false; }
        if (r.srcslot && !drawM) { err = at + "srcslot= only fits Draw-class methods (or any)"; return false; }
        (void)copyM;
        byId[r.id] = r; have[r.id] = true;
    }
    for (int id = 1; id <= MAXR; id++) {
        if (!have[id]) continue;
        const CRule& r = byId[id];
        out->r[out->n++] = r;
        out->mask |= r.meth < 0 ? ((1u << M_DI) | (1u << M_DII) | (1u << M_D) | (1u << M_DINST) | (1u << M_CR) | (1u << M_CSR)) : (1u << r.meth);
    }
    return true;
}

struct RG { CTex dst; bool hasVp, haveSrc; float vp[4]; CTex src[4]; UINT ssub[4]; ID3D11Resource* sres[4]; int ctx; };   // what a call looks like; the Draw-class sources are only read once a rule matched on everything else (rgSrc); sres = the references taken for them (rgRelease)
void rgRelease(RG* g) { for (int i = 0; i < 4; i++) if (g->sres[i]) { ID3D11Resource_Release(g->sres[i]); g->sres[i] = nullptr; } }
int rgDraw(ID3D11DeviceContext* c, RG* g) {   // SEH leaf: 1 = filled (target + viewport), 0 = no colour target, -1 = fault
    __try {
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rtv, nullptr);
        if (!rtv) return 0;
        D3D11_RENDER_TARGET_VIEW_DESC d;
        memset(&d, 0, sizeof d);
        ID3D11RenderTargetView_GetDesc(rtv, &d);
        UINT mip = 0;
        if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) mip = d.Texture2D.MipSlice;
        else if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) mip = d.Texture2DArray.MipSlice;
        ID3D11Resource* res = nullptr;
        ID3D11RenderTargetView_GetResource(rtv, &res);
        if (res) { texOf(res, mip, false, &g->dst); ID3D11Resource_Release(res); }
        ID3D11RenderTargetView_Release(rtv);
        g->ctx = ID3D11DeviceContext_GetType(c) == D3D11_DEVICE_CONTEXT_IMMEDIATE ? 0 : 1;
        UINT nvp = 1;
        D3D11_VIEWPORT vp;
        memset(&vp, 0, sizeof vp);
        ID3D11DeviceContext_RSGetViewports(c, &nvp, &vp);
        if (nvp >= 1) { g->hasVp = true; g->vp[0] = vp.TopLeftX; g->vp[1] = vp.TopLeftY; g->vp[2] = vp.Width; g->vp[3] = vp.Height; }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int rgSrc(ID3D11DeviceContext* c, RG* g) {   // SEH leaf: the pixel-shader resources 0..3 of a Draw-class call; 1 = read, -1 = fault
    __try {
        ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, nullptr};
        ID3D11DeviceContext_PSGetShaderResources(c, 0, 4, sv);
        for (int i = 0; i < 4; i++) {
            if (!sv[i]) continue;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd;
            memset(&sd, 0, sizeof sd);
            ID3D11ShaderResourceView_GetDesc(sv[i], &sd);
            UINT sm = 0, slice = 0;
            if (sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) sm = sd.Texture2D.MostDetailedMip;
            else if (sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) { sm = sd.Texture2DArray.MostDetailedMip; slice = sd.Texture2DArray.FirstArraySlice; }
            ID3D11Resource* sr = nullptr;
            ID3D11ShaderResourceView_GetResource(sv[i], &sr);
            if (sr) { texOf(sr, sm, false, &g->src[i]); g->sres[i] = sr; g->ssub[i] = sm + slice * (g->src[i].mips ? g->src[i].mips : 1); }
            ID3D11ShaderResourceView_Release(sv[i]);
        }
        g->haveSrc = true;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int rgCopy(ID3D11DeviceContext* c, ID3D11Resource* dst, UINT dsub, ID3D11Resource* src, UINT ssub, RG* g) {   // SEH leaf; the resources are the call's own arguments
    __try {
        texOf(dst, dsub, true, &g->dst);
        texOf(src, ssub, true, &g->src[0]);
        g->ssub[0] = ssub;
        g->haveSrc = true;
        g->ctx = ID3D11DeviceContext_GetType(c) == D3D11_DEVICE_CONTEXT_IMMEDIATE ? 0 : 1;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool ruleMatches(const CRule& r, int m, const RG& g, UINT dx, UINT dy) {   // pure: everything but the source size (method, destination size, viewport, copy position)
    if (r.meth >= 0 && r.meth != m) return false;
    if (g.dst.stg || g.dst.w != r.dw || g.dst.h != r.dh) return false;   // a STAGING destination (read-back copies) is never a compositing step
    const bool copy = m >= M_CR;
    if (r.hasVp) {
        if (copy || !g.hasVp) return false;
        for (int i = 0; i < 4; i++) if (std::fabs(g.vp[i] - r.vp[i]) > 1.0f) return false;   // +-1 pixel
    }
    if (r.hasAt && (m != M_CSR || dx != r.atx || dy != r.aty)) return false;
    return true;
}
bool ruleSrcOk(const CRule& r, int m, const RG& g) {   // pure: the source-size condition (g.src must have been read)
    if (!r.hasSrc) return true;
    const CTex& s = m >= M_CR ? g.src[0] : g.src[r.srcslot];
    return s.p && s.w == r.sw && s.h == r.sh;
}

struct GrabIO { ID3D11Texture2D* cur; ID3D11Device* curDev; UINT curW, curH; DXGI_FORMAT curF; ID3D11Texture2D* tex; ID3D11Device* dev; UINT w, h; DXGI_FORMAT f; bool created; };   // cur* in (the slot's texture, one reference taken for us); tex* out (one reference for the caller)
// SEH leaf, no lock, no object with a destructor: copy the whole subresource `ssub` of src into our texture (made here when the slot's does not fit). 1 = copied, 0 = not grabbable, -2 = our texture could not be created, -1 = fault; the caller sets t_fwd around it.
int grabCopy(ID3D11DeviceContext* c, ID3D11Resource* src, UINT ssub, GrabIO* io) {
    __try {
        D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        ID3D11Resource_GetType(src, &dim);
        if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return 0;
        D3D11_TEXTURE2D_DESC sd;
        memset(&sd, 0, sizeof sd);
        ID3D11Texture2D_GetDesc((ID3D11Texture2D*)src, &sd);
        if (sd.SampleDesc.Count > 1) return 0;
        const UINT mip = sd.MipLevels ? ssub % sd.MipLevels : 0;
        const UINT w = sd.Width >> mip ? sd.Width >> mip : 1, h = sd.Height >> mip ? sd.Height >> mip : 1;
        ID3D11Device* dev = nullptr;
        ID3D11DeviceContext_GetDevice(c, &dev);
        if (!dev) return 0;
        ID3D11Texture2D* use = nullptr;
        io->created = false;
        if (io->cur && io->curDev == dev && io->curW == w && io->curH == h && io->curF == sd.Format) { use = io->cur; ID3D11Texture2D_AddRef(use); }
        else {
            D3D11_TEXTURE2D_DESC td;
            memset(&td, 0, sizeof td);
            td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = sd.Format; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, nullptr, &use)) || !use) { ID3D11Device_Release(dev); return -2; }
            io->created = true;
        }
        ID3D11DeviceContext_CopySubresourceRegion(c, (ID3D11Resource*)use, 0, 0, 0, 0, src, ssub, nullptr);
        io->tex = use; io->dev = dev; io->w = w; io->h = h; io->f = sd.Format;
        ID3D11Device_Release(dev);   // the texture keeps its device alive; dev stays only as an identity
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int grabInto(ID3D11DeviceContext* c, ID3D11Resource* sr, UINT sub, int gp) {   // see grabCopy; also publishes the texture in the gp slot
    GrabIO io;
    memset(&io, 0, sizeof io);
    {
        std::lock_guard<std::mutex> l(g_rmu);
        Grab& s = g_grab[gp];
        if (s.tex) { io.cur = s.tex; ID3D11Texture2D_AddRef(io.cur); io.curDev = s.dev; io.curW = s.w; io.curH = s.h; io.curF = s.f; }
    }
    t_fwd = true;
    int r = grabCopy(c, sr, sub, &io);
    t_fwd = false;
    if (io.cur) ID3D11Texture2D_Release(io.cur);
    if (r != 1) return r;
    ID3D11Texture2D* old = nullptr;
    {
        std::lock_guard<std::mutex> l(g_rmu);
        Grab& s = g_grab[gp];
        if (io.created) { old = s.tex; s = Grab{io.tex, io.dev, io.w, io.h, io.f, g_frame.load()}; }   // the slot takes the creation reference
        else { s.frame = g_frame.load(); old = io.tex; }                                               // the slot's texture was reused: give back the extra reference
    }
    if (old) ID3D11Texture2D_Release(old);
    return 1;
}
void ruleFault() {
    g_crules.store(nullptr, std::memory_order_release);
    ccHot();
    if (!g_rule_fault.exchange(true)) logf("composerule: exception while matching a call: all rules switched off for this session");
}
int ruleImpl(ID3D11DeviceContext* c, int m, const CRules* rs, ID3D11Resource* dst, UINT dsub, UINT dx, UINT dy, ID3D11Resource* src, UINT ssub) {   // 1 = skip the call, 0 = forward it, -1 = fault
    try {
        const bool copy = m >= M_CR;
        RG g;
        memset(&g, 0, sizeof g);
        int gr = copy ? rgCopy(c, dst, dsub, src, ssub, &g) : rgDraw(c, &g);
        if (gr < 0) { rgRelease(&g); return -1; }
        if (gr == 0) return 0;
        bool skip = false;
        int fault = 0;
        for (int i = 0; i < rs->n && !fault; i++) {
            const CRule& r = rs->r[i];
            if (g_roff[r.id].load(std::memory_order_relaxed) || !ruleMatches(r, m, g, dx, dy)) continue;
            if (!g.haveSrc && rgSrc(c, &g) < 0) { fault = 1; break; }   // first rule that fits so far: now (and only now) read the pixel-shader resources
            if (!ruleSrcOk(r, m, g)) continue;
            RCnt& k = g_rc[r.id];
            k.matched++;
            const int sl = copy ? 0 : r.srcslot;
            {
                std::lock_guard<std::mutex> l(g_rmu);
                g_rlast[r.id] = RLast{g.src[sl].p, g.src[sl].w, g.src[sl].h, g.src[sl].fmt};
            }
            if (g.ctx) {   // a deferred context: counted, never acted on
                k.deferred++;
                if (!g_rdefLog[r.id].exchange(true)) logf("composerule: id=%d matched a call on a DEFERRED context: only counted (skip / grab work on the immediate context only)", r.id);
                continue;
            }
            if (r.act & 2) {
                ID3D11Resource* sr = copy ? src : g.sres[sl];
                int gres = sr ? grabInto(c, sr, g.ssub[sl], r.gp) : 0;
                if (gres == 1) k.grabbed++;
                else if (gres == -1) fault = 1;
                else {
                    k.failed++;
                    if (gres == -2) { g_roff[r.id] = true; logf("composerule: id=%d: the grab texture (%ux%u format %u) could not be created: this rule is switched off", r.id, g.src[sl].w, g.src[sl].h, g.src[sl].fmt); }
                }
            }
            if (r.act & 1) { k.skipped++; skip = true; }
        }
        rgRelease(&g);
        return fault ? -1 : (skip ? 1 : 0);
    } catch (...) { return -1; }
}
// the hook side: true = swallow the call. One entry per hooked method; the pack overloads below tell the methods apart by their argument lists (like ccRec).
inline bool ruleGo(ID3D11DeviceContext* c, int m, ID3D11Resource* dst, UINT dsub, UINT dx, UINT dy, ID3D11Resource* src, UINT ssub) {
    const CRules* rs = g_crules.load(std::memory_order_acquire);
    if (!rs || !((rs->mask >> m) & 1) || g_dead.load(std::memory_order_relaxed)) return false;
    int r = ruleImpl(c, m, rs, dst, dsub, dx, dy, src, ssub);
    if (r < 0) { ruleFault(); return false; }
    return r == 1;
}
// (DrawIndexed / DrawIndexedInstanced hooks call ruleGo themselves)
inline bool ruleRec(ID3D11DeviceContext* c, UINT vc, UINT sv) { (void)vc; (void)sv; return ruleGo(c, M_D, nullptr, 0, 0, 0, nullptr, 0); }
inline bool ruleRec(ID3D11DeviceContext* c, UINT vc, UINT ni, UINT sv, UINT si) { (void)vc; (void)ni; (void)sv; (void)si; return ruleGo(c, M_DINST, nullptr, 0, 0, 0, nullptr, 0); }
inline bool ruleRec(ID3D11DeviceContext* c, ID3D11Resource* dst, ID3D11Resource* src) { return ruleGo(c, M_CR, dst, 0, 0, 0, src, 0); }
inline bool ruleRec(ID3D11DeviceContext* c, ID3D11Resource* dst, UINT dsub, UINT dx, UINT dy, UINT dz, ID3D11Resource* src, UINT ssub, const D3D11_BOX* box) { (void)dz; (void)box; return ruleGo(c, M_CSR, dst, dsub, dx, dy, src, ssub); }
inline bool ruleRec(ID3D11DeviceContext*, UINT, UINT, UINT) { return false; }   // Dispatch: no rule fits it
inline bool ruleRec(ID3D11DeviceContext* c, ID3D11Resource* dst, UINT dsub, ID3D11Resource* src, UINT ssub, DXGI_FORMAT f) { (void)c; (void)dst; (void)dsub; (void)src; (void)ssub; (void)f; return false; }   // ResolveSubresource: no rule fits it

void ccHot() { g_cc_hot.store((g_cc_state.load() == CC_REC ? 1 : 0) | (g_crules.load() ? 2 : 0) | ghBits() | (g_fd_on.load(std::memory_order_relaxed) ? 16 : 0)); }

// ---- the log (Present thread; no lock of ours is held while logging, mainLetter takes g_mm for a moment) ----
const char* const kFmtNames[100] = {   // index = DXGI_FORMAT value
    "UNKNOWN", "R32G32B32A32_TYPELESS", "R32G32B32A32_FLOAT", "R32G32B32A32_UINT", "R32G32B32A32_SINT", "R32G32B32_TYPELESS", "R32G32B32_FLOAT", "R32G32B32_UINT", "R32G32B32_SINT",
    "R16G16B16A16_TYPELESS", "R16G16B16A16_FLOAT", "R16G16B16A16_UNORM", "R16G16B16A16_UINT", "R16G16B16A16_SNORM", "R16G16B16A16_SINT", "R32G32_TYPELESS", "R32G32_FLOAT", "R32G32_UINT", "R32G32_SINT",
    "R32G8X24_TYPELESS", "D32_FLOAT_S8X24_UINT", "R32_FLOAT_X8X24_TYPELESS", "X32_TYPELESS_G8X24_UINT", "R10G10B10A2_TYPELESS", "R10G10B10A2_UNORM", "R10G10B10A2_UINT", "R11G11B10_FLOAT",
    "R8G8B8A8_TYPELESS", "R8G8B8A8_UNORM", "R8G8B8A8_UNORM_SRGB", "R8G8B8A8_UINT", "R8G8B8A8_SNORM", "R8G8B8A8_SINT", "R16G16_TYPELESS", "R16G16_FLOAT", "R16G16_UNORM", "R16G16_UINT", "R16G16_SNORM", "R16G16_SINT",
    "R32_TYPELESS", "D32_FLOAT", "R32_FLOAT", "R32_UINT", "R32_SINT", "R24G8_TYPELESS", "D24_UNORM_S8_UINT", "R24_UNORM_X8_TYPELESS", "X24_TYPELESS_G8_UINT", "R8G8_TYPELESS", "R8G8_UNORM", "R8G8_UINT", "R8G8_SNORM", "R8G8_SINT",
    "R16_TYPELESS", "R16_FLOAT", "D16_UNORM", "R16_UNORM", "R16_UINT", "R16_SNORM", "R16_SINT", "R8_TYPELESS", "R8_UNORM", "R8_UINT", "R8_SNORM", "R8_SINT", "A8_UNORM", "R1_UNORM", "R9G9B9E5_SHAREDEXP", "R8G8_B8G8_UNORM", "G8R8_G8B8_UNORM",
    "BC1_TYPELESS", "BC1_UNORM", "BC1_UNORM_SRGB", "BC2_TYPELESS", "BC2_UNORM", "BC2_UNORM_SRGB", "BC3_TYPELESS", "BC3_UNORM", "BC3_UNORM_SRGB", "BC4_TYPELESS", "BC4_UNORM", "BC4_SNORM", "BC5_TYPELESS", "BC5_UNORM", "BC5_SNORM",
    "B5G6R5_UNORM", "B5G5R5A1_UNORM", "B8G8R8A8_UNORM", "B8G8R8X8_UNORM", "R10G10B10_XR_BIAS_A2_UNORM", "B8G8R8A8_TYPELESS", "B8G8R8A8_UNORM_SRGB", "B8G8R8X8_TYPELESS", "B8G8R8X8_UNORM_SRGB", "BC6H_TYPELESS", "BC6H_UF16", "BC6H_SF16",
    "BC7_TYPELESS", "BC7_UNORM", "BC7_UNORM_SRGB"};
static_assert(sizeof kFmtNames / sizeof *kFmtNames == 100 && DXGI_FORMAT_BC7_UNORM_SRGB == 99, "kFmtNames covers DXGI formats 0..99");
const char* fmtName(unsigned f, char* b, size_t n) {
    if (f < 100 && kFmtNames[f]) return kFmtNames[f];
    snprintf(b, n, "fmt%u", f);
    return b;
}
char mainLetter(uintptr_t p) {   // the letter `skipdraw main rt:` gave this target in the current one-second window (0 = not a target of that diagnostic)
    if (!p) return 0;
    std::lock_guard<std::mutex> l(g_mm);
    for (int i = 0; i < g_ms.nrts; i++) if (g_ms.rts[i].rt == p) return (char)('A' + i);
    return 0;
}
int texText(char* b, size_t n, const char* key, const CTex& t) {   // "key=ABCDEF 960x540 R8G8B8A8_UNORM"
    char f[24];
    return snprintf(b, n, "%s=%06X %ux%u %s", key, (unsigned)(t.p & 0xFFFFFF), t.w, t.h, fmtName(t.fmt, f, sizeof f));
}
int srcText(char* b, size_t n, const CTex& t) {   // "ABCDEF:960x540:R8G8B8A8_UNORM"
    char f[24];
    return snprintf(b, n, "%06X:%ux%u:%s", (unsigned)(t.p & 0xFFFFFF), t.w, t.h, fmtName(t.fmt, f, sizeof f));
}
int evText(char* b, size_t n, const CEv& e) {   // one event in a stage line: "#12 vp=0,0,960,540 s0=.. s1=.." or "#12 @960,0 src=.."
    int k = snprintf(b, n, "#%u ", e.seq);
    if (e.m == M_CR || e.m == M_CSR || e.m == M_RS) {
        if (e.m == M_CSR) k += snprintf(b + k, n - k, "@%u,%u ", e.dx, e.dy);
        k += snprintf(b + k, n - k, "src=");
        k += srcText(b + k, n - k, e.src[0]);
    } else {
        if (e.hasVp) k += snprintf(b + k, n - k, "vp=%g,%g,%g,%g", e.vp[0], e.vp[1], e.vp[2], e.vp[3]); else k += snprintf(b + k, n - k, "vp=-");
        for (int s = 0; s < 4 && k > 0 && k < (int)n - 60; s++) if (e.src[s].p) { k += snprintf(b + k, n - k, " s%d=", s); k += srcText(b + k, n - k, e.src[s]); }
    }
    return k;
}
void ccFlush(const CcBuf* b, int frame, int frames, int label, const CcCfg* cf) {
    char l[512];
    int k = snprintf(l, sizeof l, "composecensus: label=%d frame %d/%d events=%u dests:", label, frame, frames, b->total);
    for (int d = 0; d < b->nd && k > 0 && k < (int)sizeof l - 60; d++) { char f[24]; k += snprintf(l + k, sizeof l - k, " %ux%u:%s x%u", b->dest[d].w, b->dest[d].h, fmtName(b->dest[d].fmt, f, sizeof f), b->dest[d].n); }
    if (b->destOther && k > 0 && k < (int)sizeof l - 24) k += snprintf(l + k, sizeof l - k, " +%u in other dests", b->destOther);
    if (k > 0 && k < (int)sizeof l - 24) snprintf(l + k, sizeof l - k, " all=%u", b->all);
    logf("%s", l);
    k = 0;   // the first event (that passed the filters) into each destination texture
    for (int i = 0; i < b->nf; i++) {
        char f[24];
        if (k == 0) k = snprintf(l, sizeof l, "composecensus: f%d first:", frame);
        k += snprintf(l + k, sizeof l - k, " %06X:%ux%u:%s=#%u", (unsigned)(b->first[i].p & 0xFFFFFF), b->first[i].w, b->first[i].h, fmtName(b->first[i].fmt, f, sizeof f), b->first[i].seq);
        if (k > (int)sizeof l - 90 || i + 1 == b->nf) { logf("%s", l); k = 0; }
    }
    static const char* const kK[5] = {"dst", "s0", "s1", "s2", "s3"};
    for (int i = 0; i < b->n; i++) {
        const CEv& e = b->ev[i];
        char f[24];
        if (cf->stage) {
            const CStageX& s = b->st[i];
            unsigned n = 0;
            for (int m = 0; m < M_COUNT; m++) n += s.nm[m];
            char fi[200], la[200];
            evText(fi, sizeof fi, e); evText(la, sizeof la, s.last);
            k = snprintf(l, sizeof l, "composecensus: f%d stage #%u-#%u ", frame, e.seq, s.seq1);
            k += texText(l + k, sizeof l - k, "dst", e.dst);
            k += snprintf(l + k, sizeof l - k, " n=%u first{%s} last{%s} by:", n, fi, la);
            for (int m = 0; m < M_COUNT && k > 0 && k < (int)sizeof l - 30; m++) if (s.nm[m]) k += snprintf(l + k, sizeof l - k, " %s=%u", kM[m].name, s.nm[m]);
            logf("%s", l);
            continue;
        }
        k = snprintf(l, sizeof l, "composecensus: f%d #%u %s/%s ", frame, e.seq, kM[e.m].name, e.ctx ? "def" : "imm");
        if (e.m == M_CR || e.m == M_CSR || e.m == M_RS) {
            k += texText(l + k, sizeof l - k, "dst", e.dst);
            if (e.m == M_CSR) k += snprintf(l + k, sizeof l - k, " @%u,%u ", e.dx, e.dy); else k += snprintf(l + k, sizeof l - k, " @- ");
            k += texText(l + k, sizeof l - k, "src", e.src[0]);
            if (e.hasBox) k += snprintf(l + k, sizeof l - k, " box=%u,%u,%u,%u,%u,%u", e.box[0], e.box[1], e.box[2], e.box[3], e.box[4], e.box[5]); else k += snprintf(l + k, sizeof l - k, " box=-");
        } else {
            k += texText(l + k, sizeof l - k, "rt", e.dst);
            if (e.hasVp) k += snprintf(l + k, sizeof l - k, " vp=%g,%g,%g,%g", e.vp[0], e.vp[1], e.vp[2], e.vp[3]); else k += snprintf(l + k, sizeof l - k, " vp=-");
            for (int s = 0; s < 4; s++) {
                if (e.src[s].p) k += snprintf(l + k, sizeof l - k, " s%d=%06X:%ux%u:%s", s, (unsigned)(e.src[s].p & 0xFFFFFF), e.src[s].w, e.src[s].h, fmtName(e.src[s].fmt, f, sizeof f));
                else k += snprintf(l + k, sizeof l - k, " s%d=-", s);
            }
            k += snprintf(l + k, sizeof l - k, " v=%u", e.cnt);
            if (e.m == M_DII || e.m == M_DINST) k += snprintf(l + k, sizeof l - k, " i=%u", e.inst);
        }
        k += snprintf(l + k, sizeof l - k, " x%u", e.n);
        for (int s = 0; s < 5 && k > 0 && k < (int)sizeof l - 24; s++) {   // the same letters as `skipdraw main rt:` for the destination and the sources
            char L = mainLetter(s == 0 ? e.dst.p : e.src[s - 1].p);
            if (L) k += snprintf(l + k, sizeof l - k, " main:%s=%c", kK[s], L);
        }
        logf("%s", l);
    }
    if (b->trunc) logf("composecensus: f%d truncated: %u more %s(s) not listed (%d lines a frame at most)", frame, b->trunc, cf->stage ? "stage" : "event", cf->lines);
}

// ---- targets: every distinct function the draw slots point to. Strategy A = the d3d11.dll thunk (decoded, forwarded by emulation); strategy B = a generic inline detour with a trampoline; a target's kind is fixed before its patch is written ----
enum { K_NONE = 0, K_A = 1, K_B = 2 };
const int MAXTG = 8;
struct Tg { int kind = K_NONE; Th th; void* tramp = nullptr; mutable std::atomic<unsigned> hits{0}; /* watched calls this target decided */ };
Tg g_tg[MAXTG];

typedef void(STDMETHODCALLTYPE* DIFn)(ID3D11DeviceContext*, UINT, UINT, INT);
typedef void(STDMETHODCALLTYPE* DIIFn)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
typedef void(*ImplDI)(void*, UINT, UINT, INT);
typedef void(*ImplDII)(void*, UINT, UINT, UINT, INT, UINT);
inline void fwdDI(const Tg& t, ID3D11DeviceContext* c, UINT ic, UINT sl, INT bv) {
    if (t.kind == K_B) ((DIFn)t.tramp)(c, ic, sl, bv);                                  // strategy B: the original function, `this` untouched
    else (*(ImplDI*)((char*)c + t.th.k1))((char*)c + t.th.k2, ic, sl, bv);              // strategy A: exactly what the d3d11 thunk does
}
inline void fwdDII(const Tg& t, ID3D11DeviceContext* c, UINT ic, UINT ni, UINT sl, INT bv, UINT si) {
    if (t.kind == K_B) ((DIIFn)t.tramp)(c, ic, ni, sl, bv, si);
    else (*(ImplDII*)((char*)c + t.th.k1))((char*)c + t.th.k2, ic, ni, sl, bv, si);
}
// `framedump` (g_cc_hot bit 16): one draw call of the frame being dumped, counted by the size and identity of its render target (queryState: the same reads the watched-count path does); ic = 0 for Draw / DrawInstanced
void fdDraw(ID3D11DeviceContext* c, unsigned ic, const Rules* r) {
    Probe p;
    int ct = 0;
    if (!queryState(c, &p, &ct)) return;
    bool listed = false;
    if (ic && r) for (int i = 0; i < r->n; i++) if (r->counts[i] == ic) { listed = true; break; }
    try { flicker_draw(p.tw, p.th, p.rt, ic, listed); } catch (...) {}
}
inline void fdRec(ID3D11DeviceContext* c, UINT, UINT) { fdDraw(c, 0, nullptr); }                                  // Draw
inline void fdRec(ID3D11DeviceContext* c, UINT, UINT, UINT, UINT) { fdDraw(c, 0, nullptr); }                      // DrawInstanced
template <typename... A> inline void fdRec(ID3D11DeviceContext*, A...) {}                                          // CopyResource / CopySubresourceRegion / ResolveSubresource / Dispatch: not draws
// gphide (section "gopro hide" below): g_cc_hot bit 4 = learning (the hooks trace every immediate-context draw), bit 8 = locked (Draw / DrawInstanced are matched against the learned composite calls)
void ghDI(ID3D11DeviceContext* c);
bool ghDrawGo(ID3D11DeviceContext* c, int m, const Tg& t, UINT a0, UINT a1, UINT a2, UINT a3);   // Draw / DrawInstanced: trace (learning) or redirect (locked); true = the call was forwarded in there
void ghDispatch(ID3D11DeviceContext* c, UINT x, UINT y, UINT z);
inline bool ghRec(ID3D11DeviceContext* c, const Tg& t, UINT a, UINT b) { return ghDrawGo(c, M_D, t, a, b, 0, 0); }
inline bool ghRec(ID3D11DeviceContext* c, const Tg& t, UINT a, UINT b, UINT d, UINT e) { return ghDrawGo(c, M_DINST, t, a, b, d, e); }
inline bool ghRec(ID3D11DeviceContext* c, const Tg&, UINT x, UINT y, UINT z) { ghDispatch(c, x, y, z); return false; }
inline bool ghRec(ID3D11DeviceContext*, const Tg&, ID3D11Resource*, ID3D11Resource*) { return false; }
inline bool ghRec(ID3D11DeviceContext*, const Tg&, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*) { return false; }
inline bool ghRec(ID3D11DeviceContext*, const Tg&, ID3D11Resource*, UINT, ID3D11Resource*, UINT, DXGI_FORMAT) { return false; }

template <int I> void STDMETHODCALLTYPE hkDI(ID3D11DeviceContext* c, UINT ic, UINT sl, INT bv) {
    const Rules* r = g_rules.load(std::memory_order_acquire);
    const Tg& t = g_tg[I];
    const int hot = g_cc_hot.load(std::memory_order_relaxed);   // ONE load when neither the census nor a composerule is active
    const bool cc = (hot & 1) && !t_fwd;   // compose census: record, and keep a hook further down this call chain from recording it again
    const bool rl = (hot & 2) && !t_fwd;   // composerule: skip / grab
    const bool gl = (hot & 4) && !t_fwd;   // gphide learning: trace the call
    const bool fd = (hot & 16) && !t_fwd;  // framedump: count the call
    if (fd) fdDraw(c, ic, r);
    if (gl) ghDI(c);
    if (cc) ccDraw(c, M_DI, ic, 0);
    if (rl && ruleGo(c, M_DI, nullptr, 0, 0, 0, nullptr, 0)) return;
    if (r && ((r->mask >> (ic & 63)) & 1) && !t_fwd) {
        t.hits.fetch_add(1, std::memory_order_relaxed);
        if (guardedMatch(c, ic, 0, r)) return;
        t_fwd = true; fwdDI(t, c, ic, sl, bv); t_fwd = false;
        return;
    }
    if (cc || rl || gl || fd) { t_fwd = true; fwdDI(t, c, ic, sl, bv); t_fwd = false; return; }
    fwdDI(t, c, ic, sl, bv);
}
template <int I> void STDMETHODCALLTYPE hkDII(ID3D11DeviceContext* c, UINT ic, UINT ni, UINT sl, INT bv, UINT si) {
    const Rules* r = g_rules.load(std::memory_order_acquire);
    const Tg& t = g_tg[I];
    const int hot = g_cc_hot.load(std::memory_order_relaxed);
    const bool cc = (hot & 1) && !t_fwd;
    const bool rl = (hot & 2) && !t_fwd;
    const bool gl = (hot & 4) && !t_fwd;
    const bool fd = (hot & 16) && !t_fwd;
    if (fd) fdDraw(c, ic, r);
    if (gl) ghDI(c);
    if (cc) ccDraw(c, M_DII, ic, ni);
    if (rl && ruleGo(c, M_DII, nullptr, 0, 0, 0, nullptr, 0)) return;
    if (r && ((r->mask >> (ic & 63)) & 1) && !t_fwd) {
        t.hits.fetch_add(1, std::memory_order_relaxed);
        if (guardedMatch(c, ic, 1, r)) return;
        t_fwd = true; fwdDII(t, c, ic, ni, sl, bv, si); t_fwd = false;
        return;
    }
    if (cc || rl || gl || fd) { t_fwd = true; fwdDII(t, c, ic, ni, sl, bv, si); t_fwd = false; return; }
    fwdDII(t, c, ic, ni, sl, bv, si);
}
void* const kHkDI[MAXTG] = {(void*)&hkDI<0>, (void*)&hkDI<1>, (void*)&hkDI<2>, (void*)&hkDI<3>, (void*)&hkDI<4>, (void*)&hkDI<5>, (void*)&hkDI<6>, (void*)&hkDI<7>};
void* const kHkDII[MAXTG] = {(void*)&hkDII<0>, (void*)&hkDII<1>, (void*)&hkDII<2>, (void*)&hkDII<3>, (void*)&hkDII<4>, (void*)&hkDII<5>, (void*)&hkDII<6>, (void*)&hkDII<7>};

// compose census hooks: Draw, DrawInstanced, CopyResource, CopySubresourceRegion, ResolveSubresource, up to MAXPM distinct targets each; one template whose argument pack gives every hook its method's exact signature.
const int MAXPM = 6;
Tg g_ctg[M_COUNT - M_D][MAXPM];
template <typename... A> inline void fwdC(const Tg& t, ID3D11DeviceContext* c, A... a) {
    if (t.kind == K_B) ((void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, A...))t.tramp)(c, a...);
    else (*(void(**)(void*, A...))((char*)c + t.th.k1))((char*)c + t.th.k2, a...);
}
template <int M, int I, typename... A> void STDMETHODCALLTYPE hkC(ID3D11DeviceContext* c, A... a) {
    const Tg& t = g_ctg[M - M_D][I];
    const int hot = g_cc_hot.load(std::memory_order_relaxed);   // ONE load when neither the census nor a composerule is active
    if (hot && !t_fwd) {
        if ((hot & 16)) fdRec(c, a...);
        if ((hot & 1)) ccRec(c, a...);
        if ((hot & 2) && ruleRec(c, a...)) return;   // composerule: the call is swallowed
        if ((hot & 12) && ghRec(c, t, a...)) return;   // gphide: the call was redirected and forwarded in there
        t_fwd = true; fwdC(t, c, a...); t_fwd = false;
        return;
    }
    fwdC(t, c, a...);
}
#define CC_ROW(M, ...) {(void*)&hkC<M, 0, __VA_ARGS__>, (void*)&hkC<M, 1, __VA_ARGS__>, (void*)&hkC<M, 2, __VA_ARGS__>, (void*)&hkC<M, 3, __VA_ARGS__>, (void*)&hkC<M, 4, __VA_ARGS__>, (void*)&hkC<M, 5, __VA_ARGS__>}
void* const kHkC[M_COUNT - M_D][MAXPM] = {
    CC_ROW(M_D, UINT, UINT), CC_ROW(M_DINST, UINT, UINT, UINT, UINT), CC_ROW(M_CR, ID3D11Resource*, ID3D11Resource*),
    CC_ROW(M_CSR, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*), CC_ROW(M_RS, ID3D11Resource*, UINT, ID3D11Resource*, UINT, DXGI_FORMAT), CC_ROW(M_DISP, UINT, UINT, UINT)};
#undef CC_ROW

// ===================== gopro hide (gphide) =====================
// Hides the GoPro cells (viewports 1..3 of the monitor layout) from the screen while they are still recorded. LEARN finds the composite draws that put each viewport into the screen target; once the signature is stable (LOCKED) each cell's composite call is redirected into our own texture.
// Immediate context only; every state-changing D3D call is inside an SEH leaf; a fault latches g_dead (hooks only forward); our own D3D calls run with t_fwd set.
const int GH_NMAX = 3, GH_SCENEMIN = 16, GH_LOCK = 30, GH_RUNS = 1024, GH_CALLS = 128, GH_DISP = 512, GH_DISRC = 16, GH_LOST = 5, GH_FAST = 10, GH_NON = 256, GH_TRACE = 4, GH_REACH = 5, GH_ADJ = 16;
std::atomic<int> g_gh_force{-1};
// GoPro cells of the monitor layout in force (0..3), taken at every ghBeginLearn; every `g_gh_n + 1` below is the number of composite Draws per frame (main view + cells).
std::atomic<int> g_gh_n{GH_NMAX};   // written by ghBeginLearn, read by the draw hooks / other threads
std::atomic<int> g_gh_nForce{-1};
std::atomic<int> g_gh_startDelay{120}, g_gh_window{90}, g_gh_backoffMs{1000};   // Presents before the start / frames of one learning attempt / wait after a failed attempt: fixed for the first GH_FAST failures in a row, then doubling per failure, 10 min at most
std::atomic<int> g_gh_wait{0};
std::atomic<bool> g_gh_skipDelay{false};  // gopro_hide_set(1): the next start needs no settle time
std::atomic<bool> g_gh_redirect{false};   // locked and the cells really are hidden (format / sample count / array allow it)
std::atomic<bool> g_gh_pending{false}, g_gh_wantDisp{false};
std::atomic<int> g_gh_testFault{0};

struct GTex { uintptr_t p; unsigned w, h, fmt, mips, arr, samples; };
struct GRun { GTex t; unsigned seq0, seq1, n; bool nonidx; };   // consecutive draws into one colour texture (DrawIndexed class), or ONE non-indexed draw
struct GCall { unsigned seq, vc; unsigned char m; GTex rt; bool hasVp; float vp[4]; GTex src[4]; };   // a non-indexed draw into an 8-bit screen-size target (vc = its vertex count: the cheap pre-filter of the locked state)
struct GNon { unsigned seq; GTex rt; GTex src[4]; };   // EVERY non-indexed draw into a colour target with its pixel-shader resources: the dataflow the composite candidates are traced through
struct GDisp { unsigned seq, g[3]; GTex srv[4], uav[4]; };
struct GDiSrc { int run; GTex src[4]; };   // the pixel-shader resources at the first DrawIndexed of a run into an 8-bit screen-size target (a composite done with an index buffer would show up here)
struct GFrame { GRun run[GH_RUNS]; int nrun; GCall call[GH_CALLS]; int ncall; GDisp disp[GH_DISP]; int ndisp; GDiSrc disrc[GH_DISRC]; int ndisrc; GNon non[GH_NON]; int nnon; unsigned seq, runOver, callOver, dispOver, nonOver, imm[3], other8; };   // other8: non-indexed draws into 8-bit targets that are not screen-size (not stored)
GFrame g_gf;                               // render thread only (immediate context = one thread)
std::atomic<unsigned> g_gh_def[3];         // deferred-context calls this frame: DrawIndexed class, Draw class, Dispatch
struct GCell { unsigned char m; int slot; unsigned vc; GTex src; float vp[4]; int gp; };   // gp: the recorder's GoPro number (1..3) this composite call belongs to (0 = main view); set by ghCellsOk
struct GSig { GTex T; GCell cell[GH_NMAX + 1]; bool interleaved; int mainK; };   // mainK: which composite Draw (call order, 0..3) is the main view: it stays on the screen, the other three are redirected and numbered GP1..3 in call order
std::atomic<int> g_gh_mainOvr{0};          // 0 = automatic (the first composite Draw in call order), 1..4 = the n-th one stays on the screen
GSig g_gh_sig;                             // the locked signature
struct GhStat { unsigned matched[GH_NMAX + 1], redirected, staleT, uavSkip, noDevice, mismatch, deviations, pre, deep; };   // pre = non-indexed draws rejected by the vertex-count pre-filter, deep = those that went on to the state queries
GhStat g_gh_st;

bool ghIs8(unsigned f) { return f == 27 || f == 28 || f == 29 || f == 87 || f == 88 || f == 90 || f == 91 || f == 92 || f == 93; }   // R8G8B8A8 / B8G8R8A8 / B8G8R8X8 in every typeless / unorm / srgb flavour
unsigned g_gh_swapW = 0, g_gh_swapH = 0;   // the game's swap chain size (0 = unknown: any 8-bit target >= 640x360 counts as screen-size)
bool ghScreenOk(const GTex& t, unsigned sw, unsigned sh) { return ghIs8(t.fmt) && (sw ? (t.w == sw && t.h == sh) : (t.w >= 640 && t.h >= 360)); }
unsigned ghTyped(unsigned f) { return f == 27 ? 28 : f == 90 ? 87 : f == 92 ? 88 : f; }

void ghTexOf(ID3D11Resource* res, UINT mip, GTex* t) {   // callers hold an SEH guard
    memset(t, 0, sizeof *t);
    if (!res) return;
    t->p = (uintptr_t)res;
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    ID3D11Resource_GetType(res, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    ID3D11Texture2D_GetDesc((ID3D11Texture2D*)res, &td);
    t->w = td.Width >> mip; t->h = td.Height >> mip;
    if (!t->w) t->w = 1;
    if (!t->h) t->h = 1;
    t->fmt = (unsigned)td.Format; t->mips = td.MipLevels; t->arr = td.ArraySize; t->samples = td.SampleDesc.Count;
}
int ghImm(ID3D11DeviceContext* c) {   // SEH leaf: 1 = immediate, 0 = deferred, -1 = fault
    __try { return ID3D11DeviceContext_GetType(c) == D3D11_DEVICE_CONTEXT_IMMEDIATE ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int ghRtQuery(ID3D11DeviceContext* c, GTex* t) {   // SEH leaf: 1 = colour target 0 read, 0 = none, -1 = fault
    __try {
        memset(t, 0, sizeof *t);
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rtv, nullptr);
        if (!rtv) return 0;
        D3D11_RENDER_TARGET_VIEW_DESC d;
        memset(&d, 0, sizeof d);
        ID3D11RenderTargetView_GetDesc(rtv, &d);
        UINT mip = 0;
        if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) mip = d.Texture2D.MipSlice;
        else if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) mip = d.Texture2DArray.MipSlice;
        ID3D11Resource* res = nullptr;
        ID3D11RenderTargetView_GetResource(rtv, &res);
        if (res) { ghTexOf(res, mip, t); ID3D11Resource_Release(res); }
        ID3D11RenderTargetView_Release(rtv);
        return t->p ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int ghSrvQuery(ID3D11DeviceContext* c, UINT first, UINT n, bool cs, GTex* out) {   // SEH leaf: shader resources first..first+n-1 of the pixel (or compute) stage as textures; 1 = read, -1 = fault
    __try {
        ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, nullptr};
        if (n > 4) n = 4;
        if (cs) ID3D11DeviceContext_CSGetShaderResources(c, first, n, sv); else ID3D11DeviceContext_PSGetShaderResources(c, first, n, sv);
        for (UINT i = 0; i < n; i++) {
            memset(&out[i], 0, sizeof out[i]);
            if (!sv[i]) continue;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd;
            memset(&sd, 0, sizeof sd);
            ID3D11ShaderResourceView_GetDesc(sv[i], &sd);
            UINT mip = 0;
            if (sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) mip = sd.Texture2D.MostDetailedMip;
            else if (sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) mip = sd.Texture2DArray.MostDetailedMip;
            ID3D11Resource* res = nullptr;
            ID3D11ShaderResourceView_GetResource(sv[i], &res);
            if (res) { ghTexOf(res, mip, &out[i]); ID3D11Resource_Release(res); }
            ID3D11ShaderResourceView_Release(sv[i]);
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int ghUavQuery(ID3D11DeviceContext* c, GTex* out) {   // SEH leaf: compute-stage UAV 0..3 as textures (a buffer has p set and w = h = 0)
    __try {
        ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, nullptr};
        ID3D11DeviceContext_CSGetUnorderedAccessViews(c, 0, 4, uv);
        for (UINT i = 0; i < 4; i++) {
            memset(&out[i], 0, sizeof out[i]);
            if (!uv[i]) continue;
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud;
            memset(&ud, 0, sizeof ud);
            ID3D11UnorderedAccessView_GetDesc(uv[i], &ud);
            UINT mip = ud.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D ? ud.Texture2D.MipSlice : ud.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2DARRAY ? ud.Texture2DArray.MipSlice : 0;
            ID3D11Resource* res = nullptr;
            ID3D11UnorderedAccessView_GetResource(uv[i], &res);
            if (res) { ghTexOf(res, mip, &out[i]); ID3D11Resource_Release(res); }
            ID3D11UnorderedAccessView_Release(uv[i]);
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int ghVpQuery(ID3D11DeviceContext* c, float vp[4]) {   // SEH leaf: viewport 0; 1 = set, 0 = none, -1 = fault
    __try {
        UINT nvp = 1;
        D3D11_VIEWPORT v;
        memset(&v, 0, sizeof v);
        ID3D11DeviceContext_RSGetViewports(c, &nvp, &v);
        if (nvp < 1) return 0;
        vp[0] = v.TopLeftX; vp[1] = v.TopLeftY; vp[2] = v.Width; vp[3] = v.Height;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void ghDisableNow();
void ghDropGrabs();
void ghFault(const char* where) {   // a fault inside gphide's own code: the filter latch (hooks only forward), gphide off for the session; the Present tick drops the grabs
    if (!g_dead.exchange(true)) logf("gphide: exception inside %s: gphide and the draw filter are disabled for this session (hooks only forward, the cells show normally)", where);
    ghDisableNow();
    ghDropGrabs();   // the recorder is back on the screen crop at once (no stale picture for up to 30 frames)
}

// ---- learning: the hooks' side ----
void ghNoteRun(const GTex& t, bool nonidx) {
    GFrame& f = g_gf;
    const unsigned seq = ++f.seq;
    if (!nonidx && f.nrun > 0 && !f.run[f.nrun - 1].nonidx && f.run[f.nrun - 1].t.p == t.p) { f.run[f.nrun - 1].n++; f.run[f.nrun - 1].seq1 = seq; return; }
    if (f.nrun >= GH_RUNS) { f.runOver++; return; }
    f.run[f.nrun++] = GRun{t, seq, seq, 1, nonidx};
}
void ghDI(ID3D11DeviceContext* c) {
    if (g_dead.load(std::memory_order_relaxed)) return;
    const int im = ghImm(c);
    if (im < 0) { ghFault("the DrawIndexed trace"); return; }
    if (!im) { g_gh_def[0].fetch_add(1, std::memory_order_relaxed); return; }
    g_gf.imm[0]++;
    GTex t;
    const int r = ghRtQuery(c, &t);
    if (r < 0) { ghFault("the DrawIndexed trace"); return; }
    if (r == 0) { g_gf.seq++; return; }   // depth-only pass
    GFrame& f = g_gf;
    const int before = f.nrun;
    ghNoteRun(t, false);
    if (f.nrun > before && ghScreenOk(t, g_gh_swapW, g_gh_swapH) && f.ndisrc < GH_DISRC) {   // a new run into an 8-bit screen-size target: what does it read?
        GDiSrc& d = f.disrc[f.ndisrc];
        memset(&d, 0, sizeof d);
        d.run = f.nrun - 1;
        if (ghSrvQuery(c, 0, 4, false, d.src) < 0) { ghFault("the DrawIndexed trace"); return; }
        f.ndisrc++;
    }
}
void ghNoteCall(ID3D11DeviceContext* c, int m, UINT vc) {
    const int im = ghImm(c);
    if (im < 0) { ghFault("the Draw trace"); return; }
    GFrame& f = g_gf;
    if (!im) { g_gh_def[1].fetch_add(1, std::memory_order_relaxed); return; }
    f.imm[1]++;
    GTex rt;
    const int r = ghRtQuery(c, &rt);
    if (r < 0) { ghFault("the Draw trace"); return; }
    if (r == 0) { f.seq++; return; }
    ghNoteRun(rt, true);
    GTex src[4];
    if (ghSrvQuery(c, 0, 4, false, src) < 0) { ghFault("the Draw trace"); return; }
    if (f.nnon < GH_NON) { GNon& n = f.non[f.nnon++]; n.seq = f.seq; n.rt = rt; for (int q = 0; q < 4; q++) n.src[q] = src[q]; } else f.nonOver++;
    if (!ghIs8(rt.fmt)) return;
    if (!ghScreenOk(rt, g_gh_swapW, g_gh_swapH)) { f.other8++; return; }
    if (f.ncall >= GH_CALLS) { f.callOver++; return; }
    GCall& g = f.call[f.ncall];
    memset(&g, 0, sizeof g);
    g.seq = f.seq; g.m = (unsigned char)m; g.rt = rt; g.vc = vc;
    for (int q = 0; q < 4; q++) g.src[q] = src[q];
    const int rv = ghVpQuery(c, g.vp);
    g.hasVp = rv > 0;
    if (rv < 0) { ghFault("the Draw trace"); return; }
    f.ncall++;
}
void ghDispatch(ID3D11DeviceContext* c, UINT x, UINT y, UINT z) {
    if (g_dead.load(std::memory_order_relaxed) || !g_gh_on.load(std::memory_order_relaxed) || g_gh_state.load(std::memory_order_relaxed) != GS_LEARN) return;
    const int im = ghImm(c);
    if (im < 0) { ghFault("the Dispatch trace"); return; }
    GFrame& f = g_gf;
    if (!im) { g_gh_def[2].fetch_add(1, std::memory_order_relaxed); return; }
    f.imm[2]++;
    if (f.ndisp >= GH_DISP) { f.dispOver++; return; }
    GDisp& d = f.disp[f.ndisp];
    memset(&d, 0, sizeof d);
    d.seq = ++f.seq; d.g[0] = x; d.g[1] = y; d.g[2] = z;
    if (ghSrvQuery(c, 0, 4, true, d.srv) < 0 || ghUavQuery(c, d.uav) < 0) { ghFault("the Dispatch trace"); return; }
    f.ndisp++;
}

// ---- the analysis of one traced frame (pure: no COM, everything it needs is in the frame) ----
struct GAn {
    bool ok = false; std::string why;
    GSig sig;
    struct Cand { int call, slot, run; unsigned wseq; } cand[GH_CALLS];
    int nc = 0, nUntraced = 0, nPost = 0;
    struct Grp { GTex d; int n; } grp[8];
    int ng = 0, tgrp = -1, nScene = 0, n8 = 0;
    int tcall[GH_NMAX + 1], tslot[GH_NMAX + 1], tcand[GH_NMAX + 1], ntc = 0;   // the 4 composite Draws into T in call order: index into GFrame::call, source slot, index into cand of the candidate that feeds it (the candidate itself, or the one the chain leads back to)
    const char* how = "";                                             // how the 4 were found (logged at the lock)
    bool adj = false; std::string adjWhy;                             // adj: found BY ADJACENCY (the writer of the textures the Draws into T read is not observed); adjWhy: why that rule did not hold (logged when nothing is applied)
    unsigned char cwhy[GH_CALLS];                                     // per non-indexed draw into an 8-bit screen-size target: 0 = not looked at, 1 candidate, 2 reads a picture that does not trace to a scene run, 3 post-processing, 4 reads nothing written since it was last read
    char ev[GH_NMAX + 1][200];                                           // per composite Draw: what it reads and where that comes from (logged at the lock)
};
unsigned ghLastWrite(const GFrame& f, uintptr_t tex, unsigned before, int* run);   // below
// Where does a texture come from? Follows the last write before `before` back to a scene run (>= GH_SCENEMIN DrawIndexed), at most GH_TRACE hops. 0 = none reached, 1 = reached, 2 = reached through a texture of g1 (already composited: this call post-processes it).
int ghTrace(const GFrame& f, uintptr_t tex, unsigned before, int depth, const uintptr_t* g1, int ng1);
unsigned ghLastWrite(const GFrame& f, uintptr_t tex, unsigned before, int* run) {   // seq of the last write of tex before `before`: a scene run (>= GH_SCENEMIN draws) or a non-indexed draw; 0 = none
    unsigned best = 0;
    for (int i = 0; i < f.nrun; i++) {
        const GRun& r = f.run[i];
        if (r.t.p != tex || r.seq1 >= before || (!r.nonidx && r.n < (unsigned)GH_SCENEMIN)) continue;
        if (r.seq1 > best) { best = r.seq1; *run = i; }
    }
    return best;
}
const char* ghMeth(int m) { return m == M_D ? "Draw" : m == M_DINST ? "DrawInstanced" : "?"; }
std::string ghTexStr(const GTex& t) { char b[96], f[24]; snprintf(b, sizeof b, "%06X %ux%u %s", (unsigned)(t.p & 0xFFFFFF), t.w, t.h, fmtName(t.fmt, f, sizeof f)); return b; }
// Follows `tex` back through its writers (non-indexed draws and compute passes, newest first, at most GH_REACH hops, `budget` nodes) to the target of a composite candidate. Returns that candidate's index in a.cand, -1 = none.
int ghReach(const GFrame& f, const GAn& a, uintptr_t tex, unsigned before, int depth, int& budget) {
    for (int i = 0; i < a.nc; i++) { const GCall& c = f.call[a.cand[i].call]; if (c.rt.p == tex && c.seq < before) return i; }
    if (depth >= GH_REACH || budget <= 0) return -1;
    budget--;
    for (int n = 0; n < 4; n++) {
        unsigned best = 0;
        const GTex* in = nullptr;
        for (int i = 0; i < f.nrun; i++) {
            const GRun& r = f.run[i];
            if (!r.nonidx || r.t.p != tex || r.seq1 >= before || r.seq1 <= best) continue;
            for (int j = 0; j < f.nnon; j++) if (f.non[j].seq == r.seq0) { best = r.seq1; in = f.non[j].src; break; }
        }
        for (int i = 0; i < f.ndisp; i++) {
            const GDisp& d = f.disp[i];
            if (d.seq >= before || d.seq <= best) continue;
            for (int q = 0; q < 4; q++) if (d.uav[q].p == tex) { best = d.seq; in = d.srv; break; }
        }
        if (!best) return -1;
        for (int q = 0; q < 4; q++) if (in[q].p) { const int c = ghReach(f, a, in[q].p, best, depth + 1, budget); if (c >= 0) return c; }
        before = best;
    }
    return -1;
}
bool ghWrittenBetween(const GFrame& f, uintptr_t tex, unsigned lo, unsigned hi) {   // a non-indexed draw or a compute pass wrote tex between the two sequence numbers
    for (int i = 0; i < f.nrun; i++) if (f.run[i].nonidx && f.run[i].t.p == tex && f.run[i].seq1 > lo && f.run[i].seq1 < hi) return true;
    for (int i = 0; i < f.ndisp; i++) for (int q = 0; q < 4; q++) if (f.disp[i].uav[q].p == tex && f.disp[i].seq > lo && f.disp[i].seq < hi) return true;
    return false;
}
// BY ORDER: exactly one other 8-bit screen-size target receives exactly n+1 non-indexed draws, the k-th after the k-th candidate and reading a texture something wrote in between.
bool ghByOrder(const GFrame& f, unsigned sw, unsigned sh, GAn* a) {
    if (a->nc != g_gh_n + 1 || a->ng != g_gh_n + 1 || f.nonOver || f.dispOver) return false;   // BY ORDER needs a complete frame
    uintptr_t Tp = 0;
    int nT = 0;
    for (int i = 0; i < f.ncall; i++) {
        const uintptr_t p = f.call[i].rt.p;
        bool seen = false, isCand = false;
        int n = 0;
        for (int q = 0; q < i; q++) seen = seen || f.call[q].rt.p == p;
        if (seen) continue;
        for (int q = i; q < f.ncall; q++) n += f.call[q].rt.p == p;
        for (int c = 0; c < a->nc; c++) isCand = isCand || f.call[a->cand[c].call].rt.p == p;
        if (n == g_gh_n + 1 && !isCand) { Tp = p; nT++; }
    }
    if (nT != 1) return false;
    int k = 0, tc[GH_NMAX + 1];
    for (int i = 0; i < f.ncall && k <= g_gh_n; i++) if (f.call[i].rt.p == Tp) tc[k++] = i;
    for (k = 0; k <= g_gh_n; k++) {
        const GCall& g = f.call[tc[k]];
        const unsigned lo = f.call[a->cand[k].call].seq;
        if (!(lo < g.seq && (k == g_gh_n || g.seq < f.call[a->cand[k + 1].call].seq))) return false;
        int s = -1;
        for (int j = 0; j < 4 && s < 0; j++) if (g.src[j].p && ghScreenOk(g.src[j], sw, sh) && ghWrittenBetween(f, g.src[j].p, lo, g.seq)) s = j;
        if (s < 0) return false;
        a->tcall[k] = tc[k]; a->tslot[k] = s; a->tcand[k] = k;
    }
    a->ntc = g_gh_n + 1;
    a->how = "BY ORDER ONLY: the chain candidate -> Draw into T is not visible, the k-th Draw into T = the k-th candidate's cell";
    return true;
}
// BY ADJACENCY: the next non-indexed draw after candidate k that reads a screen-size 8-bit texture of its own is the Draw into the common target T; strict rules (no overflow, n+1 candidates in n+1 different targets), otherwise `why` says which.
bool ghByAdjacency(const GFrame& f, unsigned sw, unsigned sh, GAn* a, std::string& why) {
    char b[200];
    if (f.callOver || f.runOver || f.nonOver) { why = "the trace table overflowed"; return false; }
    if (a->nc != g_gh_n + 1 || a->ng != g_gh_n + 1) { snprintf(b, sizeof b, "%d candidates in %d targets (need %d in %d)", a->nc, a->ng, g_gh_n + 1, g_gh_n + 1); why = b; return false; }
    uintptr_t Tp = 0;
    uintptr_t used[GH_NMAX + 1] = {0, 0, 0, 0};
    int tc[GH_NMAX + 1], ts[GH_NMAX + 1];
    for (int k = 0; k <= g_gh_n; k++) {
        const int ci = a->cand[k].call;
        if (ci + 1 >= f.ncall) { snprintf(b, sizeof b, "candidate %d (#%u) is the last call in the table", k + 1, f.call[ci].seq); why = b; return false; }
        const GCall& g = f.call[ci + 1];
        if (g.seq - f.call[ci].seq > (unsigned)GH_ADJ) { snprintf(b, sizeof b, "the call after candidate %d is #%u, %u calls later (limit %d)", k + 1, g.seq, g.seq - f.call[ci].seq, GH_ADJ); why = b; return false; }
        if (!g.hasVp || !ghScreenOk(g.rt, sw, sh)) { snprintf(b, sizeof b, "the call after candidate %d (#%u) has no viewport / no screen-size target", k + 1, g.seq); why = b; return false; }
        for (int c = 0; c < a->nc; c++) if (f.call[a->cand[c].call].rt.p == g.rt.p) { snprintf(b, sizeof b, "the call after candidate %d (#%u) draws into a candidate target %06X", k + 1, g.seq, (unsigned)(g.rt.p & 0xFFFFFF)); why = b; return false; }
        if (k == 0) Tp = g.rt.p;
        else if (g.rt.p != Tp) { snprintf(b, sizeof b, "the calls after the candidates go to different targets (%06X, %06X)", (unsigned)(Tp & 0xFFFFFF), (unsigned)(g.rt.p & 0xFFFFFF)); why = b; return false; }
        int s = -1;
        for (int j = 0; j < 4 && s < 0; j++) {
            const GTex& t = g.src[j];
            if (!t.p || !ghScreenOk(t, sw, sh) || t.p == g.rt.p) continue;
            bool cand = false;
            for (int c = 0; c < a->nc; c++) cand = cand || f.call[a->cand[c].call].rt.p == t.p;
            if (!cand) s = j;
        }
        if (s < 0) { snprintf(b, sizeof b, "the call after candidate %d (#%u) reads no screen-size 8-bit texture of its own", k + 1, g.seq); why = b; return false; }
        for (int q = 0; q < k; q++) if (used[q] == g.src[s].p) { snprintf(b, sizeof b, "the calls after candidates %d and %d read the same texture %06X", q + 1, k + 1, (unsigned)(g.src[s].p & 0xFFFFFF)); why = b; return false; }
        used[k] = g.src[s].p; tc[k] = ci + 1; ts[k] = s;
    }
    for (int k = 0; k <= g_gh_n; k++) { a->tcall[k] = tc[k]; a->tslot[k] = ts[k]; a->tcand[k] = k; }
    a->ntc = g_gh_n + 1;
    a->adj = true;
    a->how = "BY ADJACENCY ONLY: the writer of the texture each Draw into T reads is not observed (compute / unhooked); the k-th Draw into T is the first call after the k-th candidate";
    return true;
}
// T for the layout above, when no 8-bit target received 4 candidates: sets tcall / tslot / tcand / ntc / how. (1) PROVEN: the chain of each draw leads back to a different candidate; else (2) BY ORDER.
bool ghChainT(const GFrame& f, unsigned sw, unsigned sh, GAn* a) {
    if (a->nc < g_gh_n + 1 || f.callOver || f.runOver) return false;   // fewer than 4 candidates: nothing to trace (no full trace every learning frame); a full table: the counts below cannot be trusted
    int reach[GH_CALLS], slot[GH_CALLS];
    for (int i = 0; i < f.ncall; i++) {
        reach[i] = -1; slot[i] = 0;
        int budget = 300;
        for (int j = 0; j < 4 && reach[i] < 0; j++) if (f.call[i].src[j].p) { reach[i] = ghReach(f, *a, f.call[i].src[j].p, f.call[i].seq, 0, budget); slot[i] = j; }
    }
    int found = 0, fi[GH_NMAX + 1] = {0, 0, 0, 0};
    for (int i = 0; i < f.ncall; i++) {
        if (reach[i] < 0) continue;
        bool first = true;
        for (int q = 0; q < i; q++) if (reach[q] >= 0 && f.call[q].rt.p == f.call[i].rt.p) first = false;
        if (!first) continue;
        int n = 0, idx[8];
        bool uniq = true;
        for (int q = i; q < f.ncall; q++) if (reach[q] >= 0 && f.call[q].rt.p == f.call[i].rt.p && n < 8) { for (int z = 0; z < n; z++) uniq = uniq && reach[idx[z]] != reach[q]; idx[n++] = q; }
        if (n == g_gh_n + 1 && uniq) { found++; for (int z = 0; z <= g_gh_n; z++) fi[z] = idx[z]; }
    }
    if (found > 1) return false;
    if (found == 1) {
        for (int z = 0; z <= g_gh_n; z++) { a->tcall[z] = fi[z]; a->tslot[z] = slot[fi[z]]; a->tcand[z] = reach[fi[z]]; }
        a->ntc = g_gh_n + 1;
        a->how = "PROVEN: each Draw into T traces back through draws / compute passes to its own candidate";
        return true;
    }
    if (ghByOrder(f, sw, sh, a)) return true;
    return ghByAdjacency(f, sw, sh, a, a->adjWhy);
}
void ghAnalyze(const GFrame& f, unsigned sw, unsigned sh, GAn* a) {
    a->ok = false; a->why.clear(); a->nc = a->ng = 0; a->tgrp = -1; a->nScene = a->n8 = 0; a->ntc = 0; a->how = "";
    a->adj = false; a->adjWhy.clear();
    a->nUntraced = a->nPost = 0;   // per frame
    memset(a->cwhy, 0, sizeof a->cwhy);
    memset(&a->sig, 0, sizeof a->sig);
    struct Cons { uintptr_t p; unsigned seq; } cons[GH_CALLS];
    int ncons = 0;
    for (int i = 0; i < f.nrun; i++) if (!f.run[i].nonidx && f.run[i].n >= (unsigned)GH_SCENEMIN) a->nScene++;
    for (int i = 0; i < f.ncall; i++) {
        const GCall& g = f.call[i];
        if (!ghScreenOk(g.rt, sw, sh)) continue;
        a->n8++;
        a->cwhy[i] = 4;
        for (int j = 0; j < 4; j++) {
            if (!g.src[j].p) continue;
            int run = -1;
            const unsigned w = ghLastWrite(f, g.src[j].p, g.seq, &run);
            unsigned last = 0;
            for (int q = 0; q < ncons; q++) if (cons[q].p == g.src[j].p) last = cons[q].seq;
            if (!w || w <= last) continue;
            if (!ghTrace(f, g.src[j].p, g.seq, 0, nullptr, 0)) { a->nUntraced++; a->cwhy[i] = 2; continue; }   // a picture that does not come from the scene (a copy, a post-process pass reading a copy ...) is no composite
            a->cwhy[i] = 1;
            a->cand[a->nc++] = GAn::Cand{i, j, run, w};
            int q = 0;
            while (q < ncons && cons[q].p != g.src[j].p) q++;
            if (q == ncons) cons[ncons++] = Cons{g.src[j].p, g.seq};   // ncons <= GH_CALLS: one entry per candidate at most
            else cons[q].seq = g.seq;
            break;
        }
    }
    auto regroup = [&] {
        a->ng = 0;
        for (int i = 0; i < a->nc; i++) {
            const GTex& rt = f.call[a->cand[i].call].rt;
            int k = 0;
            while (k < a->ng && a->grp[k].d.p != rt.p) k++;
            if (k == a->ng) { if (a->ng >= 8) continue; a->grp[a->ng++] = GAn::Grp{rt, 0}; }
            a->grp[k].n++;
        }
    };
    regroup();
    {   // a candidate whose picture passes a target that itself receives several candidates is post-processing of an already composited picture, not a composite: out
        uintptr_t g1[8];
        int ng1 = 0;
        for (int k = 0; k < a->ng; k++) if (a->grp[k].n >= 2) g1[ng1++] = a->grp[k].d.p;
        int keep = 0;
        for (int i = 0; i < a->nc; i++) {
            const GCall& g = f.call[a->cand[i].call];
            if (ghTrace(f, g.src[a->cand[i].slot].p, g.seq, 0, g1, ng1) == 2) { a->nPost++; a->cwhy[a->cand[i].call] = 3; continue; }
            a->cand[keep++] = a->cand[i];
        }
        a->nc = keep;
        regroup();
    }
    int nt = 0;
    for (int k = 0; k < a->ng; k++) if (a->grp[k].n == g_gh_n + 1) { nt++; if (a->tgrp < 0) a->tgrp = k; }
    char b[384];
    char ov[160] = "";
    if (f.runOver || f.callOver || f.nonOver || f.dispOver) snprintf(ov, sizeof ov, " [the trace table overflowed: runs +%u, calls +%u, non-indexed +%u, compute +%u, the frame is incomplete]", f.runOver, f.callOver, f.nonOver, f.dispOver);
    if (!a->nc) { snprintf(b, sizeof b, "no composite candidate: none of the %d non-indexed draws into an 8-bit %s target reads a texture written since it was last read (scene runs of >= %d draws: %d; %d read a picture that does not trace back to a scene run, %d post-process an already composited target)%s", a->n8, sw ? "screen-size" : "large", GH_SCENEMIN, a->nScene, a->nUntraced, a->nPost, ov); a->why = b; return; }
    if (nt == 1) {   // the layout of the quarter-size cells: one target receives all 4 candidates (the composite Draws themselves)
        for (int i = 0; i < a->nc && a->ntc <= g_gh_n; i++) if (f.call[a->cand[i].call].rt.p == a->grp[a->tgrp].d.p) { a->tcall[a->ntc] = a->cand[i].call; a->tslot[a->ntc] = a->cand[i].slot; a->tcand[a->ntc++] = i; }
        a->how = g_gh_n == 3 ? "the 4 candidates themselves are the Draws into T" : "the candidates themselves (main + the layout's cells) are the Draws into T";
    } else if (nt == 0) ghChainT(f, sw, sh, a);
    if (a->ntc != g_gh_n + 1) {
        const std::string nn = std::to_string(g_gh_n + 1), nc = std::to_string(g_gh_n);
        std::string s = nt ? "more than one target received exactly " + nn + " candidates" : "no 8-bit screen-size target received exactly " + nn + " composite candidates (main + " + nc + " cells)";
        s += ", candidates per target:";
        for (int k = 0; k < a->ng; k++) { snprintf(b, sizeof b, " %06X=%d", (unsigned)(a->grp[k].d.p & 0xFFFFFF), a->grp[k].n); s += b; }
        if (!a->adjWhy.empty()) s += " | by adjacency: " + a->adjWhy;
        a->why = s + ov;
        return;
    }
    a->sig.T = f.call[a->tcall[0]].rt;
    for (int k = 0; k <= g_gh_n; k++) {
        const GCall& g = f.call[a->tcall[k]];
        if (!g.hasVp) { a->why = "a composite call has no viewport"; return; }
        GCell& c = a->sig.cell[k];
        c.m = g.m; c.slot = a->tslot[k]; c.vc = g.vc; c.src = g.src[c.slot];
        for (int q = 0; q < 4; q++) c.vp[q] = g.vp[q];
        const GAn::Cand& cd = a->cand[a->tcand[k]];
        const GCall& cg = f.call[cd.call];
        const unsigned sr = cd.run >= 0 ? f.run[cd.run].seq0 : 0, sn = cd.run >= 0 ? f.run[cd.run].n : 0;
        if (a->adj) snprintf(a->ev[k], sizeof a->ev[k], "Draw #%u (the call right after candidate #%u into %06X) reads %06X, whose writer is not observed", g.seq, cg.seq, (unsigned)(cg.rt.p & 0xFFFFFF), (unsigned)(c.src.p & 0xFFFFFF));
        else if (cg.seq == g.seq) snprintf(a->ev[k], sizeof a->ev[k], "Draw #%u is a candidate: reads %06X, written@#%u by a scene run (#%u x%u)", g.seq, (unsigned)(c.src.p & 0xFFFFFF), cd.wseq, sr, sn);
        else snprintf(a->ev[k], sizeof a->ev[k], "Draw #%u reads %06X, which leads back to candidate #%u into %06X (it read %06X, scene run #%u x%u)", g.seq, (unsigned)(c.src.p & 0xFFFFFF), cg.seq, (unsigned)(cg.rt.p & 0xFFFFFF), (unsigned)(cg.src[cd.slot].p & 0xFFFFFF), sr, sn);
    }
    bool inter = true;   // every segment (the span that ends with composite k) holds scene draws of its own
    unsigned prev = 0;
    for (int k = 0; k <= g_gh_n; k++) {
        const GCall& g = f.call[a->tcall[k]];
        bool any = false;
        for (int r = 0; r < f.nrun; r++) if (!f.run[r].nonidx && f.run[r].n >= (unsigned)GH_SCENEMIN && f.run[r].seq1 > prev && f.run[r].seq1 < g.seq) any = true;
        inter = inter && any;
        if (k >= 1 && f.call[a->cand[a->tcand[k]].call].seq <= f.call[a->tcall[k - 1]].seq) inter = false;   // cell k's composite was issued before the previous cell's Draw into T: the segments are shifted, the clock must not decide
        prev = g.seq;
    }
    a->sig.interleaved = inter;
    const int ov2 = g_gh_mainOvr.load();
    a->sig.mainK = ov2 >= 1 && ov2 <= g_gh_n + 1 ? ov2 - 1 : 0;
    a->ok = true;
}
int ghTrace(const GFrame& f, uintptr_t tex, unsigned before, int depth, const uintptr_t* g1, int ng1) {
    int run = -1;
    const unsigned w = ghLastWrite(f, tex, before, &run);
    if (!w || run < 0) return 0;
    bool inG1 = false;
    for (int i = 0; i < ng1; i++) if (g1[i] == tex) inG1 = true;
    const GRun& r = f.run[run];
    int res = 0;
    if (!r.nonidx) res = 1;
    else if (depth < GH_TRACE) {
        for (int i = 0; i < f.nnon; i++) if (f.non[i].seq == r.seq0) {
            for (int j = 0; j < 4; j++) {
                if (!f.non[i].src[j].p) continue;
                const int q = ghTrace(f, f.non[i].src[j].p, f.non[i].seq, depth + 1, g1, ng1);
                if (q && (!res || q < res)) res = q;
            }
            break;
        }
    }
    if (res && inG1) res = 2;
    return res;
}
bool ghCellEq(const GCell& a, const GCell& b) { return a.gp == b.gp && a.vc == b.vc && a.m == b.m && a.slot == b.slot && a.src.p == b.src.p && a.vp[0] == b.vp[0] && a.vp[1] == b.vp[1] && a.vp[2] == b.vp[2] && a.vp[3] == b.vp[3]; }
std::string ghSigDiff(const GSig& a, const GSig& b) {   // "" = identical, else the first difference
    char s[160];
    if (a.T.p != b.T.p) { snprintf(s, sizeof s, "target T %06X -> %06X", (unsigned)(a.T.p & 0xFFFFFF), (unsigned)(b.T.p & 0xFFFFFF)); return s; }
    for (int k = 0; k <= g_gh_n; k++) {
        if (ghCellEq(a.cell[k], b.cell[k])) continue;
        const GCell &x = a.cell[k], &y = b.cell[k];
        if (x.m != y.m) snprintf(s, sizeof s, "cell %d method %s -> %s", k, ghMeth(x.m), ghMeth(y.m));
        else if (x.vc != y.vc) snprintf(s, sizeof s, "cell %d vertex count %u -> %u", k, x.vc, y.vc);
        else if (x.slot != y.slot || x.src.p != y.src.p) snprintf(s, sizeof s, "cell %d source slot%d %06X -> slot%d %06X", k, x.slot, (unsigned)(x.src.p & 0xFFFFFF), y.slot, (unsigned)(y.src.p & 0xFFFFFF));
        else snprintf(s, sizeof s, "cell %d viewport %g,%g,%g,%g -> %g,%g,%g,%g", k, x.vp[0], x.vp[1], x.vp[2], x.vp[3], y.vp[0], y.vp[1], y.vp[2], y.vp[3]);
        return s;
    }
    if (a.interleaved != b.interleaved) return "the layout flag (every segment holds scene draws) changed";
    if (a.mainK != b.mainK) return "the composite Draw that stays on the screen (gphidemain) changed";
    return "";
}
// (d) a composite call's GoPro number: by its viewport rectangle (ini gp_crop of the T size) when the cells differ from the main view, else by call order. The numbers must come out as exactly 1, 2, 3.
bool ghCellsOk(GSig& s, const float crop[3][4], std::string& why) {
    char b[320];
    bool used[4] = {false, false, false, false};
    const int mk = s.mainK;   // the composite Draw that stays on the screen (0 unless `gphidemain` says otherwise); the others are the cells, numbered 1..3 in call order
    s.cell[mk].gp = 0;
    int nth = 0;
    for (int k = 0; k <= g_gh_n; k++) {
        if (k == mk) continue;
        nth++;
        const float* v = s.cell[k].vp;
        if (!(v[2] > 0.f) || !(v[3] > 0.f) || v[0] < -0.5f || v[1] < -0.5f || v[0] + v[2] > s.T.w + 0.5f || v[1] + v[3] > s.T.h + 0.5f) { snprintf(b, sizeof b, "cell %d viewport %g,%g,%g,%g is empty or outside the %ux%u target", k, v[0], v[1], v[2], v[3], s.T.w, s.T.h); why = b; return false; }
        int gp = 0;
        float rc[4] = {0.f, 0.f, 0.f, 0.f};
        for (int j = 1; j <= g_gh_n && !gp; j++) {
            const float r4[4] = {crop[j - 1][0] * s.T.w, crop[j - 1][1] * s.T.h, (crop[j - 1][2] - crop[j - 1][0]) * s.T.w, (crop[j - 1][3] - crop[j - 1][1]) * s.T.h};
            bool eq = true;
            for (int q = 0; q < 4; q++) eq = eq && std::fabs(v[q] - r4[q]) <= 1.5f;
            if (eq) gp = j;
            if (j == nth) for (int q = 0; q < 4; q++) rc[q] = r4[q];
        }
        bool isMain = true;
        for (int q = 0; q < 4; q++) isMain = isMain && std::fabs(v[q] - s.cell[mk].vp[q]) <= 1.f;
        if (!gp && isMain) gp = nth;   // same-size layout: the order is all there is
        if (!gp) { snprintf(b, sizeof b, "(d) cell %d viewport %g,%g,%g,%g is neither a cell rectangle of gp_crop (cell %d: %g,%g,%g,%g) nor the main view's %g,%g,%g,%g", k, v[0], v[1], v[2], v[3], nth, rc[0], rc[1], rc[2], rc[3], s.cell[mk].vp[0], s.cell[mk].vp[1], s.cell[mk].vp[2], s.cell[mk].vp[3]); why = b; return false; }
        if (used[gp]) { snprintf(b, sizeof b, "(d) two composite calls map to GoPro %d (cell %d viewport %g,%g,%g,%g)", gp, k, v[0], v[1], v[2], v[3]); why = b; return false; }
        used[gp] = true;
        s.cell[k].gp = gp;
    }
    return true;
}
bool ghRedirectOk(const GTex& T, std::string& why) {   // can we hide: a texture we can mirror and the recorder can read
    char b[160], f[24];
    if (T.samples != 1) { snprintf(b, sizeof b, "T is multisampled (%u samples)", T.samples); why = b; return false; }
    if (T.arr != 1 || T.mips != 1) { snprintf(b, sizeof b, "T is an array / mip chain (%u slices, %u mips)", T.arr, T.mips); why = b; return false; }
    if (!ghIs8(T.fmt)) { snprintf(b, sizeof b, "T format %s is not 8 bit", fmtName(T.fmt, f, sizeof f)); why = b; return false; }
    return true;
}

// ---- the report (one per attempt, <= 60 lines, always prefixed `gphide:`; no diag needed) ----
void ghReport(const GFrame& f, const GAn& a, unsigned sw, unsigned sh, int attempt, int cellsForced) {
    logf("gphide: report #%d: swap=%ux%u cells=%d%s | immediate calls: DrawIndexed=%u Draw=%u Dispatch=%u | deferred: DrawIndexed=%u Draw=%u Dispatch=%u | overflow: runs +%u calls +%u dispatch +%u",
         attempt, sw, sh, g_gh_n.load(), cellsForced >= 0 ? " (forced)" : "", f.imm[0], f.imm[1], f.imm[2], g_gh_def[0].load(), g_gh_def[1].load(), g_gh_def[2].load(), f.runOver, f.callOver, f.dispOver);
    char b[480];
    int k = 0, shown = 0;
    for (int i = 0; i < f.nrun && shown < 12; i++) {   // the scene runs (>= 16 draws), 3 per line
        const GRun& r = f.run[i];
        if (r.nonidx || r.n < (unsigned)GH_SCENEMIN) continue;
        if (!k) k = snprintf(b, sizeof b, "gphide: scene runs (call order, #first-seq texture size format xDrawIndexed):");
        k += snprintf(b + k, sizeof b - k, " #%u %s x%u |", r.seq0, ghTexStr(r.t).c_str(), r.n);
        if (++shown % 3 == 0 || shown == 12) { logf("%s", b); k = 0; }
    }
    if (k) logf("%s", b);
    if (a.nScene > shown) logf("gphide: ... and %d more scene runs", a.nScene - shown);
    int smallRuns = 0, ni = 0;
    for (int i = 0; i < f.nrun; i++) { if (f.run[i].nonidx) ni++; else if (f.run[i].n < (unsigned)GH_SCENEMIN) smallRuns++; }
    logf("gphide: other writes: %d shorter DrawIndexed runs, %d non-indexed draws (%d into 8-bit screen-size targets, %u into other 8-bit targets)", smallRuns, ni, f.ncall, f.other8);
    for (int i = 0; i < f.ndisrc && i < 8; i++) {   // DrawIndexed into 8-bit screen-size targets: the UI, or a composite done with an index buffer
        const GRun& r = f.run[f.disrc[i].run];
        k = snprintf(b, sizeof b, "gphide: DrawIndexed run #%u into %s x%u, reads:", r.seq0, ghTexStr(r.t).c_str(), r.n);
        for (int q = 0; q < 4 && k < (int)sizeof b - 100; q++) if (f.disrc[i].src[q].p) k += snprintf(b + k, sizeof b - k, " slot%d=%s", q, ghTexStr(f.disrc[i].src[q]).c_str());
        logf("%s", b);
    }
    {   // 8-bit targets of the non-indexed draws, with how many were composite candidates
        struct Tt { GTex t; int calls, cands; } tt[8];
        int nt = 0;
        for (int i = 0; i < f.ncall; i++) {
            int q = 0;
            while (q < nt && tt[q].t.p != f.call[i].rt.p) q++;
            if (q == nt) { if (nt >= 8) continue; tt[nt++] = Tt{f.call[i].rt, 0, 0}; }
            tt[q].calls++;
        }
        for (int i = 0; i < a.nc; i++) for (int q = 0; q < nt; q++) if (tt[q].t.p == f.call[a.cand[i].call].rt.p) tt[q].cands++;
        for (int q = 0; q < nt; q++) logf("gphide: 8-bit target %s: %d non-indexed draws, %d composite candidates%s", ghTexStr(tt[q].t).c_str(), tt[q].calls, tt[q].cands, a.ok && a.sig.T.p == tt[q].t.p ? "  <- T" : "");
    }
    logf("gphide: composite candidates: %d kept; rejected: %d read a picture that does not trace back to a scene run, %d post-process a target that already holds composited pictures", a.nc, a.nUntraced, a.nPost);
    for (int i = 0; i < a.nc && i < 12; i++) {
        const GAn::Cand& cd = a.cand[i];
        const GCall& g = f.call[cd.call];
        logf("gphide: candidate #%u %s -> %06X vp=%g,%g,%g,%g slot%d=%s written@#%u (run x%u)", g.seq, ghMeth(g.m), (unsigned)(g.rt.p & 0xFFFFFF), g.vp[0], g.vp[1], g.vp[2], g.vp[3], cd.slot, ghTexStr(g.src[cd.slot]).c_str(), cd.wseq, cd.run >= 0 ? f.run[cd.run].n : 0);
    }
    if (a.nc > 12) logf("gphide: ... and %d more candidates", a.nc - 12);
    int nd = 0, nread = 0, nuavT = 0, dshown = 0;
    for (int i = 0; i < f.ndisp; i++) {
        const GDisp& d = f.disp[i];
        bool reads = false, wT = false;
        for (int q = 0; q < 4; q++) {
            for (int r = 0; r < f.nrun && d.srv[q].p; r++) if (!f.run[r].nonidx && f.run[r].n >= (unsigned)GH_SCENEMIN && f.run[r].t.p == d.srv[q].p) reads = true;
            if (d.uav[q].p && a.ok && d.uav[q].p == a.sig.T.p) wT = true;
        }
        nread += reads; nuavT += wT; nd++;
        if (!(reads || wT) || dshown >= 6) continue;
        k = snprintf(b, sizeof b, "gphide: dispatch #%u groups=%u,%u,%u%s%s:", d.seq, d.g[0], d.g[1], d.g[2], reads ? " READS a scene texture" : "", wT ? " WRITES T" : "");
        for (int q = 0; q < 4 && k < (int)sizeof b - 100; q++) { if (d.srv[q].p) k += snprintf(b + k, sizeof b - k, " srv%d=%s", q, ghTexStr(d.srv[q]).c_str()); if (d.uav[q].p) k += snprintf(b + k, sizeof b - k, " uav%d=%s", q, ghTexStr(d.uav[q]).c_str()); }
        logf("%s", b);
        dshown++;
    }
    logf("gphide: dispatches this frame: %d (%d read a scene texture, %d write T) [reported only, never touched]", nd, nread, nuavT);
}

// Report when nothing is applied: per non-indexed draw into an 8-bit screen-size target, what wrote its textures and why it was (not) a composite candidate; <= 40 lines, every line < 511 characters (logf cuts there).
void ghWriterStr(const GFrame& f, uintptr_t tex, unsigned before, char* o, size_t n) {   // what wrote tex last before `before`
    unsigned best = 0, cnt = 0;
    int kind = 0;   // 0 nothing, 1 DrawIndexed run, 2 Draw, 3 compute pass
    for (int i = 0; i < f.nrun; i++) {
        const GRun& r = f.run[i];
        if (r.t.p == tex && r.seq1 < before && r.seq1 > best) { best = r.seq1; cnt = r.n; kind = r.nonidx ? 2 : 1; }
    }
    for (int i = 0; i < f.ndisp; i++) for (int q = 0; q < 4; q++) if (f.disp[i].uav[q].p == tex && f.disp[i].seq < before && f.disp[i].seq > best) { best = f.disp[i].seq; kind = 3; }
    if (kind == 0) snprintf(o, n, "nothing this frame");
    else if (kind == 1) snprintf(o, n, "DrawIndexed x%u ending #%u", cnt, best);
    else snprintf(o, n, "%s #%u", kind == 2 ? "Draw" : "compute pass", best);
}
void ghDiagReject(const GFrame& f, const GAn& a) {
    static const char* const kWhy[5] = {"not looked at", "COMPOSITE CANDIDATE", "rejected: reads a picture that does not trace back to a scene run", "rejected: post-processes a target that already holds composited pictures", "rejected: reads nothing written since it was last read"};
    logf("gphide: diag: %d non-indexed draw(s) into 8-bit screen-size targets, %d kept as candidates in %d target(s); %d compute passes recorded (+%u not recorded), %d draws recorded (+%u not recorded)", f.ncall, a.nc, a.ng, f.ndisp, f.dispOver, f.nnon, f.nonOver);
    for (int i = 0; i < f.ncall && i < 24; i++) {
        const GCall& g = f.call[i];
        char b[512];
        int k = snprintf(b, sizeof b, "gphide: diag #%u %s -> %s vp=%g,%g,%g,%g: %s;", g.seq, ghMeth(g.m), ghTexStr(g.rt).c_str(), g.vp[0], g.vp[1], g.vp[2], g.vp[3], kWhy[a.cwhy[i] < 5 ? a.cwhy[i] : 0]);
        int budget = 300, rc = -1;
        for (int q = 0; q < 4 && k < (int)sizeof b - 120; q++) {
            if (!g.src[q].p) continue;
            char w[64];
            ghWriterStr(f, g.src[q].p, g.seq, w, sizeof w);
            k += snprintf(b + k, sizeof b - k, " slot%d=%s <- %s;", q, ghTexStr(g.src[q]).c_str(), w);
            if (rc < 0) rc = ghReach(f, a, g.src[q].p, g.seq, 0, budget);
        }
        if (rc >= 0 && k < (int)sizeof b - 60) snprintf(b + k, sizeof b - k, " leads back to candidate #%u", f.call[a.cand[rc].call].seq);
        logf("%s", b);
    }
    if (f.ncall > 24) logf("gphide: diag: ... and %d more draws", f.ncall - 24);
    int shown = 0;
    for (int i = 0; i < f.ndisp && shown < 8; i++) {   // the compute passes that write an 8-bit screen-size texture: what a cell's picture may be carried on by
        const GDisp& d = f.disp[i];
        char b[512];
        int k = 0;
        bool w8 = false;
        for (int q = 0; q < 4; q++) w8 = w8 || (d.uav[q].p && d.uav[q].w && ghScreenOk(d.uav[q], g_gh_swapW, g_gh_swapH));
        if (!w8) continue;
        k = snprintf(b, sizeof b, "gphide: diag compute pass #%u groups=%u,%u,%u:", d.seq, d.g[0], d.g[1], d.g[2]);
        for (int q = 0; q < 4 && k < (int)sizeof b - 100; q++) { if (d.srv[q].p) k += snprintf(b + k, sizeof b - k, " srv%d=%s", q, ghTexStr(d.srv[q]).c_str()); if (d.uav[q].p) k += snprintf(b + k, sizeof b - k, " uav%d=%s", q, ghTexStr(d.uav[q]).c_str()); }
        logf("%s", b);
        shown++;
    }
}

const int DROPQ = 8;                   // the release queue of dropped grab textures (see dropDrain / rulesPublishLocked / gphide)
ID3D11Texture2D* g_dropQ[DROPQ];
int g_dropN = 0;
std::atomic<int> g_dropCnt{0};
void yDefer(ID3D11Texture2D* t) {   // shadowhold: queue one of our textures for the Present thread (a full queue: released on the spot, like the grab textures)
    if (!t) return;
    {
        std::lock_guard<std::mutex> l(g_rmu);
        if (g_dropN < DROPQ) { g_dropQ[g_dropN++] = t; g_dropCnt.store(g_dropN); return; }
    }
    ID3D11Texture2D_Release(t);
}

// ---- locked: the hooks' side ----
// Our mirror D of T (+ its render target view) lives as long as the lock; the render thread is the only one that touches it (the Present tick releases it on the same thread).
ID3D11Texture2D* g_gh_D = nullptr;
ID3D11RenderTargetView* g_gh_Drtv = nullptr;
ID3D11Device* g_gh_Ddev = nullptr;   // identity only (D holds its device)
unsigned g_gh_Dw = 0, g_gh_Dh = 0, g_gh_Dfmt = 0;
void ghReleaseD() {
    ID3D11RenderTargetView* v = g_gh_Drtv;
    ID3D11Texture2D* t = g_gh_D;
    g_gh_Drtv = nullptr; g_gh_D = nullptr; g_gh_Ddev = nullptr; g_gh_Dw = g_gh_Dh = g_gh_Dfmt = 0;
    __try { if (v) ID3D11RenderTargetView_Release(v); if (t) ID3D11Texture2D_Release(t); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void ghRelTex(ID3D11Texture2D* t) { __try { ID3D11Texture2D_Release(t); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
void ghDropGrabs() {   // the cells' grab textures: the recorder is back on the screen crop at once; the textures are Released on the next Present tick (dropDrain)
    ID3D11Texture2D* drop[4] = {nullptr, nullptr, nullptr, nullptr};
    {
        std::lock_guard<std::mutex> l(g_rmu);
        for (int gp = 1; gp <= 3; gp++) if (g_gh_owned[gp]) {
            ID3D11Texture2D* t = g_grab[gp].tex;
            g_grab[gp] = Grab{};
            g_gh_owned[gp] = false;
            if (t) { if (g_dropN < DROPQ) g_dropQ[g_dropN++] = t; else drop[gp] = t; }
        }
        g_dropCnt.store(g_dropN);
    }
    for (int gp = 1; gp <= 3; gp++) if (drop[gp]) ghRelTex(drop[gp]);
}
void ghDisableNow() {   // callable from a hook: no lock, no COM call; the Present tick drops the grabs and D
    g_gh_state.store(GS_FAILED);
    g_gh_clockOk.store(false); g_gh_redirect.store(false);
    ccHot();
}
// The two regions that touch g_grab with a COM call inside are SEH leaves with a MANUAL lock released in __finally (std::lock_guard cannot be used with __try); an exception must not leave g_rmu locked.
bool ghGrabHit(int gp, ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT f, ID3D11Texture2D** out) {
    bool hit = false;
    g_rmu.lock();
    __try {
        Grab& s = g_grab[gp];
        if (s.tex && g_gh_owned[gp] && s.dev == dev && s.w == w && s.h == h && s.f == f) {
            if (g_gh_testFault.load(std::memory_order_relaxed) == 2) *(volatile int*)nullptr = 1;
            ID3D11Texture2D_AddRef(s.tex);
            *out = s.tex;
            hit = true;
        }
    } __finally { g_rmu.unlock(); }
    return hit;
}
ID3D11Texture2D* ghGrabPublish(int gp, ID3D11Texture2D* t, ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT f, ID3D11Texture2D** out) {   // returns the replaced texture when it still has to be Released (queue full)
    ID3D11Texture2D* old = nullptr;
    g_rmu.lock();
    __try {
        old = g_grab[gp].tex;
        g_grab[gp] = Grab{t, dev, w, h, f, g_frame.load()};   // the slot takes the creation reference
        g_gh_owned[gp] = true;
        ID3D11Texture2D_AddRef(t);
        *out = t;
        if (old && g_dropN < DROPQ) { g_dropQ[g_dropN++] = old; g_dropCnt.store(g_dropN); old = nullptr; }
    } __finally { g_rmu.unlock(); }
    return old;
}
int ghRuleGrabGp() {   // the first GoPro slot an active composerule grab rule feeds (0 = none): gphide never takes a slot a rule owns
    const CRules* rs = g_crules.load(std::memory_order_acquire);
    if (!rs) return 0;
    for (int i = 0; i < rs->n; i++) if ((rs->r[i].act & 2) && rs->r[i].gp >= 1 && !g_roff[rs->r[i].id].load(std::memory_order_relaxed)) return rs->r[i].gp;
    return 0;
}
bool ghEnsureGrab(int gp, ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT f, ID3D11Texture2D** out) {   // the cell's grab texture (one reference for the caller); made when the slot has none that fits
    if (g_gh_testFault.load(std::memory_order_relaxed) == 4) return false;
    if (ghGrabHit(gp, dev, w, h, f, out)) return true;
    if (ghRuleGrabGp() == gp) return false;   // a composerule grab rule owns this slot (the lock-time check normally catches it; a rule added since is handled by ghRuleYield)
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = f; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    ID3D11Texture2D* t = nullptr;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, nullptr, &t)) || !t) return false;
    ID3D11Texture2D* old = ghGrabPublish(gp, t, dev, w, h, f, out);
    if (old) ID3D11Texture2D_Release(old);
    return true;
}
void ghStamp(int gp, ID3D11Texture2D* t) { std::lock_guard<std::mutex> l(g_rmu); if (g_grab[gp].tex == t) g_grab[gp].frame = g_frame.load(); }   // the cell's picture of THIS frame is in the slot (compose_grab_get offers it for 30 frames)

int ghMatch(ID3D11DeviceContext* c, int m, int* cellOut) {   // SEH leaf: 0 = not a composite call, 1 = the main view's (clock advanced), 2 = cell *cellOut's (clock advanced), -1 = fault
    __try {
        const int clk = g_gh_clock.load(std::memory_order_relaxed);
        if (clk > g_gh_n) return 0;
        if (ID3D11DeviceContext_GetType(c) != D3D11_DEVICE_CONTEXT_IMMEDIATE) return 0;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DeviceContext_OMGetRenderTargets(c, 1, &rtv, nullptr);
        if (!rtv) return 0;
        ID3D11Resource* res = nullptr;
        ID3D11RenderTargetView_GetResource(rtv, &res);
        ID3D11RenderTargetView_Release(rtv);
        const uintptr_t rp = (uintptr_t)res;
        if (res) ID3D11Resource_Release(res);
        if (rp != g_gh_sig.T.p) return 0;                  // not a draw into T: the common case, nothing else is read
        const GCell& e = g_gh_sig.cell[clk];
        if (m != e.m) { g_gh_st.mismatch++; return 0; }
        float vp[4];
        if (ghVpQuery(c, vp) != 1) { g_gh_st.mismatch++; return 0; }
        for (int q = 0; q < 4; q++) if (std::fabs(vp[q] - e.vp[q]) > 0.5f) { g_gh_st.mismatch++; return 0; }
        GTex s;
        if (ghSrvQuery(c, (UINT)e.slot, 1, false, &s) < 0) return -1;
        if (s.p != e.src.p) { g_gh_st.mismatch++; return 0; }
        g_gh_clock.store(clk + 1, std::memory_order_relaxed);
        g_gh_st.matched[clk]++;
        if (clk == g_gh_sig.mainK) return 1;
        *cellOut = clk;
        return 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

struct GhX { ID3D11RenderTargetView* rtv[8]; ID3D11DepthStencilView* dsv; ID3D11Texture2D* g; int cell, gp; UINT box[4]; bool got, set; };   // what the redirect saved: every render target, the depth view, the cell's grab texture (references)
void ghRelX(GhX* x) {
    for (int i = 0; i < 8; i++) if (x->rtv[i]) { ID3D11RenderTargetView_Release(x->rtv[i]); x->rtv[i] = nullptr; }
    if (x->dsv) { ID3D11DepthStencilView_Release(x->dsv); x->dsv = nullptr; }
    if (x->g) { ID3D11Texture2D_Release(x->g); x->g = nullptr; }
}
int ghRestore(ID3D11DeviceContext* c, GhX* x) {   // SEH leaf, idempotent: put the saved targets back (if they were replaced), give the references back
    __try {
        if (x->set && x->got) { ID3D11DeviceContext_OMSetRenderTargets(c, 8, x->rtv, x->dsv); x->set = false; }
        ghRelX(x);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int ghBeginInner(ID3D11DeviceContext* c, GhX* x, int cell) {   // 1 = target swapped to D, 0 = not possible (state unchanged), no object with a destructor in here
    x->cell = cell;
    x->gp = g_gh_sig.cell[cell].gp;
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, x->rtv, &x->dsv);
    x->got = true;
    if (!x->rtv[0]) return 0;
    ID3D11UnorderedAccessView* uav[8] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11DeviceContext_OMGetRenderTargetsAndUnorderedAccessViews(c, 0, nullptr, nullptr, 0, 8, uav);
    bool anyU = false;
    for (int i = 0; i < 8; i++) if (uav[i]) { anyU = true; ID3D11UnorderedAccessView_Release(uav[i]); }
    if (anyU) { g_gh_st.uavSkip++; return 0; }   // swapping the targets would unbind them: leave this call alone
    D3D11_RENDER_TARGET_VIEW_DESC rd;
    memset(&rd, 0, sizeof rd);
    ID3D11RenderTargetView_GetDesc(x->rtv[0], &rd);
    UINT mip = 0;
    if (rd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) mip = rd.Texture2D.MipSlice;
    else if (rd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) mip = rd.Texture2DArray.MipSlice;
    ID3D11Resource* r0 = nullptr;
    ID3D11RenderTargetView_GetResource(x->rtv[0], &r0);
    GTex td;
    ghTexOf(r0, mip, &td);
    if (r0) ID3D11Resource_Release(r0);
    const GTex& T = g_gh_sig.T;
    if (td.p != T.p || td.w != T.w || td.h != T.h || td.fmt != T.fmt) { g_gh_st.staleT++; return 0; }   // not the target we learned (a pointer that was reused, a resolution change)
    if (td.samples != 1 || td.arr != 1 || td.mips != 1 || mip != 0) return 0;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext_GetDevice(c, &dev);
    if (!dev) { g_gh_st.noDevice++; return 0; }
    bool ok = true;
    if (!g_gh_D || g_gh_Ddev != dev || g_gh_Dw != td.w || g_gh_Dh != td.h || g_gh_Dfmt != td.fmt) {   // D = T's twin: same format / size, a render target only
        ghReleaseD();
        D3D11_TEXTURE2D_DESC dd;
        memset(&dd, 0, sizeof dd);
        dd.Width = td.w; dd.Height = td.h; dd.MipLevels = 1; dd.ArraySize = 1; dd.Format = (DXGI_FORMAT)td.fmt; dd.SampleDesc.Count = 1; dd.Usage = D3D11_USAGE_DEFAULT; dd.BindFlags = D3D11_BIND_RENDER_TARGET;
        D3D11_RENDER_TARGET_VIEW_DESC vd;
        memset(&vd, 0, sizeof vd);
        vd.Format = rd.Format != DXGI_FORMAT_UNKNOWN ? rd.Format : (DXGI_FORMAT)td.fmt;   // the same view format as T's (an _SRGB view of a typeless texture encodes exactly like the screen does)
        vd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ID3D11Texture2D* t2 = nullptr;
        ID3D11RenderTargetView* v2 = nullptr;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &dd, nullptr, &t2)) || !t2) ok = false;
        else if (FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)t2, &vd, &v2)) || !v2) { ID3D11Texture2D_Release(t2); ok = false; }
        else { g_gh_D = t2; g_gh_Drtv = v2; g_gh_Ddev = dev; g_gh_Dw = td.w; g_gh_Dh = td.h; g_gh_Dfmt = td.fmt; }
    }
    if (ok) {   // the cell's rectangle (its viewport) in D, copied into the cell's grab texture after the call
        const float* v = g_gh_sig.cell[cell].vp;
        const float x0 = std::floor(v[0]), y0 = std::floor(v[1]), x1 = std::ceil(v[0] + v[2]), y1 = std::ceil(v[1] + v[3]);
        x->box[0] = x0 < 0.f ? 0u : (unsigned)x0; x->box[1] = y0 < 0.f ? 0u : (unsigned)y0;
        x->box[2] = x1 > (float)td.w ? td.w : (unsigned)x1; x->box[3] = y1 > (float)td.h ? td.h : (unsigned)y1;
        ok = x->box[2] > x->box[0] && x->box[3] > x->box[1] && ghEnsureGrab(x->gp, dev, x->box[2] - x->box[0], x->box[3] - x->box[1], (DXGI_FORMAT)ghTyped(td.fmt), &x->g);
    }
    ID3D11Device_Release(dev);
    if (!ok) { g_gh_st.noDevice++; return 0; }
    const float z[4] = {0.f, 0.f, 0.f, 0.f};
    ID3D11DeviceContext_ClearRenderTargetView(c, g_gh_Drtv, z);   // a blended composite then starts from black, not from the previous cell
    ID3D11RenderTargetView* nr[8];
    memcpy(nr, x->rtv, sizeof nr);
    nr[0] = g_gh_Drtv;
    ID3D11DeviceContext_OMSetRenderTargets(c, 8, nr, x->dsv);
    x->set = true;
    if (g_gh_testFault.load(std::memory_order_relaxed) == 1) *(volatile int*)nullptr = 1;
    return 1;
}
int ghBegin(ID3D11DeviceContext* c, GhX* x, int cell) { __try { return ghBeginInner(c, x, cell); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; } }
int ghEndInner(ID3D11DeviceContext* c, GhX* x) {
    ID3D11DeviceContext_OMSetRenderTargets(c, 8, x->rtv, x->dsv);
    x->set = false;
    D3D11_BOX b = {x->box[0], x->box[1], 0, x->box[2], x->box[3], 1};
    ID3D11DeviceContext_CopySubresourceRegion(c, (ID3D11Resource*)x->g, 0, 0, 0, 0, (ID3D11Resource*)g_gh_D, 0, &b);
    ghStamp(x->gp, x->g);
    return 1;
}
int ghEnd(ID3D11DeviceContext* c, GhX* x) { __try { const int r = ghEndInner(c, x); ghRelX(x); return r; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; } }

bool ghFwdSeh(ID3D11DeviceContext* c, int m, const Tg& t, UINT a0, UINT a1, UINT a2, UINT a3) {   // SEH leaf: the original call of a redirect (a fault there must not leave our render target bound)
    __try {
        if (g_gh_testFault.load(std::memory_order_relaxed) == 3) *(volatile int*)nullptr = 1;
        if (m == M_D) fwdC(t, c, a0, a1); else fwdC(t, c, a0, a1, a2, a3);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Draw / DrawInstanced hook, immediate or deferred, hot bit 4 or 8. true = this function forwarded the call itself (redirected); false = the hook forwards it.
bool ghDrawGo(ID3D11DeviceContext* c, int m, const Tg& t, UINT a0, UINT a1, UINT a2, UINT a3) {
    if (g_dead.load(std::memory_order_relaxed) || !g_gh_on.load(std::memory_order_relaxed)) return false;
    const int st = g_gh_state.load(std::memory_order_relaxed);
    if (st == GS_LEARN) { ghNoteCall(c, m, a0); return false; }
    if (st != GS_LOCKED) return false;
    {   // the cheap pre-filter: no COM call until the vertex count is the one the next expected composite call had when it was learned
        const int clk = g_gh_clock.load(std::memory_order_relaxed);
        if (clk > g_gh_n) return false;
        if (a0 != g_gh_sig.cell[clk].vc) { g_gh_st.pre++; return false; }
        g_gh_st.deep++;
    }
    int cell = 0;
    const int r = ghMatch(c, m, &cell);
    if (r < 0) { ghFault("the composite matcher"); return false; }
    if (r != 2 || !g_gh_redirect.load(std::memory_order_relaxed)) return false;
    GhX x;
    memset(&x, 0, sizeof x);
    t_fwd = true;   // everything below (our clear / target swap / copy, and the original call) is invisible to every hook of the chain
    const int b = ghBegin(c, &x, cell);
    if (b <= 0) {
        const int rr = ghRestore(c, &x);
        t_fwd = false;
        if (b < 0 || rr < 0) ghFault("the redirect");
        return false;   // the call goes through unchanged
    }
    if (!ghFwdSeh(c, m, t, a0, a1, a2, a3)) {   // the original call itself faulted: put our target swap back, latch, and let the call count as done
        ghRestore(c, &x);
        t_fwd = false;
        ghFault("the redirected call");
        return true;
    }
    const int e = ghEnd(c, &x);
    if (e < 0) { ghRestore(c, &x); ghFault("the redirect"); }
    t_fwd = false;
    if (e > 0) g_gh_st.redirected++;
    return true;
}

bool readPtr(const void* at, void** out) { __try { *out = *(void* const*)at; return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool readBytes(const void* at, unsigned char* out, int n) { __try { memcpy(out, at, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }

std::string hexBytes(const unsigned char* f, int n) {
    std::string h;
    char b[4];
    for (int i = 0; i < n; i++) { snprintf(b, sizeof b, "%02X ", f[i]); h += b; }
    return h;
}

// ---- strategy A: the d3d11.dll thunk ----
// Decodes a context-method thunk into k1 / k2 (impl pointer at this+k1, the impl's `this` = this+k2); accepts only the exact known shape; nstack = stack arguments of the method (copied one slot down).
bool decodeThunk(const unsigned char* f, int nstack, Th* out, std::string& why) {
    int i = 0, S = -1, nmov = 0, nadd = 0, nc = 0, r10 = -1, cf[8] = {0}, ct[8] = {0};
    bool call = false, done = false;
    int rel = 0, callEnd = 0;
    while (i < 80 && !done) {
        const unsigned char* p = f + i;
        if (p[0] == 0x48 && p[1] == 0x83 && p[2] == 0xEC && i == 0) { S = p[3]; i += 4; }
        else if (p[0] == 0x44 && p[1] == 0x8B && p[2] == 0x54 && p[3] == 0x24 && !call) { r10 = p[4]; i += 5; }
        else if (p[0] == 0x44 && p[1] == 0x89 && p[2] == 0x54 && p[3] == 0x24 && !call && r10 >= 0 && nc < 8) { cf[nc] = r10; ct[nc++] = p[4]; r10 = -1; i += 5; }
        else if (p[0] == 0x48 && p[1] == 0x8B && p[2] == 0x81 && !call && nmov == 0) { memcpy(&out->k1, p + 3, 4); nmov++; i += 7; }
        else if (p[0] == 0x48 && p[1] == 0x81 && p[2] == 0xC1 && !call && nadd == 0) { memcpy(&out->k2, p + 3, 4); nadd++; i += 7; }
        else if (p[0] == 0xFF && p[1] == 0x15 && !call && nmov == 1 && nadd == 1) { memcpy(&rel, p + 2, 4); i += 6; callEnd = i; call = true; }
        else if (p[0] == 0x48 && p[1] == 0x83 && p[2] == 0xC4 && call && p[3] == S && p[4] == 0xC3) { i += 5; done = true; }
        else break;
    }
    if (!done || S < 0 || r10 >= 0) { why = "unknown instruction shape at +" + std::to_string(i); return false; }
    bool okc = nc == nstack;   // nstack stack arguments (5th, 6th ... argument of the callee) are copied one slot down: [S+0x28+8j] -> [0x20+8j]
    for (int j = 0; j < nstack && okc; j++) { bool hit = false; for (int q = 0; q < nc; q++) hit = hit || (cf[q] == S + 0x28 + 8 * j && ct[q] == 0x20 + 8 * j); okc = hit; }
    if (!okc) { why = nstack ? "stack argument copies differ from the expected set" : "unexpected stack argument copies"; return false; }
    if (out->k1 <= 0 || out->k1 > 0x10000 || out->k2 < 0 || out->k2 > 0x100000) { why = "offsets out of range"; return false; }
    void* target = nullptr;   // the call goes through an import slot: it must be the CFG dispatcher (rax = target) or a `jmp rax` stub, else rax is not the callee
    if (!readPtr(f + callEnd + rel, &target) || !target) { why = "call target unreadable"; return false; }
    HMODULE m = nullptr;
    bool ntdll = GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)target, &m) && m && m == GetModuleHandleA("ntdll.dll");
    bool jmprax = false;
    { void* w = nullptr; if (readPtr(target, &w)) jmprax = ((uintptr_t)w & 0xFFFF) == 0xE0FF; }
    if (!ntdll && !jmprax) { why = "call target is neither the CFG dispatcher (ntdll) nor a jmp-rax stub"; return false; }
    return true;
}

unsigned char* allocNear(const void* target) {   // a page within +-1.5 GB of target, for the pointer cells the 6-byte jumps go through
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t g = si.dwAllocationGranularity, t = (uintptr_t)target & ~(g - 1);
    for (uintptr_t d = g; d < 0x60000000u; d += g)
        for (int sgn = 0; sgn < 2; sgn++) {
            uintptr_t a = sgn ? t + d : t - d;
            void* p = VirtualAlloc((void*)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (p) return (unsigned char*)p;
        }
    return nullptr;
}

// Replace the 8 bytes at fn with `jmp [cell]` (FF 25 rel32) + the two old bytes, in one aligned compare-exchange. false = not aligned / changed under us / protect failed.
bool patchThunk(unsigned char* fn, void** cell, void* hook) {
    if ((uintptr_t)fn & 7) return false;
    *cell = hook;
    int64_t rel = (int64_t)((unsigned char*)cell - (fn + 6));
    if (rel > INT32_MAX || rel < INT32_MIN) return false;
    unsigned char nb[8];
    memcpy(nb, fn, 8);
    nb[0] = 0xFF; nb[1] = 0x25;
    int32_t r32 = (int32_t)rel;
    memcpy(nb + 2, &r32, 4);
    LONG64 expect, want;
    memcpy(&expect, fn, 8);
    memcpy(&want, nb, 8);
    DWORD prot;
    if (!VirtualProtect(fn, 8, PAGE_EXECUTE_READWRITE, &prot)) return false;
    bool ok = InterlockedCompareExchange64((volatile LONG64*)fn, want, expect) == expect;
    VirtualProtect(fn, 8, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), fn, 8);
    return ok;
}

// ---- strategy B: generic inline detour ----
const int PATCH_LEN = 14;   // FF 25 00 00 00 00 + absolute 64-bit address
struct Rip { int dispAt = -1; int reg = 0; };   // a RELOCATABLE RIP-relative load: offset of its disp32 inside the prologue, destination register 0..15 (dispAt -1 = not one)
struct Pro { int bounds[24]; int nb = 0; int len = 0; Rip rip[24]; };   // rip[j] belongs to the instruction that ends at bounds[j]

// Length of ONE instruction that is safe to copy verbatim to another address, or 0 (why = the reason). Accepts a small whitelist (push, nop, mov / lea / xor / test / add / sub with register or [reg+disp] operands); `mov r64,[rip+disp32]` only when rp is given (the caller relocates it). Every branch, call, ret, other RIP-relative operand or unknown opcode is refused.
int insnLen(const unsigned char* p, int avail, std::string& why, Rip* rp = nullptr) {
    int k = 0;
    unsigned char rex = 0;
    auto need = [&](int n) { return n <= avail; };
    if (!need(1)) { why = "ran out of bytes"; return 0; }
    if ((p[0] & 0xF0) == 0x40) { rex = p[0]; k = 1; }
    if (!need(k + 1)) { why = "ran out of bytes"; return 0; }
    unsigned char op = p[k++];
    char b[48];
    if (op >= 0x50 && op <= 0x57) return k;
    if (op == 0x90 && !rex) return k;
    if (op >= 0xB8 && op <= 0xBF) { int n = k + ((rex & 8) ? 8 : 4); if (!need(n)) { why = "ran out of bytes"; return 0; } return n; }
    bool modrm = op == 0x88 || op == 0x89 || op == 0x8A || op == 0x8B || op == 0x8D || op == 0x31 || op == 0x33 || op == 0x85 || op == 0x83 || op == 0x81;
    if (!modrm) {
        if (op == 0xE8 || op == 0xE9 || op == 0xEB || (op >= 0x70 && op <= 0x7F) || op == 0xC3 || op == 0xC2 || op == 0xCC || op == 0xFF || op == 0xCB || op == 0xCA) snprintf(b, sizeof b, "branch / call / ret opcode %02X", op);
        else snprintf(b, sizeof b, "unknown opcode %02X", op);
        why = b;
        return 0;
    }
    if (!need(k + 1)) { why = "ran out of bytes"; return 0; }
    unsigned char m = p[k++];
    int mod = m >> 6, reg = (m >> 3) & 7, rm = m & 7;
    if (op == 0x83 || op == 0x81) { if (mod != 3 || (reg != 0 && reg != 5)) { why = "83/81 form other than add/sub reg,imm"; return 0; } int n = k + (op == 0x83 ? 1 : 4); if (!need(n)) { why = "ran out of bytes"; return 0; } return n; }
    if (mod == 3) { if (op == 0x8D) { why = "lea with a register operand"; return 0; } return k; }
    if (mod == 0 && rm == 5) {
        if (op == 0x8B && (rex & 8) && rp) { if (!need(k + 4)) { why = "ran out of bytes"; return 0; } rp->dispAt = k; rp->reg = reg | ((rex & 4) ? 8 : 0); return k + 4; }   // mov r64,[rip+disp32]: 48 8B /r (REX.R = 4 extends the register)
        why = "RIP-relative operand (only mov r64,[rip+disp32] can be relocated)";
        return 0;
    }
    if (rm == 4) {
        if (!need(k + 1)) { why = "ran out of bytes"; return 0; }
        unsigned char sib = p[k++];
        if (mod == 0 && (sib & 7) == 5) { why = "SIB without base (absolute)"; return 0; }
    }
    k += mod == 1 ? 1 : (mod == 2 ? 4 : 0);
    if (!need(k)) { why = "ran out of bytes"; return 0; }
    return k;
}

// Whole instructions covering at least minLen bytes. all = keep decoding past that; an undecodable instruction only matters when it comes BEFORE minLen bytes are covered.
bool decodePrologue(const unsigned char* b, int avail, int minLen, bool all, Pro* o, std::string& why) {
    why.clear();
    int i = 0;
    std::string w;
    while (i < avail && o->nb < 24 && (all || i < minLen)) {
        Rip rp;
        int n = insnLen(b + i, avail - i, w, &rp);
        if (!n) { why = w + " at +" + std::to_string(i); break; }
        if (rp.dispAt >= 0) rp.dispAt += i;
        o->rip[o->nb] = rp;
        i += n;
        o->bounds[o->nb++] = i;
    }
    for (int j = 0; j < o->nb; j++) if (o->bounds[j] >= minLen) { o->len = o->bounds[j]; return true; }
    if (why.empty()) why = "function shorter than " + std::to_string(minLen) + " bytes (" + std::to_string(i) + " readable)";
    return false;
}

std::atomic<int> g_last_susp{0}, g_last_tries{0};

// Why the last patchInline call refused (the callers hold g_imu: one call at a time). Counts add up over the attempts; filled with plain stores inside the suspension window, turned into text by patchWhy() afterwards.
struct PatchDiag {
    int attempts, threads, gone, openFail, suspFail, ctxFail, overflow, inside, snapFail, protFail, late, fault;   // gone = a thread that exited between the snapshot and the suspension (harmless, not counted as a failure); late = threads created after the first snapshot (found by the re-check once the others were suspended)
    DWORD openErr, suspErr, ctxErr, protErr, snapErr, insideTid, lateTid;
    unsigned long long insideOff;
    bool changed; int changedAt; unsigned char expect[PATCH_LEN], actual[PATCH_LEN];
};
PatchDiag g_pd;

std::string patchWhy() {   // after a refused patchInline: the cause(s), one phrase each; a changed-bytes refusal prints what we expected and what is there now
    const PatchDiag& d = g_pd;
    char b[256];
    std::string s;
    auto add = [&](const char* t) { if (!s.empty()) s += "; "; s += t; };
    if (d.changed) {
        snprintf(b, sizeof b, "the bytes changed since they were decoded (attempt %d); expected %s| actual %s", d.changedAt, hexBytes(d.expect, PATCH_LEN).c_str(), hexBytes(d.actual, PATCH_LEN).c_str());
        return b;
    }
    if (d.snapFail) { snprintf(b, sizeof b, "the thread snapshot failed (error %lu)", (unsigned long)d.snapErr); add(b); }
    if (d.inside) { snprintf(b, sizeof b, "thread %lu was executing inside the patched bytes (rip = target+0x%llx) in %d attempt(s)", (unsigned long)d.insideTid, d.insideOff, d.inside); add(b); }
    if (d.openFail) { snprintf(b, sizeof b, "%d thread open(s) failed (last error %lu)", d.openFail, (unsigned long)d.openErr); add(b); }
    if (d.suspFail) { snprintf(b, sizeof b, "%d thread suspension(s) failed (last error %lu)", d.suspFail, (unsigned long)d.suspErr); add(b); }
    if (d.ctxFail) { snprintf(b, sizeof b, "%d GetThreadContext call(s) failed (last error %lu)", d.ctxFail, (unsigned long)d.ctxErr); add(b); }
    if (d.late) { snprintf(b, sizeof b, "%d thread(s) appeared after the first snapshot (e.g. thread %lu): the attempt was not safe", d.late, (unsigned long)d.lateTid); add(b); }
    if (d.fault) { snprintf(b, sizeof b, "an exception inside the suspension window (%d time(s)): every thread was resumed", d.fault); add(b); }
    if (d.overflow) add("more than 512 threads");
    if (d.protFail) { snprintf(b, sizeof b, "VirtualProtect failed %d time(s) (last error %lu)", d.protFail, (unsigned long)d.protErr); add(b); }
    if (s.empty()) s = "no cause recorded";
    snprintf(b, sizeof b, " [%d attempt(s), %d other thread(s) a time, %d exited meanwhile]", d.attempts, d.threads, d.gone);
    return s + b;
}

// Threads of this process without the toolhelp snapshot (which allocates from the heap): NtQuerySystemInformation into a buffer allocated beforehand.
typedef LONG(NTAPI* NtQsiFn)(ULONG, PVOID, ULONG, PULONG);
NtQsiFn g_ntQsi = nullptr;
unsigned char* g_ntBuf = nullptr;
const ULONG NT_BUF = 4u << 20;
void ntPrepare() {
    if (!g_ntQsi) { HMODULE m = GetModuleHandleA("ntdll.dll"); if (m) g_ntQsi = (NtQsiFn)GetProcAddress(m, "NtQuerySystemInformation"); }
    if (!g_ntBuf) g_ntBuf = (unsigned char*)VirtualAlloc(nullptr, NT_BUF, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}
int ntThreads(DWORD pid, DWORD* out, int max) {   // thread ids of the process (first `max` stored), their number; -1 = not available. No heap, no lock.
    if (!g_ntQsi || !g_ntBuf) return -1;
    ULONG len = 0;
    if (g_ntQsi(5, g_ntBuf, NT_BUF, &len) < 0) return -1;
    unsigned char* p = g_ntBuf;
    for (int guard = 0; guard < 100000; guard++) {
        const ULONG next = *(ULONG*)p, nthr = *(ULONG*)(p + 4);
        if (*(ULONG_PTR*)(p + 0x50) == (ULONG_PTR)pid) {
            int n = 0;
            for (ULONG i = 0; i < nthr; i++) { if (n < max) out[n] = (DWORD)*(ULONG_PTR*)(p + 0x100 + (size_t)i * 0x50 + 0x30); n++; }
            return n;
        }
        if (!next) return -1;
        p += next;
    }
    return -1;
}
void (*g_testAfterSuspend)() = nullptr;
std::atomic<int> g_testFaultWindow{0};
std::atomic<int> g_testNoNt{0};
// The window's exception filter: everything is caught (the resume loop must run) EXCEPT a stack overflow, which is not survivable here and goes on to the process's own handler.
int windowFilter(DWORD code) { return code == EXCEPTION_STACK_OVERFLOW ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER; }

// Overwrite len bytes at fn with nb while every other thread is suspended and none is executing inside [fn, fn+len); up to 5 attempts. `expect` = the bytes decoded: a mismatch refuses at once.
// Between the first SuspendThread and the last ResumeThread: no heap allocation, no logging, no lock of ours; a thread that cannot be opened or suspended makes the attempt unsafe. The reason of a refusal is in g_pd (patchWhy()).
bool patchInline(unsigned char* fn, const unsigned char* nb, const unsigned char* expect, int len) {
    HANDLE hs[512];
    DWORD tids[512];
    bool sus[512];
    const DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    memset(&g_pd, 0, sizeof g_pd);
    g_last_tries = 0; g_last_susp = 0;
    ntPrepare();
    // known to be unsafe BEFORE the window (the re-check of the thread list needs NtQuerySystemInformation and its buffer): refuse now, nobody is suspended for nothing
    if (!g_ntQsi || !g_ntBuf || g_testNoNt.load(std::memory_order_relaxed)) { g_pd.snapFail++; g_pd.snapErr = g_ntQsi ? ERROR_OUTOFMEMORY : ERROR_PROC_NOT_FOUND; return false; }
    for (int attempt = 1; attempt <= 5; attempt++) {
        g_last_tries = attempt;
        g_pd.attempts = attempt;
        int nh = 0;
        bool unsafe = false;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) { g_pd.snapFail++; g_pd.snapErr = GetLastError(); return false; }
        THREADENTRY32 te;
        te.dwSize = sizeof te;
        if (Thread32First(snap, &te)) do {
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
            if (nh >= 512) { g_pd.overflow++; unsafe = true; continue; }
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
            if (!h && GetLastError() == ERROR_ACCESS_DENIED) h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);   // the exit-code query is only a refinement
            if (h) { hs[nh] = h; tids[nh] = te.th32ThreadID; sus[nh++] = false; }
            else { const DWORD er = GetLastError(); if (er == ERROR_INVALID_PARAMETER) g_pd.gone++; else { g_pd.openFail++; g_pd.openErr = er; unsafe = true; } }   // 87 = no such thread any more
        } while (Thread32Next(snap, &te));
        CloseHandle(snap);
        g_pd.threads = nh;
        if (unsafe) {   // a thread that cannot be opened / more than 512 threads: known before anything is suspended -> no window at all (overflow cannot get better; an open failure gets the usual retries, which cost nothing)
            for (int i = 0; i < nh; i++) CloseHandle(hs[i]);
            if (g_pd.overflow) return false;
            Sleep(1);
            continue;
        }
        int ns = 0;
        bool done = false, changed = false;
        __try {   // ---- the window: every path out of here goes through the resume loop below ----
            for (int i = 0; i < nh; i++) {
                sus[i] = true;   // recorded BEFORE the call: whatever happens inside / right after it, the resume loop resumes this thread (ResumeThread on one that was never suspended is a no-op)
                if (SuspendThread(hs[i]) != (DWORD)-1) { ns++; continue; }
                sus[i] = false;
                const DWORD er = GetLastError();
                DWORD ec = STILL_ACTIVE;
                if (GetExitCodeThread(hs[i], &ec) && ec != STILL_ACTIVE) g_pd.gone++;   // died between the open and the suspension
                else { g_pd.suspFail++; g_pd.suspErr = er; unsafe = true; }
            }
            if (g_testAfterSuspend) g_testAfterSuspend();
            if (g_testFaultWindow.load(std::memory_order_relaxed) == 1) *(volatile int*)nullptr = 1;
            if (!unsafe) {   // the re-check: threads created since the first snapshot
                for (int round = 0; round < 3 && !unsafe; round++) {
                    DWORD now[1024];
                    const int cnt = ntThreads(pid, now, 1024);
                    if (cnt < 0 || cnt > 1024) { g_pd.snapFail++; g_pd.snapErr = (DWORD)-1; unsafe = true; break; }
                    int added = 0;
                    for (int q = 0; q < cnt; q++) {
                        if (now[q] == me) continue;
                        int k = 0;
                        while (k < nh && tids[k] != now[q]) k++;
                        if (k < nh) continue;   // known
                        added++;
                        g_pd.late++; g_pd.lateTid = now[q];
                        if (nh >= 512) { g_pd.overflow++; unsafe = true; continue; }
                        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, now[q]);
                        if (!h && GetLastError() == ERROR_ACCESS_DENIED) h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, now[q]);
                        if (!h) { if (GetLastError() == ERROR_INVALID_PARAMETER) g_pd.gone++; else { g_pd.openFail++; g_pd.openErr = GetLastError(); unsafe = true; } continue; }
                        const int lk = nh++;   // the handle is in the table BEFORE the suspension (an exception after SuspendThread still ends in the resume loop)
                        hs[lk] = h; tids[lk] = now[q]; sus[lk] = true;
                        if (SuspendThread(h) != (DWORD)-1) { ns++; if (g_testFaultWindow.load(std::memory_order_relaxed) == 2) *(volatile int*)nullptr = 1; }
                        else { sus[lk] = false; DWORD ec = STILL_ACTIVE; if (GetExitCodeThread(h, &ec) && ec != STILL_ACTIVE) g_pd.gone++; else { g_pd.suspFail++; g_pd.suspErr = GetLastError(); unsafe = true; } }
                    }
                    if (!added) break;
                    if (round == 2) unsafe = true;   // still growing after three rounds: not safe
                }
            }
            for (int i = 0; i < nh && !unsafe; i++) {
                if (!sus[i]) continue;
                CONTEXT cx;
                memset(&cx, 0, sizeof cx);
                cx.ContextFlags = CONTEXT_CONTROL;
                if (!GetThreadContext(hs[i], &cx)) { g_pd.ctxFail++; g_pd.ctxErr = GetLastError(); unsafe = true; }
                else if (cx.Rip >= (DWORD64)(uintptr_t)fn && cx.Rip < (DWORD64)(uintptr_t)fn + (DWORD64)len) { g_pd.inside++; g_pd.insideTid = tids[i]; g_pd.insideOff = cx.Rip - (DWORD64)(uintptr_t)fn; unsafe = true; }
            }
            if (!unsafe) {
                if (memcmp(fn, expect, len) != 0) { changed = true; g_pd.changed = true; g_pd.changedAt = attempt; memcpy(g_pd.expect, expect, len < PATCH_LEN ? len : PATCH_LEN); memcpy(g_pd.actual, fn, len < PATCH_LEN ? len : PATCH_LEN); }
                else {
                    DWORD prot;
                    if (VirtualProtect(fn, len, PAGE_EXECUTE_READWRITE, &prot)) { memcpy(fn, nb, len); VirtualProtect(fn, len, prot, &prot); FlushInstructionCache(GetCurrentProcess(), fn, len); done = true; }
                    else { g_pd.protFail++; g_pd.protErr = GetLastError(); }
                }
            }
        } __except (windowFilter(GetExceptionCode())) { g_pd.fault++; done = false; }
        for (int i = 0; i < nh; i++) if (sus[i]) ResumeThread(hs[i]);   // everybody runs again FIRST, only then the handles go
        for (int i = 0; i < nh; i++) CloseHandle(hs[i]);
        g_last_susp = ns;
        if (done) return true;
        if (changed) return false;
        Sleep(1);
    }
    return false;
}

void jumpTo(unsigned char* at, const void* abs) { at[0] = 0xFF; at[1] = 0x25; memset(at + 2, 0, 4); memcpy(at + 6, &abs, 8); }

// The relocated prologue + an absolute jump to fn+len: `mov r64,[rip+disp32]` becomes `mov r64,imm64` + `mov r64,[r64]` (flags untouched); other instructions are copied byte for byte.
unsigned char* makeTrampoline(const unsigned char* code, const unsigned char* fn, const Pro& pro) {
    const int len = pro.len;
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return nullptr;
    int o = 0, s = 0;
    for (int j = 0; j < pro.nb && pro.bounds[j] <= len; j++) {
        const int e = pro.bounds[j];
        if (pro.rip[j].dispAt < 0) { memcpy(t + o, code + s, e - s); o += e - s; }
        else {
            int32_t disp;
            memcpy(&disp, code + pro.rip[j].dispAt, 4);
            const uint64_t abs = (uint64_t)(uintptr_t)(fn + e) + (uint64_t)(int64_t)disp;   // RIP = the end of the instruction
            const int r = pro.rip[j].reg, lo = r & 7, hi = r >> 3;
            t[o++] = (unsigned char)(0x48 | hi); t[o++] = (unsigned char)(0xB8 + lo);
            memcpy(t + o, &abs, 8); o += 8;
            t[o++] = (unsigned char)(0x48 | (hi ? 5 : 0)); t[o++] = 0x8B;
            if (lo == 4) { t[o++] = (unsigned char)((lo << 3) | 4); t[o++] = 0x24; }
            else if (lo == 5) { t[o++] = (unsigned char)(0x40 | (lo << 3) | 5); t[o++] = 0x00; }
            else t[o++] = (unsigned char)((lo << 3) | lo);
        }
        s = e;
    }
    jumpTo(t + o, fn + len);
    FlushInstructionCache(GetCurrentProcess(), t, 256);
    return t;
}

std::string modText(const unsigned char* a) {   // "dxgi.dll+0x11b7e0" (file name only), or the raw address when it is in no module
    char b[MAX_PATH + 40];
    HMODULE m = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m) || !m) { snprintf(b, sizeof b, "<no module>@%p", (const void*)a); return b; }
    char p[MAX_PATH] = {0};
    GetModuleFileNameA(m, p, MAX_PATH);
    const char* s = strrchr(p, '\\');
    snprintf(b, sizeof b, "%s+0x%llx", s ? s + 1 : p, (unsigned long long)(a - (const unsigned char*)m));
    return b;
}

struct Cand { unsigned char* fn; int slot; std::string who; bool req; unsigned char bytes[32]; int got = 0; int kind = K_NONE; Th th; Pro pro; std::string why; void** slotp = nullptr; bool done = false; bool tref = false; /* slotp: the vtable cell the target was read from; done: a census target hooked by an earlier attempt */ };
struct TestBaseCand { void* fn; int slot; bool refuse; };
std::vector<TestBaseCand> g_testBaseCands;

const int kBaseM[2] = {M_DI, M_DII}, kCensusM[M_COUNT - M_D] = {M_D, M_DINST, M_CR, M_CSR, M_RS, M_DISP};   // (the census / rules take the first five; gphide also the sixth, Dispatch) the methods the skip filter / the compose census hook (Cand::slot = index into kM)

bool inImage(const void* p) {   // inside a loaded module (a static vtable lives there; d3d11's per-context copies are heap)
    HMODULE m = nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)p, &m) && m;
}

void addCtx(std::vector<Cand>& v, ID3D11DeviceContext* c, const char* who, bool req, const int* ms, int nms) {
    void** vt = *(void***)c;
    for (int mi = 0; mi < nms; mi++) {
        const int s = ms[mi];
        Cand k;
        k.fn = (unsigned char*)vt[kM[s].vslot]; k.slot = s; k.who = who; k.req = req; k.slotp = &vt[kM[s].vslot];
        for (Cand& o : v) if (o.fn == k.fn && o.slot == s) { o.who += std::string(" ") + who; o.req = o.req || req; if (!inImage(o.slotp) && inImage(k.slotp)) o.slotp = k.slotp; goto next; }   // prefer a static vtable cell (strategy C below)
        v.push_back(k);
    next:;
    }
}

// Strategy C: swap the context's vtable cell itself with ONE aligned pointer compare-exchange (no thread suspended). Only for a vtable that is static inside a module; the hook forwards to the original with `this` unchanged (the caller sets tramp = fn); calls that bypass the cell are not seen.
void (*g_testBeforeSwap)(void* fn) = nullptr;
bool swapVtable(void** slot, void* fn, void* hook, std::string& why) {
    if (!slot || !inImage(slot)) { why = "the vtable is a heap copy, not part of a module image"; return false; }
    DWORD prot = 0, np = PAGE_READWRITE;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(slot, &mbi, sizeof mbi)) { const DWORD pp = mbi.Protect & 0xFF; if (pp == PAGE_EXECUTE || pp == PAGE_EXECUTE_READ || pp == PAGE_EXECUTE_READWRITE || pp == PAGE_EXECUTE_WRITECOPY) np = PAGE_EXECUTE_READWRITE; }   // never drop EXEC from a page that has it (a cell inside a code section)
    if (!VirtualProtect(slot, sizeof(void*), np, &prot)) { char b[96]; snprintf(b, sizeof b, "VirtualProtect on the vtable cell failed (error %lu)", (unsigned long)GetLastError()); why = b; return false; }
    if (g_testBeforeSwap) g_testBeforeSwap(fn);
    const bool ok = InterlockedCompareExchangePointer((PVOID volatile*)slot, hook, fn) == fn;
    VirtualProtect(slot, sizeof(void*), prot, &prot);
    if (!ok) why = "the vtable cell no longer points to the target";
    return ok;
}

// ---- compose census install state (all under g_imu): which targets are hooked, what was left over, when the next attempt is due ----
struct CDone { unsigned char* fn; int slot; };
std::vector<CDone> g_cdone;                // census targets hooked so far: a retry never touches them again
std::vector<CDone> g_bdone;                // the skip filter's DrawIndexed / DrawIndexedInstanced targets hooked so far (same rule)
int g_nbase = 0;                           // g_tg / kHkDI slots used (only a successful patch uses one up)
bool g_force_fail_base = false;
void* g_testLastTr = nullptr;
bool inSelf(const void* p) {               // inside OUR module: a vtable cell we swapped (strategy C) holds one of our hooks, which a fresh enumeration must not take for a new target
    static HMODULE self = nullptr;
    if (!self) GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&hkDI<0>, &self);
    HMODULE m = nullptr;
    return self && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)p, &m) && m == self;
}
int g_cn[M_COUNT - M_D] = {0, 0, 0, 0, 0, 0}; // census hook slots used per method (index into g_ctg / kHkC)
int g_c_missing = 0;                       // hookable targets of the last attempt whose patch was refused (0 = nothing left to retry)
std::vector<Cand> g_ccs;                   // the targets found by the last full enumeration (a retry on the next Present reuses them: no throwaway device a frame)
bool g_ccs_game = false;
int g_force_refuse = 0, g_force_how = 0;
const int CC_TRIES = 8, CC_GAP_MS = 250;   // a census install that left targets unhooked is tried again every CC_GAP_MS on the Present thread, CC_TRIES attempts in all
int g_c_left = 0;                          // attempts left for the current trigger
std::atomic<ULONGLONG> g_c_next{0};        // tick of the next attempt (the Present hook gates on it)

// census = false: the skip filter's two draw slots (all targets required); census = true: the census / rules methods (every target optional). sc = the game's swap chain (render thread) or nullptr. reuse (census only): a retry reuses the earlier target list and never touches hooked targets again. Caller holds g_imu.
std::atomic<bool> g_dispTried{false};      // a census install asked for the Dispatch hook (gphide) and has run once (hooked or not: it is optional)
bool installHooks(std::string& err, void* sc, bool census = false, bool reuse = false, bool withDisp = false) {
    const char* pf = census ? "composecensus:" : "skipdraw:";
    const int* ms = census ? kCensusM : kBaseM;
    const int nms = census ? (withDisp ? M_COUNT - M_D : M_COUNT - M_D - 1) : 2;
    if (census ? (g_cinstalled.load() && !g_c_missing && (!withDisp || g_dispTried.load())) : g_installed.load()) return true;
    if (g_force_fail || (!census && g_force_fail_base)) { err = "install forced to fail (test)"; logf("%s hook install failed: %s, %s", pf, err.c_str(), census ? "census not run" : "skip rules ignored"); return false; }
    std::string why;
    std::vector<Cand> cs;
    bool game = false;
    if (census && reuse && !g_ccs.empty()) { cs = g_ccs; game = g_ccs_game; for (Cand& c : cs) { c.kind = K_NONE; c.got = 0; c.why.clear(); c.pro = Pro(); } }
    else {
        ID3D11Device *dev = nullptr, *gdev = nullptr;
        ID3D11DeviceContext *ctx = nullptr, *def = nullptr, *gctx = nullptr, *gdef = nullptr;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
        if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
        if (sc && SUCCEEDED(IDXGISwapChain_GetDevice((IDXGISwapChain*)sc, IID_ID3D11Device, (void**)&gdev)) && gdev) {   // the game's own device: its contexts are the ones that matter
            ID3D11Device_GetImmediateContext(gdev, &gctx);
            ID3D11Device_CreateDeferredContext(gdev, 0, &gdef);
        }
        game = gctx != nullptr;
        if (FAILED(hr)) { char b[64]; snprintf(b, sizeof b, "dummy device 0x%08lX", (unsigned long)hr); if (!game) why = b; ctx = nullptr; }
        else if (FAILED(hr = ID3D11Device_CreateDeferredContext(dev, 0, &def))) { char b[64]; snprintf(b, sizeof b, "CreateDeferredContext 0x%08lX", (unsigned long)hr); if (!game) why = b; }
        if (why.empty()) {
            if (gctx) addCtx(cs, gctx, "game-imm", !census, ms, nms);
            if (gdef) addCtx(cs, gdef, "game-def", !census, ms, nms);
            if (ctx) addCtx(cs, ctx, "probe-imm", !game && !census, ms, nms);
            if (def) addCtx(cs, def, "probe-def", !game && !census, ms, nms);
            if (ctx && def) {   // d3d11.dll switches an immediate context's draw slots to other functions once a command list has been executed on it: look at those too (best effort)
                ID3D11CommandList* cl = nullptr;
                if (SUCCEEDED(ID3D11DeviceContext_FinishCommandList(def, FALSE, &cl)) && cl) {
                    ID3D11DeviceContext_ExecuteCommandList(ctx, cl, FALSE);
                    ID3D11CommandList_Release(cl);
                    addCtx(cs, ctx, "probe-imm-exec", false, ms, nms);
                }
            }
        }
        if (def) ID3D11DeviceContext_Release(def);
        if (ctx) ID3D11DeviceContext_Release(ctx);
        if (dev) ID3D11Device_Release(dev);
        if (gdef) ID3D11DeviceContext_Release(gdef);
        if (gctx) ID3D11DeviceContext_Release(gctx);
        if (gdev) ID3D11Device_Release(gdev);
        if (census && why.empty()) { g_ccs = cs; g_ccs_game = game; }
    }
    if (!census && !g_testBaseCands.empty()) {
        cs.clear(); why.clear();
        for (const TestBaseCand& t : g_testBaseCands) { Cand k; k.fn = (unsigned char*)t.fn; k.slot = t.slot; k.who = "test"; k.req = true; k.tref = t.refuse; cs.push_back(k); }
    }
    HMODULE d3d11 = GetModuleHandleA("d3d11.dll");
    // decide the strategy of every target and log it (nothing is patched yet)
    for (size_t i = 0; i < cs.size() && why.empty(); i++) {
        Cand& c = cs[i];
        { for (const CDone& d : (census ? g_cdone : g_bdone)) if (d.fn == c.fn && d.slot == c.slot) c.done = true; if (!c.done && inSelf(c.fn)) c.done = true; if (c.done) continue; }   // hooked by an earlier attempt / already one of our own hooks (a swapped vtable cell)
        for (int n : {32, 24, 16, 8}) if (readBytes(c.fn, c.bytes, n)) { c.got = n; break; }
        std::string wa, wb;
        if (!c.got) c.why = "target unreadable";
        else {
            HMODULE m = nullptr;
            bool inD3d = GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)c.fn, &m) && m && m == d3d11;
            if (inD3d && decodeThunk(c.fn, kM[c.slot].nstack, &c.th, wa)) c.kind = K_A;
            else if (decodePrologue(c.bytes, c.got, PATCH_LEN, false, &c.pro, wb)) c.kind = K_B;
            else c.why = std::string("A: ") + (inD3d ? wa : "not in d3d11.dll") + "; B: " + wb;
        }
        if (census && g_cn[c.slot - M_D] >= MAXPM && c.kind) { c.kind = K_NONE; c.why = "more distinct targets of this method than the census table holds"; }
        if (census && c.kind) {
            for (size_t j = 0; j < i; j++) if (cs[j].kind && cs[j].slot != c.slot && cs[j].fn == c.fn) { c.kind = K_NONE; c.why = std::string("same function as the ") + kM[cs[j].slot].name + " target (linker-folded): a second patch would overwrite the first one's cell"; break; }
            if (c.kind) for (const CDone& d : g_cdone) if (d.fn == c.fn && d.slot != c.slot) { c.kind = K_NONE; c.why = std::string("same function as the ") + kM[d.slot].name + " target (linker-folded): a second patch would overwrite the first one's cell"; break; }
        }
        char sb[160];
        if (c.kind == K_A) snprintf(sb, sizeof sb, "strategy A (d3d11 thunk, impl at this+0x%x, this+0x%x)", c.th.k1, c.th.k2);
        else if (c.kind == K_B) snprintf(sb, sizeof sb, "strategy B (inline %d-byte detour, %d bytes relocated)", PATCH_LEN, c.pro.len);
        else snprintf(sb, sizeof sb, "REFUSED %s", c.req ? "(required)" : "(optional, skipped)");
        if (!(census && reuse)) logf("%s target %u/%u %s slot %d [%s] = %s bytes %s-> %s%s%s", pf, (unsigned)i + 1, (unsigned)cs.size(), kM[c.slot].name, kM[c.slot].vslot, c.who.c_str(), modText(c.fn).c_str(), hexBytes(c.bytes, c.got < 24 ? c.got : 24).c_str(), sb, c.kind ? "" : ": ", c.kind ? "" : c.why.c_str());
        if (c.kind == K_NONE && c.req) why = std::string(kM[c.slot].name) + " target " + modText(c.fn) + " not hookable: " + c.why;
    }
    int nA = 0, nB = 0, nC = 0, miss = 0;
    std::string missList;
    if (why.empty()) {
        unsigned char* page = nullptr;
        for (const Cand& c : cs) if (c.kind == K_A && !page) page = allocNear(c.fn);
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&hkDI<0>, &self)) why = "cannot pin the dll";   // thunks / detours are never restored
        for (const Cand& c : cs) if (c.kind == K_A && !page) why = "no memory page within 2 GB of d3d11.dll";
        for (size_t i = 0; i < cs.size() && why.empty(); i++) {
            Cand& c = cs[i];
            if (c.kind == K_NONE) continue;
            const int o = census ? g_cn[c.slot - M_D] : g_nbase;   // the next free hook (only a successful patch uses it up)
            if (census && o >= MAXPM) { logf("%s %s target %s: more targets of this method than the census table holds, skipped", pf, kM[c.slot].name, modText(c.fn).c_str()); continue; }
            if (!census && o >= MAXTG) { why = std::string(kM[c.slot].name) + " target " + modText(c.fn) + " refused: more than " + std::to_string(MAXTG) + " distinct draw targets (all hook slots are taken)"; break; }
            // the hook slot is the NEXT FREE one (o), never the target's position in this enumeration (i): a slot that a live hook uses must never be handed out again
            void* hk = census ? kHkC[c.slot - M_D][o] : (c.slot ? kHkDII[o] : kHkDI[o]);
            Tg& tg = census ? g_ctg[c.slot - M_D][o] : g_tg[o];
            tg.kind = c.kind; tg.th = c.th;
            std::string fail;   // census: a target that cannot be patched is logged and skipped (a later attempt tries again), the others go on
            bool viaVt = false;
            if (c.kind == K_A) {
                if (!patchThunk(c.fn, &((void**)page)[i], hk)) fail = std::string(kM[c.slot].name) + " thunk patch failed (unaligned, changed under us, or VirtualProtect)";
                else nA++;
            } else {
                unsigned char* tr = makeTrampoline(c.bytes, c.fn, c.pro);
                g_testLastTr = tr;
                unsigned char nb[PATCH_LEN];
                jumpTo(nb, hk);
                tg.tramp = tr;
                if (!tr) fail = "no memory for the trampoline";
                else {
                    bool ok;
                    std::string what;   // why it was refused
                    HMODULE fm = nullptr;
                    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)c.fn, &fm);
                    const bool inj = g_force_refuse > 0 && fm != d3d11;
                    if (c.tref) { ok = false; what = "injected refusal (test)"; memset(&g_pd, 0, sizeof g_pd); }
                    else if (inj && g_force_how == 0) { g_force_refuse--; ok = false; what = "injected refusal (test)"; memset(&g_pd, 0, sizeof g_pd); }
                    else if (inj) { g_force_refuse--; unsigned char bad[PATCH_LEN]; memcpy(bad, c.bytes, PATCH_LEN); bad[0] ^= 0xFF; ok = patchInline(c.fn, nb, bad, PATCH_LEN); if (!ok) what = patchWhy(); }
                    else { ok = patchInline(c.fn, nb, c.bytes, PATCH_LEN); if (!ok) what = patchWhy(); }
                    if (ok) nB++;
                    else {
                        fail = std::string(kM[c.slot].name) + " inline patch of " + modText(c.fn) + " refused: " + what;
                        std::string vwhy;
                        void* const prevTramp = tg.tramp;
                        tg.tramp = c.fn;   // BEFORE the swap: the compare-exchange makes the hook live for every thread at once, and it forwards through tramp
                        if (swapVtable(c.slotp, c.fn, hk, vwhy)) {   // no thread has to be suspended for this: take it instead
                            viaVt = true; nC++;
                            logf("%s %s; hooked by swapping the vtable cell instead (strategy C)", pf, fail.c_str());
                            fail.clear();
                        } else { tg.tramp = prevTramp; fail += std::string("; vtable swap not possible: ") + vwhy; }
                    }
                    // the trampoline page is freed only when nothing can reach it: the detour is not there AND no swapped cell forwards through it (a thread may still be inside the hook)
                    if (!fail.empty() && tr) { tg.tramp = nullptr; VirtualFree(tr, 0, MEM_RELEASE); }
                }
            }
            if (fail.empty()) {
                if (census) { g_cdone.push_back(CDone{c.fn, c.slot}); g_cn[c.slot - M_D]++; }
                else { g_bdone.push_back(CDone{c.fn, c.slot}); g_nbase++; if (c.kind == K_A) g_nA++; else g_nB++; }
                c.done = true;
            }
            if (!fail.empty()) {
                if (!census) tg.kind = K_NONE;
                if (census) { tg.kind = K_NONE; miss++; missList += (missList.empty() ? "" : ", ") + std::string(kM[c.slot].name) + " " + modText(c.fn); logf("%s %s, target skipped for now", pf, fail.c_str()); }
                else why = fail;
            }
        }
        if (census && why.empty()) { g_c_missing = miss; if (g_cdone.empty()) why = "no census target could be hooked"; }
        // a failure after the first patch leaves the earlier targets detoured; they only forward while g_rules is null, and the rules are refused when this returns false
    }
    if (why.empty()) {
        if (census) { g_cinstalled = true; if (withDisp) g_dispTried = true; } else g_installed = true;
        char extra[64] = "";
        if (census) snprintf(extra, sizeof extra, ", vtable swap %d", nC);
        logf("%s hooks installed: %d target(s), strategy A (d3d11 thunk) %d, strategy B (inline detour) %d%s, game device %s%s%s", pf, nA + nB + nC, nA, nB, extra, game ? "used" : "not available (throwaway device only)", miss ? ", NOT hooked yet: " : "", missList.c_str());
        return true;
    }
    err = why;
    logf("%s hook install failed: %s, %s", pf, why.c_str(), census ? "census not run" : "skip rules ignored");
    return false;
}

struct Cfg { unsigned counts[MAXC]; int n; int mode; bool has_rect; float rect[4]; int size_w, size_h; int nnth; unsigned nth[MAXNTH]; int cw, ch; bool xcells; unsigned xslots; bool yshadow; unsigned ythr, ymax; };
Cfg g_wanted;
std::atomic<bool> g_pending{false};
std::atomic<ULONGLONG> g_last_present{0};

void publishLocked(const Cfg& w) {   // caller holds g_imu
    const bool keepMain = w.mode == DF_MAIN && g_rules_norm && g_rules_norm->mode == DF_MAIN && g_rules_norm->size_w == w.size_w && g_rules_norm->size_h == w.size_h;   // the same rule sent again keeps what was learned
    if (!keepMain) draw_filter_main_reset();
    std::lock_guard<std::mutex> cl(g_cmu);
    DState& D = dst();
    std::lock_guard<std::mutex> dl(D.mu);
    for (int i = 0; i < MAXC; i++) { D.d[i] = Diag(); g_occ[i].store(0); }
    D.t0 = 0;
    D.n = w.n; D.size_w = w.size_w; D.size_h = w.size_h;
    D.sample_frame = g_frame.load() + 1;
    for (int i = 0; i < w.n; i++) D.counts[i] = w.counts[i];
    g_cstate = CS_IDLE;                                   // a census frame in progress is abandoned
    yReset(w.yshadow, w.ythr, w.ymax);                    // shadowhold: a rule publish forgets what it learned (and puts nothing back: the copies are only ever our own)
    if (w.n == 0 && w.cw == 0 && !w.xcells && !w.yshadow) {   // nothing left to do: hooks stay, they only forward
        g_rules_norm = g_rules_cen = nullptr;
        g_census_on = false; g_cw = g_ch = 0; g_have_prev = false; g_cprev.clear(); g_ccur.clear();
        g_rules.store(nullptr, std::memory_order_release);
        return;
    }
    Rules* r = new Rules();
    r->n = w.n; r->mode = w.mode; r->has_rect = w.has_rect; r->size_w = w.size_w; r->size_h = w.size_h; r->nnth = w.nnth; r->census = false; r->xcells = w.xcells; r->xslots = w.xslots; r->yshadow = w.yshadow; r->ythr = w.ythr; r->ymax = w.ymax;
    r->mask = 0;
    for (int i = 0; i < w.n; i++) { r->counts[i] = w.counts[i]; r->mask |= 1ull << (w.counts[i] & 63); }
    if (w.mode == DF_CELLS || w.xcells || w.yshadow) r->mask = ~0ull;   // mode cells needs every DrawIndexed (the masked cells' draws are not told apart by their index count)
    for (int i = 0; i < 4; i++) r->rect[i] = w.rect[i];
    for (int i = 0; i < w.nnth; i++) r->nth[i] = w.nth[i];
    Rules* rc = nullptr;
    if (w.cw > 0) {
        rc = new Rules(*r);
        rc->mask = ~0ull; rc->census = true; rc->cw = w.cw; rc->ch = w.ch;
        if (!g_census_on || w.cw != g_cw || w.ch != g_ch) { g_have_prev = false; g_cprev.clear(); g_cnext = 0; }   // a new census size starts from scratch, the first frame measured is the next one
    } else { g_have_prev = false; g_cprev.clear(); }
    g_census_on = w.cw > 0; g_cw = w.cw; g_ch = w.ch;
    g_ccur.clear(); g_cdraws = 0;
    g_rules_norm = r; g_rules_cen = rc;
    g_rules.store(r, std::memory_order_release);
}

// One census frame is over (called under g_cmu): log what changed against the previous one as a multiset difference (`+ic x n` / `-ic x n`), at most 48 entries, 24 per log line.
void finishCensus() {
    if (g_have_prev) {
        std::vector<std::pair<unsigned, unsigned>> plus, minus;
        for (auto& kv : g_ccur) { auto it = g_cprev.find(kv.first); unsigned old = it == g_cprev.end() ? 0 : it->second; if (kv.second > old) plus.push_back({kv.first, kv.second - old}); else if (kv.second < old) minus.push_back({kv.first, old - kv.second}); }
        for (auto& kv : g_cprev) if (!g_ccur.count(kv.first)) minus.push_back({kv.first, kv.second});
        size_t total = plus.size() + minus.size(), shown = 0;
        std::string line;
        int in = 0;
        auto add = [&](char sign, unsigned ic, unsigned n) {
            if (shown >= 48) return;
            char b[32];
            snprintf(b, sizeof b, " %c%ux%u", sign, ic, n);
            line += b; shown++;
            if (++in == 24) { logf("drawcensus:%s", line.c_str()); line.clear(); in = 0; }
        };
        for (auto& e : plus) add('+', e.first, e.second);
        for (auto& e : minus) add('-', e.first, e.second);
        if (total > shown) { char b[40]; snprintf(b, sizeof b, " (+%u more not shown)", (unsigned)(total - shown)); line += b; in = 1; }
        if (in) logf("drawcensus:%s", line.c_str());
    }
    logf("drawcensus: frame had %u draws, %u distinct index counts", g_cdraws, (unsigned)g_ccur.size());
    g_cprev = g_ccur;
    g_have_prev = true;
}

// Present hook, render thread, under g_cmu: the frame that just ended was the census frame -> back to the fast path and report; else, once a second, the NEXT frame becomes the census frame.
void censusTick() {
    if (!g_census_on.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> l(g_cmu);
    if (!g_census_on) return;
    ULONGLONG now = GetTickCount64();
    if (g_cstate == CS_REC) {
        g_rules.store(g_rules_norm, std::memory_order_release);
        g_cstate = CS_IDLE;
        g_cnext = now + 1000;
        finishCensus();
    } else if (now >= g_cnext && g_installed.load()) {
        g_ccur.clear(); g_cdraws = 0;
        g_cstate = CS_REC;
        g_rules.store(g_rules_cen, std::memory_order_release);
    }
}

// Present thread, mode cells: the frame's render-target numbering starts again, and once a second one evidence line (draws seen / skipped per slot A..D, A = the main view)
void cellsTick() {
    { std::lock_guard<std::mutex> l(g_cellsMu); g_cellsPrevN.store(g_cellsN); g_cellsN = 0; }
    static ULONGLONG t0 = 0;
    static unsigned frames = 0;
    const ULONGLONG now = GetTickCount64();
    frames++;
    if (!t0) { t0 = now; return; }
    if (now - t0 < 1000) return;
    unsigned s[4], k[4];
    for (int i = 0; i < 4; i++) { s[i] = g_cellsSeen[i].exchange(0); k[i] = g_cellsSkipped[i].exchange(0); }
    const int tok = g_gh_offTok.load(), pn = g_cellsPrevN.load();
    char st[96];
    if (!((tok >> 3) & 1)) snprintf(st, sizeof st, "NOT skipping: gpoffmode %d is not 1 or 3", (tok >> 3) & 3);
    else if (pn != 4) snprintf(st, sizeof st, "NOT skipping: the previous frame had %d render targets, 4 needed", pn);
    else snprintf(st, sizeof st, "skipping");
    logf("skipdraw cells: %s, gpoff mask %d, previous frame %d targets, %llu ms, %u frames, eligible draws seen/skipped per render target in first-draw order A (main view) B C D = %u/%u %u/%u %u/%u %u/%u", st, tok & 7, pn, now - t0, frames, s[0], k[0], s[1], k[1], s[2], k[2], s[3], k[3]);
    t0 = now; frames = 0;
}

// Present thread, `skipcells`: the frame table starts again (the one that just ended is kept for the report), and once a second the verdict line `skipcells:` + one `skipcells rt:` line per eligible render target of the previous frame are logged.
void xcellsTick(const Rules* rr) {
    { std::lock_guard<std::mutex> l(g_xMu); g_xPrev = g_xCur; g_xCur = XFrame(); }
    static ULONGLONG t0 = 0;
    static unsigned frames = 0;
    const ULONGLONG now = GetTickCount64();
    frames++;
    if (!t0) { t0 = now; return; }
    if (now - t0 < 1000) return;
    unsigned why[XC_N], elig = 0;
    for (int i = 0; i < XC_N; i++) { why[i] = g_xWhy[i].exchange(0); elig += why[i]; }
    XFrame prev;
    { std::lock_guard<std::mutex> l(g_xMu); prev = g_xPrev; }
    const int tok = g_gh_offTok.load(), gst = g_gh_state.load();
    const bool ok = g_gh_clockOk.load();
    int seg[4];
    for (int k = 0; k < 4; k++) seg[k] = g_gh_segGp[k].load();
    char st[200], own[80], man[96] = "auto";
    if (!((tok >> 3) & 1)) snprintf(st, sizeof st, "NOT skipping: gpoffmode %d is not 1 or 3", (tok >> 3) & 3);
    else if (!(tok & 7)) snprintf(st, sizeof st, "NOT skipping: gpoff mask is 0");
    else if (rr->xslots) snprintf(st, sizeof st, "skipping by the manual slots");
    else if (!ok) snprintf(st, sizeof st, "NOT skipping: gphide has no usable segment clock (state %d, needs 3 = locked with the interleaved layout)", gst);
    else snprintf(st, sizeof st, "skipping by the segment clock");
    { int k = snprintf(own, sizeof own, "%s", ok ? "" : "(not in force) "); for (int q = 0; q < 4 && k >= 0 && k < (int)sizeof own - 12; q++) k += snprintf(own + k, sizeof own - k, "%d=%s ", q, seg[q] == 0 ? "main" : seg[q] > 0 ? ("GP" + std::to_string(seg[q])).c_str() : "?"); }
    if (rr->xslots) { int k = 0; for (int q = 0; q < XC_MAXRT && k < (int)sizeof man - 8; q++) if ((rr->xslots >> q) & 1) k += snprintf(man + k, sizeof man - k, k ? ",%d" : "%d", q); }
    char b[500];
    int k = snprintf(b, sizeof b, "skipcells: %s | gpoff mask %d mode %d | gphide state %d clock %s| slots %s | %llu ms %u frames | eligible draws %u, dropped %u", st, tok & 7, (tok >> 3) & 3, gst, own, man, now - t0, frames, elig, why[XC_SKIP]);
    for (int i = 1; i < XC_N && k > 0 && k < (int)sizeof b - 90; i++) if (why[i]) k += snprintf(b + k, sizeof b - k, " | forwarded (%s) %u", draw_filter_xwhy(i), why[i]);
    logf("%s", b);
    if (!prev.n) logf("skipcells rt: no eligible render target in the previous frame (colour target of exactly skipsize %dx%d, immediate context)", rr->size_w, rr->size_h);
    for (int i = 0; i < prev.n; i++) {
        const XRt& r = prev.t[i];
        char f[24];
        logf("skipcells rt: #%d %ux%u %s draws=%u by segment (0/1/2/3/other)=%u/%u/%u/%u/%u owner=%s dropped=%u", i, r.w, r.h, fmtName(r.fmt, f, sizeof f), r.n, r.seg[0], r.seg[1], r.seg[2], r.seg[3], r.seg[4], draw_filter_xowner(r, seg, ok).c_str(), r.skipped);
    }
    if (prev.over) logf("skipcells rt: %u draws went into a 17th or later target (not in the table, never dropped)", prev.over);
    t0 = now; frames = 0;
}

// Present thread, `shadowhold`: the frame ends (the verdict on its shape: one run into one target, ended by another draw), and once a second one `shadowhold:` line
void yTick(const Rules* rr) {
    static ULONGLONG t0 = 0;
    char b[400];
    bool emit = false;
    {
        std::lock_guard<std::mutex> l(g_yMu);
        YSt& y = g_y;
        y.frames++;
        if (y.on && !y.bad) {
            if (y.cur) {
                y.seen = y.ever = true;
                y.lastCol = y.curCol; y.curFmt = (unsigned)y.curDesc.Format;
                if (y.n < y.minN) y.minN = y.n;
                if (y.other > y.otherMax) y.otherMax = y.other;
                if (y.runs != 1) { char w[150]; snprintf(w, sizeof w, "the draws into the first 2048x2048 target of the frame came in %u run(s) (needs exactly one run; %u draw(s) went into another 2048x2048 target, which is left alone)", y.runs, y.other); yBad(y, w); }
                else if (!y.passEnded) yBad(y, "the 2048x2048 pass ends only at the Present: nothing runs between the pass and its use");
                else y.streak++;
            } else y.streak = 0;
        }
        if (y.cur) { ID3D11Texture2D_Release(y.cur); y.cur = nullptr; }
        y.n = y.runs = y.other = 0; y.inRun = y.passEnded = false;
        const ULONGLONG now = GetTickCount64();
        if (!t0) t0 = now;
        if (now - t0 >= 1000) {
            t0 = now;
            emit = true;
            char st[200], f[24], tg[80];
            if (y.bad) snprintf(st, sizeof st, "DISABLED: %s", y.why);
            else if (!y.ever) snprintf(st, sizeof st, "waiting: no draw into a 2048x2048 target yet");
            else if (!y.seen) snprintf(st, sizeof st, "waiting: no draw into a 2048x2048 target in the last second");
            else if (y.streak < Y_LEARN) snprintf(st, sizeof st, "learning %u/%u clean frames (nothing is touched)", y.streak, Y_LEARN);
            else snprintf(st, sizeof st, "armed");
            snprintf(tg, sizeof tg, y.ever ? "2048x2048 %s %s" : "none yet", y.lastCol ? "colour" : "depth", fmtName(y.curFmt, f, sizeof f));
            snprintf(b, sizeof b, "shadowhold: %s | threshold %u, at most %u in a row | %u frames | target %s | draws/frame min %u, reference %u | saved %u, put back %u, forced accept %u | other 2048x2048 targets: at most %u draws a frame", st, y.thr, y.maxHold, y.frames, tg, y.minN == 0xFFFFFFFFu ? 0u : y.minN, yRef(y), y.saved, y.held, y.forced, y.otherMax);
            y.frames = y.held = y.saved = y.forced = y.otherMax = 0; y.minN = 0xFFFFFFFFu; y.seen = false;
        }
    }
    (void)rr;
    if (emit) logf("%s", b);
}

int presentInstallCatch(void* sc) {
    try {
        std::lock_guard<std::mutex> l(g_imu);
        if (!g_pending.load()) return 0;
        g_pending = false;
        std::string err;
        if (installHooks(err, sc)) publishLocked(g_wanted);
        return 0;
    } catch (...) { return 1; }
}
void presentInstall(void* sc) {
    int r = 1;
    __try { r = presentInstallCatch(sc); } __except (EXCEPTION_EXECUTE_HANDLER) { r = 1; }
    if (r && !g_dead.exchange(true)) logf("skipdraw: exception while installing the draw hooks on the render thread: filter disabled for this session");
}

int censusTickCatch() { try { censusTick(); return 0; } catch (...) { return 1; } }

// ---- compose census / rules control ----
void ccArmLocked() {   // caller holds g_imu: the census starts at the next Present
    { std::lock_guard<std::mutex> l(g_ccmu); ccReset(g_ccw); ccReset(g_cco); }
    g_cc_done = 0;
    g_cc_seq.store(0);
    ccSet(CC_ARMED);
}
bool ccInstall(std::string& err, void* sc, bool reuse = false, bool withDisp = false) {   // caller holds g_imu: DrawIndexed / DrawIndexedInstanced hooks (the skip filter's, when not there yet) + the five census ones (+ Dispatch for gphide)
    if (!g_installed) { std::string e2; installHooks(e2, sc, false); }   // a failure is logged by installHooks; the census goes on without those two methods
    return installHooks(err, sc, true, reuse && !(withDisp && !g_dispTried.load()), withDisp);
}
std::atomic<bool> g_rt_reset{true};
// Grab textures dropped by a rule edit are Released by the Present thread (ccTick), not by the Lua thread that edited the rules: the queue is memory only (guarded by g_rmu), full = released on the spot (logged once).
bool g_dropFullLogged = false;   // under g_imu (rulesPublishLocked's caller)
void dropDrain() {   // Present thread, outside every lock
    if (!g_dropCnt.load(std::memory_order_relaxed)) return;
    ID3D11Texture2D* q[DROPQ];
    int n;
    {
        std::lock_guard<std::mutex> l(g_rmu);
        n = g_dropN;
        for (int i = 0; i < n; i++) q[i] = g_dropQ[i];
        g_dropN = 0;
        g_dropCnt.store(0);
    }
    for (int i = 0; i < n; i++) ID3D11Texture2D_Release(q[i]);
}
void ghRuleYield(int gp);   // gphide section
void rulesPublishLocked(const CRules* rs) {   // caller holds g_imu; rs = nullptr (or no rules) clears: the hooks stay, they only forward
    bool used[4] = {false, false, false, false};
    if (rs) for (int i = 0; i < rs->n; i++) if ((rs->r[i].act & 2) && rs->r[i].gp >= 1) ghRuleYield(rs->r[i].gp);   // a grab rule and gphide never share a slot: the rule wins, gphide stops hiding
    if (rs) for (int i = 0; i < rs->n; i++) if (rs->r[i].act & 2) used[rs->r[i].gp] = true;
    for (int i = 0; i <= MAXR; i++) { g_roff[i] = false; g_rdefLog[i] = false; }
    g_crules.store(rs && rs->n ? rs : nullptr, std::memory_order_release);
    ccHot();
    g_rt_reset = true;
    ID3D11Texture2D* drop[4] = {nullptr, nullptr, nullptr, nullptr};   // only when the release queue is full
    {
        std::lock_guard<std::mutex> l(g_rmu);
        for (int gp = 1; gp <= 3; gp++) if (!used[gp] && !g_gh_owned[gp] && g_grab[gp].tex) {   // no grab rule for this gp any more: the recorder goes back to the screen at once; the texture itself is Released on the next Present tick (dropDrain)
            ID3D11Texture2D* t = g_grab[gp].tex;
            g_grab[gp] = Grab{};
            if (g_dropN < DROPQ) g_dropQ[g_dropN++] = t; else drop[gp] = t;
        }
        g_dropCnt.store(g_dropN);
    }
    for (int gp = 1; gp <= 3; gp++) if (drop[gp]) {
        if (!g_dropFullLogged) { g_dropFullLogged = true; logf("composerule: the grab texture release queue is full, released on the calling thread"); }
        ID3D11Texture2D_Release(drop[gp]);
    }
}

// ---- gphide: the Present thread's side (state machine, learning verdict, report, back-off) ----
int g_gh_attempt = 0, g_gh_streak = 0, g_gh_attemptFrame = 0, g_gh_changes = 0, g_gh_dev = 0, g_gh_failCount = 0;
bool g_gh_havePrev = false, g_gh_edge = false, g_gh_gone = false;
GSig g_gh_prev;
GAn g_gh_an;
std::string g_gh_lastWhy, g_gh_lastDiff, g_gh_lastDecision;
ULONGLONG g_gh_waitUntil = 0, g_gh_installT0 = 0, g_gh_lockT = 0, g_gh_reportT = 0, g_gh_statusT = 0;
float g_gh_crop[3][4];
unsigned g_gh_lockedFrames = 0, g_gh_lastRed = 0;
int g_gh_mainSeen = 0;   // the gphidemain value the state machine has acted on
int g_gh_offSeen = 0;    // the gpoff token it has acted on
bool g_gh_idle = false;  // idle because every cell is excluded by flag 0x200

bool ghAllOff(int t) { return (t & 7) == 7 && !(t & 8); }   // gpoff token: every cell excluded by flag 0x200 (mode 0 / 2): no composite draw of a cell is left
int ghCellsN() { const int f = g_gh_nForce.load(); return f >= 0 ? (f > GH_NMAX ? GH_NMAX : f) : g_gh_force.load() >= 0 ? GH_NMAX : gopro_cells(); }   // cells the layout has (0 = none: gphide stays on standby)
bool ghCells() { const int f = g_gh_force.load(); return (f >= 0 ? f > 0 : gopro_active()) && ghCellsN() > 0; }   // a GoPro cell layout is in force (the FOV markers of the cells were recognised by the pose override) and has at least one cell
void ghResetTrace() {
    GFrame& f = g_gf;
    f.nrun = f.ncall = f.ndisp = f.ndisrc = f.nnon = 0; f.seq = f.runOver = f.callOver = f.dispOver = f.nonOver = f.other8 = 0; f.imm[0] = f.imm[1] = f.imm[2] = 0;
    for (int i = 0; i < 3; i++) g_gh_def[i].store(0);
}
void ghStopAll(const char* why, bool quiet = false) {   // back to the normal picture: no redirect, no clock, the grabs dropped (the recorder films the screen crop again), D released
    const int old = g_gh_state.exchange(GS_OFF);
    g_gh_clockOk.store(false); g_gh_redirect.store(false); g_gh_clock.store(0);
    ccHot();
    ghDropGrabs();
    ghReleaseD();
    g_gh_havePrev = false;
    if (old != GS_OFF && !quiet) logf("gphide: stopped (%s): the cells show normally, the recorder crops the screen", why);
}
void ghBeginLearn(const char* why) {
    if (g_gh_testFault.load(std::memory_order_relaxed) == 5) *(volatile int*)nullptr = 1;
    ghResetTrace();
    g_gh_streak = g_gh_changes = g_gh_attemptFrame = g_gh_dev = 0;
    g_gh_havePrev = false;
    g_gh_lastWhy.clear(); g_gh_lastDiff.clear();
    g_gh_clockOk.store(false); g_gh_redirect.store(false); g_gh_clock.store(0);
    { const Config cfg = config(); memcpy(g_gh_crop, cfg.gp_crop, sizeof g_gh_crop); }
    g_gh_n = ghCellsN();   // before the state goes to LEARN: the analysis and the draw hooks read it
    g_gh_attempt++;
    g_gh_state.store(GS_LEARN);
    ccHot();
    logf("gphide: learning, attempt %d (%s): swap=%ux%u, %d cells, needs %d identical frames, %d hook target(s) of the census set still missing", g_gh_attempt, why, g_gh_swapW, g_gh_swapH, g_gh_n.load(), GH_LOCK, g_c_missing);
}
void ghFailAttempt(const std::string& why0, bool install = false) {   // install = the draw hooks failed to install (or timed out): never faster than 10 s (each attempt suspends threads to patch)
// nothing is applied; the next attempt comes after g_gh_backoffMs for the first GH_FAST failures in a row, then doubling to 10 min
    g_gh_failCount++;
    ULONGLONG ms = (ULONGLONG)g_gh_backoffMs.load();
    for (int i = GH_FAST; i < g_gh_failCount && ms < 600000; i++) ms *= 2;
    if (ms > 600000) ms = 600000;
    if (install && ms < 10000) ms = 10000;
    std::string why = why0;
    { const int t = g_gh_offTok.load(), m = t & 7; if (m && !ghAllOff(t) && !(t & 8)) why += " [gpoff mask " + std::to_string(m) + " excludes " + std::to_string((m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1)) + " of 3 cells with flag 0x200: fewer than 4 composite draws arrive and gphide does not learn a partial set, so it cannot lock; the cells still drawn stay on the screen]"; }
    g_gh_state.store(GS_WAIT);
    g_gh_clockOk.store(false); g_gh_redirect.store(false);
    ccHot();
    ghDropGrabs();
    ghReleaseD();
    g_gh_waitUntil = GetTickCount64() + ms;
    if (why == g_gh_lastDecision) logf("gphide: decision: NOT applied (same reason as the last attempt); next attempt in %.1f s", ms / 1000.0);
    else logf("gphide: decision: NOT applied: %s -- the cells show as before and the recorder crops the screen; next attempt in %.1f s", why.c_str(), ms / 1000.0);
    g_gh_lastDecision = why;
}
void ghLock(const GAn& an) {
    g_gh_sig = an.sig;
    std::string w;
    bool rok = ghRedirectOk(an.sig.T, w);
    if (rok) { const int held = ghRuleGrabGp(); if (held) { rok = false; w = "a composerule grab rule feeds GoPro " + std::to_string(held) + ": gphide does not take a slot a rule owns (remove that rule, or its gp=, to let gphide hide the cells)"; } }
    memset(&g_gh_st, 0, sizeof g_gh_st);
    g_gh_lastRed = 0;
    g_gh_dev = 0; g_gh_lockedFrames = 0; g_gh_lockT = GetTickCount64(); g_gh_statusT = g_gh_lockT;   // (g_gh_failCount stays: a lock that is lost again within 20 s keeps counting; a lock that held longer resets it when it is lost)
    g_gh_redirect.store(rok);
    g_gh_clock.store(0);
    g_gh_mainK.store(an.sig.mainK);   // before clockOk: the head filter must not see clockOk with the old mainK
    g_gh_prevSync.store(true);
    for (int k = 0; k <= g_gh_n; k++) g_gh_segGp[k].store(an.sig.cell[k].gp);   // skipcells: whose segment is it (0 = main view, 1..3 = GoPro cell), also before clockOk
    g_gh_clockOk.store(an.sig.interleaved);
    g_gh_state.store(GS_LOCKED);
    ccHot();
    logf("gphide: decision: %s after %d identical frames: T=%s, layout %s; rejected as non-composites: %d untraced, %d post-processing", rok ? (g_gh_n == 1 ? "APPLIED (cell 1 is redirected out of T and grabbed)" : g_gh_n == 2 ? "APPLIED (cells 1..2 are redirected out of T and grabbed)" : "APPLIED (cells 1..3 are redirected out of T and grabbed)") : "LOCKED but NOT hiding", GH_LOCK, ghTexStr(an.sig.T).c_str(), an.sig.interleaved ? "interleaved (the segment clock drives the head filter)" : "clustered (the head filter keeps its own rule)", an.nUntraced, an.nPost);
    if (!rok) logf("gphide: not hiding because: %s", w.c_str());
    if (!an.sig.interleaved && an.sig.mainK) logf("gphide: gphidemain %d only changes which cells are hidden: this layout is clustered, so the head filter keeps its own rule (the segment clock is off)", an.sig.mainK + 1);
    for (int k = 0; k <= g_gh_n; k++) { const GCell& c = an.sig.cell[k]; logf("gphide:   cell %d (%s) %s vp=%g,%g,%g,%g slot%d=%s | %s", k, c.gp ? (std::string("GP") + std::to_string(c.gp)).c_str() : "main", ghMeth(c.m), c.vp[0], c.vp[1], c.vp[2], c.vp[3], c.slot, ghTexStr(c.src).c_str(), an.ev[k]); }
    logf("gphide: composite Draws in call order, how found: %s; main view (stays on the screen) = composite Draw #%d of %d (%s); `gphidemain <1..%d>` in arg_lab picks another one at once", an.how, an.sig.mainK + 1, g_gh_n + 1, g_gh_mainOvr.load() ? "forced by gphidemain" : "automatic: the first one, the layout lists the main viewport first", g_gh_n + 1);
    g_gh_lastDecision.clear();
}
void ghLearnFrame() {
    const int af = ++g_gh_attemptFrame;
    if (af >= 2) {   // frame 1 may be partial: the hooks were switched on in the middle of it
        ghAnalyze(g_gf, g_gh_swapW, g_gh_swapH, &g_gh_an);
        std::string why = g_gh_an.why;
        bool good = g_gh_an.ok;
        if (good && !ghCellsOk(g_gh_an.sig, g_gh_crop, why)) good = false;
        if (good) {
            const std::string diff = g_gh_havePrev ? ghSigDiff(g_gh_prev, g_gh_an.sig) : std::string();
            if (g_gh_havePrev && diff.empty()) g_gh_streak++;
            else { if (g_gh_havePrev) { g_gh_changes++; g_gh_lastDiff = diff; } g_gh_streak = 1; }
            g_gh_prev = g_gh_an.sig; g_gh_havePrev = true;
        } else { g_gh_streak = 0; g_gh_havePrev = false; g_gh_lastWhy = why; }
        const ULONGLONG now = GetTickCount64();
        if (af == 3 && (g_gh_attempt <= 3 || now - g_gh_reportT >= 20000)) { ghReport(g_gf, g_gh_an, g_gh_swapW, g_gh_swapH, g_gh_attempt, g_gh_force.load()); g_gh_reportT = now; }
        if (good && g_gh_streak >= GH_LOCK) { ghLock(g_gh_an); ghResetTrace(); return; }
        if (af >= g_gh_window.load()) {
            char b[300];
            if (!good) { const bool fresh = why != g_gh_lastDecision; ghFailAttempt(why); if (fresh) ghDiagReject(g_gf, g_gh_an); }   // the per-draw diagnosis only once per distinct reason
            else if (g_gh_changes) { snprintf(b, sizeof b, "the composite signature never stayed identical for %d frames in a row (%d changes in %d frames, last: %s)", GH_LOCK, g_gh_changes, af - 1, g_gh_lastDiff.c_str()); ghFailAttempt(b); }
            else { snprintf(b, sizeof b, "only %d identical frames in the window of %d", g_gh_streak, g_gh_window.load()); ghFailAttempt(b); }
        }
    }
    ghResetTrace();
}
void ghLockedFrame(int clk) {
    const ULONGLONG now = GetTickCount64();
    // a frame is in sync when the clock reached the end AND (while hiding) all three cells were really redirected
    const unsigned redNow = g_gh_st.redirected, redThis = redNow - g_gh_lastRed;
    const bool redOk = !g_gh_redirect.load() || redThis >= (unsigned)g_gh_n;
    g_gh_lastRed = redNow;
    g_gh_prevSync.store(clk == g_gh_n + 1 && redOk);   // skipcells: a frame whose clock got stuck makes the NEXT frame's attribution untrustworthy until a frame is in sync again
    if (clk == g_gh_n + 1 && redOk) { g_gh_dev = 0; g_gh_lockedFrames++; }
    else {
        g_gh_st.deviations++;
        if (++g_gh_dev >= GH_LOST) {
            logf("gphide: lost sync: the segment clock reached %d of %d and %u of %d cells were redirected, in %d frames in a row (matched %u/%u/%u/%u, mismatch %u, stale-T %u, uav-skip %u): the cells show normally, learning again", clk, g_gh_n + 1, redThis, g_gh_n.load(), g_gh_dev, g_gh_st.matched[0], g_gh_st.matched[1], g_gh_st.matched[2], g_gh_st.matched[3], g_gh_st.mismatch, g_gh_st.staleT, g_gh_st.uavSkip);
            ghDropGrabs(); ghReleaseD();
            if (now - g_gh_lockT < 20000) ghFailAttempt("lost sync soon after locking (the composite calls are not stable)");
            else { g_gh_attempt = 0; g_gh_failCount = 0; ghBeginLearn("lost sync"); }
            return;
        }
    }
    if (g_gh_st.noDevice > 30 && g_gh_redirect.exchange(false)) { ghDropGrabs(); logf("gphide: the mirror / grab textures could not be created %u times: hiding switched off (the clock goes on), the grabs are dropped", g_gh_st.noDevice); }
    if (now - g_gh_statusT >= (diag() ? 5000u : 60000u)) {
        g_gh_statusT = now;
        logf("gphide: status locked: frames=%u redirected=%u matched=%u/%u/%u/%u mismatch=%u deviations=%u stale-T=%u uav-skip=%u no-device=%u", g_gh_lockedFrames, g_gh_st.redirected, g_gh_st.matched[0], g_gh_st.matched[1], g_gh_st.matched[2], g_gh_st.matched[3], g_gh_st.mismatch, g_gh_st.deviations, g_gh_st.staleT, g_gh_st.uavSkip, g_gh_st.noDevice);
    }
}
void ghRuleYield(int gp) {   // a composerule grab rule for GoPro gp was published while gphide is hiding: the explicit lab rule owns the slot, gphide stops hiding (the clock goes on) and drops its grabs
    if (g_gh_state.load() == GS_LOCKED && g_gh_redirect.exchange(false)) { ghDropGrabs(); logf("gphide: a composerule grab rule feeds GoPro %d: gphide stops hiding the cells (the rule owns that slot), its grabs are dropped; `gphide 0` then `gphide 1` after removing the rule hides again", gp); }
}
void ghInstallDone(bool ok, const std::string& err) {   // the Present thread, from ccInstallCatch (g_imu held): the hooks are there (or not)
    if (g_gh_state.load() != GS_INSTALL) return;
    if (ok) ghBeginLearn("hooks installed");
    else ghFailAttempt("the draw hooks could not be installed: " + err, true);
}
bool ghHooksReady() { return g_cinstalled.load() && g_installed.load() && g_dispTried.load(); }   // (a target the census could not hook is logged by the install; the learning report shows what the hooks saw)
void ghRequestStart() {
    g_gh_state.store(GS_INSTALL);
    g_gh_installT0 = GetTickCount64();
    if (ghHooksReady()) { ghBeginLearn("hooks already installed"); return; }   // (no lock held while this runs: an exception in it cannot leave g_imu locked)
    std::lock_guard<std::mutex> l(g_imu);   // only plain stores below
    g_gh_wantDisp = true; g_gh_pending = true; g_c_left = CC_TRIES; g_c_next.store(0);
}
void ghFrameEnd(void* sc) {
    const int clk = g_gh_clock.exchange(0, std::memory_order_relaxed);
    if (sc && (g_gh_swapW == 0 || (g_frame.load() & 63) == 1)) {
        DXGI_SWAP_CHAIN_DESC d;
        memset(&d, 0, sizeof d);
        if (SUCCEEDED(IDXGISwapChain_GetDesc((IDXGISwapChain*)sc, &d)) && d.BufferDesc.Width) { g_gh_swapW = d.BufferDesc.Width; g_gh_swapH = d.BufferDesc.Height; }
    }
    int st = g_gh_state.load();
    if (g_dead.load() || st == GS_FAILED) {   // a fault was latched: everything goes back, once
        if (!g_gh_gone) { g_gh_gone = true; g_gh_clockOk.store(false); g_gh_redirect.store(false); g_gh_state.store(GS_FAILED); ccHot(); ghDropGrabs(); ghReleaseD(); }
        return;
    }
    const bool want = g_gh_on.load() && ghCells();
    static bool standbyLogged = false;
    if (!want) {
        if (st != GS_OFF) ghStopAll(g_gh_on.load() ? "no GoPro cells in force" : "gphide 0");
        else if (g_gh_on.load() && !standbyLogged) { standbyLogged = true; logf("gphide: standby: no GoPro cell is set up (the hook sent no pose: the monitor layout has no GoPro cell, or the GoPro count is 0): nothing is learned, nothing is hidden"); }
        g_gh_edge = false; g_gh_idle = false;
        return;
    }
    standbyLogged = false;
    if (!g_gh_edge) { g_gh_edge = true; g_gh_attempt = 0; g_gh_failCount = 0; g_gh_lastDecision.clear(); g_gh_wait.store(g_gh_skipDelay.exchange(false) ? g_gh_startDelay.load() : 0); }   // the cells just came into force (or `gphide 1`): settle for the start delay first
    const int ot = g_gh_offTok.load();
    if (ot != g_gh_offSeen) {   // gpoff mask / mode changed: learn again at once (stop, counters reset, start without the delay), idle or not
        const int was = g_gh_offSeen;
        g_gh_offSeen = ot;
        const bool live = st == GS_LEARN || st == GS_LOCKED || st == GS_WAIT;
        if (live) ghStopAll("gpoff mask / mode changed", ghAllOff(ot));   // (quiet when it goes idle: the idle line says it)
        if (live || (st == GS_OFF && g_gh_idle)) {   // (still in the start delay or installing: left alone)
            g_gh_attempt = 0; g_gh_failCount = 0; g_gh_lastDecision.clear(); g_gh_wait.store(g_gh_startDelay.load());
            if (!ghAllOff(ot)) logf("gphide: gpoff mask %d mode %d -> mask %d mode %d: learning again at once", was & 7, was >> 3, ot & 7, ot >> 3);
        }
        st = g_gh_state.load();
    }
    if (ghAllOff(ot)) {   // every cell excluded by 0x200: nothing to hide, no attempts and no back-off growth until the mask or mode changes (that wakes it with an immediate relearn, above)
        if (!g_gh_idle) { g_gh_idle = true; ghStopAll("", true); logf("gphide: idle: gpoff excludes every GoPro cell with flag 0x200, so no cell draws are left to hide; no learning, no back-off until the mask or mode changes"); }
        return;
    }
    g_gh_idle = false;
    const int mo = g_gh_mainOvr.load();
    if (mo != g_gh_mainSeen) {   // `gphidemain` changed: the signature (which composite Draw stays on the screen) is learned again at once
        g_gh_mainSeen = mo;
        if (st == GS_LEARN || st == GS_LOCKED || st == GS_WAIT) {
            ghStopAll("gphidemain changed");
            g_gh_attempt = 0; g_gh_failCount = 0; g_gh_lastDecision.clear(); g_gh_wait.store(g_gh_startDelay.load());
            return;
        }
    }
    switch (st) {
    case GS_OFF:
        if (g_gh_wait.fetch_add(1) + 1 >= g_gh_startDelay.load()) ghRequestStart();
        break;
    case GS_INSTALL:
        if (GetTickCount64() - g_gh_installT0 > 30000) { g_gh_pending = false; ghFailAttempt("the draw hooks were not installed within 30 s", true); }
        break;
    case GS_WAIT:
        if (GetTickCount64() >= g_gh_waitUntil) { if (ghHooksReady()) ghBeginLearn("back-off over"); else ghRequestStart(); }   // the hooks themselves failed to install: that is what is retried
        break;
    case GS_LEARN: ghLearnFrame(); break;
    case GS_LOCKED: ghLockedFrame(clk); break;
    default: break;
    }
}
int ghFrameEndCatch(void* sc) { try { ghFrameEnd(sc); return 0; } catch (...) { return 1; } }
void ghPresent(void* sc) {
    int r = 1;
    __try { r = ghFrameEndCatch(sc); } __except (EXCEPTION_EXECUTE_HANDLER) { r = 2; }
    if (r) ghFault("the Present tick");
}

int ccInstallCatch(void* sc) {   // Present thread: the install that composecensus / composerule queued (the game's own device is only reachable from here)
    bool gcall = false, gok = false;
    std::string gerr;
    try {
      {
        std::lock_guard<std::mutex> l(g_imu);
        const bool wc = g_cc_pending.exchange(false), wr = g_rr_pending.exchange(false), wg = g_gh_pending.exchange(false);
        if (!wc && !wr && !wg) return 0;
        std::string err;
        // A target whose patch was refused is not a permanent failure: the next attempts run on this thread CC_GAP_MS apart (CC_TRIES in all); what is hooked is never redone.
        const bool ok = ccInstall(err, sc, g_c_left < CC_TRIES, wg || g_gh_wantDisp.load());
        if (g_c_missing > 0 && g_c_left > 1) {
            logf("composecensus: %d target(s) not hooked yet (attempt %d of %d), trying again in %d ms", g_c_missing, CC_TRIES - g_c_left + 1, CC_TRIES, CC_GAP_MS);
            g_c_left--;
            g_c_next.store(GetTickCount64() + CC_GAP_MS);
            if (wc) g_cc_pending = true;
            if (wr) g_rr_pending = true;
            if (wg) g_gh_pending = true;
            return 0;
        }
        if (g_c_missing > 0) logf("composecensus: %d target(s) could not be hooked after %d attempts (reasons in the lines above): the census / rules go on with what is hooked, a new label tries the rest again", g_c_missing, CC_TRIES - g_c_left + 1);
        if (wc) { if (ok) ccArmLocked(); else logf("composecensus: done"); }
        if (wg) {   // gphide needs the DrawIndexed hooks too (the learning trace and the head filter); the census result alone is not enough. Handed over AFTER the lock is released (ghInstallDone logs / drops grabs / reads the config)
            gcall = true;
            gok = ok && g_installed.load();
            gerr = !g_installed.load() ? std::string("the DrawIndexed / DrawIndexedInstanced hooks are NOT installed (see the `skipdraw:` lines above): that is an install problem, not the engine's pipeline shape") : err;
        }
        if (wr) { if (ok) { rulesPublishLocked(g_rr_wanted); logf("composerule: active (%d rule(s))", g_rr_wanted ? g_rr_wanted->n : 0); } else logf("composerule: the hooks could not be installed (%s): no rule is active", err.c_str()); }
      }
      if (gcall) ghInstallDone(gok, gerr);
      return 0;
    } catch (...) { return 1; }
}
// Present thread: ARMED -> the frame that starts now is the first recorded one; REC -> the frame that just ended is flushed to the log (the writer buffer is swapped out under g_ccmu, formatted outside it)
int ccPresentCatch() {
    try {
        if (g_cc_fault.exchange(false)) { logf("composecensus: exception while recording, census aborted"); logf("composecensus: done"); }
        int s = g_cc_state.load();
        if (s == CC_ARMED) { g_cc_seq.store(0); if (g_cc_state.compare_exchange_strong(s, CC_REC)) ccHot(); return 0; }
        if (s != CC_REC) return 0;
        CcBuf* o;
        { std::lock_guard<std::mutex> l(g_ccmu); std::swap(g_ccw, g_cco); ccReset(g_ccw); o = g_cco; o->all = g_cc_seq.exchange(0); }
        const int fr = g_cc_done.fetch_add(1) + 1, n = g_cc_frames.load();
        ccFlush(o, fr, n, g_cc_label.load(), g_cc_cfg.load(std::memory_order_acquire));
        if (fr >= n) { int rc = CC_REC; if (g_cc_state.compare_exchange_strong(rc, CC_OFF)) { ccHot(); logf("composecensus: done"); } }
        return 0;
    } catch (...) { return 1; }
}

// Present thread, every Present while rules exist: once a second one line per rule (counters of the last second)
struct RPrev { unsigned m, s, g, d, f; };
int rulesTickCatch() {
    try {
        static ULONGLONG t0 = 0;
        static unsigned frame0 = 0;
        static RPrev prev[MAXR + 1];
        const CRules* rs = g_crules.load(std::memory_order_acquire);
        if (!rs) { g_rt_reset = true; return 0; }
        ULONGLONG now = GetTickCount64();
        if (g_rt_reset.exchange(false) || !t0) {
            t0 = now; frame0 = g_frame.load();
            for (int i = 0; i <= MAXR; i++) prev[i] = RPrev{g_rc[i].matched.load(), g_rc[i].skipped.load(), g_rc[i].grabbed.load(), g_rc[i].deferred.load(), g_rc[i].failed.load()};
            return 0;
        }
        if (now - t0 < 1000) return 0;
        const unsigned frames = g_frame.load() - frame0;
        t0 = now; frame0 = g_frame.load();
        for (int i = 0; i < rs->n; i++) {
            const CRule& r = rs->r[i];
            RCnt& k = g_rc[r.id];
            RPrev c{k.matched.load(), k.skipped.load(), k.grabbed.load(), k.deferred.load(), k.failed.load()};
            RLast ls;
            { std::lock_guard<std::mutex> l(g_rmu); ls = g_rlast[r.id]; }
            char f[24];
            logf("composerule: id=%d %s matched=%u frames=%u skipped=%u grabbed=%u deferred=%u failed=%u src=%06X %ux%u %s%s", r.id, r.act == 1 ? "skip" : r.act == 2 ? "grab" : "skipgrab", c.m - prev[r.id].m, frames, c.s - prev[r.id].s, c.g - prev[r.id].g, c.d - prev[r.id].d, c.f - prev[r.id].f,
                 (unsigned)(ls.p & 0xFFFFFF), ls.w, ls.h, fmtName(ls.fmt, f, sizeof f), g_roff[r.id].load() ? " (switched off)" : "");
            prev[r.id] = c;
        }
        return 0;
    } catch (...) { return 1; }
}

void ccTick(void* sc) {   // Present thread, every Present; independent of the skip filter's fault latch
    if ((g_cc_pending.load(std::memory_order_acquire) || g_rr_pending.load(std::memory_order_acquire) || g_gh_pending.load(std::memory_order_acquire)) && GetTickCount64() >= g_c_next.load(std::memory_order_relaxed)) {
        int r = 1;
        __try { r = ccInstallCatch(sc); } __except (EXCEPTION_EXECUTE_HANDLER) { r = 2; }   // 2 = SEH: g_imu may stay locked
        if (r) { ccSet(CC_OFF); logf("composecensus: exception while installing the census hooks, census aborted"); }
        if (r == 2 && !g_dead.exchange(true)) logf("composecensus: install fault, draw filter disabled");
    }
    if (g_cc_state.load(std::memory_order_relaxed) != CC_OFF || g_cc_fault.load(std::memory_order_relaxed)) {
        int r = 1;
        __try { r = ccPresentCatch(); } __except (EXCEPTION_EXECUTE_HANDLER) { r = 1; }
        if (r) { ccSet(CC_OFF); logf("composecensus: exception in the census, census aborted"); }
    }
    if (g_crules.load(std::memory_order_relaxed) || !g_rt_reset.load(std::memory_order_relaxed)) {
        int r = 1;
        __try { r = rulesTickCatch(); } __except (EXCEPTION_EXECUTE_HANDLER) { r = 1; }
        if (r) logf("composerule: exception in the diagnostic line");
    }
    __try { dropDrain(); } __except (EXCEPTION_EXECUTE_HANDLER) { logf("composerule: exception while releasing a dropped grab texture"); }   // the textures a rule edit dropped (rulesPublishLocked): Released here, on the Present thread, outside every lock
    ccHot();   // heals a lost update (two threads recomputing at once)
}
}  // namespace

// Called by the Present hook on every Present (render thread): frame boundary (mode nth occurrence counters restart, mode main learns / locks the main-view target, the census frame advances), and an install that is waiting for the game's OWN device.
void draw_filter_present(void* sc) {
    g_last_present.store(GetTickCount64(), std::memory_order_relaxed);
    g_frame.fetch_add(1, std::memory_order_relaxed);
    ghPresent(sc);   // gphide: the frame that just ended is analysed / verified, its state machine advances (never throws; a fault latches g_dead)
    const Rules* rr = g_rules.load(std::memory_order_acquire);
    if (rr) for (int i = 0; i < MAXC; i++) g_occ[i].store(0, std::memory_order_relaxed);
    if (rr && rr->mode == DF_MAIN) { draw_filter_main_frame(); mainTick(); }
    if (rr && rr->mode == DF_CELLS) cellsTick();
    if (rr && rr->xcells) xcellsTick(rr);
    if (rr && rr->yshadow) yTick(rr);
    ccTick(sc);
    if (g_dead.load()) return;
    if (g_pending.load(std::memory_order_acquire)) presentInstall(sc);
    if (g_census_on.load(std::memory_order_relaxed)) {
        int r = 1;
        __try { r = censusTickCatch(); } __except (EXCEPTION_EXECUTE_HANDLER) { r = 1; }
        if (r && !g_dead.exchange(true)) logf("skipdraw: exception in the draw census: filter disabled for this session");
    }
}

bool draw_filter_config(const DfConfig& c, std::string& err) {
    if (c.n < 0 || c.n > MAXC) { err = "0..48 index counts"; return false; }
    if (c.mode < DF_RECT || c.mode > DF_CELLS) { err = "bad skip mode"; return false; }
    if (c.mode == DF_CELLS && c.n > 0 && c.size_w == 0) { err = "skipmode cells needs a skipsize line (the size of the cells' render targets)"; return false; }
    if (c.shadow && (c.shadow_thr < 1 || c.shadow_thr > 1000 || c.shadow_max < 1 || c.shadow_max > 60)) { err = "shadowhold: shadowthr 1..1000, shadowmax 1..60"; return false; }
    if (c.xcells && c.mode == DF_CELLS) { err = "skipcells cannot be combined with skipmode cells (that mode is the older experiment; use one of them)"; return false; }
    if (c.xcells && (c.size_w == 0 || c.size_h == 0)) { err = "skipcells needs a skipsize line (the size of the render targets whose draws may be dropped)"; return false; }
    if (!c.xcells && c.xslots) { err = "skipslots needs skipcells 1"; return false; }
    if (c.xslots > 0xFFFFu) { err = "skipslots: slot numbers are 0..15"; return false; }
    if (c.rect && !(c.rect[0] >= 0.f && c.rect[1] >= 0.f && c.rect[2] <= 1.f && c.rect[3] <= 1.f && c.rect[0] < c.rect[2] && c.rect[1] < c.rect[3])) { err = "skiprect must satisfy 0 <= x0 < x1 <= 1 and 0 <= y0 < y1 <= 1"; return false; }
    for (int i = 0; i < c.n; i++) if (c.counts[i] == 0) { err = "index count 0"; return false; }
    if ((c.size_w == 0) != (c.size_h == 0) || c.size_w < 0 || c.size_h < 0 || c.size_w > 16384 || c.size_h > 16384) { err = "skipsize needs both W and H in 1..16384"; return false; }
    if (c.nnth < 0 || c.nnth > MAXNTH) { err = "0..16 skipnth entries"; return false; }
    for (int i = 0; i < c.nnth; i++) if (c.nth[i] == 0) { err = "skipnth is 1-based"; return false; }
    if ((c.census_w == 0) != (c.census_h == 0) || c.census_w < 0 || c.census_h < 0 || c.census_w > 16384 || c.census_h > 16384) { err = "drawcensus needs both W and H in 1..16384"; return false; }
    if (g_dead.load()) { err = "draw filter disabled for this session after an earlier fault"; return false; }
    std::lock_guard<std::mutex> l(g_imu);
    Cfg w;
    memset(&w, 0, sizeof w);
    w.n = c.n; w.mode = c.mode; w.has_rect = c.rect != nullptr; w.size_w = c.size_w; w.size_h = c.size_h; w.nnth = c.nnth; w.cw = c.census_w; w.ch = c.census_h; w.xcells = c.xcells; w.xslots = c.xslots; w.yshadow = c.shadow; w.ythr = c.shadow_thr; w.ymax = c.shadow_max;
    for (int i = 0; i < c.n; i++) w.counts[i] = c.counts[i];
    if (c.rect) for (int i = 0; i < 4; i++) w.rect[i] = c.rect[i];
    for (int i = 0; i < c.nnth; i++) w.nth[i] = c.nth[i];
    if (w.n == 0 && w.cw == 0 && !w.xcells && !w.yshadow) { g_pending = false; publishLocked(w); return true; }   // nothing wanted: hooks stay, they only forward
    if (!g_installed) {
        ULONGLONG lp = g_last_present.load();
        if (!g_force_fail && lp && GetTickCount64() - lp < 3000) { g_wanted = w; g_pending = true; return true; }   // the Present hook is alive: install from its thread with the game's own device (retried on the next rule if that fails)
        if (!installHooks(err, nullptr)) return false;
    }
    publishLocked(w);
    return true;
}

bool draw_filter_rules(const unsigned* counts, int n, int mode, const float* rect, std::string& err) {
    DfConfig c;
    c.counts = counts; c.n = n; c.mode = mode; c.rect = rect;
    return draw_filter_config(c, err);
}

bool draw_filter_decode_thunk(const void* fn, bool inst, int* k1, int* k2, std::string& why) {
    Th t;
    if (!decodeThunk((const unsigned char*)fn, inst ? 2 : 0, &t, why)) return false;
    *k1 = t.k1; *k2 = t.k2;
    return true;
}
bool draw_filter_decode_prologue(const unsigned char* b, int n, int minlen, bool all, int* bounds, int* nb, int* len, std::string& why) {
    Pro p;
    bool ok = decodePrologue(b, n, minlen, all, &p, why);
    for (int i = 0; i < p.nb; i++) bounds[i] = p.bounds[i];
    *nb = p.nb; *len = p.len;
    return ok;
}
bool draw_filter_test_trampoline(const unsigned char* fn, int avail, unsigned char** tramp, int* len, std::string& why) {
    Pro p;
    if (!decodePrologue(fn, avail, PATCH_LEN, false, &p, why)) return false;
    *len = p.len;
    *tramp = makeTrampoline(fn, fn, p);
    if (!*tramp) { why = "no memory for the trampoline"; return false; }
    return true;
}
bool draw_filter_test_patch(void* fn, const void* hook, int* nsusp, int* tries) {
    unsigned char nb[PATCH_LEN], ex[PATCH_LEN];
    memcpy(ex, fn, PATCH_LEN);
    jumpTo(nb, hook);
    bool ok = patchInline((unsigned char*)fn, nb, ex, PATCH_LEN);
    *nsusp = g_last_susp; *tries = g_last_tries;
    return ok;
}
void draw_filter_strategies(int* nA, int* nB) { *nA = g_nA; *nB = g_nB; }
unsigned draw_filter_hits(int strategy) {
    unsigned n = 0;
    for (int i = 0; i < MAXTG; i++) if (g_tg[i].kind == (strategy == DF_HIT_B ? K_B : K_A)) n += g_tg[i].hits.load();
    return n;
}
// `composecensus <frames> <label> [key=value ...]`, edge-triggered on the LABEL: a new label starts a new census (frames 0 withdraws); the same label with other parameters is not restarted; an invalid parameter refuses the whole command.
bool compose_census(int frames, int label, const std::string& params, std::string& err) {
    if (frames < 0 || frames > 10) { err = "composecensus needs 1..10 frames"; return false; }
    if (g_dead.load()) { err = "draw filter disabled for this session after an earlier fault"; logf("composecensus: refused, install fault latched"); return false; }
    CcCfg cfg = kCcDefault;
    if (frames > 0 && !parseCcParams(params, &cfg, err)) { logf("composecensus: not started: %s", err.c_str()); return false; }
    std::lock_guard<std::mutex> l(g_imu);
    if (frames == 0) { g_cc_have = false; g_cc_pending = false; ccSet(CC_OFF); return true; }
    if (g_cc_have && g_cc_label.load() == label) {
        logf("composecensus: label %d is unchanged: the frame count / parameters of this line were NOT applied and the census was not restarted (use another label to run again)", label);
        return true;
    }
    g_cc_cfg.store(new CcCfg(cfg), std::memory_order_release);
    g_cc_have = true; g_cc_label = label; g_cc_frames = frames; ccSet(CC_OFF);
    logf("composecensus: start frames=%d label=%d mode=%s lines=%d minw=%u%s%s%s", frames, label, cfg.stage ? "stage" : "detail", cfg.lines, cfg.minw, cfg.ndst ? " dst-list" : "", cfg.hasMaxv ? " maxv" : "", cfg.srvmin || cfg.skip ? " srvmin/skip" : "");
    if (!g_cinstalled || g_c_missing) {   // g_c_missing: an earlier attempt left targets unhooked: every new trigger tries them again (what is hooked stays)
        ULONGLONG lp = g_last_present.load();
        if (!g_force_fail && lp && GetTickCount64() - lp < 3000) { g_cc_pending = true; g_c_left = CC_TRIES; g_c_next.store(0); return true; }   // like the skip rules: installed from the Present thread with the game's own device
        if (!ccInstall(err, nullptr)) { logf("composecensus: done"); return false; }
    }
    ccArmLocked();
    return true;
}
// `composerule` lines, all at once (one rule per line, see parseRules; empty text clears). All or nothing; the census hooks are installed on the first rule (lazily, like the census).
bool compose_rules(const std::string& text, std::string& err) {
    if (g_dead.load()) { err = "draw filter disabled for this session after an earlier fault"; logf("composerule: refused, install fault latched"); return false; }
    CRules tmp;
    if (!parseRules(text, &tmp, err)) { logf("composerule: not applied: %s", err.c_str()); return false; }
    std::lock_guard<std::mutex> l(g_imu);
    if (tmp.n == 0) { g_rr_pending = false; const bool had = g_crules.load() != nullptr; rulesPublishLocked(nullptr); if (had) logf("composerule: cleared"); return true; }
    const CRules* rs = new CRules(tmp);
    if (!g_cinstalled || g_c_missing) {
        ULONGLONG lp = g_last_present.load();
        if (!g_force_fail && lp && GetTickCount64() - lp < 3000) { g_rr_wanted = rs; g_rr_pending = true; g_c_left = CC_TRIES; g_c_next.store(0); return true; }   // installed from the Present thread with the game's own device
        if (!ccInstall(err, nullptr)) { logf("composerule: the hooks could not be installed (%s): no rule is active", err.c_str()); return false; }
    }
    g_rr_pending = false;
    rulesPublishLocked(rs);
    logf("composerule: active (%d rule(s))", rs->n);
    return true;
}
bool compose_rules_active() { return g_crules.load() != nullptr; }
// The recorder's side: the texture the rules grabbed for gp (1..3) within the last 30 frames, with ONE reference for the caller (an ID3D11Texture2D*); false = none (use the screen)
bool compose_grab_get(int gp, void** out) {
    if (!out) return false;
    *out = nullptr;
    if (gp < 1 || gp > 3) return false;
    std::lock_guard<std::mutex> l(g_rmu);
    Grab& s = g_grab[gp];
    if (!s.tex || g_frame.load() - s.frame > 30) return false;
    ID3D11Texture2D_AddRef(s.tex);
    *out = s.tex;
    return true;
}
bool compose_census_installed() { return g_cinstalled; }
// gphide switch (`gphide 0|1`, ini gopro_hide): on = the cells are hidden and recorded from our own textures, off = everything as before. Off takes effect on the next draw; the grab textures are dropped on the next Present. Any thread.
// `gphidemain <0..4>`: which composite Draw (call order) stays on the screen as the main view; 0 = automatic (the first). A change makes gphide learn again at once. Any thread.
int gopro_hide_off_token() { return g_gh_offTok.load(); }
void gopro_hide_off(int mask, int mode) { g_gh_offTok = (mask & 7) | (mode & 3) << 3; }   // gpoff (guncam_campr.cpp): the Present thread acts on a change (ghFrameEnd)
void gopro_hide_main(int n) { if (n >= 0 && n <= g_gh_n + 1 && g_gh_mainOvr.exchange(n) != n) logf("gphide: gphidemain %d (0 = automatic, else the n-th composite Draw in call order stays on the screen): learning again", n); }
void gopro_hide_set(int on) {
    const bool v = on != 0;
    const bool old = g_gh_on.exchange(v);
    if (!v) { g_gh_clockOk.store(false); g_gh_redirect.store(false); ghDropGrabs(); }   // the grabs go NOW: the recorder must not keep filming the last picture
    else g_gh_skipDelay.store(true);
    ccHot();
    if (v != old) logf("gphide: switched %s", v ? "on" : "off");
}
void gopro_hide_brief(GhBrief* o) {   // gpoff evidence (guncam_campr.cpp): racy plain reads of counters the Present / draw threads write, good enough for a log line
    o->state = g_gh_state.load(); o->hiding = g_gh_redirect.load(); o->frames = g_frame.load();
    for (int i = 0; i < 4; i++) o->matched[i] = g_gh_st.matched[i];
    o->redirected = g_gh_st.redirected; o->deviations = g_gh_st.deviations;
}
int gopro_hide_state() { return g_gh_state.load(); }   // 0 idle, 1 installing the hooks, 2 learning, 3 locked (see `gphide: decision:` in the log for hiding or not), 4 back-off after a failed attempt, 5 failed (fault latched)
void draw_filter_test_gphide(int force, int delay, int window, int backoffMs) { g_gh_force = force; g_gh_startDelay = delay; g_gh_window = window; g_gh_backoffMs = backoffMs; }
void draw_filter_test_gphide_fault(int on) { g_gh_testFault = on; }
void draw_filter_test_gphide_cells(int n) { g_gh_nForce = n; }
void draw_filter_test_gphide_stats(unsigned* pre, unsigned* deep, unsigned* redirected) { *pre = g_gh_st.pre; *deep = g_gh_st.deep; *redirected = g_gh_st.redirected; }
void draw_filter_test_fail_install(bool fail) { std::lock_guard<std::mutex> l(g_imu); g_force_fail = fail; }
void draw_filter_test_refuse_patches(int n, int how) { std::lock_guard<std::mutex> l(g_imu); g_force_refuse = n; g_force_how = how; }
std::string draw_filter_test_patch_why() { return patchWhy(); }   // the reason of the last draw_filter_test_patch refusal
int draw_filter_test_census_missing() { std::lock_guard<std::mutex> l(g_imu); return g_c_missing; }
bool draw_filter_installed() { return g_installed; }
int draw_filter_shadow_state() {
    std::lock_guard<std::mutex> l(g_yMu);
    const YSt& y = g_y;
    return !y.on ? 0 : y.bad ? 4 : y.streak >= Y_LEARN ? 3 : y.ever ? 2 : 1;
}
void draw_filter_test_fail_base(bool fail) { std::lock_guard<std::mutex> l(g_imu); g_force_fail_base = fail; }
void draw_filter_test_patch_hooks(void (*afterSuspend)(), int faultWindow) { g_testAfterSuspend = afterSuspend; g_testFaultWindow = faultWindow; }
int draw_filter_test_nt_threads(unsigned long* out, int max) { ntPrepare(); DWORD t[1024]; const int n = ntThreads(GetCurrentProcessId(), t, 1024); for (int i = 0; i < n && i < max; i++) out[i] = t[i]; return n; }
bool draw_filter_test_swap_vtable(void** slot, void* fn, void* hook, std::string& why) { return swapVtable(slot, fn, hook, why); }
bool draw_filter_test_tramp_is(void* fn) {
    for (int i = 0; i < M_COUNT - M_D; i++) for (int j = 0; j < MAXPM; j++) if (g_ctg[i][j].tramp == fn) return true;
    for (int i = 0; i < MAXTG; i++) if (g_tg[i].tramp == fn) return true;
    return false;
}
void draw_filter_test_before_swap(void (*fn)(void*)) { g_testBeforeSwap = fn; }
void* draw_filter_test_last_tramp() { return g_testLastTr; }
void draw_filter_test_base_cands(void* const* fns, const int* slots, const bool* refuse, int n) {
    std::lock_guard<std::mutex> l(g_imu);
    g_testBaseCands.clear();
    for (int i = 0; i < n; i++) g_testBaseCands.push_back(TestBaseCand{fns[i], slots[i], refuse ? refuse[i] : false});
}
void draw_filter_test_no_nt(bool on) { g_testNoNt = on ? 1 : 0; }
void draw_filter_test_window_fault_late(int on) { g_testFaultWindow = on ? 2 : 0; }
int draw_filter_test_window_filter(unsigned long code) { return windowFilter((DWORD)code); }
int draw_filter_test_base_done() { std::lock_guard<std::mutex> l(g_imu); return (int)g_bdone.size(); }

}  // namespace gc
