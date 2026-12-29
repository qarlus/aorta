// The windows of an app, live, while the pointer rests on its button. Windows itself paints the pictures; the window that
// holds them exists only while they show.
#include "bar_win.h"
#include <windowsx.h>
#include <dwmapi.h>

enum { WM_PEEK = WM_APP + 1, T_SHOW = 1, T_HIDE, T_FRESH, WAIT = 380, LINGERS = 220, MOST = 10, HEAD = 30, PAD = 8, CELL_W = 236, CELL_H = 140, CLOSE = 24 };
typedef struct { HWND win; HTHUMBNAIL pic; RECT cell; wchar_t title[120]; } Cell;

static HWND g_me;
static volatile LONG g_x;                         // Middle of the button, in pixels of the screen
static volatile LONG g_shown;
static uint32_t g_want, g_app;
static Cell g_cells[MOST];
static uint32_t g_n;
static int g_hot = -1;
static bool g_on_x;
static float g_scale = 1;
static HFONT g_font, g_signs;

bool bar_peeking(void) { return g_shown != 0; }
static int px(int pt) { return (int)((float)pt * g_scale + 0.5f); }

static void clear(void) {
    for (uint32_t i = 0; i < g_n; i++) if (g_cells[i].pic) (void)DwmUnregisterThumbnail(g_cells[i].pic);
    memset(g_cells, 0, sizeof g_cells);
    g_n = 0;
    g_hot = -1;
}
static void hide(void) {
    (void)KillTimer(g_me, T_SHOW); (void)KillTimer(g_me, T_HIDE); (void)KillTimer(g_me, T_FRESH);
    (void)ShowWindow(g_me, SW_HIDE);
    clear();
    g_app = 0;
    (void)InterlockedExchange(&g_shown, 0);
}
static bool changed(void) {
    uint32_t n = 0;
    (void)bar_task_window(g_app, 0, &n);
    if ((n < MOST ? n : MOST) != g_n) return true;
    for (uint32_t i = 0; i < g_n; i++) {          // The one in front moves to the head of the list; that is no reason to shuffle.
        bool there = false;
        for (uint32_t k = 0; k < n; k++) there |= bar_task_window(g_app, k, NULL) == g_cells[i].win;
        if (!there) return true;
    }
    return false;
}
static void show(uint32_t app) {
    bool fresh = !g_shown;
    uint32_t n = 0;
    MONITORINFO m = { .cbSize = sizeof m };
    POINT at = { g_x, 0 };
    if (fresh) at.y = 0;
    clear();
    g_app = app;
    (void)bar_task_window(app, 0, &n);
    if (n > MOST) n = MOST;
    if (!n || !GetMonitorInfoW(MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &m)) { hide(); return; }
    UINT dpi = GetDpiForSystem();
    g_scale = dpi ? (float)dpi / 96.0f : 1.0f;
    int screen = m.rcMonitor.right - m.rcMonitor.left, gap = px(PAD), cw = px(CELL_W);
    if ((int)n * (cw + gap) + gap > screen - 2 * gap) cw = (screen - 3 * gap) / (int)n - gap;
    int ch = cw * CELL_H / CELL_W, w = (int)n * (cw + gap) + gap, h = px(HEAD) + ch + 2 * gap;
    int x = at.x - w / 2, y = bar_bottom() ? m.rcMonitor.bottom - px(bar_room() + 2) - h - bar_lift() : m.rcMonitor.top + px(bar_room() + 2);
    if (x < m.rcMonitor.left + gap) x = m.rcMonitor.left + gap;
    if (x + w > m.rcMonitor.right - gap) x = m.rcMonitor.right - gap - w;
    if (!g_font) {
        g_font = CreateFontW(-px(13), 0, 0, 0, 500, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI Variable Text");
        g_signs = CreateFontW(-px(10), 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe Fluent Icons");
    }
    for (uint32_t i = 0; i < n; i++) {
        Cell *c = &g_cells[g_n];
        SIZE s = { 0 };
        c->win = bar_task_window(app, i, NULL);
        if (!c->win) continue;
        int left = gap + (int)g_n * (cw + gap);
        c->cell = (RECT){ left, gap, left + cw, h - gap };
        if (InternalGetWindowText(c->win, c->title, 120) == 0) c->title[0] = 0;
        g_n++;
        if (FAILED(DwmRegisterThumbnail(g_me, c->win, &c->pic))) { c->pic = NULL; continue; }
        if (FAILED(DwmQueryThumbnailSourceSize(c->pic, &s)) || s.cx <= 0 || s.cy <= 0) continue;
        int iw = cw - 2 * px(4), ih = ch - px(4);
        float k = (float)iw / (float)s.cx, k2 = (float)ih / (float)s.cy;
        if (k2 < k) k = k2;
        if (k > 1) k = 1;                         // A small window isn't blown up.
        int tw = (int)((float)s.cx * k), th = (int)((float)s.cy * k), tx = left + (cw - tw) / 2, ty = gap + px(HEAD) + (ih - th) / 2;
        DWM_THUMBNAIL_PROPERTIES p = { .dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY, .rcDestination = { tx, ty, tx + tw, ty + th }, .fVisible = TRUE, .opacity = 255 };
        (void)DwmUpdateThumbnailProperties(c->pic, &p);
    }
    if (!g_n) { hide(); return; }
    int slip = fresh ? px(8) * (bar_bottom() ? 1 : -1) : 0;
    DWORD rim = bar_is_light() ? RGB(206, 206, 212) : RGB(44, 44, 48); // DWMWA_BORDER_COLOR
    (void)DwmSetWindowAttribute(g_me, 34, &rim, sizeof rim);
    (void)SetWindowPos(g_me, HWND_TOPMOST, x, y + slip, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    (void)InvalidateRect(g_me, NULL, FALSE);
    (void)UpdateWindow(g_me);
    (void)InterlockedExchange(&g_shown, 1);
    for (int i = 1; slip && i <= 14; i++) {
        float left = 1.0f - (float)i / 14.0f;
        if (FAILED(DwmFlush())) break;
        (void)SetWindowPos(g_me, NULL, x, y + (int)((float)slip * left * left * left), 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
    }
    (void)SetTimer(g_me, T_FRESH, 400, NULL);
}
static int cell_at(int x, int y, bool *on_x) {
    POINT p = { x, y };
    for (uint32_t i = 0; i < g_n; i++) if (PtInRect(&g_cells[i].cell, p)) {
        *on_x = x >= g_cells[i].cell.right - px(CLOSE + 4) && y < g_cells[i].cell.top + px(HEAD);
        return (int)i;
    }
    *on_x = false;
    return -1;
}
static void round_box(HDC d, RECT r, int radius, COLORREF c) {
    HGDIOBJ b = SelectObject(d, GetStockObject(DC_BRUSH)), p = SelectObject(d, GetStockObject(NULL_PEN));
    (void)SetDCBrushColor(d, c);
    (void)RoundRect(d, r.left, r.top, r.right + 1, r.bottom + 1, radius, radius);
    (void)SelectObject(d, b); (void)SelectObject(d, p);
}
static void paint(void) {
    PAINTSTRUCT ps;
    RECT all;
    HDC to = BeginPaint(g_me, &ps);
    (void)GetClientRect(g_me, &all);
    HDC d = CreateCompatibleDC(to);
    HBITMAP b = CreateCompatibleBitmap(to, all.right, all.bottom);
    HGDIOBJ old = SelectObject(d, b);
    bool light = bar_is_light();
    (void)SetDCBrushColor(d, light ? RGB(246, 246, 249) : RGB(20, 20, 23));
    (void)FillRect(d, &all, GetStockObject(DC_BRUSH));
    (void)SetBkMode(d, TRANSPARENT);
    for (uint32_t i = 0; i < g_n; i++) {
        RECT r = g_cells[i].cell, t;
        bool hot = (int)i == g_hot;
        if (hot) round_box(d, r, px(14), light ? RGB(226, 226, 232) : RGB(46, 46, 51));
        t = (RECT){ r.left + px(9), r.top, r.right - px(hot ? CLOSE + 8 : 9), r.top + px(HEAD) };
        (void)SelectObject(d, g_font);
        (void)SetTextColor(d, light ? RGB(26, 26, 31) : RGB(240, 240, 242));
        (void)DrawTextW(d, g_cells[i].title, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (hot) {
            RECT x = { r.right - px(CLOSE + 4), r.top + px(3), r.right - px(4), r.top + px(3 + CLOSE) };
            if (g_on_x) { round_box(d, x, px(12), RGB(214, 62, 58)); (void)SetTextColor(d, RGB(255, 255, 255)); }
            (void)SelectObject(d, g_signs);
            (void)DrawTextW(d, L"\xE8BB", 1, &x, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        }
    }
    (void)BitBlt(to, 0, 0, all.right, all.bottom, d, 0, 0, SRCCOPY);
    (void)SelectObject(d, old);
    (void)DeleteObject(b);
    (void)DeleteDC(d);
    (void)EndPaint(g_me, &ps);
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    bool on_x;
    int at;
    switch (m) {
    case WM_PEEK:
        g_want = (uint32_t)w;
        if (l) { hide(); return 0; }              // Something was clicked.
        (void)KillTimer(h, T_SHOW);
        if (!g_want) { if (g_shown) (void)SetTimer(h, T_HIDE, LINGERS, NULL); return 0; }
        (void)KillTimer(h, T_HIDE);
        // Once one is open, going along the bar shows the next without waiting.
        if (g_want != g_app) (void)SetTimer(h, T_SHOW, g_shown ? 40 : WAIT, NULL);
        return 0;
    case WM_TIMER:
        if (w == T_FRESH) { if (g_shown && changed()) show(g_app); return 0; }
        (void)KillTimer(h, w);
        if (w == T_HIDE) hide();
        else if (w == T_SHOW && g_want && !bar_panel_open()) show(g_want);
        return 0;
    case WM_MOUSEMOVE:
        (void)KillTimer(h, T_HIDE);
        (void)KillTimer(h, T_SHOW);
        at = cell_at(GET_X_LPARAM(l), GET_Y_LPARAM(l), &on_x);
        if (at != g_hot || on_x != g_on_x) { g_hot = at; g_on_x = on_x; (void)InvalidateRect(h, NULL, FALSE); }
        (void)TrackMouseEvent(&(TRACKMOUSEEVENT){ .cbSize = sizeof(TRACKMOUSEEVENT), .dwFlags = TME_LEAVE, .hwndTrack = h });
        return 0;
    case WM_MOUSELEAVE: g_hot = -1; (void)InvalidateRect(h, NULL, FALSE); (void)SetTimer(h, T_HIDE, LINGERS, NULL); return 0;
    case WM_LBUTTONUP: case WM_MBUTTONUP:
        at = cell_at(GET_X_LPARAM(l), GET_Y_LPARAM(l), &on_x);
        if (at < 0) return 0;
        if (on_x || m == WM_MBUTTONUP) (void)PostMessageW(g_cells[at].win, WM_SYSCOMMAND, SC_CLOSE, 0);
        else { HWND win = g_cells[at].win; hide(); bar_show_window(win); }
        return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_DPICHANGED: case WM_DISPLAYCHANGE:
        if (g_font) { (void)DeleteObject(g_font); (void)DeleteObject(g_signs); g_font = g_signs = NULL; }
        hide();
        return 0;
    default: return DefWindowProcW(h, m, w, l);
    }
}
static DWORD WINAPI run(void *up) {
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaPeek", .hCursor = LoadCursorW(NULL, IDC_ARROW) };
    (void)RegisterClassW(&wc);
    g_me = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"AortaPeek", L"Windows", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (g_me) {
        DWORD rounded = 2;                        // DWMWA_WINDOW_CORNER_PREFERENCE
        (void)DwmSetWindowAttribute(g_me, 33, &rounded, sizeof rounded);
    }
    (void)SetEvent((HANDLE)up);
    MSG m;
    while (g_me && GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}
// The pointer is on the button of app `id`, whose middle is `x` points into the bar; 0 when it has left. `now`: away at once.
void bar_peek(uint32_t id, float x, uint32_t now) {
    static bool started;
    RECT r;
    if (!bar_pref(P_PEEK)) id = 0;
    if (!started) {                               // Not before it is needed.
        if (!id) return;
        HANDLE up = CreateEventW(NULL, TRUE, FALSE, NULL), t = up ? CreateThread(NULL, 256 * 1024, run, up, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
        started = true;
        if (t) { (void)WaitForSingleObject(up, 1000); (void)CloseHandle(t); }
        if (up) (void)CloseHandle(up);
    }
    HWND bar = bar_window();
    if (!g_me || !bar) return;
    if (id && GetWindowRect(bar, &r)) (void)InterlockedExchange(&g_x, r.left + (LONG)(x * (float)GetDpiForWindow(bar) / 96.0f));
    (void)PostMessageW(g_me, WM_PEEK, id, now != 0);
}
