// Screenshots: takes one of the whole screen, of a window or of an area, keeps it as a file and on the clipboard, and lets
// the bar hand it on by dragging. While an area is picked the screen stands still: what is seen is a picture of it.
// All of it is done by one thread, which sleeps until somebody wants one.
#include "bar_win.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <stdio.h>

enum { WM_SHOT = WM_APP + 1, WM_DO, WM_DRAG_OUT, WM_LOOK, T_LATE = 1, MOST = 4, WINDOWS = 128, SMALL_W = 88, SMALL_H = 52, BIG_W = 368, BIG_H = 230, SLIP = 5, SPOTS = 17, SPOT = 8 };
typedef struct Shot { uint32_t id, w, h, big_w, big_h; uint8_t *big, *tiny; FILETIME at; wchar_t path[MAX_PATH + 80]; } Shot; // big, tiny: RGBA

static const GUID k_folder = { 0xb7bede81, 0xdf94, 0x4682, { 0xa7, 0xd8, 0x57, 0xa5, 0x26, 0x20, 0xb8, 0x6f } }; // FOLDERID_Screenshots
static const GUID k_data = { 0xb8c0bd9f, 0xed24, 0x455c, { 0x83, 0xe6, 0xd5, 0x39, 0x0c, 0x4f, 0xe8, 0xc4 } }; // BHID_DataObject
static SRWLOCK g_mu = SRWLOCK_INIT;
static Shot g_shots[MOST];                        // The newest first
static uint32_t g_n, g_next = 1;
static Shot g_look;                               // A picture from the clipboard that the card shows; the user has no file of it while g_loose
static uint32_t g_look_id, g_look_clip, g_looks;  // What the card was asked for last: g_look or one of g_shots
static bool g_loose;
static volatile LONG g_rev, g_dragging;
static HWND g_me;
static bool g_test;

static void drop(void *p) { if (p) (void)IUnknown_Release((IUnknown *)p); }
static void news(void) { (void)InterlockedIncrement(&g_rev); bar_changed(); }

// ---- A picture of the screen ----

typedef struct Paper { HDC dc; HBITMAP map; HGDIOBJ was; uint32_t *px; int w, h; } Paper; // Rows from top to bottom, 0xAARRGGBB
static Paper g_bright, g_dim, g_back;
static RECT g_all;                                // Where the picture was taken, in pixels of the desktop

static void burn(Paper *p) {
    if (p->dc) { (void)SelectObject(p->dc, p->was); (void)DeleteObject(p->map); (void)DeleteDC(p->dc); }
    memset(p, 0, sizeof *p);
}
static bool paper(Paper *p, int w, int h) {
    burn(p);
    BITMAPINFO b = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32 } };
    p->dc = CreateCompatibleDC(NULL);
    p->map = p->dc ? CreateDIBSection(p->dc, &b, DIB_RGB_COLORS, (void **)&p->px, NULL, 0) : NULL;
    if (!p->map) { if (p->dc) (void)DeleteDC(p->dc); memset(p, 0, sizeof *p); return false; }
    p->was = SelectObject(p->dc, p->map);
    p->w = w;
    p->h = h;
    return true;
}
static bool grab(RECT r) {
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0 || !paper(&g_bright, w, h)) return false;
    bool ok = true;
    if (g_test) {                                 // Never the user's screen in a test
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) g_bright.px[y * w + x] = (uint32_t)(x * 255 / w) << 16 | (uint32_t)(y * 255 / h) << 8 | ((x / 40 + y / 40) % 2 ? 200u : 60u);
    } else {
        HDC from = GetDC(NULL);
        ok = BitBlt(g_bright.dc, 0, 0, w, h, from, r.left, r.top, SRCCOPY | CAPTUREBLT) != 0;
        (void)ReleaseDC(NULL, from);
        (void)GdiFlush();
    }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) g_bright.px[i] |= 0xff000000u;
    g_all = r;
    return ok;
}

// ---- Making a file of it, and putting it on the clipboard ----

