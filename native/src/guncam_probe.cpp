// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// Render-target probe: reads the engine's named render targets (resolved by export name and cross-checked; any mismatch -> probe_start fails and nothing is patched).
// Render thread only (the Present hook): copy a target into our own staging texture, Map(DO_NOT_WAIT) a few Presents later, then a detached thread converts to BGRA8 and writes the PNG with WIC. A vtable hook only notes names.
#include "guncam.h"
#include <windows.h>
#include <shlobj.h>
#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace gc {
namespace {

struct EdPtr { void* p; };
typedef EdPtr* (*GetRtFn)(void* self, EdPtr* out, const char* name);
typedef bool (*ExistsFn)(void* self, const char* name);

const int SLOT_GET_RT = 46;
const int MAX_SEEN = 256, MAX_SAVE = 16, MAP_AFTER = 3, MAX_FILES = 400;   // MAX_SAVE per cycle, MAX_FILES per session (disk)

struct Pend { std::string name; ComPtr<ID3D11Texture2D> stg; ComPtr<ID3D11DeviceContext> ctx; int age = 0; bool crc = false; int hudTag = -1; std::string tag; std::string outPath; int maxpx = 0; bool hasCrop = false; float crop[4] = {0, 0, 1, 1}; };   // crc: hashed + logged instead of saved as PNG; hudTag: HUD variant the frame was issued in; tag: PNG name part

struct P {
    std::atomic<bool> active{false}, faulted{false};
    std::atomic<long> inflight{0};
    void* api = nullptr;
    void** var = nullptr;
    void** vt = nullptr;
    GetRtFn orig = nullptr;
    ExistsFn exists = nullptr;
    HMODULE backend = nullptr;
    std::string dir;
    std::vector<std::string> want, watch;   // want = saved as PNG; watch = size only
    ULONGLONG next = 0, period = 5000;
    bool dump = true;                    // false = never write a PNG (also not the HUD-cycle ones)
    std::mutex mu;                       // seen / state
    std::set<std::string> seen;
    std::map<std::string, int> state;    // 0 unknown, 1 logged absent, 2 logged present
    std::vector<Pend> pend;
    long saved = 0;
    std::string crcName;                 // rt_crc: hashed every crcPeriod ms
    ULONGLONG nextCrc = 0, crcPeriod = 1000;
    std::map<std::string, uint32_t> lastCrc;
    int crcState = 0;                    // 0 unknown, 1 logged absent
    std::string recName;                 // the recorder's target: its PNGs get rt_gamma too, so a PNG looks like the mp4
    float gamma = 1.0f;
};
P& p() { static P* x = new P; return *x; }

std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n : 1, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    w.resize(n > 0 ? n - 1 : 0);
    return w;
}

bool startsWith(const std::string& s, const char* pre) { return s.compare(0, strlen(pre), pre) == 0; }

bool inModule(HMODULE m, const void* a) {
    auto* dos = (const IMAGE_DOS_HEADER*)m;
    auto* nt = (const IMAGE_NT_HEADERS*)((const char*)m + dos->e_lfanew);
    return (const char*)a >= (const char*)m && (const char*)a < (const char*)m + nt->OptionalHeader.SizeOfImage;
}

// ---- name hook ----
void note(const char* name, bool found) {
    P& s = p();
    if (!name) return;
    char key[160];
    strncpy_s(key, name, _TRUNCATE);
    std::lock_guard<std::mutex> l(s.mu);
    if (s.seen.size() >= MAX_SEEN) return;
    std::string k = std::string(key) + (found ? "|1" : "|0");
    if (s.seen.insert(k).second) logf("engine asked for render target '%s' -> %s", key, found ? "found" : "not found");
}

EdPtr* HkGetRt(void* self, EdPtr* out, const char* name) {
    P& s = p();
    s.inflight++;
    EdPtr* r = s.orig(self, out, name);
    __try { note(name, out && out->p); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    s.inflight--;
    return r;
}

void release(void* itex) {
    if (!itex) return;
    long* rc = (long*)((char*)itex + 8);
    if (InterlockedDecrement(rc) == 0) {
        void** vt = *(void***)itex;
        ((void (*)(void*))vt[0x78 / 8])(itex);
    }
}

// ---- CRC32 (IEEE, reflected) ----
uint32_t crcTable(int i) {
    static uint32_t t[256];
    static bool made = false;
    if (!made) { for (uint32_t n = 0; n < 256; n++) { uint32_t c = n; for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[n] = c; } made = true; }
    return t[i];
}

// ---- pixel conversion: gc::convert_rgba (guncam_core.cpp) is the only converter; the recorder and the PNG dump share it ----
// DXGI format -> gc::Fmt, -1 = not handled
int frameFmt(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS: return F_RGBA8;
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS: return F_BGRA8;
        case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS: return F_RGB10A2;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_TYPELESS: return F_RGBA16F;
        case DXGI_FORMAT_R11G11B10_FLOAT: return F_R11G11B10;
        default: return -1;
    }
}
// colour of the screen target (GoPro mp4s and its preview PNG): UNORM formats already hold display values, so rt_gamma must not touch them; float formats keep the rt_gamma path
float screenGamma(int fmt, float g) { return (fmt == F_RGBA8 || fmt == F_BGRA8 || fmt == F_RGB10A2) ? 1.0f : g; }

bool toBgra(const uint8_t* src, int w, int h, int pitch, int dxgi, float gamma, std::vector<uint8_t>& out, std::string& err) {
    int fmt = frameFmt((DXGI_FORMAT)dxgi);
    if (fmt < 0) { char b[48]; sprintf_s(b, "unsupported format %d", dxgi); err = b; return false; }
    out.resize((size_t)w * h * 4);
    convert_rgba(src, w, h, pitch, fmt, gamma, out.data());
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) std::swap(out[i * 4], out[i * 4 + 2]);   // RGBA -> BGRA for WIC
    return true;
}

bool writePng(const std::wstring& path, const uint8_t* bgra, int w, int h, std::string& err) {
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    {
        ComPtr<IWICImagingFactory> f; ComPtr<IWICStream> st; ComPtr<IWICBitmapEncoder> enc; ComPtr<IWICBitmapFrameEncode> fr; ComPtr<IPropertyBag2> pb;
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
        if (SUCCEEDED(hr)) hr = f->CreateStream(&st);
        if (SUCCEEDED(hr)) hr = st->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
        if (SUCCEEDED(hr)) hr = f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
        if (SUCCEEDED(hr)) hr = enc->Initialize(st.Get(), WICBitmapEncoderNoCache);
        if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&fr, &pb);
        if (SUCCEEDED(hr)) hr = fr->Initialize(pb.Get());
        if (SUCCEEDED(hr)) hr = fr->SetSize(w, h);
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(hr)) hr = fr->SetPixelFormat(&pf);
        if (SUCCEEDED(hr)) hr = fr->WritePixels(h, w * 4, (UINT)((size_t)w * h * 4), const_cast<BYTE*>(bgra));
        if (SUCCEEDED(hr)) hr = fr->Commit();
        if (SUCCEEDED(hr)) hr = enc->Commit();
        if (SUCCEEDED(hr)) ok = true; else { char b[48]; sprintf_s(b, "WIC 0x%08lX", hr); err = b; }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

void makeDirs(const std::wstring& dir) { SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr); }

