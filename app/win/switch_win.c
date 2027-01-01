// Alt+Tab: live pictures of the open windows in rows, the last used first, with a line to search them below. keys_win.c hands every
// key over while this is open, and here it is decided what they mean. Where they lead and how large it all is, is in switch.blood.
// Windows itself paints the pictures, on top of ours. The window is there all the time, but hidden and without anything in it.
#include "bar_win.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <objbase.h>

enum { WM_START = WM_APP + 1, WM_PRESS, WM_LETGO, WM_ICONS, TICK_MS = 45, SHOW_TICKS = 2, LOOK_TICKS = 6, MOST = 64, RECENT = 64, TYPED = 40 };
enum { PAD = 14, GAP = 8, FOOT = 50, WORDS = 46, RIM = 8, NARROWEST = 560, FIELD = 34, CROSS = 22, BIG = 56 }; // In points, as in switch.blood
enum { ON = 1, BACK, UP, DOWN };
typedef struct Tile {
    HWND h;
    HTHUMBNAIL pic;
    bool live, tried;                             // Windows has a picture of it; its large icon was asked for
    wchar_t title[160], name[96];
    char whole[480], app[96];
    uint8_t *icon, *big;
    uint32_t side, big_side;
} Tile;

static HWND g_me;
static DWORD g_thread;
static volatile LONG g_count, g_session;          // The one that is open, as the keys know it; 0: none
static HWND g_recent[RECENT];                     // The last used first
static uint32_t g_recent_n;
static Tile g_tiles[MOST];
static uint32_t g_n, g_meant[MOST], g_meant_n, g_at, g_top; // g_top: the first row that shows
static uint32_t g_cols, g_rows, g_ticks;
static LONG g_mine;                               // The session this thread is in; 0: none
static bool g_shown, g_test, g_cross;
static int g_under = -1, g_tile_w, g_tile_h, g_left;
static float g_scale = 1;
static wchar_t g_typed[TYPED + 1];
static POINT g_rest;                              // Where the pointer lay when it all came up
static bool g_moved;
static RECT g_screen;
static HFONT g_font, g_small, g_signs;
static BarSheet g_on;

static int px(float pt) { return (int)(pt * g_scale + 0.5f); }
static void tile_off(Tile *t) {
    if (t->pic) (void)DwmUnregisterThumbnail(t->pic);
    free(t->icon);
    free(t->big);
    memset(t, 0, sizeof *t);
}

// ---- Which windows ----

static void used(HWND h) {
    uint32_t i = 0;
    if (!h || !(h = GetAncestor(h, GA_ROOTOWNER))) return;
    for (; i < g_recent_n && g_recent[i] != h; i++) {}
    if (i == RECENT) i--; else if (i == g_recent_n) g_recent_n++;
    for (; i > 0; i--) g_recent[i] = g_recent[i - 1];
    g_recent[0] = h;
}
typedef struct Found { HWND h[MOST]; uint32_t place[MOST], n; } Found;
// In the order they lie on top of each other, which counts for those that haven't been in front since we are here.
static BOOL CALLBACK find(HWND h, LPARAM l) {
    Found *f = (Found *)l;
    uint32_t place = 0, i;
    if (!bar_has_button(h)) return TRUE;
    while (place < g_recent_n && g_recent[place] != h) place++;
    if (place == g_recent_n) place = RECENT;
    for (i = f->n; i > 0 && f->place[i - 1] > place; i--) { f->h[i] = f->h[i - 1]; f->place[i] = f->place[i - 1]; }
    f->h[i] = h;
    f->place[i] = place;
    return ++f->n < MOST;
}
static void gather(void) {
    static Found f;
    f.n = 0;
    (void)EnumWindows(find, (LPARAM)&f);
    for (g_n = 0; g_n < f.n; g_n++) {
        Tile *t = &g_tiles[g_n];
        t->h = f.h[g_n];
        if (InternalGetWindowText(t->h, t->title, ARRAYSIZE(t->title)) <= 0) t->title[0] = 0;
        bar_utf8(t->title, t->whole, sizeof t->whole);
        t->icon = bar_window_icon(t->h, &t->side, t->app);
        bar_title(t->whole, t->app, t->title, ARRAYSIZE(t->title)); // Searched in full, shown without the app's name twice
        (void)MultiByteToWideChar(CP_UTF8, 0, t->app, -1, t->name, ARRAYSIZE(t->name));
    }
}
static void search(void) {
    char typed[TYPED * 3 + 1];
    bar_utf8(g_typed, typed, sizeof typed);
    g_meant_n = 0;
    for (uint32_t i = 0; i < g_n; i++) {
        const Tile *t = &g_tiles[i];
        if (aorta_window_meant((const uint8_t *)typed, strlen(typed), (const uint8_t *)t->whole, strlen(t->whole), (const uint8_t *)t->app, strlen(t->app))) g_meant[g_meant_n++] = i;
    }
    if (g_at >= g_meant_n) g_at = g_meant_n ? g_meant_n - 1 : 0;
}
static Tile *picked(void) { return g_meant_n ? &g_tiles[g_meant[g_at]] : NULL; }

