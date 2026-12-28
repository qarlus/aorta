// Pinned and open apps for the bar, and the list of installed ones that Start searches. One thread that sleeps
// until Windows says a window came, went, moved to the front or asks for attention.
// The rules for which windows count and whose they are come from Smooth (GPL-3.0): crates/platform/src/wins.rs,
// crates/platform/src/apps.rs and crates/core/src/tasks.rs.
#include "bar_win.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propvarutil.h>
#include <appmodel.h>
#include <shlwapi.h>
#include <math.h>
#include <stdio.h>

enum { MAX_TASKS = 48, MAX_WINS = 24, MAX_KNOWN = 256, MAX_FOUND = 8, KEY = 320, NAME = 96, SETTLE_MS = 40 };
enum { DO_PIN = WM_APP + 1, DO_LIST, DO_ICONS, DO_DROP, DO_MOVE };

static const PROPERTYKEY k_target = { { 0xb9b4b3fc, 0x2b51, 0x4a42, { 0xb5, 0xd8, 0x32, 0x41, 0x46, 0xaf, 0xcf, 0x25 } }, 2 };
static const PROPERTYKEY k_args = { { 0x436f2667, 0x14e2, 0x4feb, { 0xb3, 0x0a, 0x14, 0x6c, 0x53, 0xb5, 0xb6, 0x74 } }, 100 };
static const PROPERTYKEY k_app_id = { { 0x9f4c2855, 0x9f79, 0x4b39, { 0xa8, 0xd0, 0xe1, 0xd4, 0x2d, 0xe1, 0xd5, 0xf3 } }, 5 };
static const GUID k_store = { 0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };
static const GUID k_item2 = { 0x7e9fb0d3, 0x919f, 0x4307, { 0xab, 0x2e, 0x9b, 0x18, 0x60, 0x31, 0x0c, 0x93 } };
static const GUID k_items = { 0x70629033, 0xe363, 0x4a28, { 0xa5, 0x67, 0x0d, 0xb7, 0x80, 0x06, 0xe6, 0xd7 } };
static const GUID k_factory = { 0xbcc18b79, 0xba16, 0x442f, { 0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b } };
static const GUID k_extract = { 0x000214fa, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID k_ui_object = { 0x3981e225, 0xf559, 0x11d3, { 0x8e, 0x3a, 0x00, 0xc0, 0x4f, 0x68, 0x37, 0xd5 } };
static const GUID k_apps_folder = { 0x1e87508d, 0x89c2, 0x42f0, { 0x8a, 0x7e, 0x64, 0x5a, 0x0f, 0x50, 0xca, 0x58 } };
static const GUID k_enum_items = { 0x94f60519, 0x2850, 0x4924, { 0xaa, 0x5a, 0xd1, 0x5e, 0x84, 0x86, 0x80, 0x39 } };

// In C the SDK's IExtractIconW lacks the three methods of IUnknown, so calls through it land on the wrong ones.
typedef struct Extract { const struct ExtractVtbl *v; } Extract;
struct ExtractVtbl {
    void *unknown[3];
    HRESULT (STDMETHODCALLTYPE *where)(Extract *, UINT flags, PWSTR file, UINT cap, int *index, UINT *out);
    HRESULT (STDMETHODCALLTYPE *extract)(Extract *, PCWSTR file, UINT index, HICON *large, HICON *tiny, UINT sizes);
};

typedef struct Task {
    BarTask  pub;                                 // id 0: free
    wchar_t  key[KEY], program[MAX_PATH];         // An app id under shell:AppsFolder or a path; the program behind it
    HWND     win[MAX_WINS];                       // Front to back
    uint8_t *px;
} Task;
typedef struct Owner { HWND h; wchar_t id[KEY], exe[MAX_PATH]; } Owner;
typedef struct App { bool page; wchar_t *id, *program, *low; char name[NAME]; uint8_t *px; bool looked; } App;

static SRWLOCK g_mu = SRWLOCK_INIT;
static Task g_tasks[MAX_TASKS];
static uint32_t g_count, g_next_id = 1;
static volatile LONG g_rev, g_found_rev;
static HWND g_me, g_front;                        // g_front: the last window in front that has a button
static DWORD g_thread;
static uint32_t g_icon = 26, g_row_icon = 26;     // Pixels
static Owner g_known[MAX_KNOWN];
static uint32_t g_known_n;
static App *g_apps;
static uint32_t g_app_n;
static ULONGLONG g_listed;
static uint32_t g_found[MAX_FOUND], g_found_n;    // What Start shows now

uint32_t bar_task_rev(void) { return (uint32_t)g_rev; }
uint32_t bar_found_rev(void) { return (uint32_t)g_found_rev; }

static void drop(void *p) { if (p) (void)IUnknown_Release((IUnknown *)p); }
static bool same(const wchar_t *a, const wchar_t *b) { return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL; }
static void utf8(const wchar_t *s, char *out, int cap) {
    // Cut whole characters, never half of one.
    int n = (int)wcslen(s);
    while (n > 0 && WideCharToMultiByte(CP_UTF8, 0, s, n, NULL, 0, NULL, NULL) >= cap) n--;
    if (n > 0 && s[n - 1] >= 0xD800 && s[n - 1] < 0xDC00) n--;
    int m = n > 0 ? WideCharToMultiByte(CP_UTF8, 0, s, n, out, cap - 1, NULL, NULL) : 0;
    out[m > 0 ? m : 0] = 0;
}

// ---- Pictures ----

// Straight RGBA of any size, made `side` square: margins trimmed, then every pixel the average of what it covers.
static uint8_t *fit(const uint8_t *px, int w, int h, int side) {
    int x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (px[(y * w + x) * 4 + 3] > 12) {
        if (x < x0) x0 = x;
        if (y < y0) y0 = y;
        if (x >= x1) x1 = x + 1;
        if (y >= y1) y1 = y + 1;
    }
    if (x1 <= x0) return NULL;
    int s = max(x1 - x0, y1 - y0);
    if (s * 100 >= max(w, h) * 92) { x0 = y0 = 0; x1 = w; y1 = h; s = max(w, h); }
    double ox = (x0 + x1 - s) / 2.0, oy = (y0 + y1 - s) / 2.0, k = (double)s / side;
    uint8_t *out = calloc((size_t)side * (size_t)side, 4);
    if (!out) return NULL;
    for (int y = 0; y < side; y++) for (int x = 0; x < side; x++) {
        // At least one source pixel wide, so a small icon is enlarged softly.
        double ww = max(k, 1.0), cx = ox + (x + 0.5) * k, cy = oy + (y + 0.5) * k, sum[4] = { 0 }, all = 0;
        double ax = cx - ww / 2, bx = cx + ww / 2, ay = cy - ww / 2, by = cy + ww / 2;
        for (int v = (int)floor(ay); v < by; v++) for (int u = (int)floor(ax); u < bx; u++) {
            double cover = (min(bx, u + 1.0) - max(ax, (double)u)) * (min(by, v + 1.0) - max(ay, (double)v));
            if (cover <= 0) continue;
            all += cover;
            if (u < 0 || v < 0 || u >= w || v >= h) continue;
            const uint8_t *p = px + (v * w + u) * 4;
            double a = p[3] * cover;
            for (int q = 0; q < 3; q++) sum[q] += p[q] * a;
            sum[3] += a;
        }
        uint8_t *o = out + (y * side + x) * 4;
        if (sum[3] > 0) for (int q = 0; q < 3; q++) o[q] = (uint8_t)min(255.0, sum[q] / sum[3] + 0.5);
        if (all > 0) o[3] = (uint8_t)min(255.0, sum[3] / all + 0.5);
    }
    return out;
}

static uint8_t *bits(HBITMAP b, int *w, int *h) {
    BITMAP m;
    if (!b || !GetObjectW(b, sizeof m, &m) || m.bmWidth <= 0 || m.bmHeight == 0 || m.bmWidth > 512 || abs(m.bmHeight) > 512) return NULL;
    *w = m.bmWidth;
    *h = abs(m.bmHeight);
    BITMAPINFO bi = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = *w, .biHeight = -*h, .biPlanes = 1, .biBitCount = 32 } };
    uint8_t *px = malloc((size_t)*w * (size_t)*h * 4u);
    HDC dc = GetDC(NULL);
    if (px && !GetDIBits(dc, b, 0, (UINT)*h, px, &bi, DIB_RGB_COLORS)) { free(px); px = NULL; }
    (void)ReleaseDC(NULL, dc);
    return px;
}

