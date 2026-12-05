// osk.cpp - the menu's own on-screen keyboard, for text fields used with a controller (menu text rows and plugin HUD
// fields, ov.cpp). Drawn in the menu's style: the keys in the bottom half of the screen, the field's name and the text
// being typed in large type, centred, in the top half, so nothing covers what is typed.
//   text fields: letters (shift, a symbols page), digits, space;  number fields (SWR_INPUT_NUMBER): a keypad;
//   address fields (SWR_INPUT_HOSTPORT): the keypad with . and :, and ABC for the letters of a host name.
//   PASTE (or Ctrl+V) types the clipboard's text in.
// A field opens it on confirm (A) while it has the controller's focus; the field's own filter decides which keys work.
// Controller (Xbox names): the stick / d-pad pick a key, A types it, X deletes, Y types a space, LB / RB move the text
// cursor, LT is shift, RT the symbols page, + is Done (Enter), B leaves the field keeping the text. The keyboard and
// mouse work too (typing goes into the text, Left / Right move the cursor while typing).
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <atomic>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>
#include "imgui.h"
#include "imgui_internal.h"
#include "ui.h"
#include "../plugin/swr_plugin.h"

using namespace ui;

namespace {
std::atomic<bool> g_pad_last{false};   // the last input came from a controller
std::atomic<bool> g_open_any{false};   // for the main thread (ov_pad): the keyboard has the controller

enum { K_SHIFT = -1, K_SYM = -2, K_BS = -3, K_DONE = -4, K_ABC = -5, K_PAD = -6, K_PASTE = -7 };
struct Key { const char* label; int code; float w; };
enum Mode { M_LETTERS, M_SYMBOLS, M_PAD };
typedef std::vector<std::vector<Key>> Layout;

Layout letters(int filter) {
    Layout L(5);
    for (const char* c = "1234567890-"; *c; c++) L[0].push_back({nullptr, *c, 1});
    for (const char* c = "qwertyuiop/"; *c; c++) L[1].push_back({nullptr, *c, 1});
    for (const char* c = "asdfghjkl:"; *c; c++) L[2].push_back({nullptr, *c, 1});
    L[3].push_back({"SHIFT", K_SHIFT, 1.5f}); for (const char* c = "zxcvbnm."; *c; c++) L[3].push_back({nullptr, *c, 1}); L[3].push_back({"DEL", K_BS, 1.5f});
    L[4] = {{filter == SWR_INPUT_HOSTPORT ? "123" : "#+=", filter == SWR_INPUT_HOSTPORT ? K_PAD : K_SYM, 2}, {"PASTE", K_PASTE, 2}, {"SPACE", ' ', 5}, {"DONE", K_DONE, 2}};
    return L;
}
Layout symbols() {
    Layout L(5);
    for (const char* c = "1234567890"; *c; c++) L[0].push_back({nullptr, *c, 1});
    for (const char* c = "!@#$%^&*()"; *c; c++) L[1].push_back({nullptr, *c, 1});
    for (const char* c = "-_=+[]{};:"; *c; c++) L[2].push_back({nullptr, *c, 1});
    for (const char* c = "'\",./?<>\\"; *c; c++) L[3].push_back({nullptr, *c, 1}); L[3].push_back({"DEL", K_BS, 1});
    L[4] = {{"ABC", K_ABC, 2}, {"PASTE", K_PASTE, 2}, {"SPACE", ' ', 4}, {"DONE", K_DONE, 2}};
    return L;
}
Layout keypad(int filter) {
    Layout L(5);
    for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) L[r].push_back({nullptr, '1' + r * 3 + c, 1});
    if (filter == SWR_INPUT_HOSTPORT) L[3] = {{nullptr, ':', 1}, {nullptr, '0', 1}, {nullptr, '.', 1}};
    else L[3] = {{nullptr, '-', 1}, {nullptr, '0', 1}, {nullptr, '.', 1}};
    if (filter == SWR_INPUT_HOSTPORT) L[4] = {{"ABC", K_ABC, 0.75f}, {"PASTE", K_PASTE, 0.75f}, {"DEL", K_BS, 0.75f}, {"DONE", K_DONE, 0.75f}};
    else L[4] = {{"PASTE", K_PASTE, 1}, {"DEL", K_BS, 1}, {"DONE", K_DONE, 1}};
    return L;
}

