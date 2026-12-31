// A menu of Windows in the look of the panels: any `HMENU`, with what the programs on this PC have put in it. The usual things to
// do with a file stand side by side at the top, the rest is below them as Windows has it. It never takes the keyboard from
// the program behind: `menus_win.c` listens for the keys and hands them over.
#include "bar_win.h"
#include <windowsx.h>
#include <shobjidl.h>

enum { M_KEY = WM_APP + 1, M_CLOSE, T_SUB = 1, T_FRONT, DEEP = 6, WAIT = 110, EDGE = 6, ROW = 30, LEAST = 22, SEAM = 9, TOP = 54, NARROW = 210, WIDEST = 380, STRIP = 5 };
typedef struct Entry { wchar_t text[140], key, sign; uint32_t id; HMENU sub; bool line, off, tick; uint8_t *px; uint32_t side; RECT at; } Entry;
typedef struct Level { HWND win; HMENU menu; Entry *e; int n, strip, hot, from; int slid, tall; BarSheet on; } Level; // strip: entries at the top. from: the entry of the one before.
typedef struct Menu { IContextMenu *cm; Level l[DEEP]; int deep, wants; uint32_t picked; bool over; HWND behind; float scale; int row; HFONT font, label, signs, tiny; } Menu;

static HWND volatile g_front;                     // Of the menu that is open
static volatile LONG g_waits;                     // Keys it hasn't seen yet

static int px(const Menu *m, int pt) { return (int)((float)pt * m->scale + 0.5f); }

// ---- What is in it ----

static const struct { const char *verb; wchar_t sign; const wchar_t *word; } k_signs[] = {
    { "cut", 0xE8C6, L"Cut" }, { "copy", 0xE8C8, L"Copy" }, { "paste", 0xE77F, L"Paste" }, { "rename", 0xE8AC, L"Rename" }, { "delete", 0xE74D, L"Delete" }, // First these STRIP
    { "open", 0xE8E5 }, { "opennew", 0xE8A7 }, { "opennewwindow", 0xE8A7 }, { "opennewtab", 0xE8A7 }, { "edit", 0xE70F }, { "print", 0xE749 }, { "openas", 0xE7AC }, { "runas", 0xE7EF },
    { "properties", 0xE946 }, { "copyaspath", 0xE71B }, { "link", 0xE8AD }, { "Windows.ModernShare", 0xE72D }, { "Windows.Share", 0xE902 }, { "PreviousVersions", 0xE81C },
    { "pintohome", 0xE718 }, { "PinToStartScreen", 0xE718 }, { "pintohomefile", 0xE734 }, { "New", 0xE710 }, { "Display", 0xE7F4 }, { "Personalize", 0xE771 }, { "undo", 0xE7A7 },
};
static wchar_t own_sign(uint32_t id) { return id == MENU_VIEW ? 0xF0E2 : id == MENU_SORT ? 0xE8CB : id == MENU_REFRESH ? 0xE72C : id == MENU_PASTE ? 0xE77F : 0; }