static uint8_t *scaled(IWICImagingFactory *f, IWICBitmapSource *from, const WICRect *cut, UINT w, UINT h) {
    IWICBitmapClipper *c = NULL;
    IWICBitmapScaler *s = NULL;
    IWICFormatConverter *rgba = NULL;
    uint8_t *px = malloc((size_t)w * h * 4);
    if (px && (FAILED(IWICImagingFactory_CreateBitmapClipper(f, &c)) || FAILED(IWICImagingFactory_CreateBitmapScaler(f, &s)) || FAILED(IWICImagingFactory_CreateFormatConverter(f, &rgba))
        || FAILED(IWICBitmapClipper_Initialize(c, from, cut))
        || FAILED(IWICBitmapScaler_Initialize(s, (IWICBitmapSource *)c, w, h, WICBitmapInterpolationModeFant))
        || FAILED(IWICFormatConverter_Initialize(rgba, (IWICBitmapSource *)s, &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))
        || FAILED(IWICFormatConverter_CopyPixels(rgba, NULL, w * 4, w * h * 4, px)))) { free(px); px = NULL; }
    drop(rgba); drop(s); drop(c);
    return px;
}
static IWICBitmapSource *converted(IWICImagingFactory *f, IWICBitmapSource *from, const GUID *to) {
    IWICFormatConverter *c = NULL;
    if (SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &c)) && FAILED(IWICFormatConverter_Initialize(c, from, to, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))) { drop(c); c = NULL; }
    return (IWICBitmapSource *)c;
}
static uint8_t *as_png(IWICImagingFactory *f, IWICBitmapSource *from, size_t *len) {
    IStream *s = SHCreateMemStream(NULL, 0);
    IWICBitmapEncoder *e = NULL;
    IWICBitmapFrameEncode *out = NULL;
    uint8_t *data = NULL;
    STATSTG st;
    LARGE_INTEGER zero = { 0 };
    ULONG n = 0;
    WICPixelFormatGUID solid = GUID_WICPixelFormat24bppBGR;
    IWICBitmapSource *bgr = converted(f, from, &GUID_WICPixelFormat24bppBGR);
    if (s && bgr
        && SUCCEEDED(IWICImagingFactory_CreateEncoder(f, &GUID_ContainerFormatPng, NULL, &e)) && SUCCEEDED(IWICBitmapEncoder_Initialize(e, s, WICBitmapEncoderNoCache))
        && SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(e, &out, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_Initialize(out, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(out, &solid))
        && SUCCEEDED(IWICBitmapFrameEncode_WriteSource(out, bgr, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_Commit(out)) && SUCCEEDED(IWICBitmapEncoder_Commit(e))
        && SUCCEEDED(IStream_Stat(s, &st, STATFLAG_NONAME)) && SUCCEEDED(IStream_Seek(s, zero, STREAM_SEEK_SET, NULL)) && (data = malloc((size_t)st.cbSize.QuadPart))) {
        *len = (size_t)st.cbSize.QuadPart;
        if (FAILED(s->lpVtbl->Read(s, data, (ULONG)*len, &n)) || n != *len) { free(data); data = NULL; }
    }
    drop(out); drop(e); drop(bgr); drop(s);
    return data;
}
static bool put(UINT format, const void *data, size_t len, const void *more, size_t more_n) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, len + more_n);
    uint8_t *p = g ? GlobalLock(g) : NULL;
    if (!p) { if (g) (void)GlobalFree(g); return false; }
    memcpy(p, data, len);
    if (more_n) memcpy(p + len, more, more_n);
    (void)GlobalUnlock(g);
    if (SetClipboardData(format, g)) return true;
    (void)GlobalFree(g);
    return false;
}
// The file for programs that take one, and the plain bitmap for the others. px: rows from top to bottom.
static void to_board(const uint8_t *png, size_t len, const uint32_t *px, int w, int h, const wchar_t *path) {
    if (bar_noted("shot", (const uint8_t *)"copied", 6)) { bar_clip_give(png, len, path); return; } // Never the user's clipboard in a test
    size_t row = (size_t)w * 4;
    uint8_t *up = malloc(row * (size_t)h);        // A bitmap there has its last row first.
    if (up) for (int y = 0; y < h; y++) memcpy(up + (size_t)(h - 1 - y) * row, px + (size_t)y * (size_t)w, row);
    for (int i = 0; i < 20; i++) {
        if (!OpenClipboard(g_me)) { Sleep(10); continue; } // Another program may hold it for a moment.
        BITMAPINFOHEADER b = { .biSize = sizeof b, .biWidth = w, .biHeight = h, .biPlanes = 1, .biBitCount = 32 };
        (void)EmptyClipboard();
        (void)put(RegisterClipboardFormatW(L"PNG"), png, len, NULL, 0);
        if (path[0]) (void)put(RegisterClipboardFormatW(BAR_SHOT_FORMAT), path, (wcslen(path) + 1) * sizeof *path, NULL, 0);
        if (up) (void)put(CF_DIB, &b, sizeof b, up, row * (size_t)h);
        (void)CloseClipboard();
        break;
    }
    free(up);
}
static bool folder(wchar_t out[MAX_PATH + 40]) {
    if (g_test) { if (!bar_data_path(L"Screenshots", out, true)) return false; (void)CreateDirectoryW(out, NULL); return true; }
    PWSTR p = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(&k_folder, KF_FLAG_CREATE, NULL, &p)) && wcslen(p) < MAX_PATH;
    if (ok) (void)wcscpy_s(out, MAX_PATH + 40, p);
    CoTaskMemFree(p);
    return ok;
}
// Where a picture is while it is only looked at or dragged. It is emptied at the next start.
static bool loose_folder(wchar_t out[MAX_PATH + 40]) {
    if (g_test) { if (!bar_data_path(L"Pictures", out, true)) return false; }
    else {
        DWORD n = GetTempPathW(MAX_PATH, out);
        if (!n || n > MAX_PATH || wcscat_s(out, MAX_PATH + 40, L"Aorta pictures")) return false;
    }
    (void)CreateDirectoryW(out, NULL);
    return true;
}
static void empty_loose(void) {
    wchar_t dir[MAX_PATH + 40], path[MAX_PATH + 320];
    WIN32_FIND_DATAW d;
    if (!loose_folder(dir) || swprintf_s(path, ARRAYSIZE(path), L"%s\\Picture *.png", dir) <= 0) return;
    HANDLE f = FindFirstFileW(path, &d);
    if (f == INVALID_HANDLE_VALUE) return;
    do if (swprintf_s(path, ARRAYSIZE(path), L"%s\\%s", dir, d.cFileName) > 0) (void)DeleteFileW(path); while (FindNextFileW(f, &d));
    (void)FindClose(f);
}
static bool write_new(const uint8_t *data, size_t len, const wchar_t *name, wchar_t path[MAX_PATH + 80]) {
    wchar_t dir[MAX_PATH + 40];
    SYSTEMTIME t;
    GetLocalTime(&t);
    if (!(name ? loose_folder(dir) : folder(dir))) return false;
    if (!name) name = L"Screenshot";
    for (int i = 1; i < 100; i++) {
        wchar_t more[8] = L"";
        if (i > 1) (void)swprintf_s(more, 8, L" (%d)", i);
        if (swprintf_s(path, MAX_PATH + 80, L"%s\\%s %04u-%02u-%02u %02u%02u%02u%s.png", dir, name, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, more) <= 0) return false;
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) { if (GetLastError() == ERROR_FILE_EXISTS) continue; return false; }
        DWORD n = 0;
        bool ok = WriteFile(f, data, (DWORD)len, &n, NULL) && n == len;
        (void)CloseHandle(f);
        if (!ok) (void)DeleteFileW(path);
        return ok;
    }
    return false;
}
static void forget(Shot *s) { free(s->big); free(s->tiny); memset(s, 0, sizeof *s); }
static void take_out(uint32_t i) {
    AcquireSRWLockExclusive(&g_mu);
    forget(&g_shots[i]);
    memmove(&g_shots[i], &g_shots[i + 1], (g_n - i - 1) * sizeof(Shot));
    memset(&g_shots[--g_n], 0, sizeof(Shot));
    ReleaseSRWLockExclusive(&g_mu);
}
// The pictures of it for the bar: never larger than it is, and for the small one the middle of it.
static bool pictures(IWICImagingFactory *f, IWICBitmapSource *b, Shot *s) {
    int w = (int)s->w, h = (int)s->h;
    float dots = (float)GetDpiForSystem() / 96.0f, k = min(1.0f, min(BIG_W * dots / (float)w, BIG_H * dots / (float)h));
    s->big_w = max(1u, (uint32_t)((float)w * k + 0.5f));
    s->big_h = max(1u, (uint32_t)((float)h * k + 0.5f));
    WICRect all = { 0, 0, w, h }, mid = all;
    if ((int64_t)w * SMALL_H > (int64_t)h * SMALL_W) mid.Width = max(1, h * SMALL_W / SMALL_H); else mid.Height = max(1, w * SMALL_H / SMALL_W);
    mid.X = (w - mid.Width) / 2;
    mid.Y = (h - mid.Height) / 2;
    s->big = scaled(f, b, &all, s->big_w, s->big_h);
    s->tiny = scaled(f, b, &mid, SMALL_W, SMALL_H);
    return s->big && s->tiny;
}
// `r`, within the picture, becomes a file, goes on the clipboard and to the bar.
static void keep(RECT r) {
    int w = r.right - r.left, h = r.bottom - r.top;
    uint32_t *px = w > 0 && h > 0 ? malloc((size_t)w * (size_t)h * 4) : NULL;
    if (!px) { burn(&g_bright); return; }
    for (int y = 0; y < h; y++) memcpy(px + (size_t)y * (size_t)w, g_bright.px + (size_t)(r.top + y) * (size_t)g_bright.w + r.left, (size_t)w * 4);
    burn(&g_bright);
    IWICImagingFactory *f = NULL;
    IWICBitmap *b = NULL;
    Shot s = { .w = (uint32_t)w, .h = (uint32_t)h };
    size_t len = 0;
    uint8_t *png = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))
        && SUCCEEDED(IWICImagingFactory_CreateBitmapFromMemory(f, (UINT)w, (UINT)h, &GUID_WICPixelFormat32bppBGR, (UINT)w * 4, (UINT)w * (UINT)h * 4, (BYTE *)px, &b))
        && (png = as_png(f, (IWICBitmapSource *)b, &len))) {
        if (!write_new(png, len, NULL, s.path)) s.path[0] = 0; // It still is on the clipboard.
        to_board(png, len, px, w, h, s.path);
        (void)pictures(f, (IWICBitmapSource *)b, &s);
    }
    drop(b); drop(f);
    free(png);
    free(px);
    if (!s.big || !s.tiny) { forget(&s); return; }
    GetSystemTimeAsFileTime(&s.at);
    if (g_n == MOST) take_out(MOST - 1);
    AcquireSRWLockExclusive(&g_mu);
    memmove(&g_shots[1], &g_shots[0], g_n * sizeof(Shot));
    s.id = g_next++;
    g_shots[0] = s;
    g_n++;
    ReleaseSRWLockExclusive(&g_mu);
    news();
}