// ---- preview (campr): PNG of an RT or of the test picture, long side <= maxpx, written to path.tmp then renamed ----
void boxScale(const uint8_t* src, int w, int h, int nw, int nh, std::vector<uint8_t>& out) {   // RGBA8, area average
    out.resize((size_t)nw * nh * 4);
    for (int y = 0; y < nh; y++) {
        int y0 = (int)((long long)y * h / nh), y1 = std::max(y0 + 1, (int)((long long)(y + 1) * h / nh));
        for (int x = 0; x < nw; x++) {
            int x0 = (int)((long long)x * w / nw), x1 = std::max(x0 + 1, (int)((long long)(x + 1) * w / nw));
            unsigned acc[4] = {0, 0, 0, 0}, n = 0;
            for (int yy = y0; yy < y1 && yy < h; yy++)
                for (int xx = x0; xx < x1 && xx < w; xx++) { const uint8_t* q = src + ((size_t)yy * w + xx) * 4; for (int c = 0; c < 4; c++) acc[c] += q[c]; n++; }
            for (int c = 0; c < 4; c++) out[((size_t)y * nw + x) * 4 + c] = (uint8_t)(n ? acc[c] / n : 0);
        }
    }
}
// cut the normalised rectangle c = x0 y0 x1 y1 (0..1 of the picture, origin top left, already validated) out of an RGBA8 picture; w / h become the cut's size (at least 1 x 1)
void cropRgba(std::vector<uint8_t>& px, int& w, int& h, const float* c) {
    int x0 = std::min(w - 1, (int)(c[0] * w + 0.5f)), y0 = std::min(h - 1, (int)(c[1] * h + 0.5f));
    int x1 = std::min(w, std::max(x0 + 1, (int)(c[2] * w + 0.5f))), y1 = std::min(h, std::max(y0 + 1, (int)(c[3] * h + 0.5f)));
    std::vector<uint8_t> o((size_t)(x1 - x0) * (y1 - y0) * 4);
    for (int y = y0; y < y1; y++) memcpy(&o[(size_t)(y - y0) * (x1 - x0) * 4], &px[((size_t)y * w + x0) * 4], (size_t)(x1 - x0) * 4);
    px.swap(o);
    w = x1 - x0; h = y1 - y0;
}
void previewWrite(const std::string& path, std::vector<uint8_t>& rgba, int w, int h) {   // rgba -> BGRA in place, then tmp + rename
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) std::swap(rgba[i * 4], rgba[i * 4 + 2]);
    std::wstring wp = widen(path), tmp = wp + L".tmp";
    size_t k = wp.find_last_of(L"\\/");
    if (k != std::wstring::npos) makeDirs(wp.substr(0, k));
    std::string err;
    if (writePng(tmp, rgba.data(), w, h, err) && MoveFileExW(tmp.c_str(), wp.c_str(), MOVEFILE_REPLACE_EXISTING)) logf("preview saved %s (%dx%d)", path.c_str(), w, h);
    else {   // fail-open: log the absolute path that was tried
        wchar_t full[2 * MAX_PATH];
        DWORD fn = GetFullPathNameW(wp.c_str(), 2 * MAX_PATH, full, nullptr);
        char abs8[4 * MAX_PATH] = "";
        if (fn > 0 && fn < 2 * MAX_PATH) WideCharToMultiByte(CP_UTF8, 0, full, -1, abs8, sizeof abs8, nullptr, nullptr);
        logf("preview save failed %s: %s", abs8[0] ? abs8 : path.c_str(), err.empty() ? "rename failed" : err.c_str());
        DeleteFileW(tmp.c_str());
    }
}
void previewSave(const std::string& path, const uint8_t* src, int w, int h, int pitch, int dxgi, float gamma, int maxpx, const float* crop) {   // detached thread; crop = 4 floats or nullptr (whole picture)
    try {
        int fmt = frameFmt((DXGI_FORMAT)dxgi);
        if (fmt < 0) { logf("preview save failed %s: unsupported format %d", path.c_str(), dxgi); return; }
        std::vector<uint8_t> rgba((size_t)w * h * 4), out;
        convert_rgba(src, w, h, pitch, fmt, gamma, rgba.data());
        if (crop) cropRgba(rgba, w, h, crop);   // the cut is shrunk afterwards, below: the cut's aspect ratio is kept
        int nw = w, nh = h, big = std::max(w, h);
        if (maxpx > 0 && big > maxpx) { nw = std::max(1, (int)((long long)w * maxpx / big)); nh = std::max(1, (int)((long long)h * maxpx / big)); }
        if (nw != w || nh != h) { boxScale(rgba.data(), w, h, nw, nh, out); previewWrite(path, out, nw, nh); }
        else previewWrite(path, rgba, w, h);
    } catch (...) { logf("preview save failed %s: exception", path.c_str()); }
}
void previewTest(const std::string& path, int maxpx, unsigned frame, const float* crop) {   // gradient + a 16-bit frame counter in the top strip (white block = bit set)
    int w = std::max(64, std::min(maxpx, 1024)), h = w * 9 / 16;
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* q = &px[((size_t)y * w + x) * 4];
            if (y < 16) { bool bit = (frame >> (x * 16 / w)) & 1; q[0] = q[1] = q[2] = bit ? 255 : 0; }
            else { q[0] = (uint8_t)((frame * 53) & 255); q[1] = (uint8_t)(y * 255 / (h - 1)); q[2] = (uint8_t)(x * 255 / (w - 1)); }
            q[3] = 255;
        }
    if (crop) cropRgba(px, w, h, crop);
    previewWrite(path, px, w, h);
}

// ---- render thread ----
bool nativeTexture(void* itex, ComPtr<ID3D11Texture2D>& out) {
    if (!itex || !inModule(p().backend, *(void**)itex)) return false;   // not a render-backend object
    void* res = *(void**)((char*)itex + 0x88);
    if (!res) { void** vt = *(void***)itex; res = ((void* (*)(void*))vt[2])(itex); }
    if (!res) return false;
    return SUCCEEDED(((IUnknown*)res)->QueryInterface(IID_PPV_ARGS(&out)));
}

DXGI_FORMAT typed(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        default: return f;
    }
}

