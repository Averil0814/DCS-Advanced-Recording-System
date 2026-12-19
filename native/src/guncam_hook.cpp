// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// IDXGISwapChain Present / Present1 hook: bump counter, copy the crop to a staging ring, read back an older slot without waiting on the GPU, call the original.
#include "guncam.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>

using Microsoft::WRL::ComPtr;

namespace gc {
namespace {

typedef HRESULT(STDMETHODCALLTYPE* PresentFn)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* Present1Fn)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);

const int RING = 4;

struct Hook {
    void** vt0 = nullptr;
    void** vt1 = nullptr;
    PresentFn orig0 = nullptr;
    Present1Fn orig1 = nullptr;
    bool installed = false;
    std::atomic<bool> enabled{false};
    std::atomic<long> inflight{0};
    std::atomic<bool> faulted{false};
    // render-thread state
    IDXGISwapChain* target = nullptr;
    UINT tw = 0, th = 0;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> ring[RING];
    long long tr[RING] = {};   // QPC of the copy in each ring entry
    int head = 0, count = 0;
    UINT key_w = 0, key_h = 0, side = 0;
    DXGI_FORMAT key_fmt = DXGI_FORMAT_UNKNOWN;
    int fmt = 0;
    long long session = -1;
    bool badFmtLogged = false;
};
Hook& H() { static Hook* p = new Hook; return *p; }   // never destroyed: hooks may fire during process teardown
thread_local int t_depth = 0;

int fmtOf(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS: return F_RGBA8;
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS: return F_BGRA8;
        case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS: return F_RGB10A2;
        default: return -1;
    }
}

void resetRing(Hook& h) {
    for (auto& r : h.ring) r.Reset();
    h.head = h.count = 0;
    h.key_w = h.key_h = h.side = 0;
    h.key_fmt = DXGI_FORMAT_UNKNOWN;
}

void drain(Hook& h) {
    for (int n = 0; n < 2 && h.count > 0; n++) {
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr = h.ctx->Map(h.ring[h.head].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
        if (SUCCEEDED(hr)) {
            Frame* f = acquire((int)h.side, (int)h.side, h.fmt, (int)h.side * 4);
            if (f) {
                f->st = h.tr[h.head];
                for (UINT y = 0; y < h.side; y++) memcpy(f->px.data() + (size_t)y * f->stride, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)h.side * 4);
                submit(f);
            }
            h.ctx->Unmap(h.ring[h.head].Get(), 0);
        } else logf("Map failed 0x%08lX", hr);
        h.head = (h.head + 1) % RING;
        h.count--;
    }
}

