// What the colours of the bar follow: whether Windows is light or dark, and the colour of the wallpaper. A thread sleeps until
// Windows changes one of them. The parts that are drawn in C ask here for what the Blood side has made of it.
#include "bar_win.h"
#include <shlobj.h>
#include <wincodec.h>
#include <stdio.h>
#include <math.h>

enum { SIDE = 64, HUES = 24, GLASS_W = 32, GLASS_H = 18 };
// In Blood's drawing code (pkg/ui/win/cpu_raster.h): what shines through the glass.
extern void blood_ui_glass(const uint32_t *rgb, int sw, int sh, int bottom, int lift);
// light: Windows' own taskbar is light. wall: the wallpaper's colour, 0xRRGGBB, once `seen`.
typedef struct BarHue { uint32_t light, wall, seen; } BarHue;

static const wchar_t k_theme[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", k_desk[] = L"Control Panel\\Desktop";
static SRWLOCK g_mu = SRWLOCK_INIT;
static BarHue g_now;
static volatile LONG g_rev = 1, g_want;
static HANDLE g_wake;
static float g_soft[GLASS_H][GLASS_W][3];        // The wallpaper, as through frosted glass: red, green, blue, 0 to 255
static volatile LONG g_light, g_accent = 0x4a9eff, g_base = 0x0c0c0e;

static bool test_has(const wchar_t *name, wchar_t *out, DWORD cap) { return bar_testing() && GetEnvironmentVariableW(name, out, cap); }

static uint32_t windows_light(void) {
    DWORD light = 0, n = sizeof light;
    if (bar_testing()) { wchar_t t[8]; return test_has(L"AORTA_LIGHT", t, 8) && t[0] == L'1'; }
    (void)RegGetValueW(HKEY_CURRENT_USER, k_theme, L"SystemUsesLightTheme", RRF_RT_REG_DWORD, NULL, &light, &n);
    return light != 0;
}

// ---- The wallpaper ----

// The colour there is most of, the strong ones counting more. An average of all of them would be mud: the mean of a blue sky
// and an orange sun is neither.
static uint32_t main_colour(const uint8_t *px, int n) {
    double sum[HUES][3] = { 0 }, much[HUES] = { 0 }, grey[3] = { 0 };
    for (int i = 0; i < n; i++, px += 4) {
        int r = px[0], g = px[1], b = px[2], hi = max(r, max(g, b)), span = hi - min(r, min(g, b));
        grey[0] += r; grey[1] += g; grey[2] += b;
        if (span < 12) continue;
        double h = hi == r ? (double)(g - b) / span : hi == g ? 2 + (double)(b - r) / span : 4 + (double)(r - g) / span, w = (double)span * (double)span / hi;
        int at = (int)((h < 0 ? h + 6 : h) * HUES / 6) % HUES;
        sum[at][0] += r * w; sum[at][1] += g * w; sum[at][2] += b * w;
        much[at] += w;
    }
    int best = 0;
    double most = 0, all = 0, c[3] = { 0 };
    for (int i = 0; i < HUES; i++) {
        double w = much[i] + much[(i + 1) % HUES] + much[(i + HUES - 1) % HUES];
        if (w > most) { most = w; best = i; }
    }
    // A picture without colour stays grey, also with a speck of red in it.
    if (n <= 0 || most / n < 1.5) return n > 0 ? (uint32_t)(grey[0] / n) << 16 | (uint32_t)(grey[1] / n) << 8 | (uint32_t)(grey[2] / n) : 0;
    for (int i = -1; i <= 1; i++) { int at = (best + i + HUES) % HUES; all += much[at]; for (int k = 0; k < 3; k++) c[k] += sum[at][k]; }
    return (uint32_t)(c[0] / all) << 16 | (uint32_t)(c[1] / all) << 8 | (uint32_t)(c[2] / all);
}
static void soften(const uint8_t *px, float out[GLASS_H][GLASS_W][3]) {
    for (int y = 0; y < GLASS_H; y++) for (int x = 0; x < GLASS_W; x++) {
        float cx = ((float)x + 0.5f) * SIDE / GLASS_W, cy = ((float)y + 0.5f) * SIDE / GLASS_H, sum[3] = { 0 }, all = 0;
        for (int v = 0; v < SIDE; v++) for (int u = 0; u < SIDE; u++) {
            float dx = ((float)u + 0.5f - cx) / 5.0f, dy = ((float)v + 0.5f - cy) / 9.0f, d = dx * dx + dy * dy; // As far up as across: the picture is squeezed
            if (d > 6.0f) continue;
            float w = expf(-d);
            for (int k = 0; k < 3; k++) sum[k] += w * (float)px[(v * SIDE + u) * 4 + k];
            all += w;
        }
        for (int k = 0; k < 3; k++) out[y][x][k] = sum[k] / all;
    }
}
static void plain(uint32_t c, float out[GLASS_H][GLASS_W][3]) { for (int i = 0; i < GLASS_H * GLASS_W; i++) for (int k = 0; k < 3; k++) out[i / GLASS_W][i % GLASS_W][k] = (float)(c >> (16 - 8 * k) & 255); }
static bool colour_of(const wchar_t *path, uint32_t *out, float soft[GLASS_H][GLASS_W][3]) {
    IWICImagingFactory *f = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *s = NULL;
    IWICFormatConverter *c = NULL;
    uint8_t *px = malloc(SIDE * SIDE * 4);
    bool ok = px && SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))
        && SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(f, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d))
        && SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &frame))
        && SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(f, &s)) && SUCCEEDED(IWICBitmapScaler_Initialize(s, (IWICBitmapSource *)frame, SIDE, SIDE, WICBitmapInterpolationModeFant))
        && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &c)) && SUCCEEDED(IWICFormatConverter_Initialize(c, (IWICBitmapSource *)s, &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))
        && SUCCEEDED(IWICFormatConverter_CopyPixels(c, NULL, SIDE * 4, SIDE * SIDE * 4, px));
    if (ok) { *out = main_colour(px, SIDE * SIDE); soften(px, soft); }
    bar_drop(c); bar_drop(s); bar_drop(frame); bar_drop(d); bar_drop(f);
    free(px);
    return ok;
}
static bool wallpaper(uint32_t *out, float soft[GLASS_H][GLASS_W][3]) {
    wchar_t path[MAX_PATH + 80] = { 0 }, copy[MAX_PATH + 80];
    if (bar_testing()) return test_has(L"AORTA_WALL", path, ARRAYSIZE(path)) && colour_of(path, out, soft);
    DWORD n = sizeof path;
    (void)RegGetValueW(HKEY_CURRENT_USER, k_desk, L"WallPaper", RRF_RT_REG_SZ, NULL, path, &n);
    if (path[0]) {
        // Windows' own copy is as large as the screen, and there even when the picture has been deleted.
        n = GetEnvironmentVariableW(L"APPDATA", copy, MAX_PATH);
        if (n && n < MAX_PATH && !wcscat_s(copy, ARRAYSIZE(copy), L"\\Microsoft\\Windows\\Themes\\TranscodedWallpaper") && colour_of(copy, out, soft)) return true;
        return colour_of(path, out, soft);
    }
    unsigned r = 0, g = 0, b = 0;                 // No picture: the plain colour
    n = sizeof path;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Colors", L"Background", RRF_RT_REG_SZ, NULL, path, &n) || swscanf_s(path, L"%u %u %u", &r, &g, &b) != 3) return false;
    *out = (r & 255) << 16 | (g & 255) << 8 | (b & 255);
    plain(*out, soft);
    return true;
}

