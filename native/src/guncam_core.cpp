// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
#include "guncam.h"
#include <windows.h>
#include <shlobj.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <codecapi.h>
#include <wrl/client.h>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <ctime>

using Microsoft::WRL::ComPtr;

namespace gc {
namespace {

const int GOP = 30;
const size_t POOL = 16;
const size_t POOL_HUD_RESERVE = 4;   // pool frames a GoPro-only slot (acquire_carrier) may not take: kept for the HUD / rec_extra frames
const size_t SKN = MAX_EXTRA + 5;   // per-source skip flags of one frame: rec_extra (6) + EXT1 / EXT2 + GP1..GP3


struct G {
    std::mutex mu;
    Config cfg;
    bool inited = false;
    std::atomic<bool> rec{false};            // a session is requested/active
    std::atomic<bool> cap_on{false};         // preroll > 0: capture continuously
    std::atomic<int> fps{15};
    std::atomic<long long> end_qpc{0};
    std::atomic<long long> next_due{0};
    std::atomic<int> gp_fps{0};              // GoPro slot clock: 0 = no GoPro source, else 15 / 24 / 30 / 60 (see capture_due())
    std::atomic<long long> gp_next_due{0};
    std::atomic<bool> xq_reset{false};       // a recording starts with no preroll: the render thread drops the slots still queued from the previous one (extras_restart)
    std::atomic<unsigned> gp_epoch{0};       // +1 per accepted gopro_configure(): the GoPro source list changed
    std::atomic<long> frames{0};
    std::atomic<bool> in_session{false};
    bool start_pending = false;
    std::atomic<bool> quit{false};
    std::atomic<float> fx_g{0}, fx_b{0};
    std::thread proc;
    std::string path;
    std::mutex qmu;
    std::condition_variable qcv;
    std::deque<Frame*> q;
    std::vector<Frame*> freel;
    Frame pool[POOL];
    std::mutex logmu;
    std::string logpath;
    G() { for (auto& f : pool) freel.push_back(&f); }
};
G& g() { static G* p = new G; return *p; }   // never destroyed: the worker/hook may outlive static teardown

long long qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
long long qfreq() { static long long f = [] { LARGE_INTEGER t; QueryPerformanceFrequency(&t); return (long long)t.QuadPart; }(); return f; }

std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    w.resize(n - 1);
    return w;
}

std::wstring savedGames() {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_SavedGames, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

FILETIME lastWrite(const std::wstring& f) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &d)) return FILETIME{0, 0};
    return d.ftLastWriteTime;
}