void drain(P& s) {
    for (size_t i = 0; i < s.pend.size();) {
        Pend& q = s.pend[i];
        if (++q.age < MAP_AFTER) { i++; continue; }
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr = q.ctx->Map(q.stg.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING && q.age < 120) { i++; continue; }
        if (SUCCEEDED(hr) && q.crc) {   // a hash over every 4th row, compared with the last one of this target
            D3D11_TEXTURE2D_DESC d;
            q.stg->GetDesc(&d);
            size_t rowBytes = (size_t)d.Width * (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || d.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS ? 8 : 4);
            uint32_t crc = 0;
            for (UINT y = 0; y < d.Height; y += 4) crc = crc32_bytes((const uint8_t*)m.pData + (size_t)y * m.RowPitch, rowBytes, crc);
            std::string hudTxt;
            if (hud_enabled()) {   // green HUD symbols in the (gamma-converted) frame
                HudScan hs;
                int fmt = frameFmt(d.Format);
                if (fmt >= 0) {
                    std::vector<uint8_t> rgba((size_t)d.Width * d.Height * 4);
                    convert_rgba((const uint8_t*)m.pData, (int)d.Width, (int)d.Height, (int)m.RowPitch, fmt, s.gamma, rgba.data());
                    hs = hud_scan_rgba(rgba.data(), (int)d.Width, (int)d.Height);
                    hud_sample(q.hudTag, hs);
                } else hs.px = -1;
                hudTxt = hud_crc_text(q.hudTag, hs);
            }
            q.ctx->Unmap(q.stg.Get(), 0);
            bool known = s.lastCrc.count(q.name) != 0;
            int changed = known && s.lastCrc[q.name] != crc ? 1 : 0;
            s.lastCrc[q.name] = crc;
            char st[260];
            vt_status(st, sizeof st);
            if (diag()) logf("rt crc: %s=%ux%u crc=%08X changed=%d%s | %s", q.name.c_str(), d.Width, d.Height, crc, changed, hudTxt.c_str(), st);
        } else if (SUCCEEDED(hr)) {
            D3D11_TEXTURE2D_DESC d;
            q.stg->GetDesc(&d);
            std::vector<uint8_t> px((size_t)m.RowPitch * d.Height);
            memcpy(px.data(), m.pData, px.size());
            q.ctx->Unmap(q.stg.Get(), 0);
            if (!q.outPath.empty()) {   // preview request: its own file, size and the recorder's gamma
                std::string op = q.outPath;
                int mp = q.maxpx, pitch = (int)m.RowPitch, fmt = (int)d.Format, w = (int)d.Width, h = (int)d.Height;
                float gamma = q.name == "screenColorBuffer" ? screenGamma(frameFmt((DXGI_FORMAT)fmt), s.gamma) : s.gamma;   // only the screen target's 8-bit picture skips rt_gamma
                bool hc = q.hasCrop;
                std::array<float, 4> cr = {q.crop[0], q.crop[1], q.crop[2], q.crop[3]};
                std::thread([op, px = std::move(px), pitch, fmt, w, h, gamma, mp, hc, cr]() mutable { previewSave(op, px.data(), w, h, pitch, fmt, gamma, mp, hc ? cr.data() : nullptr); }).detach();
                s.pend.erase(s.pend.begin() + i);
                continue;
            }
            time_t t = time(nullptr); tm lt; localtime_s(&lt, &t);
            char fn[200];
            if (q.tag.empty()) sprintf_s(fn, "%s_%02d%02d%02d_%ux%u.png", q.name.c_str(), lt.tm_hour, lt.tm_min, lt.tm_sec, d.Width, d.Height);
            else sprintf_s(fn, "%s_%s_%02d%02d%02d.png", q.name.c_str(), q.tag.c_str(), lt.tm_hour, lt.tm_min, lt.tm_sec);   // e.g. mfd8_S1_HHMMSS.png
            std::string path = s.dir + "\\" + fn;
            int pitch = (int)m.RowPitch, fmt = (int)d.Format, w = (int)d.Width, h = (int)d.Height;
            float gamma = (q.name == s.recName || !q.tag.empty()) ? s.gamma : 1.0f;
            s.saved++;
            std::thread([path, px = std::move(px), pitch, fmt, w, h, gamma]() mutable {
                std::string e;
                if (probe_save_pixels(path, px.data(), w, h, pitch, fmt, e, gamma)) logf("probe saved %s", path.c_str());
                else logf("probe save failed %s: %s", path.c_str(), e.c_str());
            }).detach();
        } else logf("probe Map failed 0x%08lX", hr);
        s.pend.erase(s.pend.begin() + i);
    }
}

void issue(P& s, const std::string& name, ComPtr<ID3D11Texture2D>& src, bool crc = false, int hudTag = -1, const std::string& tag = "") {
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    src->GetDevice(&dev);
    dev->GetImmediateContext(&ctx);
    D3D11_TEXTURE2D_DESC sd;
    src->GetDesc(&sd);
    D3D11_TEXTURE2D_DESC td = sd;
    td.MipLevels = td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0; td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    Pend q;
    q.name = name; q.ctx = ctx; q.crc = crc; q.hudTag = hudTag; q.tag = tag;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &q.stg))) { logf("probe: staging create failed for '%s'", name.c_str()); return; }
    if (sd.SampleDesc.Count > 1) {   // resolve first: a multisampled target cannot be copied to staging
        D3D11_TEXTURE2D_DESC rd = td;
        rd.Usage = D3D11_USAGE_DEFAULT; rd.CPUAccessFlags = 0;
        ComPtr<ID3D11Texture2D> res;
        if (FAILED(dev->CreateTexture2D(&rd, nullptr, &res))) { logf("probe: resolve texture failed for '%s'", name.c_str()); return; }
        ctx->ResolveSubresource(res.Get(), 0, src.Get(), 0, typed(sd.Format));
        ctx->CopyResource(q.stg.Get(), res.Get());
    } else ctx->CopySubresourceRegion(q.stg.Get(), 0, 0, 0, 0, src.Get(), 0, nullptr);
    s.pend.push_back(std::move(q));
}

void visit(P& s, const std::string& name, bool save, int& issued, std::string* sum) {
    auto note_sum = [&](const char* what) { if (sum) *sum += (sum->empty() ? "" : " ") + name + "=" + what; };
    int& st = [&]() -> int& { std::lock_guard<std::mutex> l(s.mu); return s.state[name]; }();
    if (!s.exists(s.api, name.c_str())) {
        if (st == 0) { logf("render target '%s' is not present (yet)", name.c_str()); st = 1; }
        note_sum("absent");
        return;
    }
    EdPtr o{nullptr};
    s.orig(s.api, &o, name.c_str());   // the original, not the vtable slot: our own lookups do not echo through the hook
    ComPtr<ID3D11Texture2D> tex;
    if (nativeTexture(o.p, tex)) {
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        { char b[40]; sprintf_s(b, "%ux%u", d.Width, d.Height); note_sum(b); }
        if (st != 2) { logf("render target '%s' present: %ux%u format=%d samples=%u mips=%u", name.c_str(), d.Width, d.Height, (int)d.Format, d.SampleDesc.Count, d.MipLevels); st = 2; }
        if (save && d.Width * d.Height > 1 && issued < MAX_SAVE && s.saved < MAX_FILES) { issue(s, name, tex); issued++; }   // a 1x1 target is a placeholder: no PNG, no save slot
    } else { note_sum("unreadable"); if (st != 3) { logf("render target '%s' exists but the D3D11 resource could not be read (layout changed?)", name.c_str()); st = 3; } }
    tex.Reset();
    release(o.p);
}

void visitCrc(P& s) {
    char st[260];
    vt_status(st, sizeof st);
    if (!s.exists(s.api, s.crcName.c_str())) {
        if (s.crcState != 1) { logf("rt crc: %s absent | %s", s.crcName.c_str(), st); s.crcState = 1; }
        return;
    }
    s.crcState = 0;
    EdPtr o{nullptr};
    s.orig(s.api, &o, s.crcName.c_str());
    ComPtr<ID3D11Texture2D> tex;
    if (nativeTexture(o.p, tex)) {
        if (hud_enabled()) { D3D11_TEXTURE2D_DESC d; tex->GetDesc(&d); hud_set_rt_size((int)d.Width, (int)d.Height); }
        issue(s, s.crcName, tex, true, hud_enabled() ? hud_sample_tag() : -1);
    } else logf("rt crc: %s exists but the D3D11 resource could not be read | %s", s.crcName.c_str(), st);
    tex.Reset();
    release(o.p);
}

// one PNG of the crc target in the middle of a HUD variant, mfd8_<variant>_HHMMSS.png
void visitTag(P& s, const std::string& tag) {
    if (s.crcName.empty() || !s.exists(s.api, s.crcName.c_str())) return;
    EdPtr o{nullptr};
    s.orig(s.api, &o, s.crcName.c_str());
    ComPtr<ID3D11Texture2D> tex;
    if (nativeTexture(o.p, tex)) issue(s, s.crcName, tex, false, -1, tag);
    tex.Reset();
    release(o.p);
}

// ---- recorder source: frames from an engine render target instead of the screen crop (called by the Present hook while capturing) ----
struct Src {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> ring[4];
    int head = 0, count = 0, fmt = 0;
    UINT w = 0, h = 0;
    DXGI_FORMAT f = DXGI_FORMAT_UNKNOWN;
    std::string state;   // last logged decision
    long long tr[4] = {0, 0, 0, 0};   // QPC of the copy in each ring entry (the slot time of its frame)
    ULONGLONG statT = 0; int presents = 0, got = 0, same = 0; uint64_t lastHash = 0;   // per-second diagnostics (log only): Presents seen, frames read back, readbacks identical to the previous one
    long camPrev = -1, drawPrev = -1, drawSec = 0; std::string map;   // `rt cadence:` evidence: what the engine did between two Presents (camera / draw calls), one char per Present
};
Src& src() { static Src* x = new Src; return *x; }