void capture(Hook& h, IDXGISwapChain* sc) {
    if (!capturing()) {   // idle: hold no references into the game's device
        if (h.dev) { resetRing(h); h.dev.Reset(); h.ctx.Reset(); h.target = nullptr; h.tw = h.th = 0; }
        rt_source_reset();
        return;
    }
    if (take_restart()) {   // a new no-preroll recording: drop readbacks still in flight from the previous one
        if (diag()) logf("rec restart: readbacks / queued slots of the previous recording dropped (no preroll)");
        resetRing(h);
        rt_source_reset();
    }
    {   // recorder source = an engine render target, else the screen path below
        Config rc = config();
        if (!rc.rec_rt_name.empty() && rt_source_tick(rc)) return;
    }
    DXGI_SWAP_CHAIN_DESC sd;
    if (FAILED(sc->GetDesc(&sd))) return;
    UINT w = sd.BufferDesc.Width, ht = sd.BufferDesc.Height;
    if (w < 320 || ht < 240 || sd.SampleDesc.Count > 1) return;
    // uses the largest swapchain seen (the game's main window)
    if (sc != h.target) {
        if (h.target && (UINT64)w * ht <= (UINT64)h.tw * h.th) return;
        h.target = sc; h.tw = w; h.th = ht;
        h.dev.Reset(); h.ctx.Reset(); resetRing(h);
    }
    h.tw = w; h.th = ht;
    if (!h.dev) {
        if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)h.dev.GetAddressOf()))) { logf("swapchain device is not D3D11"); h.target = nullptr; h.tw = h.th = 0; return; }
        h.dev->GetImmediateContext(&h.ctx);
    }
    drain(h);
    ComPtr<ID3D11Texture2D> bb;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)bb.GetAddressOf()))) return;
    D3D11_TEXTURE2D_DESC bd;
    bb->GetDesc(&bd);
    int fmt = fmtOf(bd.Format);
    if (fmt < 0) { if (!h.badFmtLogged) { logf("unsupported backbuffer format %d (HDR/float not handled)", (int)bd.Format); h.badFmtLogged = true; } return; }
    Config c = config();
    UINT side = (UINT)std::lround(c.ch * bd.Height);
    side = std::max(16u, std::min(side, std::min(bd.Width, bd.Height))) & ~1u;
    if (bd.Width != h.key_w || bd.Height != h.key_h || bd.Format != h.key_fmt || side != h.side) {
        resetRing(h);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = side; td.MipLevels = td.ArraySize = 1; td.Format = bd.Format; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& r : h.ring)
            if (FAILED(h.dev->CreateTexture2D(&td, nullptr, &r))) { logf("staging create failed"); resetRing(h); return; }
        h.key_w = bd.Width; h.key_h = bd.Height; h.key_fmt = bd.Format; h.side = side;
        logf("capture %ux%u fmt=%d crop=%u", bd.Width, bd.Height, (int)bd.Format, side);
    }
    h.fmt = fmt;
    if (h.count >= RING || !capture_due()) return;
    int x0 = (int)std::lround(c.cx * bd.Width - side / 2.0), y0 = (int)std::lround(c.cy * bd.Height - side / 2.0);
    x0 = std::max(0, std::min(x0, (int)(bd.Width - side))); y0 = std::max(0, std::min(y0, (int)(bd.Height - side)));
    D3D11_BOX box{(UINT)x0, (UINT)y0, 0, (UINT)x0 + side, (UINT)y0 + side, 1};
    h.ctx->CopySubresourceRegion(h.ring[(h.head + h.count) % RING].Get(), 0, 0, 0, 0, bb.Get(), 0, &box);
    { LARGE_INTEGER q; QueryPerformanceCounter(&q); h.tr[(h.head + h.count) % RING] = q.QuadPart; }
    h.count++;
}

void captureCatch(Hook& h, IDXGISwapChain* sc) {
    try { capture(h, sc); }
    catch (...) { logf("capture exception"); gc::stop(); }
}

void probeCatch() {
    try { probe_tick(); }
    catch (...) { logf("probe exception"); probe_disable(); }
}

void dfCatch(IDXGISwapChain* sc) {
    try { draw_filter_present(sc); } catch (...) {}
}

void guarded(IDXGISwapChain* sc) {
    Hook& h = H();
    if (h.faulted || !h.enabled || t_depth > 1) return;
    __try { flicker_present(sc); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}   // frame-dump bookkeeping goes BEFORE the draw filter's tick
    __try { dfCatch(sc); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}   // draw filter tick
    __try { probeCatch(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { probe_disable(); }   // a fault in the probe must not take the recorder down
    __try { captureCatch(h, sc); }
    __except (EXCEPTION_EXECUTE_HANDLER) { h.faulted = true; }   // logf allocates; reported from hook_remove
    __try { flicker_pace(sc); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}   // fpscap wait: the last thing before the real Present
}

HRESULT STDMETHODCALLTYPE HkPresent(IDXGISwapChain* sc, UINT si, UINT fl) {
    Hook& h = H();
    h.inflight++;
    t_depth++;
    if (!(fl & DXGI_PRESENT_TEST)) guarded(sc);
    HRESULT r = h.orig0(sc, si, fl);
    t_depth--;
    h.inflight--;
    return r;
}

HRESULT STDMETHODCALLTYPE HkPresent1(IDXGISwapChain1* sc, UINT si, UINT fl, const DXGI_PRESENT_PARAMETERS* pp) {
    Hook& h = H();
    h.inflight++;
    t_depth++;
    if (!(fl & DXGI_PRESENT_TEST)) guarded(sc);
    HRESULT r = h.orig1(sc, si, fl, pp);
    t_depth--;
    h.inflight--;
    return r;
}

bool patch(void** slot, void* fn, void** old) {
    DWORD prot;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &prot)) return false;
    *old = InterlockedExchangePointer(slot, fn);
    VirtualProtect(slot, sizeof(void*), prot, &prot);
    return true;
}