// <Saved Games>\DCS or DCS.openbeta, whichever wrote dcs.log last; "" when neither folder exists.
std::string defaultLogPath() {
    char env[MAX_PATH];
    DWORD en = GetEnvironmentVariableA("GUNCAM_LOG", env, sizeof env);   // test-only override: a full file path that replaces the real Logs\guncam.log
    if (en > 0 && en < sizeof env) return env;
    std::wstring sg = savedGames();
    if (sg.empty()) return "";
    std::wstring best;
    FILETIME bt{0, 0};
    for (const wchar_t* n : {L"DCS", L"DCS.openbeta"}) {
        std::wstring d = sg + L"\\" + n;
        if (GetFileAttributesW(d.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        FILETIME t = lastWrite(d + L"\\Logs\\dcs.log");
        if (best.empty() || CompareFileTime(&t, &bt) > 0) { best = d; bt = t; }
    }
    if (best.empty()) return "";
    std::wstring lp = best + L"\\Logs\\guncam.log";
    int n = WideCharToMultiByte(CP_UTF8, 0, lp.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, lp.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(n - 1);
    return s;
}

void makeParentDirs(const std::string& path) {
    std::wstring w = widen(path);
    std::replace(w.begin(), w.end(), L'/', L'\\');
    size_t i = w.find_last_of(L'\\');
    if (i == std::wstring::npos) return;
    SHCreateDirectoryExW(nullptr, w.substr(0, i).c_str(), nullptr);
}

inline uint8_t clamp8(float v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)(v + 0.5f); }
inline float sat(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// ---- the ONE pixel converter (recorder frames and probe PNGs): any Fmt -> RGBA8, with rt_gamma applied before the 8-bit quantisation ----
// Float targets are clamped to 0..1 (NaN / negative -> 0, Inf / > 1 -> 1), encoded with 1/2.2, then ^gamma: both steps are one pow, out = v^(gamma/2.2) (2.2 = treat the RT as already display-encoded).
float halfToFloat(uint16_t h) {
    int e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? std::ldexp((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : std::ldexp((float)(m + 1024), e - 25);
    return (h & 0x8000) ? -v : v;
}
float f11(uint32_t v) { int e = v >> 6, m = v & 63; return e == 0 ? std::ldexp((float)m, -20) : e == 31 ? (m ? NAN : INFINITY) : std::ldexp(1.0f + m / 64.0f, e - 15); }
float f10(uint32_t v) { int e = v >> 5, m = v & 31; return e == 0 ? std::ldexp((float)m, -19) : e == 31 ? (m ? NAN : INFINITY) : std::ldexp(1.0f + m / 32.0f, e - 15); }
uint8_t enc8(float v, float gamma) { if (!(v > 0)) return 0; if (v >= 1) return 255; return clamp8(std::pow(v, gamma / 2.2f) * 255.0f); }

void convertRgba(const uint8_t* src, int w, int h, int pitch, int fmt, float gamma, uint8_t* out) {
    static std::atomic<bool> logged{false};
    if (!(gamma > 0.0f) || !std::isfinite(gamma)) gamma = 1.0f;
    if (gamma != 1.0f && !logged.exchange(true)) logf("rt_gamma: %.2f applied", gamma);
    uint8_t lut8[256], l11[2048], l10[1024];
    std::vector<uint8_t> l16;
    for (int i = 0; i < 256; i++) lut8[i] = gamma == 1.0f ? (uint8_t)i : clamp8(255.0f * std::pow(i / 255.0f, gamma));
    if (fmt == F_R11G11B10) { for (int i = 0; i < 2048; i++) l11[i] = enc8(f11(i), gamma); for (int i = 0; i < 1024; i++) l10[i] = enc8(f10(i), gamma); }
    if (fmt == F_RGBA16F) { l16.resize(65536); for (int i = 0; i < 65536; i++) l16[i] = enc8(halfToFloat((uint16_t)i), gamma); }
    for (int y = 0; y < h; y++) {
        const uint8_t* s = src + (size_t)y * pitch;
        uint8_t* d = out + (size_t)y * w * 4;
        for (int x = 0; x < w; x++, d += 4) {
            switch (fmt) {
                case F_RGBA8: d[0] = lut8[s[0]]; d[1] = lut8[s[1]]; d[2] = lut8[s[2]]; s += 4; break;
                case F_BGRA8: d[0] = lut8[s[2]]; d[1] = lut8[s[1]]; d[2] = lut8[s[0]]; s += 4; break;
                case F_RGB10A2: { uint32_t v = *(const uint32_t*)s; s += 4;
                    d[0] = lut8[(v & 1023) >> 2]; d[1] = lut8[((v >> 10) & 1023) >> 2]; d[2] = lut8[((v >> 20) & 1023) >> 2]; break; }
                case F_RGBA16F: { const uint16_t* q = (const uint16_t*)s; s += 8; d[0] = l16[q[0]]; d[1] = l16[q[1]]; d[2] = l16[q[2]]; break; }
                case F_R11G11B10: { uint32_t v = *(const uint32_t*)s; s += 4; d[0] = l11[v & 2047]; d[1] = l11[(v >> 11) & 2047]; d[2] = l10[v >> 22]; break; }
                default: d[0] = d[1] = d[2] = 0; s += 4; break;
            }
            d[3] = 255;
        }
    }
}

// RGBA8 (R,G,B,A byte order) from whatever the backbuffer / render target held.
void toRgba(const Frame& f, std::vector<uint8_t>& out) {
    out.resize((size_t)f.w * f.h * 4);
    convertRgba(f.px.data(), f.w, f.h, f.stride, f.fmt, f.gamma, out.data());
}

void bilinear(const uint8_t* src, int w, int h, float fx, float fy, float* o) {
    fx = std::min(std::max(fx, 0.0f), (float)(w - 1)); fy = std::min(std::max(fy, 0.0f), (float)(h - 1));
    int x0 = (int)fx, y0 = (int)fy, x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
    float tx = fx - x0, ty = fy - y0;
    const uint8_t* a = src + ((size_t)y0 * w + x0) * 4; const uint8_t* b = src + ((size_t)y0 * w + x1) * 4;
    const uint8_t* c = src + ((size_t)y1 * w + x0) * 4; const uint8_t* d = src + ((size_t)y1 * w + x1) * 4;
    for (int k = 0; k < 3; k++)
        o[k] += (a[k] * (1 - tx) + b[k] * tx) * (1 - ty) + (c[k] * (1 - tx) + d[k] * tx) * ty;
}

// n x n bilinear taps (n = round(scale), max 3) instead of a true area filter: fine up to ~3x downscale, aliases beyond.
void resizeRect(const std::vector<uint8_t>& src, int sw, int sh, int dw, int dh, std::vector<uint8_t>& out) {
    out.resize((size_t)dw * dh * 4);
    float sx = (float)sw / dw, sy = (float)sh / dh;
    int n = std::min(3, std::max(1, (int)std::lround(std::max(sx, sy))));
    float inv = 1.0f / (n * n);
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            float acc[3] = {0, 0, 0};
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++)
                    bilinear(src.data(), sw, sh, (x + (i + 0.5f) / n) * sx - 0.5f, (y + (j + 0.5f) / n) * sy - 0.5f, acc);
            uint8_t* d = out.data() + ((size_t)y * dw + x) * 4;
            d[0] = clamp8(acc[0] * inv); d[1] = clamp8(acc[1] * inv); d[2] = clamp8(acc[2] * inv); d[3] = 255;
        }
}
void resizeSquare(const std::vector<uint8_t>& src, int sw, int sh, int size, std::vector<uint8_t>& out) { resizeRect(src, sw, sh, size, size, out); }

// bt709 = false: BT.601 limited range (every source but the GoPro ones, their bytes must not change); true: BT.709 limited range (GoPro, tagged as such by Encoder::bt709)
void toNv12(const uint8_t* rgba, int w, int h, uint8_t* out, bool bt709 = false) {   // w, h even
    const float yr = bt709 ? 0.183f : 0.257f, yg = bt709 ? 0.614f : 0.504f, yb = bt709 ? 0.062f : 0.098f;
    const float ur = bt709 ? 0.101f : 0.148f, ug = bt709 ? 0.339f : 0.291f, vg = bt709 ? 0.399f : 0.368f, vb = bt709 ? 0.040f : 0.071f;   // U = 128 - ur R - ug G + 0.439 B, V = 128 + 0.439 R - vg G - vb B
    uint8_t* uv = out + (size_t)w * h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* p = rgba + ((size_t)y * w + x) * 4;
            out[(size_t)y * w + x] = clamp8(16.0f + yr * p[0] + yg * p[1] + yb * p[2]);
        }
    for (int y = 0; y < h; y += 2)
        for (int x = 0; x < w; x += 2) {
            float r = 0, g_ = 0, b = 0;
            for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
                const uint8_t* p = rgba + ((size_t)(y + j) * w + x + i) * 4;
                r += p[0]; g_ += p[1]; b += p[2];
            }
            r *= 0.25f; g_ *= 0.25f; b *= 0.25f;
            uint8_t* d = uv + (size_t)(y / 2) * w + x;
            d[0] = clamp8(128.0f - ur * r - ug * g_ + 0.439f * b);
            d[1] = clamp8(128.0f + 0.439f * r - vg * g_ - vb * b);
        }
}
void toNv12(const uint8_t* rgba, int size, uint8_t* out) { toNv12(rgba, size, size, out); }

// Media Foundation's H.264 encoder / mp4 sink write no colour tags, so a player guesses the matrix from the picture size. For the GoPro files (BT.709 limited range) append a colr / nclx box to the avc1 sample entry of the finished file; only when moov is the last top-level box.
// The file is never read as a whole: top-level box headers are walked (mdat is seeked over), only moov (<= TAG_MOOV_MAX) is read, edited in memory with bounds checks, and written back in place.
// Write order: (1) the ORIGINAL moov goes to <file>.moovbak, (2) one WriteFile of the new moov, (3) flush, delete the .moovbak; a failed (2) is rolled back, a crash inside (2) leaves .moovbak for a manual restore. Any parse doubt = the file is not touched.
const unsigned long long TAG_MOOV_MAX = 64ull << 20;
bool tagBt709(const std::string& path, long long* bytesRead = nullptr) {
    auto no = [&](const char* why) { logf("tag_bt709: %s: not tagged (%s), the file is untouched", path.c_str(), why); return false; };
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD oerr = 0;
    for (int k = 0; k < 4; k++) {   // share = 0: a scanner / thumbnailer holding the new file is a sharing violation, not a broken file: up to 3 more tries, 50 ms apart
        h = CreateFileW(widen(path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        oerr = GetLastError();
        if (oerr != ERROR_SHARING_VIOLATION || k == 3) break;
        Sleep(50);
    }
    if (h == INVALID_HANDLE_VALUE) { char b[96]; snprintf(b, sizeof b, "cannot open it for read / write, error %lu%s", oerr, oerr == ERROR_SHARING_VIOLATION ? " (sharing violation, 4 tries)" : ""); return no(b); }
    struct Closer { HANDLE h; ~Closer() { CloseHandle(h); } } closer{h};
    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart < 16) return no("file too small");
    const unsigned long long L = (unsigned long long)fsz.QuadPart;
    auto rd = [&](unsigned long long off, void* buf, DWORD n) {
        LARGE_INTEGER p; p.QuadPart = (LONGLONG)off;
        DWORD got = 0;
        if (off > L || n > L - off || !SetFilePointerEx(h, p, nullptr, FILE_BEGIN) || !ReadFile(h, buf, n, &got, nullptr) || got != n) return false;
        if (bytesRead) *bytesRead += n;
        return true;
    };
    auto be32 = [](const uint8_t* p) { return (unsigned long long)p[0] << 24 | (unsigned long long)p[1] << 16 | (unsigned long long)p[2] << 8 | p[3]; };
    unsigned long long moovOff = 0, moovSz = 0;
    bool haveMoov = false, moovBig = false;
    int n = 0;
    for (unsigned long long o = 0; o < L; n++) {   // top-level boxes: headers only
        uint8_t b[16];
        if (n > 4096 || L - o < 8 || !rd(o, b, 8)) return no("top-level box list is not readable");
        unsigned long long size = be32(b), raw = size;
        unsigned hdr = 8;
        if (size == 1) { if (L - o < 16 || !rd(o + 8, b + 8, 8)) return no("64-bit box header is not readable"); size = be32(b + 8) << 32 | be32(b + 12); hdr = 16; }
        else if (size == 0) size = L - o;   // runs to the end of the file
        if (size < hdr || size > L - o) return no("a top-level box size is 0 / too small / past the end of the file");
        if (!memcmp(b + 4, "moov", 4)) { if (haveMoov) return no("two moov boxes"); haveMoov = true; moovOff = o; moovSz = size; moovBig = hdr != 8 || raw == 0; }
        o += size;
    }
    if (!haveMoov) return no("no moov box");
    if (moovBig) return no("moov has a 0 / 64-bit size field (not handled)");
    if (moovOff + moovSz != L) return no("moov is not the last box");
    if (moovSz < 16 || moovSz > TAG_MOOV_MAX) return no("moov is larger than the 64 MB limit");
    std::vector<uint8_t> m((size_t)moovSz);
    if (!rd(moovOff, m.data(), (DWORD)moovSz)) return no("moov is not readable");
    const std::vector<uint8_t> orig = m;
    const size_t NO = (size_t)-1;
    bool bad = false;
    auto u32 = [&](size_t o) -> uint32_t { if (o > m.size() || m.size() - o < 4) { bad = true; return 0; } return (uint32_t)be32(&m[o]); };
    auto child = [&](size_t from, size_t to, const char* ty) -> size_t {   // first box of that type in [from, to), NO if none; a malformed child (size < 8 or past `to`) sets bad
        if (to > m.size()) { bad = true; return NO; }
        for (size_t o = from; o + 8 <= to;) {
            size_t sz = u32(o);
            if (bad || sz < 8 || sz > to - o) { bad = true; return NO; }
            if (!memcmp(&m[o + 4], ty, 4)) return o;
            o += sz;
        }
        return NO;
    };
    std::vector<size_t> grow;   // boxes whose size grows by the colr box: moov .. stsd, avc1
    size_t aend = 0;
    bool found = false, already = false;
    for (size_t o = 8; !found && !bad && o + 8 <= m.size();) {   // the traks of moov
        size_t sz = u32(o);
        if (bad || sz < 8 || sz > m.size() - o) { bad = true; break; }
        if (!memcmp(&m[o + 4], "trak", 4)) {
            std::vector<size_t> c = {0, o};
            size_t cur = o + 8, end = o + sz;
            bool ok = true;
            for (const char* ty : {"mdia", "minf", "stbl", "stsd"}) {
                size_t b = child(cur, end, ty);
                if (b == NO) { ok = false; break; }
                c.push_back(b);
                end = b + u32(b); cur = b + 8;
            }
            if (ok && !bad) {
                size_t a = child(c.back() + 16, end, "avc1");   // stsd: size, type, version / flags, entry count, then the entries
                if (a != NO) {
                    size_t asz = u32(a);
                    if (asz < 86) return no("avc1 entry is too small");
                    aend = a + asz;
                    already = child(a + 86, aend, "colr") != NO;
                    c.push_back(a);
                    grow = c; found = true;
                }
            }
        }
        o += sz;
    }
    if (bad) return no("malformed box inside moov (size 0 / 1 / smaller than its header / past its parent)");
    if (!found) return no("no avc1 sample entry");
    if (already) return true;
    static const uint8_t colr[19] = {0, 0, 0, 19, 'c', 'o', 'l', 'r', 'n', 'c', 'l', 'x', 0, 1, 0, 1, 0, 1, 0};   // nclx: primaries 1, transfer 1, matrix 1, full_range_flag 0
    m.insert(m.begin() + aend, colr, colr + 19);
    for (size_t o : grow) { uint32_t v = (uint32_t)be32(&orig[o]) + 19; m[o] = (uint8_t)(v >> 24); m[o + 1] = (uint8_t)(v >> 16); m[o + 2] = (uint8_t)(v >> 8); m[o + 3] = (uint8_t)v; }
    // (1) recovery copy of the old moov
    std::wstring bak = widen(path) + L".moovbak";
    {
        HANDLE hb = CreateFileW(bak.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hb == INVALID_HANDLE_VALUE) return no("cannot write the recovery copy");
        unsigned long long head[2] = {moovOff, moovSz};
        DWORD w1 = 0, w2 = 0;
        bool ok = WriteFile(hb, head, sizeof head, &w1, nullptr) && w1 == sizeof head && WriteFile(hb, orig.data(), (DWORD)orig.size(), &w2, nullptr) && w2 == orig.size() && FlushFileBuffers(hb);
        CloseHandle(hb);
        if (!ok) { DeleteFileW(bak.c_str()); return no("cannot write the recovery copy"); }
    }
    // (2) one write of the new moov over the old one; (3) flush
    LARGE_INTEGER p; p.QuadPart = (LONGLONG)moovOff;
    DWORD put = 0;
    bool ok = SetFilePointerEx(h, p, nullptr, FILE_BEGIN) && WriteFile(h, m.data(), (DWORD)m.size(), &put, nullptr) && put == m.size() && FlushFileBuffers(h);
    if (!ok) {   // roll back: the old moov over the torn one, the file cut to its old length
        DWORD back = 0;
        LARGE_INTEGER end0; end0.QuadPart = (LONGLONG)L;
        bool undone = SetFilePointerEx(h, p, nullptr, FILE_BEGIN) && WriteFile(h, orig.data(), (DWORD)orig.size(), &back, nullptr) && back == orig.size()
                      && SetFilePointerEx(h, end0, nullptr, FILE_BEGIN) && SetEndOfFile(h) && FlushFileBuffers(h);
        if (undone) { DeleteFileW(bak.c_str()); return no("the write was refused and rolled back"); }
        logf("tag_bt709: %s: the write was refused AND the roll-back did not complete: the last box is torn, the old moov is in %s.moovbak", path.c_str(), path.c_str());
        return false;
    }
    DeleteFileW(bak.c_str());
    return true;
}

struct Encoder {
    ComPtr<IMFSinkWriter> w;
    DWORD stream = 0;
    int fw = 0, fh = 0, fps = 15, gop = GOP;   // gop: set before open(); the GoPro files use 2 s of their own fps
    long long n = 0;
    std::string file;
    bool bt709 = false;   // set before open(): BT.709 limited range tagged on the input and output type; false = untagged output

    bool open(const std::string& path, int size_, int fps_, int bitrate, std::string& err) { return open(path, size_, size_, fps_, bitrate, err); }
    bool open(const std::string& path, int w_, int h_, int fps_, int bitrate, std::string& err) {
        fw = w_; fh = h_; fps = fps_; file = path;
        logf("encoder: %s %dx%d %d fps bitrate=%d gop=%d", path.c_str(), fw, fh, fps, bitrate, gop);
        ComPtr<IMFAttributes> at;
        MFCreateAttributes(&at, 2);
        at->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);   // software MFT: never competes with the game for the GPU
        at->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        HRESULT hr = MFCreateSinkWriterFromURL(widen(path).c_str(), nullptr, at.Get(), &w);
        if (FAILED(hr)) { char b[64]; sprintf_s(b, "MFCreateSinkWriterFromURL 0x%08lX", hr); err = b; return false; }
        ComPtr<IMFMediaType> out, in;
        MFCreateMediaType(&out);
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
        out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
        if (bt709) { out->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235); out->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709); out->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709); out->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709); }
        MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, fw, fh);
        MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = w->AddStream(out.Get(), &stream);
        if (FAILED(hr)) { char b[64]; sprintf_s(b, "AddStream 0x%08lX", hr); err = b; return false; }
        MFCreateMediaType(&in);
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        in->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        in->SetUINT32(MF_MT_YUV_MATRIX, bt709 ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601);
        if (bt709) { in->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709); in->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709); }
        in->SetUINT32(MF_MT_DEFAULT_STRIDE, fw);
        MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, fw, fh);
        MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        ComPtr<IMFAttributes> ep;
        MFCreateAttributes(&ep, 2);
        ep->SetUINT32(CODECAPI_AVEncMPVGOPSize, gop);
        ep->SetUINT32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        hr = w->SetInputMediaType(stream, in.Get(), ep.Get());
        if (FAILED(hr)) { char b[64]; sprintf_s(b, "SetInputMediaType 0x%08lX", hr); err = b; return false; }
        hr = w->BeginWriting();
        if (FAILED(hr)) { char b[64]; sprintf_s(b, "BeginWriting 0x%08lX", hr); err = b; return false; }
        return true;
    }

    bool write(const uint8_t* nv12) {
        DWORD len = (DWORD)((size_t)fw * fh * 3 / 2);
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(MFCreateMemoryBuffer(len, &buf))) return false;
        BYTE* p = nullptr;
        if (FAILED(buf->Lock(&p, nullptr, nullptr))) return false;
        memcpy(p, nv12, len);
        buf->Unlock();
        buf->SetCurrentLength(len);
        ComPtr<IMFSample> s;
        MFCreateSample(&s);
        s->AddBuffer(buf.Get());
        s->SetSampleTime(n * 10000000LL / fps);                 // frame-count clock, not wall clock
        s->SetSampleDuration(10000000LL / fps);
        n++;
        return SUCCEEDED(w->WriteSample(stream, s.Get()));
    }

    bool finalize() {
        if (!w || FAILED(w->Finalize())) return false;
        if (bt709) { w.Reset(); if (!tagBt709(file)) logf("encoder: %s: the BT.709 colour tag could not be written (the file plays, untagged)", file.c_str()); }
        return true;
    }
};

