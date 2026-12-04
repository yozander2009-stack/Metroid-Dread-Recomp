// osk.cpp - the system's on-screen keyboard for text fields opened with a controller (menu text rows and plugin HUD
// fields, ov.cpp). Which keyboard depends on where the game runs:
//   - under Steam (SteamOS / Steam Deck, or any launch from Steam: SteamGameId, SteamAppId, SteamDeck, SteamOS in the
//     environment): the Steam keyboard, opened with the steam://open/keyboard URL (no Steam SDK needed, works for
//     non-Steam shortcuts too); it types into the game window as key presses
//   - else on Windows: the Windows touch keyboard (TabTip, toggled through its ITipInvocation COM interface)
// While the keyboard shows, a panel in the top half of the screen repeats the field and its text, so the keyboard
// (bottom half) never covers what is being typed.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include "imgui.h"
#include "ui.h"

using namespace ui;

namespace {
std::atomic<bool> g_pad_last{false};   // the last input came from a controller
enum Kind { OSK_NONE, OSK_STEAM, OSK_WINDOWS };
Kind kind() {
    static int k = -1;
    if (k < 0) {
        const char* e[] = { "SteamDeck", "SteamOS", "SteamGameId", "SteamAppId" };
        k = OSK_NONE;
        for (const char* v : e) { const char* s = getenv(v); if (s && *s && strcmp(s, "0")) { k = OSK_STEAM; break; } }
#ifdef _WIN32
        if (k == OSK_NONE) k = OSK_WINDOWS;
#endif
    }
    return (Kind)k;
}

#ifdef _WIN32
// TabTip: ITipInvocation::Toggle shows or hides it; IFrameworkInputPane::Location says whether it shows
struct ITipInvocation : public IUnknown { virtual HRESULT STDMETHODCALLTYPE Toggle(HWND wnd) = 0; };
struct IFrameworkInputPane : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Advise(IUnknown*, DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE AdviseWithHWND(HWND, IUnknown*, DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Unadvise(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE Location(RECT*) = 0;
};
const CLSID CLSID_UIHostNoLaunch = {0x4CE576FA, 0x83DC, 0x4F88, {0x95, 0x1C, 0x9D, 0x07, 0x82, 0xB4, 0xE3, 0x76}};
const IID IID_ITipInvocation = {0x37C994E7, 0x432B, 0x4834, {0xA2, 0xF7, 0xDC, 0xE1, 0xF1, 0x3B, 0x83, 0x4B}};
const CLSID CLSID_FrameworkInputPane = {0xD5120AA3, 0x46BA, 0x44C5, {0x82, 0x2D, 0xCA, 0x80, 0x92, 0xC1, 0xFC, 0x72}};
const IID IID_IFrameworkInputPane = {0x5752238B, 0x24F0, 0x495A, {0x82, 0xF1, 0x2F, 0xD5, 0x93, 0x05, 0x67, 0x96}};
bool tabtip_visible() {
    IFrameworkInputPane* p = nullptr; bool vis = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_FrameworkInputPane, nullptr, CLSCTX_INPROC_SERVER, IID_IFrameworkInputPane, (void**)&p)) && p) {
        RECT r{}; if (SUCCEEDED(p->Location(&r))) vis = r.right > r.left && r.bottom > r.top;
        p->Release();
    }
    return vis;
}
bool tabtip_toggle() {
    ITipInvocation* t = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_UIHostNoLaunch, nullptr, CLSCTX_INPROC_HANDLER | CLSCTX_LOCAL_SERVER, IID_ITipInvocation, (void**)&t);
    if (FAILED(hr) || !t) return false;
    t->Toggle(GetDesktopWindow()); t->Release();
    return true;
}
void tabtip(bool show) {   // a worker thread (COM, and starting TabTip can take a moment)
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (tabtip_visible() != show) {
        if (!tabtip_toggle() && show) {   // TabTip not running yet: start it, then toggle
            wchar_t path[MAX_PATH]; ExpandEnvironmentStringsW(L"%CommonProgramFiles%\\microsoft shared\\ink\\TabTip.exe", path, MAX_PATH);
            ShellExecuteW(nullptr, L"open", path, nullptr, nullptr, SW_SHOWNOACTIVATE);
            for (int i = 0; i < 10 && !tabtip_toggle(); i++) Sleep(150);
        }
    }
    CoUninitialize();
}
#endif

std::mutex g_req_m;
void request(bool show) {
    std::thread([show] {
        std::lock_guard<std::mutex> l(g_req_m);
        switch (kind()) {
        case OSK_STEAM:
#ifdef _WIN32
            ShellExecuteA(nullptr, "open", show ? "steam://open/keyboard" : "steam://close/keyboard", nullptr, nullptr, SW_SHOWNOACTIVATE);
#else
            if (system(show ? "xdg-open steam://open/keyboard >/dev/null 2>&1 &" : "xdg-open steam://close/keyboard >/dev/null 2>&1 &")) {}
#endif
            break;
#ifdef _WIN32
        case OSK_WINDOWS: tabtip(show); break;
#endif
        default: break;
        }
    }).detach();
}

ImGuiID g_shown_for;   // the field the keyboard was opened for (0: none)
}

// the input that came last: a controller (ov_pad) or the keyboard / mouse (ov_wndproc)
void osk_input_was_pad(bool pad) { g_pad_last = pad; }

// right after a text field's ImGui::InputText (the field is the last item): opens the keyboard when the field is
// activated with a controller, closes it when the field is left, and draws the top-half panel meanwhile
void osk_field(const char* label, const char* text) {
    ImGuiID id = ImGui::GetItemID();
    if (ImGui::IsItemActivated() && g_pad_last && kind() != OSK_NONE) { g_shown_for = id; request(true); }
    if (g_shown_for != id) return;
    if (!ImGui::IsItemActive()) { g_shown_for = 0; request(false); return; }
    ImGuiIO& io = ImGui::GetIO(); float W = io.DisplaySize.x, H = io.DisplaySize.y;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled({0, 0}, {W, H}, IM_COL32(0, 0, 0, 150));
    float pw = W * 0.7f, x = (W - pw) / 2, y = H * 0.12f, fs = S(34);
    float ph = fs + S(96);
    chamfer_rect(dl, {x, y}, {x + pw, y + ph}, S(12), IM_COL32(5, 10, 19, 245), C_CYAN, 1);
    dl->AddRectFilled({x, y}, {x + S(5), y + ph}, C_RED);
    dl->AddText(ImGui::GetFont(), S(20), {x + S(28), y + S(14)}, C_DIM, label && *label ? label : "Text");
    ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, text ? text : "");
    float tx = x + S(28), ty = y + S(44);
    dl->AddText(ImGui::GetFont(), fs, {tx, ty}, C_TEXT, text ? text : "");
    if (fmod(ImGui::GetTime(), 1.0) < 0.6) dl->AddRectFilled({tx + ts.x + S(3), ty + S(2)}, {tx + ts.x + S(6), ty + fs}, C_CYAN);
}