// A picture from a menu, which Windows has with the colours multiplied by how solid they are.
static uint8_t *picture(HBITMAP b, uint32_t *side) {
    BITMAP o;
    if ((uintptr_t)b <= 11 || (intptr_t)b == -1 || !GetObjectW(b, sizeof o, &o) || o.bmWidth <= 0 || o.bmWidth > 256 || abs(o.bmHeight) > 256) return NULL;
    int w = o.bmWidth, h = abs(o.bmHeight), s = max(w, h);
    uint8_t *from = malloc((size_t)(w * h) * 4), *to = calloc((size_t)(s * s), 4);
    BITMAPINFO i = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32 } };
    HDC dc = GetDC(NULL);
    bool ok = from && to && GetDIBits(dc, b, 0, (UINT)h, from, &i, DIB_RGB_COLORS) == h, solid = true;
    (void)ReleaseDC(NULL, dc);
    for (int k = 0; ok && solid && k < w * h; k++) solid = from[k * 4 + 3] == 0;
    for (int y = 0; ok && y < h; y++) for (int x = 0; x < w; x++) {
        const uint8_t *p = from + (y * w + x) * 4;
        uint8_t *q = to + ((y + (s - h) / 2) * s + x + (s - w) / 2) * 4;
        uint32_t a = solid ? 255 : p[3];
        for (int c = 0; a && c < 3; c++) q[c] = (uint8_t)min(255u, (p[2 - c] * 255u + a / 2) / a);
        q[3] = (uint8_t)a;
    }
    free(from);
    if (!ok) { free(to); return NULL; }
    // A sign all in black can't be seen on a dark menu, nor one all in white on a light one.
    bool light = bar_is_light(), lost = !solid;
    for (int k = 0; lost && k < s * s; k++) { const uint8_t *q = to + k * 4; if (q[3] > 40) lost = light ? min(q[0], min(q[1], q[2])) > 215 : max(q[0], max(q[1], q[2])) < 50; }
    if (lost) for (int k = 0; k < s * s; k++) memset(to + k * 4, light ? 0x2C : 0xDC, 3);
    *side = (uint32_t)s;
    return to;
}
// "&Open\tCtrl+O" is "Open", and O picks it.
static void words(const wchar_t *t, Entry *e) {
    int n = 0;
    for (; *t && *t != L'\t' && n < (int)ARRAYSIZE(e->text) - 1; t++) {
        if (*t == L'&' && t[1] && *++t != L'&' && !e->key) e->key = (wchar_t)(uintptr_t)CharUpperW((LPWSTR)(uintptr_t)*t);
        e->text[n++] = *t;
    }
    while (n && e->text[n - 1] == L' ') n--;
    e->text[n] = 0;
}
static void told(Menu *m, HMENU sub, int at) {    // Programs fill theirs only when they are about to show.
    IContextMenu3 *three = NULL;
    IContextMenu2 *two = NULL;
    LRESULT r;
    if (!m->cm) return;
    if (SUCCEEDED(IContextMenu_QueryInterface(m->cm, &IID_IContextMenu3, (void **)&three))) (void)IContextMenu3_HandleMenuMsg2(three, WM_INITMENUPOPUP, (WPARAM)sub, at, &r);
    else if (SUCCEEDED(IContextMenu_QueryInterface(m->cm, &IID_IContextMenu2, (void **)&two))) (void)IContextMenu2_HandleMenuMsg(two, WM_INITMENUPOPUP, (WPARAM)sub, at);
    bar_drop(three);
    bar_drop(two);
}
static void read(Menu *m, Level *l) {
    int all = GetMenuItemCount(l->menu), n = 0;
    bool root = l == m->l;
    l->e = all > 0 ? calloc((size_t)all, sizeof *l->e) : NULL;
    if (!l->e) return;
    Entry top[STRIP] = { 0 };
    for (int i = 0; i < all; i++) {
        wchar_t t[300] = L"";
        char verb[80] = "";
        MENUITEMINFOW q = { .cbSize = sizeof q, .fMask = MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_STRING | MIIM_SUBMENU | MIIM_BITMAP, .dwTypeData = t, .cch = ARRAYSIZE(t) };
        if (!GetMenuItemInfoW(l->menu, (UINT)i, TRUE, &q)) continue;
        if (q.fType & MFT_SEPARATOR) { if (n && !l->e[n - 1].line) l->e[n++].line = true; continue; }
        Entry e = { .id = q.wID, .sub = q.hSubMenu, .off = (q.fState & MFS_DISABLED) != 0, .tick = (q.fState & MFS_CHECKED) != 0 };
        if (m->cm && q.wID && q.wID < MENU_OURS) (void)IContextMenu_GetCommandString(m->cm, q.wID - 1, GCS_VERBA, NULL, verb, sizeof verb);
        verb[sizeof verb - 1] = 0;
        words(t, &e);
        int known = -1;
        for (int k = 0; verb[0] && k < (int)ARRAYSIZE(k_signs) && known < 0; k++) if (_stricmp(verb, k_signs[k].verb) == 0) known = k;
        if (known >= 0) e.sign = k_signs[known].sign; else e.sign = own_sign(q.wID);
        if (root && known >= 0 && known < STRIP) { top[known] = e; continue; }
        if (!e.text[0]) continue;                 // It paints itself, and there is nothing to read.
        e.px = picture(q.hbmpItem, &e.side);
        l->e[n++] = e;
    }
    while (n && l->e[n - 1].line) n--;
    for (int k = STRIP - 1; k >= 0; k--) if (top[k].id) {
        (void)wcscpy_s(top[k].text, ARRAYSIZE(top[k].text), k_signs[k].word);
        memmove(l->e + 1, l->e, (size_t)n * sizeof *l->e);
        l->e[0] = top[k];
        l->strip++;
        n++;
    }
    l->n = n;
}