// ---- extra sources (rec_extra): per-source state of the worker: own preroll ring, encoder, NV12 scratch, and the NV12 frame to write next (`last`: the newest picture, black until the first) ----
// GoPro sources keep the WALL CLOCK at a constant frame rate: a picture lands at frame floor((slot time - tRef) * fps); frames the game did not deliver repeat the previous picture at no cost (the ring / snapshot hold (picture, repeat count) entries sharing one NV12 buffer).
const int GP_FILL_SECS = 3;   // one gap is filled with at most this many seconds of repeats (longer stalls: the rest of the gap is dropped, logged once per recording)
struct GEnt { std::shared_ptr<std::vector<uint8_t>> b; long long cnt = 0; };
struct ExState {
    ExtraSpec sp;
    Encoder enc;
    std::string path;
    bool opened = false, failed = false, wasFill = false, blank = false;   // blank: the last picture was all black (logged once per black stretch)
    long n = 0, fills = 0, live = 0;   // live: slots of an external camera inside its armed window in this recording
    std::deque<std::vector<uint8_t>> ring;
    std::vector<std::vector<uint8_t>> snap;
    std::vector<uint8_t> rgba, sq, last;
    PostFxScratch fx;
    int fps = 15;                             // frame rate of this source's mp4 / slot clock (HUD sources: cfg.fps, a GoPro source: gopro_fps)
    size_t cap = 0;                           // preroll ring length of this source = preroll seconds * its own fps
    int ow = 0, oh = 0, srcw = 0, srch = 0;   // mp4 size: the square size for the screen / RT sources; a GoPro source (sp.gp) learns it from its first picture (last stays empty until then); srcw / srch = the whole target
    bool said = false, warned = false, mism = false;   // GoPro: the `rec gopro:` line was written / the too-small warning was / the source size differs from the open mp4 right now
    std::shared_ptr<std::vector<uint8_t>> lastp;   // GoPro: the newest picture as a shared NV12 buffer (x.last is its work copy)
    std::deque<GEnt> gring, gsnap;            // GoPro preroll ring / the snapshot taken at the recording start: pictures with repeat counts, gringN = frames (repeats included) in gring
    long long gringN = 0, tRef = 0, nIdx = 0, dups = 0;   // timeline: tRef = slot time of frame 0 (the first picture), nIdx = frames produced so far, dups = repeats made to hold the wall clock in this recording
    bool tOn = false, stallSaid = false;
    bool cfr = false, hud = false, limSaid = false;   // cfr: the file keeps the wall clock (everything but the external cameras); hud: the HUD file itself; limSaid: the preroll byte limit was reported for this picture size
    long long gringB = 0;                     // bytes of the unique pictures in gring (the GoPro preroll byte limit)
};

}   // namespace (gp_bitrate has external linkage)
static std::atomic<long long> g_gpOut[3];   // GoPro n (1..3): the mp4 size of its latest recording, (w << 32) | h; 0 = not recorded in this session
bool gopro_out_size(int n, int* w, int* h) {
    const long long v = n >= 1 && n <= 3 ? g_gpOut[n - 1].load() : 0;
    if (w) *w = (int)(v >> 32);
    if (h) *h = (int)(v & 0xffffffff);
    return v != 0;
}
int gp_bitrate(int w, int h, int want) {
    if (want > 0) return want;
    static const double P[3] = {518400.0, 921600.0, 2073600.0}, B[3] = {8e6, 12e6, 20e6};   // 960x540, 1280x720, 1920x1080
    double px = (double)w * h, b;
    if (px <= P[0]) b = B[0] * px / P[0];
    else if (px <= P[1]) b = B[0] + (B[1] - B[0]) * (px - P[0]) / (P[1] - P[0]);
    else if (px <= P[2]) b = B[1] + (B[2] - B[1]) * (px - P[1]) / (P[2] - P[1]);
    else b = B[2] * px / P[2];
    return (int)std::min(std::max(b, 1e6), 80e6);
}
namespace {

bool gpFpsOk(int f) { return f == 15 || f == 24 || f == 30 || f == 60; }   // every GoPro file runs its own wall-clock slots (capture_due / gpExpect)
int gpFpsOf(const Config& c) { return gpFpsOk(c.gopro_fps) ? c.gopro_fps : 30; }

// GoPro quality keys: out of range -> the automatic / default value (logged); with gopro_rec = 0 nothing is read or said. init() and gopro_configure() share it.
void gpSanitize(Config& n) {
    if (!n.gopro_rec) return;
    if (n.gopro_bitrate != 0 && (n.gopro_bitrate < 1000000 || n.gopro_bitrate > 80000000)) { logf("gopro_rec: gopro_bitrate %d is outside 1..80 Mbps: automatic", n.gopro_bitrate); n.gopro_bitrate = 0; }
    if (n.gopro_max_height != 0 && (n.gopro_max_height < 240 || n.gopro_max_height > 2160)) { logf("gopro_rec: gopro_max_height %d is outside 0 (no cap) / 240..2160: 0 (no cap, the file is as big as the crop)", n.gopro_max_height); n.gopro_max_height = 0; }
    n.gopro_max_height &= ~1;
    if (!gpFpsOk(n.gopro_fps)) { logf("gopro_rec: gopro_fps %d is not 15 / 24 / 30 / 60: 30", n.gopro_fps); n.gopro_fps = 30; }
    n.gopro_cams = std::min(std::max(n.gopro_cams, 0), 3);
}

// <hud path without extension>-<label><extension>; the HUD name itself never changes
std::string extraPath(const std::string& hud, const std::string& label) {
    size_t dot = hud.find_last_of('.'), sep = hud.find_last_of("\\/");
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) return hud + "-" + label;
    return hud.substr(0, dot) + "-" + label + hud.substr(dot);
}

