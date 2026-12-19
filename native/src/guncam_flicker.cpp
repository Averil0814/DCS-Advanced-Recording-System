// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// Flicker experiments (`fpscap`, `framedump`; also the once-a-second frame-time line of diag = 1): pace the frame rate, dump per-frame backbuffer pictures plus draw / render-target counts.
// Nothing here runs without its command: one atomic read per Present / draw hook / camera detour.
// The dump keeps one staging texture per frame (<= 600) and writes PNG / CSV a few frames per Present after the last frame.
#include "guncam.h"
#include <windows.h>
#include <timeapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>
#pragma comment(lib, "winmm.lib")

using Microsoft::WRL::ComPtr;

namespace gc {

std::atomic<bool> g_fd_on{false};
std::atomic<unsigned> g_fd_cam{0};

// ---------------- pure helpers ----------------

long long fpscap_release(long long last, long long now, long long interval) {
    const long long t = last + interval;
    return now >= t ? now : t;
}

void fd_acc_add(FdAcc& a, unsigned w, unsigned h, uintptr_t rt, unsigned ic, bool listed) {
    a.draws++;
    int g = 0;
    while (g < a.ng && !(a.gw[g] == w && a.gh[g] == h)) g++;
    if (g == a.ng) { if (a.ng < 12) { a.gw[a.ng] = w; a.gh[a.ng] = h; a.gn[a.ng] = 0; a.ng++; } else { a.sizeOver++; g = -1; } }
    if (g >= 0) a.gn[g]++;
    if (rt) {
        unsigned r = 0;
        while (r < a.nrt && a.rt[r] != rt) r++;
        if (r == a.nrt) { if (a.nrt < 96) a.rt[a.nrt++] = rt; else a.rtOver++; }
    }
    if (listed) {
        int i = 0;
        while (i < a.nic && a.ic[i] != ic) i++;
        if (i == a.nic) { if (a.nic < 24) { a.ic[a.nic] = ic; a.icn[a.nic] = 0; a.nic++; } else { a.icOver++; i = -1; } }
        if (i >= 0) a.icn[i]++;
    }
}
unsigned fd_acc_size(const FdAcc& a, unsigned w, unsigned h) {
    unsigned n = 0;
    for (int g = 0; g < a.ng; g++) if (a.gw[g] == w && a.gh[g] == h) n += a.gn[g];
    return n;
}
double fd_luma(const uint8_t* p, int w, int h) {
    if (!p || w <= 0 || h <= 0) return 0;
    double s = 0;
    const size_t n = (size_t)w * h;
    for (size_t i = 0; i < n; i++, p += 4) s += 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
    return s / (double)n;
}
std::string fd_csv_header() { return "frame,qpc_ms,dt_ms,draws,rt_distinct,draws_2048x2048,cam_calls,luma,overflow,skipdraw_ic_counts,draws_by_rt_size"; }
std::string fd_csv_row(const FdRow& r) {
    char b[160];
    snprintf(b, sizeof b, "%u,%.3f,%.3f,%u,%u,%u,%u,%.2f,%u,", r.seq, r.ms, r.dt, r.acc.draws, r.acc.nrt, fd_acc_size(r.acc, 2048, 2048), r.cam, r.luma, r.acc.rtOver + r.acc.sizeOver + r.acc.icOver);
    std::string s = b;
    for (int i = 0; i < r.acc.nic; i++) { snprintf(b, sizeof b, "%s%u:%u", i ? ";" : "", r.acc.ic[i], r.acc.icn[i]); s += b; }
    s += ',';
    for (int g = 0; g < r.acc.ng; g++) { snprintf(b, sizeof b, "%s%ux%u:%u", g ? ";" : "", r.acc.gw[g], r.acc.gh[g], r.acc.gn[g]); s += b; }
    return s;
}
static double medianOf(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}
FdSummary fd_summarize(const std::vector<FdRow>& rows) {
    FdSummary s;
    if (rows.empty()) return s;
    std::vector<const FdRow*> ok;   // a frame whose Map failed has luma -1: it stays in the CSV, not in the statistics
    for (auto& r : rows) if (r.luma >= 0) ok.push_back(&r);
    if (ok.empty()) return s;
    std::vector<double> l;
    for (auto* r : ok) l.push_back(r->luma);
    s.mn = *std::min_element(l.begin(), l.end()); s.mx = *std::max_element(l.begin(), l.end()); s.med = medianOf(l);
    std::vector<size_t> ix(ok.size());
    for (size_t i = 0; i < ix.size(); i++) ix[i] = i;
    std::stable_sort(ix.begin(), ix.end(), [&](size_t a, size_t b) { return std::fabs(ok[a]->luma - s.med) > std::fabs(ok[b]->luma - s.med); });
    for (size_t i = 0; i < ix.size() && i < 3; i++) s.worst[s.nworst++] = ok[ix[i]]->seq;
    return s;
}
FrameStats fd_frame_stats(const double* dt, int n) {
    FrameStats s;
    if (!dt || n <= 0) return s;
    std::vector<double> v(dt, dt + n);
    s.med = medianOf(v);
    s.mn = *std::min_element(v.begin(), v.end()); s.mx = *std::max_element(v.begin(), v.end());
    for (double d : v) if (d > 2 * s.med) s.slow++;
    return s;
}

// ---------------- fpscap ----------------

namespace {
std::atomic<int> g_cap{0};
std::atomic<void*> g_capSc{nullptr};   // the one swap chain fpscap paces (the first Present seen after the cap was set)
long long qpc() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
long long qpcFreq() { static const long long f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }(); return f; }
}  // namespace