// ---- How it looks ----

static void draw(Menu *m, Level *l) {
    BarInk c = bar_ink();
    const int gap = px(m, EDGE), w = l->on.w;
    bar_box(&l->on, (RECT){ 0, 0, w, l->on.h }, 0, c.ground);
    for (int i = l->strip; i < l->n; i++) {
        const Entry *e = &l->e[i];
        RECT r = e->at;
        OffsetRect(&r, 0, -l->slid);
        if (r.bottom <= 0 || r.top >= l->on.h) continue;
        if (e->line) { int y = (r.top + r.bottom) / 2; bar_box(&l->on, (RECT){ r.left + gap, y, r.right - gap, y + 1 }, 0, c.on); continue; }
        bool hot = i == l->hot;
        if (hot) bar_box(&l->on, r, px(m, 8), c.on);
        uint32_t ink = e->off ? c.faint : hot ? c.strong : c.plain;
        RECT s = { r.left + px(m, 8), r.top, r.left + px(m, 28), r.bottom };
        if (e->px) bar_draw_icon(&l->on, e->px, e->side, s.left + px(m, 2), (s.top + s.bottom - px(m, 16)) / 2, px(m, 16));
        else if (e->tick || e->sign) { wchar_t t[2] = { e->tick ? 0xE73E : e->sign, 0 }; bar_words(&l->on, m->signs, t, s, e->off ? c.faint : c.plain, DT_CENTER); }
        bar_words(&l->on, m->font, e->text, (RECT){ r.left + px(m, 37), r.top, r.right - px(m, e->sub ? 26 : 12), r.bottom }, ink, DT_END_ELLIPSIS);
        if (e->sub) bar_words(&l->on, m->tiny, L"\xE76C", (RECT){ r.right - px(m, 24), r.top, r.right - px(m, 8), r.bottom }, c.faint, DT_CENTER);
    }
    if (l->strip) {                               // It stays where it is while the rest slides.
        bar_box(&l->on, (RECT){ 0, 0, w, px(m, TOP) }, 0, c.ground);
        bar_box(&l->on, (RECT){ 2 * gap, px(m, TOP) - 1, w - 2 * gap, px(m, TOP) }, 0, c.on);
    }
    for (int i = 0; i < l->strip; i++) {
        const Entry *e = &l->e[i];
        RECT r = e->at;
        bool hot = i == l->hot;
        uint32_t ink = e->off ? c.faint : hot ? c.strong : c.plain;
        if (hot) bar_box(&l->on, r, px(m, 8), c.on);
        wchar_t t[2] = { e->sign, 0 };
        bar_words(&l->on, m->signs, t, (RECT){ r.left, r.top + px(m, 5), r.right, r.top + px(m, 23) }, ink, DT_CENTER);
        bar_words(&l->on, m->label, e->text, (RECT){ r.left, r.top + px(m, 23), r.right, r.bottom - px(m, 2) }, hot ? c.strong : c.faint, DT_CENTER);
    }
    (void)InvalidateRect(l->win, NULL, FALSE);
}
static int wide(const Menu *m, const Level *l) {
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ was = SelectObject(dc, m->font);
    int w = px(m, NARROW);
    for (int i = l->strip; i < l->n; i++) {
        SIZE s = { 0 };
        (void)GetTextExtentPoint32W(dc, l->e[i].text, (int)wcslen(l->e[i].text), &s);
        w = max(w, s.cx + px(m, 2 * EDGE + 37 + (l->e[i].sub ? 26 : 12)) + 2);
    }
    if (l->strip) w = max(w, l->strip * px(m, 52) + 2 * px(m, EDGE));
    (void)SelectObject(dc, was);
    (void)DeleteDC(dc);
    return min(w, px(m, WIDEST));
}
static int lay(const Menu *m, Level *l, int w, int row) { // Gives how tall it is.
    int gap = px(m, EDGE), y = l->strip ? px(m, TOP) + px(m, 4) : gap, each = l->strip ? (w - 2 * gap) / l->strip : 0;
    for (int i = 0; i < l->n; i++) {
        if (i < l->strip) { l->e[i].at = (RECT){ gap + i * each, px(m, 4), gap + (i + 1) * each, px(m, TOP - 5) }; continue; }
        int h = l->e[i].line ? px(m, SEAM) : row;
        l->e[i].at = (RECT){ gap, y, w - gap, y + h };
        y += h;
    }
    return y + gap;
}