// One extra source, one frame: picture (convert -> square -> optional frame effects -> NV12 into x.last) or, with no picture / any failure, x.last stays (repeat the previous frame, black before the first).
// Runs as one job of the worker's persistent Jobs pool, in parallel with the HUD frame (at most one pool thread per extra source); if the worker falls behind the 16-frame pool runs dry and slots are dropped.
// A GoPro source: e.px is already the crop; output = the crop's size, both even, at most cfg.gopro_max_height high (scaled down, same aspect; 0 = own size); no square, no effects.
// The size is fixed per mp4: a different one while the encoder is open is skipped (last picture repeated); before the encoder opens the new size replaces the old.
void gpProcess(ExState& x, const ExPx& e, int maxh) {
    int ow = e.w & ~1, oh = e.h & ~1;
    if (maxh > 0 && oh > maxh) { ow = (int)((long long)ow * maxh / oh) & ~1; oh = maxh; }   // maxh 0 = no cap
    if (ow < 2 || oh < 2) { if (!x.warned) { x.warned = true; logf("extra %s: crop %dx%d is too small, skipped", x.sp.label.c_str(), e.w, e.h); } return; }
    if (ow != x.ow || oh != x.oh) {
        if (x.opened) { if (!x.mism) { x.mism = true; logf("extra %s: the source size is %dx%d but the mp4 is %dx%d: repeating the last frame while that lasts, normal frames resume when a %dx%d source is back", x.sp.label.c_str(), ow, oh, x.ow, x.oh, x.ow, x.oh); } return; }   // (wasFill stays true: the slot repeats the previous picture)
        x.ring.clear(); x.snap.clear(); x.gring.clear(); x.gsnap.clear(); x.gringN = 0; x.gringB = 0; x.lastp.reset();   // nothing of the old size may reach the encoder (gringB goes with the ring: a stale byte count would cut every later preroll to one picture)
        x.ow = ow; x.oh = oh; x.said = false; x.limSaid = false;
        x.last.assign((size_t)ow * oh * 3 / 2, 128);
        std::fill(x.last.begin(), x.last.begin() + (size_t)ow * oh, 16);
    }
    if (x.mism) { x.mism = false; logf("extra %s: the source is %dx%d again, the same as the mp4: normal frames resume", x.sp.label.c_str(), ow, oh); }
    x.srcw = e.srcw; x.srch = e.srch;
    x.rgba.resize((size_t)e.w * e.h * 4);
    convertRgba(e.px.data(), e.w, e.h, e.stride, e.fmt, e.gamma, x.rgba.data());
    if (ow == (e.w & ~1) && oh == (e.h & ~1)) {   // no scaling: the crop itself (an odd last row / column dropped)
        x.sq.resize((size_t)ow * oh * 4);
        for (int y = 0; y < oh; y++) memcpy(&x.sq[(size_t)y * ow * 4], &x.rgba[(size_t)y * e.w * 4], (size_t)ow * 4);
    } else resizeRect(x.rgba, e.w, e.h, ow, oh, x.sq);
    toNv12(x.sq.data(), ow, oh, x.last.data(), true);   // GoPro: BT.709 limited range (x.enc.bt709 tags the file the same way)
    x.wasFill = false;
}

void exProcess(ExState& x, const Frame& f, size_t i, const Config& cfg, float t, float gunfire, float buffet) {
    x.wasFill = true;
    if (i >= f.ex.size() || f.ex[i].px.empty()) return;
    try {
        if (x.sp.gp) { gpProcess(x, f.ex[i], cfg.gopro_max_height); return; }
        const ExPx& e = f.ex[i];
        x.rgba.resize((size_t)e.w * e.h * 4);
        convertRgba(e.px.data(), e.w, e.h, e.stride, e.fmt, e.gamma, x.rgba.data());
        {   // a readback that arrives but is all black (the display is off, or the staging copy never landed) would otherwise be a silent black mp4: say so once per stretch, whatever diag is
            const uint32_t* q = (const uint32_t*)x.rgba.data();
            size_t k = 0, n = (size_t)e.w * e.h;
            while (k < n && !(q[k] & 0x00FFFFFFu)) k++;
            if (k < n) x.blank = false;
            else if (!x.blank) { x.blank = true; logf("extra %s: the picture is all black (display off, or the staging copy did not land); logged once per black stretch", x.sp.label.c_str()); }
        }
        resizeSquare(x.rgba, e.w, e.h, cfg.size, x.sq);
        if (cfg.rec_extra_fx && !x.sp.ext) postfx_apply(x.sq.data(), cfg.size, t, gunfire, buffet, x.fx);   // external cameras: original colour, no effects
        toNv12(x.sq.data(), cfg.size, x.last.data());
        x.wasFill = false;
    } catch (...) { logf("extra %s: frame conversion failed, repeating the last frame", x.sp.label.c_str()); }
}

void returnFrame(Frame* f) {
    G& s = g();
    std::lock_guard<std::mutex> l(s.qmu);
    s.freel.push_back(f);
}

// Persistent helper threads for the per-frame conversion jobs of the extra sources (a thread start + join per job is too slow on a CPU-starved machine). Normal priority, except while a GoPro source is active (see procMain, refreshJobs).
struct Jobs {
    std::mutex m;
    std::condition_variable cv, done;
    std::deque<std::function<void()>> q;
    int pending = 0;
    bool quit = false;
    std::vector<std::thread> th;
    int prio = THREAD_PRIORITY_NORMAL;
    Jobs(int n, int prio_) : prio(prio_) {
        for (int i = 0; i < n; i++) {
            try {
                th.emplace_back([this] {
                    SetThreadPriority(GetCurrentThread(), prio);
                    for (;;) {
                        std::function<void()> j;
                        { std::unique_lock<std::mutex> l(m); cv.wait(l, [this] { return quit || !q.empty(); }); if (q.empty()) return; j = std::move(q.front()); q.pop_front(); }
                        try { j(); } catch (...) {}
                        { std::lock_guard<std::mutex> l(m); pending--; }
                        done.notify_all();
                    }
                });
            } catch (...) { break; }   // fewer helpers (or none): the jobs then run on the calling thread
        }
    }
    ~Jobs() { { std::lock_guard<std::mutex> l(m); quit = true; } cv.notify_all(); for (auto& t : th) t.join(); }
    void run(std::vector<std::function<void()>>& js) {   // every job runs once; the last one on the calling thread; returns when all are done
        if (js.empty()) return;
        if (!th.empty() && js.size() > 1) {
            { std::lock_guard<std::mutex> l(m); for (size_t i = 0; i + 1 < js.size(); i++) { q.push_back(js[i]); pending++; } }
            cv.notify_all();
        } else { for (size_t i = 0; i + 1 < js.size(); i++) js[i](); }
        try { js.back()(); } catch (...) { std::unique_lock<std::mutex> l(m); done.wait(l, [this] { return pending == 0; }); throw; }   // the helpers read the caller's locals: wait for them before unwinding
        std::unique_lock<std::mutex> l(m);
        done.wait(l, [this] { return pending == 0; });
    }
};