// ---- Where things are ----

static uint32_t rows_in_all(void) { return (g_meant_n + g_cols - 1) / g_cols; }
static RECT tile_at(uint32_t i) {
    int x = g_left + (int)(i % g_cols) * (g_tile_w + px(GAP)), y = px(PAD) + ((int)(i / g_cols) - (int)g_top) * (g_tile_h + px(GAP));
    return (RECT){ x, y, x + g_tile_w, y + g_tile_h };
}
static bool in_sight(uint32_t i) { return i < g_meant_n && i / g_cols >= g_top && i / g_cols < g_top + g_rows; }
static RECT picture_of(RECT t) { return (RECT){ t.left + px(RIM), t.top + px(RIM), t.right - px(RIM), t.bottom - px(WORDS) }; }
static RECT cross_of(RECT t) { int y = t.bottom - px(WORDS + CROSS) / 2; return (RECT){ t.right - px(RIM + CROSS), y, t.right - px(RIM), y + px(CROSS) }; }
static int tile_under(int x, int y) {
    for (uint32_t i = g_top * g_cols; in_sight(i); i++) { RECT r = tile_at(i); if (PtInRect(&r, (POINT){ x, y })) return (int)i; }
    return -1;
}

// ---- Painting ----

static int wide(HFONT f, const wchar_t *t) {
    SIZE s = { 0 };
    (void)SelectObject(g_on.dc, f);
    (void)GetTextExtentPoint32W(g_on.dc, t, (int)wcslen(t), &s);
    return s.cx;
}
// A key and what it does, the right edge at `x`. Returns where the next one ends.
static int hint(int x, int mid, const wchar_t *key, const wchar_t *does, BarInk c, uint32_t cap) {
    int w = wide(g_small, does), k = wide(g_small, key) + px(12);
    bar_words(&g_on, g_small, does, (RECT){ x - w, mid - px(12), x + px(2), mid + px(12) }, c.faint, 0);
    RECT box = { x - w - px(7) - k, mid - px(10), x - w - px(7), mid + px(10) };
    bar_box(&g_on, box, px(6), cap);
    bar_words(&g_on, g_small, key, box, c.plain, DT_CENTER);
    return box.left - px(14);
}
static void draw_tile(uint32_t i, BarInk c, uint32_t card) {
    const Tile *t = &g_tiles[g_meant[i]];
    RECT r = tile_at(i), p = picture_of(r), x = cross_of(r);
    bool here = i == g_at, under = (int)i == g_under, two = t->name[0] && wcscmp(t->name, t->title) != 0;
    if (here) {
        int line = px(2);
        bar_box(&g_on, r, px(14), c.strong);
        r = (RECT){ r.left + line, r.top + line, r.right - line, r.bottom - line };
        bar_box(&g_on, r, px(14) - line, c.on);
    } else bar_box(&g_on, r, px(14), card);
    if (!t->live) {                               // As of one that was small before we started
        int side = px(BIG);
        bar_draw_icon(&g_on, t->big ? t->big : t->icon, t->big ? t->big_side : t->side, (p.left + p.right - side) / 2, (p.top + p.bottom - side) / 2, side);
    }
    int mid = p.bottom + px(WORDS) / 2, icon = px(22);
    bar_draw_icon(&g_on, t->icon, t->side, p.left + px(3), mid - icon / 2, icon);
    RECT w = { p.left + px(34), two ? mid - px(18) : mid - px(12), x.left - px(4), two ? mid + px(1) : mid + px(12) };
    bar_words(&g_on, g_font, t->title, w, here ? c.strong : c.plain, DT_END_ELLIPSIS);
    if (two) bar_words(&g_on, g_small, t->name, (RECT){ w.left, mid, w.right, mid + px(17) }, c.faint, DT_END_ELLIPSIS);
    if (under) {
        if (g_cross) bar_box(&g_on, x, px(7), c.over);
        bar_words(&g_on, g_signs, L"\xE8BB", x, g_cross ? c.strong : c.faint, DT_CENTER);
    } else if (i < 9 && !g_typed[0]) bar_words(&g_on, g_small, (wchar_t[]){ (wchar_t)(L'1' + i), 0 }, x, c.faint, DT_CENTER);
}
static void draw(void) {
    bool light = bar_is_light();
    BarInk c = bar_ink();
    uint32_t card = light ? 0xF1F1F4 : 0x1A1A1E, rows = rows_in_all();
    if (!g_on.dc) return;
    for (int i = 0, n = g_on.w * g_on.h; i < n; i++) g_on.px[i] = c.ground;
    for (uint32_t i = g_top * g_cols; in_sight(i); i++) draw_tile(i, c, card);
    if (!g_meant_n) bar_words(&g_on, g_font, L"No open window is called that", (RECT){ 0, px(PAD), g_on.w, g_on.h - px(FOOT) }, c.faint, DT_CENTER);
    if (rows > g_rows) {                          // How far down it is
        int from = px(PAD), all = (int)g_rows * (g_tile_h + px(GAP)) - px(GAP), y = from + all * (int)g_top / (int)rows;
        bar_box(&g_on, (RECT){ g_on.w - px(8), y, g_on.w - px(5), y + all * (int)g_rows / (int)rows }, px(3) / 2, c.over);
    }
    int mid = g_on.h - px(FOOT) / 2, x = g_on.w - px(PAD + 4);
    x = hint(x, mid, L"Del", L"close", c, c.on);
    x = hint(x, mid, L"1\x2013\x39", L"open", c, c.on);
    x = hint(x, mid, L"Tab", L"next", c, c.on);
    RECT f = { px(PAD), mid - px(FIELD) / 2, min(x, px(PAD + 420)), mid + px(FIELD) / 2 };
    bar_box(&g_on, f, px(12), card);
    bar_words(&g_on, g_signs, L"\xE721", (RECT){ f.left + px(12), f.top, f.left + px(32), f.bottom }, c.faint, 0);
    RECT t = { f.left + px(38), f.top, f.right - px(12), f.bottom };
    if (g_typed[0]) {                             // The end of it, with a caret behind
        int w = wide(g_font, g_typed), over = w - (t.right - t.left - px(4));
        bar_words(&g_on, g_font, g_typed, t, c.strong, over > 0 ? DT_RIGHT : 0);
        int at = over > 0 ? t.right + px(1) : t.left + w + px(1);
        bar_box(&g_on, (RECT){ at, mid - px(8), at + max(1, px(1)), mid + px(8) }, 0, c.strong);
    } else bar_words(&g_on, g_font, L"Type to find a window", t, c.faint, DT_END_ELLIPSIS);
    for (int i = 0, n = g_on.w * g_on.h; i < n; i++) g_on.px[i] |= 0xFF000000u;
}
static void redraw(void) { draw(); (void)InvalidateRect(g_me, NULL, FALSE); (void)UpdateWindow(g_me); }