bool fps_cap(int n) {
    if (n != 0 && (n < 10 || n > 240)) return false;
    g_capSc.store(nullptr);
    const int old = g_cap.exchange(n);
    if (n && !old) timeBeginPeriod(1);   // Sleep(1) must really be ~1 ms or the wait overshoots
    else if (!n && old) timeEndPeriod(1);
    logf("flicker: fpscap %d", n);
    return true;
}
void flicker_pace(void* sc) {
    const int cap = g_cap.load(std::memory_order_relaxed);
    if (!cap) return;
    void* none = nullptr;
    g_capSc.compare_exchange_strong(none, sc);
    if (g_capSc.load() != sc) return;   // a second swap chain (overlay / mirror window) is not paced: one shared timer would halve the frame rate
    static long long last = 0;   // render thread only
    const long long f = qpcFreq(), rel = fpscap_release(last, qpc(), f / cap);
    for (long long now = qpc(); now < rel; now = qpc()) {
        if ((rel - now) * 1000 > 2 * f) Sleep(1);   // more than 2 ms to go: give the CPU away; the last 2 ms are a spin (no timer-tick jitter)
        else YieldProcessor();
    }
    last = rel;
}

// ---------------- the once-a-second frame-time line (diag = 1) ----------------

namespace {
void frameStats() {
    static long long last = 0, win0 = 0;
    static double dt[512];
    static int n = 0;
    const long long now = qpc(), f = qpcFreq();
    if (last && n < 512) dt[n++] = (double)(now - last) * 1000.0 / (double)f;
    last = now;
    if (!win0) win0 = now;
    if (now - win0 < f) return;
    win0 = now;
    const FrameStats s = fd_frame_stats(dt, n);
    unsigned lines = 0;
    double lms = 0;
    log_stats_take(&lines, &lms);
    if (n) logf("frametime: %d frames, ms min/median/max=%.2f/%.2f/%.2f, frames over 2x median=%u, logf lines=%u logf ms=%.2f", n, s.mn, s.med, s.mx, s.slow, lines, lms);
    n = 0;
}

// ---------------- framedump ----------------

enum { FD_IDLE = 0, FD_ARMED = 1, FD_COLLECT = 2, FD_WRITE = 3, FD_START = 4 };
std::atomic<int> g_fdState{FD_IDLE};
std::string g_baseDir;   // empty = %TEMP%/guncam_flicker (flicker_set_base_dir overrides it)
std::mutex g_fdmu;   // g_acc: written by the draw hooks (any thread), swapped out by the Present thread
FdAcc g_acc;

struct Fd {
    int N = 0, done = 0, fin = 0;
    IDXGISwapChain* sc = nullptr;   // the swap chain the dump started on (identity only: another swap chain's Present is not a frame of this dump)
    std::string dir;
    long long base = 0, prev = 0, lastSc = 0;   // lastSc: QPC of the last Present of the swap chain the dump started on
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> work;
    ComPtr<ID3D11ShaderResourceView> srv;
    UINT bw = 0, bh = 0, mip = 0, mw = 0, mh = 0;
    DXGI_FORMAT bfmt = DXGI_FORMAT_UNKNOWN, tfmt = DXGI_FORMAT_UNKNOWN;
    int pfmt = 0;
    std::vector<ComPtr<ID3D11Texture2D>> stg;
    std::vector<FdRow> rows;
};
Fd& F() { static Fd* p = new Fd; return *p; }

bool typedFmt(DXGI_FORMAT in, DXGI_FORMAT* out, int* pfmt) {   // the formats convert_rgba knows; typeless ones get their UNORM twin (a typeless texture has no shader resource view)
    switch (in) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: *out = in; *pfmt = F_RGBA8; return true;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: *out = DXGI_FORMAT_R8G8B8A8_UNORM; *pfmt = F_RGBA8; return true;
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: *out = in; *pfmt = F_BGRA8; return true;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: *out = DXGI_FORMAT_B8G8R8A8_UNORM; *pfmt = F_BGRA8; return true;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS: *out = DXGI_FORMAT_B8G8R8X8_UNORM; *pfmt = F_BGRA8; return true;
        case DXGI_FORMAT_R10G10B10A2_UNORM: *out = in; *pfmt = F_RGB10A2; return true;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: *out = DXGI_FORMAT_R10G10B10A2_UNORM; *pfmt = F_RGB10A2; return true;
        default: return false;
    }
}