static uint8_t *from_icon(HICON icon, int side) {
    ICONINFO i;
    if (!icon || !GetIconInfo(icon, &i)) return NULL;
    int w = 0, h = 0, mw = 0, mh = 0;
    uint8_t *px = bits(i.hbmColor, &w, &h), *mask = NULL, *out = NULL;
    if (px) {
        bool alpha = false;
        for (int k = 0; k < w * h && !alpha; k++) alpha = px[k * 4 + 3] != 0;
        if (!alpha) mask = bits(i.hbmMask, &mw, &mh);
        for (int k = 0; k < w * h; k++) {
            uint8_t *p = px + k * 4, t = p[0];
            p[0] = p[2];
            p[2] = t;
            if (!alpha) p[3] = mask && mw == w && mh >= h && mask[k * 4] ? 0 : 255;
        }
        out = fit(px, w, h, side);
    }
    free(px);
    free(mask);
    if (i.hbmColor) (void)DeleteObject(i.hbmColor);
    if (i.hbmMask) (void)DeleteObject(i.hbmMask);
    return out;
}

static bool is_path(const wchar_t *key) { return wcsstr(key, L":\\") != NULL || wcsncmp(key, L"\\\\", 2) == 0; }
static IShellItem2 *item(const wchar_t *key) {
    wchar_t name[KEY + 24];
    IShellItem2 *it = NULL;
    if (swprintf_s(name, KEY + 24, is_path(key) ? L"%s" : L"shell:AppsFolder\\%s", key) <= 0) return NULL;
    (void)SHCreateItemFromParsingName(name, NULL, &k_item2, (void **)&it);
    return it;
}
static void text_of(IShellItem2 *it, const PROPERTYKEY *k, wchar_t *out, size_t cap) {
    wchar_t *s = NULL;
    out[0] = 0;
    if (it && SUCCEEDED(IShellItem2_GetString(it, k, &s)) && s) (void)wcsncpy_s(out, cap, s, _TRUNCATE);
    CoTaskMemFree(s);
}
static void name_of(IShellItem2 *it, SIGDN how, wchar_t *out, size_t cap) {
    wchar_t *s = NULL;
    out[0] = 0;
    if (it && SUCCEEDED(IShellItem2_GetDisplayName(it, how, &s)) && s) (void)wcsncpy_s(out, cap, s, _TRUNCATE);
    CoTaskMemFree(s);
}

// Straight from the file the icon is in when possible: the usual way leaves every icon it touches in a list of the
// shell's, at 256 pixels and for as long as the program lives.
static uint8_t *item_icon(const wchar_t *key, int side) {
    IShellItem2 *it = item(key);
    uint8_t *px = NULL;
    if (!it) return NULL;
    Extract *x = NULL;
    int want = side <= 32 ? 64 : side * 2;
    if (SUCCEEDED(IShellItem2_BindToHandler(it, NULL, &k_ui_object, &k_extract, (void **)&x)) && x) {
        wchar_t file[MAX_PATH] = L"";
        int index = 0;
        UINT flags = 0;
        HICON h = NULL, tiny = NULL;             // Some handlers write the small one without looking.
        if (SUCCEEDED(x->v->where(x, GIL_FORSHELL, file, MAX_PATH, &index, &flags))) {
            if (!(flags & GIL_NOTFILENAME)) (void)SHDefExtractIconW(file, index, 0, &h, NULL, (UINT)want);
            else (void)x->v->extract(x, file, (UINT)index, &h, &tiny, (UINT)MAKELONG(want, 16));
        }
        if (h) { px = from_icon(h, side); (void)DestroyIcon(h); }
        if (tiny) (void)DestroyIcon(tiny);
        drop(x);
    }
    IShellItemImageFactory *f = NULL;
    if (!px && SUCCEEDED(IShellItem2_QueryInterface(it, &k_factory, (void **)&f)) && f) {
        HBITMAP b = NULL;
        SIZE sz = { want, want };
        int w = 0, h = 0;
        if (SUCCEEDED(IShellItemImageFactory_GetImage(f, sz, SIIGBF_ICONONLY, &b)) && b) {
            uint8_t *raw = bits(b, &w, &h);
            for (int k = 0; raw && k < w * h; k++) { // Premultiplied BGRA to straight RGBA
                uint8_t *p = raw + k * 4, t = p[0];
                p[0] = p[2];
                p[2] = t;
                for (int q = 0; q < 3 && p[3]; q++) p[q] = (uint8_t)min(255, (p[q] * 255 + p[3] / 2) / p[3]);
            }
            if (raw) px = fit(raw, w, h, side);
            free(raw);
            (void)DeleteObject(b);
        }
        drop(f);
    }
    drop(it);
    return px;
}