void (*g_takePendingHook)() = nullptr;   // tests: runs between the epoch check and the lock of takePending (set_take_pending_hook)
const long long GP_RING_TOTAL = 1024ll << 20;   // bytes of unique NV12 pictures ALL GoPro sources together may keep in their preroll rings (shared equally; a ring is cut from the old end)
void blackNv12(ExState& x) {
    if (x.last.empty()) return;
    size_t y = std::min((size_t)x.ow * x.oh, x.last.size());
    std::fill(x.last.begin(), x.last.begin() + y, 16);
    std::fill(x.last.begin() + y, x.last.end(), 128);
}

// The single background thread: raw crop -> resize -> effects -> NV12. Idle frames feed the preroll ring; during a session they go to the encoder.
// EVERY file of a recording keeps the WALL CLOCK at a constant frame rate: frames that did not arrive repeat the previous picture, so the files of one recording have the same length. External cameras (EXT) keep the frame-count clock: they exist only inside their armed window.
void procMain(Config cfg) {
    G& s = g();
    bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    bool mf = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    try {
        auto envNum = [](const char* name) -> long long { char b[32]; DWORD k = GetEnvironmentVariableA(name, b, sizeof b); return k > 0 && k < sizeof b ? atoll(b) : 0; };   // tests only: GC_TEST_WORKER_MS, GC_TEST_GP_RING_KB
        const long long testDelayMs = envNum("GC_TEST_WORKER_MS"), ringTotal = envNum("GC_TEST_GP_RING_KB") > 0 ? envNum("GC_TEST_GP_RING_KB") << 10 : GP_RING_TOTAL;
        std::unique_ptr<Jobs> jobs;   // (a) no extra source (HUD only): no pool at all, the worker keeps the priority it started with
        int jobsN = -2, jobsPrio = THREAD_PRIORITY_NORMAL;   // -2: nothing decided yet (the first refreshJobs logs even the "no pool" answer)
        bool inSess = false;
        long long pn = 0;
        std::string path;
        PostFxScratch fx;
        std::vector<uint8_t> rgba, sq, nv((size_t)cfg.size * cfg.size * 3 / 2);
        ExState hx;   // the HUD file: a source of its own on the same timeline code as the others
        hx.sp.label = "HUD"; hx.hud = hx.cfr = true;
        hx.fps = cfg.fps; hx.cap = (size_t)std::lround(cfg.preroll * hx.fps);   // ~18 MB at 512 px, 3 s, 15 fps
        hx.ow = hx.oh = cfg.size;
        hx.last.assign(nv.size(), 128);
        blackNv12(hx);
        std::vector<ExState> ex;   // rec_extra: empty = every line below that touches it is a no-op
        auto addEx = [&](const ExtraSpec& sp) {
            ex.emplace_back();
            ExState& x = ex.back();
            x.sp = sp;
            x.cfr = !sp.ext;
            x.fps = sp.gp ? gpFpsOf(cfg) : cfg.fps;   // every source keeps its own frame rate: preroll ring, encoder, sample times
            x.cap = (size_t)std::lround(cfg.preroll * x.fps);
            if (sp.gp) return;   // a GoPro source learns its size from the first picture (gpProcess)
            x.ow = x.oh = cfg.size;
            x.last.assign((size_t)cfg.size * cfg.size * 3 / 2, 128);
            std::fill(x.last.begin(), x.last.begin() + (size_t)cfg.size * cfg.size, 16);   // black NV12
        };
        for (auto& sp : all_extras(cfg)) addEx(sp);
        unsigned myEpoch = s.gp_epoch;   // the GoPro layout `ex` was built for
        // Threads follow the active sources: none -> no pool, normal priority; rec_extra / EXT only -> a pool of at most one thread per source at NORMAL priority; at least one GoPro source -> the worker and the pool run ABOVE_NORMAL. One log line per change.
        auto refreshJobs = [&] {
            const int want = (int)std::min(std::min(ex.size(), (size_t)6), (size_t)std::max((int)std::thread::hardware_concurrency() - 1, 0));
            bool gpOn = false;
            for (auto& x : ex) gpOn = gpOn || x.sp.gp;
            const int prio = gpOn ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL;
            const int n = ex.empty() ? -1 : want;   // -1 = no pool
            if (n == jobsN && prio == jobsPrio) return;
            jobsN = n; jobsPrio = prio;
            jobs.reset();
            if (n >= 0) jobs.reset(new Jobs(n, prio));
            SetThreadPriority(GetCurrentThread(), prio);
            logf("worker: %s, priority %s (%zu extra source(s), GoPro %s)", n < 0 ? "no job pool" : ("job pool of " + std::to_string(n) + " thread(s)").c_str(),
                 GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_ABOVE_NORMAL ? "above normal" : GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_NORMAL ? "normal" : "other", ex.size(), gpOn ? "active" : "off");
        };
        refreshJobs();

        auto ringShare = [&]() -> long long { int k = 0; for (auto& x : ex) k += x.sp.gp ? 1 : 0; return ringTotal / std::max(k, 1); };   // bytes one active GoPro source may keep (the total is shared equally)
        // CFR: emit `cnt` copies of picture b into the encoder (session) or the preroll ring (idle)
        auto gpEmit = [&](ExState& x, const std::shared_ptr<std::vector<uint8_t>>& b, long long cnt) {
            if (!b || cnt <= 0) return;
            if (!inSess) {
                if (!x.gring.empty() && x.gring.back().b == b) x.gring.back().cnt += cnt; else { x.gring.push_back({b, cnt}); x.gringB += (long long)b->size(); }
                x.gringN += cnt;
                while (x.gringN > (long long)x.cap && !x.gring.empty()) {   // the ring holds the last `preroll` seconds of the clock, not the last N pictures received
                    long long over = x.gringN - (long long)x.cap;
                    if (x.gring.front().cnt <= over) { x.gringN -= x.gring.front().cnt; x.gringB -= (long long)x.gring.front().b->size(); x.gring.pop_front(); }
                    else { x.gring.front().cnt -= over; x.gringN -= over; }
                }
                while (x.sp.gp && x.gringB > ringShare() && x.gring.size() > 1) { x.gringN -= x.gring.front().cnt; x.gringB -= (long long)x.gring.front().b->size(); x.gring.pop_front(); }   // GoPro: at most ringMax bytes of pictures (repeats cost nothing): the preroll is cut from the old end
                return;
            }
            if (x.failed) return;
            auto fail = [&](const std::string& what) {
                if (x.hud) { logf("%s", what.c_str()); std::lock_guard<std::mutex> l(s.mu); s.rec = false; }
                else logf("extra %s: %s (this source is off for this recording)", x.sp.label.c_str(), what.c_str());
                x.failed = true;
            };
            if (!x.opened) {
                std::string err;
                x.enc.bt709 = x.sp.gp != 0;
                x.enc.gop = x.sp.gp ? 2 * x.fps : GOP;   // GoPro: 2 s of its own frame rate (15 fps -> 30 as before)
                if (x.enc.open(x.path, x.ow, x.oh, x.fps, x.sp.gp ? gp_bitrate(x.ow, x.oh, cfg.gopro_bitrate) : cfg.bitrate, err)) {   // a GoPro file never uses the shared `bitrate`
                    x.opened = true;
                    for (auto& g : x.gsnap) for (long long k = 0; k < g.cnt && !x.failed; k++) { if (!x.enc.write(g.b->data())) fail("WriteSample failed"); else x.n++; }
                    x.gsnap.clear();
                } else fail("encoder open failed: " + err);
            }
            for (long long k = 0; k < cnt && x.opened && !x.failed; k++) { if (x.enc.write(b->data())) x.n++; else fail("WriteSample failed"); }
            if (x.hud) s.frames = x.n;
        };
        // the previous picture holds the frames the clock owes up to frame index `exp`; at most GP_FILL_SECS of them, the rest of the gap is dropped (the file is then shorter than the wall clock by that much)
        auto gpHold = [&](ExState& x, const std::shared_ptr<std::vector<uint8_t>>& prev, long long exp) {
            long long miss = exp - x.nIdx;
            if (miss <= 0) return;
            long long fillN = std::min(miss, (long long)GP_FILL_SECS * x.fps);
            if (miss > fillN && inSess && !x.stallSaid) { x.stallSaid = true; logf("extra %s: the game stalled for %.1f s: %d s of it held as repeated frames, the rest is not in the file (limit per gap)", x.sp.label.c_str(), (double)miss / x.fps, GP_FILL_SECS); }
            gpEmit(x, prev, fillN);
            x.dups += fillN;
            x.nIdx = exp;
        };
        auto gpExpect = [&](ExState& x, long long t) { long long e = (long long)((double)(t - x.tRef) * x.fps / (double)qfreq()); return e < 0 ? 0 : e; };
        auto gpSlot = [&](ExState& x, long long t) {   // one slot of a source: a new picture (x.wasFill false) or a repeat of the last one (no picture arrived), at wall-clock time t
            if (x.last.empty()) return;   // no picture yet: no size, no timeline
            auto prev = x.lastp;
            if (!x.lastp || !x.wasFill) x.lastp = std::make_shared<std::vector<uint8_t>>(x.last);
            if (!x.tOn) { x.tOn = true; x.tRef = t; x.nIdx = 0; }
            if (inSess && !x.said) { x.said = true; if (x.sp.gp) { if (x.sp.gp <= 3) g_gpOut[x.sp.gp - 1].store(((long long)x.ow << 32) | (unsigned)x.oh); logf("rec gopro: %s crop=(%.3f,%.3f,%.3f,%.3f) src=%dx%d out=%dx%d", x.sp.label.c_str(), x.sp.crop[0], x.sp.crop[1], x.sp.crop[2], x.sp.crop[3], x.srcw, x.srch, x.ow, x.oh); } }
            if (x.sp.gp && !x.limSaid) {   // the preroll at this picture size, within the byte limit
                x.limSaid = true;
                double effS = (double)ringShare() / ((double)x.ow * x.oh * 3 / 2 * x.fps);
                if (effS < cfg.preroll) logf("extra %s: pre-roll limited to %.1f s of %g s (%lld MB)", x.sp.label.c_str(), effS, (double)cfg.preroll, ringShare() >> 20);
            }
            if (x.wasFill && inSess) x.fills++;
            long long exp = gpExpect(x, t);
            if (prev) gpHold(x, prev, exp);
            gpEmit(x, x.lastp, 1);
            x.nIdx = std::max(x.nIdx, exp) + 1;
        };
        auto finish = [&] {
            long long tEnd = 0;
            { long long e = s.end_qpc, now = qpc(); tEnd = e > 0 ? std::min(e, now) : now; }   // normal end / timeout: the requested end; stop(): now
            auto holdToEnd = [&](ExState& x) { if (x.cfr && x.opened && !x.failed && x.tOn) gpHold(x, x.lastp, gpExpect(x, tEnd)); };   // the file ends where the recording ended, not where the last picture came
            holdToEnd(hx);
            for (auto& x : ex) holdToEnd(x);
            if (hx.opened) {
                if (!hx.enc.finalize()) logf("Finalize failed: %s", path.c_str());
                else logf("saved %s (%ld frames)", path.c_str(), hx.n);
            } else {
                logf("no frames written for %s", path.c_str());
                DeleteFileW(widen(path).c_str());
            }
            for (auto& x : ex) {
                if (x.opened) {
                    if (!x.enc.finalize()) logf("Finalize failed: %s", x.path.c_str());
                    else if (x.sp.gp) logf("saved %s (%ld frames, %ld repeated / black, %lld held for the wall clock)", x.path.c_str(), x.n, x.fills, x.dups);
                    else logf("saved %s (%ld frames, %ld repeated / black)", x.path.c_str(), x.n, x.fills);
                } else if (!x.sp.ext) {
                    logf("no frames written for %s", x.path.c_str());
                    DeleteFileW(widen(x.path).c_str());
                } else if (x.live > 0) logf("extra %s: armed for %ld slots but no picture ever arrived (render target missing?): no file", x.sp.label.c_str(), x.live);   // an external camera that was never armed in this recording: nothing to say, nothing was created
                x.enc = Encoder();
                x.opened = x.failed = false;
            }
            if (!ex.empty()) {
                std::string sum = "rec done: hud=" + path + "(" + std::to_string(hx.n) + ")";
                for (auto& x : ex) if (!x.sp.ext || x.n > 0) sum += " " + x.sp.label + "=" + x.path + "(" + std::to_string(x.n) + ")";
                logf("%s", sum.c_str());
            }
            hx.enc = Encoder();
            hx.opened = hx.failed = inSess = false;
            s.in_session = false;
        };
        auto endReached = [&](long long t, bool haveFrame) {   // decided under mu so trigger() can still extend
            std::lock_guard<std::mutex> l(s.mu);
            bool done = !s.rec || (haveFrame ? t >= s.end_qpc : qpc() >= s.end_qpc);
            if (done) s.rec = false;
            return done;
        };

        auto syncGp = [&] {   // after a gopro_configure() (accepted only while idle): the GoPro sources are rebuilt from the new settings, their rings / encoders / sizes start empty
            if (inSess || s.gp_epoch == myEpoch) return;
            {
                std::lock_guard<std::mutex> l(s.mu);
                cfg.gopro_rec = s.cfg.gopro_rec; cfg.gopro_cams = s.cfg.gopro_cams; cfg.gopro_fps = s.cfg.gopro_fps; cfg.gopro_max_height = s.cfg.gopro_max_height; cfg.gopro_bitrate = s.cfg.gopro_bitrate;
                memcpy(cfg.gp_crop, s.cfg.gp_crop, sizeof cfg.gp_crop);
                myEpoch = s.gp_epoch;
            }
            ex.erase(std::remove_if(ex.begin(), ex.end(), [](const ExState& x) { return x.sp.gp != 0; }), ex.end());
            for (auto& sp : all_extras(cfg)) if (sp.gp) addEx(sp);
            refreshJobs();
        };
        auto resetTimeline = [&](ExState& x) {   // preroll = 0: a recording starts from its first picture, nothing of the idle time between two recordings (nor the last picture of the previous one) belongs to it
            x.tOn = false; x.lastp.reset(); x.nIdx = 0; x.tRef = 0; x.stallSaid = false;
            blackNv12(x);
        };
        auto takePending = [&] {
            if (inSess) return;
            for (;;) {
                syncGp();
                if (g_takePendingHook) g_takePendingHook();
                std::lock_guard<std::mutex> l(s.mu);
                if (!s.start_pending) return;
                if (s.gp_epoch != myEpoch) continue;   // configure + trigger landed between the check in syncGp and the lock: the GoPro list is stale, rebuild it (the lock is released at the end of this pass)
                s.start_pending = false;
                path = s.path;
                inSess = true; s.in_session = true;
                hx.path = path;
                hx.n = hx.fills = 0; hx.dups = 0; hx.stallSaid = false; hx.said = false;
                hx.gsnap = std::move(hx.gring); hx.gring.clear(); hx.gringN = 0; hx.gringB = 0;
                if (!s.cap_on) resetTimeline(hx);
                if (!ex.empty()) {
                    std::string outs = "rec outputs: hud=" + path;
                    for (auto& x : ex) {
                        x.path = extraPath(path, x.sp.label);
                        x.n = x.fills = x.live = 0; x.warned = x.mism = x.said = false; x.dups = 0; x.stallSaid = false;
                        x.snap.assign(std::make_move_iterator(x.ring.begin()), std::make_move_iterator(x.ring.end()));
                        x.ring.clear();
                        x.gsnap = std::move(x.gring); x.gring.clear(); x.gringN = 0; x.gringB = 0;   // the timeline (tRef, nIdx) just goes on, unless there is no preroll (nothing runs between two recordings)
                        if (x.cfr && !s.cap_on) resetTimeline(x);
                        if (!x.sp.ext) outs += " " + x.sp.label + "=" + x.path;   // an external camera's file exists only when a release armed it
                    }
                    logf("%s", outs.c_str());
                }
                return;
            }
        };

        while (!s.quit) {
            takePending();
            Frame* f = nullptr;
            {
                std::unique_lock<std::mutex> ql(s.qmu);
                s.qcv.wait_for(ql, std::chrono::milliseconds(30), [&] { return !s.q.empty() || s.quit; });
                if (!s.q.empty()) { f = s.q.front(); s.q.pop_front(); }
            }
            if (f) takePending();   // trigger() may have landed while we waited; this frame then belongs to the new session
            if (!f) {
                if (inSess) {
                    bool empty;
                    { std::lock_guard<std::mutex> ql(s.qmu); empty = s.q.empty(); }
                    if (empty && endReached(0, false)) finish();
                }
                continue;
            }
            if (inSess && endReached(f->t, true)) finish();   // frame belongs after the session: it goes to the ring below
            syncGp();   // idle only
            const bool hudf = f->hud;   // false = a GoPro-only slot: no HUD picture, only the sources that are due in it
            const long long hudT = f->st ? f->st : f->t;   // slot time of the HUD picture (the issue time of its copy; the time of the readback when nothing recorded it)
            bool sk[SKN] = {};   // not due in this slot / external camera outside its armed window: this slot is no frame for that source at all (read before the frame goes back to the pool)
            for (size_t i = 0; i < ex.size() && i < SKN; i++) sk[i] = i < f->ex.size() && f->ex[i].skip;
            if (f->epoch != myEpoch) for (size_t i = 0; i < ex.size() && i < SKN; i++) sk[i] = sk[i] || ex[i].sp.gp;   // queued under another GoPro layout (before / after a gopro_configure): no GoPro picture of it is used
            long long gt[SKN] = {};   // slot time of each source's picture (GoPro: wall-clock position of this slot)
            for (size_t i = 0; i < ex.size() && i < SKN; i++) gt[i] = i < f->ex.size() && f->ex[i].t ? f->ex[i].t : f->t;
            float xt = std::fmod((float)pn / cfg.fps, 512.0f), xg = s.fx_g, xb = s.fx_b;   // function scope: the jobs below read them by reference until they are done
            std::vector<std::function<void()>> js;   // rec_extra: one conversion job per extra source + the HUD picture, all done before the frame goes back to the pool
            for (size_t i = 0; i < ex.size(); i++) {
                if (i < SKN && sk[i]) continue;
                js.push_back([&, i] { exProcess(ex[i], *f, i, cfg, xt, xg, xb); });
            }
            if (hudf) {
                js.push_back([&] {
                    toRgba(*f, rgba);
                    resizeSquare(rgba, f->w, f->h, cfg.size, sq);
                    if (cfg.post_fx) postfx_apply(sq.data(), cfg.size, xt, xg, xb, fx);
                    toNv12(sq.data(), cfg.size, nv.data());
                });
                pn++;
            }
            if (jobs) jobs->run(js); else for (auto& j : js) j();
            if (testDelayMs > 0) Sleep((DWORD)testDelayMs);   // tests: a slow worker
            returnFrame(f);
            if (hudf) { hx.last = nv; hx.wasFill = false; gpSlot(hx, hudT); }
            for (size_t xi = 0; xi < ex.size(); xi++) {   // every source gets exactly one slot per frame that is due for it (an external camera: only inside its armed window)
                auto& x = ex[xi];
                if (xi < SKN && sk[xi]) continue;
                if (x.cfr) { gpSlot(x, xi < SKN ? gt[xi] : qpc()); continue; }
                if (inSess) {   // EXT: frame-count clock, no preroll (it was not rendering before the release)
                    x.live++;
                    if (!x.opened && !x.failed && x.wasFill) continue;   // its file starts with the first real picture
                    if (x.last.empty()) continue;
                    if (x.wasFill) x.fills++;
                    if (!x.failed && !x.opened) {
                        std::string err;
                        x.enc.bt709 = false;
                        x.enc.gop = GOP;
                        if (x.enc.open(x.path, x.ow, x.oh, x.fps, cfg.bitrate, err)) {
                            x.opened = true;
                            for (auto& p : x.snap) { if (!x.enc.write(p.data())) { x.failed = true; break; } x.n++; }
                            x.snap.clear();
                        } else { logf("extra %s: encoder open failed: %s (this source is off for this recording)", x.sp.label.c_str(), err.c_str()); x.failed = true; }
                    }
                    if (!x.failed && x.opened) { if (x.enc.write(x.last.data())) x.n++; else { logf("extra %s: WriteSample failed (this source is off for this recording)", x.sp.label.c_str()); x.failed = true; } }
                }
            }
        }
        if (inSess) finish();
    } catch (...) {
        logf("worker exception");
        s.rec = false;
        s.in_session = false;
    }
    if (mf) MFShutdown();
    if (com) CoUninitialize();
}