bool allowed(unsigned ch, int filter) {   // the same rules as the field's own filter (ov.cpp swr_filter)
    if (ch < 32 || ch == 127) return false;
    bool an = ch < 128 && isalnum((int)ch);
    switch (filter) {
    case SWR_INPUT_ALNUM: return an;
    case SWR_INPUT_HOSTPORT: return an || ch == '.' || ch == ':' || ch == '-' || ch == '[' || ch == ']' || ch == '/';
    case SWR_INPUT_NUMBER: return (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
    }
    return true;
}

struct State {
    bool open = false, seen = false, shift = false, hud = false;
    ImGuiID id = 0; ImGuiWindow* win = nullptr;
    std::string label, text; int cap = 0, filter = 0;
    Mode mode = M_LETTERS; int row = 1, col = 0;
    int result = 0;   // for the field: 1 Done (Enter), 2 left keeping the text (B), -1 closed (Esc on a HUD field)
    int cur = 0;      // the text cursor (byte offset)
    ImGuiID refocus_id = 0;
    double t_open = 0;
    float mx = -1, my = -1; bool click = false;
    bool refocus = false;   // closed: the menu's focus goes back to the field at the next frame's start   // the mouse, kept here while open (the menu under the keys gets none)
} K;

Layout layout() { return K.mode == M_PAD ? keypad(K.filter) : K.mode == M_SYMBOLS ? symbols() : letters(K.filter); }
float key_center(const std::vector<Key>& row, int c) { float x = 0; for (int i = 0; i < c; i++) x += row[i].w; return x + row[c].w / 2; }
float row_width(const std::vector<Key>& row) { float x = 0; for (auto& k : row) x += k.w; return x; }
bool key_ok(const Key& k) {
    if (k.code >= 32) return allowed((unsigned)k.code, K.filter);
    if (k.code == K_SYM) return K.filter == SWR_INPUT_ANY;
    return true;
}
std::string key_text(const Key& k) {
    if (k.label) return k.code == K_SHIFT && K.shift ? "SHIFT" : k.label;
    char c = (char)k.code; if (K.shift && c >= 'a' && c <= 'z') c = (char)toupper(c);
    return std::string(1, c);
}

void close(int result) {
    K.result = result; K.open = false; g_open_any = false;
    K.refocus = !K.hud && K.win && K.id; K.refocus_id = K.id;
}
void type_char(unsigned ch) {
    if (!allowed(ch, K.filter)) return;
    char u[5] = {}; int n;
    if (ch < 0x80) { u[0] = (char)ch; n = 1; } else if (ch < 0x800) { u[0] = (char)(0xC0 | ch >> 6); u[1] = (char)(0x80 | (ch & 63)); n = 2; }
    else { u[0] = (char)(0xE0 | ch >> 12); u[1] = (char)(0x80 | (ch >> 6 & 63)); u[2] = (char)(0x80 | (ch & 63)); n = 3; }
    if ((int)(K.text.size() + n) > K.cap - 1) return;
    if (K.cur < 0 || K.cur > (int)K.text.size()) K.cur = (int)K.text.size();
    K.text.insert((size_t)K.cur, u, (size_t)n); K.cur += n;
}
void cursor(int d) {   // one character left / right
    int c = K.cur, n = (int)K.text.size();
    if (d < 0 && c > 0) { c--; while (c > 0 && ((unsigned char)K.text[c] & 0xC0) == 0x80) c--; }
    if (d > 0 && c < n) { c++; while (c < n && ((unsigned char)K.text[c] & 0xC0) == 0x80) c++; }
    K.cur = c;
}
// the clipboard's text, typed in: the characters the field takes, up to its length (line breaks become spaces)
void paste() {
    const char* s = ImGui::GetClipboardText(); if (!s) return;
    for (const unsigned char* p = (const unsigned char*)s; *p;) {
        unsigned ch = *p++;
        if (ch >= 0xC0) { int n = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1; ch &= 0x3F >> n; while (n-- && (*p & 0xC0) == 0x80) ch = ch << 6 | (*p++ & 63); }
        if (ch == '\r') continue; if (ch == '\n' || ch == '\t') ch = ' ';
        if (ch <= 0xFFFF) type_char(ch);
    }
}
void backspace() { int e = K.cur; if (e <= 0) return; cursor(-1); K.text.erase((size_t)K.cur, (size_t)(e - K.cur)); }
void press(const Key& k) {
    if (!key_ok(k)) return;
    switch (k.code) {
    case K_SHIFT: K.shift = !K.shift; return;
    case K_SYM: K.mode = M_SYMBOLS; K.shift = false; return;
    case K_ABC: K.mode = M_LETTERS; return;
    case K_PAD: K.mode = M_PAD; return;
    case K_BS: backspace(); return;
    case K_PASTE: paste(); return;
    case K_DONE: close(1); return;
    }
    unsigned ch = (unsigned)k.code; if (K.shift && ch >= 'a' && ch <= 'z') { ch = (unsigned)toupper((int)ch); K.shift = false; }
    type_char(ch);
}
void clamp_sel() {
    Layout L = layout(); if (K.row < 0) K.row = 0; if (K.row >= (int)L.size()) K.row = (int)L.size() - 1;
    if (K.col >= (int)L[K.row].size()) K.col = (int)L[K.row].size() - 1; if (K.col < 0) K.col = 0;
}
void move(int dx, int dy) {
    Layout L = layout(); clamp_sel();
    if (dx) { int n = (int)L[K.row].size(); K.col = (K.col + dx + n) % n; }
    if (dy) {
        float cx = key_center(L[K.row], K.col) - row_width(L[K.row]) / 2;   // rows are centred
        K.row = (K.row + dy + (int)L.size()) % (int)L.size();
        int best = 0; float bd = 1e9f;
        for (int c = 0; c < (int)L[K.row].size(); c++) { float d = fabsf(key_center(L[K.row], c) - row_width(L[K.row]) / 2 - cx); if (d < bd) { bd = d; best = c; } }
        K.col = best;
    }
}
} // namespace