static uint8_t *window_icon(HWND h, int side) {
    static const WPARAM kinds[] = { ICON_BIG, ICON_SMALL2, ICON_SMALL };
    for (int i = 0; i < 3; i++) {
        DWORD_PTR r = 0;
        if (SendMessageTimeoutW(h, WM_GETICON, kinds[i], 0, SMTO_ABORTIFHUNG, 200, &r) && r) {
            uint8_t *px = from_icon((HICON)r, side);
            if (px) return px;
        }
    }
    HICON c = (HICON)GetClassLongPtrW(h, GCLP_HICON);
    return from_icon(c ? c : (HICON)GetClassLongPtrW(h, GCLP_HICONSM), side);
}

// ---- Windows ----

static bool on_taskbar(HWND h) {
    if (!IsWindowVisible(h)) return false;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if ((ex & (WS_EX_TRANSPARENT | WS_EX_LAYERED)) == (WS_EX_TRANSPARENT | WS_EX_LAYERED)) return false;
    if (!(ex & WS_EX_APPWINDOW) && ((ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || GetWindow(h, GW_OWNER))) return false;
    if (GetPropW(h, L"ITaskList_Deleted")) return false;
    DWORD cloaked = 0;
    (void)DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked || GetWindowTextLengthW(h) == 0) return false;
    wchar_t c[64] = L"";
    (void)GetClassNameW(h, c, 64);
    return wcscmp(c, L"Progman") != 0 && wcscmp(c, L"WorkerW") != 0 && wcscmp(c, L"Shell_TrayWnd") != 0 && wcscmp(c, L"Shell_SecondaryTrayWnd") != 0;
}

static void learn(Owner *o) {
    DWORD pid = 0;
    wchar_t c[64] = L"";
    (void)GetWindowThreadProcessId(o->h, &pid);
    // Store apps live inside a frame that belongs to someone else.
    if (GetClassNameW(o->h, c, 64) && wcscmp(c, L"ApplicationFrameWindow") == 0) {
        HWND in = FindWindowExW(o->h, NULL, L"Windows.UI.Core.CoreWindow", NULL);
        if (in) (void)GetWindowThreadProcessId(in, &pid);
    }
    o->id[0] = o->exe[0] = 0;
    IPropertyStore *s = NULL;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(o->h, &k_store, (void **)&s)) && s) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IPropertyStore_GetValue(s, &k_app_id, &v)) && v.vt == VT_LPWSTR && v.pwszVal) (void)wcsncpy_s(o->id, KEY, v.pwszVal, _TRUNCATE);
        (void)PropVariantClear(&v);
        drop(s);
    }
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) {
        UINT32 n = KEY;
        DWORD m = MAX_PATH;
        if (!o->id[0] && GetApplicationUserModelId(p, &n, o->id) != ERROR_SUCCESS) o->id[0] = 0;
        if (!QueryFullProcessImageNameW(p, 0, o->exe, &m)) o->exe[0] = 0;
        (void)CloseHandle(p);
    }
}
static const Owner *owner_of(HWND h) {
    for (uint32_t i = 0; i < g_known_n; i++) if (g_known[i].h == h) return &g_known[i];
    if (g_known_n == MAX_KNOWN) { // Forget the ones that are gone.
        uint32_t n = 0;
        for (uint32_t i = 0; i < g_known_n; i++) if (IsWindow(g_known[i].h)) g_known[n++] = g_known[i];
        g_known_n = n < MAX_KNOWN ? n : 0;
    }
    Owner *o = &g_known[g_known_n++];
    o->h = h;
    learn(o);
    return o;
}

// ---- Whose window is it? ----

static size_t folder(const wchar_t *p) { const wchar_t *s = wcsrchr(p, L'\\'); return s ? (size_t)(s - p) + 1 : 0; }
static bool below(const wchar_t *path, const wchar_t *dir, size_t n) { return n > 0 && _wcsnicmp(path, dir, n) == 0; }

// How well app (key, program) fits a window of (id, exe): 0 not at all, otherwise less is better.
static int fits(const wchar_t *key, const wchar_t *program, const wchar_t *id, const wchar_t *exe) {
    if (id[0] && same(key, id)) return 1;
    if (!exe[0]) return 0;
    if (same(key, exe)) return 2;
    size_t en = folder(exe);
    if (same(key, L"Microsoft.Windows.Explorer") && same(exe + en, L"explorer.exe")) return 2;
    if (!program[0]) return 0;
    if (same(program, exe)) return 3;
    size_t pn = folder(program);
    // Launchers that update themselves: `Name\Update.exe` or `Name\Name.exe` starts `Name\app-1.2\Name.exe`.
    if (below(exe, program, pn) && (same(program + pn, L"update.exe") || same(program + pn, exe + en))) return 4;
    // Programs that leave their windows to a helper further down. Games are below Steam, but are not Steam.
    if (en > pn && below(exe, program, pn) && !StrStrIW(exe, L"\\steamapps\\")) {
        wchar_t own[MAX_PATH];
        (void)wcsncpy_s(own, MAX_PATH, program + pn, _TRUNCATE);
        size_t n = wcslen(own);
        if (n > 4 && same(own + n - 4, L".exe")) own[n -= 4] = 0;
        if (n > 8 && same(own + n - 8, L"launcher")) own[n -= 8] = 0;
        while (n > 0 && wcschr(L".-_ ", own[n - 1])) own[--n] = 0;
        if (n > 2 && _wcsnicmp(exe + en, own, n) == 0) return 5;
    }
    return 0;
}

static void program_name(const wchar_t *exe, char out[NAME]) {
    DWORD size = GetFileVersionInfoSizeW(exe, NULL);
    void *info = size ? malloc(size) : NULL;
    struct { WORD lang, page; } *tr = NULL;
    UINT len = 0;
    wchar_t *said = NULL, own[MAX_PATH];
    if (info && GetFileVersionInfoW(exe, 0, size, info) && VerQueryValueW(info, L"\\VarFileInfo\\Translation", (void **)&tr, &len) && len >= sizeof *tr) {
        wchar_t key[64];
        swprintf_s(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->page);
        if (!VerQueryValueW(info, key, (void **)&said, &len) || len < 2) said = NULL;
    }
    (void)wcsncpy_s(own, MAX_PATH, exe + folder(exe), _TRUNCATE);
    wchar_t *dot = wcsrchr(own, L'.');
    if (dot) *dot = 0;
    utf8(said ? said : own, out, NAME);
    free(info);
}

static void free_task(Task *t) { free(t->px); memset(t, 0, sizeof *t); }