// ---- On screen ----

// Live pictures for those in sight and for no others.
static void pictures(void) {
    uint32_t first = g_top * g_cols;
    bool seen[MOST] = { 0 }, wants = false;
    for (uint32_t i = first; in_sight(i); i++) {
        Tile *t = &g_tiles[g_meant[i]];
        seen[g_meant[i]] = true;
        t->live = bar_picture(g_me, t->h, &t->pic, picture_of(tile_at(i)));
        wants |= !t->live && !t->tried;
    }
    for (uint32_t i = 0; i < g_n; i++) if (g_tiles[i].pic && (!seen[i] || !g_tiles[i].live)) { (void)DwmUnregisterThumbnail(g_tiles[i].pic); g_tiles[i].pic = NULL; }
    if (wants) (void)PostMessageW(g_me, WM_ICONS, 0, 0);
}
// Large icons take a while to get, so one at a time and once the rest is on screen.
static void icons(void) {
    for (uint32_t i = g_top * g_cols; in_sight(i); i++) {
        Tile *t = &g_tiles[g_meant[i]];
        if (t->live || t->tried) continue;
        t->tried = true;
        t->big = bar_window_big_icon(t->h, (uint32_t)px(BIG), &t->big_side);
        if (g_shown) redraw();
        (void)PostMessageW(g_me, WM_ICONS, 0, 0);
        return;
    }
}
static void scroll_to(void) { g_top = g_meant_n ? (uint32_t)aorta_switch_top(rows_in_all(), g_rows, g_at / g_cols, g_top) : 0; }
// For all the open windows, also while fewer of them are meant, so that nothing jumps while the user types.
static void size(void) {
    float out[4] = { 1, 1, 200, 180 };
    aorta_switch_grid(g_n, (float)(g_screen.right - g_screen.left) / g_scale, (float)(g_screen.bottom - g_screen.top) / g_scale, out, 4);
    g_cols = max(1u, (uint32_t)out[0]);
    g_rows = max(1u, (uint32_t)out[1]);
    g_tile_w = px(out[2]);
    g_tile_h = px(out[3]);
}
static void place(void) {
    int across = (int)g_cols * (g_tile_w + px(GAP)) - px(GAP), w = max(across + 2 * px(PAD), px(NARROWEST)), h = (int)g_rows * (g_tile_h + px(GAP)) - px(GAP) + px(PAD + FOOT);
    g_left = (w - across) / 2;
    if (!bar_sheet(&g_on, w, h)) return;
    pictures();
    draw();
    bar_edge(g_me, false);
    (void)SetWindowPos(g_me, HWND_TOPMOST, (g_screen.left + g_screen.right - w) / 2, (g_screen.top + g_screen.bottom - h) / 2, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    (void)InvalidateRect(g_me, NULL, FALSE);
    (void)UpdateWindow(g_me);
}
static void show(void) {
    if (g_shown) return;
    g_shown = true;
    g_moved = false;
    g_under = -1;
    (void)GetCursorPos(&g_rest);
    if (!g_font) { g_font = bar_font(px(13), 500, false); g_small = bar_font(px(12), 400, false); g_signs = bar_font(px(11), 400, true); }
    place();
}
static void leave(void) {
    (void)KillTimer(g_me, 1);
    if (g_shown) (void)ShowWindow(g_me, SW_HIDE);
    g_shown = false;
    while (g_n) tile_off(&g_tiles[--g_n]);
    g_meant_n = 0;
    bar_sheet_off(&g_on);
    // Only this one: the keys may have begun another by now.
    (void)InterlockedCompareExchange(&g_session, 0, g_mine);
    g_mine = 0;
}
static void start(bool back, LONG session) {
    HWND front = GetForegroundWindow();
    MONITORINFO m = { .cbSize = sizeof m };
    UINT dpi = GetDpiForSystem();
    float scale = dpi ? (float)dpi / 96.0f : 1.0f;
    wchar_t kind[16] = L"";
    if (g_mine) leave();
    if (scale != g_scale && g_font) { (void)DeleteObject(g_font); (void)DeleteObject(g_small); (void)DeleteObject(g_signs); g_font = NULL; }
    g_scale = scale;
    g_mine = session;
    (void)GetMonitorInfoW(MonitorFromWindow(front, MONITOR_DEFAULTTOPRIMARY), &m);
    g_screen = m.rcMonitor;
    used(front);
    gather();
    if (!g_n) { leave(); return; }
    g_typed[0] = 0;
    g_at = g_top = g_ticks = 0;
    search();
    size();
    // The first is the one in use, so the next is meant. From the desktop, or with the first one small, it is the first itself.
    if (front) (void)GetClassNameW(front, kind, ARRAYSIZE(kind));
    bool at_desk = (front && front == GetShellWindow()) || wcscmp(kind, L"WorkerW") == 0 || IsIconic(g_tiles[0].h);
    g_at = back ? g_meant_n - 1 : g_meant_n > 1 && !at_desk ? 1 : 0;
    scroll_to();
    (void)SetTimer(g_me, 1, TICK_MS, NULL);
}
static void open_picked(void) {
    const Tile *t = picked();
    HWND h = t ? t->h : NULL;
    leave();
    if (!h || !IsWindow(h)) return;
    used(h);
    bar_show_window(h);
    if (g_test) (void)SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); // Nothing comes to the front there.
}
static void close_picked(void) {
    const Tile *t = picked();
    if (t) (void)PostMessageW(t->h, WM_SYSCOMMAND, SC_CLOSE, 0); // It may ask whether to save; then it stays.
    show();
}
// Windows that have closed leave. New ones wait for the next time: nothing is to move under the user's hand.
static void look(void) {
    const Tile *on = picked();
    HWND was = on ? on->h : NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_n; i++) {
        if (!IsWindow(g_tiles[i].h) || !IsWindowVisible(g_tiles[i].h)) { tile_off(&g_tiles[i]); continue; }
        if (n != i) { g_tiles[n] = g_tiles[i]; memset(&g_tiles[i], 0, sizeof g_tiles[i]); }
        n++;
    }
    if (n == g_n) return;
    g_n = n;
    if (!n) { leave(); return; }
    search();
    size();
    for (uint32_t i = 0; i < g_meant_n; i++) if (g_tiles[g_meant[i]].h == was) g_at = i;
    scroll_to();
    g_under = -1;
    place();
}
// One tick for everything. A quick tap of Alt+Tab is over before the second one, and nothing flashes up.
static void tick(void) {
    g_ticks++;
    // Letting go may have gone unheard, as when Windows asked for the administrator in between.
    if (!g_test && GetAsyncKeyState(VK_MENU) >= 0) { open_picked(); return; }
    if (g_ticks >= SHOW_TICKS) show();
    if (g_shown && g_ticks % LOOK_TICKS == 0) look();
}

