// What the windows we paint by hand are made of, Alt+Tab and the previews: a sheet of pixels, round boxes, icons, words, and
// the live pictures Windows puts on top.
#include "bar_win.h"
#include <dwmapi.h>

// ---- The sheet ----

void bar_sheet_off(BarSheet *s) {
    if (s->dc) { (void)SelectObject(s->dc, s->old); (void)DeleteObject(s->bitmap); (void)DeleteDC(s->dc); }
    *s = (BarSheet){ 0 };
}
bool bar_sheet(BarSheet *s, int w, int h) {
    if (s->dc && w == s->w && h == s->h) return true;
    bar_sheet_off(s);
    BITMAPINFO b = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32 } };
    s->dc = CreateCompatibleDC(NULL);
    s->bitmap = s->dc ? CreateDIBSection(s->dc, &b, DIB_RGB_COLORS, (void **)&s->px, NULL, 0) : NULL;
    if (!s->bitmap) { if (s->dc) (void)DeleteDC(s->dc); *s = (BarSheet){ 0 }; return false; }
    s->old = SelectObject(s->dc, s->bitmap);
    (void)SetBkMode(s->dc, TRANSPARENT);
    s->w = w;
    s->h = h;
    return true;
}
void bar_sheet_to(const BarSheet *s, HDC to) { if (s->dc) (void)BitBlt(to, 0, 0, s->w, s->h, s->dc, 0, 0, SRCCOPY); }
void bar_sheet_paint(const BarSheet *s, HWND h) {
    PAINTSTRUCT ps;
    (void)BeginPaint(h, &ps);
    bar_sheet_to(s, ps.hdc);
    (void)EndPaint(h, &ps);
}

// ---- On it ----

// As in look.blood: `tone` of 34 and of 62, and `pen`. The first byte of `card`, `on` and `over` is how much of them there is: what is beneath shows.
static uint32_t toward(uint32_t from, uint32_t to, uint32_t part) { // part: of 255
    uint32_t o = 0;
    for (int k = 0; k <= 16; k += 8) o |= ((from >> k & 255) * (255 - part) + (to >> k & 255) * part + 127) / 255 << k;
    return o;
}
BarInk bar_ink(void) {
    uint32_t g = bar_base();
    return bar_is_light() ? (BarInk){ .ground = g, .card = 0x80FFFFFF, .on = 0x12141428, .over = 0x24141428, .strong = 0x16161B, .plain = 0x2C2C33, .faint = 0x5C5C66, .rim = toward(g, 0x141432, 34) }
                          : (BarInk){ .ground = g, .card = 0x0CFFFFFF, .on = 0x1AFFFFFF, .over = 0x30FFFFFF, .strong = 0xF8F8FA, .plain = 0xDCDCE0, .faint = 0xA4A4AE, .rim = toward(g, 0xFFFFFF, 30) };
}
static void blend(BarSheet *s, int x, int y, uint32_t c, uint32_t a) { // c: 0xRRGGBB, a: 0 to 255
    if (x < 0 || y < 0 || x >= s->w || y >= s->h || a == 0) return;
    uint32_t *p = &s->px[y * s->w + x], o = 0;
    if (a >= 255) { *p = c; return; }
    for (int k = 0; k <= 16; k += 8) { uint32_t was = *p >> k & 255, to = c >> k & 255; o |= (was + ((to * a + was * (255 - a) + 127) / 255 - was)) << k; }
    *p = o;
}
// Along the arcs, a pixel gets as much colour as of it is inside, counted at 4 x 4 places.
void bar_box(BarSheet *s, RECT r, int radius, uint32_t c) {
    const uint32_t much = c >> 24 ? c >> 24 : 255;
    c &= 0xFFFFFF;
    if (radius * 2 > r.bottom - r.top) radius = (r.bottom - r.top) / 2;
    for (int y = r.top; y < r.bottom; y++) for (int x = r.left; x < r.right; x++) {
        int dx = x < r.left + radius ? r.left + radius - x : x >= r.right - radius ? x - (r.right - radius) + 1 : 0;
        int dy = y < r.top + radius ? r.top + radius - y : y >= r.bottom - radius ? y - (r.bottom - radius) + 1 : 0;
        blend(s, x, y, c, bar_corner(dx, dy, radius) * much / 16);
    }
}
// Only the line around one, `line` thick.
void bar_ring(BarSheet *s, RECT r, int radius, int line, uint32_t c) {
    const RECT in = { r.left + line, r.top + line, r.right - line, r.bottom - line };
    for (int y = r.top; y < r.bottom; y++) for (int x = r.left; x < r.right; x++) {
        if (y >= r.top + radius && y < r.bottom - radius && x == in.left) x = in.right;
        uint32_t part[2] = { 0 };
        for (int k = 0; k < 2; k++) {
            const RECT q = k ? in : r;
            const int round = k ? radius - line : radius;
            if (x < q.left || x >= q.right || y < q.top || y >= q.bottom) continue;
            int dx = x < q.left + round ? q.left + round - x : x >= q.right - round ? x - (q.right - round) + 1 : 0;
            int dy = y < q.top + round ? q.top + round - y : y >= q.bottom - round ? y - (q.bottom - round) + 1 : 0;
            part[k] = bar_corner(dx, dy, round);
        }
        blend(s, x, y, c, (part[0] - min(part[0], part[1])) * 255 / 16);
    }
}
// What closes something: red with a white cross while the pointer is on it, as on a window.
void bar_cross(BarSheet *s, HFONT signs, RECT r, int radius, bool hot, uint32_t ink) {
    if (hot) bar_box(s, r, radius, 0xC42B1C);
    bar_words(s, signs, L"\xE8BB", r, hot ? 0xFFFFFF : ink, DT_CENTER);
}
void bar_draw_icon(BarSheet *s, const uint8_t *from, uint32_t side, int x, int y, int to) {
    if (!from || !side) return;
    for (int v = 0; v < to; v++) for (int u = 0; u < to; u++) {
        uint32_t sum[4] = { 0 };
        for (int k = 0; k < 16; k++) {            // The average of what is under it
            uint32_t sx = (uint32_t)((u * 8 + k % 4 * 2 + 1) * (int)side / (to * 8)), sy = (uint32_t)((v * 8 + k / 4 * 2 + 1) * (int)side / (to * 8));
            const uint8_t *p = from + (sy * side + sx) * 4;
            for (int q = 0; q < 3; q++) sum[q] += (uint32_t)p[q] * p[3];
            sum[3] += p[3];
        }
        if (sum[3]) blend(s, x + u, y + v, (sum[0] / sum[3]) << 16 | (sum[1] / sum[3]) << 8 | sum[2] / sum[3], sum[3] / 16);
    }
}
HFONT bar_font(int high, int weight, bool signs) {
    return CreateFontW(-high, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, signs ? L"Segoe Fluent Icons" : L"Segoe UI Variable Text");
}
void bar_words(BarSheet *s, HFONT f, const wchar_t *t, RECT r, uint32_t c, UINT how) {
    (void)SelectObject(s->dc, f);
    (void)SetTextColor(s->dc, RGB(c >> 16, c >> 8 & 255, c & 255));
    (void)DrawTextW(s->dc, t, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | how);
    (void)GdiFlush();
}