void stopProc() {
    G& s = g();
    s.quit = true;
    s.qcv.notify_all();
    if (s.proc.joinable()) s.proc.join();
}

}  // namespace

void convert_rgba(const uint8_t* src, int w, int h, int pitch, int fmt, float gamma, uint8_t* out) { convertRgba(src, w, h, pitch, fmt, gamma, out); }

std::vector<ExtraSpec> parse_extras(const std::string& list, bool say) {
    std::vector<ExtraSpec> out;
    auto trim = [](std::string& t) { t.erase(0, t.find_first_not_of(" \t\r\n")); t.erase(t.find_last_not_of(" \t\r\n") + 1); };
    if (list == "none") return out;
    for (size_t i = 0, j; i <= list.size(); i = j + 1) {
        j = list.find(',', i);
        if (j == std::string::npos) j = list.size();
        std::string item = list.substr(i, j - i), rt = item, label;
        size_t c = item.find(':');
        if (c != std::string::npos) { rt = item.substr(0, c); label = item.substr(c + 1); }
        trim(rt); trim(label);
        if (rt.empty()) continue;
        if (label.empty()) label = rt;
        for (auto& ch : label) if ((unsigned char)ch < 32 || std::strchr("\\/:*?\"<>|", ch)) ch = '_';   // the label becomes part of a file name
        bool dup = false;
        for (auto& e : out) dup = dup || e.label == label;
        if (dup || out.size() >= (size_t)MAX_EXTRA) { if (say) logf("rec_extra: '%s' ignored (%s)", item.c_str(), dup ? "duplicate label" : "more than 6 sources"); continue; }
        out.push_back({rt, label});
    }
    return out;
}
static bool gopro_crop_ok(const float* c) { return c[0] >= 0 && c[0] < c[2] && c[2] <= 1 && c[1] >= 0 && c[1] < c[3] && c[3] <= 1; }   // false for NaN too
std::vector<ExtraSpec> all_extras(const Config& c) {
    std::vector<ExtraSpec> v = parse_extras(c.rec_extra);
    static const char* RT[2] = {"mfd9", "mfd10"};
    for (int i = 0; i < c.strike_on && i < 2; i++) {
        std::string l = "EXT" + std::to_string(i + 1);
        bool dup = false;
        for (auto& e : v) dup = dup || e.label == l;
        if (!dup) { ExtraSpec s; s.rt = RT[i]; s.label = l; s.ext = i + 1; v.push_back(s); }
    }
    for (int i = 0; c.gopro_rec && i < std::min(std::max(c.gopro_cams, 0), 3); i++) {   // GP1..GPn: crops of the screen target (gopro_crop_ok: an invalid one is left out, init() says so)
        std::string l = "GP" + std::to_string(i + 1);
        bool dup = false;
        for (auto& e : v) dup = dup || e.label == l;
        if (dup || !gopro_crop_ok(c.gp_crop[i])) continue;
        ExtraSpec s; s.rt = "screenColorBuffer"; s.label = l; s.gp = i + 1;
        for (int k = 0; k < 4; k++) s.crop[k] = c.gp_crop[i][k];
        v.push_back(s);
    }
    return v;
}
static std::atomic<bool> g_diag{false};
// test override: GUNCAM_DIAG=1 turns diag on before any hook sent the ini value; in the game the variable is absent and diag stays off until the ini says otherwise
static const bool g_diagEnv = [] { char b[4]; if (GetEnvironmentVariableA("GUNCAM_DIAG", b, sizeof b) && b[0] == '1') g_diag = true; return true; }();
void set_diag(bool on) { g_diag = on; }
bool diag() { return g_diag; }
// flicker experiment `logmute`: while on, logf returns before touching the file (except "flicker:" lines). The two counters are what the diag frame-time line reports (log_stats_take).
static std::atomic<bool> g_logMute{false};
static std::atomic<unsigned> g_logLines{0};
static std::atomic<long long> g_logTicks{0};
bool log_mute_exempt(const char* msg) { return msg && (strncmp(msg, "flicker:", 8) == 0 || strstr(msg, "exception") || strstr(msg, "disabled")); }   // fault lines must survive a muted log
bool log_mute(int on) {
    if (on != 0 && on != 1) return false;
    if (on) logf("flicker: logmute 1: every log line that does not start with 'flicker:' is dropped from now on");
    g_logMute.store(on == 1);
    if (!on) logf("flicker: logmute 0: logging is back");
    return true;
}
void log_stats_take(unsigned* lines, double* ms) {
    static const double perMs = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return (double)q.QuadPart / 1000.0; }();
    if (lines) *lines = g_logLines.exchange(0);
    const long long t = g_logTicks.exchange(0);
    if (ms) *ms = (double)t / perMs;
}
namespace {
struct LogTimer {   // one logf line = one count + its QPC time (the mutex wait and the fopen / fclose are the stall we are after); only while diag is on (nothing is measured otherwise)
    LARGE_INTEGER t0;
    bool on;
    LogTimer() : on(diag()) { if (on) QueryPerformanceCounter(&t0); }
    ~LogTimer() { if (!on) return; LARGE_INTEGER t1; QueryPerformanceCounter(&t1); g_logLines.fetch_add(1, std::memory_order_relaxed); g_logTicks.fetch_add(t1.QuadPart - t0.QuadPart, std::memory_order_relaxed); }
};
}  // namespace
void logf(const char* fmt, ...) {
    G& s = g();
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (g_logMute.load(std::memory_order_relaxed) && !log_mute_exempt(msg)) return;
    LogTimer lt0;
    std::lock_guard<std::mutex> l(s.logmu);
    if (s.logpath.empty()) s.logpath = defaultLogPath();
    if (s.logpath.empty()) { fprintf(stderr, "[guncam] %s\n", msg); return; }
    FILE* fp = nullptr;
    static bool locked = false;   // latch: a log that stays locked costs the retries once, not per line (render thread)
    errno_t e = _wfopen_s(&fp, widen(s.logpath).c_str(), L"ab");
    for (int k = 0; e == EACCES && !locked && k < 4; k++) { Sleep(1); e = _wfopen_s(&fp, widen(s.logpath).c_str(), L"ab"); }   // a scanner holds the file for a moment
    locked = e == EACCES;
    if (e != 0 || !fp) return;
    time_t t = time(nullptr);
    tm lt;
    localtime_s(&lt, &t);
    fprintf(fp, "%04d-%02d-%02d %02d:%02d:%02d %s\n", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec, msg);
    fclose(fp);
}