// ---- Picking an area ----

static bool g_open, g_held;
static HWND g_before;
static POINT g_from, g_at;                        // Within the picture, like all places here
static RECT g_sel, g_drawn;                       // What is picked now, and what was last painted
static RECT g_windows[WINDOWS];
static int g_window_n;
static float g_scale = 1;
static HFONT g_font;

static int px_of(float pt) { return (int)(pt * g_scale + 0.5f); }
static bool some(RECT r) { return r.right > r.left && r.bottom > r.top; }
static RECT within(RECT r) {
    RECT all = { 0, 0, g_bright.w, g_bright.h }, out;
    if (!IntersectRect(&out, &r, &all)) out = (RECT){ 0 };
    return out;
}
static RECT here(RECT r) { (void)OffsetRect(&r, -g_all.left, -g_all.top); return within(r); }
static bool frame_of(HWND h, RECT *r) { // Without the shadow
    return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, r, sizeof *r)) || GetWindowRect(h, r);
}
static BOOL CALLBACK gather(HWND h, LPARAM l) {
    (void)l;
    DWORD cloaked = 0;
    RECT r;
    if (!IsWindowVisible(h) || IsIconic(h) || h == g_me || h == bar_window() || h == GetShellWindow()) return TRUE;
    (void)DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked || (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TRANSPARENT) || !frame_of(h, &r)) return TRUE;
    r = here(r);
    if (r.right - r.left < 8 || r.bottom - r.top < 8) return TRUE;
    g_windows[g_window_n++] = r;
    return g_window_n < WINDOWS;
}
static RECT screen_at(POINT p) { // The whole of the screen `p` is on; `p` in pixels of the desktop, and so is the answer
    MONITORINFO m = { .cbSize = sizeof m };
    (void)GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &m);
    return m.rcMonitor;
}
static RECT screen_here(void) { return here(screen_at((POINT){ g_at.x + g_all.left, g_at.y + g_all.top })); }
static void pick(void) {
    if (g_held && (abs(g_at.x - g_from.x) >= SLIP || abs(g_at.y - g_from.y) >= SLIP)) {
        g_sel = within((RECT){ min(g_at.x, g_from.x), min(g_at.y, g_from.y), max(g_at.x, g_from.x) + 1, max(g_at.y, g_from.y) + 1 });
        return;
    }
    POINT p = g_held ? g_from : g_at;
    for (int i = 0; i < g_window_n; i++) if (PtInRect(&g_windows[i], p)) { g_sel = g_windows[i]; return; }
    g_sel = screen_here();
}