// Fills in name, program and icon. `h`: a window of it, or NULL for a pin that isn't running.
static bool make_task(Task *t, const wchar_t *key, HWND h, const wchar_t *exe) {
    memset(t, 0, sizeof *t);
    t->pub.id = g_next_id++;
    t->pub.side = g_icon;
    (void)wcsncpy_s(t->key, KEY, key, _TRUNCATE);
    IShellItem2 *it = item(key);
    if (it) {
        wchar_t name[256], args[8];
        name_of(it, SIGDN_NORMALDISPLAY, name, 256);
        text_of(it, &k_target, t->program, MAX_PATH);
        text_of(it, &k_args, args, 8);
        // A shortcut that hands something to a common program must not claim all its windows.
        if (args[0] && StrStrIW(t->program, L"\\Windows\\")) t->program[0] = 0;
        drop(it);
        if (is_path(key)) program_name(key, t->pub.name);
        else utf8(name, t->pub.name, NAME);
        t->px = item_icon(key, (int)g_icon);
    } else if (!h) {
        return false;                             // Uninstalled
    }
    if (!t->pub.name[0] && exe && exe[0]) program_name(exe, t->pub.name);
    if (!t->px && h) t->px = window_icon(h, (int)g_icon);
    if (!t->px && exe && exe[0]) t->px = item_icon(exe, (int)g_icon);
    if (h && !it && exe && exe[0]) (void)wcsncpy_s(t->key, KEY, exe, _TRUNCATE); // Something that can be started again
    return true;
}

static BOOL CALLBACK gather(HWND h, LPARAM l) {
    HWND *all = (HWND *)l;
    size_t n = (size_t)(uintptr_t)all[0];
    if (n < 254 && on_taskbar(h)) { all[++n] = h; all[0] = (HWND)(uintptr_t)n; }
    return TRUE;
}

static void announce(void) { InterlockedIncrement(&g_rev); bar_changed(); }

static uint64_t digest(void) {
    uint64_t x = 1469598103934665603uLL;
#define MIX(v) x = (x ^ (uint64_t)(v)) * 1099511628211uLL
    for (uint32_t i = 0; i < g_count; i++) { const Task *t = &g_tasks[i]; MIX(t->pub.id); MIX(t->pub.windows); MIX(t->pub.active); MIX(t->pub.asks); MIX(t->pub.pinned); for (uint32_t k = 0; k < t->pub.windows; k++) MIX((uintptr_t)t->win[k]); }
#undef MIX
    return x;
}

// Compares what is open with what is shown. Only this thread changes the list, so reading it needs no lock.
static void scan(void) {
    static HWND all[256];
    uint64_t before = digest();
    all[0] = NULL;
    (void)EnumWindows(gather, (LPARAM)all);
    size_t n = (size_t)(uintptr_t)all[0];
    HWND front = GetAncestor(GetForegroundWindow(), GA_ROOTOWNER);
    bool known = false, desk = front == GetShellWindow();
    for (size_t i = 1; i <= n; i++) known |= all[i] == front;
    if (known || desk) g_front = known ? front : NULL; // Our own panels don't count: the app behind stays the active one.
    static uint8_t to[256];
    // Back to front, so that new apps line up in the order they were opened.
    for (size_t i = n; i >= 1; i--) {
        const Owner *o = owner_of(all[i]);
        int best = 0, at = -1;
        for (uint32_t k = 0; k < g_count; k++) {
            int f = fits(g_tasks[k].key, g_tasks[k].program, o->id, o->exe);
            if (f && (!best || f < best)) { best = f; at = (int)k; }
        }
        if (at < 0 && g_count < MAX_TASKS && (o->id[0] || o->exe[0])) {
            Task t;
            Owner own = *o;
            if (make_task(&t, own.id[0] ? own.id : own.exe, all[i], own.exe)) {
                if (!t.program[0]) (void)wcsncpy_s(t.program, MAX_PATH, own.exe, _TRUNCATE);
                // Two windows of one app may name themselves differently; the key decides.
                AcquireSRWLockExclusive(&g_mu);
                g_tasks[g_count] = t;
                at = (int)g_count++;
                ReleaseSRWLockExclusive(&g_mu);
            }
        }
        to[i] = at < 0 ? 255 : (uint8_t)at;
    }
    AcquireSRWLockExclusive(&g_mu);
    for (uint32_t k = 0; k < g_count; k++) { g_tasks[k].pub.windows = 0; g_tasks[k].pub.active = 0; }
    for (size_t i = 1; i <= n; i++) if (to[i] != 255) {
        Task *t = &g_tasks[to[i]];
        if (t->pub.windows < MAX_WINS) t->win[t->pub.windows++] = all[i];
        if (all[i] == g_front) { t->pub.active = 1; t->pub.asks = 0; }
    }
    uint32_t m = 0;
    for (uint32_t k = 0; k < g_count; k++) {
        if (!g_tasks[k].pub.windows) g_tasks[k].pub.asks = 0;
        if (!g_tasks[k].pub.windows && !g_tasks[k].pub.pinned) { free_task(&g_tasks[k]); continue; }
        if (m != k) { g_tasks[m] = g_tasks[k]; memset(&g_tasks[k], 0, sizeof(Task)); }
        m++;
    }
    g_count = m;
    ReleaseSRWLockExclusive(&g_mu);
    if (digest() != before) announce();
}

// ---- Pins: one per line, so the file can be read and changed without the bar. ----

static bool data_path(const wchar_t *file, wchar_t out[MAX_PATH + 40]) { return bar_data_path(file, out, true); }

static char *read_file(const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    DWORD size = GetFileSize(f, NULL), n = 0;
    char *t = size < 1u << 20 ? malloc((size_t)size + 1) : NULL;
    if (t && !ReadFile(f, t, size, &n, NULL)) n = 0;
    if (t) t[n] = 0;
    (void)CloseHandle(f);
    return t;
}

static void add_pin(const wchar_t *key) {
    if (!key[0] || g_count >= MAX_TASKS) return;
    for (uint32_t i = 0; i < g_count; i++) if (same(g_tasks[i].key, key)) return;
    Task t;
    if (!make_task(&t, key, NULL, is_path(key) ? key : L"")) return;
    t.pub.pinned = 1;
    AcquireSRWLockExclusive(&g_mu);
    g_tasks[g_count++] = t;
    ReleaseSRWLockExclusive(&g_mu);
}
static void add_pin8(const char *s, size_t n) {
    wchar_t w[KEY];
    int m = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, w, KEY - 1);
    if (m > 0) { w[m] = 0; add_pin(w); }
}

static void save_pins(void) {
    wchar_t path[MAX_PATH + 40];
    char *text = malloc(MAX_TASKS * KEY * 3);
    size_t n = 0;
    if (!text) return;
    for (uint32_t i = 0; i < g_count; i++) if (g_tasks[i].pub.pinned) {
        int m = WideCharToMultiByte(CP_UTF8, 0, g_tasks[i].key, -1, text + n, KEY * 3 - 2, NULL, NULL);
        if (m > 1) { n += (size_t)m - 1; text[n++] = '\r'; text[n++] = '\n'; }
    }
    if (data_path(L"pins.txt", path)) bar_write(path, text, n);
    free(text);
}

