// What the colours of the bar follow: whether Windows is light or dark, and the colour of the wallpaper. A thread sleeps until
// Windows changes one of them. The parts that are drawn in C ask here for what the Blood side has made of it.
#include "bar_win.h"
#include <shlobj.h>
#include <wincodec.h>
#include <stdio.h>

enum { SIDE = 64, HUES = 24 };
// light: Windows' own taskbar is light. wall: the wallpaper's colour, 0xRRGGBB, once `seen`.
typedef struct BarHue { uint32_t light, wall, seen; } BarHue;

static const wchar_t k_theme[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", k_desk[] = L"Control Panel\\Desktop";
static SRWLOCK g_mu = SRWLOCK_INIT;
static BarHue g_now;
static volatile LONG g_rev = 1, g_want;
static HANDLE g_wake;
static volatile LONG g_light, g_accent = 0x4a9eff, g_base = 0x0c0c0e;

static void drop(void *p) { if (p) (void)IUnknown_Release((IUnknown *)p); }
static bool test_has(const wchar_t *name, wchar_t *out, DWORD cap) { return GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0) && GetEnvironmentVariableW(name, out, cap); }

static uint32_t windows_light(void) {
    DWORD light = 0, n = sizeof light;
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) { wchar_t t[8]; return test_has(L"AORTA_LIGHT", t, 8) && t[0] == L'1'; }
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
static bool colour_of(const wchar_t *path, uint32_t *out) {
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
    if (ok) *out = main_colour(px, SIDE * SIDE);
    drop(c); drop(s); drop(frame); drop(d); drop(f);
    free(px);
    return ok;
}
static bool wallpaper(uint32_t *out) {
    wchar_t path[MAX_PATH + 80] = { 0 }, copy[MAX_PATH + 80];
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) return test_has(L"AORTA_WALL", path, ARRAYSIZE(path)) && colour_of(path, out);
    DWORD n = sizeof path;
    (void)RegGetValueW(HKEY_CURRENT_USER, k_desk, L"WallPaper", RRF_RT_REG_SZ, NULL, path, &n);
    if (path[0]) {
        // Windows' own copy is as large as the screen, and there even when the picture has been deleted.
        n = GetEnvironmentVariableW(L"APPDATA", copy, MAX_PATH);
        if (n && n < MAX_PATH && !wcscat_s(copy, ARRAYSIZE(copy), L"\\Microsoft\\Windows\\Themes\\TranscodedWallpaper") && colour_of(copy, out)) return true;
        return colour_of(path, out);
    }
    unsigned r = 0, g = 0, b = 0;                 // No picture: the plain colour
    n = sizeof path;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Colors", L"Background", RRF_RT_REG_SZ, NULL, path, &n) || swscanf_s(path, L"%u %u %u", &r, &g, &b) != 3) return false;
    *out = (r & 255) << 16 | (g & 255) << 8 | (b & 255);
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
static void set(const uint32_t *light, const uint32_t *wall) {
    AcquireSRWLockExclusive(&g_mu);
    BarHue was = g_now;
    if (light) g_now.light = *light;
    if (wall) { g_now.wall = *wall; g_now.seen = 1; }
    bool other = memcmp(&was, &g_now, sizeof was) != 0;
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
            set(&light, NULL);
        } else if (w == WAIT_OBJECT_0 + 2) {
            if (key[1]) (void)RegNotifyChangeKeyValue(key[1], FALSE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, wait[2], TRUE);
            if (looked) Sleep(700);               // Its copy is written a moment later.
            looked = false;
        } else if (w != WAIT_OBJECT_0) return 0;
        if (g_want && !looked) {
            uint32_t rgb = 0;
            looked = true;
            if (wallpaper(&rgb)) {
                AcquireSRWLockShared(&g_mu);
                bool other = !g_now.seen || g_now.wall != rgb;
                ReleaseSRWLockShared(&g_mu);
                if (other) { remember(rgb); set(NULL, &rgb); }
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
    if (remembered(&rgb)) { g_now.wall = rgb; g_now.seen = 1; }
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE t = g_wake ? CreateThread(NULL, 256 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (t) (void)CloseHandle(t);
}
uint32_t bar_hue_rev(void) { return (uint32_t)g_rev; }
void bar_hue(BarHue *o) {
    start();
    AcquireSRWLockShared(&g_mu);
    *o = g_now;
    ReleaseSRWLockShared(&g_mu);
}
void bar_hue_want(uint32_t on) {
    start();
    if ((uint32_t)InterlockedExchange(&g_want, (LONG)on) != on && on && g_wake) (void)SetEvent(g_wake);
}
void bar_hue_tell(uint32_t light, uint32_t accent, uint32_t base) {
    (void)InterlockedExchange(&g_light, (LONG)light);
    (void)InterlockedExchange(&g_accent, (LONG)accent);
    (void)InterlockedExchange(&g_base, (LONG)base);
}

// ---- For what is drawn in C ----

bool bar_is_light(void) { return g_light != 0; }
uint32_t bar_accent(void) { return (uint32_t)g_accent; }
uint32_t bar_base(void) { return (uint32_t)g_base; }