void fdReset(Fd& f) {   // every COM reference is dropped here
    f.stg.clear(); f.srv.Reset(); f.work.Reset(); f.ctx.Reset(); f.dev.Reset(); f.rows.clear();
    f.done = f.fin = f.N = 0; f.base = f.prev = 0; f.sc = nullptr;
}
void fdAbort(Fd& f, const char* why) {
    g_fd_on.store(false);
    logf("flicker: framedump aborted: %s", why);
    fdReset(f);
    g_fdState.store(FD_IDLE);
}

bool fdBackbuffer(IDXGISwapChain* sc, ComPtr<ID3D11Texture2D>& bb, D3D11_TEXTURE2D_DESC& bd) {
    if (!sc || FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)bb.GetAddressOf())) || !bb) return false;
    bb->GetDesc(&bd);
    return true;
}

bool fdStart(Fd& f, IDXGISwapChain* sc, std::string& why) {   // the Present after the command: resources for the whole dump
    ComPtr<ID3D11Texture2D> bb;
    D3D11_TEXTURE2D_DESC bd;
    if (!fdBackbuffer(sc, bb, bd)) { why = "no backbuffer"; return false; }
    if (bd.SampleDesc.Count > 1) { why = "multisampled backbuffer"; return false; }
    if (!typedFmt(bd.Format, &f.tfmt, &f.pfmt)) { char b[48]; snprintf(b, sizeof b, "backbuffer format %d not supported", (int)bd.Format); why = b; return false; }
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)f.dev.GetAddressOf())) || !f.dev) { why = "no D3D11 device"; return false; }
    f.dev->GetImmediateContext(f.ctx.GetAddressOf());
    f.bw = bd.Width; f.bh = bd.Height; f.bfmt = bd.Format;
    f.mip = 0;
    while (f.mip < 6 && (f.bw >> (f.mip + 1)) >= 400) f.mip++;   // the picture is ~480 wide: 1920 -> 480, 2560 -> 640, 3840 -> 480
    f.mw = std::max(1u, f.bw >> f.mip); f.mh = std::max(1u, f.bh >> f.mip);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = f.bw; td.Height = f.bh; td.MipLevels = 0; td.ArraySize = 1; td.Format = f.tfmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(f.dev->CreateTexture2D(&td, nullptr, f.work.GetAddressOf())) || FAILED(f.dev->CreateShaderResourceView(f.work.Get(), nullptr, f.srv.GetAddressOf()))) { why = "cannot create the mip chain texture (format not renderable?)"; return false; }
    return true;
}