// ---- The windows shown ----

// Round corners, and a rim like that of the panels. `fresh`: just made.
void bar_edge(HWND h, bool fresh) {
    DWORD rounded = 2, c = bar_ink().rim, rim = RGB(c >> 16, c >> 8 & 255, c & 255);
    if (fresh) (void)DwmSetWindowAttribute(h, 33, &rounded, sizeof rounded); // DWMWA_WINDOW_CORNER_PREFERENCE
    else (void)DwmSetWindowAttribute(h, 34, &rim, sizeof rim);               // DWMWA_BORDER_COLOR
}
// The title without the app's name at its end; that name if there is nothing else.
void bar_title(const char *title, const char *app, wchar_t *out, int cap) {
    char shown[480];
    size_t n = (size_t)aorta_switch_title((const uint8_t *)title, strlen(title), (const uint8_t *)app, strlen(app), (uint8_t *)shown, sizeof shown - 1);
    shown[n] = 0;
    if (n) (void)MultiByteToWideChar(CP_UTF8, 0, shown, -1, out, cap);
    out[cap - 1] = 0;
}
// The live picture of `of` on `me`, all over `r`. False: Windows has none, as of one that has been small all along, where there
// is only a stub of a title bar.
bool bar_picture(HWND me, HWND of, HANDLE *pic, RECT r) {
    SIZE s = { 0 };
    float c[4] = { 0 };
    if (!*pic && FAILED(DwmRegisterThumbnail(me, of, pic))) *pic = NULL;
    if (!*pic || FAILED(DwmQueryThumbnailSourceSize(*pic, &s)) || s.cx <= 0 || s.cy <= 0 || (IsIconic(of) && s.cy < 80)) return false;
    aorta_window_part((float)s.cx, (float)s.cy, (float)(r.right - r.left), (float)(r.bottom - r.top), c, 4);
    DWM_THUMBNAIL_PROPERTIES p = { .dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY, .rcDestination = r, .rcSource = { (int)c[0], (int)c[1], (int)(c[0] + c[2]), (int)(c[1] + c[3]) }, .fVisible = TRUE, .opacity = 255 };
    return SUCCEEDED(DwmUpdateThumbnailProperties(*pic, &p));
}