void srcReset(Src& r) {
    for (auto& t : r.ring) t.Reset();
    r.head = r.count = 0; r.w = r.h = 0; r.f = DXGI_FORMAT_UNKNOWN;
}

void srcState(Src& r, const std::string& st, const char* msg) {
    if (r.state == st) return;
    r.state = st;
    logf("%s", msg);
}

void srcDrain(Src& r, float gamma) {
    for (int n = 0; n < 2 && r.count > 0; n++) {
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr = r.ctx->Map(r.ring[r.head].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
        if (SUCCEEDED(hr)) {
            int bpp = fmt_bpp(r.fmt);
            Frame* f = acquire((int)r.w, (int)r.h, r.fmt, (int)r.w * bpp);
            if (f) {
                for (UINT y = 0; y < r.h; y++) memcpy(f->px.data() + (size_t)y * f->stride, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)r.w * bpp);
                f->gamma = gamma;
                f->st = r.tr[r.head];
                uint64_t hh = 1469598103934665603ull;   // sparse 64x64 pixel hash: is this readback a repeat of the previous one?
                for (UINT yy = 0; yy < 64; yy++) {
                    const uint8_t* row = f->px.data() + (size_t)(yy * r.h / 64) * f->stride;
                    for (UINT xx = 0; xx < 64; xx++) { const uint8_t* q = row + (size_t)(xx * r.w / 64) * bpp; for (int c = 0; c < bpp; c++) { hh ^= q[c]; hh *= 1099511628211ull; } }
                }
                r.got++; if (hh == r.lastHash) r.same++; r.lastHash = hh;
                submit(f);
            }
            r.ctx->Unmap(r.ring[r.head].Get(), 0);
        } else logf("rec source: Map failed 0x%08lX", hr);
        r.head = (r.head + 1) % 4;
        r.count--;
    }
}


// ---- extra recorder sources (ini rec_extra): the display render targets of the cockpit, one mp4 each ----
// One fps slot per recorded frame: capture_due() grants it, extras_issue() copies every extra RT into its own staging texture in the same Present and queues the slot; submit() pops the oldest slot and reads it back into Frame::ex. A source that cannot deliver leaves its ExPx empty: the worker repeats its last picture, so every mp4 has the same frame count.
struct ExSrc {
    std::string rt, label, state;
    int stateLogs = 0;   // state lines written without diag (a source that flaps between states must not grow the log forever)
    int ext = 0;                                    // 1 / 2 = external camera EXT1 / EXT2 (ini strike_on): slots outside its armed window carry no picture and no frame
    int gp = 0;                                     // 1..3 = cockpit GoPro cell (ini gopro_rec): a crop of the screen target, or the whole texture a composerule grab fed it within 30 frames
    float crop[4] = {0, 0, 1, 1};
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    std::vector<ComPtr<ID3D11Texture2D>> freeTex;   // staging textures of the current size / format
    UINT w = 0, h = 0;
    DXGI_FORMAT f = DXGI_FORMAT_UNKNOWN;
    long copies = 0;                                // staging copies issued since the probe started (tests)
    int cap = 0, fill = 0, idle = 0, lost = 0;      // per-second diagnostics: slots read back / repeated / skipped on purpose / of the repeated: lost before the worker
};
struct XRec { std::vector<ComPtr<ID3D11Texture2D>> tex; std::vector<char> skip; std::vector<char> grab; int scr = -1; bool hud = true; long long t = 0; int tries = 0; unsigned ep = 0; };   // one slot: per source its staging copy, null = no picture; skip = source not due / external camera outside its window; grab[i] = gp source i uses its own grabbed texture; scr = the gp source that owns the shared screen copy (-1 = none); hud = false: a GoPro-only slot (carrier)
struct X {
    std::atomic<bool> on{false};
    std::vector<ExSrc> src;
    std::deque<XRec> q;
    int minpx = 256;
    unsigned epoch = 0;                             // gopro_epoch() the source list was built for
    ULONGLONG statT = 0;
    unsigned why[5] = {0, 0, 0, 0, 0};              // extras_attach, this second: sources that got no picture, by reason (queue empty / no staging texture / copy still drawing / Map failed / other epoch)
    ULONGLONG whyT = 0;
};
X& xs() { static X* x = new X; return *x; }
const size_t X_QMAX = 8, X_FREEMAX = 8;

void xState(ExSrc& e, const std::string& st, const char* msg) {
    if (e.state == st) return;
    e.state = st;
    if (diag() || e.stateLogs++ < 4) logf("%s", msg);
}

void xGive(ExSrc& e, ComPtr<ID3D11Texture2D>& t) {   // a staging texture goes back to its source's pool when it still fits
    if (!t) return;
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    if (d.Width == e.w && d.Height == e.h && d.Format == e.f && e.freeTex.size() < X_FREEMAX) e.freeTex.push_back(std::move(t));
    t.Reset();
}

void xLost(X& x, const XRec& r) {   // a slot that never reaches the worker (queue full / no free pool frame): the sources that were due in it count it as repeated, the worker's wall clock repeats their previous picture
    for (size_t i = 0; i < r.skip.size() && i < x.src.size(); i++) if (!r.skip[i]) { x.src[i].fill++; x.src[i].lost++; }
}

void xWhy(X& x) {   // extras_attach: one line a second, only when something got no picture: why (counts), the queue length and the epoch
    const ULONGLONG now = GetTickCount64();
    if (!x.whyT) x.whyT = now;
    if (now - x.whyT < 1000) return;
    if (diag() && x.why[0] + x.why[1] + x.why[2] + x.why[3] + x.why[4]) logf("rec extra: no picture in the last %.1f s: queue empty %u, no staging texture %u, copy still drawing %u, Map failed %u, slot from another epoch %u | queue=%zu epoch=%u (gopro_epoch %u)", (now - x.whyT) / 1000.0, x.why[0], x.why[1], x.why[2], x.why[3], x.why[4], x.q.size(), x.epoch, gopro_epoch());
    for (unsigned& w : x.why) w = 0;
    x.whyT = now;
}

void xDiscard(X& x, XRec& r) { for (size_t i = 0; i < r.tex.size() && i < x.src.size(); i++) xGive(x.src[i], r.tex[i]); }