bool fdShot(Fd& f, IDXGISwapChain* sc, std::string& why) {   // GPU work only: backbuffer -> mip chain -> the ~480 wide level into a staging texture of its own
    ComPtr<ID3D11Texture2D> bb;
    D3D11_TEXTURE2D_DESC bd;
    if (!fdBackbuffer(sc, bb, bd) || bd.Width != f.bw || bd.Height != f.bh || bd.Format != f.bfmt) { why = "the backbuffer changed (resolution / format)"; return false; }
    f.ctx->CopySubresourceRegion(f.work.Get(), 0, 0, 0, 0, bb.Get(), 0, nullptr);
    f.ctx->GenerateMips(f.srv.Get());
    D3D11_TEXTURE2D_DESC sd = {};
    sd.Width = f.mw; sd.Height = f.mh; sd.MipLevels = sd.ArraySize = 1; sd.Format = f.tfmt; sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(f.dev->CreateTexture2D(&sd, nullptr, t.GetAddressOf()))) { why = "cannot create a staging texture"; return false; }
    f.ctx->CopySubresourceRegion(t.Get(), 0, 0, 0, 0, f.work.Get(), f.mip, nullptr);
    f.stg.push_back(t);
    return true;
}

void fdWrite(Fd& f) {   // up to 6 frames per Present: Map (waits for the copy), luma, PNG
    std::vector<uint8_t> px((size_t)f.mw * f.mh * 4);
    for (int k = 0; k < 6 && f.fin < f.done; k++, f.fin++) {
        FdRow& r = f.rows[f.fin];
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(f.ctx->Map(f.stg[f.fin].Get(), 0, D3D11_MAP_READ, 0, &m))) { r.luma = -1; continue; }
        convert_rgba((const uint8_t*)m.pData, (int)f.mw, (int)f.mh, (int)m.RowPitch, f.pfmt, 1.0f, px.data());
        f.ctx->Unmap(f.stg[f.fin].Get(), 0);
        f.stg[f.fin].Reset();
        r.luma = fd_luma(px.data(), (int)f.mw, (int)f.mh);
        char nm[32];
        snprintf(nm, sizeof nm, "/f%04u.png", r.seq);
        std::string err;
        if (!probe_save_pixels(f.dir + nm, px.data(), (int)f.mw, (int)f.mh, (int)f.mw * 4, (int)DXGI_FORMAT_R8G8B8A8_UNORM, err)) logf("flicker: framedump: %s%s: %s", f.dir.c_str(), nm, err.c_str());
    }
    if (f.fin < f.done) return;
    std::string csv = fd_csv_header() + "\n";
    for (auto& r : f.rows) csv += fd_csv_row(r) + "\n";
    FILE* fp = nullptr;
    if (fopen_s(&fp, (f.dir + "/frames.csv").c_str(), "wb") == 0 && fp) { fwrite(csv.data(), 1, csv.size(), fp); fclose(fp); }
    else logf("flicker: framedump: cannot write %s/frames.csv", f.dir.c_str());
    const FdSummary s = fd_summarize(f.rows);
    auto lum = [&](int i) { for (auto& r : f.rows) if (i < s.nworst && r.seq == s.worst[i]) return r.luma; return 0.0; };
    std::string d = f.dir;
    std::replace(d.begin(), d.end(), '/', '\\');
    logf("flicker: framedump done: %d frames in %s (images %ux%u + frames.csv), luma min/max/median=%.2f/%.2f/%.2f, farthest from the median: frame %u (%.2f), %u (%.2f), %u (%.2f)", f.done, d.c_str(), f.mw, f.mh, s.mn, s.mx, s.med,
         s.nworst > 0 ? s.worst[0] : 0, lum(0), s.nworst > 1 ? s.worst[1] : 0, lum(1), s.nworst > 2 ? s.worst[2] : 0, lum(2));
    fdReset(f);
    g_fdState.store(FD_IDLE);
}

