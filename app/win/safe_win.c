// The window of the passwords, which the panel can be opened as. It belongs to the bar's own program, so that what is unlocked
// never has to be handed to another one, but it has a button, a name and a picture of its own among the apps.
#include "bar_win.h"
#include <stdio.h>

extern uint64_t blood_ui_win_hwnd(uint64_t host);

static HWND g_safe;                               // Only the thread of the bar writes it.
static volatile LONG g_asked;

// Straight RGBA: a lock on a rounded square. To be freed.
uint8_t *bar_safe_icon(uint32_t side) {
    enum { FINE = 4 };
    int n = (int)side, w = n * FINE;
    BITMAPINFO bi = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -w, .biPlanes = 1, .biBitCount = 32 } };
    uint8_t *px = side && side <= 256 ? calloc((size_t)side * side, 4) : NULL, *dot = NULL;
    HDC dc = px ? CreateCompatibleDC(NULL) : NULL;
    HBITMAP b = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&dot, NULL, 0) : NULL;
    if (!b) { if (dc) (void)DeleteDC(dc); free(px); return NULL; }
    HGDIOBJ old = SelectObject(dc, b);
    float k = (float)w / 100.0f, r = 24.0f * k;
#define AT(x) ((int)((x) * k + 0.5f))
    // White on black says how much of the lock is there: first its bow, then the box, then the hole in it.
    HPEN line = CreatePen(PS_SOLID, AT(7.5f), RGB(255, 255, 255));
    HGDIOBJ pen = SelectObject(dc, line), brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    (void)RoundRect(dc, AT(36), AT(24), AT(64), AT(70), AT(28), AT(28));
    (void)SelectObject(dc, GetStockObject(NULL_PEN));
    (void)SelectObject(dc, GetStockObject(WHITE_BRUSH));
    (void)RoundRect(dc, AT(26), AT(45), AT(75), AT(78), AT(12), AT(12));
    (void)SelectObject(dc, GetStockObject(BLACK_BRUSH));
    (void)Ellipse(dc, AT(45), AT(56), AT(56), AT(67));
    (void)GdiFlush();
#undef AT
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
        int in = 0, lit = 0;
        for (int v = 0; v < FINE; v++) for (int u = 0; u < FINE; u++) {
            int fx = x * FINE + u, fy = y * FINE + v;
            float dx = max(max(r - (float)fx, (float)fx - ((float)w - 1 - r)), 0.0f), dy = max(max(r - (float)fy, (float)fy - ((float)w - 1 - r)), 0.0f);
            if (dx * dx + dy * dy <= r * r) { in++; lit += dot[(fy * w + fx) * 4] > 127; }
        }
        uint8_t *p = px + (y * n + x) * 4;
        int down = y * 100 / n, all = in ? in : 1;
        const int back[3] = { 250 - down * 40 / 100, 78 - down * 47 / 100, 86 - down * 44 / 100 }; // The colours of our own icon
        for (int c = 0; c < 3; c++) p[c] = (uint8_t)((back[c] * (all - lit) + 255 * lit) / all);
        p[3] = (uint8_t)(in * 255 / (FINE * FINE));
    }
    (void)SelectObject(dc, pen);
    (void)SelectObject(dc, brush);
    (void)SelectObject(dc, old);
    (void)DeleteObject(line);
    (void)DeleteObject(b);
    (void)DeleteDC(dc);
    return px;
}
static HICON icon(int side) {
    uint8_t *px = bar_safe_icon((uint32_t)side), *mask = calloc((size_t)((side + 15) / 16 * 2) * (size_t)side, 1);
    HICON h = NULL;
    if (px && mask) {
        for (int i = 0; i < side * side; i++) { uint8_t t = px[i * 4]; px[i * 4] = px[i * 4 + 2]; px[i * 4 + 2] = t; }
        ICONINFO i = { .fIcon = TRUE, .hbmMask = CreateBitmap(side, side, 1, 1, mask), .hbmColor = CreateBitmap(side, side, 1, 32, px) };
        h = CreateIconIndirect(&i);
        (void)DeleteObject(i.hbmMask);
        (void)DeleteObject(i.hbmColor);
    }
    free(px);
    free(mask);
    return h;
}

HWND bar_safe_window(void) { return g_safe; }
// It is about to open: painted by the processor, because the graphics card's driver alone would take 100 MB. Open already, it comes
// to the front.
void bar_safe_open(void) {
    if (g_safe && IsWindow(g_safe)) bar_show_window(g_safe);
    else (void)SetEnvironmentVariableW(L"BLOOD_UI_PAINT_ON_CPU", L"1");
}
// Its window, each turn; 0 while there is none.
void bar_safe_host(uint64_t host) {
    static HICON big, small;
    HWND to = host ? (HWND)(uintptr_t)blood_ui_win_hwnd(host) : NULL;
    if (to == g_safe) return;
    g_safe = to;
    if (!to) return;
    (void)SetEnvironmentVariableW(L"BLOOD_UI_PAINT_ON_CPU", NULL); // Not for what is started from here
    if (!big) { big = icon(GetSystemMetrics(SM_CXICON)); small = icon(GetSystemMetrics(SM_CXSMICON)); }
    (void)SendMessageW(to, WM_SETICON, ICON_BIG, (LPARAM)big);
    (void)SendMessageW(to, WM_SETICON, ICON_SMALL, (LPARAM)small);
    bar_show_window(to);
}
// Left and top of the whole, width and height of what is inside, in points. 0: it fills the screen or is put away, and only what is
// inside is told.
uint32_t bar_safe_place(float *out) {
    RECT r, in;
    if (!g_safe || IsIconic(g_safe) || !GetWindowRect(g_safe, &r) || !GetClientRect(g_safe, &in)) return 0;
    float k = 96.0f / (float)GetDpiForWindow(g_safe);
    out[2] = (float)in.right * k; out[3] = (float)in.bottom * k;
    if (IsZoomed(g_safe)) return 0;
    out[0] = (float)r.left * k; out[1] = (float)r.top * k;
    return 1;
}
// Somebody clicked its pin while it wasn't open.
void bar_safe_ask(void) { (void)InterlockedExchange(&g_asked, 1); bar_changed(); }
uint32_t bar_safe_asked(void) { return InterlockedExchange(&g_asked, 0) != 0; }
