// Alt+Tab: a list of the open windows, the last used first, and a large live picture of the one picked. `keys_win.c` takes the keys and hands them on; what they
// lead to is in switch.blood. How keys, quick taps and lost releases are dealt with follows Pilune (GPL-3.0):
// crates/platform/src/keys.rs and crates/core/src/switch.rs. Windows itself paints the picture. The window is there all the
// time, but hidden and without anything in it.
#include "bar_win.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <objbase.h>
#include <stdio.h>

enum { WM_KEY_ = WM_APP + 1, T_SHOW = 1, T_ALT, T_FRESH, MOST = 64, RECENT = 64, TYPED = 40, EDGE = 12, LIST = 400, ROW = 52, FIND = 40, UNDER_FIND = 8, CLOSE = 24, ICON = 28, BIG = 96, SOLID = 238, MOVED = -100000, QUICK_MS = 90 };
typedef struct Win { HWND h; HTHUMBNAIL pic; wchar_t title[160], name[96]; char title8[480], app[96]; uint8_t *icon, *big; uint32_t side, big_side; bool tucked; } Win;

static HWND g_me;
static DWORD g_thread;
static volatile LONG g_begun, g_ended;            // One more with every time the user starts, and the last of those that is over
static LONG g_turn;
static HWND g_recent[RECENT];                     // The last used first
static uint32_t g_recent_n;
static Win g_all[MOST];
static uint32_t g_n, g_at[MOST], g_there, g_picked, g_first; // g_at: those that are meant by what is typed, g_there of them
static float g_size[2], g_scale = 1;
static wchar_t g_typed[TYPED + 1];
static bool g_open, g_shown, g_on_x, g_seen, g_test; // g_seen: Windows has a picture of the one picked
static int g_hot = -1;
static POINT g_mouse;
static RECT g_screen;
static HFONT g_font, g_less, g_signs;
static HDC g_dc;
static HBITMAP g_bitmap;
static HGDIOBJ g_old;
static uint32_t *g_px;
static int g_w, g_h;

bool bar_switching(void) { return g_begun != g_ended; }
static int px(float pt) { return (int)(pt * g_scale + 0.5f); }
static uint32_t room(void) { return (uint32_t)((g_size[1] - EDGE - FIND - UNDER_FIND - EDGE + 2) / ROW); } // Rows
static RECT well(void) { return (RECT){ px(EDGE + LIST + EDGE), 0, g_w, g_h }; } // Out to the edges; Windows rounds the corners.

// ---- Which windows ----

static void used(HWND h) {
    uint32_t i = 0;
    h = h ? GetAncestor(h, GA_ROOTOWNER) : NULL;
    if (!h) return;
    while (i < g_recent_n && g_recent[i] != h) i++;
    if (i == g_recent_n) { if (g_recent_n < RECENT) g_recent_n++; else i--; }
    memmove(g_recent + 1, g_recent, i * sizeof *g_recent);
    g_recent[0] = h;
}
static uint32_t rank(HWND h) { for (uint32_t i = 0; i < g_recent_n; i++) if (g_recent[i] == h) return i; return RECENT; }
static BOOL CALLBACK gather(HWND h, LPARAM l) {
    HWND *all = (HWND *)l;
    if (g_n < MOST && bar_has_button(h)) all[g_n++] = h;
    return TRUE;
}
static void forget(void) {
    for (uint32_t i = 0; i < g_n; i++) { if (g_all[i].pic) (void)DwmUnregisterThumbnail(g_all[i].pic); free(g_all[i].icon); free(g_all[i].big); }
    memset(g_all, 0, sizeof g_all);
    g_n = g_there = 0;
}
static void look(void) {
    HWND all[MOST];
    forget();
    (void)EnumWindows(gather, (LPARAM)all);
    // Those that were in front since we are here by when that was, the rest as they lie on top of each other.
    for (uint32_t i = 1; i < g_n; i++) for (uint32_t k = i; k > 0 && rank(all[k]) < rank(all[k - 1]); k--) { HWND t = all[k]; all[k] = all[k - 1]; all[k - 1] = t; }
    for (uint32_t i = 0; i < g_n; i++) {
        Win *w = &g_all[i];
        w->h = all[i];
        w->tucked = IsIconic(w->h) != 0;
        if (InternalGetWindowText(w->h, w->title, ARRAYSIZE(w->title)) == 0) w->title[0] = 0;
        (void)WideCharToMultiByte(CP_UTF8, 0, w->title, -1, w->title8, sizeof w->title8, NULL, NULL);
        w->title8[sizeof w->title8 - 1] = 0;
        w->icon = bar_window_icon(w->h, &w->side, w->app);
        // Searched in full, shown without the app's name twice.
        char shown[480];
        size_t n = (size_t)aorta_switch_title((const uint8_t *)w->title8, strlen(w->title8), (const uint8_t *)w->app, strlen(w->app), (uint8_t *)shown, sizeof shown - 1);
        shown[n] = 0;
        if (n) (void)MultiByteToWideChar(CP_UTF8, 0, shown, -1, w->title, ARRAYSIZE(w->title));
        w->title[ARRAYSIZE(w->title) - 1] = 0;
        (void)MultiByteToWideChar(CP_UTF8, 0, w->app, -1, w->name, ARRAYSIZE(w->name));
    }
}

