#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include "unlock_panel.h"

namespace {

constexpr int kLW = 660;
constexpr int kLH = 760;
constexpr UINT WM_APP_TOGGLE_PANEL_UI = WM_APP + 1;

struct RectI { int l, t, r, b; };
constexpr RectI RFPS_SLIDER{44, 188, 616, 204};
constexpr RectI RFOV_SLIDER{44, 314, 616, 330};
constexpr RectI RRENDER_SLIDER{44, 446, 616, 462};
constexpr RectI RFPS_VALUE{44, 144, 200, 180};
constexpr RectI RFOV_VALUE{44, 272, 200, 308};
constexpr RectI RRENDER_VALUE{44, 402, 200, 438};
constexpr RectI RFPS_BTN[4] = {{368, 144, 424, 176}, {430, 144, 486, 176},
                               {492, 144, 548, 176}, {554, 144, 610, 176}};
constexpr RectI RFOV_ENABLE{466, 230, 620, 258};
constexpr RectI RFOV_RECOVER{466, 266, 630, 294};
constexpr RectI RRENDER_ENABLE{466, 362, 580, 390};
constexpr RectI RBURST{40, 514, 320, 546};
constexpr RectI RBG{340, 514, 620, 546};
constexpr RectI RGUARD{40, 550, 350, 582};
constexpr RectI RCLAMP[3] = {{220, 586, 330, 618}, {338, 586, 448, 618}, {456, 586, 566, 618}};
constexpr RectI RMIN{584, 18, 614, 48};
constexpr RectI RCLOSE{620, 18, 650, 48};

const COLORREF C_BG = RGB(12, 16, 25);
const COLORREF C_CARD = RGB(21, 28, 42);
const COLORREF C_CARD_HI = RGB(26, 35, 52);
const COLORREF C_BORDER = RGB(39, 51, 72);
const COLORREF C_TEXT = RGB(232, 239, 250);
const COLORREF C_MUTED = RGB(138, 153, 180);
const COLORREF C_ACCENT = RGB(75, 208, 194);
const COLORREF C_ACCENT2 = RGB(94, 145, 243);
const COLORREF C_GREEN = RGB(72, 200, 140);
const COLORREF C_AMBER = RGB(245, 180, 80);
const COLORREF C_OFF = RGB(47, 60, 84);
const COLORREF C_FIELD = RGB(15, 21, 34);
const COLORREF NO_BORDER = static_cast<COLORREF>(0xFFFFFFFFu);

struct Panel {
    HWND hwnd = nullptr;
    bool top_level = false;
    UnlockPanelBackend backend{};
    UnlockPanelState st{};
    float sx = 1.0f;
    float sy = 1.0f;
    int drag = 0; // 1 fps, 2 fov, 3 render
    int edit = 0; // 1 fps, 2 fov, 3 render
    wchar_t edit_buf[32]{};
    HFONT f_title = nullptr;
    HFONT f_sub = nullptr;
    HFONT f_card = nullptr;
    HFONT f_value = nullptr;
    HFONT f_label = nullptr;
    HFONT f_small = nullptr;
};

bool InRect(const RectI& r, float x, float y) {
    return x >= r.l && x <= r.r && y >= r.t && y <= r.b;
}

RECT ScaleRect(const Panel* p, const RectI& r) {
    return RECT{static_cast<int>(r.l * p->sx), static_cast<int>(r.t * p->sy),
                static_cast<int>(r.r * p->sx), static_cast<int>(r.b * p->sy)};
}

void Apply(Panel* p) {
    if (p->backend.apply) p->backend.apply(p->backend.ctx, &p->st);
}

void Query(Panel* p) {
    if (!p->backend.query) return;
    UnlockPanelState fresh{};
    p->backend.query(p->backend.ctx, &fresh);
    p->st = fresh;
}

float SliderFrac(const RectI& r, float lx) {
    float t = (lx - r.l) / static_cast<float>(r.r - r.l);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return t;
}

int FpsFromX(const RectI& r, float lx) {
    int v = 60 + static_cast<int>(std::lround(SliderFrac(r, lx) * 940.0f));
    if (v < 60) v = 60;
    if (v > 1000) v = 1000;
    return v;
}

float XFromFps(const RectI& r, int v) {
    if (v < 60) v = 60;
    if (v > 1000) v = 1000;
    return r.l + (r.r - r.l) * ((v - 60) / 940.0f);
}

int FovFromX(const RectI& r, float lx) {
    int v = 30 + static_cast<int>(std::lround(SliderFrac(r, lx) * 149.0f));
    if (v < 30) v = 30;
    if (v > 179) v = 179;
    return v;
}

float XFromFov(const RectI& r, int v) {
    if (v < 30) v = 30;
    if (v > 179) v = 179;
    return r.l + (r.r - r.l) * ((v - 30) / 149.0f);
}

float RenderFromX(const RectI& r, float lx) {
    int step = static_cast<int>(std::lround(SliderFrac(r, lx) * 38.0f));
    float v = 0.10f + step * 0.05f;
    if (v < 0.10f) v = 0.10f;
    if (v > 2.00f) v = 2.00f;
    return v;
}

float XFromRender(const RectI& r, float v) {
    if (v < 0.10f) v = 0.10f;
    if (v > 2.00f) v = 2.00f;
    int step = static_cast<int>(std::lround((v - 0.10f) / 0.05f));
    return r.l + (r.r - r.l) * (step / 38.0f);
}

void StartEdit(Panel* p, int which) {
    p->edit = which;
    p->edit_buf[0] = 0;
    if (which == 1) swprintf(p->edit_buf, 32, L"%d", p->st.target_fps);
    else if (which == 2) swprintf(p->edit_buf, 32, L"%d", p->st.fov_target);
    else swprintf(p->edit_buf, 32, L"%.2f", p->st.render_scale);
    SetFocus(p->hwnd);
}

void CommitEdit(Panel* p) {
    if (!p->edit) return;
    if (p->edit_buf[0] != 0) {
        if (p->edit == 1) {
            int v = _wtoi(p->edit_buf);
            if (v < 60) v = 60;
            if (v > 1000) v = 1000;
            p->st.target_fps = v;
        } else if (p->edit == 2) {
            int v = _wtoi(p->edit_buf);
            if (v < 30) v = 30;
            if (v > 179) v = 179;
            p->st.fov_target = v;
        } else {
            float v = static_cast<float>(_wtof(p->edit_buf));
            if (!(v >= 0.10f)) v = 0.10f;
            if (v > 2.00f) v = 2.00f;
            v = std::round(v * 100.0f) / 100.0f;
            p->st.render_scale = v;
        }
        Apply(p);
    }
    p->edit = 0;
}

void SetSliderFromMouse(Panel* p, int which, float lx) {
    if (which == 1) {
        int v = FpsFromX(RFPS_SLIDER, lx);
        if (v != p->st.target_fps) {
            p->st.target_fps = v;
            Apply(p);
        }
    } else if (which == 2) {
        int v = FovFromX(RFOV_SLIDER, lx);
        if (v != p->st.fov_target) {
            p->st.fov_target = v;
            Apply(p);
        }
    } else if (which == 3) {
        float v = RenderFromX(RRENDER_SLIDER, lx);
        if (std::fabs(v - p->st.render_scale) > 0.001f) {
            p->st.render_scale = v;
            Apply(p);
        }
    }
}

HFONT MakeFont(int height, bool bold) {
    return CreateFontW(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
}

void RecreateFonts(Panel* p) {
    if (p->f_title) DeleteObject(p->f_title);
    if (p->f_sub) DeleteObject(p->f_sub);
    if (p->f_card) DeleteObject(p->f_card);
    if (p->f_value) DeleteObject(p->f_value);
    if (p->f_label) DeleteObject(p->f_label);
    if (p->f_small) DeleteObject(p->f_small);
    const float s = p->sx > 0.5f ? p->sx : 1.0f;
    auto h = [&](int base) { return static_cast<int>(base * s + 0.5f); };
    p->f_title = MakeFont(h(25), true);
    p->f_sub = MakeFont(h(13), false);
    p->f_card = MakeFont(h(17), true);
    p->f_value = MakeFont(h(27), true);
    p->f_label = MakeFont(h(14), false);
    p->f_small = MakeFont(h(11), true);
}

void DrawTextW2(HDC dc, const wchar_t* text, RECT r, HFONT font, COLORREF color,
                UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text, -1, &r, fmt);
}

void FillRound(HDC dc, RECT r, COLORREF color, int radius, COLORREF border = NO_BORDER) {
    HBRUSH brush = CreateSolidBrush(color);
    HPEN pen = border == NO_BORDER ? reinterpret_cast<HPEN>(GetStockObject(NULL_PEN))
                                  : CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldB = SelectObject(dc, brush);
    HGDIOBJ oldP = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
    DeleteObject(brush);
    if (border != NO_BORDER) DeleteObject(pen);
}

void DrawSlider(HDC dc, const Panel* p, const RectI& r, float x, COLORREF accent) {
    RECT rr = ScaleRect(p, r);
    int y = (rr.top + rr.bottom) / 2;
    RECT track{rr.left, y - 4, rr.right, y + 4};
    FillRound(dc, track, C_OFF, 8);
    int px = static_cast<int>(x * p->sx);
    if (px > rr.left) {
        RECT fill{rr.left, y - 4, px, y + 4};
        FillRound(dc, fill, accent, 8);
    }
    int radius = static_cast<int>(9 * p->sy);
    HBRUSH b = CreateSolidBrush(C_TEXT);
    HPEN pen = CreatePen(PS_SOLID, 2, accent);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, pen);
    Ellipse(dc, px - radius, y - radius, px + radius, y + radius);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(pen);
}