void fdPresent(IDXGISwapChain* sc, int st) {
    Fd& f = F();
    std::string why;
    if (st == FD_ARMED) {
        if (!fdStart(f, sc, why)) { fdAbort(f, why.c_str()); return; }
        { std::lock_guard<std::mutex> l(g_fdmu); g_acc = FdAcc(); }
        g_fd_cam.store(0);
        f.sc = sc;
        f.base = f.prev = f.lastSc = qpc();
        g_fdState.store(FD_COLLECT);
        g_fd_on.store(true);   // the hot bit follows in this Present's draw filter tick: the frame that starts now is frame 1
        return;
    }
    if (st == FD_COLLECT) {
        const long long now = qpc(), fq = qpcFreq();
        if (sc != f.sc) { if (now - f.lastSc > 2 * fq) fdAbort(f, "swap chain changed (no Present of the original one for 2 s)"); return; }
        f.lastSc = now;
        FdRow r;
        r.seq = (unsigned)f.done + 1;
        r.ms = (double)(now - f.base) * 1000.0 / (double)fq;
        r.dt = (double)(now - f.prev) * 1000.0 / (double)fq;
        f.prev = now;
        { std::lock_guard<std::mutex> l(g_fdmu); r.acc = g_acc; g_acc = FdAcc(); }
        r.cam = g_fd_cam.exchange(0);
        if (!fdShot(f, sc, why)) { fdAbort(f, why.c_str()); return; }
        f.rows.push_back(r);
        if (++f.done >= f.N) { g_fd_on.store(false); g_fdState.store(FD_WRITE); }
        return;
    }
    if (st == FD_WRITE) fdWrite(f);
}
}  // namespace

bool frame_dump(int n) {
    if (n < 1 || n > 600) return false;
    int idle = FD_IDLE;
    if (!g_fdState.compare_exchange_strong(idle, FD_START)) { logf("flicker: framedump %d refused: a dump is already running", n); return false; }
    Fd& f = F();
    fdReset(f);
    time_t t = time(nullptr);
    tm lt;
    localtime_s(&lt, &t);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &lt);
    if (g_baseDir.empty()) {
        char tp[MAX_PATH];
        DWORD tn = GetTempPathA(MAX_PATH, tp);
        g_baseDir = std::string(tn && tn < MAX_PATH ? tp : "./") + "guncam_flicker";
        for (char& ch : g_baseDir) if (ch == '\\') ch = '/';
    }
    f.dir = g_baseDir + "/" + stamp;
    for (size_t i = 3; i <= f.dir.size(); i++) if (i == f.dir.size() || f.dir[i] == '/') CreateDirectoryA(f.dir.substr(0, i).c_str(), nullptr);   // every level (the base folder may be new); an existing one is fine
    if (GetFileAttributesA(f.dir.c_str()) == INVALID_FILE_ATTRIBUTES) { logf("flicker: framedump %d refused: cannot create %s", n, f.dir.c_str()); g_fdState.store(FD_IDLE); return false; }
    f.N = n;
    logf("flicker: framedump %d frames armed: starts at the next Present; draw hooks: DrawIndexed %s, Draw / DrawInstanced %s", n, draw_filter_installed() ? "installed" : "NOT installed (add a skipdraw line, or the draw columns stay 0)", compose_census_installed() ? "installed" : "not installed (those draws are not counted)");
    g_fdState.store(FD_ARMED);
    return true;
}
bool flicker_busy() { return g_fdState.load() != FD_IDLE; }
void flicker_set_base_dir(const char* dir) { g_baseDir = dir ? dir : ""; }

void flicker_draw(unsigned w, unsigned h, uintptr_t rt, unsigned ic, bool listed) {
    std::lock_guard<std::mutex> l(g_fdmu);
    fd_acc_add(g_acc, w, h, rt, ic, listed);
}

void flicker_present(void* sc) {
    const int st = g_fdState.load(std::memory_order_acquire);
    if (st == FD_ARMED || st == FD_COLLECT || st == FD_WRITE) {
        try { fdPresent((IDXGISwapChain*)sc, st); }
        catch (...) { fdAbort(F(), "exception"); }
    }
    if (diag()) frameStats();
}

}  // namespace gc