static void blend(int x, int y, uint32_t c, uint32_t a) { // c: 0xRRGGBB, a: 0 to 255
    if (x < 0 || y < 0 || x >= g_back.w || y >= g_back.h) return;
    uint32_t *p = &g_back.px[y * g_back.w + x], o = 0;
    for (int s = 0; s <= 16; s += 8) { uint32_t was = *p >> s & 255, to = c >> s & 255; o |= ((to * a + was * (255 - a) + 127) / 255) << s; }
    *p = o;
}
// A box with round corners. Along the arcs, a pixel gets as much colour as of it is inside, counted at 4 x 4 places.
static void box(RECT r, int radius, uint32_t c, uint32_t solid) {
    for (int y = r.top; y < r.bottom; y++) for (int x = r.left; x < r.right; x++) {
        int dx = x < r.left + radius ? r.left + radius - x : x >= r.right - radius ? x - (r.right - radius) + 1 : 0;
        int dy = y < r.top + radius ? r.top + radius - y : y >= r.bottom - radius ? y - (r.bottom - radius) + 1 : 0;
        int in = 16;
        if (dx && dy) { in = 0; for (int k = 0; k < 16; k++) { int u = dx * 8 - 7 + k % 4 * 2, v = dy * 8 - 7 + k / 4 * 2; in += u * u + v * v <= radius * radius * 64; } }
        blend(x, y, c, solid * (uint32_t)in / 16);
    }
}
static SIZE size_of(const wchar_t *t) { SIZE s = { 0 }; (void)GetTextExtentPoint32W(g_back.dc, t, (int)wcslen(t), &s); return s; }
static void plate(RECT r, const wchar_t *t) {
    box(r, (r.bottom - r.top) / 2, 0x0c0c0e, 235);
    (void)GdiFlush();
    (void)SetBkMode(g_back.dc, TRANSPARENT);
    (void)SetTextColor(g_back.dc, RGB(245, 245, 247));
    (void)DrawTextW(g_back.dc, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    (void)GdiFlush();
}
static const wchar_t k_help[] = L"Drag an area or click a window   \x00B7   Enter: whole screen   \x00B7   Esc: never mind";
static RECT help_place(void) {
    RECT s = screen_here();
    SIZE t = size_of(k_help);
    int w = t.cx + px_of(36), h = px_of(36), x = (s.left + s.right - w) / 2, y = s.bottom - px_of(96);
    return (RECT){ x, y, x + w, y + h };
}
// Beside the pointer, on the side where there is room.
static RECT glass_place(void) {
    RECT s = screen_here();
    int side = SPOTS * px_of(SPOT), high = side + px_of(8 + 28), away = px_of(22);
    int x = g_at.x + away + side > s.right ? g_at.x - away - side : g_at.x + away, y = g_at.y + away + high > s.bottom ? g_at.y - away - high : g_at.y + away;
    return (RECT){ x, y, x + side, y + high };
}
// The pixels around the pointer, each as a square, and how large the area is.
static void glass(RECT r) {
    int spot = px_of(SPOT), side = SPOTS * spot, radius = px_of(14);
    for (int y = 0; y < side; y++) for (int x = 0; x < side; x++) {
        int u = g_at.x + x / spot - SPOTS / 2, v = g_at.y + y / spot - SPOTS / 2;
        uint32_t c = u < 0 || v < 0 || u >= g_bright.w || v >= g_bright.h ? 0x0c0c0e : g_bright.px[v * g_bright.w + u] & 0xffffff;
        bool mid = x / spot == SPOTS / 2 && y / spot == SPOTS / 2, edge = x % spot == 0 || y % spot == 0 || x % spot == spot - 1 || y % spot == spot - 1;
        int dx = x < radius ? radius - x : x >= side - radius ? x - (side - radius) + 1 : 0, dy = y < radius ? radius - y : y >= side - radius ? y - (side - radius) + 1 : 0;
        int d = dx && dy ? dx * dx + dy * dy : 0;
        if (d > radius * radius) continue;
        bool rim = x < 2 || y < 2 || x >= side - 2 || y >= side - 2 || d > (radius - 2) * (radius - 2);
        blend(r.left + x, r.top + y, rim ? 0x0c0c0e : mid && edge ? 0xffffff : c, 255);
    }
    wchar_t t[40];
    if (g_held && some(g_sel)) (void)swprintf_s(t, 40, L"%ld \x00D7 %ld", g_sel.right - g_sel.left, g_sel.bottom - g_sel.top); else (void)swprintf_s(t, 40, L"%ld, %ld", g_at.x + g_all.left, g_at.y + g_all.top);
    plate((RECT){ r.left, r.bottom - px_of(28), r.right, r.bottom }, t);
}
static uint32_t accent(void) {
    static const uint32_t k[] = { 0x4a9eff, 0xff9529, 0x3ecf7a, 0xa880ff, 0xff6894, 0xd63e3a };
    uint32_t i = bar_pref(P_ACCENT);
    return k[i < ARRAYSIZE(k) ? i : 0];
}
static RECT around(RECT r, int by) { (void)InflateRect(&r, by, by); return r; }
static RECT both(RECT a, RECT b) { RECT o; (void)UnionRect(&o, &a, &b); return o; }
static void compose(RECT r) {
    r = within(r);
    if (!some(r)) return;
    (void)GdiFlush();
    for (int y = r.top; y < r.bottom; y++) {
        size_t row = (size_t)y * (size_t)g_back.w;
        memcpy(g_back.px + row + r.left, g_dim.px + row + r.left, (size_t)(r.right - r.left) * 4);
        int a = max(r.left, g_sel.left), b = min(r.right, g_sel.right);
        if (y >= g_sel.top && y < g_sel.bottom && b > a) memcpy(g_back.px + row + a, g_bright.px + row + a, (size_t)(b - a) * 4);
    }
    int line = max(2, px_of(2));                  // Around what is picked, so none of it is covered; at the edge of the screen on it.
    RECT o = within(around(g_sel, line));
    HBRUSH ink = CreateSolidBrush(RGB(accent() >> 16 & 255, accent() >> 8 & 255, accent() & 255));
    RECT edge[4] = { { o.left, o.top, o.right, o.top + line }, { o.left, o.bottom - line, o.right, o.bottom }, { o.left, o.top, o.left + line, o.bottom }, { o.right - line, o.top, o.right, o.bottom } };
    for (int i = 0; i < 4; i++) (void)FillRect(g_back.dc, &edge[i], ink);
    (void)DeleteObject(ink);
    (void)GdiFlush();
    if (!g_held) plate(help_place(), k_help);
    glass(glass_place());
}
static void repaint(void) {
    RECT now = both(around(g_sel, px_of(4)), glass_place());
    if (!g_held) now = both(now, help_place());
    RECT r = both(now, g_drawn);
    compose(r);
    g_drawn = now;
    r = within(r);
    (void)InvalidateRect(g_me, &r, FALSE);
}
static void end(void) {
    if (!g_open) return;
    g_open = g_held = false;
    if (GetCapture() == g_me) (void)ReleaseCapture();
    (void)ShowWindow(g_me, SW_HIDE);
    burn(&g_dim);
    burn(&g_back);
    if (g_font) (void)DeleteObject(g_font);
    g_font = NULL;
    if (GetForegroundWindow() == g_me && g_before && IsWindow(g_before)) (void)SetForegroundWindow(g_before);
}
static void done(RECT r) { end(); if (some(r)) keep(r); else burn(&g_bright); }
static void begin(void) {
    RECT all = { GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN), 0, 0 };
    all.right = all.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    all.bottom = all.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (!grab(all) || !paper(&g_dim, g_bright.w, g_bright.h) || !paper(&g_back, g_bright.w, g_bright.h)) { burn(&g_bright); burn(&g_dim); burn(&g_back); return; }
    for (size_t i = 0; i < (size_t)g_bright.w * (size_t)g_bright.h; i++) { uint32_t c = g_bright.px[i]; g_dim.px[i] = (c >> 1 & 0x7f7f7f) + (c >> 4 & 0x0f0f0f); } // A little over half as bright
    POINT p = { all.left, all.top };
    (void)GetCursorPos(&p);
    g_at = (POINT){ p.x - all.left, p.y - all.top };
    g_held = false;
    g_window_n = 0;
    (void)EnumWindows(gather, 0);
    g_scale = (float)GetDpiForSystem() / 96.0f;
    g_font = CreateFontW(-px_of(13), 0, 0, 0, 600, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI Variable Text");
    if (g_font) (void)SelectObject(g_back.dc, g_font);
    pick();
    g_drawn = (RECT){ 0 };
    compose((RECT){ 0, 0, g_back.w, g_back.h });
    repaint();
    g_open = true;
    g_before = GetForegroundWindow();
    (void)SetWindowPos(g_me, HWND_TOPMOST, all.left, all.top, g_bright.w, g_bright.h, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOCOPYBITS);
    (void)UpdateWindow(g_me);
    // Windows lets whoever sent the last input choose what is in front. It is for Esc and Enter only.
    INPUT nothing = { .type = INPUT_MOUSE };
    (void)SendInput(1, &nothing, sizeof nothing);
    (void)SetForegroundWindow(g_me);
    (void)SetFocus(g_me);
}
static void take(uint32_t what) {
    if (g_open) { if (what == SHOT_SCREEN || what == SHOT_AREA) done(screen_here()); return; } // Print Screen once more
    if (what == SHOT_SOON) { (void)SetTimer(g_me, T_LATE, 420, NULL); return; }
    if (what == SHOT_AREA) { begin(); return; }
    POINT p = { 0 };
    (void)GetCursorPos(&p);
    RECT r = screen_at(p), w;
    HWND front = what == SHOT_WINDOW ? GetForegroundWindow() : NULL;
    if (front && front != bar_window() && front != GetShellWindow() && !IsIconic(front) && frame_of(front, &w)) { RECT v; if (IntersectRect(&v, &w, &(RECT){ GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN), GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) })) r = v; }
    if (grab(r)) keep((RECT){ 0, 0, g_bright.w, g_bright.h }); else burn(&g_bright);
}