bool DrawToggle(HDC dc, const Panel* p, const RectI& r, bool on, const wchar_t* label,
                COLORREF accent) {
    RECT sr = ScaleRect(p, r);
    int y = (sr.top + sr.bottom) / 2;
    int sw = static_cast<int>(42 * p->sx), sh = static_cast<int>(24 * p->sy);
    RECT track{sr.left, y - sh / 2, sr.left + sw, y + sh / 2};
    FillRound(dc, track, on ? accent : C_OFF, sh);
    int kr = static_cast<int>(9 * p->sy);
    int kx = on ? track.right - kr - static_cast<int>(3 * p->sx) : track.left + kr + static_cast<int>(3 * p->sx);
    HBRUSH kb = CreateSolidBrush(on ? RGB(12, 20, 28) : C_TEXT);
    HGDIOBJ ob = SelectObject(dc, kb);
    HPEN np = reinterpret_cast<HPEN>(GetStockObject(NULL_PEN));
    HGDIOBJ op = SelectObject(dc, np);
    Ellipse(dc, kx - kr, y - kr, kx + kr, y + kr);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(kb);
    RECT lr{sr.left + static_cast<int>(52 * p->sx), sr.top, sr.right, sr.bottom};
    DrawTextW2(dc, label, lr, p->f_label, on ? C_TEXT : C_MUTED);
    return on;
}