// ---- Opening and closing ----

static void shut(Menu *m, int from) {
    while (m->deep > from) {
        Level *l = &m->l[--m->deep];
        if (l->win) (void)DestroyWindow(l->win);
        for (int i = 0; i < l->n; i++) free(l->e[i].px);
        free(l->e);
        bar_sheet_off(&l->on);
        *l = (Level){ 0 };
    }
}
static void end(Menu *m, uint32_t picked) { m->picked = picked; m->over = true; }
static bool open(Menu *m, HMENU menu, POINT at, int from) {
    if (m->deep == DEEP) return false;
    Level *l = &m->l[m->deep];
    MONITORINFO on = { .cbSize = sizeof on };
    *l = (Level){ .menu = menu, .hot = -1, .from = from };
    read(m, l);
    m->deep++;
    if (!l->n || !GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &on)) { shut(m, m->deep - 1); return false; }
    RECT room = on.rcWork;
    InflateRect(&room, -px(m, 6), -px(m, 6));
    int w = wide(m, l), row = px(m, ROW), most = room.bottom - room.top;
    while ((l->tall = lay(m, l, w, row)) > most && row > px(m, LEAST)) row--;
    int h = min(l->tall, most), x = at.x, y = at.y;
    if (m->deep > 1) {
        RECT r;
        const Level *b = l - 1;
        (void)GetWindowRect(b->win, &r);
        x = r.right - px(m, 2);
        if (x + w > room.right) x = r.left - w + px(m, 2);
        y = r.top + b->e[from].at.top - b->slid - l->e[0].at.top;
    } else {
        if (x + w > room.right) x -= w;
        if (y + h > room.bottom) y = y - h >= room.top ? y - h : room.bottom - h;
    }
    x = max(room.left, min(x, room.right - w));
    y = max(room.top, min(y, room.bottom - h));
    l->win = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"AortaMenu", L"Menu", WS_POPUP, x, y, w, h, NULL, NULL, GetModuleHandleW(NULL), m);
    if (!l->win || !bar_sheet(&l->on, w, h)) { shut(m, m->deep - 1); return false; }
    bar_edge(l->win, true);
    bar_edge(l->win, false);
    draw(m, l);
    (void)SetWindowPos(l->win, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    (void)UpdateWindow(l->win);
    return true;
}
static void go_in(Menu *m, int depth, int i, bool first) {
    Entry *e = &m->l[depth].e[i];
    if (!e->sub || e->off) return;
    if (m->deep > depth + 1 && m->l[depth + 1].from == i) return;
    shut(m, depth + 1);
    told(m, e->sub, i);
    if (open(m, e->sub, (POINT){ 0 }, i) && first) { Level *l = &m->l[depth + 1]; for (l->hot = 0; l->hot < l->n - 1 && (l->e[l->hot].line || l->e[l->hot].off); l->hot++) {} draw(m, l); }
}
static void pick(Menu *m, int depth, int i, bool key) {
    const Entry *e = &m->l[depth].e[i];
    if (e->line || e->off) return;
    if (e->sub) go_in(m, depth, i, key); else end(m, e->id);
}
static void point(Menu *m, Level *l, int i) {
    if (i == l->hot) return;
    l->hot = i;
    if (i >= l->strip) {                          // In sight, if there is more than fits
        RECT r = l->e[i].at;
        int top = l->strip ? px(m, TOP) : 0, was = l->slid;
        if (r.bottom - l->slid > l->on.h) l->slid = min(r.bottom + px(m, EDGE), l->tall) - l->on.h;
        if (r.top - l->slid < top) l->slid = max(0, r.top - top);
        if (l->slid != was) shut(m, (int)(l - m->l) + 1);
    }
    draw(m, l);
}
static void key(Menu *m, UINT vk) {
    Level *l = &m->l[m->deep - 1];
    int n = l->n, at = l->hot, by = 0;
    if (vk == VK_ESCAPE) { if (m->deep > 1) shut(m, m->deep - 1); else end(m, 0); return; }
    if (vk == VK_LEFT && m->deep > 1 && !(l->strip && at < l->strip)) { shut(m, m->deep - 1); return; }
    if (at >= 0 && (vk == VK_RETURN || vk == VK_SPACE || (vk == VK_RIGHT && l->e[at].sub))) { pick(m, m->deep - 1, at, true); return; }
    if (l->strip && at < l->strip && at >= 0) {
        if (vk == VK_LEFT) by = -1; else if (vk == VK_RIGHT) by = 1; else if (vk == VK_DOWN) { at = l->strip - 1; by = 1; } else if (vk == VK_UP) { at = 0; by = -1; }
    } else if (vk == VK_DOWN) by = 1;
    else if (vk == VK_UP) { by = -1; if (at < 0) at = 0; }
    if (vk == VK_HOME) { at = -1; by = 1; } else if (vk == VK_END) { at = 0; by = -1; }
    if (by) { do at = (at + by + n) % n; while (l->e[at].line); point(m, l, at); return; }
    // A letter: at once if it stands for one, else on to the next that has it.
    int first = -1, many = 0;
    for (int k = 1; k <= n; k++) { int i = (at + k + n) % n; if (!l->e[i].line && l->e[i].key && l->e[i].key == vk) { many++; if (first < 0) first = i; } }
    if (many) point(m, l, first);
    if (many == 1) pick(m, m->deep - 1, first, true);
}
static int entry_at(const Menu *m, const Level *l, POINT p) {
    for (int i = 0; i < l->strip; i++) if (PtInRect(&l->e[i].at, p)) return i;
    if (l->strip && p.y < px(m, TOP)) return -1;
    p.y += l->slid;
    for (int i = l->strip; i < l->n; i++) if (PtInRect(&l->e[i].at, p)) return l->e[i].line ? -1 : i;
    return -1;
}
static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM w, LPARAM lp) {
    Menu *m = (Menu *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) (void)SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((const CREATESTRUCTW *)lp)->lpCreateParams);
    int d = 0;
    while (m && d < m->deep && m->l[d].win != h) d++;
    if (!m || d == m->deep) return DefWindowProcW(h, msg, w, lp);
    Level *l = &m->l[d];
    int at;
    switch (msg) {
    case M_KEY: (void)InterlockedDecrement(&g_waits); if (!m->over) key(m, (UINT)w); return 0;
    case M_CLOSE: end(m, 0); return 0;
    case WM_MOUSEMOVE:
        at = entry_at(m, l, (POINT){ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) });
        if (at >= 0 && at != l->hot) { point(m, l, at); m->wants = d; (void)SetTimer(m->l[0].win, T_SUB, WAIT, NULL); }
        (void)TrackMouseEvent(&(TRACKMOUSEEVENT){ .cbSize = sizeof(TRACKMOUSEEVENT), .dwFlags = TME_LEAVE, .hwndTrack = h });
        return 0;
    case WM_MOUSELEAVE:                           // The one whose own is open stays lit.
        l->hot = d + 1 < m->deep ? m->l[d + 1].from : -1;
        draw(m, l);
        return 0;
    case WM_MOUSEWHEEL:
        if (l->tall <= l->on.h) return 0;
        shut(m, d + 1);
        l->slid = max(0, min(l->tall - l->on.h, l->slid - GET_WHEEL_DELTA_WPARAM(w) * px(m, ROW) * 3 / WHEEL_DELTA));
        draw(m, l);
        return 0;
    case WM_TIMER:
        if (w == T_SUB) {
            (void)KillTimer(h, T_SUB);
            if (m->wants >= m->deep || (at = m->l[m->wants].hot) < 0) return 0;
            if (m->l[m->wants].e[at].sub) go_in(m, m->wants, at, false); else shut(m, m->wants + 1);
        } else if (w == T_FRONT) { HWND f = GetForegroundWindow(); if (!m->behind) m->behind = f; else if (f != m->behind) end(m, 0); }
        return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: if ((at = entry_at(m, l, (POINT){ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) })) >= 0) pick(m, d, at, false); return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: bar_sheet_paint(&l->on, h); return 0;
    default: return DefWindowProcW(h, msg, w, lp);
    }
}