// ---- Painting ----

static void no_paper(void) {
    if (g_dc) { (void)SelectObject(g_dc, g_old); (void)DeleteObject(g_bitmap); (void)DeleteDC(g_dc); }
    g_dc = NULL; g_bitmap = NULL; g_px = NULL; g_w = g_h = 0;
}
static bool paper(int w, int h) {
    if (g_dc && w == g_w && h == g_h) return true;
    no_paper();
    BITMAPINFO b = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32 } };
    g_dc = CreateCompatibleDC(NULL);
    g_bitmap = g_dc ? CreateDIBSection(g_dc, &b, DIB_RGB_COLORS, (void **)&g_px, NULL, 0) : NULL;
    if (!g_bitmap) { if (g_dc) (void)DeleteDC(g_dc); g_dc = NULL; g_px = NULL; return false; }
    g_old = SelectObject(g_dc, g_bitmap);
    g_w = w;
    g_h = h;
    return true;
}
static void blend(int x, int y, uint32_t c, uint32_t a) { // c: 0xRRGGBB, a: 0 to 255
    if (x < 0 || y < 0 || x >= g_w || y >= g_h || a == 0) return;
    uint32_t *p = &g_px[y * g_w + x], o = 0;
    if (a >= 255) { *p = c; return; }
    for (int s = 0; s <= 16; s += 8) { uint32_t was = *p >> s & 255, to = c >> s & 255; o |= (was + ((to * a + was * (255 - a) + 127) / 255 - was)) << s; }
    *p = o;
}
// A box with round corners. Along the arcs, a pixel gets as much colour as of it is inside, counted at 4 x 4 places.
static void box(RECT r, int radius, uint32_t c) {
    if (radius * 2 > r.bottom - r.top) radius = (r.bottom - r.top) / 2;
    for (int y = r.top; y < r.bottom; y++) for (int x = r.left; x < r.right; x++) {
        int dx = x < r.left + radius ? r.left + radius - x : x >= r.right - radius ? x - (r.right - radius) + 1 : 0;
        int dy = y < r.top + radius ? r.top + radius - y : y >= r.bottom - radius ? y - (r.bottom - radius) + 1 : 0;
        uint32_t a = 255;
        if (dx && dy) {
            int in = 0;
            for (int k = 0; k < 16; k++) { int u = dx * 8 - 7 + k % 4 * 2, v = dy * 8 - 7 + k / 4 * 2; in += u * u + v * v <= radius * radius * 64; }
            a = (uint32_t)in * 255 / 16;
        }
        blend(x, y, c, a);
    }
}
static void icon(const uint8_t *from, uint32_t side, int x, int y, int to) {
    if (!from || !side) return;
    for (int v = 0; v < to; v++) for (int u = 0; u < to; u++) {
        uint32_t sum[4] = { 0 };
        for (int k = 0; k < 16; k++) {            // The average of what is under it
            uint32_t sx = (uint32_t)((u * 8 + k % 4 * 2 + 1) * (int)side / (to * 8)), sy = (uint32_t)((v * 8 + k / 4 * 2 + 1) * (int)side / (to * 8));
            const uint8_t *p = from + (sy * side + sx) * 4;
            for (int q = 0; q < 3; q++) sum[q] += (uint32_t)p[q] * p[3];
            sum[3] += p[3];
        }
        if (sum[3]) blend(x + u, y + v, (sum[0] / sum[3]) << 16 | (sum[1] / sum[3]) << 8 | sum[2] / sum[3], sum[3] / 16);
    }
}
static void words(HFONT f, const wchar_t *t, RECT r, uint32_t c, UINT how) {
    (void)SelectObject(g_dc, f);
    (void)SetTextColor(g_dc, RGB(c >> 16, c >> 8 & 255, c & 255));
    (void)DrawTextW(g_dc, t, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | how);
    (void)GdiFlush();
}
static RECT row_at(uint32_t i) {                  // Of those that are meant; only from g_first on
    int y = px(EDGE + FIND + UNDER_FIND + (float)(i - g_first) * ROW);
    return (RECT){ px(EDGE), y, px(EDGE + LIST), y + px(ROW - 2) };
}
static RECT cross_of(RECT r) { int y = (r.top + r.bottom - px(CLOSE)) / 2; return (RECT){ r.right - px(CLOSE + 7), y, r.right - px(7), y + px(CLOSE) }; }
static void draw(void) {
    bool light = bar_is_light();
    uint32_t ground = light ? 0xF6F6F9 : 0x141417, field = light ? 0xE6E6EB : 0x222226, well_c = light ? 0xE0E0E6 : 0x0C0C0E, on = light ? 0xD6D6DE : 0x35353B;
    uint32_t strong = light ? 0x16161B : 0xF8F8FA, plain = light ? 0x2C2C33 : 0xDCDCE0, faint = light ? 0x63636C : 0x9A9AA2, less = light ? 0x6E6E78 : 0x7E7E86;
    RECT f = { px(EDGE), px(EDGE), px(EDGE + LIST), px(EDGE + FIND) }, w = well();
    if (!g_dc) return;
    for (int i = 0; i < g_w * g_h; i++) g_px[i] = ground;
    (void)SetBkMode(g_dc, TRANSPARENT);
    box(f, px(10), field);
    words(g_signs, L"\xE721", (RECT){ f.left + px(13), f.top, f.left + px(34), f.bottom }, faint, 0);
    words(g_font, g_typed[0] ? g_typed : L"Type to find a window", (RECT){ f.left + px(41), f.top, f.right - px(12), f.bottom }, g_typed[0] ? strong : light ? faint : 0x8A8A92, DT_END_ELLIPSIS);
    if (!g_seen) box(w, 0, well_c);
    if (g_there == 0) words(g_font, L"No open window is called that", (RECT){ f.left, f.bottom, f.right, f.bottom + px(60) }, faint, DT_CENTER);
    uint32_t rows = room();
    for (uint32_t i = g_first; i < g_there && i < g_first + rows; i++) {
        const Win *o = &g_all[g_at[i]];
        RECT r = row_at(i);
        bool picked = i == g_picked, hot = (int)i == g_hot;
        if (picked) box(r, px(9), on);
        icon(o->icon, o->side, r.left + px(10), (r.top + r.bottom - px(ICON)) / 2, px(ICON));
        RECT t = { r.left + px(50), r.top + px(6), r.right - px(hot ? CLOSE + 12 : 12), r.top + px(27) };
        bool two = o->name[0] && wcscmp(o->name, o->title) != 0;
        if (!two) { t.top = r.top; t.bottom = r.bottom; }
        words(g_font, o->title, t, picked ? strong : o->tucked ? faint : plain, DT_END_ELLIPSIS);
        if (two) words(g_less, o->name, (RECT){ t.left, r.top + px(26), t.right, r.top + px(44) }, picked ? light ? 0x4A4A53 : 0xA8A8B0 : less, DT_END_ELLIPSIS);
        if (hot) {
            RECT x = cross_of(r);
            if (g_on_x) box(x, px(7), 0xD63E3A);
            words(g_signs, L"\xE8BB", x, g_on_x ? 0xFFFFFF : strong, DT_CENTER);
        }
    }
    if (g_there > rows) {                         // How far down the list is
        int from = px(EDGE + FIND + UNDER_FIND), all = px((float)rows * ROW - 2), x = px(EDGE + LIST + 4);
        int y = from + (int)((int64_t)all * g_first / g_there), h = (int)((int64_t)all * rows / g_there);
        box((RECT){ x, y, x + px(3), y + h }, px(3) / 2, light ? 0xB4B4BE : 0x55555D);
    }
    // What shows where Windows has no picture, as of one that was small before we started.
    if (g_there && !g_seen) {
        const Win *o = &g_all[g_at[g_picked]];
        int side = px(BIG);
        icon(o->big ? o->big : o->icon, o->big ? o->big_side : o->side, (w.left + w.right - side) / 2, (w.top + w.bottom - side) / 2, side);
    }
    // A little of what is behind shines through. Windows wants the colours multiplied by it already.
    for (int i = 0; i < g_w * g_h; i++) {
        uint32_t p = g_px[i];
        g_px[i] = (uint32_t)SOLID << 24 | ((p >> 16 & 255) * SOLID / 255) << 16 | ((p >> 8 & 255) * SOLID / 255) << 8 | (p & 255) * SOLID / 255;
    }
}