void set_take_pending_hook(void (*h)()) { g_takePendingHook = h; }

void set_log_path(const std::string& path) {
    G& s = g();
    std::lock_guard<std::mutex> l(s.logmu);
    s.logpath = path;
}

bool init(const Config& c, std::string& err) {
    G& s = g();
    {
        std::lock_guard<std::mutex> l(s.mu);
        if (s.rec) { err = "busy: recording"; return false; }
    }
    stopProc();   // re-init: restart the processing thread with the new config
    std::lock_guard<std::mutex> l(s.mu);
    Config n = c;
    n.size = std::min(std::max(n.size, 64), 1024) & ~1;
    n.fps = std::min(std::max(n.fps, 1), 60);
    n.bitrate = std::max(n.bitrate, 100000);
    n.cx = std::min(std::max(n.cx, 0.0f), 1.0f); n.cy = std::min(std::max(n.cy, 0.0f), 1.0f);
    n.ch = std::min(std::max(n.ch, 0.05f), 1.0f);
    n.preroll = std::min(std::max(n.preroll, 0.0f), 10.0f);
    gpSanitize(n);   // GoPro quality keys (nothing is read or said with gopro_rec = 0)
    if (!n.log_path.empty()) { std::lock_guard<std::mutex> ll(s.logmu); s.logpath = n.log_path; }
    s.cfg = n;
    s.fps = n.fps;
    s.cap_on = n.preroll > 0;
    s.inited = true;
    s.quit = false;
    s.next_due = 0;
    s.gp_fps = gopro_fps_eff(n); s.gp_next_due = 0;
    try { s.proc = std::thread(procMain, n); }
    catch (...) { s.inited = false; s.cap_on = false; err = "thread start failed"; return false; }
    campr_ext_configure(n.strike_on);   // inert (and silent) at 0
    logf("init size=%d fps=%d bitrate=%d crop=(%.2f,%.2f,%.2f) post_fx=%d%s preroll=%.1f", n.size, n.fps, n.bitrate, n.cx, n.cy, n.ch, n.post_fx, kPostFxBuilt ? "" : " (no post-fx extension in this build)", n.preroll);
    if (!kPostFxBuilt && n.post_fx && diag()) logf("post_fx = 1 ignored: this build has no post-fx extension");
    if (!parse_extras(n.rec_extra, true).empty()) {
        std::string d;
        for (auto& e : parse_extras(n.rec_extra)) d += (d.empty() ? "" : " ") + e.label + "=" + e.rt;
        logf("rec_extra: %s (fx=%d); one mp4 per source next to the HUD one, same fps slots", d.c_str(), n.rec_extra_fx);
    }
    if (n.gopro_rec) {   // nothing is logged with gopro_rec = 0
        for (int i = 0; i < n.gopro_cams; i++) {
            const float* k = n.gp_crop[i];
            if (gopro_crop_ok(k)) logf("gopro_rec: GP%d = crop (%.3f,%.3f,%.3f,%.3f) of screenColorBuffer -> <hud name>-GP%d.mp4, own gopro_fps = %d slots, preroll", i + 1, k[0], k[1], k[2], k[3], i + 1, n.gopro_fps);
            else logf("gopro_rec: GP%d crop (%g,%g,%g,%g) is not valid (need 0 <= x0 < x1 <= 1 and 0 <= y0 < y1 <= 1): GP%d is off", i + 1, k[0], k[1], k[2], k[3], i + 1);
        }
    }
    return true;
}