ComPtr<ID3D11Texture2D> xIssue(P& s, X& x, ExSrc& e, ComPtr<ID3D11Texture2D> given = nullptr) {   // the staging copy of this slot, or null; given = a texture grabbed by a composerule (used instead of the named render target)
    ComPtr<ID3D11Texture2D> none, tex;
    D3D11_TEXTURE2D_DESC d{};
    char why[200] = "";
    bool ok = false;
    if (given) {
        tex = given;
        tex->GetDesc(&d);
        if (d.SampleDesc.Count > 1) strcpy_s(why, "multisampled");
        else if (frameFmt(d.Format) < 0) sprintf_s(why, "format %d not handled", (int)d.Format);
        else ok = true;
    }
    else if (!s.active) strcpy_s(why, "probe is off");
    else if (!s.var || *s.var != s.api) strcpy_s(why, "the renderer object changed");
    else if (!s.exists(s.api, e.rt.c_str())) strcpy_s(why, "absent");
    else {
        EdPtr o{nullptr};
        s.orig(s.api, &o, e.rt.c_str());
        if (nativeTexture(o.p, tex)) {
            tex->GetDesc(&d);
            if (d.SampleDesc.Count > 1) strcpy_s(why, "multisampled");
            else if (frameFmt(d.Format) < 0) sprintf_s(why, "format %d not handled", (int)d.Format);
            else if ((int)d.Width < x.minpx || (int)d.Height < x.minpx) sprintf_s(why, "%ux%u is smaller than %d", d.Width, d.Height, x.minpx);
            else ok = true;
        } else strcpy_s(why, "resource could not be read");
        release(o.p);
    }
    char msg[300];
    if (!ok) {
        tex.Reset();
        if (e.ext) sprintf_s(msg, "strike: %s render target %s unavailable (%s) -> no %s file; the other external camera is not affected", e.label.c_str(), e.rt.c_str(), why, e.label.c_str());
        else sprintf_s(msg, "rec extra: %s (%s) unavailable (%s) -> repeating the last frame (black before the first)", e.label.c_str(), e.rt.c_str(), why);
        xState(e, std::string("no:") + why, msg);
        return none;
    }
    ComPtr<ID3D11Device> dev;
    tex->GetDevice(&dev);
    if (dev.Get() != e.dev.Get() || d.Width != e.w || d.Height != e.h || d.Format != e.f) {
        e.freeTex.clear();
        e.dev = dev;
        e.ctx.Reset();
        dev->GetImmediateContext(&e.ctx);
        e.w = d.Width; e.h = d.Height; e.f = d.Format;
    }
    if (given) { sprintf_s(msg, "rec extra: %s source = the texture grabbed by a composerule (gp=%d) %ux%u format=%d, not cropped", e.label.c_str(), e.gp, d.Width, d.Height, (int)d.Format); xState(e, "grab", msg); }
    else { sprintf_s(msg, "rec extra: %s (%s) %ux%u format=%d in use", e.label.c_str(), e.rt.c_str(), d.Width, d.Height, (int)d.Format); xState(e, "ok", msg); }
    ComPtr<ID3D11Texture2D> stg;
    if (!e.freeTex.empty()) { stg = std::move(e.freeTex.back()); e.freeTex.pop_back(); }
    else {
        D3D11_TEXTURE2D_DESC td = d;
        td.MipLevels = td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0; td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg))) { xState(e, "stg", "rec extra: staging create failed -> repeating the last frame"); return none; }
    }
    e.copies++;
    e.ctx->CopySubresourceRegion(stg.Get(), 0, 0, 0, 0, tex.Get(), 0, nullptr);   // mip 0 only: the staging texture has ONE mip, the display targets have several, and CopyResource between different subresource counts copies nothing
    return stg;
}

void extrasReset() {   // the HUD ring was dropped (idle / device change): the queued slots go with it, or the two would pair up wrongly
    X& x = xs();
    if (!x.on) return;
    x.q.clear();
    for (auto& e : x.src) { e.freeTex.clear(); e.dev.Reset(); e.ctx.Reset(); e.w = e.h = 0; e.f = DXGI_FORMAT_UNKNOWN; }
}

ExSrc makeSrc(const ExtraSpec& sp) {
    ExSrc e; e.rt = sp.rt; e.label = sp.label; e.ext = sp.ext; e.gp = sp.gp;
    for (int k = 0; k < 4; k++) e.crop[k] = sp.crop[k];
    return e;
}

// Render thread: the GoPro source list changed (only while nothing records): the queued slots go, the GoPro sources are rebuilt, the other sources stay. Only while the probe is active.
void extrasSync(X& x) {
    unsigned ep = gopro_epoch();
    if (x.epoch == ep || !p().active) return;
    x.on = false;
    for (auto& r : x.q) xDiscard(x, r);
    x.q.clear();
    x.src.erase(std::remove_if(x.src.begin(), x.src.end(), [](const ExSrc& e) { return e.gp != 0; }), x.src.end());
    for (auto& sp : all_extras(config())) if (sp.gp) x.src.push_back(makeSrc(sp));
    x.epoch = ep;
    x.on = !x.src.empty();
}

bool xReady(const XRec& r) {   // every staging copy of the slot can be mapped without waiting (the GPU runs them in order)
    for (auto& t : r.tex) {
        if (!t) continue;
        ComPtr<ID3D11Device> dv; ComPtr<ID3D11DeviceContext> cx;
        t->GetDevice(&dv);
        dv->GetImmediateContext(&cx);
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr = cx->Map(t.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (SUCCEEDED(hr)) cx->Unmap(t.Get(), 0);
        else if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return false;
    }
    return true;
}

// Leading GoPro-only slots (carriers) of the queue become frames with hud = false. force = the slot is known to be complete (a later HUD slot's copy has landed), else it waits (<= 30 calls) for its own copy.
void flushCarriers(X& x, bool force) {
    for (int guard = 0; guard < 64 && x.on && !x.q.empty() && !x.q.front().hud; guard++) {
        XRec& r = x.q.front();
        if (!force && !xReady(r) && ++r.tries < 30) return;
        long long t = r.t;
        Frame* cf = acquire_carrier();
        if (!cf) { xLost(x, r); xDiscard(x, r); x.q.pop_front(); continue; }   // pool low (acquire_carrier keeps the last frames for the HUD): that GoPro slot is lost, the wall clock repeats the previous picture
        extras_attach(cf);   // pops this slot (cf->hud = false: no further flush)
        cf->t = t;
        submit_carrier(cf);
    }
}

}  // namespace

uint32_t crc32_bytes(const uint8_t* p, size_t n, uint32_t crc) {
    crc = ~crc;
    for (size_t i = 0; i < n; i++) crc = crcTable((crc ^ p[i]) & 0xFF) ^ (crc >> 8);
    return ~crc;
}

void rt_source_reset() { srcReset(src()); src().dev.Reset(); src().ctx.Reset(); extrasReset(); }

void extras_issue(bool hud, bool gp) {
    X& x = xs();
    extrasSync(x);
    if (!x.on) return;
    try {
        P& s = p();
        XRec rec;
        rec.hud = hud;
        rec.ep = x.epoch;
        { LARGE_INTEGER q; QueryPerformanceCounter(&q); rec.t = q.QuadPart; }
        std::vector<ComPtr<ID3D11Texture2D>> gt(x.src.size());   // GoPro sources fed by a composerule grab this slot: their own staging copy of the whole grabbed texture; asked only for sources due in this slot
        for (size_t i = 0; i < x.src.size(); i++) {
            void* gv = nullptr;
            if (x.src[i].gp && gp && compose_grab_get(x.src[i].gp, &gv)) gt[i].Attach((ID3D11Texture2D*)gv);
            rec.grab.push_back(gt[i] ? 1 : 0);
            if (x.src[i].gp && gp && !gt[i] && rec.scr < 0) rec.scr = (int)i;   // the owner of the shared screen copy: the first due GoPro source that is not fed by a grab
        }
        bool anyGp = false;
        for (size_t i = 0; i < x.src.size(); i++) {
            ExSrc& e = x.src[i];
            if (e.gp) anyGp = true;
            bool due = e.gp ? gp : hud;   // not due in this slot: no copy, no frame
            bool sk = !due || (e.ext && !campr_ext_frame_ok(e.ext - 1));
            if (sk && due) e.idle++;
            rec.skip.push_back(sk ? 1 : 0);
            bool follower = e.gp && !gt[i] && (int)i != rec.scr;   // GoPro on the screen path: ONE staging copy of the screen target per slot, owned by the first such source; the others read it in extras_attach
            rec.tex.push_back(sk || follower ? ComPtr<ID3D11Texture2D>() : xIssue(s, x, e, gt[i]));
        }
        x.q.push_back(std::move(rec));
        while (x.q.size() > X_QMAX * (anyGp ? 4 : 1)) { xLost(x, x.q.front()); xDiscard(x, x.q.front()); x.q.pop_front(); }   // frames that never came: the oldest slots go (GoPro-only slots wait in the queue too)
        ULONGLONG now = GetTickCount64();
        if (x.statT == 0) x.statT = now;
        if (now - x.statT >= 1000) {
            for (auto& e : x.src) {
                if (diag()) {   // an idle external camera reads nothing back on purpose: say so, instead of a bare "0x0 0 frames"
                    char ib[128] = "";
                    if (e.idle) snprintf(ib, sizeof ib, " (%d slots idle: not in a recording window)", e.idle);
                    else if (e.lost) snprintf(ib, sizeof ib, " (%d of the repeated were lost before the worker: no free frame / queue full)", e.lost);
                    UINT pw = e.w, ph = e.h;   // a GoPro source that only reads the owner's staging copy has no size of its own: it is the same screen target
                    if (e.gp && !pw) for (auto& o : x.src) if (o.gp && o.w) { pw = o.w; ph = o.h; break; }
                    logf("rec extra: %s (%s) %ux%u %d frames read back, %d repeated in %.2f s%s", e.label.c_str(), e.rt.c_str(), pw, ph, e.cap, e.fill, (now - x.statT) / 1000.0, ib);
                }
                e.cap = e.fill = e.idle = e.lost = 0;
            }
            x.statT = now;
        }
    } catch (...) { logf("rec extra: exception, the extra sources are off until the next mission"); x.on = false; }
}