LRESULT CALLBACK dummyProc(HWND w, UINT m, WPARAM a, LPARAM b) { return DefWindowProcW(w, m, a, b); }

// Vtables of a throwaway swapchain on a hidden window; DXGI swapchains of the same implementation share them.
bool dummyVtables(void*** v0, void*** v1, std::string& err) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = dummyProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"GunCamDummyWnd";
    RegisterClassW(&wc);
    HWND hw = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
    bool ok = false;
    if (hw) {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferDesc.Width = sd.BufferDesc.Height = 16; sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1; sd.OutputWindow = hw; sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        ComPtr<IDXGISwapChain> sc; ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
        HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
        if (FAILED(hr)) hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
        if (SUCCEEDED(hr)) {
            *v0 = *(void***)sc.Get();
            ComPtr<IDXGISwapChain1> s1;
            *v1 = SUCCEEDED(sc.As(&s1)) ? *(void***)s1.Get() : nullptr;
            ok = true;
        } else { char b[64]; sprintf_s(b, "dummy swapchain 0x%08lX", hr); err = b; }
        sc.Reset(); ctx.Reset(); dev.Reset();
        DestroyWindow(hw);
    } else err = "dummy window failed";
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

}  // namespace

bool hook_install(std::string& err) {
    Hook& h = H();
    if (h.installed) { h.enabled = true; return true; }
    void **v0 = nullptr, **v1 = nullptr;
    if (!dummyVtables(&v0, &v1, err)) return false;
    h.faulted = false;
    void* o;
    if (!patch(&v0[8], (void*)&HkPresent, &o)) { err = "VirtualProtect failed"; return false; }
    h.orig0 = (PresentFn)o; h.vt0 = v0;
    if (v1) {
        if (v1 == v0) { h.vt1 = v1; if (patch(&v1[22], (void*)&HkPresent1, &o)) h.orig1 = (Present1Fn)o; }
        else if (patch(&v1[22], (void*)&HkPresent1, &o)) { h.orig1 = (Present1Fn)o; h.vt1 = v1; }
    }
    h.installed = true;
    h.enabled = true;
    logf("Present hook installed (Present1=%s)", h.orig1 ? "yes" : "no");
    return true;
}

void hook_remove() {
    Hook& h = H();
    probe_stop();
    if (!h.installed) return;
    h.enabled = false;
    if (h.faulted) logf("capture hit an access violation earlier; it was disabled");
    bool clean = true;
    auto restore = [&](void** vt, int idx, void* mine, void* orig) {
        if (!vt || !orig) return;
        if (vt[idx] == mine) { void* o; patch(&vt[idx], orig, &o); } else clean = false;   // someone chained over us
    };
    restore(h.vt0, 8, (void*)&HkPresent, (void*)h.orig0);
    restore(h.vt1, 22, (void*)&HkPresent1, (void*)h.orig1);
    for (int i = 0; i < 200 && h.inflight > 0; i++) Sleep(5);
    if (!clean) {   // our thunk is still reachable through the other hook's chain: never let this dll unload
        HMODULE m;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&HkPresent, &m);
        logf("hook_remove: vtable was re-hooked by someone else, left forwarding, dll pinned");
        return;   // installed stays true: orig pointers remain needed
    }
    resetRing(h);
    rt_source_reset();
    extras_clear();
    h.dev.Reset(); h.ctx.Reset();
    h.target = nullptr; h.tw = h.th = 0; h.session = -1;
    h.installed = false;
    logf("Present hook removed");
}

}  // namespace gc