Config config() { G& s = g(); std::lock_guard<std::mutex> l(s.mu); return s.cfg; }

int gopro_fps_eff(const Config& c) {
    for (auto& e : all_extras(c)) if (e.gp) return gpFpsOf(c);
    return 0;
}
unsigned gopro_epoch() { return g().gp_epoch; }
bool tag_bt709(const std::string& path, long long* bytes_read) { return tagBt709(path, bytes_read); }

// Live GoPro settings: only while nothing records (a running recording keeps what it started with). Worker and render thread notice the new epoch and rebuild their GoPro source lists.
bool gopro_configure(const Config& in, std::string& why) {
    G& s = g();
    std::lock_guard<std::mutex> l(s.mu);
    if (!s.inited) { why = "not initialised"; return false; }
    if (s.rec || s.start_pending || s.in_session) { why = "a recording is running"; return false; }
    Config n = s.cfg;
    n.gopro_rec = in.gopro_rec; n.gopro_cams = in.gopro_cams; n.gopro_fps = in.gopro_fps; n.gopro_max_height = in.gopro_max_height; n.gopro_bitrate = in.gopro_bitrate;
    memcpy(n.gp_crop, in.gp_crop, sizeof n.gp_crop);
    gpSanitize(n);
    s.cfg = n;
    s.gp_fps = gopro_fps_eff(n); s.gp_next_due = 0;
    s.gp_epoch++;
    if (n.gopro_rec) logf("gopro live: gopro_rec=1 gopro_cams=%d gopro_fps=%d gopro_max_height=%d gopro_bitrate=%d (0 = automatic) from the next recording", n.gopro_cams, n.gopro_fps, n.gopro_max_height, n.gopro_bitrate);
    else logf("gopro live: gopro_rec=0, no GoPro files from the next recording");
    return true;
}

void set_fx(float gunfire, float buffet) { G& s = g(); s.fx_g = sat(gunfire); s.fx_b = sat(buffet); }

bool trigger(const std::string& path, double seconds, std::string& err) {
    G& s = g();
    long long end = qpc() + (long long)(std::max(seconds, 0.1) * qfreq());
    std::lock_guard<std::mutex> l(s.mu);
    if (!s.inited) { err = "not initialised"; return false; }
    if (s.rec) { if (end > s.end_qpc) s.end_qpc = end; return true; }
    if (path.empty()) { err = "empty path"; return false; }
    makeParentDirs(path);
    s.path = path;
    s.frames = 0;
    s.end_qpc = end;
    if (!s.cap_on) { s.next_due = 0; s.gp_next_due = 0; s.xq_reset = true; }
    s.start_pending = true;   // the processing thread picks it up (prefixing the preroll ring)
    s.rec = true;
    logf("rec start %s (%.1fs)", path.c_str(), seconds);
    return true;
}

void stop() {
    G& s = g();
    {
        std::lock_guard<std::mutex> l(s.mu);
        if (s.start_pending) { s.start_pending = false; s.rec = false; }
        else if (s.rec) s.end_qpc = 0;
    }
    s.qcv.notify_all();
    for (int i = 0; i < 1000 && (s.in_session || s.start_pending); i++) Sleep(5);
}

Status status() {
    G& s = g();
    return {s.rec.load(), s.frames.load(), [&] { std::lock_guard<std::mutex> l(s.mu); return s.path; }()};
}

void shutdown() {
    hud_reset();   // mission over, the cycle starts again with the next F-16C mission
    hook_remove();
    stop();
    stopProc();
    G& s = g();
    std::lock_guard<std::mutex> l(s.mu);
    s.inited = false;
    s.cap_on = false;
}

bool capturing() { G& s = g(); return s.rec.load(std::memory_order_relaxed) || s.cap_on.load(std::memory_order_relaxed); }

// Two slot clocks: the HUD clock (fps) grants capture_due() on its slots only; a GoPro source rides the HUD slots when gopro_fps == fps, else it has its own clock: a slot due for GoPro only copies the GoPro source(s) (carrier slot) and returns false, so the caller does no HUD copy. Sources not due in a slot are not copied.
bool take_restart() { return g().xq_reset.exchange(false); }

bool capture_due() {
    G& s = g();
    if (!capturing()) return false;
    extras_flush();   // carrier slots of earlier Presents whose copy has landed (no-op without GoPro)
    long long now = qpc(), end = s.end_qpc, due = s.next_due, per = qfreq() / s.fps;
    if (!s.cap_on && now >= end) return false;
    bool hud = now >= due;
    if (hud) s.next_due = (due == 0 || now - due > per) ? now + per : due + per;
    bool gp = false;
    int gf = s.gp_fps;
    if (gf > 0) {
        if (gf == s.fps) gp = hud;
        else if (now >= s.gp_next_due) {
            long long gdue = s.gp_next_due, gper = qfreq() / gf;
            s.gp_next_due = (gdue == 0 || now - gdue > gper) ? now + gper : gdue + gper;
            gp = true;
        }
    }
    if (!hud && !gp) return false;
    extras_issue(hud, gp);   // rec_extra: the same slot, one copy per extra source that is due in it (no-op without any)
    return hud;
}

Frame* acquire(int w, int h, int fmt, int stride) {
    G& s = g();
    Frame* f;
    {
        std::lock_guard<std::mutex> l(s.qmu);
        if (s.freel.empty()) { extras_drop(); return nullptr; }
        f = s.freel.back();
        s.freel.pop_back();
    }
    f->w = w; f->h = h; f->fmt = fmt; f->stride = stride; f->t = qpc(); f->st = 0; f->gamma = 1.0f; f->hud = true; f->epoch = s.gp_epoch;
    for (auto& e : f->ex) { e.px.clear(); e.skip = false; }   // pooled frame: no stale extra pictures
    f->px.resize((size_t)stride * h);
    return f;
}

Frame* acquire_carrier() {
    G& s = g();
    Frame* f;
    {
        std::lock_guard<std::mutex> l(s.qmu);
        if (s.freel.size() <= POOL_HUD_RESERVE) return nullptr;   // the last frames are the HUD's: a GoPro-only slot that finds the pool low is lost (the wall clock repeats the previous picture), the HUD file never loses a frame to it
        f = s.freel.back();
        s.freel.pop_back();
    }
    f->w = f->h = f->stride = f->fmt = 0; f->t = qpc(); f->st = 0; f->gamma = 1.0f; f->hud = false; f->epoch = s.gp_epoch;
    f->px.clear();
    for (auto& e : f->ex) { e.px.clear(); e.skip = false; }
    return f;
}

void submit_carrier(Frame* f) {
    G& s = g();
    {
        std::lock_guard<std::mutex> l(s.qmu);
        s.q.push_back(f);
    }
    s.qcv.notify_one();
}

void submit(Frame* f) {
    G& s = g();
    extras_attach(f);   // rec_extra: this frame's slot of every extra source (no-op without any)
    {
        std::lock_guard<std::mutex> l(s.qmu);
        s.q.push_back(f);
    }
    s.qcv.notify_one();
}

}  // namespace gc
