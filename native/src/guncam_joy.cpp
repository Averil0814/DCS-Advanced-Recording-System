// Copyright (c) 2026 Averil0814
// CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
// Joystick buttons by instance GUID via DirectInput8 in non-exclusive background mode (never takes the device from DCS).
// The device list is enumerated at init and again only when a GUID is not found (at most once per RETRY_MS per call site; a miss is logged once per GUID).
#define DIRECTINPUT_VERSION 0x0800
#include "guncam.h"
#include <windows.h>
#include <dinput.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <set>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace gc {
namespace {

const ULONGLONG RETRY_MS = 5000;

struct Dev { GUID guid; ComPtr<IDirectInputDevice8W> dev; };
struct J {
    std::mutex mu;
    ComPtr<IDirectInput8W> di;
    std::vector<Dev> devs;
    ULONGLONG lastEnum = 0;
    bool enumerated = false;
    std::set<std::string> missLogged;
    std::set<std::string> diagLogged;   // diagnostics: one line per (device, step, HRESULT) / per (device, event)
};
J& J_() { static J* p = new J; return *p; }

std::string narrow(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string r(n > 0 ? n - 1 : 0, 0);
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &r[0], n, nullptr, nullptr);
    return r;
}
std::string guidToStr(const GUID& g) {
    wchar_t b[64] = {};
    StringFromGUID2(g, b, 64);
    return narrow(b);
}
// diagnostics only (never changes a return value): a failing step is logged once per device + step + HRESULT, so a dead button path is visible without flooding the log. Caller holds j.mu.
void failOnce(J& j, const std::string& dev, const char* step, HRESULT hr) {
    char key[160];
    snprintf(key, sizeof key, "%s|%s|%08lX", dev.c_str(), step, (unsigned long)hr);
    if (j.diagLogged.insert(key).second) logf("joy: %s %s failed hr=0x%08lX", dev.c_str(), step, (unsigned long)hr);
}

struct PidWin { DWORD pid; HWND hw; };
BOOL CALLBACK findWin(HWND w, LPARAM lp) {
    PidWin* p = (PidWin*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == p->pid && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) { p->hw = w; return FALSE; }
    return TRUE;
}
HWND mainWindow() {
    PidWin p{GetCurrentProcessId(), nullptr};
    EnumWindows(findWin, (LPARAM)&p);
    return p.hw ? p.hw : GetDesktopWindow();
}

BOOL CALLBACK enumCb(const DIDEVICEINSTANCEW* inst, void* ctx) {
    ((std::vector<GUID>*)ctx)->push_back(inst->guidInstance);
    return DIENUM_CONTINUE;
}

void enumerate(J& j) {
    j.lastEnum = GetTickCount64();
    j.enumerated = true;
    if (!j.di && FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, (void**)j.di.GetAddressOf(), nullptr))) {
        logf("DirectInput8Create failed");
        return;
    }
    std::vector<GUID> found;
    j.di->EnumDevices(DI8DEVCLASS_GAMECTRL, enumCb, &found, DIEDFL_ATTACHEDONLY);
    std::vector<Dev> next;
    HWND hw = mainWindow();
    for (const GUID& g : found) {
        auto old = std::find_if(j.devs.begin(), j.devs.end(), [&](const Dev& d) { return d.guid == g; });
        if (old != j.devs.end()) { next.push_back(*old); continue; }
        const std::string gs = guidToStr(g);
        ComPtr<IDirectInputDevice8W> d;
        HRESULT hr = j.di->CreateDevice(g, &d, nullptr);
        if (FAILED(hr)) { failOnce(j, gs, "CreateDevice", hr); continue; }
        hr = d->SetDataFormat(&c_dfDIJoystick2);
        if (FAILED(hr)) { failOnce(j, gs, "SetDataFormat", hr); continue; }
        hr = d->SetCooperativeLevel(hw, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
        if (FAILED(hr)) { failOnce(j, gs, "SetCooperativeLevel", hr); continue; }
        HRESULT ha = d->Acquire();
        if (FAILED(ha)) failOnce(j, gs, "Acquire", ha);
        if (j.diagLogged.insert(gs + "|opened").second) {
            DIDEVICEINSTANCEW inst = {}; inst.dwSize = sizeof inst;
            DIDEVCAPS caps = {}; caps.dwSize = sizeof caps;
            bool gi = SUCCEEDED(d->GetDeviceInfo(&inst)), gc = SUCCEEDED(d->GetCapabilities(&caps));
            logf("joy: opened %s \"%s\" buttons=%lu hwnd=%s(0x%p) acquire=0x%08lX", gs.c_str(), gi ? narrow(inst.tszProductName).c_str() : "?", gc ? (unsigned long)caps.dwButtons : 0UL,
                 hw == GetDesktopWindow() ? "DESKTOP-fallback" : "main", (void*)hw, (unsigned long)ha);
        }
        next.push_back({g, d});
    }
    j.devs.swap(next);
}

bool parseGuid(const std::string& s, GUID& out) {
    std::wstring w(s.begin(), s.end());
    if (w.empty()) return false;
    if (w.front() != L'{') w = L"{" + w + L"}";
    return SUCCEEDED(CLSIDFromString(w.c_str(), &out));
}

}  // namespace

void joy_refresh() {
    J& j = J_();
    std::lock_guard<std::mutex> l(j.mu);
    enumerate(j);
}

bool joy_guid_equal(const std::string& a, const std::string& b) {
    GUID x, y;
    return parseGuid(a, x) && parseGuid(b, y) && x == y;
}

bool joy_down(const std::string& guidStr, int n) {
    if (n < 1 || n > 128) return false;
    J& j = J_();
    std::lock_guard<std::mutex> l(j.mu);
    GUID g;
    if (!parseGuid(guidStr, g)) {
        if (j.missLogged.insert(guidStr).second) logf("joy_down: bad GUID '%s'", guidStr.c_str());
        return false;
    }
    auto find = [&] { return std::find_if(j.devs.begin(), j.devs.end(), [&](const Dev& d) { return d.guid == g; }); };
    auto it = find();
    if (it == j.devs.end()) {
        if (!j.enumerated || GetTickCount64() - j.lastEnum >= RETRY_MS) { enumerate(j); it = find(); }
        if (it == j.devs.end()) {
            if (j.missLogged.insert(guidStr).second) logf("joy_down: device %s not found", guidStr.c_str());
            return false;
        }
    }
    DIJOYSTATE2 st;
    const std::string gs = guidToStr(g);
    HRESULT hr = it->dev->Poll();
    if (FAILED(hr)) { failOnce(j, gs, "Poll", hr); HRESULT ha = it->dev->Acquire(); if (FAILED(ha)) failOnce(j, gs, "Acquire", ha); it->dev->Poll(); }
    hr = it->dev->GetDeviceState(sizeof st, &st);
    if (FAILED(hr)) {
        failOnce(j, gs, "GetDeviceState", hr);
        HRESULT ha = it->dev->Acquire();
        if (FAILED(ha)) failOnce(j, gs, "Acquire", ha);
        hr = it->dev->GetDeviceState(sizeof st, &st);
        if (FAILED(hr)) failOnce(j, gs, "GetDeviceState(retry)", hr);
    }
    if (SUCCEEDED(hr) && j.diagLogged.insert(gs + "|firstread").second) logf("joy: %s first GetDeviceState ok", gs.c_str());
    return SUCCEEDED(hr) && (st.rgbButtons[n - 1] & 0x80);
}

}  // namespace gc