// The first run takes over what is pinned in Smooth, else on the Windows taskbar.
static bool pins_of_smooth(void) {
    wchar_t path[MAX_PATH + 40];
    DWORD m = GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
    if (m == 0 || m >= MAX_PATH) return false;
    (void)wcscat_s(path, MAX_PATH + 40, L"\\Smooth\\config.toml");
    char *t = read_file(path), *hidden = t ? strstr(t, "\nhidden_apps = [") : NULL, *hidden_end = hidden ? strchr(hidden, ']') : NULL;
    char *p = t ? strstr(t, "\npins = [") : NULL, *end = p ? strchr(p, ']') : NULL;
    uint32_t before = g_count;
    while (p && end && (p = strpbrk(p, "\"'")) != NULL && p < end) {
        char quote = *p++, *q = strchr(p, quote);
        if (!q || q > end) break;
        bool out = false;
        for (char *h = hidden; h && hidden_end && h + (q - p) < hidden_end && !out; h++) out = strncmp(h, p, (size_t)(q - p)) == 0 && h[-1] == '"';
        if (!out) add_pin8(p, (size_t)(q - p));
        p = q + 1;
    }
    free(t);
    return g_count > before;
}
static void pins_of_windows(void) {
    static const wchar_t at[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Taskband";
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, at, L"Favorites", RRF_RT_REG_BINARY, NULL, NULL, &size) != ERROR_SUCCESS || size > 1u << 20) return;
    uint8_t *b = malloc(size);
    if (b && RegGetValueW(HKEY_CURRENT_USER, at, L"Favorites", RRF_RT_REG_BINARY, NULL, b, &size) == ERROR_SUCCESS) {
        // Records of one byte, a length and a list of names for the shell. 0xFF ends them.
        for (size_t i = 0; i + 5 <= size && b[i] != 0xFF;) {
            uint32_t n;
            memcpy(&n, b + i + 1, 4);
            const uint8_t *list = b + i + 5;
            if (n > size - i - 5) break;
            size_t q = 0;
            WORD step = 1;
            while (q + 2 <= n && (memcpy(&step, list + q, 2), step >= 2)) q += step;
            IShellItem2 *it = NULL;
            if (q + 2 <= n && step == 0 && SUCCEEDED(SHCreateItemFromIDList((PCIDLIST_ABSOLUTE)(const void *)list, &k_item2, (void **)&it)) && it) {
                wchar_t key[KEY];
                text_of(it, &k_app_id, key, KEY);
                IShellItem2 *app = key[0] ? item(key) : NULL;
                if (!app) text_of(it, &k_target, key, KEY);
                drop(app);
                add_pin(key);
                drop(it);
            }
            i += 5 + (size_t)n;
        }
    }
    free(b);
}
static void load_pins(void) {
    wchar_t path[MAX_PATH + 40];
    char *t = data_path(L"pins.txt", path) ? read_file(path) : NULL;
    if (!t) {
        if (!pins_of_smooth()) pins_of_windows();
        save_pins();
        return;
    }
    for (char *p = t; *p;) {
        size_t n = strcspn(p, "\r\n");
        if (n) add_pin8(p, n);
        p += n;
        p += strspn(p, "\r\n");
    }
    free(t);
}

// ---- Installed apps ----

static wchar_t *copy(const wchar_t *s) { return _wcsdup(s ? s : L""); }
static void forget_apps(App *a, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) { free(a[i].id); free(a[i].program); free(a[i].low); free(a[i].px); }
    free(a);
}
static int by_name(const void *a, const void *b) { return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, ((const App *)a)->low, -1, ((const App *)b)->low, -1, NULL, NULL, 0) - CSTR_EQUAL; }
static bool clutter(const wchar_t *t) {
    static const wchar_t *const ends[] = { L".url", L".chm", L".txt", L".pdf", L".html", L".htm", L".rtf" };
    if (_wcsnicmp(t, L"http", 4) == 0) return true;
    size_t n = wcslen(t);
    for (int i = 0; i < 7; i++) { size_t m = wcslen(ends[i]); if (n > m && _wcsicmp(t + n - m, ends[i]) == 0) return true; }
    return false;
}
// Pages of Windows' settings: name, address, and other words somebody may look for them by.
static const wchar_t *const k_pages[][3] = {
    { L"Bluetooth settings", L"ms-settings:bluetooth", L"devices pair headphones" },
    { L"Wi-Fi settings", L"ms-settings:network-wifi", L"internet wireless network" },
    { L"Network settings", L"ms-settings:network-status", L"internet ethernet connection" },
    { L"VPN settings", L"ms-settings:network-vpn", L"" },
    { L"Mobile hotspot settings", L"ms-settings:network-mobilehotspot", L"share internet" },
    { L"Display settings", L"ms-settings:display", L"screen resolution scale monitor hdr brightness" },
    { L"Night light settings", L"ms-settings:nightlight", L"blue light warm" },
    { L"Sound settings", L"ms-settings:sound", L"audio volume speaker microphone output input" },
    { L"Volume mixer", L"ms-settings:apps-volume", L"audio app sound" },
    { L"Notifications settings", L"ms-settings:notifications", L"do not disturb focus" },
    { L"Power and sleep settings", L"ms-settings:powersleep", L"battery screen off standby" },
    { L"Storage settings", L"ms-settings:storagesense", L"disk space clean drive" },
    { L"Clipboard settings", L"ms-settings:clipboard", L"copy history" },
    { L"Installed apps", L"ms-settings:appsfeatures", L"uninstall remove program" },
    { L"Default apps", L"ms-settings:defaultapps", L"browser open with file type" },
    { L"Startup apps", L"ms-settings:startupapps", L"autostart boot login" },
    { L"Background picture settings", L"ms-settings:personalization-background", L"wallpaper desktop" },
    { L"Colours settings", L"ms-settings:colors", L"color accent dark mode light theme" },
    { L"Lock screen settings", L"ms-settings:lockscreen", L"picture" },
    { L"Themes settings", L"ms-settings:themes", L"icons cursor" },
    { L"Fonts settings", L"ms-settings:fonts", L"typeface" },
    { L"Mouse settings", L"ms-settings:mousetouchpad", L"pointer scroll speed" },
    { L"Touchpad settings", L"ms-settings:devices-touchpad", L"gestures" },
    { L"Typing settings", L"ms-settings:typing", L"keyboard autocorrect" },
    { L"Printers settings", L"ms-settings:printers", L"scanner print" },
    { L"Date and time settings", L"ms-settings:dateandtime", L"clock timezone" },
    { L"Language and region settings", L"ms-settings:regionlanguage", L"keyboard layout" },
    { L"Windows Update", L"ms-settings:windowsupdate", L"updates restart" },
    { L"Your account", L"ms-settings:yourinfo", L"user name picture" },
    { L"Sign-in options settings", L"ms-settings:signinoptions", L"password pin fingerprint hello" },
    { L"About this PC", L"ms-settings:about", L"system name specs version processor ram" },
    { L"Troubleshoot", L"ms-settings:troubleshoot", L"fix problem" },
    { L"Recovery", L"ms-settings:recovery", L"reset" },
    { L"Microphone privacy settings", L"ms-settings:privacy-microphone", L"access" },
    { L"Camera privacy settings", L"ms-settings:privacy-webcam", L"access" },
    { L"Mouse pointer size settings", L"ms-settings:easeofaccess-mousepointer", L"cursor accessibility" },
    { L"Text size settings", L"ms-settings:easeofaccess-display", L"larger font accessibility" },
    { L"Game Mode", L"ms-settings:gaming-gamemode", L"xbox" },
};
static bool is_page(const wchar_t *id) { return wcsncmp(id, L"ms-settings:", 12) == 0; }