void extras_attach(Frame* f) {
    X& x = xs();
    extrasSync(x);
    if (!x.on) return;
    try {
        if (f->hud) flushCarriers(x, true);   // GoPro-only slots that came before this HUD slot: its copy has landed, so theirs did (GPU order) - they go out first, the queue front is then this frame's slot
        size_t n = x.src.size();
        f->ex.resize(n);
        f->epoch = x.epoch;
        for (auto& e : f->ex) { e.px.clear(); e.skip = false; e.t = f->t; }
        if (x.q.empty()) { for (auto& e : x.src) e.fill++; x.why[0]++; xWhy(x); return; }
        XRec rec = std::move(x.q.front());
        x.q.pop_front();
        if (rec.ep != x.epoch) x.why[4]++;
        f->st = rec.t;   // the HUD picture of this frame is the one copied in that slot
        for (size_t i = 0; i < n && i < rec.tex.size(); i++) {
            ExSrc& e = x.src[i];
            const bool isG = i < rec.grab.size() && rec.grab[i];   // a grabbed texture: own staging copy, no crop
            ComPtr<ID3D11Texture2D>& t = (e.gp && !isG && rec.scr >= 0 && (size_t)rec.scr < rec.tex.size()) ? rec.tex[rec.scr] : rec.tex[i];
            if (i < rec.skip.size() && rec.skip[i]) { f->ex[i].skip = true; continue; }
            f->ex[i].t = rec.t;   // the wall-clock time of this slot (the GoPro files hold it at their own constant frame rate)
            bool got = false;
            if (t) {
                D3D11_TEXTURE2D_DESC d;
                t->GetDesc(&d);
                ComPtr<ID3D11Device> dv; ComPtr<ID3D11DeviceContext> cx;
                t->GetDevice(&dv);
                dv->GetImmediateContext(&cx);
                D3D11_MAPPED_SUBRESOURCE m{};
                HRESULT hr = cx->Map(t.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
                if (SUCCEEDED(hr)) {
                    ExPx& o = f->ex[i];
                    int fmt = frameFmt(d.Format), bpp = fmt_bpp(fmt);
                    o.w = (int)d.Width; o.h = (int)d.Height; o.fmt = fmt; o.stride = o.w * bpp; o.gamma = 1.0f;
                    if (e.gp && !isG) {   // the crop only, coloured like the preview: screenGamma (8-bit screen colours as they are, float formats rt_gamma)
                        int w = o.w, h = o.h;
                        int x0 = std::min(w - 1, (int)(e.crop[0] * w + 0.5f)), y0 = std::min(h - 1, (int)(e.crop[1] * h + 0.5f));
                        int x1 = std::min(w, std::max(x0 + 1, (int)(e.crop[2] * w + 0.5f))), y1 = std::min(h, std::max(y0 + 1, (int)(e.crop[3] * h + 0.5f)));
                        o.srcw = w; o.srch = h; o.w = x1 - x0; o.h = y1 - y0; o.stride = o.w * bpp; o.gamma = screenGamma(fmt, p().gamma);
                        o.px.resize((size_t)o.stride * o.h);
                        for (int y = 0; y < o.h; y++) memcpy(o.px.data() + (size_t)y * o.stride, (const uint8_t*)m.pData + (size_t)(y0 + y) * m.RowPitch + (size_t)x0 * bpp, (size_t)o.stride);
                    } else if ((int)m.RowPitch == o.stride) o.px.assign((const uint8_t*)m.pData, (const uint8_t*)m.pData + (size_t)o.stride * o.h);   // one copy, no zero fill (the usual case)
                    else {
                        o.px.resize((size_t)o.stride * o.h);
                        for (UINT y = 0; y < d.Height; y++) memcpy(o.px.data() + (size_t)y * o.stride, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)o.stride);
                    }
                    if (isG) { o.srcw = o.w; o.srch = o.h; o.gamma = screenGamma(fmt, p().gamma); }   // the whole grabbed texture, coloured like the screen path
                    cx->Unmap(t.Get(), 0);
                    got = true;
                } else if (hr != DXGI_ERROR_WAS_STILL_DRAWING) { x.why[3]++; char b[120]; sprintf_s(b, "rec extra: %s Map failed 0x%08lX", e.label.c_str(), hr); xState(e, "map", b); }
                else x.why[2]++;
                if (!e.gp || isG) xGive(e, t);
            } else x.why[1]++;
            if (got) e.cap++; else e.fill++;
        }
        if (rec.scr >= 0 && (size_t)rec.scr < rec.tex.size()) xGive(x.src[rec.scr], rec.tex[rec.scr]);   // the shared GoPro staging texture goes back once, after every GoPro source read it
        xWhy(x);
    } catch (...) { logf("rec extra: exception, the extra sources are off until the next mission"); x.on = false; }
}

void extras_drop() {
    X& x = xs();
    if (!x.on) return;
    for (auto it = x.q.begin(); it != x.q.end(); ++it)
        if (it->hud) { xLost(x, *it); xDiscard(x, *it); x.q.erase(it); return; }   // the oldest HUD slot (the frame that just failed to get a pool frame); without GoPro it is the queue front, as before
}

void extras_flush() {
    X& x = xs();
    extrasSync(x);
    if (!x.on) return;
    try { flushCarriers(x, false); }
    catch (...) { logf("rec extra: exception, the extra sources are off until the next mission"); x.on = false; }
}

int extras_copies(const std::string& label) {
    X& x = xs();
    for (auto& e : x.src) if (e.label == label) return (int)e.copies;
    return -1;
}

void extras_clear() {
    X& x = xs();
    x.on = false;
    x.q.clear();
    x.src.clear();
}