// ---- The thread ----

// What it was last time, so that the bar has its colour from the first moment on.
static void remember(uint32_t rgb) {
    wchar_t path[MAX_PATH + 40];
    char t[16];
    int n = sprintf_s(t, sizeof t, "%06x\r\n", rgb);
    if (n > 0 && bar_data_path(L"wallpaper.txt", path, true)) bar_write(path, t, (size_t)n);
}
static bool remembered(uint32_t *rgb) {
    wchar_t path[MAX_PATH + 40];
    char t[16] = { 0 };
    DWORD n = 0;
    HANDLE f = bar_data_path(L"wallpaper.txt", path, false) ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = ReadFile(f, t, sizeof t - 1, &n, NULL) && n >= 6 && sscanf_s(t, "%6x", rgb) == 1;
    (void)CloseHandle(f);
    return ok;
}
static void set(const uint32_t *light, const uint32_t *wall, const void *soft) {
    AcquireSRWLockExclusive(&g_mu);
    BarHue was = g_now;
    if (light) g_now.light = *light;
    if (wall) { g_now.wall = *wall; g_now.seen = 1; }
    bool other = memcmp(&was, &g_now, sizeof was) != 0 || (soft && memcmp(soft, g_soft, sizeof g_soft) != 0);
    if (soft) memcpy(g_soft, soft, sizeof g_soft);
    ReleaseSRWLockExclusive(&g_mu);
    if (other) { (void)InterlockedIncrement(&g_rev); bar_changed(); }
}
static DWORD WINAPI run(void *arg) {
    (void)arg;
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    (void)CoInitializeEx(NULL, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
    HKEY key[2] = { 0 };
    HANDLE wait[3] = { g_wake, CreateEventW(NULL, FALSE, TRUE, NULL), CreateEventW(NULL, FALSE, TRUE, NULL) };
    (void)RegOpenKeyExW(HKEY_CURRENT_USER, k_theme, 0, KEY_NOTIFY, &key[0]);
    (void)RegOpenKeyExW(HKEY_CURRENT_USER, k_desk, 0, KEY_NOTIFY, &key[1]);
    bool looked = false;
    for (;;) {
        DWORD w = WaitForMultipleObjects(3, wait, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 + 1) {
            if (key[0]) (void)RegNotifyChangeKeyValue(key[0], FALSE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, wait[1], TRUE);
            uint32_t light = windows_light();
            set(&light, NULL, NULL);
        } else if (w == WAIT_OBJECT_0 + 2) {
            if (key[1]) (void)RegNotifyChangeKeyValue(key[1], FALSE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, wait[2], TRUE);
            if (looked) Sleep(700);               // Its copy is written a moment later.
            looked = false;
        } else if (w != WAIT_OBJECT_0) return 0;
        if (g_want && !looked) {
            static float soft[GLASS_H][GLASS_W][3];
            uint32_t rgb = 0;
            looked = true;
            if (wallpaper(&rgb, soft)) {
                AcquireSRWLockShared(&g_mu);
                bool other = !g_now.seen || g_now.wall != rgb;
                ReleaseSRWLockShared(&g_mu);
                if (other) remember(rgb);
                set(NULL, &rgb, soft);
            }
        }
    }
}

// ---- For the Blood side ----

static void start(void) {
    static bool started;
    if (started) return;
    started = true;
    uint32_t rgb;
    g_now.light = windows_light();
    plain(0x3a3a48, g_soft);
    if (remembered(&rgb)) { g_now.wall = rgb; g_now.seen = 1; plain(rgb, g_soft); }
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wake) (void)bar_spawn(run, NULL, 256);
}
// Words have to be read on it: what is too bright for white ones is made darker, and the other way round.
static void clear_glass(uint32_t out[GLASS_H * GLASS_W]) {
    bool light = g_light != 0;
    AcquireSRWLockShared(&g_mu);
    for (int i = 0; i < GLASS_H * GLASS_W; i++) {
        const float *c = g_soft[i / GLASS_W][i % GLASS_W];
        float y = c[0] * 0.3f + c[1] * 0.59f + c[2] * 0.11f, to = light ? max(y, 150.0f) : min(y, 135.0f);
        out[i] = 0;
        for (int k = 0; k < 3; k++) { float v = to + (c[k] - y) * 1.35f; out[i] = out[i] << 8 | (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
    }
    ReleaseSRWLockShared(&g_mu);
}
static void show_glass(void) {
    uint32_t out[GLASS_H * GLASS_W];
    clear_glass(out);
    blood_ui_glass(out, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), (int)bar_bottom(), bar_lift());
}
uint32_t bar_hue_rev(void) { return (uint32_t)g_rev; }
void bar_hue(BarHue *o) {
    start();
    AcquireSRWLockShared(&g_mu);
    *o = g_now;
    ReleaseSRWLockShared(&g_mu);
    show_glass();
}
void bar_hue_want(uint32_t on) {
    start();
    if ((uint32_t)InterlockedExchange(&g_want, (LONG)on) != on && on && g_wake) (void)SetEvent(g_wake);
}
void bar_hue_tell(uint32_t light, uint32_t accent, uint32_t base) {
    (void)InterlockedExchange(&g_base, (LONG)base);
    (void)InterlockedExchange(&g_light, (LONG)light);
    (void)InterlockedExchange(&g_accent, (LONG)accent);
    show_glass();
    bar_menus_hue();
}

// ---- For what is drawn in C ----

bool bar_is_light(void) { return g_light != 0; }
uint32_t bar_accent(void) { return (uint32_t)g_accent; }
uint32_t bar_base(void) { return (uint32_t)g_base; }
// As the panels: the tint of `glass_tint` in look.blood over the soft wallpaper, a little thicker. 5: SHADE_GLASS.
void bar_ground(BarSheet *s, int x0, int y0) {
    uint32_t at[GLASS_H * GLASS_W];
    const int sw = max(GetSystemMetrics(SM_CXSCREEN), 1), sh = max(GetSystemMetrics(SM_CYSCREEN), 1), n = s->w * s->h;
    if (bar_pref(P_SHADE) != 5) { for (int i = 0; i < n; i++) s->px[i] = bar_base(); return; }
    clear_glass(at);
    static const uint8_t dots[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    const bool light = g_light != 0;
    const float tint[3] = { light ? 247.0f : 22.0f, light ? 247.0f : 22.0f, light ? 252.0f : 30.0f }, thick = 0.8f;
    for (int y = 0; y < s->h; y++) {
        float fy = max(0.0f, min(((float)(y + y0) + 0.5f) * GLASS_H / (float)sh - 0.5f, GLASS_H - 1.001f)), v = fy - (float)(int)fy;
        float line[GLASS_W][3];
        for (int i = 0; i < GLASS_W; i++) for (int k = 0; k < 3; k++) {
            const uint32_t *p = &at[(int)fy * GLASS_W + i];
            float over = (float)(p[0] >> (16 - 8 * k) & 255), under = (float)(p[GLASS_W] >> (16 - 8 * k) & 255);
            line[i][k] = tint[k] * thick + (over + (under - over) * v) * (1.0f - thick);
        }
        for (int x = 0; x < s->w; x++) {
            float fx = max(0.0f, min(((float)(x + x0) + 0.5f) * GLASS_W / (float)sw - 0.5f, GLASS_W - 1.001f)), u = fx - (float)(int)fx, grain = ((float)dots[y & 3][x & 3] + 0.5f) / 16.0f;
            const float *l = line[(int)fx], *r = line[(int)fx + 1];
            uint32_t o = 0;
            for (int k = 0; k < 3; k++) o = o << 8 | (uint32_t)min(l[k] + (r[k] - l[k]) * u + grain, 255.0f);
            s->px[y * s->w + x] = o;
        }
    }
}
