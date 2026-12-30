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

enum { WM_KEY_ = WM_APP + 1, T_SHOW = 1, T_ALT, T_FRESH, MOST = 64, RECENT = 64, TYPED = 40, EDGE = 12, LIST = 400, ROW = 46, FIND = 36, UNDER_FIND = 8, CLOSE = 24, ICON = 24, BIG = 96, MOVED = -100000, QUICK_MS = 90 };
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
static BarSheet g_on;

bool bar_switching(void) { return g_begun != g_ended; }
static int px(float pt) { return (int)(pt * g_scale + 0.5f); }
static uint32_t room(void) { return (uint32_t)((g_size[1] - EDGE - FIND - UNDER_FIND - EDGE + 2) / ROW); } // Rows
static RECT well(void) { return (RECT){ px(EDGE + LIST + EDGE), 0, g_on.w, g_on.h }; } // Out to the edges; Windows rounds the corners.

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
        bar_title(w->title8, w->app, w->title, ARRAYSIZE(w->title));
        (void)MultiByteToWideChar(CP_UTF8, 0, w->app, -1, w->name, ARRAYSIZE(w->name));
    }
}

// ---- Painting ----

static RECT row_at(uint32_t i) {                  // Of those that are meant; only from g_first on
    int y = px(EDGE + FIND + UNDER_FIND + (float)(i - g_first) * ROW);
    return (RECT){ px(EDGE), y, px(EDGE + LIST), y + px(ROW - 2) };
}
static RECT cross_of(RECT r) { int y = (r.top + r.bottom - px(CLOSE)) / 2; return (RECT){ r.right - px(CLOSE + 7), y, r.right - px(7), y + px(CLOSE) }; }
static void draw(void) {
    bool light = bar_is_light();
    BarInk c = bar_ink();
    uint32_t field = light ? 0xEAEAEE : 0x1E1E22, less = light ? 0x6E6E78 : 0x7E7E86; // `tone` of 30
    RECT f = { px(EDGE), px(EDGE), px(EDGE + LIST), px(EDGE + FIND) }, w = well();
    if (!g_on.dc) return;
    bar_box(&g_on, (RECT){ 0, 0, g_on.w, g_on.h }, 0, c.ground);
    bar_box(&g_on, f, px(13), field);
    bar_words(&g_on, g_signs, L"\xE721", (RECT){ f.left + px(13), f.top, f.left + px(34), f.bottom }, c.faint, 0);
    bar_words(&g_on, g_font, g_typed[0] ? g_typed : L"Type to find a window", (RECT){ f.left + px(41), f.top, f.right - px(12), f.bottom }, g_typed[0] ? c.strong : light ? c.faint : 0x8A8A92, DT_END_ELLIPSIS);
    if (!g_seen) bar_box(&g_on, (RECT){ w.left, w.top, w.left + px(1), w.bottom }, 0, c.on);
    if (g_there == 0) bar_words(&g_on, g_font, L"No open window is called that", (RECT){ f.left, f.bottom, f.right, f.bottom + px(60) }, c.faint, DT_CENTER);
    uint32_t rows = room();
    for (uint32_t i = g_first; i < g_there && i < g_first + rows; i++) {
        const Win *o = &g_all[g_at[i]];
        RECT r = row_at(i);
        bool picked = i == g_picked, hot = (int)i == g_hot;
        if (picked) bar_box(&g_on, r, px(12), c.on);
        bar_draw_icon(&g_on, o->icon, o->side, r.left + px(10), (r.top + r.bottom - px(ICON)) / 2, px(ICON));
        RECT t = { r.left + px(45), r.top + px(4), r.right - px(hot ? CLOSE + 12 : 12), r.top + px(23) };
        bool two = o->name[0] && wcscmp(o->name, o->title) != 0;
        if (!two) { t.top = r.top; t.bottom = r.bottom; }
        bar_words(&g_on, g_font, o->title, t, picked ? c.strong : o->tucked ? c.faint : c.plain, DT_END_ELLIPSIS);
        if (two) bar_words(&g_on, g_less, o->name, (RECT){ t.left, r.top + px(22), t.right, r.top + px(39) }, picked ? light ? 0x4A4A53 : 0xA8A8B0 : less, DT_END_ELLIPSIS);
        if (hot) {
            RECT x = cross_of(r);
            if (g_on_x) bar_box(&g_on, x, px(8), c.over);
            bar_words(&g_on, g_signs, L"\xE8BB", x, g_on_x ? c.strong : c.faint, DT_CENTER);
        }
    }
    if (g_there > rows) {                         // How far down the list is
        int from = px(EDGE + FIND + UNDER_FIND), all = px((float)rows * ROW - 2), x = px(EDGE + LIST + 4);
        int y = from + (int)((int64_t)all * g_first / g_there), h = (int)((int64_t)all * rows / g_there);
        bar_box(&g_on, (RECT){ x, y, x + px(3), y + h }, px(3) / 2, light ? 0xDDDDE1 : 0x38383C);
    }
    // What shows where Windows has no picture, as of one that was small before we started.
    if (g_there && !g_seen) {
        const Win *o = &g_all[g_at[g_picked]];
        int side = px(BIG);
        bar_draw_icon(&g_on, o->big ? o->big : o->icon, o->big ? o->big_side : o->side, (w.left + w.right - side) / 2, (w.top + w.bottom - side) / 2, side);
    }
    for (int i = 0; i < g_on.w * g_on.h; i++) g_on.px[i] |= 0xFF000000u;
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
    g_seen = false;
    if (on) {
        g_seen = bar_picture(g_me, on->h, &on->pic, r);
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
    g_font = bar_font(px(13), 500, false);
    g_less = bar_font(px(12), 400, false);
    g_signs = bar_font(px(12), 400, true);
}
static void place(void) {
    int w = px(EDGE + LIST + EDGE + g_size[0]), h = px(g_size[1]);
    fonts();
    if (!bar_sheet(&g_on, w, h)) return;
    picture();
    draw();
    int x = (g_screen.left + g_screen.right - w) / 2, y = (g_screen.top + g_screen.bottom - h) / 2;
    bar_edge(g_me, false);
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
    bar_sheet_off(&g_on);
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
    case WM_PRINTCLIENT: bar_sheet_to(&g_on, (HDC)w); return 0;
    case WM_PAINT: bar_sheet_paint(&g_on, h); return 0;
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
    g_test = bar_testing(); // On a desktop of its own, where there is neither Alt nor a picture
    HWND me = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"AortaSwitch", L"Open windows", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (me) {
        bar_edge(me, true);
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