static void list_apps(void) {
    IShellItem *dir = NULL;
    IEnumShellItems *e = NULL;
    uint32_t n = 0, cap = 0;
    App *v = NULL;
    if (SUCCEEDED(SHGetKnownFolderItem(&k_apps_folder, KF_FLAG_DEFAULT, NULL, &IID_IShellItem, (void **)&dir)) && dir
        && SUCCEEDED(IShellItem_BindToHandler(dir, NULL, &k_enum_items, &k_items, (void **)&e)) && e) {
        IShellItem *one = NULL;
        while (n < 4000 && IEnumShellItems_Next(e, 1, &one, NULL) == S_OK && one) {
            IShellItem2 *it = NULL;
            wchar_t id[KEY], name[256], target[MAX_PATH];
            if (SUCCEEDED(IShellItem_QueryInterface(one, &k_item2, (void **)&it)) && it) {
                name_of(it, SIGDN_PARENTRELATIVEPARSING, id, KEY);
                name_of(it, SIGDN_NORMALDISPLAY, name, 256);
                text_of(it, &k_target, target, MAX_PATH);
                if (id[0] && name[0] && !clutter(target) && !clutter(id)) {
                    if (n == cap) {
                        App *more = realloc(v, (cap = cap ? cap * 2 : 128) * sizeof(App));
                        if (!more) { drop(it); drop(one); break; }
                        v = more;
                    }
                    App *a = &v[n++];
                    *a = (App){ .id = copy(id), .program = copy(target), .low = copy(name) };
                    utf8(name, a->name, NAME);
                    if (a->low) (void)CharLowerW(a->low);
                }
                drop(it);
            }
            drop(one);
            one = NULL;
        }
    }
    drop(e);
    drop(dir);
    if (!v) return;
    qsort(v, n, sizeof(App), by_name);
    // After the apps, so that Start can leave them out until something is typed.
    enum { PAGES = sizeof k_pages / sizeof *k_pages };
    App *more = realloc(v, (n + PAGES) * sizeof(App));
    if (more) v = more;
    for (uint32_t i = 0; more && i < PAGES; i++) {
        wchar_t low[160];
        (void)swprintf_s(low, 160, L"%s %s", k_pages[i][0], k_pages[i][2]);
        (void)CharLowerW(low);
        v[n] = (App){ .page = true, .id = copy(k_pages[i][1]), .program = copy(L""), .low = copy(low) };
        utf8(k_pages[i][0], v[n++].name, NAME);
    }
    AcquireSRWLockExclusive(&g_mu);
    App *old = g_apps;
    uint32_t old_n = g_app_n;
    g_apps = v;
    g_app_n = n;
    g_found_n = 0;
    ReleaseSRWLockExclusive(&g_mu);
    forget_apps(old, old_n);
    g_listed = GetTickCount64();
    InterlockedIncrement(&g_found_rev);
    bar_changed();
}

// Icons only for the rows on screen.
static void find_icons(void) {
    for (;;) {
        wchar_t id[KEY] = L"";
        uint32_t at = 0;
        AcquireSRWLockExclusive(&g_mu);
        for (uint32_t i = 0; i < g_found_n && !id[0]; i++) if (g_found[i] < g_app_n && !g_apps[g_found[i]].looked) {
            at = g_found[i];
            g_apps[at].looked = true;
            (void)wcsncpy_s(id, KEY, g_apps[at].id, _TRUNCATE);
        }
        ReleaseSRWLockExclusive(&g_mu);
        if (!id[0]) return;
        uint8_t *px = item_icon(is_page(id) ? L"windows.immersivecontrolpanel_cw5n1h2txyewy!microsoft.windows.immersivecontrolpanel" : id, (int)g_row_icon);
        AcquireSRWLockExclusive(&g_mu);
        if (at < g_app_n && same(g_apps[at].id, id)) { free(g_apps[at].px); g_apps[at].px = px; px = NULL; }
        ReleaseSRWLockExclusive(&g_mu);
        free(px);
        InterlockedIncrement(&g_found_rev);
        bar_changed();
    }
}

// Pins or unpins. An open program is pinned as the installed app it belongs to, so it starts the right way.
static void toggle_pin(uint32_t id) {
    uint32_t i = 0;
    while (i < g_count && g_tasks[i].pub.id != id) i++;
    if (i == g_count) return;
    Task *t = &g_tasks[i];
    if (!t->pub.pinned && is_path(t->key)) {
        if (!g_apps) list_apps();
        int best = 0;
        uint32_t pick = 0;
        for (uint32_t k = 0; k < g_app_n; k++) {
            int f = fits(g_apps[k].id, g_apps[k].program, L"", t->key);
            if (f && (!best || f < best)) { best = f; pick = k; }
        }
        if (best) {
            AcquireSRWLockExclusive(&g_mu);
            if (g_apps[pick].program[0]) (void)wcsncpy_s(t->program, MAX_PATH, g_apps[pick].program, _TRUNCATE);
            (void)wcsncpy_s(t->key, KEY, g_apps[pick].id, _TRUNCATE);
            ReleaseSRWLockExclusive(&g_mu);
        }
    }
    AcquireSRWLockExclusive(&g_mu);
    t->pub.pinned = !t->pub.pinned;
    // Pins stand together at the front.
    Task moved = *t;
    uint32_t pins = 0;
    for (uint32_t k = 0; k < g_count; k++) if (k != i && g_tasks[k].pub.pinned) pins++;
    memmove(t, t + 1, (g_count - i - 1) * sizeof(Task));
    memmove(&g_tasks[pins + 1], &g_tasks[pins], (g_count - 1 - pins) * sizeof(Task));
    g_tasks[pins] = moved;
    ReleaseSRWLockExclusive(&g_mu);
    save_pins();
    scan();
    announce();
}

