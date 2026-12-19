// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// Camera probe + strike camera. Inert until cam_probe(1) (timeline driven by the Present thread, memory touched only by the Tcam thunk on the engine thread) or gc_role = "STRIKE" (the strike object, registered by Tinit).
// Writes only inside the probe phases, original bytes saved first; every engine read / write is bounded and SEH guarded, any failure is logged and the original behaviour continues.
#include "guncam.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>

namespace gc {
namespace {

// ---- offsets (this-relative) ----
const size_t SCAN_LO = 0x280, SCAN_HI = 0x440, SCAN_LEN = SCAN_HI - SCAN_LO;   // the dump window
const size_t NOTE_LO = 0x2b0, NOTE_HI = 0x300;                                 // where the basis is expected (preferred when several triples match)
const size_t FOV_OFF = 0x340;                                                  // fov (a float)
const size_t OFF_WINDOW_LEN = 0x6b0, OFF_RENDER_MASK = 0x48c;                  // window length / render mask (also written by guncam_vt.cpp preRoll / postOutside)
const double PI = 3.14159265358979323846;

bool rdBytes(const void* p, void* out, size_t n) { __try { memcpy(out, p, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool wrBytes(void* p, const void* in, size_t n) { __try { memcpy(p, in, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
void appf(char* out, size_t n, const char* fmt, ...) {
    size_t l = strlen(out);
    if (l + 1 >= n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + l, n - l, fmt, ap);
    va_end(ap);
}

// ---- scan: three triples (stride 3 or 4 values apart) that are unit length and mutually orthogonal ----
struct Match { int off, stride; bool dbl, ident; };
template <class T> bool orthonormal(const T* a, const T* b, const T* c, bool& ident) {
    for (int i = 0; i < 3; i++) if (!std::isfinite((double)a[i]) || !std::isfinite((double)b[i]) || !std::isfinite((double)c[i])) return false;
    auto dot = [](const T* x, const T* y) { return (double)x[0] * y[0] + (double)x[1] * y[1] + (double)x[2] * y[2]; };
    if (std::fabs(dot(a, a) - 1) > 0.04 || std::fabs(dot(b, b) - 1) > 0.04 || std::fabs(dot(c, c) - 1) > 0.04) return false;
    if (std::fabs(dot(a, b)) > 0.02 || std::fabs(dot(a, c)) > 0.02 || std::fabs(dot(b, c)) > 0.02) return false;
    ident = std::fabs(a[0] - 1) + std::fabs(a[1]) + std::fabs(a[2]) + std::fabs(b[0]) + std::fabs(b[1] - 1) + std::fabs(b[2]) + std::fabs(c[0]) + std::fabs(c[1]) + std::fabs(c[2] - 1) < 1e-5;
    return true;
}
// only 3x3 / 4x4 row (= column) layouts of float / double are found, not a quaternion or a 3x4
template <class T> int scanT(const unsigned char* buf, int len, Match* out, int cap) {
    const int sz = (int)sizeof(T);
    int n = 0;
    for (int off = 0; off + 3 * sz <= len; off += sz)
        for (int k = 0; k < 2; k++) {   // rows of 3 values (3x3) or of 4 (the 4x4 matrix)
            int st = (3 + k) * sz;
            if (off + 2 * st + 3 * sz > len || n >= cap) continue;
            T a[3], b[3], c[3];
            memcpy(a, buf + off, sizeof a); memcpy(b, buf + off + st, sizeof b); memcpy(c, buf + off + 2 * st, sizeof c);
            bool id = false;
            if (orthonormal(a, b, c, id)) out[n++] = {off, st, sz == 8, id};
        }
    return n;
}
// the position that goes with a basis: the 4th row of a 4x4 (when its w == 1), or the triple right after a 3x3 (a guess: finite and sane)
template <class T> int findPos(const unsigned char* buf, int len, const Match& m) {
    const int sz = (int)sizeof(T), p = m.off + 3 * m.stride;
    T r[4] = {0, 0, 0, 1};
    if (p + (m.stride == 4 * sz ? 4 : 3) * sz > len) return -1;
    memcpy(r, buf + p, (m.stride == 4 * sz ? 4 : 3) * sz);
    for (int i = 0; i < 3; i++) if (!std::isfinite((double)r[i]) || std::fabs((double)r[i]) > 1e7) return -1;
    if (m.stride == 4 * sz && std::fabs((double)r[3] - 1) > 1e-3) return -1;
    return p;
}

// ---- patches: the original bytes are kept; a value we wrote ourselves is never rewritten and never "restored" over an engine value ----
struct Patch { size_t off = 0, len = 0; bool have = false; unsigned char orig[24]{}, wrote[24]{}; };
typedef void (*Xf)(const unsigned char* in, unsigned char* out, const void* ctx);
// rotates about Y (Y is up in the world and in the body frame); a different matrix convention shows as a different turn in the picture, nothing breaks.
template <class T> void xRot(const unsigned char* in, unsigned char* out, const void*) { T v[3]; memcpy(v, in, sizeof v); T r[3] = {v[2], v[1], (T)-v[0]}; memcpy(out, r, sizeof r); }   // x' = z, z' = -x: +90 deg about Y
template <class T> void xMov(const unsigned char* in, unsigned char* out, const void* ctx) { const T* f = (const T*)ctx; T v[3]; memcpy(v, in, sizeof v); for (int i = 0; i < 3; i++) v[i] += (T)2 * f[i]; memcpy(out, v, sizeof v); }
template <class T> void xSet(const unsigned char*, unsigned char* out, const void* ctx) { memcpy(out, ctx, sizeof(T)); }
// P3 "cockpit": the HUD camera's body-frame delta to a pose behind and above the pilot's head, extra nose-down pitch, fov 110 deg.
const double P3_DELTA[3] = {3.033 - 3.7, 1.606 - 1.25, 0.0}, P3_PITCH_DEG = 20.0 - 3.9, P3_FOV_DEG = 110.0;   // 20 deg down in total, the base already looks 3.9 deg down; wide angle 110 deg (xSet writes the value as given)
template <class T> void xAdd(const unsigned char* in, unsigned char* out, const void* ctx) { const double* d = (const double*)ctx; T v[3]; memcpy(v, in, sizeof v); for (int i = 0; i < 3; i++) v[i] += (T)d[i]; memcpy(out, v, sizeof v); }
template <class T> void xPitch(const unsigned char* in, unsigned char* out, const void*) {   // every basis triple turned nose-down about body z (right): (1,0,0) -> (cos a, -sin a, 0)
    double a = P3_PITCH_DEG * PI / 180.0, c = std::cos(a), s = std::sin(a);
    T v[3]; memcpy(v, in, sizeof v);
    T r[3] = {(T)(v[0] * c + v[1] * s), (T)(-v[0] * s + v[1] * c), v[2]};
    memcpy(out, r, sizeof r);
}
int patchRun(char* base, Patch& p, Xf f, const void* ctx) {   // 0 failed, 1 our own earlier write is still there (persistent field), 2 written
    unsigned char cur[24], nw[24];
    if (!rdBytes(base + p.off, cur, p.len)) return 0;
    if (p.have && memcmp(cur, p.wrote, p.len) == 0) return 1;
    f(cur, nw, ctx);
    if (!wrBytes(base + p.off, nw, p.len)) return 0;
    memcpy(p.orig, cur, p.len); memcpy(p.wrote, nw, p.len); p.have = true;
    return 2;
}
void patchRestore(char* base, Patch& p) {   // only while the field still holds OUR value: an engine value (recomputed field) is left alone
    if (!p.have) return;
    unsigned char cur[24];
    if (rdBytes(base + p.off, cur, p.len) && memcmp(cur, p.wrote, p.len) == 0) wrBytes(base + p.off, p.orig, p.len);
    p.have = false;
}

struct Cam { bool tried = false, found = false, dbl = false, fovOk = false, fovDbl = false, fovDeg = false; char* base = nullptr; int off = 0, stride = 0, pos = -1; };

struct S {
    std::atomic<bool> on{false};
    std::atomic<void*> strike{nullptr}, hud{nullptr};
    std::atomic<int> strikeRt{-1}, phase{0}, hudDump{0};
    std::atomic<ULONGLONG> deadline{0}, nextDump{0}, fake{0};
    std::atomic<long> nHud{0}, nStrike{0}, p1n{0}, p2n{0}, p3n{0};
    std::atomic<unsigned long> tcamTid{0};
    std::atomic<bool> strikeDump{false};
    std::atomic<int> swallowed{0};
    std::string dir;   // PNG folder, set by campr_start before on = true
    // Tcam thread (HUD camera) under mu
    std::mutex mu;
    Cam cam;
    Patch rot[3], pos, fov;
    int applied = 0, dumps = 0;
    unsigned char prev[SCAN_LEN]{};
    const char* prevBase = nullptr;
    // Present thread
    std::atomic<int> stage{0};
    ULONGLONG t0 = 0, lastSec = 0, armEnd = 0, dbAt = 0;
    long pH = 0, pK = 0, lastK = 0;
    bool thrLogged = false, dbWrote = false;
    double dbLen = 0;
    unsigned dbMask = 0;
    // frame-time statistics (Present thread): one slot per PERF_WIN entry, plain counters
    long pfN[7]{};
    double pfSum[7]{}, pfMax[7]{};
    bool pfDone[7]{};
    long long qLast = 0, qFreq = 0;
};
S& st() { static S* x = new S; return *x; }
ULONGLONG nowMs() { ULONGLONG f = st().fake; return f ? f : GetTickCount64(); }

// ---- P0: dump + scan (Tcam thread) ----
void logScan(const char* tag, const char* bn, size_t lo, const char* kind, const Match* m, int n) {
    char line[512];
    snprintf(line, sizeof line, "GCPROBE1 dump#%s scan %s: %d hit(s)", tag, kind, n);
    for (int i = 0; i < n && i < 8; i++) appf(line, sizeof line, " stride%d@%s+0x%X%s", m[i].stride, bn, (unsigned)(lo + m[i].off), m[i].ident ? "(identity)" : "");
    logf("%s", line);
}
const Match* pickBasis(const Match* m, int n, size_t lo, bool useNote) {   // first non-identity hit; one inside the expected window wins
    const Match* first = nullptr;
    for (int i = 0; i < n; i++) {
        if (m[i].ident) continue;
        if (useNote && lo + m[i].off >= NOTE_LO && lo + m[i].off < NOTE_HI) return &m[i];
        if (!first) first = &m[i];
    }
    return first;
}
void discover(S& s, const char* tag, const unsigned char* buf, char* base, size_t lo, bool atThis, const Match* fm, int nf, const Match* dm, int nd, void* self, uint64_t rax, long long rel) {
    Cam& c = s.cam;
    c = Cam();
    c.tried = true;
    const Match* m = pickBasis(fm, nf, lo, atThis);
    if (!m) m = pickBasis(dm, nd, lo, atThis);
    if (!m) {
        logf("GCPROBE1 cam-struct fail rax=%p rel=%lld basis_off=- pos_off=- type=- (no unit-orthogonal triple%s in %s+0x%X..+0x%X)", (void*)rax, rel, nf + nd ? " that is not the identity" : "", atThis ? "this" : "rax", (unsigned)lo, (unsigned)(lo + SCAN_LEN));
        return;
    }
    c.found = true; c.dbl = m->dbl; c.base = base; c.off = (int)lo + m->off; c.stride = m->stride;
    int p = m->dbl ? findPos<double>(buf, (int)SCAN_LEN, *m) : findPos<float>(buf, (int)SCAN_LEN, *m);
    c.pos = p < 0 ? -1 : (int)lo + p;
    if (atThis) {
        unsigned char b[8];
        if (rdBytes((char*)self + FOV_OFF, b, 8)) {
            float f; double d;
            memcpy(&f, b, 4); memcpy(&d, b, 8);
            auto plaus = [](double v) { return std::isfinite(v) && std::fabs(v) >= 0.01 && std::fabs(v) <= 360.0; };
            if (plaus(f)) { c.fovOk = true; c.fovDbl = false; c.fovDeg = std::fabs(f) > 3.2; }
            else if (plaus(d)) { c.fovOk = true; c.fovDbl = true; c.fovDeg = std::fabs(d) > 3.2; }
        }
    }
    size_t sz = m->dbl ? 8 : 4;
    for (int i = 0; i < 3; i++) { s.rot[i] = Patch(); s.rot[i].off = (size_t)c.off + (size_t)i * m->stride; s.rot[i].len = 3 * sz; }
    s.pos = Patch(); s.pos.off = (size_t)c.pos; s.pos.len = 3 * sz;
    s.fov = Patch(); s.fov.off = FOV_OFF; s.fov.len = c.fovDbl ? 8 : 4;
    char posS[16] = "-", fovS[48] = "n/a (rax is not inside the object)";
    if (c.pos >= 0) snprintf(posS, sizeof posS, "0x%X", (unsigned)c.pos);
    if (atThis) snprintf(fovS, sizeof fovS, "%s", !c.fovOk ? "not a plausible angle" : c.fovDbl ? (c.fovDeg ? "double degrees" : "double radians") : (c.fovDeg ? "float degrees" : "float radians"));
    logf("GCPROBE1 cam-struct ok rax=%p rel=%lld basis_off=0x%X pos_off=%s type=%s stride=%d offsets-from=%s fov(+0x340)=%s", (void*)rax, rel, (unsigned)c.off, posS, m->dbl ? "double" : "float", m->stride, atThis ? "this" : "rax", fovS);
    (void)tag;
}
void doDump(S& s, const char* tag, bool hud, void* self, uint64_t rax) {
    const char* thisp = (const char*)self;
    long long rel = (long long)((const char*)rax - thisp);
    bool inside = rax >= 0x10000 && rel >= 0 && rel < 0x800;
    bool useRax = rax >= 0x10000 && !inside;   // bounded fallback: rax is not inside the object -> the camera lives elsewhere; read ITS first 0x1C0 bytes instead
    const char* base = useRax ? (const char*)rax : thisp;
    const char* bn = useRax ? "rax" : "this";
    size_t lo = useRax ? 0 : SCAN_LO;
    unsigned char buf[SCAN_LEN];
    if (!rdBytes(base + lo, buf, SCAN_LEN)) {
        logf("GCPROBE1 dump#%s: read of %s+0x%X..+0x%X failed (this=%p rax=%p rel=%lld)", tag, bn, (unsigned)lo, (unsigned)(lo + SCAN_LEN), self, (void*)rax, rel);
        if (hud && !s.cam.tried) { s.cam = Cam(); s.cam.tried = true; logf("GCPROBE1 cam-struct fail rax=%p rel=%lld basis_off=- pos_off=- type=- (memory not readable)", (void*)rax, rel); }
        return;
    }
    logf("GCPROBE1 dump#%s: this=%p rax=%p rel=%lld rax is %s the object; window %s+0x%X..+0x%X", tag, self, (void*)rax, rel, inside ? "inside" : (rax < 0x10000 ? "not a pointer," : "outside"), bn, (unsigned)lo, (unsigned)(lo + SCAN_LEN));
    char line[512];
    for (size_t i = 0; i < SCAN_LEN; i += 64) {
        snprintf(line, sizeof line, "GCPROBE1 dump#%s f %s+0x%X:", tag, bn, (unsigned)(lo + i));
        for (int j = 0; j < 16; j++) { float f; memcpy(&f, buf + i + j * 4, 4); appf(line, sizeof line, " %.4g", f); }
        logf("%s", line);
    }
    for (size_t i = 0; i < SCAN_LEN; i += 64) {
        snprintf(line, sizeof line, "GCPROBE1 dump#%s d %s+0x%X:", tag, bn, (unsigned)(lo + i));
        for (int j = 0; j < 8; j++) { double d; memcpy(&d, buf + i + j * 8, 8); appf(line, sizeof line, " %.5g", d); }
        logf("%s", line);
    }
    if (hud) {   // which fields moved since the previous dump of this object
        if (s.prevBase == base) {
            snprintf(line, sizeof line, "GCPROBE1 dump#%s changed vs the previous dump (4-byte fields):", tag);
            int n = 0;
            for (size_t i = 0; i < SCAN_LEN; i += 4) if (memcmp(buf + i, s.prev + i, 4) != 0 && ++n <= 40) appf(line, sizeof line, " +0x%X", (unsigned)(lo + i));
            appf(line, sizeof line, " total=%d", n);
            logf("%s", line);
        }
        memcpy(s.prev, buf, SCAN_LEN);
        s.prevBase = base;
    }
    Match fm[16], dm[16];
    int nf = scanT<float>(buf, (int)SCAN_LEN, fm, 16), nd = scanT<double>(buf, (int)SCAN_LEN, dm, 16);
    logScan(tag, bn, lo, "float", fm, nf);
    logScan(tag, bn, lo, "double", dm, nd);
    if (hud && !s.cam.tried) discover(s, tag, buf, (char*)base, lo, !useRax, fm, nf, dm, nd, self, rax, rel);
}

// ---- P1 / P2 (Tcam thread, HUD camera, after the original) ----
void leavePhase(S& s, int ph) {
    char* b = s.cam.base;
    if (ph == 1 || ph == 3) for (auto& p : s.rot) patchRestore(b, p);
    if (ph == 2 || ph == 3) { patchRestore(b, s.pos); patchRestore(b, s.fov); }
}
bool setFov(S& s, char* b, double deg) {   // true = written now
    if (!s.cam.fovOk) return false;
    double v = s.cam.fovDeg ? deg : deg * PI / 180.0;
    float vf = (float)v;
    return patchRun(b, s.fov, s.cam.fovDbl ? xSet<double> : xSet<float>, s.cam.fovDbl ? (const void*)&v : (const void*)&vf) == 2;
}
void applyPhases(S& s) {
    int ph = s.phase;
    if (ph != s.applied) {
        leavePhase(s, s.applied);
        s.applied = ph;
        if (ph && !s.cam.found) logf("GCPROBE1 write P%d skipped (fail: no camera structure was found by the P0 scan)", ph);
    }
    if (!s.cam.found || !ph) return;
    char* b = s.cam.base;
    bool w = false;
    if (ph == 1) {
        for (auto& p : s.rot) w |= patchRun(b, p, s.cam.dbl ? xRot<double> : xRot<float>, nullptr) == 2;
        if (w) s.p1n++;
        return;
    }
    if (ph == 3) {   // cockpit: body-frame position delta, extra nose-down pitch, wide fov
        for (auto& p : s.rot) w |= patchRun(b, p, s.cam.dbl ? xPitch<double> : xPitch<float>, nullptr) == 2;
        if (s.cam.pos >= 0) w |= patchRun(b, s.pos, s.cam.dbl ? xAdd<double> : xAdd<float>, P3_DELTA) == 2;
        w |= setFov(s, b, P3_FOV_DEG);
        if (w) s.p3n++;
        return;
    }
    if (s.cam.pos >= 0) {   // position + 2 m along basis vector 0
        double fd[3]; float ff[3];
        bool ok = s.cam.dbl ? rdBytes(b + s.cam.off, fd, sizeof fd) : rdBytes(b + s.cam.off, ff, sizeof ff);
        if (ok) w |= patchRun(b, s.pos, s.cam.dbl ? xMov<double> : xMov<float>, s.cam.dbl ? (const void*)fd : (const void*)ff) == 2;
    }
    w |= setFov(s, b, 40.0);
    if (w) s.p2n++;
}

// ---- timeline (Present thread) ----
bool armedNow() { return nowMs() < st().deadline.load(); }
std::string outDir() {   // never a cwd-relative guess: "" = no PNGs
    if (!st().dir.empty()) return st().dir;
    std::string d = probe_out_dir();
    return d == "." ? "" : d;
}
void shot(const std::string& rts, const char* file, bool describe) {
    std::string d = outDir();
    if (d.empty()) { logf("GCPROBE1 preview %s: not queued (no output folder: cam_probe got no dir and rt_probe is off)", file); return; }
    if (!preview_request(rts, d + "\\" + file, 640, describe)) logf("GCPROBE1 preview %s: not queued", file);
}
void stP0(S& s, ULONGLONG) {
    void* h = s.hud;
    void* k = s.strike;
    char ks[24] = "none";
    if (k) snprintf(ks, sizeof ks, "%p", k);
    logf("GCPROBE1 role: HUD this=%p STRIKE this=%s", h, ks);
    s.nextDump = 0;
    s.hudDump = h ? 3 : 0;
    if (!h) logf("GCPROBE1 cam-struct fail rax=- rel=- basis_off=- pos_off=- type=- (no Tcam call from a HUD camera since cam_probe started)");
    shot("mfd8", "camprobe_P0.png", false);
}
void stP1on(S& s, ULONGLONG) { s.phase = 1; logf("GCPROBE1 P1 on: basis rotated 90 deg about Y after every Tcam return"); }
void stP1png(S&, ULONGLONG) { shot("mfd8", "camprobe_P1.png", false); }
void stP2on(S& s, ULONGLONG) { s.phase = 2; logf("GCPROBE1 P2 on: position +2 m along basis vector 0, fov 40 deg"); }
void stP1log(S& s, ULONGLONG) { logf("GCPROBE1 write P1 applied=%ld", s.p1n.load()); }
void stP2png(S&, ULONGLONG) { shot("mfd8", "camprobe_P2.png", false); }
void stStop(S& s, ULONGLONG) { s.phase = 0; logf("GCPROBE1 P2 off: no more writes"); }
void stP2log(S& s, ULONGLONG) { logf("GCPROBE1 write P2 applied=%ld", s.p2n.load()); }
void stArm(S& s, ULONGLONG) {
    void* k = s.strike;
    if (!k) { logf("GCPROBE2 arm: no STRIKE object registered (gc_role) -> the S / D stages have nothing to do"); return; }
    s.strikeDump = true;
    bool ok = campr_arm(10);
    s.armEnd = s.deadline.load();
    logf("GCPROBE2 arm: strike_arm(10) %s, strike this=%p", ok ? "raised gun_cam_start" : "could not raise gun_cam_start", k);
}
void stShotS(S& s, ULONGLONG) {
    if (!s.strike) return;
    if (s.strikeDump) logf("GCPROBE1 dump#S: no Tcam call from the strike object while armed (so far)");
    char rts[64] = "mfd9";   // the expected name; the indicator's own render_target = N draws into "mfdN" and goes first
    int n = s.strikeRt;
    if (n >= 0 && n != 9) snprintf(rts, sizeof rts, "mfd%d,mfd9", n);
    shot(rts, "camprobe_S_armed.png", true);
}
void stDisarm(S& s, ULONGLONG now) {
    void* k = s.strike;
    if (!k) { logf("GCPROBE2 disarm A: skipped (no strike object)"); return; }
    logf("GCPROBE2 disarm A: strike tcam/s after=%ld (%.0f s after the deadline, no event forwarded since)", s.lastK, (double)(now - s.armEnd) / 1000.0);
    if (s.lastK <= 0) { logf("GCPROBE2 disarm B: skipped (A was enough: strike tcam/s after=0)"); return; }
    if (!rdBytes((char*)k + OFF_WINDOW_LEN, &s.dbLen, 8) || !rdBytes((char*)k + OFF_RENDER_MASK, &s.dbMask, 4)) { logf("GCPROBE2 disarm B: skipped: no evidenced offset (strike object not readable)"); return; }
    double z = 0; unsigned zm = 0;
    s.dbWrote = wrBytes((char*)k + OFF_WINDOW_LEN, &z, 8) && wrBytes((char*)k + OFF_RENDER_MASK, &zm, 4);
    s.dbAt = now;
    logf("GCPROBE2 disarm B: %s [+0x6b0] window length %g -> 0 and [+0x48c] render mask 0x%X -> 0 (the fields guncam_vt.cpp already writes: keep_rolling / render_outside)", s.dbWrote ? "wrote" : "write failed:", s.dbLen, s.dbMask);
}
void stDisarmB(S& s, ULONGLONG) {
    void* k = s.strike;
    if (!s.dbWrote || !k) return;
    logf("GCPROBE2 disarm B: strike tcam/s after=%ld; the two fields are put back", s.lastK);
    wrBytes((char*)k + OFF_WINDOW_LEN, &s.dbLen, 8);
    wrBytes((char*)k + OFF_RENDER_MASK, &s.dbMask, 4);
    s.dbWrote = false;
}
void stP3on(S& s, ULONGLONG) {
    char fv[64] = "fov not writable (no plausible fov field)";
    {
        std::lock_guard<std::mutex> l(s.mu);
        if (s.cam.fovOk) snprintf(fv, sizeof fv, "fov written as %g %s (%s)", s.cam.fovDeg ? P3_FOV_DEG : P3_FOV_DEG * PI / 180.0, s.cam.fovDeg ? "deg" : "rad", s.cam.fovDbl ? "double" : "float");
    }
    s.phase = 3;
    logf("GCPROBE1 P3 on: cockpit pose, body-frame position delta (%.3f, %.3f, %.3f) m, extra pitch down %.1f deg, fov %.0f deg; %s", P3_DELTA[0], P3_DELTA[1], P3_DELTA[2], P3_PITCH_DEG, P3_FOV_DEG, fv);
}
void stP3png(S&, ULONGLONG) { shot("mfd8", "camprobe_P3.png", false); }
void stP3off(S& s, ULONGLONG) { s.phase = 0; logf("GCPROBE1 P3 off: base pose restored"); logf("GCPROBE1 write P3 applied=%ld", s.p3n.load()); }

// ---- frame-time statistics per window (Present thread; QueryPerformanceCounter interval between two campr_tick calls, attributed to the window holding the later tick) ----
struct PerfWin { const char* name; ULONGLONG from, to; };
const PerfWin PERF_WIN[7] = {{"base", 2000, 10000}, {"P1", 14000, 22000}, {"P2", 22000, 30000}, {"P3", 30000, 35000}, {"armed", 35000, 45000}, {"afterA", 45000, 55000}, {"afterB", 55000, 65000}};
void perfEmit(S& s, int i) {
    s.pfDone[i] = true;
    logf("GCPROBE2 perf %s n=%ld avg_ms=%.2f max_ms=%.2f", PERF_WIN[i].name, s.pfN[i], s.pfN[i] ? s.pfSum[i] / s.pfN[i] : 0.0, s.pfMax[i]);
}
void perfTick(S& s, ULONGLONG now) {
    LARGE_INTEGER q;
    if (s.qFreq <= 0 || !QueryPerformanceCounter(&q)) return;   // fail-open: no statistics, the probe goes on
    double dt = s.qLast ? (double)(q.QuadPart - s.qLast) * 1000.0 / (double)s.qFreq : -1.0;
    s.qLast = q.QuadPart;
    ULONGLONG t = now - s.t0;
    for (int i = 0; i < 7; i++) {
        if (s.pfDone[i] || t < PERF_WIN[i].from) continue;
        if (t >= PERF_WIN[i].to) { perfEmit(s, i); continue; }
        if (dt < 0) continue;
        s.pfN[i]++; s.pfSum[i] += dt;
        if (dt > s.pfMax[i]) s.pfMax[i] = dt;
    }
}
void stDone(S& s, ULONGLONG) {
    for (int i = 0; i < 7; i++) if (!s.pfDone[i]) perfEmit(s, i);   // done ends the last window early
    logf("GCPROBE1 done: no more writes, no more probe lines");
    s.on = false;
}

struct Step { ULONGLONG at; void (*fn)(S&, ULONGLONG); };
const Step STEPS[] = {{10000, stP0}, {14000, stP1on}, {18000, stP1png}, {22000, stP2on}, {23000, stP1log}, {26000, stP2png}, {30000, stStop}, {30000, stP3on}, {31000, stP2log}, {34000, stP3png}, {35000, stP3off}, {35000, stArm},
                      {40000, stShotS}, {55000, stDisarm}, {60000, stDisarmB}, {62000, stDone}};
const int N_STEPS = (int)(sizeof STEPS / sizeof STEPS[0]);

void timeline(S& s) {
    ULONGLONG now = nowMs();
    if (!s.thrLogged && s.tcamTid) { s.thrLogged = true; logf("GCPROBE1 thread tcam=%lu present=%lu", s.tcamTid.load(), (unsigned long)GetCurrentThreadId()); }
    if (now - s.lastSec >= 1000) {
        long h = s.nHud, k = s.nStrike;
        s.lastK = k - s.pK;
        logf("GCPROBE2 tcam/s hud=%ld strike=%ld armed=%d", h - s.pH, s.lastK, armedNow() ? 1 : 0);
        s.pH = h; s.pK = k; s.lastSec = now;
    }
    while (s.on && s.stage < N_STEPS && now - s.t0 >= STEPS[s.stage].at) { const Step& p = STEPS[s.stage]; s.stage++; p.fn(s, now); }
}

// ======== product path: external cameras EXT1 / EXT2 (ini strike_on), separate from the probe above ========
// The camera struct is four rows of four floats = the camera's WORLD matrix (rows 0..2 = forward / up / right axes, row 3 = world position, fov = float radians), rewritten by the engine at every Tcam call as (local pose from the indicator Lua) x (aircraft world matrix).
// An absolute BODY-frame pose needs the aircraft matrix A: the EXT indicators' Lua pose is the identity, so the matrix the engine leaves there IS A; the thunk replaces it by (pose rows) x A with position A.pos + p x A.rot. Body axes: x forward, y up, z right.
const size_t EXT_BASIS = 0x2C0, EXT_BLOCK = 64, EXT_FOV = 0x340;
struct Pose { double x = 0, y = 0, z = 0, yaw = 0, pitch = 0, roll = 0, fov = 70; };
struct ExtCam {
    std::atomic<void*> obj{nullptr};
    std::atomic<int> rt{-1};
    std::atomic<bool> rec{true};                     // ini extN_rec: does a weapon release record this camera
    std::atomic<long> calls{0}, callsAtArm{0};
    std::atomic<ULONGLONG> recDl{0}, upAt{0};        // recDl: end of the release-armed window (only while rec); upAt: when to log the "strike up" evidence
    Pose pose; bool have = false; unsigned ver = 0;  // under E::mu (Lua thread writes, Tcam thread copies)
    double lp[3] = {0, 0, 0};                        // under E::mu: the indicator Lua local pose position (camera.pos): the engine composes pos = A.pos + lp x A.rot, so A is recovered before the pose is applied
    std::atomic<long> scanAt{0};                     // diag: the Tcam call count at which the scan runs (registration + 90)
    std::atomic<bool> scanned{false};                // diag: the one-off scan of the object for the local position has run
    float eng[3] = {0, 0, 0}, org[3] = {0, 0, 0};    // Tcam thread, diagnostics: the engine own position / the recovered aircraft origin of the last capture
    // live local position: the scan (extScan) found the indicator's local position as exactly ONE float triple at this+lpOff. While lpLive, every frame reads it back, recovers the aircraft origin with it, and writes the set_cam position into it, so the engine draws the own aircraft model where the camera is.
    std::atomic<int> lpOff{-1};                      // -1 = not scanned / not found / ambiguous
    std::atomic<int> lpKnown{-1};                    // the offset a scan confirmed earlier in THIS DCS process: kept over mission reloads, -1 = none yet
    std::atomic<bool> lpLive{false};
    std::atomic<long> lpWrites{0};
    std::atomic<bool> lpFar{false};
    float lpNow[3] = {0, 0, 0}, wpos[3] = {0, 0, 0}; // Tcam thread: the local position read this frame / the world position written last
    ULONGLONG dgT = 0;
    // Tcam thread only
    unsigned char base[EXT_BLOCK]{}, wrote[EXT_BLOCK]{};
    bool haveBase = false, haveWrote = false, fovWarned = false;
    unsigned applied = 0, logged = 0;
    ULONGLONG logT = 0;
    long bad = 0;
    // Present thread only
    ULONGLONG watchDl = 0, t0 = 0;
    int stage = 0;
    long n0 = 0;
};
struct E {
    std::atomic<int> n{0};                           // configured cameras (ini strike_on), 0 = feature off
    std::mutex mu;
    ExtCam c[2];
    std::atomic<ULONGLONG> viewDl{0};
    std::atomic<int> swallowed{0}, wlog{0};
    ULONGLONG lastViewLog = 0;
};
E& xe() { static E* x = new E; return *x; }
int extIndex(void* self) {
    if (!self) return -1;
    E& e = xe();
    for (int i = 0; i < 2; i++) if (e.c[i].obj.load() == self) return i;
    return -1;
}
ULONGLONG extEff(const ExtCam& c) { return std::max(c.recDl.load(), xe().viewDl.load()); }   // the camera has to render until then
bool extRegistered() { E& e = xe(); for (int i = 0; i < 2 && i < e.n; i++) if (e.c[i].obj.load()) return true; return false; }

// body-frame axes of a pose, rows = forward, up, right; intrinsic yaw (about up, + toward the right wing), then pitch (about the new right axis, + nose up), then roll (about the new forward axis, + right wing down)
void extAxes(const Pose& p, double L[3][3]) {
    const double y = p.yaw * PI / 180, t = p.pitch * PI / 180, r = p.roll * PI / 180;
    const double cy = cos(y), sy = sin(y), ct = cos(t), st_ = sin(t), cr = cos(r), sr = sin(r);
    const double f[3] = {cy, 0, sy}, u[3] = {0, 1, 0}, rt[3] = {-sy, 0, cy};
    for (int k = 0; k < 3; k++) {
        double f2 = f[k] * ct + u[k] * st_, u2 = u[k] * ct - f[k] * st_;
        L[0][k] = f2;
        L[1][k] = u2 * cr + rt[k] * sr;
        L[2][k] = rt[k] * cr - u2 * sr;
    }
}
// A = the aircraft matrix (16 floats, 4 rows of 4), W = the camera's world matrix for the pose
void extCompose(const Pose& p, const float* A, float* W) {
    double L[3][3];
    extAxes(p, L);
    const double pb[3] = {p.x, p.y, p.z};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) { double s = 0; for (int k = 0; k < 3; k++) s += L[i][k] * A[k * 4 + j]; W[i * 4 + j] = (float)s; }
        W[i * 4 + 3] = A[i * 4 + 3];
    }
    for (int j = 0; j < 3; j++) { double s = A[12 + j]; for (int k = 0; k < 3; k++) s += pb[k] * A[k * 4 + j]; W[12 + j] = (float)s; }   // position = A.pos + p x A.rot (row-vector convention)
    W[15] = A[15];
}
// Tcam thread, after the original: the pose into the camera struct. The engine rewrites the matrix at every call; when it did not (our own bytes are still there) the cached aircraft matrix is reused.
void extApply(ExtCam& c, void* self, int idx) {
    Pose p; unsigned ver; bool have; double lp[3];
    { std::lock_guard<std::mutex> l(xe().mu); p = c.pose; ver = c.ver; have = c.have; memcpy(lp, c.lp, sizeof lp); }
    if (!have) return;
    char* b = (char*)self;
    const int loff = c.lpOff.load();
    bool live = c.lpLive.load();
    if (live) {   // outside every mutex (SEH inside rdBytes): the local position the engine composed THIS frame's matrix with, used to recover the aircraft origin
        float f[3] = {0, 0, 0};
        bool ok = rdBytes(b + loff, f, 12);
        for (int j = 0; j < 3; j++) ok = ok && std::isfinite(f[j]) && std::fabs(f[j]) <= 200.f;
        if (ok) for (int j = 0; j < 3; j++) { c.lpNow[j] = f[j]; lp[j] = f[j]; }
        else { c.lpLive = false; live = false; logf("ext: EXT%d live local position write DISABLED: +0x%X holds (%g, %g, %g) (not readable / not finite / beyond 200 m); back to the Lua local position, set_cam moves the background only", idx + 1, loff, f[0], f[1], f[2]); }
    }
    unsigned char cur[EXT_BLOCK];
    if (!rdBytes(b + EXT_BASIS, cur, EXT_BLOCK)) { if (c.bad++ % 400 == 0) logf("strike: EXT%d set_cam NOT applied: the camera struct (this+0x2C0) is not readable", idx + 1); return; }
    const bool ours = c.haveWrote && memcmp(cur, c.wrote, EXT_BLOCK) == 0;
    if (!ours) {
        float m[16];
        memcpy(m, cur, EXT_BLOCK);
        bool id = false, okp = true;
        for (int i = 12; i < 15; i++) okp = okp && std::isfinite(m[i]) && std::fabs(m[i]) < 1e8f;
        if (!okp || !orthonormal<float>(m, m + 4, m + 8, id)) {
            if (c.bad++ % 400 == 0) logf("strike: EXT%d set_cam NOT applied: this+0x2C0 does not hold a rotation + position (basis row0=(%g, %g, %g)); the engine's own pose stays", idx + 1, m[0], m[1], m[2]);
            return;
        }
        for (int j = 0; j < 3; j++) c.eng[j] = m[12 + j];
        for (int j = 0; j < 3; j++) m[12 + j] -= (float)(lp[0] * m[j] + lp[1] * m[4 + j] + lp[2] * m[8 + j]);   // undo the local position to get the aircraft's own origin
        for (int j = 0; j < 3; j++) c.org[j] = m[12 + j];
        memcpy(c.base, m, EXT_BLOCK);
        c.haveBase = true;
    }
    if (c.haveBase && (!ours || ver != c.applied)) {
        float A[16], W[16];
        memcpy(A, c.base, EXT_BLOCK);
        extCompose(p, A, W);
        unsigned char nw[EXT_BLOCK];
        memcpy(nw, W, EXT_BLOCK);
        if (wrBytes(b + EXT_BASIS, nw, EXT_BLOCK)) {
            memcpy(c.wrote, nw, EXT_BLOCK); c.haveWrote = true; c.applied = ver;
            ULONGLONG now = nowMs();
            for (int j = 0; j < 3; j++) c.wpos[j] = W[12 + j];
            if (c.logged == 0 || (ver != c.logged && now - c.logT >= 1000)) {
                c.logged = ver; c.logT = now;
                logf("strike: EXT%d set_cam applied pos=(%.2f, %.2f, %.2f) rot=(%.1f, %.1f, %.1f) fov=%.1f; aircraft matrix row0=(%.3f, %.3f, %.3f) pos=(%.1f, %.1f, %.1f) -> camera world pos=(%.1f, %.1f, %.1f)",
                     idx + 1, p.x, p.y, p.z, p.yaw, p.pitch, p.roll, p.fov, A[0], A[1], A[2], A[12], A[13], A[14], W[12], W[13], W[14]);
            }
        } else if (c.bad++ % 400 == 0) logf("strike: EXT%d set_cam NOT applied: the camera struct is not writable", idx + 1);
    }
    if (live && c.haveBase) {   // the set_cam position into the engine's local position (at most one frame behind)
        const double pp[3] = {p.x, p.y, p.z};
        bool diff = false, inr = true;
        for (int j = 0; j < 3; j++) { diff = diff || std::fabs(pp[j] - c.lpNow[j]) > 1e-4; inr = inr && std::fabs(pp[j]) <= 200.0; }   // beyond 200 m is not written
        if (diff && inr) {
            const float w[3] = {(float)p.x, (float)p.y, (float)p.z};
            if (wrBytes(b + loff, w, 12)) c.lpWrites++;
            else { c.lpLive = false; logf("ext: EXT%d live local position write DISABLED: +0x%X is not writable", idx + 1, loff); }
        } else if (diff && !c.lpFar.exchange(true)) logf("ext: EXT%d set_cam position is beyond 200 m: the local position is not written (the background moves, the own aircraft model stays)", idx + 1);
    }
    if (diag() && c.haveBase) {
        ULONGLONG now = nowMs();
        char offs[16] = "none";
        if (loff >= 0) snprintf(offs, sizeof offs, "+0x%X", loff);
        if (now - c.dgT >= 1000) { c.dgT = now; logf("strike diag: EXT%d local pos=(%.3f, %.3f, %.3f) engine pos=(%.1f, %.1f, %.1f) recovered aircraft origin=(%.1f, %.1f, %.1f) written world pos=(%.1f, %.1f, %.1f); live local pos: off=%s lp_now=(%.3f, %.3f, %.3f) enabled=%d writes=%ld", idx + 1, lp[0], lp[1], lp[2], c.eng[0], c.eng[1], c.eng[2], c.org[0], c.org[1], c.org[2], c.wpos[0], c.wpos[1], c.wpos[2], offs, c.lpNow[0], c.lpNow[1], c.lpNow[2], live ? 1 : 0, c.lpWrites.load()); }
    }
    float f = 0;   // fov: float radians; only written over a value that looks like one
    if (rdBytes(b + EXT_FOV, &f, 4) && std::isfinite(f) && f >= 0.01f && f <= 3.2f) { float v = (float)(p.fov * PI / 180.0); wrBytes(b + EXT_FOV, &v, 4); }
    else if (!c.fovWarned) { c.fovWarned = true; logf("strike: EXT%d fov (this+0x340) holds %g, not a plausible radian value: the fov is not written", idx + 1, f); }
}
// Present thread: evidence only. 3 s after an arm: did the camera render at all; 5 s after the deadline: does it still (N = 0 means the engine stopped it by itself)
void extTick() {
    E& e = xe();
    ULONGLONG now = nowMs();
    for (int i = 0; i < 2; i++) {
        ExtCam& c = e.c[i];
        if (!c.obj.load()) continue;
        ULONGLONG up = c.upAt.load();
        if (up && now >= up && c.upAt.compare_exchange_strong(up, 0)) logf("strike up: EXT%d tcam calls since the arm = %ld (render target mfd%d)", i + 1, c.calls.load() - c.callsAtArm.load(), c.rt.load());
        ULONGLONG dl = extEff(c);
        if (!dl) continue;
        if (dl != c.watchDl) { c.watchDl = dl; c.stage = 0; }
        if (c.stage == 0 && now >= dl + 5000) { c.n0 = c.calls.load(); c.t0 = now; c.stage = 1; }
        else if (c.stage == 1 && now >= c.t0 + 1000) { logf("strike stop: EXT%d tcam/s 5 s after the deadline = %ld", i + 1, (long)((c.calls.load() - c.n0) * 1000 / (long)(now - c.t0))); c.stage = 2; }
    }
}

}  // namespace

bool campr_start(int on, const std::string& dir) {
    S& s = st();
    s.on = false;
    if (!on) { logf("GCPROBE1 cam_probe off"); return true; }
    {
        std::lock_guard<std::mutex> l(s.mu);
        s.cam = Cam(); s.applied = 0; s.dumps = 0; s.prevBase = nullptr;
        for (auto& p : s.rot) p = Patch();
        s.pos = Patch(); s.fov = Patch();
    }
    s.dir = dir;
    s.deadline = 0;   // a probe run starts with the strike camera unarmed
    s.hud = nullptr; s.phase = 0; s.hudDump = 0; s.nextDump = 0; s.strikeDump = false;
    s.nHud = s.nStrike = s.p1n = s.p2n = s.p3n = 0; s.tcamTid = 0;
    memset(s.pfN, 0, sizeof s.pfN); memset(s.pfSum, 0, sizeof s.pfSum); memset(s.pfMax, 0, sizeof s.pfMax); memset(s.pfDone, 0, sizeof s.pfDone);
    LARGE_INTEGER fq;
    s.qLast = 0; s.qFreq = QueryPerformanceFrequency(&fq) ? fq.QuadPart : 0;
    if (s.qFreq <= 0) logf("GCPROBE2 perf: QueryPerformanceFrequency failed, no frame-time lines");
    s.stage = 0; s.thrLogged = false; s.dbWrote = false; s.pH = s.pK = s.lastK = 0;
    s.t0 = s.lastSec = nowMs();
    s.on = true;
    logf("GCPROBE1 cam_probe on: timeline P0 10 s, P1 14..22 s, P2 22..30 s, strike 35 s, done 62 s (vt probe %s)", vt_probe_applied() ? "applied" : "NOT applied: no Tcam call will be seen");
    return true;
}

void campr_register_strike(void* self, int render_target) { st().strike = self; st().strikeRt = render_target; }
void campr_unregister(void* self) {
    void* e = self;
    st().strike.compare_exchange_strong(e, nullptr);
    for (auto& c : xe().c) { void* o = self; c.obj.compare_exchange_strong(o, nullptr); }
}

int campr_role(void* self) {
    S& s = st();
    if (self && self == s.strike.load()) return 1;
    int x = extIndex(self);
    if (x >= 0) return 3 + x;
    return s.on.load() ? 2 : 0;
}

void campr_cam(void* self, bool strike, uint64_t rax) {
    S& s = st();
    if (strike) {
        s.nStrike++;
        if (s.on && s.strikeDump.exchange(false)) doDump(s, "S", false, self, rax);
        return;
    }
    void* h = s.hud;
    if (!h) { void* e = nullptr; h = s.hud.compare_exchange_strong(e, self) ? self : e; }
    if (self != h) return;
    s.nHud++;
    unsigned long z = 0;
    s.tcamTid.compare_exchange_strong(z, (unsigned long)GetCurrentThreadId());
    std::lock_guard<std::mutex> l(s.mu);
    ULONGLONG now = nowMs();
    if (s.hudDump > 0 && now >= s.nextDump) {
        char tag[8];
        snprintf(tag, sizeof tag, "%d", ++s.dumps);
        doDump(s, tag, true, self, rax);
        s.hudDump--;
        s.nextDump = now + 500;
    }
    applyPhases(s);
}

bool campr_swallow(void* self, const char* event) {
    S& s = st();
    int xi = extIndex(self);
    if (xi >= 0) {   // external camera: gun_cam_start only while a release (record switch on) or strike_view wants it rendering
        if (strcmp(event, "gun_cam_start") != 0 || nowMs() < extEff(xe().c[xi])) return false;
        if (xe().swallowed.fetch_add(1) < 5) logf("vt: external camera EXT%d this=%p: gun_cam_start held back (not armed)", xi + 1, self);
        return true;
    }
    if (!self || self != s.strike.load()) return false;
    if (strcmp(event, "gun_cam_start") != 0 || armedNow()) return false;
    if (s.swallowed.fetch_add(1) < 5) logf("vt: strike camera this=%p: gun_cam_start held back (not armed)", self);
    return true;
}

namespace {
// release: arm every registered external camera whose record switch is on (the later deadline wins); true = at least one
bool extArm(ULONGLONG d) {
    E& e = xe();
    ULONGLONG now = nowMs();
    bool any = false;
    for (int i = 0; i < 2 && i < e.n; i++) {
        ExtCam& c = e.c[i];
        if (!c.obj.load()) continue;
        if (!c.rec.load()) { logf("strike arm: EXT%d skipped, record switch off (ext%d_rec = 0): no file, not started for recording", i + 1, i + 1); continue; }
        if (now >= extEff(c)) c.callsAtArm = c.calls.load();   // not rendering right now: a picture counts only after a fresh Tcam call (the RT still holds the previous arm's last frame)
        ULONGLONG o = c.recDl.load();
        while (d > o && !c.recDl.compare_exchange_weak(o, d)) {}
        c.upAt = now + 3000;
        any = true;
    }
    return any;
}
}  // namespace

bool campr_arm(double seconds) {
    S& s = st();
    void* k = s.strike;
    const bool x = extRegistered();
    if (!k && !x) return false;
    if (!(seconds > 0)) return false;
    if (seconds > 3600) seconds = 3600;
    ULONGLONG d = nowMs() + (ULONGLONG)(seconds * 1000), o = s.deadline.load();
    while (d > o && !s.deadline.compare_exchange_weak(o, d)) {}   // the later deadline wins
    const bool xa = x && extArm(d);
    if (!k && !xa) return false;   // every external camera has its record switch off: nothing to start (extArm logged each skip)
    std::string err;
    bool ok = raise_event("gun_cam_start", err);
    if (k) logf("vt: strike camera this=%p armed %.1f s (deadline in %.1f s), gun_cam_start %s", k, seconds, (double)(s.deadline.load() - nowMs()) / 1000.0, ok ? "raised" : ("NOT raised: " + err).c_str());
    if (xa) logf("strike arm: external cameras armed %.1f s for recording, gun_cam_start %s", seconds, ok ? "raised" : ("NOT raised: " + err).c_str());
    return ok;
}

void campr_tick() {
    S& s = st();
    if (s.on) { perfTick(s, nowMs()); timeline(s); }
    if (xe().n.load() > 0) extTick();
    preview_tick();
}

void campr_set_clock(unsigned long long ms) { st().fake = ms; }

// ---- external cameras: public side ----
void campr_ext_configure(int n) {
    E& e = xe();
    n = n < 0 ? 0 : (n > 2 ? 2 : n);
    e.n = n;
    {
        std::lock_guard<std::mutex> l(e.mu);
        for (auto& c : e.c) { c.have = false; c.ver = 0; c.applied = 0; c.logged = 0; c.haveBase = c.haveWrote = false; c.rec = true; c.recDl = 0; c.upAt = 0; c.calls = c.callsAtArm = 0; c.watchDl = 0; c.stage = 0; c.fovWarned = false; c.scanned = false; c.dgT = 0; c.lpLive = false; c.lpOff = -1; c.lpWrites = 0; c.lpFar = false;
                          c.scanAt = c.lpKnown.load() >= 0 ? 2 : 90; }   // calls was just zeroed: the scan point is relative to THAT
    }
    e.viewDl = 0; e.swallowed = 0; e.wlog = 0;
    if (n > 0) logf("strike: external cameras configured: strike_on=%d (EXT1 mfd9%s)", n, n > 1 ? ", EXT2 mfd10" : "");
}

void campr_register_ext(void* self, int idx, int render_target, const double* local) {
    if (idx < 0 || idx > 1) return;
    ExtCam& c = xe().c[idx];
    c.rt = render_target;
    {
        std::lock_guard<std::mutex> l(xe().mu);
        for (int j = 0; j < 3; j++) c.lp[j] = local && std::isfinite(local[j]) ? local[j] : 0.0;
        c.haveBase = c.haveWrote = false;   // a re-registered object: the cached aircraft matrix belongs to the old local position
    }
    c.lpLive = false; c.lpOff = -1; c.lpWrites = 0; c.lpFar = false;
    c.scanned = false; c.scanAt = c.calls.load() + (c.lpKnown.load() >= 0 ? 2 : 90);   // a remembered offset needs no waiting for the engine to settle the Lua value
    c.obj = self;
    logf("strike: EXT%d local pose position (indicator Lua camera.pos, gc_local_x / y / z) = (%.3f, %.3f, %.3f)%s", idx + 1, c.lp[0], c.lp[1], c.lp[2], local ? "" : " (not given by the Lua: assumed 0)");
}

// once per camera, 90 Tcam calls after the registration: where in the indicator object does the Lua local position live? Float / double triples equal to it, listed in one line.
// EXACTLY one hit and it is a float triple = the live local position write (extApply) is enabled at that offset; anything else = it stays off (set_cam moves the matrix only), one line says why.
static void extScan(ExtCam& c, void* self, int idx) {
    // an offset confirmed earlier in this process (same class, same layout): a re-registered object holds either the new Lua value or, when the memory is reused, what we wrote last, so the Lua-value match is NOT required again
    const int known = c.lpKnown.load();
    if (known >= 0) {
        float f[3] = {0, 0, 0};
        bool ok = rdBytes((char*)self + known, f, 12);
        for (int j = 0; j < 3; j++) ok = ok && std::isfinite(f[j]) && std::fabs(f[j]) <= 200.f;
        if (ok) { c.lpOff = known; c.lpLive = true; logf("ext: EXT%d live local position write ENABLED at +0x%X (remembered from an earlier load in this DCS process; the object holds (%.3f, %.3f, %.3f), no value match needed)", idx + 1, known, f[0], f[1], f[2]); return; }
        logf("ext: EXT%d remembered local position offset +0x%X is not usable (not readable / not finite / beyond 200 m): scanning for the Lua value instead", idx + 1, known);
    }
    double lp[3];
    { std::lock_guard<std::mutex> l(xe().mu); memcpy(lp, c.lp, sizeof lp); }
    if (lp[0] == 0 && lp[1] == 0 && lp[2] == 0) { logf("ext: EXT%d local pos scan skipped: the local position is (0, 0, 0), every zero would match; live local position write stays off", idx + 1); return; }
    const size_t LO = 0x10, HI = 0x800;
    static thread_local unsigned char buf[HI];
    if (!rdBytes((char*)self + LO, buf, HI - LO)) { logf("ext: EXT%d local pos scan: this+0x10..0x800 is not readable; live local position write stays off", idx + 1); return; }
    char b[480];
    int k = snprintf(b, sizeof b, "ext: EXT%d local pos (%.3f, %.3f, %.3f) found at", idx + 1, lp[0], lp[1], lp[2]), hits = 0, fhits = 0, foff = -1;
    for (size_t o = 0; o + 24 <= HI - LO && k < (int)sizeof b - 50; o += 4) {
        float f[3]; double d[3];
        memcpy(f, buf + o, 12); memcpy(d, buf + o, 24);
        bool isf = true, isd = true;
        for (int j = 0; j < 3; j++) { isf = isf && std::fabs((double)f[j] - lp[j]) <= 2e-4; isd = isd && std::fabs(d[j] - lp[j]) <= 2e-4; }
        if (isf) { k += snprintf(b + k, sizeof b - k, " +0x%zX(float x3)", LO + o); hits++; fhits++; foff = (int)(LO + o); }
        if (isd) { k += snprintf(b + k, sizeof b - k, " +0x%zX(double x3)", LO + o); hits++; }
    }
    if (!hits) snprintf(b + k, sizeof b - k, " nothing (no float / double triple in this+0x10..0x800 matches)");
    logf("%s", b);
    if (hits == 1 && fhits == 1) { c.lpOff = foff; c.lpKnown = foff; c.lpLive = true; logf("ext: EXT%d live local position write ENABLED at +0x%X (the set_cam position is written there every frame)", idx + 1, foff); }
    else logf("ext: EXT%d live local position write stays OFF: %d hit(s) (%d float), exactly one float triple is needed; set_cam moves the matrix only", idx + 1, hits, fhits);
}

void campr_ext_forget() { for (auto& c : xe().c) c.lpKnown = -1; }

bool campr_ext_write(int n, int off, int kind, double x, double y, double z) {
    if (n < 1 || n > 2 || n > xe().n.load() || (kind != 0 && kind != 1) || off < 0x10 || off > 0x7E8 || (off & 3)) return false;
    for (double v : {x, y, z}) if (!std::isfinite(v)) return false;
    void* o = xe().c[n - 1].obj.load();
    if (!o) return false;
    unsigned char buf[24];
    size_t len = 12;
    if (kind == 0) { float f[3] = {(float)x, (float)y, (float)z}; memcpy(buf, f, 12); }
    else { double d[3] = {x, y, z}; memcpy(buf, d, 24); len = 24; }
    bool ok = wrBytes((char*)o + off, buf, len);
    logf("ext: EXT%d wrote %s x3 at +0x%X = (%g, %g, %g): %s", n, kind ? "double" : "float", off, x, y, z, ok ? "done" : "FAILED (not writable)");
    return ok;
}

static int roleIdx(const char* role) { return role && role[0] == 'E' && role[1] == 'X' && role[2] == 'T' && (role[3] == '1' || role[3] == '2') && !role[4] ? role[3] - '1' : -1; }

bool campr_set_cam(const char* role, double x, double y, double z, double yaw, double pitch, double roll, double fov) {
    E& e = xe();
    int i = roleIdx(role);
    if (i < 0 || i >= e.n.load()) return false;
    for (double v : {x, y, z, yaw, pitch, roll, fov}) if (!std::isfinite(v)) return false;
    Pose p{x, y, z, yaw, pitch, roll, fov < 10 ? 10 : (fov > 140 ? 140 : fov)};
    std::lock_guard<std::mutex> l(e.mu);
    e.c[i].pose = p; e.c[i].have = true; e.c[i].ver++;
    return true;
}

bool campr_set_cam_rec(const char* role, bool on) {
    E& e = xe();
    int i = roleIdx(role);
    if (i < 0 || i >= e.n.load()) return false;
    e.c[i].rec = on;
    return true;
}

bool campr_view(double seconds) {
    E& e = xe();
    if (!(seconds > 0) || !extRegistered()) return false;
    if (seconds > 3600) seconds = 3600;
    ULONGLONG now = nowMs(), d = now + (ULONGLONG)(seconds * 1000), o = e.viewDl.load();
    for (int i = 0; i < 2 && i < e.n; i++) if (e.c[i].obj.load() && now >= extEff(e.c[i])) e.c[i].callsAtArm = e.c[i].calls.load();
    while (d > o && !e.viewDl.compare_exchange_weak(o, d)) {}
    std::string err;
    bool ok = raise_event("gun_cam_start", err);
    if (e.lastViewLog == 0 || now - e.lastViewLog >= 5000) { e.lastViewLog = now; logf("strike view: external cameras render %.1f s without recording, gun_cam_start %s (logged at most every 5 s)", seconds, ok ? "raised" : ("NOT raised: " + err).c_str()); }
    return ok;
}

void campr_ext_cam(void* self, int idx, uint64_t) {
    if (idx < 0 || idx > 1) return;
    ExtCam& c = xe().c[idx];
    long nc = ++c.calls;
    extApply(c, self, idx);
    if (nc >= c.scanAt.load() && !c.scanned.exchange(true)) extScan(c, self, idx);
}

void campr_after_event(void* self, const char* event) {
    int i = extIndex(self);
    if (i < 0 || strcmp(event, "gun_cam_start") != 0) return;
    E& e = xe();
    ULONGLONG now = nowMs(), dl = extEff(e.c[i]);
    double rem = dl > now ? (double)(dl - now) / 1000.0 : 0.1, was = -1;
    if (rem < 0.1) rem = 0.1;
    rdBytes((char*)self + OFF_WINDOW_LEN, &was, 8);
    bool ok = wrBytes((char*)self + OFF_WINDOW_LEN, &rem, 8);   // AFTER the original: the start event itself sets the window to 10 s; a finite value lets the engine stop the camera at the deadline
    if (e.wlog.fetch_add(1) < 6) logf("strike: EXT%d window length (+0x6b0) after gun_cam_start was %g s, %s %.1f s (the engine ends the window itself at the deadline)", i + 1, was, ok ? "written" : "write FAILED:", rem);
}

bool campr_ext_frame_ok(int idx) {
    if (idx < 0 || idx > 1) return false;
    ExtCam& c = xe().c[idx];
    return c.obj.load() && nowMs() < c.recDl.load() && c.calls.load() > c.callsAtArm.load() && status().rec;
}


// ---- cockpit GoPro cells: camera pose override inside the viewport camera call (detour in guncam_inject.cpp, called after the original) ----
// The cells' own displacement / angles are 0 in the layout, so the engine's output for a cell is the pilot's eye looking along the nose; the override rotates / moves it relative to that.
// Output buffer = 4 rows of 4 doubles: rows 0 / 1 / 2 = forward / up / right axes, row 3 = position; the fov (degrees in the pose) goes to the horizontal fov, the vertical one follows from the aspect.
namespace {
struct GP {
    std::mutex mu;
    std::atomic<int> mode{-1};                  // -1 = nothing ever asked (same as 0), 0 = off, 1 = cell n has the fov marker 1.00 + 0.01 n rad, 2 = cell n = n-th lowest smViewport address
    std::atomic<bool> dead{false};
    std::atomic<int> pickMode{2};               // `gpsite`: a cell call from a call site that never serves the main view is the engine's mouse pick, not a render: 0 = override it like any cell call, 1 = leave the engine's output, 2 = hand it the main view's latest camera (default)
    Pose pose[3]; bool have[3] = {false, false, false};
    std::atomic<int> cells{0};                  // GP1.. with a pose, no gap (kept in step with have[] under mu; read without the lock by gphide on the render thread)
    double mainM[16]; float mainH = 0.f, mainV = 0.f; bool haveMain = false;   // the latest main-view engine output: what a pick call gets in pickMode 2
    unsigned pick = 0;                          // pick-site cell calls in the diagnostics window
    const void* logged[16]; int nlogged = 0;    // every smViewport seen (diagnostic dump once each)
    const void* ptrs[8]; int nptrs = 0;         // mode 2: the flagged viewports seen, sorted by address
    unsigned cnt[3] = {0, 0, 0}, unk = 0, nopose = 0, bad = 0;
    ULONGLONG t0 = 0;
    // diagnostics: who calls (return address), and every change of what the engine hands us for a (slot, call site) pair; slot 0 = main / unknown, 1..3 = cell
    struct Site { const void* ra; char nm[40]; unsigned n[4]; ULONGLONG mainAt; };   // mainAt: tick of the last time this call site served the main view (0 = never); a site that did so within the last 2 s is a render site, any other site calling for a cell is the mouse pick
    bool siteFull = false;                      // the 8-entry call-site table overflowed (logged once)
    // `gpoff` (live cell disable): bit k-1 of offMask = GoPro cell k is excluded by an engine flag
    std::atomic<int> offMask{0};
    std::atomic<int> offMode{0};                // gpoff experiment, live: 0 = set 0x200, 1 = clear 0x100 instead, 2 = 0x200 + the main view's camera at every call site, 3 = clear 0x100 + that camera
    unsigned offCopy = 0;                       // calls in the log window that were handed the main view's camera (modes 2 / 3)
    std::atomic<bool> offWork{false};           // hookVcc gate: a mask is set, a bit of ours is still on a viewport, or the log tail after a change is running
    struct OffCell { const void* vp = nullptr; ULONGLONG seen = 0; bool set = false, clr = false; unsigned wr = 0, rew = 0, calls = 0, fl = 0; } off[3];   // vp = the viewport this cell was last identified at; set / clr = the engine bits we set / cleared; fl = flags at the last call; wr / rew cumulative since the last mask change, calls per log window
    ULONGLONG offLogAt = 0, offLogUntil = 0, briefT = 0; GhBrief brief = {};
    struct Sig { bool have; float h, v, vp[6]; };
    struct Chg { int slot, site; float h0, v0, h1, v1; int off; };
    Site site[8] = {}; int nsite = 0;
    Sig sig[4][8] = {};
    Chg chg[6] = {}; int nchg = 0; unsigned chgMore = 0;
};
GP& gp() { static GP* x = new GP; return *x; }

// pure: the pose p (offset in the output's own axes, then rotated) on one engine output M; the fov (degrees in p.fov) onto *hfov / *vfov. false = M is not a rotation + position (nothing written)
// asp = width / height: when valid the vertical fov comes from it and not from the engine's incoming vfov, so a polluted incoming value cannot leak into the cell
bool gpCompose(const Pose& p, double* M, float* hfov, float* vfov, bool setFov, double asp = 0.0) {
    double A[16];
    memcpy(A, M, sizeof A);                      // every read of engine memory happens first, every write last: a fault in between leaves the engine's output as it was
    const float h = setFov && hfov ? *hfov : 0.f;
    const double v = setFov && hfov && vfov ? (double)*vfov : 0.0;
    bool id;
    for (int i : {12, 13, 14}) if (!std::isfinite(A[i]) || std::fabs(A[i]) > 1e9) return false;
    if (!orthonormal<double>(A, A + 4, A + 8, id)) return false;
    double L[3][3], N[3][3], q[3];
    extAxes(p, L);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) N[i][j] = L[i][0] * A[j] + L[i][1] * A[4 + j] + L[i][2] * A[8 + j];
    for (int j = 0; j < 3; j++) q[j] = A[12 + j] + p.x * A[j] + p.y * A[4 + j] + p.z * A[8 + j];
    const float hn = (float)(p.fov * PI / 180.0);
    float vn = 0.f;
    bool setV = false;
    if (setFov && hfov && vfov && std::isfinite(asp) && asp > 0.2 && asp < 10.0) {
        vn = (float)(2 * std::atan(std::tan((double)hn / 2.0) / asp));
        setV = true;
    } else if (setFov && hfov && vfov && std::isfinite(h) && h > 0.01f && h < 3.1f && std::isfinite(v) && v > 0.01 && v < 3.1) {   // keep the engine's own aspect
        vn = (float)(2 * std::atan(std::tan(v / 2) * std::tan((double)hn / 2.0) / std::tan((double)h / 2.0)));
        setV = true;
    }
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) M[i * 4 + j] = N[i][j];
    for (int j = 0; j < 3; j++) M[12 + j] = q[j];
    if (setV) *vfov = vn;
    if (setFov && hfov) *hfov = hn;
    return true;
}

// 0 = no cell, 1..3; mode 1 reads the marker, mode 2 the address rank of vp among the flagged viewports seen so far (caller holds g.mu)
int gpCell(GP& g, int mode, const void* vp, float h, unsigned flags) {
    if (mode == 1) {
        if (!(flags & 2)) return 0;   // the marker is only the cell's own fov when the viewport has useAbsoluteFOV
        for (int n = 1; n <= 3; n++) if (std::fabs((double)h - (1.0 + 0.01 * n)) <= 0.002) return n;
        return 0;
    }
    int k = 0;
    while (k < g.nptrs && g.ptrs[k] < vp) k++;
    if (k == g.nptrs || g.ptrs[k] != vp) {
        // at most 8 pointers are remembered (a rebuilt viewport leaves its old address in the list and shifts the ranks): gopro_enable(2) again forgets them
        if (g.nptrs >= 8) return 0;
        for (int i = g.nptrs; i > k; i--) g.ptrs[i] = g.ptrs[i - 1];
        g.ptrs[k] = vp; g.nptrs++;
    }
    return k + 1 <= 3 ? k + 1 : 0;
}

// SEH leaf (no C++ objects, no locks): the viewport flags word. Writes (w | on) & ~off only when the word holds every bit of `need`; false = no write (fault / not like a cell's word)
bool gpFlagsRw(const void* vp, unsigned on, unsigned off, unsigned need) {
    __try {
        volatile unsigned* p = (volatile unsigned*)((const char*)vp + 0x44);
        const unsigned w = *p;
        if ((w & need) != need) return false;
        *p = (w | on) & ~off;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// the gpoff evidence text (caller holds g.mu): gphide state + Presents / s + composite draws matched per s (main/GP1/GP2/GP3) + deviations, deltas since the previous call
void gpBrief(GP& g, ULONGLONG now, char* b, size_t n) {
    static const char* const NM[6] = {"idle", "installing", "learning", "locked", "back-off", "failed"};
    GhBrief o = {};
    gopro_hide_brief(&o);
    const GhBrief& p = g.brief;
    const double s = g.briefT && now > g.briefT ? (double)(now - g.briefT) / 1000.0 : 0.0;
    char rate[48];
    if (s > 0.0 && o.frames >= p.frames) snprintf(rate, sizeof rate, "Presents/s=%.1f", (o.frames - p.frames) / s); else snprintf(rate, sizeof rate, "Presents=%u (first sample)", o.frames);
    auto d = [](unsigned a, unsigned c) { return a >= c ? a - c : a; };   // the gphide counters restart at every lock
    snprintf(b, n, "gphide state=%d(%s) hiding=%d %s composite draws/s main/GP1/GP2/GP3=%.0f/%.0f/%.0f/%.0f deviations +%u (total %u)", o.state, o.state >= 0 && o.state < 6 ? NM[o.state] : "?", o.hiding ? 1 : 0, rate,
             s > 0 ? d(o.matched[0], p.matched[0]) / s : 0.0, s > 0 ? d(o.matched[1], p.matched[1]) / s : 0.0, s > 0 ? d(o.matched[2], p.matched[2]) / s : 0.0, s > 0 ? d(o.matched[3], p.matched[3]) / s : 0.0, d(o.deviations, p.deviations), o.deviations);
    g.brief = o; g.briefT = now;
}
}  // namespace

bool gopro_active() { GP& g = gp(); return g.mode.load(std::memory_order_relaxed) > 0 && !g.dead.load(std::memory_order_relaxed); }
int gopro_cells() { return gp().cells.load(std::memory_order_relaxed); }   // the cells the hook gave a pose, counted from GP1 without a gap
void gopro_fault() { if (!gp().dead.exchange(true)) logf("gopro: exception inside the ViewportCalcCamera pose override: GoPro pose override disabled for this session (view rules unaffected)"); }

bool gopro_site(int mode) {
    if (mode < 0 || mode > 2) return false;
    gp().pickMode = mode;
    logf("gopro: pick-site rule %d (0 = override every cell call, 1 = leave the engine's output at a site that never serves the main view, 2 = give that site the main view's camera)", mode);
    return true;
}

bool gopro_off_work() { GP& g = gp(); return g.offWork.load(std::memory_order_relaxed) && !g.dead.load(std::memory_order_relaxed); }

// `gpoff` / `gpoffmode`: the (mask, mode) pair is stored and every bit of ours the new pair no longer wants is undone right here, so the undo does not depend on the engine still calling us for a disabled cell.
// Touches nothing of the pose override, so gphide's "cells in force" (gopro_active) is not affected; gphide itself is told the pair (gopro_hide_off).
static bool offChange(int mask, int mode) {
    GP& g = gp();
    std::string err;
    const bool detourOk = !mask || viewport_detour(err, nullptr);
    if (!detourOk) logf("gopro: gpoff %d: the ViewportCalcCamera detour is not installed (%s): nothing can be written; gphide is told mask 0 (a mask it cannot write would leave the cells on the screen with the filter idle)", mask, err.c_str());
    char b[300];
    int old, oldMode, rest = 0, restFail = 0, restStale = 0;
    const ULONGLONG now = GetTickCount64();
    {
        std::lock_guard<std::mutex> l(g.mu);
        old = g.offMask.exchange(mask);
        oldMode = g.offMode.exchange(mode);
        for (int k = 0; k < 3; k++) {
            GP::OffCell& c = g.off[k];
            const bool want = (mask >> k) & 1, w2 = want && (mode == 0 || mode == 2), w1 = want && (mode == 1 || mode == 3);
            const bool fresh = c.seen && now - c.seen <= 1000;   // the pointer was identified by a real call within the last second (a pointer from an earlier mission may be freed memory)
            if (c.set && !w2) {
                if (fresh) { if (c.vp && gpFlagsRw(c.vp, 0, 0x200, 0x10 | 0x200)) rest++; else restFail++; c.set = false; }   // sanity: the word must still show a cell and our bit
                else restStale++;   // stale: no write; the next real call of this cell clears our bit (gopro_apply: !want && set) or, for a new pointer, resets the bookkeeping; counted in the summary line below (no logf under g.mu)
            }
            if (c.clr && !w1) {
                if (fresh) { if (c.vp && gpFlagsRw(c.vp, 0x100, 0, 0x10)) rest++; else restFail++; c.clr = false; }   // sanity: still a cell
                else restStale++;
            }
            c.wr = c.rew = c.calls = 0;
        }
        g.offCopy = 0;
        g.offLogAt = now; g.offLogUntil = now + 5000;
        g.offWork = true;   // the log tail runs even when the mask went back to 0 (gopro_apply drops the gate again afterwards)
        gpBrief(g, now, b, sizeof b);
    }
    logf("gopro: gpoff mask %d -> %d (mode %d -> %d: 0 = set flag 0x200, 1 = clear flag 0x100, 2 = 0x200 + main-view camera, 3 = clear 0x100 + main-view camera; bit k-1 = GoPro cell k, smViewport +0x44): restored through the stored pointer %d, restore refused / failed %d, left to the next call (stale pointer) %d | %s", old, mask, oldMode, mode, rest, restFail, restStale, b);
    gopro_hide_off(detourOk ? mask : 0, mode);   // gphide learns again at once (or goes idle when every cell is excluded)
    if (mask && !(mask == 7 && (mode == 0 || mode == 2)) && gopro_hide_state() != 3) logf("gopro: WARNING gpoff %d while gphide is not locked (state %d): a cell that stops being redirected shows on the screen over the main view", mask, gopro_hide_state());
    return true;
}

bool gopro_off(int mask) { return mask >= 0 && mask <= 7 && offChange(mask, gp().offMode.load()); }
bool gopro_off_mode(int mode) { return mode >= 0 && mode <= 3 && offChange(gp().offMask.load(), mode); }

bool gopro_enable(int mode) {
    if (mode < 0 || mode > 2) return false;
    GP& g = gp();
    { std::lock_guard<std::mutex> l(g.mu); g.nptrs = 0; g.t0 = 0; }
    g.mode = mode;
    logf("gopro: pose override mode %d (0 off, 1 fov marker, 2 pointer order)", mode);
    return true;
}

bool gopro_set(int n, double x, double y, double z, double yaw, double pitch, double roll, double fov, const char* module) {
    if (n < 1 || n > 3) return false;
    for (double v : {x, y, z, yaw, pitch, roll, fov}) if (!std::isfinite(v)) return false;
    x = std::fmax(-100, std::fmin(100, x)); y = std::fmax(-100, std::fmin(100, y)); z = std::fmax(-100, std::fmin(100, z));   // this dll is the trust boundary: a position more than 100 m from the eye is a bug upstream
    GP& g = gp();
    std::string err;
    bool installed = viewport_detour(err, module);   // idempotent: the view rules share the same detour
    if (!installed) logf("gopro: set_gopro(%d) stored but the detour is not installed: %s", n, err.c_str());
    {
        std::lock_guard<std::mutex> l(g.mu);
        g.pose[n - 1] = Pose{x, y, z, yaw, pitch, roll, fov < 10 ? 10 : (fov > 140 ? 140 : fov)};
        g.have[n - 1] = true;
        { int c = 0; while (c < 3 && g.have[c]) c++; g.cells.store(c, std::memory_order_relaxed); }
    }
    int m = -1;
    if (g.mode.compare_exchange_strong(m, 1)) logf("gopro: first set_gopro: pose override mode 1 (fov marker)");
    return installed;
}

// after the original: identify the cell, log, write the pose. May fault (vp / hfov / out / vfov are the engine's pointers): the caller's SEH guard turns that into gopro_fault().
void gopro_apply(const void* vp, void* hfov_, void* out, void* vfov_, const void* ra) {
    GP& g = gp();
    const int mode = g.mode.load();
    const bool offWork = g.offWork.load();   // gpoff: the call is also wanted with the pose override off
    if ((mode <= 0 && !offWork) || !vp || !hfov_ || !out) return;
    float* hfov = (float*)hfov_;
    float* vfov = (float*)vfov_;
    const unsigned flags = *(const unsigned*)((const char*)vp + 0x44);
    double* M = (double*)out;
    const float h0 = *hfov;   // the engine's pointer is read here, before the lock: a fault inside the lock would leave the mutex locked forever (SEH does not run destructors under /EHsc)
    const float v0 = vfov ? *vfov : 0.f;
    float vpf[6];
    double om[16];
    memcpy(om, M, sizeof om);   // the engine's output, also read before the lock (the main view's copy for the pick sites)
    memcpy(vpf, (const char*)vp + 0x10, sizeof vpf);   // the viewport's fov, aspect, angles and shift: also read before the lock
    const double asp = vpf[1];
    Pose p;
    int n = 0, fresh = 0, emit = 0, newSite = -1;
    unsigned c[3] = {0, 0, 0}, unk = 0, nopose = 0, bad = 0;
    ULONGLONG ms = 0, now = GetTickCount64();
    GP::Site ds[8] = {}; int dns = 0;      // the window's diagnostics, copied under the lock, printed outside it
    GP::Chg dc[6] = {}; int dnc = 0; unsigned dmore = 0;
    bool useMain = false; double mm[16]; float mh = 0.f, mv = 0.f;   // pick call: the main view's camera to write (copied under the lock)
    unsigned pickN = 0;
    bool siteFullLog = false, offEmit = false, copyMain = false;   // copyMain: gpoff modes 2 / 3, a masked cell gets the main view's camera at any call site
    char offLine[760] = "";
    {
        std::lock_guard<std::mutex> l(g.mu);
        bool seen = false;
        for (int i = 0; i < g.nlogged; i++) if (g.logged[i] == vp) { seen = true; break; }
        if (!seen && g.nlogged < 16) { g.logged[g.nlogged++] = vp; fresh = 1; }
        int cell = 0;
        if (flags & 0x10) {
            cell = gpCell(g, mode > 0 ? mode : 1, vp, h0, flags);   // pose override off (gpoff only): the cells are still told apart by their fov marker
            n = cell;
            if (mode <= 0) n = 0;
            else if (n == 0) g.unk++;
            else if (!g.have[n - 1]) { g.nopose++; n = 0; }
            else p = g.pose[n - 1];
        }
        if (offWork) {   // gpoff: set / clear the engine bits of the identified cell (never of any other viewport: gpFlagsRw also insists on the cell flag)
            if (cell > 0) {
                GP::OffCell& oc = g.off[cell - 1];
                const int om = g.offMode.load();
                const bool want = (g.offMask.load() >> (cell - 1)) & 1, w2 = want && (om == 0 || om == 2), w1 = want && (om == 1 || om == 3);
                if (oc.vp != vp) { oc.vp = vp; if (!(flags & 0x200)) oc.set = false; if (flags & 0x100) oc.clr = false; }   // a rebuilt viewport: the old address is not ours any more; but a copied viewport carries our bits along (still ours: the unmask must undo them)
                oc.seen = now;
                oc.calls++;
                oc.fl = flags;
                if (w2 && !(flags & 0x200)) { if (gpFlagsRw(vp, 0x200, 0, 0x10)) { if (oc.set) oc.rew++; oc.set = true; oc.wr++; } }   // rew: the engine cleared the bit we had set
                else if (!w2 && oc.set) { if (flags & 0x200) gpFlagsRw(vp, 0, 0x200, 0x10 | 0x200); oc.set = false; oc.wr++; }
                if (w1 && (flags & 0x100)) { if (gpFlagsRw(vp, 0, 0x100, 0x10)) { if (oc.clr) oc.rew++; oc.clr = true; oc.wr++; } }   // a cell that never had 0x100 owns nothing
                else if (!w1 && oc.clr) { if (!(flags & 0x100)) gpFlagsRw(vp, 0x100, 0, 0x10); oc.clr = false; oc.wr++; }
                copyMain = want && (om == 2 || om == 3);
            }
            const bool anySet = g.off[0].set || g.off[1].set || g.off[2].set || g.off[0].clr || g.off[1].clr || g.off[2].clr;
            if (g.offMask.load() == 0 && !anySet && now >= g.offLogUntil) g.offWork = false;   // nothing left to do: back to the old path
            else if ((g.offMask.load() != 0 || now < g.offLogUntil) && now - g.offLogAt >= 1000) {
                char br[300], fl[3][12];
                gpBrief(g, now, br, sizeof br);
                for (int k = 0; k < 3; k++) { if (!((g.offMask.load() >> k) & 1)) snprintf(fl[k], sizeof fl[k], "-"); else if (!g.off[k].seen) snprintf(fl[k], sizeof fl[k], "none"); else snprintf(fl[k], sizeof fl[k], "0x%X", g.off[k].fl); }
                snprintf(offLine, sizeof offLine, "gopro: gpoff mask=%d mode=%d last %llu ms: flag writes=%u engine rewrote=%u ours set=%d%d%d cleared100=%d%d%d engine flags before our write c1=%s c2=%s c3=%s main-view camera copies=%u calls c1=%u c2=%u c3=%u | %s", g.offMask.load(), g.offMode.load(), now - g.offLogAt,
                         g.off[0].wr + g.off[1].wr + g.off[2].wr, g.off[0].rew + g.off[1].rew + g.off[2].rew, g.off[0].set, g.off[1].set, g.off[2].set, g.off[0].clr, g.off[1].clr, g.off[2].clr, fl[0], fl[1], fl[2], g.offCopy, g.off[0].calls, g.off[1].calls, g.off[2].calls, br);
                for (auto& c : g.off) c.calls = 0;
                g.offCopy = 0;
                g.offLogAt = now; offEmit = true;
            }
        }
        int si = -1;
        for (int i = 0; i < g.nsite; i++) if (g.site[i].ra == ra) { si = i; break; }
        if (si < 0 && g.nsite < 8) { si = g.nsite++; g.site[si].ra = ra; g.site[si].nm[0] = 0; newSite = si; }
        if (si < 0 && !g.siteFull) { g.siteFull = true; siteFullLog = true; }
        if (si >= 0) {
            if (!(flags & 0x10)) {
                g.site[si].mainAt = now;
                bool fin = std::isfinite(h0) && h0 > 0.01f && h0 < 3.2f && std::isfinite(v0) && v0 > 0.01f && v0 < 3.2f;
                for (int i : {12, 13, 14}) fin = fin && std::isfinite(om[i]) && std::fabs(om[i]) < 1e9;
                if (fin) { memcpy(g.mainM, om, sizeof om); g.mainH = h0; g.mainV = v0; g.haveMain = true; }
            } else if (mode > 0 && (long long)(now - g.site[si].mainAt) > 2000 && g.pickMode.load() > 0) {   // a flagged viewport from a site that has not served the main view for 2 s (or never) is the mouse pick: no pose override on the mouse ray. (now - mainAt is read signed: another thread may have stamped a later tick)
                g.pick++; n = 0;   // no pose override on the mouse ray
                if (g.pickMode.load() == 2 && g.haveMain) { memcpy(mm, g.mainM, sizeof mm); mh = g.mainH; mv = g.mainV; useMain = true; }
            }
            g.site[si].n[cell]++;
            GP::Sig& sg = g.sig[cell][si];
            bool chd = sg.have && (!(std::fabs(h0 - sg.h) <= 1e-5f) || !(std::fabs(v0 - sg.v) <= 1e-5f));
            int off = -1;
            for (int i = 0; sg.have && i < 6; i++) if (!(std::fabs(vpf[i] - sg.vp[i]) <= 1e-5f)) { chd = true; off = 0x10 + 4 * i; break; }
            if (chd) { if (g.nchg < 6) g.chg[g.nchg++] = GP::Chg{cell, si, sg.h, sg.v, h0, v0, off}; else g.chgMore++; }
            sg.have = true; sg.h = h0; sg.v = v0; memcpy(sg.vp, vpf, sizeof vpf);
        }
        if (copyMain && g.haveMain) { memcpy(mm, g.mainM, sizeof mm); mh = g.mainH; mv = g.mainV; useMain = true; n = 0; g.offCopy++; }   // gpoff modes 2 / 3: a masked cell's camera is the main view's at EVERY call site (the pose override is skipped)
        if (g.t0 == 0) g.t0 = now;
    }
    if (fresh) {   // outside the lock: first sight of this viewport, dump its first bytes
        unsigned char b[0x68];
        memcpy(b, vp, sizeof b);
        char hx[0x68 * 3 + 1];
        for (int i = 0; i < 0x68; i++) snprintf(hx + i * 3, 4, "%02X ", b[i]);
        logf("gopro: new smViewport %p flags=0x%X hfov=%.5f vfov=%.5f out F=(%.4f, %.4f, %.4f) U=(%.4f, %.4f, %.4f) R=(%.4f, %.4f, %.4f) pos=(%.3f, %.3f, %.3f)", vp, flags, (double)h0, vfov ? (double)*vfov : 0.0,
             M[0], M[1], M[2], M[4], M[5], M[6], M[8], M[9], M[10], M[12], M[13], M[14]);
        logf("gopro: smViewport %p bytes 0x00..0x67: %s", vp, hx);
    }
    if (newSite >= 0) {   // the caller's module + offset, resolved once outside the lock (kept short)
        char nm[40] = "?";
        HMODULE m = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ra, &m) && m) {
            char fp[MAX_PATH] = {0};
            GetModuleFileNameA(m, fp, MAX_PATH);
            const char* sl = strrchr(fp, '\\');
            snprintf(nm, sizeof nm, "%.18s+%llx", sl ? sl + 1 : fp, (unsigned long long)((const char*)ra - (const char*)m));
        } else snprintf(nm, sizeof nm, "%p", ra);
        { std::lock_guard<std::mutex> l(g.mu); memcpy(g.site[newSite].nm, nm, sizeof nm); }
        logf("gopro: call site #%d = %s, first seen on %s, hfov=%.5f vfov=%.5f", newSite, nm, (flags & 0x10) ? "a cell" : "the main view", (double)h0, (double)v0);
    }
    if (siteFullLog) logf("gopro: the call-site table (8 entries) is full: calls from further sites are treated as render calls (no mouse-pick handling, the main view is not cached from them)");
    if (offEmit) logf("%s", offLine);
    bool ok = true;
    if (useMain) {   // after every read of engine memory, all writes last (the pointers are the engine's; the caller's SEH guard covers a fault)
        memcpy(M, mm, sizeof mm);
        *hfov = mh;
        if (vfov) *vfov = mv;
    }
    if (n) ok = gpCompose(p, M, hfov, vfov, (flags & 2) != 0, asp);   // without useAbsoluteFOV the engine's fov is left alone: *hfov is also an INPUT there
    {
        std::lock_guard<std::mutex> l(g.mu);
        if (n && ok) g.cnt[n - 1]++;
        if (n && !ok) g.bad++;
        if (now - g.t0 >= 1000) {
            ms = now - g.t0; g.t0 = now; emit = 1; pickN = g.pick; g.pick = 0;
            for (int i = 0; i < 3; i++) { c[i] = g.cnt[i]; g.cnt[i] = 0; }
            unk = g.unk; nopose = g.nopose; bad = g.bad; g.unk = g.nopose = g.bad = 0;
            dns = g.nsite; memcpy(ds, g.site, sizeof ds);
            dnc = g.nchg; memcpy(dc, g.chg, sizeof dc); dmore = g.chgMore; g.nchg = 0; g.chgMore = 0;
            for (int i = 0; i < g.nsite; i++) g.site[i].n[0] = g.site[i].n[1] = g.site[i].n[2] = g.site[i].n[3] = 0;
        }
    }
    if (emit && mode > 0 && diag()) {   // (mode <= 0 only runs for gpoff: no pose line; the once-a-second lines are diag-only)
        logf("gopro: last %llu ms: applied n1=%u n2=%u n3=%u, cells by %s, flagged calls not recognised=%u, recognised but no pose set=%u, output not a rotation=%u, mouse-pick cell calls=%u (rule %d)", ms, c[0], c[1], c[2], mode == 1 ? "fov marker" : "pointer order", unk, nopose, bad, pickN, g.pickMode.load());
        // one diagnostic line a second at most: calls per call site [main, cell 1, 2, 3], then (only when something changed in the window) what changed: slot, site, hfov / vfov old > new, or the smViewport offset that moved
        char d[480];
        int k = 0;   // always 0 .. sizeof d - 1: snprintf returns the length it WANTED, so every append is clamped before the next one uses it
        auto add = [&](const char* fmt, auto... args) { if (k < 0 || k >= (int)sizeof d - 1) return; int r = snprintf(d + k, sizeof d - k, fmt, args...); k = r < 0 ? k : (k + r > (int)sizeof d - 1 ? (int)sizeof d - 1 : k + r); };
        add("gopro: diag sites");
        for (int i = 0; i < dns; i++) add(" #%d %s[%u,%u,%u,%u]", i, ds[i].nm, ds[i].n[0], ds[i].n[1], ds[i].n[2], ds[i].n[3]);
        if (dnc > 0) add(" | changed:");
        for (int i = 0; i < dnc; i++) { add(" s%d/#%d h %.4f>%.4f v %.4f>%.4f", dc[i].slot, dc[i].site, (double)dc[i].h0, (double)dc[i].h1, (double)dc[i].v0, (double)dc[i].v1); if (dc[i].off >= 0) add(" vp+0x%X", dc[i].off); }
        if (dmore) add(" (+%u more)", dmore);
        logf("%s", d);
    }
}

}  // namespace gc