// ---- On screen ----

// Which windows are meant, and how large it all is.
static void lay(void) {
    char typed[TYPED * 3 + 1] = "";
    (void)WideCharToMultiByte(CP_UTF8, 0, g_typed, -1, typed, sizeof typed, NULL, NULL);
    g_there = 0;
    for (uint32_t i = 0; i < g_n; i++) if (aorta_window_meant((const uint8_t *)typed, strlen(typed), (const uint8_t *)g_all[i].title8, strlen(g_all[i].title8), (const uint8_t *)g_all[i].app, strlen(g_all[i].app))) g_at[g_there++] = i;
    aorta_switch_size((float)(g_screen.right - g_screen.left) / g_scale, (float)(g_screen.bottom - g_screen.top) / g_scale, g_size, 2);
    if (g_picked >= g_there) g_picked = g_there ? g_there - 1 : 0;
    g_first = (uint32_t)aorta_switch_first(g_there, room(), g_picked, g_first);
}
// The live picture of the one picked, and no other. One that has been looked at stays at hand until the end.
static void picture(void) {
    Win *on = g_there ? &g_all[g_at[g_picked]] : NULL;
    RECT r = well();
    SIZE s = { 0 };
    g_seen = false;
    if (on) {
        if (!on->pic && FAILED(DwmRegisterThumbnail(g_me, on->h, &on->pic))) on->pic = NULL;
        // Of a window that has been small all along there is only a stub of a title bar.
        if (on->pic && SUCCEEDED(DwmQueryThumbnailSourceSize(on->pic, &s)) && s.cx > 0 && s.cy > 0 && !(on->tucked && s.cy < 80)) {
            float c[4] = { 0 };                   // All of them fill the same room.
            aorta_switch_part((float)s.cx, (float)s.cy, (float)(r.right - r.left), (float)(r.bottom - r.top), c, 4);
            DWM_THUMBNAIL_PROPERTIES p = { .dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY, .rcDestination = r, .rcSource = { (int)c[0], (int)c[1], (int)(c[0] + c[2]), (int)(c[1] + c[3]) }, .fVisible = TRUE, .opacity = 255 };
            g_seen = SUCCEEDED(DwmUpdateThumbnailProperties(on->pic, &p));
        }
        if (!g_seen && !on->big) on->big = bar_window_big_icon(on->h, (uint32_t)px(BIG), &on->big_side);
    }
    for (uint32_t i = 0; i < g_n; i++) if (g_all[i].pic && (&g_all[i] != on || !g_seen)) {
        DWM_THUMBNAIL_PROPERTIES off = { .dwFlags = DWM_TNP_VISIBLE, .fVisible = FALSE };
        (void)DwmUpdateThumbnailProperties(g_all[i].pic, &off);
    }
}
static void repaint(void) { picture(); draw(); (void)InvalidateRect(g_me, NULL, FALSE); (void)UpdateWindow(g_me); }
static void fonts(void) {
    if (g_font) return;
    g_font = CreateFontW(-px(14), 0, 0, 0, 500, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI Variable Text");
    g_less = CreateFontW(-px(12), 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI Variable Text");
    g_signs = CreateFontW(-px(12), 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe Fluent Icons");
}
static void place(void) {
    int w = px(EDGE + LIST + EDGE + g_size[0]), h = px(g_size[1]);
    fonts();
    if (!paper(w, h)) return;
    picture();
    draw();
    int x = (g_screen.left + g_screen.right - w) / 2, y = (g_screen.top + g_screen.bottom - h) / 2;
    DWORD rim = bar_is_light() ? RGB(206, 206, 212) : RGB(52, 52, 58); // DWMWA_BORDER_COLOR
    (void)DwmSetWindowAttribute(g_me, 34, &rim, sizeof rim);
    (void)SetWindowPos(g_me, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    (void)InvalidateRect(g_me, NULL, FALSE);
    (void)UpdateWindow(g_me);
}
static void show(void) {
    (void)KillTimer(g_me, T_SHOW);
    if (g_shown) return;
    g_shown = true;
    (void)GetCursorPos(&g_mouse);
    g_hot = -1;
    place();
    (void)SetTimer(g_me, T_FRESH, 250, NULL);
}
static void end(void) {
    (void)KillTimer(g_me, T_SHOW); (void)KillTimer(g_me, T_ALT); (void)KillTimer(g_me, T_FRESH);
    if (g_shown) (void)ShowWindow(g_me, SW_HIDE);
    g_open = g_shown = false;
    forget();
    no_paper();
    g_typed[0] = 0;
    g_hot = -1;
    (void)InterlockedExchange(&g_ended, g_turn);
}
static void begin(bool back, LONG turn) {
    HWND front = GetForegroundWindow();
    MONITORINFO m = { .cbSize = sizeof m };
    UINT dpi = GetDpiForSystem();
    float scale = dpi ? (float)dpi / 96.0f : 1.0f;
    if (scale != g_scale && g_font) { (void)DeleteObject(g_font); (void)DeleteObject(g_less); (void)DeleteObject(g_signs); g_font = NULL; }
    g_scale = scale;
    g_turn = turn;
    (void)GetMonitorInfoW(MonitorFromWindow(front, MONITOR_DEFAULTTOPRIMARY), &m);
    g_screen = m.rcMonitor;
    if (front) used(front);
    g_typed[0] = 0;
    g_first = 0;
    g_picked = 0;
    look();
    if (g_n == 0) { end(); return; }
    lay();
    // The first is the one in use, so the next one is meant. On the desktop, or with it out of the way, it is the first itself.
    bool using = !g_all[0].tucked && !(front && front == GetShellWindow());
    wchar_t c[16] = L"";
    if (front && GetClassNameW(front, c, 16) && wcscmp(c, L"WorkerW") == 0) using = false;
    g_picked = back ? g_there - 1 : using && g_there > 1 ? 1 : 0;
    g_first = (uint32_t)aorta_switch_first(g_there, room(), g_picked, g_first);
    g_open = true;
    (void)SetTimer(g_me, T_SHOW, QUICK_MS, NULL); // A quick tap goes straight to the last window, without anything flashing up.
    if (!g_test) (void)SetTimer(g_me, T_ALT, 60, NULL);
}
static void choose(void) {
    HWND h = g_there ? g_all[g_at[g_picked]].h : NULL;
    end();
    if (!h || !IsWindow(h)) return;
    used(h);
    bar_show_window(h);
    if (g_test) (void)SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); // Nothing comes to the front there.
}
// Windows that have closed leave. Those that came in the meantime wait for the next time, so that nothing moves under the user's hand.
static void fresh(void) {
    HWND on = g_there ? g_all[g_at[g_picked]].h : NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_n; i++) {
        if (IsWindow(g_all[i].h) && IsWindowVisible(g_all[i].h)) { if (n != i) { g_all[n] = g_all[i]; memset(&g_all[i], 0, sizeof g_all[i]); } n++; continue; }
        if (g_all[i].pic) (void)DwmUnregisterThumbnail(g_all[i].pic);
        free(g_all[i].icon); free(g_all[i].big);
        memset(&g_all[i], 0, sizeof g_all[i]);
    }
    if (n == g_n) return;
    g_n = n;
    if (n == 0) { end(); return; }
    lay();
    for (uint32_t i = 0; i < g_there; i++) if (g_all[g_at[i]].h == on) g_picked = i;
    g_hot = -1;
    place();
}
static void type(wchar_t c) {
    size_t n = wcslen(g_typed);
    if (c) { if (n >= TYPED || (c == L' ' && n == 0)) return; g_typed[n] = c; g_typed[n + 1] = 0; }
    else { if (n == 0) return; g_typed[n - 1] = 0; }
    g_picked = 0;
    g_hot = -1;
    lay();
    if (g_shown) place(); else show();
}
// Print Screen: the screen with all this on it, on the clipboard. There is no other way to get a picture of it.
static void shot(void) {
    int w = g_screen.right - g_screen.left, h = g_screen.bottom - g_screen.top;
    (void)DwmFlush();
    HDC from = GetDC(NULL), to = CreateCompatibleDC(from);
    HBITMAP b = CreateCompatibleBitmap(from, w, h);
    if (to && b) {
        HGDIOBJ was = SelectObject(to, b);
        (void)BitBlt(to, 0, 0, w, h, from, g_screen.left, g_screen.top, SRCCOPY);
        (void)SelectObject(to, was);
        if (!g_test && OpenClipboard(g_me)) {     // Never the user's clipboard in a test
            (void)EmptyClipboard();
            if (SetClipboardData(CF_BITMAP, b)) b = NULL; // It is Windows' now.
            (void)CloseClipboard();
        }
    }
    if (b) (void)DeleteObject(b);
    if (to) (void)DeleteDC(to);
    (void)ReleaseDC(NULL, from);
}
static void key(uint32_t what, LPARAM l) {
    if (!g_open) { if (what == TAB_FIRST || what == TAB_FIRST_BACK) begin(what == TAB_FIRST_BACK, (LONG)l); return; }
    if (what == TAB_COMMIT) choose();
    else if (what == TAB_CANCEL) end();
    else if (what == TAB_TYPE) type((wchar_t)l);
    else if (what == TAB_ERASE) type(0);
    else if (what == TAB_SHOT) { show(); shot(); }
    else if (what == TAB_CLOSE) { if (g_there) (void)PostMessageW(g_all[g_at[g_picked]].h, WM_SYSCOMMAND, SC_CLOSE, 0); show(); }
    else if (what >= TAB_NEXT && what <= TAB_DOWN) {
        g_picked = (uint32_t)aorta_switch_after(g_there, g_picked, what == TAB_NEXT || what == TAB_DOWN ? 1 : 2);
        g_first = (uint32_t)aorta_switch_first(g_there, room(), g_picked, g_first);
        g_hot = -1;
        (void)GetCursorPos(&g_mouse);
        if (g_shown) repaint(); else if (what != TAB_NEXT) show();
    } else { g_turn = (LONG)l; end(); }           // It was begun anew without our having noticed the end.
}
static int row_under(int x, int y) {
    for (uint32_t i = g_first; i < g_there && i < g_first + room(); i++) { RECT r = row_at(i); if (PtInRect(&r, (POINT){ x, y })) return (int)i; }
    return -1;
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    PAINTSTRUCT ps;
    POINT p;
    int at;
    switch (m) {
    case WM_KEY_: key((uint32_t)w, l); return 0;
    case WM_TIMER:
        if (w == T_SHOW) show();
        else if (w == T_FRESH) fresh();
        // A release that never arrived, as when Windows asked for the administrator meanwhile: as if it had.
        else if (w == T_ALT && GetAsyncKeyState(VK_MENU) >= 0) choose();
        return 0;
    case WM_MOUSEMOVE: {
        // The window came to the pointer, not the other way round.
        if (g_mouse.x != MOVED && GetCursorPos(&p) && abs(p.x - g_mouse.x) + abs(p.y - g_mouse.y) < px(6) && !g_test) return 0;
        g_mouse.x = MOVED;
        at = row_under(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        bool on_x = false;
        if (at >= 0) { RECT x = cross_of(row_at((uint32_t)at)); on_x = PtInRect(&x, (POINT){ GET_X_LPARAM(l), GET_Y_LPARAM(l) }); }
        if (at != g_hot || on_x != g_on_x) { g_hot = at; g_on_x = on_x; if (at >= 0) g_picked = (uint32_t)at; repaint(); }
        (void)TrackMouseEvent(&(TRACKMOUSEEVENT){ .cbSize = sizeof(TRACKMOUSEEVENT), .dwFlags = TME_LEAVE, .hwndTrack = h });
        return 0;
    }
    case WM_MOUSELEAVE: if (g_hot >= 0) { g_hot = -1; repaint(); } return 0;
    case WM_LBUTTONUP: case WM_MBUTTONUP:
        at = g_open ? row_under(GET_X_LPARAM(l), GET_Y_LPARAM(l)) : -1;
        if (at < 0) {                             // Or on the picture
            RECT in = well();
            if (g_open && g_there && PtInRect(&in, (POINT){ GET_X_LPARAM(l), GET_Y_LPARAM(l) })) { if (m == WM_MBUTTONUP) key(TAB_CLOSE, 0); else choose(); }
            return 0;
        }
        g_picked = (uint32_t)at;
        if (m == WM_MBUTTONUP || (g_on_x && g_hot == at)) key(TAB_CLOSE, 0); else choose();
        return 0;
    case WM_MOUSEWHEEL: {
        uint32_t rows = room(), last = g_there > rows ? g_there - rows : 0, by = 3;
        g_first = GET_WHEEL_DELTA_WPARAM(w) > 0 ? (g_first > by ? g_first - by : 0) : (g_first + by < last ? g_first + by : last);
        g_hot = -1;
        if (g_open && g_shown) repaint();
        return 0;
    }
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: if (g_dc) (void)BitBlt((HDC)w, 0, 0, g_w, g_h, g_dc, 0, 0, SRCCOPY); return 0;
    case WM_PAINT:
        (void)BeginPaint(h, &ps);
        if (g_dc) (void)BitBlt(ps.hdc, 0, 0, g_w, g_h, g_dc, 0, 0, SRCCOPY);
        (void)EndPaint(h, &ps);
        return 0;
    case WM_DISPLAYCHANGE: if (g_open) end(); return 0;
    default: return DefWindowProcW(h, m, w, l);
    }
}
static void CALLBACK fronted(HWINEVENTHOOK hook, DWORD ev, HWND h, LONG obj, LONG kid, DWORD tid, DWORD ms) {
    (void)hook; (void)ev; (void)obj; (void)kid; (void)tid; (void)ms;
    if (g_open && h != g_me && (g_test || h == GetForegroundWindow()) && g_shown) end(); // Something else took over.
    used(h);
}
static DWORD WINAPI run(void *up) {
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaSwitch", .hCursor = LoadCursorW(NULL, IDC_ARROW) };
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (void)RegisterClassW(&wc);
    g_test = GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0) != 0; // On a desktop of its own, where there is neither Alt nor a picture
    HWND me = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"AortaSwitch", L"Open windows", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (me) {
        DWORD rounded = 2;                        // DWMWA_WINDOW_CORNER_PREFERENCE
        (void)DwmSetWindowAttribute(me, 33, &rounded, sizeof rounded);
        (void)DwmExtendFrameIntoClientArea(me, &(MARGINS){ -1, -1, -1, -1 }); // So that it takes how solid each pixel is from us
        (void)SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, fronted, 0, 0, WINEVENT_OUTOFCONTEXT);
        used(GetForegroundWindow());
    }
    g_me = me;
    (void)SetEvent((HANDLE)up);
    MSG m;
    while (me && GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}

// ---- For the keys ----

// From one thread only. Not before it is wanted; then it stays.
void bar_switch_prefs(bool on) {
    if (!on || g_thread) return;
    HANDLE up = CreateEventW(NULL, TRUE, FALSE, NULL), t = up ? CreateThread(NULL, 256 * 1024, run, up, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_thread) : NULL;
    if (t) { (void)WaitForSingleObject(up, 2000); (void)CloseHandle(t); (void)CloseHandle(up); }
}
// False: leave it to Windows. Over a game that has the screen to itself nothing of ours could be seen.
bool bar_switch_ready(void) {
    QUERY_USER_NOTIFICATION_STATE s;
    if (!g_me || !bar_pref(P_SWITCH)) return false;
    return !bar_under() || FAILED(SHQueryUserNotificationState(&s)) || s != QUNS_RUNNING_D3D_FULL_SCREEN;
}
void bar_switch_key(uint32_t what, wchar_t c) {
    LPARAM l = what == TAB_FIRST || what == TAB_FIRST_BACK ? (LPARAM)InterlockedIncrement(&g_begun) : (LPARAM)c;
    if (!PostMessageW(g_me, WM_KEY_, what, l)) (void)InterlockedExchange(&g_ended, g_begun);
}