int rt_source_tick(const Config& c) {
    P& s = p();
    Src& r = src();
    if (c.rec_rt_name.empty()) return 0;
    if (!s.active) { srcState(r, "off", "rec source: probe is off, the render target cannot be read -> screen"); return 0; }
    if (!s.var || *s.var != s.api) { srcState(r, "renderer", "rec source: the renderer object changed (device reset?) -> screen"); return 0; }
    if (r.ctx) srcDrain(r, c.rt_gamma);   // frames already copied are good whatever happens next
    const std::string& name = c.rec_rt_name;
    char why[200] = "";
    ComPtr<ID3D11Texture2D> tex;
    D3D11_TEXTURE2D_DESC d{};
    bool ok = false;
    if (!s.exists(s.api, name.c_str())) strcpy_s(why, "absent");
    else {
        EdPtr o{nullptr};
        s.orig(s.api, &o, name.c_str());
        if (nativeTexture(o.p, tex)) {
            tex->GetDesc(&d);
            if (d.SampleDesc.Count > 1) strcpy_s(why, "multisampled");
            else if (frameFmt(d.Format) < 0) sprintf_s(why, "format %d not handled", (int)d.Format);
            else if ((int)d.Width < c.rec_rt_min || (int)d.Height < c.rec_rt_min) sprintf_s(why, "%ux%u is smaller than %d", d.Width, d.Height, c.rec_rt_min);
            else if (vt_probe_applied() && !vt_cam_rendered()) strcpy_s(why, "the camera has not rendered a frame yet (placeholder texture)");
            else ok = true;
        } else strcpy_s(why, "resource could not be read");
        release(o.p);
    }
    if (!ok) {
        tex.Reset();
        char msg[300];
        sprintf_s(msg, "rec source: %s unavailable (%s) -> screen crop", name.c_str(), why);
        srcState(r, std::string("no:") + why, msg);
        return 0;
    }
    {
        char msg[200];
        sprintf_s(msg, "rec source: %s %ux%u format=%d in use (gamma %.2f)", name.c_str(), d.Width, d.Height, (int)d.Format, c.rt_gamma);
        srcState(r, "ok", msg);
    }
    ComPtr<ID3D11Device> dev;
    tex->GetDevice(&dev);
    if (dev.Get() != r.dev.Get() || d.Width != r.w || d.Height != r.h || d.Format != r.f) {
        srcReset(r);
        r.dev = dev;
        dev->GetImmediateContext(&r.ctx);
        D3D11_TEXTURE2D_DESC td = d;
        td.MipLevels = td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0; td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
        for (auto& t : r.ring)
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &t))) { logf("rec source: staging create failed"); srcReset(r); r.state = "stg"; return 0; }
        r.w = d.Width; r.h = d.Height; r.f = d.Format; r.fmt = frameFmt(d.Format);
    }
    r.presents++;
    long cam = vt_cam_calls(), dr = hud_draw_count();
    char mark = '.';   // between the previous Present and this one: d = a draw, c = a camera call, x = both, . = neither (upper case / ':' = this Present took a readback)
    if (r.camPrev >= 0) { bool d = dr > r.drawPrev, c = cam > r.camPrev; mark = d ? (c ? 'x' : 'd') : (c ? 'c' : '.'); r.drawSec += dr - r.drawPrev; }
    r.camPrev = cam; r.drawPrev = dr;
    if (r.count < 4 && capture_due()) {
        r.ctx->CopyResource(r.ring[(r.head + r.count) % 4].Get(), tex.Get());
        { LARGE_INTEGER q; QueryPerformanceCounter(&q); r.tr[(r.head + r.count) % 4] = q.QuadPart; }
        r.count++;
        mark = mark == '.' ? ':' : (char)(mark - 'a' + 'A');
    }
    if (r.map.size() < 200) r.map += mark;
    {
        ULONGLONG now = GetTickCount64();
        if (r.statT == 0) r.statT = now;
        if (now - r.statT >= 1000) {
            if (diag()) logf("rec src: %.2f s: %d Presents, %d frames read back, %d identical to the previous one", (now - r.statT) / 1000.0, r.presents, r.got, r.same);
            VtCad c;
            vt_cadence_take(c);
            if (diag()) logf("rt cadence: per Present [. idle, d draw, c camera, x both, : D C X = readback taken] %s | draws=%ld camera=%ld (state 1: %ld) updates=%ld (gap>35ms: %ld, longest %d ms) model_time: %s",
                 r.map.c_str(), r.drawSec, c.cam, c.camNew, c.upd, c.updOver, c.updGapMaxMs,
                 c.mtOk ? (std::to_string(c.mtSteps) + " changes between camera calls, largest step " + std::to_string((int)(c.mtMaxStepMs + 0.5)) + " ms").c_str() : "n/a");
            r.statT = now; r.presents = r.got = r.same = 0; r.map.clear(); r.drawSec = 0;
        }
    }
    return 1;
}

bool probe_save_pixels(const std::string& path, const uint8_t* src, int w, int h, int pitch, int fmt, std::string& err, float gamma) {
    std::vector<uint8_t> bgra;
    if (!toBgra(src, w, h, pitch, fmt, gamma, bgra, err)) return false;
    return writePng(widen(path), bgra.data(), w, h, err);
}

bool probe_start(const Config& c, std::string& err) {
    P& s = p();
    if (s.active) return true;
    HMODULE rend = GetModuleHandleW(L"renderer.dll");
    s.backend = GetModuleHandleW(L"dx11backend.dll");
    if (!rend || !s.backend) { err = "renderer.dll / dx11backend.dll not loaded (not the D3D11 renderer?)"; return false; }
    void** var = (void**)GetProcAddress(rend, "?pRenderApi@RenderAPI@@3PEAUIRenderAPI@1@EA");
    GetRtFn getrt = (GetRtFn)GetProcAddress(s.backend, "?getRenderTarget@DX11Renderer@RenderAPI@@UEAA?AV?$Ptr@UITexture@RenderAPI@@UDeleter@12@@ed@@PEBD@Z");
    s.exists = (ExistsFn)GetProcAddress(s.backend, "?isRenderTargetExists@DX11Renderer@RenderAPI@@UEAA_NPEBD@Z");
    if (!var || !*var || !getrt || !s.exists) { err = "pRenderApi / getRenderTarget / isRenderTargetExists export missing or the renderer is not created yet"; return false; }
    s.var = var;
    s.api = *var;
    s.vt = *(void***)s.api;
    if (s.vt[SLOT_GET_RT] != (void*)getrt) { err = "vtable slot 46 is not DX11Renderer::getRenderTarget (engine version changed?)"; return false; }
    s.orig = getrt;
    s.dir = c.probe_dir.empty() ? "." : c.probe_dir;
    makeDirs(widen(s.dir));
    auto split = [](const std::string& list, std::vector<std::string>& out) {
        out.clear();
        for (size_t i = 0, j; i <= list.size(); i = j + 1) {
            j = list.find(',', i);
            if (j == std::string::npos) j = list.size();
            std::string n = list.substr(i, j - i);
            n.erase(0, n.find_first_not_of(" 	")); n.erase(n.find_last_not_of(" 	") + 1);
            if (!n.empty()) out.push_back(n);
        }
    };
    split(c.rt_names, s.want);
    split(c.rt_watch, s.watch);
    s.period = (ULONGLONG)(std::max(c.rt_secs, 0.2f) * 1000);
    s.next = 0;
    s.crcName = c.rt_crc;
    s.recName = c.rec_rt_name; s.gamma = c.rt_gamma; s.dump = c.rt_dump != 0;
    {   // rec_extra: configured here, switched on after s.active (below), so the render thread never sees a half-built list
        X& x = xs();
        x.on = false;
        x.q.clear(); x.src.clear();
        for (auto& sp : all_extras(c)) {
            ExSrc e; e.rt = sp.rt; e.label = sp.label; e.ext = sp.ext; e.gp = sp.gp;
            for (int k = 0; k < 4; k++) e.crop[k] = sp.crop[k];
            x.src.push_back(std::move(e));
        }
        x.epoch = gopro_epoch();
        x.minpx = c.rec_rt_min; x.statT = 0;
    }
    s.crcPeriod = (ULONGLONG)(std::max(c.rt_crc_secs, 0.2f) * 1000);
    s.nextCrc = 0;
    s.lastCrc.clear();
    s.crcState = 0;
    s.faulted = false;
    // vtable hook: names only. The DLL is pinned for good (an engine thread may sit inside the thunk at any time).
    HMODULE self;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&HkGetRt, &self);
    DWORD prot;
    if (!VirtualProtect(&s.vt[SLOT_GET_RT], sizeof(void*), PAGE_EXECUTE_READWRITE, &prot)) { err = "VirtualProtect failed"; return false; }
    InterlockedExchangePointer(&s.vt[SLOT_GET_RT], (void*)&HkGetRt);
    VirtualProtect(&s.vt[SLOT_GET_RT], sizeof(void*), prot, &prot);
    s.active = true;
    xs().on = !xs().src.empty();
    logf("probe on: save [%s] every %.1fs into %s; crc of [%s] every %.1fs; name hook on slot %d", c.rt_names.c_str(), s.period / 1000.0, s.dir.c_str(), s.crcName.c_str(), s.crcPeriod / 1000.0, SLOT_GET_RT);
    return true;
}