// ---- The keys ----

static void walk(uint32_t way) {
    uint32_t top = g_top;
    g_at = (uint32_t)aorta_switch_walk(g_meant_n, g_cols, g_at, way);
    scroll_to();
    g_under = -1;
    g_moved = false;
    (void)GetCursorPos(&g_rest);
    if (!g_shown) { if (way != ON) show(); return; }
    if (g_top != top) pictures();
    redraw();
}
static void typed(wchar_t c) {
    size_t n = wcslen(g_typed);
    if (c == 8) { if (!n) return; g_typed[n - 1] = 0; }
    else { if (n == TYPED || (c == L' ' && !n)) return; g_typed[n] = c; g_typed[n + 1] = 0; }
    g_at = g_top = 0;
    g_under = -1;
    search();
    if (g_shown) { pictures(); redraw(); } else show();
}
// The screen with all this on it, on the clipboard. With Alt held, Windows would take the window behind.
static void photo(void) {
    int w = g_screen.right - g_screen.left, h = g_screen.bottom - g_screen.top;
    show();
    (void)DwmFlush();
    HDC screen = GetDC(NULL), dc = CreateCompatibleDC(screen);
    HBITMAP b = CreateCompatibleBitmap(screen, w, h);
    if (dc && b) {
        HGDIOBJ old = SelectObject(dc, b);
        (void)BitBlt(dc, 0, 0, w, h, screen, g_screen.left, g_screen.top, SRCCOPY);
        (void)SelectObject(dc, old);
        if (!g_test && OpenClipboard(g_me)) {     // Never the user's clipboard in a test
            (void)EmptyClipboard();
            if (SetClipboardData(CF_BITMAP, b)) b = NULL; // It is Windows' now.
            (void)CloseClipboard();
        }
    }
    if (b) (void)DeleteObject(b);
    if (dc) (void)DeleteDC(dc);
    (void)ReleaseDC(NULL, screen);
}
// What is on the key on the user's keyboard, as if Alt weren't held. 0: no letter.
static wchar_t letter(UINT vk, UINT scan, uint32_t how) {
    BYTE down[256] = { 0 };
    wchar_t t[4];
    if (how & PRESS_SHIFT) down[VK_SHIFT] = 0x80;
    if (how & PRESS_CAPS) down[VK_CAPITAL] = 1;
    HKL keys = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), NULL));
    return ToUnicodeEx(vk, scan, down, t, 4, 4, keys) == 1 && t[0] >= 32 ? t[0] : 0; // 4: an accent that waits for its letter stays.
}
static void press(UINT vk, UINT scan, uint32_t how) {
    bool again = how & PRESS_AGAIN;
    switch (vk) {
    case VK_TAB: walk(how & PRESS_SHIFT ? BACK : ON); return;
    case VK_RIGHT: walk(ON); return;
    case VK_LEFT: walk(BACK); return;
    case VK_UP: walk(UP); return;
    case VK_DOWN: walk(DOWN); return;
    case VK_BACK: typed(8); return;
    case VK_RETURN: open_picked(); return;
    case VK_ESCAPE: leave(); return;
    case VK_DELETE: if (!again) close_picked(); return;
    case VK_SNAPSHOT: if (!again) photo(); return;
    default: break;
    }
    if (again) return;
    wchar_t c = letter(vk, scan, how);
    if (c >= L'1' && c <= L'9' && !g_typed[0]) {  // The numbers on the tiles; within a search they are part of it.
        if ((uint32_t)(c - L'1') < g_meant_n) { g_at = (uint32_t)(c - L'1'); open_picked(); }
    } else if (c) typed(c);
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l), at;
    switch (m) {
    case WM_START: start(w != 0, (LONG)l); return 0;
    case WM_PRESS: if (g_mine) press(LOWORD(w), HIWORD(w), (uint32_t)l); return 0;
    case WM_LETGO: if (g_mine) open_picked(); return 0;
    case WM_ICONS: if (g_mine) icons(); return 0;
    case WM_TIMER: if (g_mine) tick(); return 0;
    case WM_MOUSEMOVE: {
        POINT p;
        // It came up under the pointer; that doesn't pick anything.
        if (!g_moved && !g_test && GetCursorPos(&p) && abs(p.x - g_rest.x) < px(5) && abs(p.y - g_rest.y) < px(5)) return 0;
        g_moved = true;
        at = tile_under(x, y);
        RECT c = at >= 0 ? cross_of(tile_at((uint32_t)at)) : (RECT){ 0 };
        bool cross = at >= 0 && PtInRect(&c, (POINT){ x, y });
        if (at != g_under || cross != g_cross) { g_under = at; g_cross = cross; if (at >= 0) g_at = (uint32_t)at; redraw(); }
        (void)TrackMouseEvent(&(TRACKMOUSEEVENT){ .cbSize = sizeof(TRACKMOUSEEVENT), .dwFlags = TME_LEAVE, .hwndTrack = h });
        return 0;
    }
    case WM_MOUSELEAVE: if (g_under >= 0) { g_under = -1; redraw(); } return 0;
    case WM_LBUTTONUP: case WM_MBUTTONUP:
        at = g_mine ? tile_under(x, y) : -1;
        if (at < 0) return 0;
        g_at = (uint32_t)at;
        if (m == WM_MBUTTONUP || (g_cross && g_under == at)) close_picked(); else open_picked();
        return 0;
    case WM_MOUSEWHEEL: {
        uint32_t rows = rows_in_all(), top = g_top;
        if (!g_mine || !g_shown || rows <= g_rows) return 0;
        g_top = GET_WHEEL_DELTA_WPARAM(w) > 0 ? (top ? top - 1 : 0) : min(top + 1, rows - g_rows);
        g_under = -1;
        if (g_top != top) { pictures(); redraw(); }
        return 0;
    }
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: bar_sheet_to(&g_on, (HDC)w); return 0;
    case WM_PAINT: bar_sheet_paint(&g_on, h); return 0;
    case WM_DISPLAYCHANGE: if (g_mine) leave(); return 0;
    default: return DefWindowProcW(h, m, w, l);
    }
}
static void CALLBACK to_front(HWINEVENTHOOK hook, DWORD ev, HWND h, LONG obj, LONG kid, DWORD tid, DWORD ms) {
    (void)hook; (void)ev; (void)obj; (void)kid; (void)tid; (void)ms;
    if (g_shown && h != g_me && (g_test || h == GetForegroundWindow())) leave(); // Something else took over.
    used(h);
}
static DWORD WINAPI run(void *up) {
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaSwitch", .hCursor = LoadCursorW(NULL, IDC_ARROW) };
    MSG m;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (void)RegisterClassW(&wc);
    g_test = bar_testing();                       // On a desktop of its own, where there is neither Alt nor a picture
    HWND me = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"AortaSwitch", L"Open windows", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (me) {
        bar_edge(me, true);
        (void)DwmExtendFrameIntoClientArea(me, &(MARGINS){ -1, -1, -1, -1 }); // So that it takes how solid each pixel is from us
        (void)SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, to_front, 0, 0, WINEVENT_OUTOFCONTEXT);
        used(GetForegroundWindow());
    }
    g_me = me;
    (void)SetEvent((HANDLE)up);
    while (me && GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}