// ---- With one that was taken ----

static Shot *with_id(uint32_t id) {
    for (uint32_t i = 0; i < g_n; i++) if (g_shots[i].id == id) return &g_shots[i];
    return id && g_look.id == id ? &g_look : NULL;
}
static void copy_again(const Shot *s) {
    IWICImagingFactory *f = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *all = NULL;
    UINT w = 0, h = 0;
    uint32_t *px = NULL;
    size_t len = 0;
    uint8_t *png = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))
        && SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(f, s->path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d))
        && SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &frame)) && (all = converted(f, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppBGRA))
        && SUCCEEDED(IWICBitmapSource_GetSize(all, &w, &h)) && w && h && w <= 30000 && h <= 30000 && (px = malloc((size_t)w * h * 4))
        && SUCCEEDED(IWICBitmapSource_CopyPixels(all, NULL, w * 4, w * h * 4, (BYTE *)px)) && (png = as_png(f, all, &len))) to_board(png, len, px, (int)w, (int)h, g_loose && s == &g_look ? L"" : s->path);
    free(png); free(px);
    drop(all); drop(frame); drop(d); drop(f);
}
static bool opened(const wchar_t *how, const wchar_t *what, const wchar_t *with) { return (INT_PTR)ShellExecuteW(NULL, how, what, with, NULL, SW_SHOWNORMAL) > 32; }
// A picture that was only looked at stays: it gets a file beside the screenshots.
static bool save_look(void) {
    wchar_t to[MAX_PATH + 80], dir[MAX_PATH + 40];
    const wchar_t *name = wcsrchr(g_look.path, L'\\');
    if (!name || !folder(dir) || swprintf_s(to, ARRAYSIZE(to), L"%s%s", dir, name) <= 0 || !CopyFileW(g_look.path, to, TRUE)) return false;
    AcquireSRWLockExclusive(&g_mu);
    (void)wcscpy_s(g_look.path, ARRAYSIZE(g_look.path), to);
    g_loose = false;
    ReleaseSRWLockExclusive(&g_mu);
    news();
    return true;
}
static void act(uint32_t id, uint32_t what) {
    Shot *s = with_id(id);
    if (!s) return;
    if (s == &g_look && g_loose && (what == SHOT_SAVE || what == SHOT_EDIT) && !save_look()) return;
    if (what == SHOT_SAVE) return;
    if (what != SHOT_FORGET && g_test) {
        char t[700];
        int n = sprintf_s(t, sizeof t, "%u %ls", what, wcsrchr(s->path, L'\\') ? wcsrchr(s->path, L'\\') + 1 : L"");
        (void)bar_noted("shot", (const uint8_t *)t, n > 0 ? (size_t)n : 0);
        if (what != SHOT_DELETE) return;
    } else if (what == SHOT_COPY) copy_again(s);
    else if (what == SHOT_OPEN) (void)opened(L"open", s->path, NULL);
    else if (what == SHOT_EDIT) {
        wchar_t with[MAX_PATH + 90];
        if (!opened(L"edit", s->path, NULL) && swprintf_s(with, ARRAYSIZE(with), L"\"%s\"", s->path) > 0) (void)opened(NULL, L"mspaint.exe", with);
    } else if (what == SHOT_FOLDER) {
        PIDLIST_ABSOLUTE p = ILCreateFromPathW(s->path);
        if (p) { (void)SHOpenFolderAndSelectItems(p, 0, NULL, 0); ILFree(p); }
    } else if (what == SHOT_DELETE && s->path[0]) {
        wchar_t from[MAX_PATH + 82] = { 0 };      // Two zeros at the end
        (void)wcscpy_s(from, MAX_PATH + 80, s->path);
        SHFILEOPSTRUCTW o = { .wFunc = FO_DELETE, .pFrom = from, .fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI };
        if (SHFileOperationW(&o) != 0 && PathFileExistsW(s->path)) return; // To the recycle bin, or it stays.
    }
    if (what == SHOT_FORGET || what == SHOT_DELETE) {
        if (s == &g_look) { AcquireSRWLockExclusive(&g_mu); forget(&g_look); g_look_id = 0; ReleaseSRWLockExclusive(&g_mu); } else take_out((uint32_t)(s - g_shots));
        news();
    }
}
// The files of a list, as a program gets them from Explorer. One that is gone is left out.
static IDataObject *data_of(const wchar_t *files) {
    UINT n = 0, most = 0;
    for (const wchar_t *p = files; p && *p; p += wcslen(p) + 1) most++;
    PIDLIST_ABSOLUTE *ids = most ? calloc(most, sizeof *ids) : NULL;
    IShellItemArray *all = NULL;
    IDataObject *data = NULL;
    if (!ids) return NULL;
    for (const wchar_t *p = files; *p; p += wcslen(p) + 1) if ((ids[n] = ILCreateFromPathW(p))) n++;
    if (n && SUCCEEDED(SHCreateShellItemArrayFromIDLists(n, (PCIDLIST_ABSOLUTE *)ids, &all)) && FAILED(IShellItemArray_BindToHandler(all, NULL, &k_data, &IID_IDataObject, (void **)&data))) data = NULL;
    drop(all);
    for (UINT i = 0; i < n; i++) ILFree(ids[i]);
    free(ids);
    return data;
}
// Until the button is up, the pointer has the file. It has to be this thread that waits for that and not the bar's, which
// would stand still meanwhile; for as long, both share what they know of the mouse.
static void drag(const wchar_t *files, DWORD ui) {
    bool left = GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) < 0 || g_test;
    if (files && files[0] && left) {
        IDataObject *data = data_of(files);
        DWORD did = 0;
        if (data) {
            char t[32];
            bool joined = AttachThreadInput(GetCurrentThreadId(), ui, TRUE) != 0;
            // Only ever a copy: the file stays where it is.
            HRESULT hr = SHDoDragDrop(NULL, data, NULL, DROPEFFECT_COPY, &did);
            if (joined) (void)AttachThreadInput(GetCurrentThreadId(), ui, FALSE);
            int n = sprintf_s(t, sizeof t, "drag %08lx %lu", (unsigned long)hr, (unsigned long)did);
            if (g_test && n > 0) (void)bar_noted("shot", (const uint8_t *)t, (size_t)n);
        }
        drop(data);
    }
    (void)InterlockedExchange(&g_dragging, 0);
    // The bar has seen the button go down but not up.
    if (bar_window()) (void)PostMessageW(bar_window(), WM_LBUTTONUP, 0, MAKELPARAM(-1, -1));
    bar_changed();
}
static void drag_shot(uint32_t id, DWORD ui) {
    const Shot *s = with_id(id);
    wchar_t files[MAX_PATH + 82] = { 0 };         // Two zeros at the end
    if (s) (void)wcscpy_s(files, MAX_PATH + 80, s->path);
    drag(files, ui);
}
// A picture from the clipboard becomes what the card shows.
static bool look_at(const BarLook *l) {
    if (l->files) for (uint32_t i = 0; i < g_n; i++) if (wcscmp(g_shots[i].path, l->files) == 0) { g_look_id = g_shots[i].id; return true; }
    if (g_look.id && g_look_clip == l->clip && PathFileExistsW(g_look.path)) { g_look_id = g_look.id; return true; }
    IWICImagingFactory *f = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *all = NULL;
    Shot s = { .at = l->at };
    UINT w = 0, h = 0;
    bool ok = l->files ? wcscpy_s(s.path, ARRAYSIZE(s.path), l->files) == 0 : l->png && write_new(l->png, l->len, L"Picture", s.path);
    ok = ok && SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))
        && SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(f, s.path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &d))
        && SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &frame)) && (all = converted(f, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppRGBA))
        && SUCCEEDED(IWICBitmapSource_GetSize(all, &w, &h)) && w && h && w <= 30000 && h <= 30000;
    s.w = w;
    s.h = h;
    ok = ok && pictures(f, all, &s);
    drop(all); drop(frame); drop(d); drop(f);
    if (!ok) { forget(&s); return false; }
    s.id = g_next++;
    AcquireSRWLockExclusive(&g_mu);
    forget(&g_look);
    g_look = s;
    g_look_id = s.id;
    g_look_clip = l->clip;
    g_loose = l->files == NULL;
    ReleaseSRWLockExclusive(&g_mu);
    return true;
}
static void look(BarLook *l) {
    if (!l->ui) { if (look_at(l)) { g_looks++; news(); } }
    else {
        wchar_t path[MAX_PATH + 82] = { 0 };
        // The same picture dragged twice is one file.
        if (l->png && g_look.id && g_look_clip == l->clip && PathFileExistsW(g_look.path)) (void)wcscpy_s(path, MAX_PATH + 80, g_look.path);
        else if (l->png && !write_new(l->png, l->len, L"Picture", path)) path[0] = 0;
        drag(l->files ? l->files : path, l->ui);
    }
    free(l->files); free(l->png); free(l);
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    PAINTSTRUCT ps;
    switch (m) {
    case WM_SHOT: take((uint32_t)w); return 0;
    case WM_DO: act((uint32_t)w, (uint32_t)l); return 0;
    case WM_DRAG_OUT: drag_shot((uint32_t)w, (DWORD)l); return 0;
    case WM_LOOK: look((BarLook *)l); return 0;
    case WM_TIMER: (void)KillTimer(h, w); if (w == T_LATE && !g_open) begin(); return 0;
    case WM_MOUSEMOVE:
        if (!g_open || (g_at.x == GET_X_LPARAM(l) && g_at.y == GET_Y_LPARAM(l))) return 0;
        g_at = (POINT){ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        pick();
        repaint();
        return 0;
    case WM_LBUTTONDOWN:
        if (!g_open) return 0;
        g_from = g_at = (POINT){ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        g_held = true;
        (void)SetCapture(h);
        pick();
        repaint();
        return 0;
    case WM_LBUTTONUP:
        if (!g_open || !g_held) return 0;
        g_at = (POINT){ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        pick();
        done(g_sel);
        return 0;
    case WM_RBUTTONUP:                            // First lets go of what is being drawn, then of it all.
        if (!g_open) return 0;
        if (g_held) { g_held = false; (void)ReleaseCapture(); pick(); repaint(); } else done((RECT){ 0 });
        return 0;
    case WM_KEYDOWN: {
        if (!g_open) return 0;
        POINT by = { (w == VK_RIGHT) - (w == VK_LEFT), (w == VK_DOWN) - (w == VK_UP) }, p;
        if (w == VK_ESCAPE) done((RECT){ 0 });
        else if (w == VK_RETURN) done(screen_here());
        else if ((by.x || by.y) && GetCursorPos(&p)) (void)SetCursorPos(p.x + by.x, p.y + by.y); // To the pixel
        return 0;
    }
    case WM_SETCURSOR: (void)SetCursor(LoadCursorW(NULL, IDC_CROSS)); return TRUE;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: if (g_back.dc) (void)BitBlt((HDC)w, 0, 0, g_back.w, g_back.h, g_back.dc, 0, 0, SRCCOPY); return 0;
    case WM_PAINT:
        (void)BeginPaint(h, &ps);
        if (g_back.dc) (void)BitBlt(ps.hdc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top, g_back.dc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        (void)EndPaint(h, &ps);
        return 0;
    case WM_DISPLAYCHANGE: if (g_open) done((RECT){ 0 }); return 0;
    case WM_CLOSE: return 0;
    default: return DefWindowProcW(h, m, w, l);
    }
}
static DWORD WINAPI run(void *arg) {
    (void)arg;
    (void)OleInitialize(NULL);                    // More than COM: for dragging
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaShots" };
    (void)RegisterClassW(&wc);
    g_test = GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0) != 0;
    HWND me = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"AortaShots", L"Screenshot", WS_POPUP, 0, 0, 10, 10, NULL, NULL, wc.hInstance, NULL);
    if (!me) return 1;
    BOOL still = TRUE;
    (void)DwmSetWindowAttribute(me, DWMWA_TRANSITIONS_FORCEDISABLED, &still, sizeof still);
    empty_loose();
    g_me = me;
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}
void bar_shots_start(void) {
    HANDLE t = CreateThread(NULL, 512 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (t) (void)CloseHandle(t);
}
bool bar_shots_ready(void) { return g_me != NULL; }

// ---- For the keys and the Blood side ----

void bar_shot(uint32_t what) { if (g_me) (void)PostMessageW(g_me, WM_SHOT, what, 0); }
uint32_t bar_shot_rev(void) { return (uint32_t)g_rev; }
static BarShot told(const Shot *s) {
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    ULARGE_INTEGER a = { .LowPart = t.dwLowDateTime, .HighPart = t.dwHighDateTime }, b = { .LowPart = s->at.dwLowDateTime, .HighPart = s->at.dwHighDateTime };
    return (BarShot){ .id = s->id, .w = s->w, .h = s->h, .big_w = s->big_w, .big_h = s->big_h, .saved = !s->path[0] ? 0 : s == &g_look && g_loose ? 2 : 1, .dots = (float)GetDpiForSystem() / 96.0f, .minutes = a.QuadPart > b.QuadPart ? (uint32_t)((a.QuadPart - b.QuadPart) / 600000000ull) : 0 };
}
uint32_t bar_shot_at(uint64_t i, BarShot *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_n;
    if (ok) *out = told(&g_shots[i]);
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
// Counts what the card was asked to show. out: the last one, id 0 when it is gone.
uint32_t bar_shot_look(BarShot *out) {
    AcquireSRWLockShared(&g_mu);
    const Shot *s = with_id(g_look_id);
    *out = s ? told(s) : (BarShot){ 0 };
    uint32_t n = g_looks;
    ReleaseSRWLockShared(&g_mu);
    return n;
}
size_t bar_shot_pixels(uint32_t id, uint32_t big, uint8_t *out, size_t cap) {
    size_t n = 0;
    AcquireSRWLockShared(&g_mu);
    const Shot *s = with_id(id);
    if (s) {
        n = big ? (size_t)s->big_w * s->big_h * 4 : SMALL_W * SMALL_H * 4;
        if (n <= cap) memcpy(out, big ? s->big : s->tiny, n); else n = 0;
    }
    ReleaseSRWLockShared(&g_mu);
    return n;
}
void bar_shot_do(uint32_t id, uint32_t what) { if (g_me) (void)PostMessageW(g_me, WM_DO, id, (LPARAM)what); }
bool bar_drag_begin(void) { return g_me && !InterlockedExchange(&g_dragging, 1); }
void bar_look(BarLook *l) {
    if (g_me && PostMessageW(g_me, WM_LOOK, 0, (LPARAM)l)) return;
    if (l->ui) (void)InterlockedExchange(&g_dragging, 0);
    free(l->files); free(l->png); free(l);
}
void bar_shot_drag(uint32_t id) {
    if (!bar_drag_begin()) return;
    if (!PostMessageW(g_me, WM_DRAG_OUT, id, (LPARAM)GetCurrentThreadId())) (void)InterlockedExchange(&g_dragging, 0);
}
uint32_t bar_shot_dragging(void) { return (uint32_t)g_dragging; }