void osk_input_was_pad(bool pad) { g_pad_last = pad; }
bool osk_pad_last() { return g_pad_last; }
bool osk_open() { return g_open_any; }

// right after a text field's ImGui::InputText (the field is the last item). open: the keyboard opens for it now.
// While it is open for this field, buf holds the keyboard's text. Returns 1 on Done (Enter), 2 when the player left
// it keeping the text (B), -1 when it was closed (Esc), else 0
int osk_field(const char* label, char* buf, int cap, int filter, bool open, bool hud) {
    ImGuiID id = ImGui::GetItemID();
    if (open && !K.open) {
        K = State(); K.open = true; g_open_any = true; K.id = id; K.win = ImGui::GetCurrentWindow(); K.hud = hud;
        K.label = label && *label ? label : "Text"; K.text = buf ? buf : ""; K.cap = cap > 1 ? cap : 2; K.filter = filter;
        if ((int)K.text.size() > K.cap - 1) K.text.resize(K.cap - 1);
        K.mode = filter == SWR_INPUT_NUMBER || filter == SWR_INPUT_HOSTPORT ? M_PAD : M_LETTERS;
        K.row = K.mode == M_PAD ? 0 : 1; K.col = 0; K.t_open = ImGui::GetTime(); K.cur = (int)K.text.size();
    }
    if (K.id != id) return 0;
    if (K.open) { K.seen = true; if (buf && cap > 0) snprintf(buf, (size_t)cap, "%s", K.text.c_str()); return 0; }
    int r = K.result; K.result = 0; if (r) { if (buf && cap > 0) snprintf(buf, (size_t)cap, "%s", K.text.c_str()); K.id = 0; }
    return r;
}
bool osk_open_for(ImGuiID id) { return K.open && K.id == id; }

void osk_frame_begin() {   // after ImGui::NewFrame
    K.seen = false;
    if (K.refocus) { K.refocus = false; if (K.refocus_id && K.win) { ImGui::FocusWindow(K.win); ImGui::SetFocusID(K.refocus_id, K.win); ImGui::GetCurrentContext()->NavCursorVisible = true; } }   // back on the field
}