// ---- For keys_win.c ----

// From one thread only. Not before it is wanted; then it stays.
void bar_switch_prefs(bool on) {
    if (!on || g_thread) return;
    HANDLE up = CreateEventW(NULL, TRUE, FALSE, NULL), t = up ? CreateThread(NULL, 256 * 1024, run, up, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_thread) : NULL;
    if (t) { (void)WaitForSingleObject(up, 2000); (void)CloseHandle(t); }
    if (up) (void)CloseHandle(up);
}
// False: leave it to Windows. Over a game that has the screen to itself nothing of ours could be seen.
bool bar_switch_ready(void) {
    QUERY_USER_NOTIFICATION_STATE s;
    if (!g_me || !bar_pref(P_SWITCH)) return false;
    return !bar_under() || FAILED(SHQueryUserNotificationState(&s)) || s != QUNS_RUNNING_D3D_FULL_SCREEN;
}
bool bar_switching(void) { return g_session != 0; }
void bar_switch_start(bool back) {
    LONG mine = InterlockedIncrement(&g_count);
    (void)InterlockedExchange(&g_session, mine);
    if (!PostMessageW(g_me, WM_START, back, mine)) (void)InterlockedExchange(&g_session, 0);
}
void bar_switch_press(DWORD vk, DWORD scan, uint32_t how) { (void)PostMessageW(g_me, WM_PRESS, MAKEWPARAM(vk, scan), how); }
// Nothing comes after it, so the keys belong to the programs again at once.
void bar_switch_letgo(void) { (void)InterlockedExchange(&g_session, 0); (void)PostMessageW(g_me, WM_LETGO, 0, 0); }