// Shows `menu` at `at` and waits, unless `*last` is no longer `turn`. Gives the number of what was picked, 0 for nothing.
uint32_t bar_menu_pick(HMENU menu, void *cm, POINT at, volatile LONG *last, LONG turn) {
    static volatile LONG made;
    UINT dx = 96, dy = 96;
    Menu m = { .cm = cm, .behind = NULL };
    if (!InterlockedExchange(&made, 1)) (void)RegisterClassW(&(WNDCLASSW){ .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaMenu", .hCursor = LoadCursorW(NULL, IDC_ARROW), .style = CS_DROPSHADOW });
    HRESULT (WINAPI *dpi)(HMONITOR, int, UINT *, UINT *) = (void *)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    if (dpi) (void)dpi(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), 0, &dx, &dy);
    m.scale = (float)dx / 96.0f;
    m.font = bar_font(px(&m, 13), 400, false);
    m.label = bar_font(px(&m, 11), 400, false);
    m.signs = bar_font(px(&m, 15), 400, true);
    m.tiny = bar_font(px(&m, 9), 400, true);
    (void)InterlockedExchange(&g_waits, 0);
    if (open(&m, menu, at, 0)) {
        MSG g;
        g_front = m.l[0].win;
        MemoryBarrier();
        m.over = *last != turn;                   // From here on whoever closes it finds it.
        NotifyWinEvent(EVENT_SYSTEM_MENUPOPUPSTART, m.l[0].win, OBJID_WINDOW, 0); // The bar closes its panel for that.
        (void)SetTimer(m.l[0].win, T_FRONT, 100, NULL);
        while (!m.over && GetMessageW(&g, NULL, 0, 0) > 0) { (void)TranslateMessage(&g); (void)DispatchMessageW(&g); }
        g_front = NULL;
    }
    shut(&m, 0);
    (void)DeleteObject(m.font); (void)DeleteObject(m.label); (void)DeleteObject(m.signs); (void)DeleteObject(m.tiny);
    return m.picked;
}

// ---- For whoever listens to the mouse and the keys ----

bool bar_menu_open(void) { return g_front != NULL; }
void bar_menu_close(void) { HWND h = g_front; if (h) (void)PostMessageW(h, M_CLOSE, 0, 0); }
bool bar_menu_over(POINT p) {
    wchar_t name[16];
    HWND h = WindowFromPoint(p);
    DWORD pid = 0;
    if (h) (void)GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId() && GetClassNameW(h, name, ARRAYSIZE(name)) && wcscmp(name, L"AortaMenu") == 0;
}
// Whether the key is for the menu. Not any more if it doesn't answer: the keyboard must go on.
bool bar_menu_key(UINT vk, bool down) {
    HWND h = g_front;
    if (!h || g_waits > 3) return false;
    if ((vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_LWIN || vk == VK_RWIN || (vk >= VK_VOLUME_MUTE && vk <= VK_MEDIA_PLAY_PAUSE)) { if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_LMENU) bar_menu_close(); return false; }
    if (down) { (void)InterlockedIncrement(&g_waits); if (!PostMessageW(h, M_KEY, vk, 0)) (void)InterlockedDecrement(&g_waits); }
    return true;
}