// controller input while the keyboard is open (taken from the menu). face: the left (X) and top (Y) face buttons
// pressed this frame, bit 0 left, bit 1 top
void osk_nav(bool up, bool down, bool left, bool right, const bool act[NAV_COUNT], int page, int face) {
    if (!K.open) return;
    if (up) move(0, -1); if (down) move(0, 1); if (left) move(-1, 0); if (right) move(1, 0);
    if (act[NAV_CONFIRM]) { Layout L = layout(); clamp_sel(); press(L[K.row][K.col]); }
    if (!K.open) return;
    if (face & 1) backspace();
    if (face & 2) type_char(' ');
    if (act[NAV_PREV]) cursor(-1);
    if (act[NAV_NEXT]) cursor(1);
    if (page < 0 && K.mode != M_PAD) K.shift = !K.shift;
    if (page > 0) { if (K.mode == M_LETTERS && K.filter == SWR_INPUT_ANY) K.mode = M_SYMBOLS; else if (K.mode == M_SYMBOLS) K.mode = M_LETTERS; else if (K.mode == M_PAD && K.filter == SWR_INPUT_HOSTPORT) K.mode = M_LETTERS; else if (K.filter == SWR_INPUT_HOSTPORT) K.mode = M_PAD; clamp_sel(); }
    if (act[NAV_PLAY]) close(1);
    else if (act[NAV_BACK]) close(2);
}
// the PC keyboard while it is open: typing goes into the text
bool osk_key(ImGuiKey key) {
    if (!K.open) return false;
    switch (key) {
    case ImGuiKey_Enter: case ImGuiKey_KeypadEnter: close(1); break;
    case ImGuiKey_Escape: close(-1); break;
    case ImGuiKey_Backspace: backspace(); break;
    case ImGuiKey_UpArrow: move(0, -1); break; case ImGuiKey_DownArrow: move(0, 1); break;
    case ImGuiKey_LeftArrow: if (g_pad_last) move(-1, 0); else cursor(-1); break;
    case ImGuiKey_RightArrow: if (g_pad_last) move(1, 0); else cursor(1); break;
    case ImGuiKey_Home: K.cur = 0; break; case ImGuiKey_End: K.cur = (int)K.text.size(); break;
    case ImGuiKey_Delete: if (K.cur < (int)K.text.size()) { cursor(1); backspace(); } break;
    default: break;
    }
    return true;
}
void osk_mouse(float x, float y, int button, int down) { if (button < 0) { K.mx = x; K.my = y; } else if (button == 0 && down) K.click = true; }
bool osk_char(unsigned c) { if (!K.open) return false; if (c == 22) paste(); else if (c >= 32) type_char(c); return true; }   // 22: Ctrl+V