// Puts an app at place `to` in the row. Pins stay in front of what is only open.
static void move_task(uint32_t id, uint32_t to) {
    uint32_t i = 0, pins = 0;
    while (i < g_count && g_tasks[i].pub.id != id) i++;
    if (i == g_count) return;
    for (uint32_t k = 0; k < g_count; k++) pins += g_tasks[k].pub.pinned;
    bool pin = g_tasks[i].pub.pinned;
    uint32_t low = pin ? 0 : pins, high = pin ? pins - 1 : g_count - 1;
    to = to < low ? low : to > high ? high : to;
    if (to != i) {
        AcquireSRWLockExclusive(&g_mu);
        Task moved = g_tasks[i];
        if (to > i) memmove(&g_tasks[i], &g_tasks[i + 1], (to - i) * sizeof(Task));
        else memmove(&g_tasks[to + 1], &g_tasks[to], (i - to) * sizeof(Task));
        g_tasks[to] = moved;
        ReleaseSRWLockExclusive(&g_mu);
        if (pin) save_pins();
    }
    announce();
}

// ---- The thread ----

static UINT g_shell_message;

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_TIMER) { (void)KillTimer(h, 1); scan(); return 0; }
    if (m == g_shell_message && m != 0) {
        if (w == HSHELL_FLASH) {
            AcquireSRWLockExclusive(&g_mu);
            for (uint32_t i = 0; i < g_count; i++) for (uint32_t k = 0; k < g_tasks[i].pub.windows; k++) if (g_tasks[i].win[k] == (HWND)l && !g_tasks[i].pub.active) g_tasks[i].pub.asks = 1;
            ReleaseSRWLockExclusive(&g_mu);
            announce();
        } else if (w == HSHELL_WINDOWCREATED || w == HSHELL_WINDOWDESTROYED || (w & 0x7fff) == HSHELL_WINDOWACTIVATED || w == HSHELL_WINDOWREPLACED) {
            (void)SetTimer(h, 1, SETTLE_MS, NULL);
        }
        return 0;
    }
    switch (m) {
    case DO_PIN: toggle_pin((uint32_t)w); return 0;
    case DO_MOVE: move_task((uint32_t)w, (uint32_t)l); return 0;
    case DO_LIST: if (!g_apps || GetTickCount64() - g_listed > 30000) list_apps(); return 0;
    case DO_ICONS: find_icons(); return 0;
    case DO_DROP: { // Start has closed: what it needed goes.
        AcquireSRWLockExclusive(&g_mu);
        App *old = g_apps;
        uint32_t n = g_app_n;
        g_apps = NULL;
        g_app_n = g_found_n = 0;
        ReleaseSRWLockExclusive(&g_mu);
        forget_apps(old, n);
        CoFreeUnusedLibrariesEx(0, 0);
        // Reading 200 apps leaves Windows' heaps full of holes; this hands the empty pages back.
        HEAP_OPTIMIZE_RESOURCES_INFORMATION all = { HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0 };
        (void)HeapSetInformation(NULL, HeapOptimizeResources, &all, sizeof all);
        return 0;
    }
    default: return DefWindowProcW(h, m, w, l);
    }
}
// Windows on another virtual desktop, and Store apps in the background, are cloaked rather than hidden.
static void CALLBACK cloaked(HWINEVENTHOOK hook, DWORD ev, HWND h, LONG obj, LONG kid, DWORD tid, DWORD ms) {
    (void)hook; (void)ev; (void)kid; (void)tid; (void)ms;
    if (h && obj == OBJID_WINDOW) (void)SetTimer(g_me, 1, SETTLE_MS, NULL);
}

static DWORD WINAPI run(void *arg) {
    (void)arg;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HINSTANCE me = GetModuleHandleW(NULL);
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = me, .lpszClassName = L"AortaApps" };
    (void)RegisterClassW(&wc);
    UINT dpi = GetDpiForSystem();
    g_icon = g_row_icon = (uint32_t)MulDiv(26, (int)(dpi ? dpi : 96), 96);
    if (g_icon > 64) g_icon = g_row_icon = 64;
    load_pins();
    g_me = CreateWindowExW(WS_EX_TOOLWINDOW, L"AortaApps", NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, me, NULL);
    if (!g_me) return 1;
    g_shell_message = RegisterWindowMessageW(L"SHELLHOOK");
    (void)RegisterShellHookWindow(g_me);
    (void)SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, NULL, cloaked, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    scan();
    announce();
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}
void bar_apps_start(void) {
    HANDLE t = CreateThread(NULL, 512 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_thread);
    if (t) (void)CloseHandle(t);
}

// ---- For the Blood side ----

