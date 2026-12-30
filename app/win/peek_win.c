// The windows of an app, live, while the pointer rests on its button: side by side, each with its title above a picture that
// goes out to the edges. Windows itself paints the pictures; the sheet below them exists only while they show.
#include "bar_win.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <objbase.h>

enum { WM_PEEK = WM_APP + 1, T_SHOW = 1, T_HIDE, T_FRESH, WAIT = 380, LINGERS = 220, MOST = 10, HEAD = 34, CELL_W = 240, PIC_H = 135, AWAY = 8, CLOSE = 24, BIG = 48 };
typedef struct { HWND win; HTHUMBNAIL pic; RECT cell; wchar_t title[120]; uint8_t *big; uint32_t big_side; } Cell; // big: its icon, if there is no picture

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
static BarSheet g_on;

bool bar_peeking(void) { return g_shown != 0; }
static int px(int pt) { return (int)((float)pt * g_scale + 0.5f); }

static void clear(void) {
    for (uint32_t i = 0; i < g_n; i++) { if (g_cells[i].pic) (void)DwmUnregisterThumbnail(g_cells[i].pic); free(g_cells[i].big); }
    memset(g_cells, 0, sizeof g_cells);
    g_n = 0;
    g_hot = -1;
}
static void hide(void) {
    (void)KillTimer(g_me, T_SHOW); (void)KillTimer(g_me, T_HIDE); (void)KillTimer(g_me, T_FRESH);
    (void)ShowWindow(g_me, SW_HIDE);
    clear();
    bar_sheet_off(&g_on);
    g_app = 0;
    (void)InterlockedExchange(&g_shown, 0);
}
static RECT cross_of(RECT r) { int gap = (px(HEAD) - px(CLOSE)) / 2; return (RECT){ r.right - gap - px(CLOSE), r.top + gap, r.right - gap, r.top + gap + px(CLOSE) }; }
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
static void draw(void) {
    BarInk c = bar_ink();
    bar_box(&g_on, (RECT){ 0, 0, g_on.w, g_on.h }, 0, c.ground);
    for (uint32_t i = 0; i < g_n; i++) {
        const Cell *o = &g_cells[i];
        RECT r = o->cell;
        bool hot = (int)i == g_hot;
        int side = px(BIG), top = r.top + px(HEAD);
        if (hot) bar_box(&g_on, r, 0, c.on);
        else if (i + 1 < g_n) bar_box(&g_on, (RECT){ r.right, r.top, r.right + 1, r.bottom }, 0, c.on);
        bar_words(&g_on, g_font, o->title, (RECT){ r.left + px(12), r.top, r.right - px(hot ? CLOSE + 11 : 12), top }, hot ? c.strong : c.plain, DT_END_ELLIPSIS);
        if (o->big) bar_draw_icon(&g_on, o->big, o->big_side, (r.left + r.right - side) / 2, (top + r.bottom - side) / 2, side);
        if (hot) {
            RECT x = cross_of(r);
            if (g_on_x) bar_box(&g_on, x, px(8), c.over);
            bar_words(&g_on, g_signs, L"\xE8BB", x, g_on_x ? c.strong : c.faint, DT_CENTER);
        }
    }
    (void)InvalidateRect(g_me, NULL, FALSE);
}
static void show(uint32_t app) {
    bool fresh = !g_shown;
    uint32_t n = 0, side = 0;
    char name[96] = "";
    MONITORINFO m = { .cbSize = sizeof m };
    clear();
    g_app = app;
    HWND first = bar_task_window(app, 0, &n);
    if (n > MOST) n = MOST;
    if (!n || !GetMonitorInfoW(MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &m)) { hide(); return; }
    free(bar_window_icon(first, &side, name));    // Only for the name: they are all of one app.
    UINT dpi = GetDpiForSystem();
    g_scale = dpi ? (float)dpi / 96.0f : 1.0f;
    int room = m.rcMonitor.right - m.rcMonitor.left - 2 * px(AWAY), cw = px(CELL_W);
    if ((int)n * (cw + 1) > room) cw = room / (int)n - 1;
    int h = px(HEAD) + cw * PIC_H / CELL_W;
    if (!g_font) { g_font = bar_font(px(13), 500, false); g_signs = bar_font(px(10), 400, true); }
    for (uint32_t i = 0; i < n; i++) {
        Cell *c = &g_cells[g_n];
        wchar_t whole[160];
        char title[480] = "";
        c->win = bar_task_window(app, i, NULL);
        if (!c->win) continue;
        int left = (int)g_n * (cw + 1);           // A thin line between two
        c->cell = (RECT){ left, 0, left + cw, h };
        if (InternalGetWindowText(c->win, whole, ARRAYSIZE(whole)) > 0) bar_utf8(whole, title, sizeof title);
        bar_title(title, name, c->title, ARRAYSIZE(c->title));
        g_n++;
        if (!bar_picture(g_me, c->win, &c->pic, (RECT){ left, px(HEAD), left + cw, h })) continue;
        c->big = bar_window_big_icon(c->win, (uint32_t)px(BIG), &c->big_side);
        if (!c->big) c->big = bar_window_icon(c->win, &c->big_side, name);
    }
    int w = (int)g_n * (cw + 1) - 1;
    if (!g_n || !bar_sheet(&g_on, w, h)) { hide(); return; }
    int x = g_x - w / 2, y = bar_bottom() ? m.rcMonitor.bottom - px(bar_room() + 2) - h - bar_lift() : m.rcMonitor.top + px(bar_room() + 2);
    if (x > m.rcMonitor.right - px(AWAY) - w) x = m.rcMonitor.right - px(AWAY) - w;
    if (x < m.rcMonitor.left + px(AWAY)) x = m.rcMonitor.left + px(AWAY);
    draw();
    int slip = fresh ? px(8) * (bar_bottom() ? 1 : -1) : 0;
    bar_edge(g_me, false);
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
    *on_x = false;
    for (uint32_t i = 0; i < g_n; i++) if (PtInRect(&g_cells[i].cell, p)) {
        RECT x_at = cross_of(g_cells[i].cell);
        *on_x = PtInRect(&x_at, p) != 0;
        return (int)i;
    }
    return -1;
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
        if (at != g_hot || on_x != g_on_x) { g_hot = at; g_on_x = on_x; draw(); }
        (void)TrackMouseEvent(&(TRACKMOUSEEVENT){ .cbSize = sizeof(TRACKMOUSEEVENT), .dwFlags = TME_LEAVE, .hwndTrack = h });
        return 0;
    case WM_MOUSELEAVE: g_hot = -1; draw(); (void)SetTimer(h, T_HIDE, LINGERS, NULL); return 0;
    case WM_LBUTTONUP: case WM_MBUTTONUP:
        at = cell_at(GET_X_LPARAM(l), GET_Y_LPARAM(l), &on_x);
        if (at < 0) return 0;
        if (on_x || m == WM_MBUTTONUP) (void)PostMessageW(g_cells[at].win, WM_SYSCOMMAND, SC_CLOSE, 0);
        else { HWND win = g_cells[at].win; hide(); bar_show_window(win); }
        return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: bar_sheet_paint(&g_on, h); return 0;
    case WM_DPICHANGED: case WM_DISPLAYCHANGE:
        if (g_font) { (void)DeleteObject(g_font); (void)DeleteObject(g_signs); g_font = g_signs = NULL; }
        hide();
        return 0;
    default: return DefWindowProcW(h, m, w, l);
    }
}
static DWORD WINAPI run(void *up) {
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaPeek", .hCursor = LoadCursorW(NULL, IDC_ARROW) };
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (void)RegisterClassW(&wc);
    g_me = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"AortaPeek", L"Windows", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (g_me) bar_edge(g_me, true);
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