// draws it (after everything else): the text in the top half, the keys in the bottom half. prompts: the controller's
// button hints at the given position (ov.cpp prompt_bar with the player's bindings)
void osk_draw(float W, float H, const std::function<void(ImVec2)>& prompts) {
    if (K.open && !K.seen) { K.open = false; g_open_any = false; K.id = 0; }   // the field is gone (another tab, the chat closed)
    if (!K.open) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    float t = (float)std::min(1.0, (ImGui::GetTime() - K.t_open) / 0.15);
    dl->AddRectFilled({0, 0}, {W, H}, IM_COL32(1, 3, 8, (int)(200 * t)));
    // top half: the field and its text, centred
    {
        float pw = std::min(W * 0.8f, S(1300)), fs = S(46), ph = fs + S(110), x = (W - pw) / 2, y = H * 0.25f - ph / 2;
        chamfer_rect(dl, {x, y}, {x + pw, y + ph}, S(14), IM_COL32(5, 10, 19, 245), C_CYAN, 1);
        dl->AddRectFilled({x, y}, {x + S(220), y + S(3)}, C_RED);
        ImVec2 ls = ImGui::GetFont()->CalcTextSizeA(S(20), FLT_MAX, 0, K.label.c_str());
        dl->AddText(ImGui::GetFont(), S(20), {x + (pw - ls.x) / 2, y + S(16)}, C_DIM, K.label.c_str());
        std::string shown = K.text;
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, shown.c_str());
        float tx = x + (pw - ts.x) / 2, ty = y + S(52), maxw = pw - S(80);
        if (ts.x > maxw) tx = x + S(40) + maxw - ts.x;   // long text: its end stays in view
        dl->PushClipRect({x + S(30), y}, {x + pw - S(30), y + ph}, true);
        if (shown.empty()) { const char* hint = K.mode == M_PAD ? "Type a number" : "Type here"; ImVec2 hs = ImGui::GetFont()->CalcTextSizeA(fs * 0.7f, FLT_MAX, 0, hint);
            dl->AddText(ImGui::GetFont(), fs * 0.7f, {x + (pw - hs.x) / 2, ty + (fs - hs.y) / 2}, IM_COL32(120, 140, 165, 120), hint); tx = x + pw / 2; ts.x = 0; }
        else dl->AddText(ImGui::GetFont(), fs, {tx, ty}, IM_COL32(255, 255, 255, 255), shown.c_str());
        { float cx = shown.empty() ? 0 : ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, shown.c_str(), shown.c_str() + std::min(K.cur, (int)shown.size())).x;
          if (fmod(ImGui::GetTime(), 1.0) < 0.6) dl->AddRectFilled({tx + cx + S(1), ty + S(4)}, {tx + cx + S(5), ty + fs - S(2)}, C_CYAN); }
        dl->PopClipRect();
        char cnt[32]; snprintf(cnt, sizeof cnt, "%d / %d", (int)K.text.size(), K.cap - 1);
        ImVec2 cs = ImGui::GetFont()->CalcTextSizeA(S(16), FLT_MAX, 0, cnt);
        dl->AddText(ImGui::GetFont(), S(16), {x + pw - cs.x - S(20), y + ph - cs.y - S(10)}, C_DIM, cnt);
    }
    // bottom half: the keys
    Layout L = layout(); clamp_sel();
    float units = 0; for (auto& r : L) units = std::max(units, row_width(r));
    float kh = std::min(S(74), (H * 0.42f - S(90)) / (float)L.size()), gap = S(8);
    float ku = K.mode == M_PAD ? kh * 1.6f : std::min((std::min(W * 0.86f, S(1300)) - S(60)) / units, kh * 1.25f);
    float kw = ku * units + gap * 2, pw = std::max(kw + S(60), S(900)), ph = L.size() * (kh + gap) + S(96);
    float x0 = (W - pw) / 2, y0 = H - ph - S(24) + (1 - t) * S(30);
    chamfer_rect(dl, {x0, y0}, {x0 + pw, y0 + ph}, S(18), IM_COL32(5, 10, 19, 250), C_LINE, 1);
    dl->AddRectFilled({x0, y0}, {x0 + S(220), y0 + S(3)}, C_RED);
    bool click = K.click; K.click = false;
    for (int r = 0; r < (int)L.size(); r++) {
        float rw = row_width(L[r]) * ku, x = x0 + (pw - rw) / 2, y = y0 + S(30) + r * (kh + gap);
        for (int c = 0; c < (int)L[r].size(); c++) {
            const Key& k = L[r][c]; ImVec2 a(x + gap / 2, y), b(x + k.w * ku - gap / 2, y + kh);
            bool sel = r == K.row && c == K.col, ok = key_ok(k);
            bool hov = K.mx >= a.x && K.mx < b.x && K.my >= a.y && K.my < b.y;
            if (hov && click) { K.row = r; K.col = c; press(k); if (!K.open) return; }
            bool special = k.code < 32 && k.code != ' ';
            bool lit = (k.code == K_SHIFT && K.shift);
            ImU32 fill = sel ? IM_COL32(226, 30, 44, 235) : lit ? IM_COL32(64, 214, 255, 70) : hov ? IM_COL32(28, 52, 84, 255) : special ? IM_COL32(14, 28, 46, 255) : IM_COL32(20, 36, 58, 255);
            chamfer_rect(dl, a, b, S(6), fill, sel ? IM_COL32(255, 255, 255, 255) : k.code == K_DONE ? C_RED : C_LINE, sel ? S(2) : 1);
            if (sel) chamfer_rect(dl, {a.x - S(3), a.y - S(3)}, {b.x + S(3), b.y + S(3)}, S(7), 0, C_CYAN_DIM, S(1.5f));
            std::string txt = key_text(k); float fs = special || k.code == ' ' ? S(19) : S(28);
            ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, txt.c_str());
            dl->AddText(ImGui::GetFont(), fs, {(a.x + b.x) / 2 - ts.x / 2, (a.y + b.y) / 2 - ts.y / 2},
                        !ok ? IM_COL32(120, 140, 165, 70) : sel ? IM_COL32(255, 255, 255, 255) : special ? C_CYAN : C_TEXT, txt.c_str());
            x += k.w * ku;
        }
    }
    if (prompts) prompts({x0 + S(30), y0 + ph - S(52)});
}