uint32_t bar_task_at(uint64_t i, BarTask *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_count;
    if (ok) *out = g_tasks[i].pub;
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
static const Task *by_id(uint32_t id) {
    for (uint32_t i = 0; i < g_count; i++) if (g_tasks[i].pub.id == id) return &g_tasks[i];
    return NULL;
}
size_t bar_task_pixels(uint32_t id, uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    const Task *t = by_id(id);
    size_t n = t && t->px ? (size_t)t->pub.side * t->pub.side * 4u : 0;
    if (n > cap) n = 0;
    if (n) memcpy(out, t->px, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
static HWND window_at(uint32_t id, uint64_t i, uint32_t *count) {
    AcquireSRWLockShared(&g_mu);
    const Task *t = by_id(id);
    HWND h = t && i < t->pub.windows ? t->win[i] : NULL;
    if (count) *count = t ? t->pub.windows : 0;
    ReleaseSRWLockShared(&g_mu);
    return h;
}
size_t bar_task_title(uint32_t id, uint64_t i, uint8_t *out, size_t cap) {
    wchar_t t[160] = L"";
    HWND h = window_at(id, i, NULL);
    if (!h || cap < 512) return 0;
    (void)GetWindowTextW(h, t, 160);
    utf8(t, (char *)out, 512);
    return strlen((const char *)out);
}

// The name and icon of an app by its id, for its notifications. From a thread with COM.
void bar_name_of(const wchar_t *id, char *out, int cap) {
    wchar_t name[256];
    IShellItem2 *it = item(id);
    name_of(it, SIGDN_NORMALDISPLAY, name, 256);
    drop(it);
    utf8(name, out, cap);
}
uint8_t *bar_icon_of(const wchar_t *id, uint32_t *side) { *side = g_row_icon; return item_icon(id, (int)g_row_icon); }

typedef struct { bool link; wchar_t key[1024]; } Start;
static DWORD WINAPI launch(void *arg) {
    Start *s = arg;
    wchar_t what[1024 + 24];
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (swprintf_s(what, 1024 + 24, s->link || is_path(s->key) ? L"%s" : L"shell:AppsFolder\\%s", s->key) > 0) (void)ShellExecuteW(NULL, NULL, what, NULL, NULL, SW_SHOWNORMAL);
    CoUninitialize();
    free(s);
    return 0;
}
// Opens a link, or starts an app by its id or path.
void bar_open(const wchar_t *key, bool link) {
    Start *s = malloc(sizeof *s);
    if (!s) return;
    s->link = link;
    (void)wcsncpy_s(s->key, 1024, key, _TRUNCATE);
    (void)AllowSetForegroundWindow(ASFW_ANY);
    HANDLE h = CreateThread(NULL, 512 * 1024, launch, s, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h); else free(s);
}

HWND bar_task_window(uint32_t id, uint64_t i, uint32_t *count) { return window_at(id, i, count); }

static void show(HWND h) {
    // Windows refuses this for programs that run as administrator, but lets us switch to them.
    if (IsIconic(h) && !ShowWindowAsync(h, SW_RESTORE)) SwitchToThisWindow(h, TRUE);
    HWND top = GetLastActivePopup(h);             // Its open dialog, if there is one
    INPUT nothing = { .type = INPUT_MOUSE };      // Windows lets whoever sent the last input choose what is in front.
    if (SendInput(1, &nothing, sizeof nothing) == 1) (void)SetForegroundWindow(top);
    else SwitchToThisWindow(top, TRUE);
}

void bar_show_window(HWND h) { show(h); }

// what: 0 click, 1 start another, 2 pin or unpin, 3 close all its windows, 4 show window `i`, 5 close window `i`, 6 move to place `i`
void bar_task_do(uint32_t id, uint32_t what, uint64_t i) {
    uint32_t n = 0;
    HWND h = window_at(id, what == 4 || what == 5 ? i : 0, &n);
    if (what == 1 || (what == 0 && n == 0)) {
        wchar_t key[KEY] = L"";
        AcquireSRWLockShared(&g_mu);
        const Task *t = by_id(id);
        if (t) memcpy(key, t->key, sizeof key);
        ReleaseSRWLockShared(&g_mu);
        if (key[0]) bar_open(key, false);
    } else if (what == 0 && h) {
        HWND front = GetAncestor(GetForegroundWindow(), GA_ROOTOWNER);
        if (h != front || IsIconic(h)) show(h);
        // Already in front: the next window of the app, or out of the way if it is the only one.
        else if (n > 1) show(window_at(id, n - 1, NULL));
        else if (!ShowWindowAsync(h, SW_MINIMIZE)) (void)PostMessageW(h, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    } else if (what == 2) {
        (void)PostMessageW(g_me, DO_PIN, id, 0);
    } else if (what == 6) {
        (void)PostMessageW(g_me, DO_MOVE, id, (LPARAM)i);
    } else if (what == 3) {
        for (uint32_t k = 0; k < n; k++) { h = window_at(id, k, NULL); if (h) (void)PostMessageW(h, WM_SYSCOMMAND, SC_CLOSE, 0); }
    } else if (h && what == 4) {
        show(h);
    } else if (h && what == 5) {
        (void)PostMessageW(h, WM_SYSCOMMAND, SC_CLOSE, 0);
    }
}

// Start opens or closes.
void bar_find_open(uint32_t on) { (void)PostMessageW(g_me, on ? DO_LIST : DO_DROP, 0, 0); }

static int rank(const wchar_t *low, const wchar_t *q, size_t n) {
    if (n == 0) return 1;
    if (wcsncmp(low, q, n) == 0) return 1;
    for (const wchar_t *p = low; (p = wcsstr(p, q)) != NULL; p++) if (!IsCharAlphaNumericW(p[-1])) return 2;
    // First letters: "vsc" for Visual Studio Code
    size_t k = 0;
    for (const wchar_t *p = low; *p && k < n; p++) if ((p == low || !IsCharAlphaNumericW(p[-1])) && *p == q[k]) k++;
    if (k == n && n > 1) return 3;
    return n > 1 && wcsstr(low, q) ? 4 : 0;
}
// Looks up `text` and keeps up to MAX_FOUND rows from `first` on. Says how many match in all.
uint32_t bar_find(const uint8_t *text, size_t len, uint32_t first) {
    wchar_t q[128];
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)(len < 120 ? len : 120), q, 127) : 0;
    while (n > 0 && q[n - 1] == L' ') n--;
    q[n > 0 ? n : 0] = 0;
    (void)CharLowerW(q);
    uint32_t total = 0;
    AcquireSRWLockExclusive(&g_mu);
    g_found_n = 0;
    // Settings stand behind the apps that are called that, and in front of those that only resemble it.
    static const int app[5] = { 0, 1, 2, 4, 5 }, page[5] = { 0, 3, 6, 0, 0 };
    for (int r = 1; r <= 6; r++) for (uint32_t i = 0; i < g_app_n; i++) if ((g_apps[i].page ? (q[0] ? page : app)[q[0] ? rank(g_apps[i].low, q, wcslen(q)) : 0] : app[rank(g_apps[i].low, q, wcslen(q))]) == r) {
        if (total >= first && g_found_n < MAX_FOUND) g_found[g_found_n++] = i;
        total++;
    }
    ReleaseSRWLockExclusive(&g_mu);
    (void)PostMessageW(g_me, DO_ICONS, 0, 0);
    return total;
}
// Row `i` of what was found: its name, and its icon when it is there. `side` is 0 while it isn't.
uint32_t bar_found_at(uint64_t i, BarFound *out, uint8_t *px, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_found_n && g_found[i] < g_app_n;
    if (ok) {
        const App *a = &g_apps[g_found[i]];
        out->app = g_found[i] + 1;
        out->side = a->px && cap >= g_row_icon * g_row_icon * 4 ? g_row_icon : 0;
        memcpy(out->name, a->name, NAME);
        if (out->side) memcpy(px, a->px, g_row_icon * g_row_icon * 4);
    }
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
void bar_found_start(uint32_t app) {
    wchar_t key[KEY] = L"";
    AcquireSRWLockShared(&g_mu);
    if (app > 0 && app <= g_app_n) (void)wcsncpy_s(key, KEY, g_apps[app - 1].id, _TRUNCATE);
    ReleaseSRWLockShared(&g_mu);
    if (key[0]) bar_open(key, is_page(key));
}
// Hands the words to the browser, which is the only thing here that leaves the PC, and only when chosen.
void bar_web(const uint8_t *text, size_t len) {
    wchar_t url[KEY] = L"https://www.google.com/search?q=";
    size_t n = wcslen(url);
    for (size_t i = 0; i < len && n + 4 < KEY; i++) {
        uint8_t c = text[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) url[n++] = c;
        else n += (size_t)swprintf_s(url + n, KEY - n, L"%%%02X", c);
    }
    url[n] = 0;
    bar_open(url, true);
}