void DrawCard(HDC dc, const Panel* p, int top, int bottom) {
    RECT r = ScaleRect(p, RectI{24, top, 636, bottom});
    FillRound(dc, r, C_CARD, 16, C_BORDER);
}

void PaintPanel(Panel* p, HDC target) {
    RECT client{};
    GetClientRect(p->hwnd, &client);
    HDC mem = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, client.right, client.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(C_BG);
    FillRect(mem, &client, bg);
    DeleteObject(bg);

    auto S = [&](const RectI& r) { return ScaleRect(p, r); };
    auto text = [&](const wchar_t* s, const RECT& r, HFONT f, COLORREF c) {
        DrawTextW2(mem, s, r, f, c);
    };
    auto textIn = [&](const wchar_t* s, const RectI& r, HFONT f, COLORREF c) {
        RECT rr = S(r); text(s, rr, f, c);
    };

    // Header
    int title_x = 28;
    HICON app_icon = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
        static_cast<int>(32 * p->sx), static_cast<int>(32 * p->sy), LR_DEFAULTCOLOR));
    if (app_icon) {
        DrawIconEx(mem, static_cast<int>(28 * p->sx), static_cast<int>(18 * p->sy),
                   app_icon, static_cast<int>(32 * p->sx), static_cast<int>(32 * p->sy),
                   0, nullptr, DI_NORMAL);
        DestroyIcon(app_icon);
        title_x = 72;
    }
    textIn(L"GIorger", RectI{title_x, 14, 400, 44}, p->f_title, C_TEXT);
    textIn(L"GIorger · 帧率、视野与渲染精度 · 署名 Mistcascade",
           RectI{title_x + 2, 46, 450, 66}, p->f_sub, C_MUTED);

    wchar_t status[64];
    COLORREF statusColor = C_AMBER;
    if (p->st.mode == 1 && p->st.agent_ready == 1) {
        wcscpy(status, L"● 已连接"); statusColor = C_GREEN;
    } else if (p->st.mode == 2) {
        wcscpy(status, L"● 兼容模式"); statusColor = C_ACCENT2;
    } else if (p->st.mode == 3) {
        wcscpy(status, L"● 已连接"); statusColor = C_GREEN;
    } else {
        wcscpy(status, L"● 等待游戏");
    }
    RECT pill = S(RectI{356, 22, 570, 54});
    FillRound(mem, pill, C_CARD_HI, 24, C_BORDER);
    RECT pr{pill.left + static_cast<int>(14 * p->sx), pill.top, pill.right, pill.bottom};
    text(status, pr, p->f_sub, statusColor);

    if (p->top_level) {
        RECT mn = S(RMIN), cl = S(RCLOSE);
        text(L"—", mn, p->f_card, C_MUTED);
        text(L"×", cl, p->f_card, C_MUTED);
    }

    // FPS card
    DrawCard(mem, p, 92, 208);
    textIn(L"帧率", RectI{44, 100, 240, 126}, p->f_card, C_TEXT);
    textIn(L"60–1000 FPS · 仅写入变化值", RectI{44, 124, 300, 140}, p->f_sub, C_MUTED);
    RECT fv = S(RFPS_VALUE);
    FillRound(mem, fv, C_FIELD, 10, p->edit == 1 ? C_ACCENT : C_BORDER);
    wchar_t buf[64];
    if (p->edit == 1) swprintf(buf, 64, L"%s|", p->edit_buf);
    else swprintf(buf, 64, L"%d FPS", p->st.target_fps);
    text(buf, fv, p->f_value, p->edit == 1 ? C_ACCENT : C_TEXT);

    const wchar_t* stepLabels[4] = {L"−10", L"−1", L"+1", L"+10"};
    for (int i = 0; i < 4; ++i) {
        RECT br = S(RFPS_BTN[i]);
        FillRound(mem, br, C_CARD_HI, 9, C_BORDER);
        RECT tr{br.left, br.top, br.right, br.bottom};
        DrawTextW2(mem, stepLabels[i], tr, p->f_label, C_TEXT, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    DrawSlider(mem, p, RFPS_SLIDER, XFromFps(RFPS_SLIDER, p->st.target_fps), C_ACCENT);

    // FOV card
    DrawCard(mem, p, 220, 340);
    textIn(L"视野", RectI{44, 228, 300, 254}, p->f_card, C_TEXT);
    textIn(L"30–179° · 仅调整 (30, 目标值] 区间，瞄准视角不变", RectI{44, 252, 430, 268}, p->f_sub, C_MUTED);
    RECT ov = S(RFOV_VALUE);
    FillRound(mem, ov, C_FIELD, 10, p->edit == 2 ? C_ACCENT : C_BORDER);
    if (p->edit == 2) swprintf(buf, 64, L"%s|", p->edit_buf);
    else swprintf(buf, 64, L"%d°", p->st.fov_target);
    text(buf, ov, p->f_value, (p->edit == 2 || p->st.fov_enabled) ? C_TEXT : C_MUTED);
    DrawToggle(mem, p, RFOV_ENABLE, p->st.fov_enabled != 0, L"启用视野调整", C_ACCENT);
    DrawToggle(mem, p, RFOV_RECOVER, p->st.fov_recover != 0, L"切出/界面恢复", C_ACCENT2);
    DrawSlider(mem, p, RFOV_SLIDER, XFromFov(RFOV_SLIDER, p->st.fov_target), C_ACCENT);

    // Render scale card
    DrawCard(mem, p, 352, 472);
    textIn(L"渲染精度", RectI{44, 360, 300, 386}, p->f_card, C_TEXT);
    textIn(L"0.10–2.00 · 默认 0.80 · 自动记忆", RectI{44, 384, 430, 400}, p->f_sub, C_MUTED);
    RECT rv = S(RRENDER_VALUE);
    FillRound(mem, rv, C_FIELD, 10, p->edit == 3 ? C_ACCENT : C_BORDER);
    if (p->edit == 3) swprintf(buf, 64, L"%s|", p->edit_buf);
    else swprintf(buf, 64, L"%.2f×", p->st.render_scale);
    text(buf, rv, p->f_value, p->edit == 3 ? C_ACCENT : C_TEXT);
    DrawToggle(mem, p, RRENDER_ENABLE, p->st.render_scale_enabled != 0, L"启用调整", C_ACCENT);
    DrawSlider(mem, p, RRENDER_SLIDER, XFromRender(RRENDER_SLIDER, p->st.render_scale), C_ACCENT);

    // Camera / detection card
    DrawCard(mem, p, 484, 672);
    textIn(L"镜头与后台", RectI{44, 492, 300, 518}, p->f_card, C_TEXT);
    DrawToggle(mem, p, RBURST, p->st.burst_camera_disable != 0, L"跳过大招强制锁视角", C_ACCENT);
    DrawToggle(mem, p, RBG, p->st.background_limit != 0, L"后台时限制到 10 FPS", C_ACCENT2);
    DrawToggle(mem, p, RGUARD, p->st.challenge_guard != 0, L"幽境危战安全模式 (F7)", C_AMBER);
    textIn(L"默认关闭：保持实际帧率；开启会强制 ≤120", RectI{360, 550, 628, 582}, p->f_sub, C_MUTED);
    textIn(L"遥测钳制", RectI{44, 588, 216, 618}, p->f_label, C_TEXT);
    const wchar_t* clampLabels[3] = {L"关闭", L"≤ 120", L"60/45/30"};
    for (int i = 0; i < 3; ++i) {
        RECT br = S(RCLAMP[i]);
        const bool sel = p->st.fps_clamp_mode == i;
        FillRound(mem, br, sel ? C_ACCENT2 : C_OFF, 9, sel ? C_ACCENT2 : C_BORDER);
        DrawTextW2(mem, clampLabels[i], br, p->f_label, sel ? RGB(10, 16, 26) : C_MUTED,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Footer/status
    textIn(L"● 状态", RectI{28, 680, 100, 702}, p->f_sub, C_MUTED);
    wchar_t stat[160];
    swprintf(stat, 160, L"目标 %d FPS  ·  实际 %d FPS  ·  心跳 %lld",
             p->st.target_fps, p->st.applied_fps, p->st.heartbeat);
    textIn(stat, RectI{104, 680, 636, 702}, p->f_label, C_TEXT);

    struct Badge { const wchar_t* name; bool on; } badges[] = {
        {L"帧率", p->st.fps_var_found != 0}, {L"钳制", p->st.getter_hooked != 0},
        {L"视野", p->st.fov_hooked != 0}, {L"渲染", p->st.render_hooked != 0},
        {L"镜头", p->st.burst_hooked != 0}};
    int bx = 28;
    for (const auto& b : badges) {
        RectI rr{bx, 706, bx + 76, 730};
        RECT br = S(rr);
        FillRound(mem, br, b.on ? RGB(24, 64, 58) : C_CARD, 8, b.on ? C_ACCENT : C_BORDER);
        DrawTextW2(mem, b.name, br, p->f_small, b.on ? C_ACCENT : C_MUTED,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        bx += 86;
    }
    textIn(L"F8 隐藏/显示  ·  F7 安全模式  ·  配置写入 fps_config.ini 并自动记忆",
           RectI{28, 736, 636, 754}, p->f_sub, C_MUTED);

    BitBlt(target, 0, 0, client.right, client.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void Layout(Panel* p) {
    RECT rc{};
    GetClientRect(p->hwnd, &rc);
    p->sx = rc.right > 0 ? rc.right / static_cast<float>(kLW) : 1.0f;
    p->sy = rc.bottom > 0 ? rc.bottom / static_cast<float>(kLH) : 1.0f;
    if (p->top_level) {
        HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1,
                                      static_cast<int>(20 * p->sx), static_cast<int>(20 * p->sy));
        SetWindowRgn(p->hwnd, rgn, TRUE);
    }
}

LRESULT CALLBACK PanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Panel* p = reinterpret_cast<Panel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        p = reinterpret_cast<Panel*>(cs->lpCreateParams);
        p->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(p));
    }
    if (!p) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_CREATE:
        Layout(p);
        RecreateFonts(p);
        Query(p);
        SetTimer(hwnd, 1, 120, nullptr);
        return 0;

    case WM_SIZE:
        Layout(p);
        RecreateFonts(p);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        PaintPanel(p, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_TIMER:
        if (wp == 1) {
            if (p->drag == 0 && p->edit == 0) {
                UnlockPanelState old = p->st;
                Query(p);
                if (std::memcmp(&old, &p->st, sizeof(old)) != 0) InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_MOUSEMOVE:
        if (p->drag) {
            float lx = static_cast<float>(static_cast<short>(LOWORD(lp))) / p->sx;
            SetSliderFromMouse(p, p->drag, lx);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        float lx = static_cast<float>(static_cast<short>(LOWORD(lp))) / p->sx;
        float ly = static_cast<float>(static_cast<short>(HIWORD(lp))) / p->sy;
        if (p->edit) CommitEdit(p);

        if (p->top_level && InRect(RCLOSE, lx, ly)) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (p->top_level && InRect(RMIN, lx, ly)) {
            ShowWindow(hwnd, SW_MINIMIZE);
            return 0;
        }
        if (InRect(RFPS_VALUE, lx, ly)) { StartEdit(p, 1); InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        if (InRect(RFOV_VALUE, lx, ly)) { StartEdit(p, 2); InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        if (InRect(RRENDER_VALUE, lx, ly)) { StartEdit(p, 3); InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        if (InRect(RFPS_SLIDER, lx, ly)) {
            p->drag = 1; SetCapture(hwnd); SetSliderFromMouse(p, 1, lx);
            InvalidateRect(hwnd, nullptr, FALSE); return 0;
        }
        if (InRect(RFOV_SLIDER, lx, ly)) {
            p->drag = 2; SetCapture(hwnd); SetSliderFromMouse(p, 2, lx);
            InvalidateRect(hwnd, nullptr, FALSE); return 0;
        }
        if (InRect(RRENDER_SLIDER, lx, ly)) {
            p->drag = 3; SetCapture(hwnd); SetSliderFromMouse(p, 3, lx);
            InvalidateRect(hwnd, nullptr, FALSE); return 0;
        }
        static const int steps[4] = {-10, -1, 1, 10};
        for (int i = 0; i < 4; ++i) {
            if (InRect(RFPS_BTN[i], lx, ly)) {
                int v = p->st.target_fps + steps[i];
                if (v < 60) v = 60;
                if (v > 1000) v = 1000;
                p->st.target_fps = v;
                Apply(p);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        auto toggle = [&](const RectI& r, int& field) {
            if (InRect(r, lx, ly)) {
                field = field ? 0 : 1;
                Apply(p);
                InvalidateRect(hwnd, nullptr, FALSE);
                return true;
            }
            return false;
        };
        if (toggle(RFOV_ENABLE, p->st.fov_enabled)) return 0;
        if (toggle(RFOV_RECOVER, p->st.fov_recover)) return 0;
        if (toggle(RRENDER_ENABLE, p->st.render_scale_enabled)) return 0;
        if (toggle(RBURST, p->st.burst_camera_disable)) return 0;
        if (toggle(RBG, p->st.background_limit)) return 0;
        if (toggle(RGUARD, p->st.challenge_guard)) return 0;
        for (int i = 0; i < 3; ++i) {
            if (InRect(RCLAMP[i], lx, ly)) {
                p->st.fps_clamp_mode = i;
                Apply(p);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (p->drag) {
            p->drag = 0;
            ReleaseCapture();
        }
        return 0;

    case WM_MOUSEWHEEL: {
        if (p->edit) break;
        int delta = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1;
        int v = p->st.target_fps + delta;
        if (v < 60) v = 60;
        if (v > 1000) v = 1000;
        if (v != p->st.target_fps) {
            p->st.target_fps = v;
            Apply(p);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (p->edit) {
            if (wp == VK_RETURN) { CommitEdit(p); InvalidateRect(hwnd, nullptr, FALSE); return 0; }
            if (wp == VK_ESCAPE) { p->edit = 0; InvalidateRect(hwnd, nullptr, FALSE); return 0; }
        }
        break;

    case WM_CHAR:
        if (p->edit) {
            wchar_t ch = static_cast<wchar_t>(wp);
            size_t len = wcslen(p->edit_buf);
            if (ch == L'\r') { CommitEdit(p); }
            else if (ch == 27) { p->edit = 0; }
            else if (ch == L'\b') { if (len > 0) p->edit_buf[len - 1] = 0; }
            else if (ch >= L'0' && ch <= L'9' && len < 15) { p->edit_buf[len] = ch; p->edit_buf[len + 1] = 0; }
            else if (ch == L'.' && p->edit == 3 && wcschr(p->edit_buf, L'.') == nullptr && len < 15) {
                p->edit_buf[len] = ch; p->edit_buf[len + 1] = 0;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_NCHITTEST: {
        if (!p->top_level) return HTCLIENT;
        POINT pt{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ScreenToClient(hwnd, &pt);
        float lx = pt.x / p->sx, ly = pt.y / p->sy;
        if (ly < 78 && !InRect(RCLOSE, lx, ly) && !InRect(RMIN, lx, ly)) return HTCAPTION;
        return HTCLIENT;
    }

    case WM_APP_TOGGLE_PANEL_UI:
        if (IsWindowVisible(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
        } else {
            ShowWindow(hwnd, SW_SHOW);
            SetForegroundWindow(hwnd);
            Query(p);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_CLOSE:
        if (p->top_level) DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        if (p->top_level) PostQuitMessage(0);
        if (p->f_title) DeleteObject(p->f_title);
        if (p->f_sub) DeleteObject(p->f_sub);
        if (p->f_card) DeleteObject(p->f_card);
        if (p->f_value) DeleteObject(p->f_value);
        if (p->f_label) DeleteObject(p->f_label);
        if (p->f_small) DeleteObject(p->f_small);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        delete p;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

HWND UnlockPanelCreate(HINSTANCE hinst, HWND parent, int x, int y, int width, int height,
                       const UnlockPanelBackend* backend) {
    static bool registered = false;
    const wchar_t* cls = L"UnlockfpsPanelWindow";
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PanelProc;
        wc.hInstance = hinst;
        wc.hIcon = static_cast<HICON>(LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                  0, 0, LR_DEFAULTSIZE | LR_SHARED));
        wc.hIconSm = static_cast<HICON>(LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                    16, 16, LR_DEFAULTCOLOR | LR_SHARED));
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = nullptr;
        wc.lpszClassName = cls;
        RegisterClassExW(&wc);
        registered = true;
    }
    auto* p = new Panel();
    p->top_level = (parent == nullptr);
    if (backend) p->backend = *backend;
    const DWORD style = p->top_level ? (WS_POPUP | WS_VISIBLE) : (WS_CHILD | WS_VISIBLE);
    if (width < 300) width = kLW;
    if (height < 300) height = kLH;
    HWND hwnd = CreateWindowExW(0, cls, L"GIorger · 画面调节", style,
                                x, y, width, height, parent, nullptr, hinst, p);
    if (!hwnd) { delete p; return nullptr; }
    if (p->top_level) {
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
    }
    return hwnd;
}

void UnlockPanelDestroy(HWND hwnd) {
    if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
}

void UnlockPanelRefresh(HWND hwnd) {
    if (hwnd) SendMessageW(hwnd, WM_TIMER, 1, 0);
}