std::string probe_out_dir() { return p().dir; }

// ---- preview service (campr / Lua preview): one pending request, served by the render thread from probe_tick ----
namespace {
struct Req { std::string rts, path; int maxpx = 512; bool describe = false; bool hasCrop = false; float crop[4] = {0, 0, 1, 1}; int gp = 0; };   // gp 1..3: the panel's GoPro page (the grab of that cell when there is one, else the crop)
std::mutex g_reqMu;
Req g_req;
std::atomic<bool> g_reqPending{false};
}  // namespace

bool preview_request(const std::string& rts, const std::string& path, int max_px, bool describe, const float* crop, int gp) {
    if (rts.empty() || path.empty()) return false;
    std::lock_guard<std::mutex> l(g_reqMu);
    g_req.rts = rts; g_req.path = path; g_req.describe = describe; g_req.gp = gp >= 1 && gp <= 3 ? gp : 0;
    g_req.hasCrop = crop && crop[0] >= 0 && crop[0] < crop[2] && crop[2] <= 1 && crop[1] >= 0 && crop[1] < crop[3] && crop[3] <= 1;   // anything else (also NaN) = the whole picture
    for (int i = 0; i < 4; i++) g_req.crop[i] = g_req.hasCrop ? crop[i] : 0.f;
    g_req.maxpx = max_px <= 0 ? 512 : std::min(max_px, 4096);
    g_reqPending = true;
    return true;
}

void preview_tick() {
    if (!g_reqPending.load()) return;
    Req r;
    {
        std::lock_guard<std::mutex> l(g_reqMu);
        if (!g_reqPending.exchange(false)) return;
        r = g_req;
    }
    auto say = [&](const char* what) { if (r.describe) logf("GCPROBE2 strike rt: unavailable (%s; tried %s)", what, r.rts.c_str()); else logf("preview %s: unavailable (%s; tried %s)", r.path.c_str(), what, r.rts.c_str()); };
    if (r.rts == "test") {
        static unsigned frame = 0;
        previewTest(r.path, r.maxpx, ++frame, r.hasCrop ? r.crop : nullptr);
        return;
    }
    P& s = p();
    if (!s.active) { say("render-target probe is off (rt_probe = 0 and no rec_source)"); return; }
    if (!s.var || *s.var != s.api) { say("the renderer object changed"); return; }
    size_t before = s.pend.size();
    if (r.gp) {   // GoPro page: a grab (gphide, the cell is not on the screen) is shown whole, no crop; none = the screen crop below. Same thread as the recorder's compose_grab_get (the render thread's tick); the call itself is mutex-guarded
        void* gv = nullptr;
        const bool g = compose_grab_get(r.gp, &gv) && gv;
        static int last[4] = {-1, -1, -1, -1};   // render thread only
        if (last[r.gp] != (int)g) { last[r.gp] = (int)g; logf("preview GP%d source: %s", r.gp, g ? "grab" : "screen crop"); }
        if (g) {
            ComPtr<ID3D11Texture2D> t;
            t.Attach((ID3D11Texture2D*)gv);
            issue(s, "screenColorBuffer", t);   // that name: the screen target's colour (screenGamma), as the recorder's grabbed GoPro source
            if (s.pend.size() > before) { s.pend.back().outPath = r.path; s.pend.back().maxpx = r.maxpx; s.pend.back().hasCrop = false; }
            else say("grab staging failed");
            return;
        }
    }
    for (size_t i = 0, j; i <= r.rts.size() && s.pend.size() == before; i = j + 1) {   // candidates: the first existing target is used
        j = r.rts.find(',', i);
        if (j == std::string::npos) j = r.rts.size();
        std::string n = r.rts.substr(i, j - i);
        if (n.empty() || !s.exists(s.api, n.c_str())) continue;
        EdPtr o{nullptr};
        s.orig(s.api, &o, n.c_str());
        ComPtr<ID3D11Texture2D> tex;
        if (nativeTexture(o.p, tex)) {
            D3D11_TEXTURE2D_DESC d;
            tex->GetDesc(&d);
            if (r.describe) logf("GCPROBE2 strike rt: %s %ux%u fmt=%d mips=%u", n.c_str(), d.Width, d.Height, (int)d.Format, d.MipLevels);
            issue(s, n, tex);
            if (s.pend.size() > before) { s.pend.back().outPath = r.path; s.pend.back().maxpx = r.maxpx; s.pend.back().hasCrop = r.hasCrop; for (int k = 0; k < 4; k++) s.pend.back().crop[k] = r.crop[k]; }
        }
        tex.Reset();
        release(o.p);
    }
    if (s.pend.size() == before) say("no candidate exists or could be read");
}

void probe_disable() { p().faulted = true; p().active = false; }

void probe_stop() {
    P& s = p();
    bool was = s.active.exchange(false);
    if (s.faulted.exchange(false)) logf("probe hit an access violation earlier; it was disabled");
    if (!was) return;
    if (s.vt && s.vt[SLOT_GET_RT] == (void*)&HkGetRt) {
        DWORD prot;
        if (VirtualProtect(&s.vt[SLOT_GET_RT], sizeof(void*), PAGE_EXECUTE_READWRITE, &prot)) {
            InterlockedExchangePointer(&s.vt[SLOT_GET_RT], (void*)s.orig);
            VirtualProtect(&s.vt[SLOT_GET_RT], sizeof(void*), prot, &prot);
        }
    }
    for (int i = 0; i < 200 && s.inflight > 0; i++) Sleep(5);
    s.pend.clear();   // staging textures are ours (the recorder's RT ring is dropped by hook_remove, after the render thread left the hook); the swapchain thread is gone or the hook already disabled
    logf("probe off (%ld PNG requested)", s.saved);
}

void probe_tick() {
    P& s = p();
    campr_tick();   // the cam_probe timeline + the preview service (both inert until asked for)
    if (!s.active) return;
    if (*s.var != s.api) { logf("probe: the renderer object changed (device reset?), probe off"); probe_disable(); return; }
    drain(s);
    if (hud_enabled()) {
        hud_tick();
        std::string tag;
        if (s.dump && hud_png_due(tag)) visitTag(s, tag);
    }
    ULONGLONG now = GetTickCount64();
    if (!s.crcName.empty() && now >= s.nextCrc) {
        bool crcPending = false;
        for (auto& q : s.pend) crcPending = crcPending || q.crc;
        if (!crcPending) { s.nextCrc = now + s.crcPeriod; visitCrc(s); }
    }
    bool pngPending = false;
    for (auto& q : s.pend) pngPending = pngPending || !q.crc;
    if (pngPending || now < s.next) return;
    s.next = now + s.period;
    std::vector<std::pair<std::string, bool>> names;   // name, save
    for (auto& n : s.want) names.push_back({n, true});
    for (auto& n : s.watch) { bool dup = false; for (auto& e : names) dup = dup || e.first == n; if (!dup) names.push_back({n, false}); }
    size_t listed = names.size();   // the size summary covers the configured names only (not the auto-found render_target_* ones)
    {
        std::lock_guard<std::mutex> l(s.mu);
        for (auto& k : s.seen) {
            std::string n = k.substr(0, k.size() - 2);
            if (k.back() != '1' || n.size() >= 160) continue;
            bool dup = false;
            for (auto& e : names) if (e.first == n) { dup = true; if (startsWith(n, "render_target")) e.second = true; }   // a watch-only name the engine looked up as a material is saved like any other
            if (!dup) names.push_back({n, startsWith(n, "render_target")});
        }
    }
    int issued = 0;
    std::string sum;
    for (size_t i = 0; i < names.size(); i++) visit(s, names[i].first, names[i].second, issued, i < listed ? &sum : nullptr);
    if (!sum.empty() && diag()) logf("rt sizes: %s", sum.c_str());
}

}  // namespace gc
