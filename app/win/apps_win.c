// Pinned and open apps for the bar, and the list of installed ones, which find.blood searches for Start. One thread that sleeps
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
#include <roapi.h>
#include <winstring.h>
#include <windows.management.deployment.h>
#include <shlwapi.h>
#include <math.h>
#include <stdio.h>

enum { MAX_TASKS = 48, MAX_WINS = 24, MAX_KNOWN = 256, MAX_FACES = 512, KEY = 320, NAME = 96, SETTLE_MS = 40 };
enum { DO_PIN = WM_APP + 1, DO_LIST, DO_ICONS, DO_DROP, DO_MOVE, DO_PIN_APP };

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
typedef struct App { wchar_t *id, *program, *name; bool borrowed; } App;  // borrowed: a page or a tool that somebody else's program opens
typedef struct Face { wchar_t id[KEY]; uint8_t *px; bool looked, big; } Face;

static SRWLOCK g_mu = SRWLOCK_INIT;
static Task g_tasks[MAX_TASKS];
static uint32_t g_count, g_next_id = 1;
static volatile LONG g_rev, g_list_rev, g_icon_rev;
static HWND g_me, g_front;                        // g_front: the last window in front that has a button
static DWORD g_thread;
static uint32_t g_icon = 26, g_row_icon = 26, g_tile_icon = 40; // Pixels
static Owner *g_known;
static uint32_t g_known_n, g_known_cap;
static App *g_apps;
static wchar_t *g_apps_pool;
static char *g_apps_utf8;
static size_t g_apps_utf8_n;
static uint32_t g_app_n;
static ULONGLONG g_listed;
static Face *g_faces;                             // The icons Start has asked for
static uint32_t g_face_n, g_face_cap;

uint32_t bar_task_rev(void) { return (uint32_t)g_rev; }
uint32_t bar_list_rev(void) { return (uint32_t)g_list_rev; }
uint32_t bar_icon_rev(void) { return (uint32_t)g_icon_rev; }

static bool same(const wchar_t *a, const wchar_t *b) { return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL; }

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
    if (same(key, SAFE_APP)) return bar_safe_icon((uint32_t)side);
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
        bar_drop(x);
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
        bar_drop(f);
    }
    bar_drop(it);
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

// Windows hides the frame of a minimised Store app while it has the app asleep. It is still the user's: on this desktop, and
// minimised. Frames that are hidden for another reason are left over from an app that has gone, or wait for one to start.
static bool asleep(HWND h) {
    wchar_t c[32] = L"";
    BOOL here = FALSE;
    GUID desk = { 0 };
    IVirtualDesktopManager *m = NULL;
    if (!IsIconic(h) || !GetClassNameW(h, c, ARRAYSIZE(c)) || wcscmp(c, L"ApplicationFrameWindow") != 0) return false;
    if (FAILED(CoCreateInstance(&CLSID_VirtualDesktopManager, NULL, CLSCTX_INPROC_SERVER, &IID_IVirtualDesktopManager, (void **)&m))) return false;
    bool mine = SUCCEEDED(IVirtualDesktopManager_IsWindowOnCurrentVirtualDesktop(m, h, &here)) && here
        && SUCCEEDED(IVirtualDesktopManager_GetWindowDesktopId(m, h, &desk)) && !IsEqualGUID(&desk, &(GUID){ 0 });
    bar_drop(m);
    return mine;
}
static bool on_taskbar(HWND h) {
    if (!IsWindowVisible(h)) return false;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if ((ex & (WS_EX_TRANSPARENT | WS_EX_LAYERED)) == (WS_EX_TRANSPARENT | WS_EX_LAYERED)) return false;
    if (!(ex & WS_EX_APPWINDOW) && ((ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || GetWindow(h, GW_OWNER))) return false;
    if (GetPropW(h, L"ITaskList_Deleted")) return false;
    DWORD cloaked = 0;
    (void)DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (GetWindowTextLengthW(h) == 0 || (cloaked && !(cloaked == DWM_CLOAKED_SHELL && asleep(h)))) return false;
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
    // The only one of ours that has a button.
    if (pid == GetCurrentProcessId()) { (void)wcscpy_s(o->id, KEY, SAFE_APP); return; }
    IPropertyStore *s = NULL;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(o->h, &k_store, (void **)&s)) && s) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IPropertyStore_GetValue(s, &k_app_id, &v)) && v.vt == VT_LPWSTR && v.pwszVal) (void)wcsncpy_s(o->id, KEY, v.pwszVal, _TRUNCATE);
        (void)PropVariantClear(&v);
        bar_drop(s);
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
    if (g_known_n == g_known_cap) {
        if (g_known_cap >= MAX_KNOWN) { // Forget the ones that are gone.
            uint32_t n = 0;
            for (uint32_t i = 0; i < g_known_n; i++) if (IsWindow(g_known[i].h)) g_known[n++] = g_known[i];
            g_known_n = n < g_known_cap ? n : 0;
        } else {
            uint32_t next = g_known_cap ? g_known_cap * 2 : 16;
            if (next > MAX_KNOWN) next = MAX_KNOWN;
            Owner *more = realloc(g_known, next * sizeof *more);
            if (!more) return g_known ? &g_known[0] : NULL;
            g_known = more;
            g_known_cap = next;
        }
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
    bar_utf8(said ? said : own, out, NAME);
    free(info);
}

static void free_task(Task *t) { free(t->px); memset(t, 0, sizeof *t); }

// Fills in name, program and icon. `h`: a window of it, or NULL for a pin that isn't running.
static bool make_task(Task *t, const wchar_t *key, HWND h, const wchar_t *exe) {
    memset(t, 0, sizeof *t);
    t->pub.id = g_next_id++;
    t->pub.side = g_icon;
    (void)wcsncpy_s(t->key, KEY, key, _TRUNCATE);
    IShellItem2 *it = same(key, SAFE_APP) ? NULL : item(key);
    if (it) {
        wchar_t name[256], args[8];
        name_of(it, SIGDN_NORMALDISPLAY, name, 256);
        text_of(it, &k_target, t->program, MAX_PATH);
        text_of(it, &k_args, args, 8);
        // A shortcut that hands something to a common program must not claim all its windows.
        if (args[0] && StrStrIW(t->program, L"\\Windows\\")) t->program[0] = 0;
        bar_drop(it);
        if (is_path(key)) program_name(key, t->pub.name);
        else bar_utf8(name, t->pub.name, NAME);
        t->px = item_icon(key, (int)g_icon);
    } else if (same(key, SAFE_APP)) {
        (void)strcpy_s(t->pub.name, NAME, "Passwords");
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
        if (!o) { to[i] = 255; continue; }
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

// One to a line
static void add_pins(const char *p) {
    while (*p) {
        size_t n = strcspn(p, "\r\n");
        if (n) add_pin8(p, n);
        p += n;
        p += strspn(p, "\r\n");
    }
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
    static uint8_t pins[MAX_TASKS * KEY];
    wchar_t path[MAX_PATH + 40];
    DWORD m = GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
    if (m == 0 || m >= MAX_PATH) return false;
    (void)wcscat_s(path, MAX_PATH + 40, L"\\Smooth\\config.toml");
    DWORD got;
    char *t = bar_whole(path, 1u << 20, &got);
    size_t n = t ? aorta_smooth_pins((const uint8_t *)t, strlen(t), pins, sizeof pins - 1) : 0;
    uint32_t before = g_count;
    pins[n] = 0;
    add_pins((char *)pins);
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
                bar_drop(app);
                add_pin(key);
                bar_drop(it);
            }
            i += 5 + (size_t)n;
        }
    }
    free(b);
}
static void load_pins(void) {
    wchar_t path[MAX_PATH + 40];
    DWORD got;
    char *t = data_path(L"pins.txt", path) ? bar_whole(path, 1u << 20, &got) : NULL;
    if (!t) {
        if (!pins_of_smooth()) pins_of_windows();
        save_pins();
        return;
    }
    add_pins(t);
    free(t);
}

// ---- Installed apps ----

static size_t pool_add(wchar_t **pool, size_t *len, size_t *cap, const wchar_t *s) {
    size_t n = wcslen(s) + 1;
    if (*len + n > *cap) {
        size_t next = *cap ? *cap * 2 : 8192;
        while (next < *len + n) next *= 2;
        wchar_t *more = realloc(*pool, next * sizeof *more);
        if (!more) return (size_t)-1;
        *pool = more;
        *cap = next;
    }
    size_t at = *len;
    memcpy(*pool + at, s, n * sizeof(wchar_t));
    *len += n;
    return at;
}
static bool utf8_add(char **buf, size_t *len, size_t *cap, const wchar_t *s, char sep) {
    int sl = s ? (int)wcslen(s) : 0;
    int m = sl ? WideCharToMultiByte(CP_UTF8, 0, s, sl, NULL, 0, NULL, NULL) : 0;
    if (*len + (size_t)m + 1 > *cap) {
        size_t next = *cap ? *cap * 2 : 16384;
        while (next < *len + (size_t)m + 1) next *= 2;
        char *more = realloc(*buf, next);
        if (!more) return false;
        *buf = more;
        *cap = next;
    }
    if (m) (void)WideCharToMultiByte(CP_UTF8, 0, s, sl, *buf + *len, m, NULL, NULL);
    (*buf)[*len + (size_t)m] = sep;
    *len += (size_t)m + 1;
    return true;
}
static void list_apps(void) {
    typedef struct { size_t id, program, name; bool borrowed; } Off;
    IShellItem *dir = NULL;
    IEnumShellItems *e = NULL;
    uint32_t n = 0, cap = 0;
    Off *offs = NULL;
    wchar_t *pool = NULL;
    size_t pool_n = 0, pool_cap = 0;
    char *utf8 = NULL;
    size_t utf8_n = 0, utf8_cap = 0;
    if (SUCCEEDED(SHGetKnownFolderItem(&k_apps_folder, KF_FLAG_DEFAULT, NULL, &IID_IShellItem, (void **)&dir)) && dir
        && SUCCEEDED(IShellItem_BindToHandler(dir, NULL, &k_enum_items, &k_items, (void **)&e)) && e) {
        IShellItem *batch[32];
        ULONG got = 0;
        while (n < 4000 && SUCCEEDED(IEnumShellItems_Next(e, ARRAYSIZE(batch), batch, &got)) && got > 0) {
            for (ULONG bi = 0; bi < got; bi++) {
                IShellItem *one = batch[bi];
                if (n < 4000 && one) {
                    IShellItem2 *it = NULL;
                    wchar_t id[KEY], name[256], target[MAX_PATH] = L"", args[8] = L"";
                    if (SUCCEEDED(IShellItem_QueryInterface(one, &k_item2, (void **)&it)) && it) {
                        name_of(it, SIGDN_PARENTRELATIVEPARSING, id, KEY);
                        name_of(it, SIGDN_NORMALDISPLAY, name, 256);
                        // Store packages have no shortcut target or arguments.
                        if (id[0] && name[0] && !wcschr(id, L'!')) {
                            text_of(it, &k_target, target, MAX_PATH);
                            text_of(it, &k_args, args, 8);
                        }
                        if (id[0] && name[0]) {
                            if (n == cap) {
                                Off *more = realloc(offs, (cap = cap ? cap * 2 : 128) * sizeof *more);
                                if (!more) { bar_drop(it); bar_drop(one); continue; }
                                offs = more;
                            }
                            size_t oid = pool_add(&pool, &pool_n, &pool_cap, id);
                            size_t opr = pool_add(&pool, &pool_n, &pool_cap, target);
                            size_t onm = pool_add(&pool, &pool_n, &pool_cap, name);
                            if (oid != (size_t)-1 && opr != (size_t)-1 && onm != (size_t)-1
                                && utf8_add(&utf8, &utf8_n, &utf8_cap, id, '\t')
                                && utf8_add(&utf8, &utf8_n, &utf8_cap, name, '\t')
                                && utf8_add(&utf8, &utf8_n, &utf8_cap, target, '\t')
                                && utf8_add(&utf8, &utf8_n, &utf8_cap, args[0] ? L"1" : L"0", '\n')) {
                                offs[n++] = (Off){ oid, opr, onm, args[0] != 0 };
                            }
                        }
                        bar_drop(it);
                    }
                }
                bar_drop(one);
            }
            got = 0;
        }
    }
    bar_drop(e);
    bar_drop(dir);
    App *v = n ? malloc(n * sizeof *v) : NULL;
    if (!v) { free(offs); free(pool); free(utf8); return; }
    for (uint32_t i = 0; i < n; i++) v[i] = (App){ .id = pool + offs[i].id, .program = pool + offs[i].program, .name = pool + offs[i].name, .borrowed = offs[i].borrowed };
    free(offs);
    AcquireSRWLockExclusive(&g_mu);
    App *old = g_apps;
    wchar_t *old_pool = g_apps_pool;
    char *old_utf8 = g_apps_utf8;
    g_apps = v;
    g_apps_pool = pool;
    g_apps_utf8 = utf8;
    g_apps_utf8_n = utf8_n;
    g_app_n = n;
    ReleaseSRWLockExclusive(&g_mu);
    free(old);
    free(old_pool);
    free(old_utf8);
    g_listed = GetTickCount64();
    InterlockedIncrement(&g_list_rev);
    bar_changed();
}

// The icons somebody waits for, one at a time so that each shows up as soon as it is there.
static void find_icons(void) {
    for (;;) {
        wchar_t id[KEY] = L"";
        uint32_t at = 0;
        AcquireSRWLockExclusive(&g_mu);
        while (at < g_face_n && g_faces[at].looked) at++;
        bool big = at < g_face_n && g_faces[at].big;
        if (at < g_face_n) { g_faces[at].looked = true; memcpy(id, g_faces[at].id, sizeof id); }
        ReleaseSRWLockExclusive(&g_mu);
        if (!id[0]) return;
        uint8_t *px = item_icon(id, (int)(big ? g_tile_icon : g_row_icon));
        AcquireSRWLockExclusive(&g_mu);
        g_faces[at].px = px;                      // Only this thread takes them away.
        ReleaseSRWLockExclusive(&g_mu);
        if (px) { InterlockedIncrement(&g_icon_rev); bar_changed(); }
    }
}
static void forget_icons(void) {
    AcquireSRWLockExclusive(&g_mu);
    for (uint32_t i = 0; i < g_face_n; i++) free(g_faces[i].px);
    free(g_faces);
    g_faces = NULL;
    g_face_n = 0;
    g_face_cap = 0;
    ReleaseSRWLockExclusive(&g_mu);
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

// Pins an installed app to the bar by its id, or takes it off again.
static void pin_app(const wchar_t *id) {
    wchar_t program[MAX_PATH] = L"";
    int best = 0;
    uint32_t at = 0;
    for (uint32_t k = 0; k < g_app_n; k++) if (same(g_apps[k].id, id) && !g_apps[k].borrowed) (void)wcsncpy_s(program, MAX_PATH, g_apps[k].program, _TRUNCATE);
    for (uint32_t i = 0; i < g_count; i++) {
        int f = same(g_tasks[i].key, id) ? 1 : is_path(g_tasks[i].key) && program[0] && same(g_tasks[i].key, program) ? 2 : 0;
        if (f && (!best || f < best)) { best = f; at = i; }
    }
    if (best) { toggle_pin(g_tasks[at].pub.id); return; }
    uint32_t before = g_count;
    add_pin(id);
    if (g_count == before) return;
    // To the other pins, in front of what is only open.
    AcquireSRWLockExclusive(&g_mu);
    Task t = g_tasks[before];
    uint32_t pins = 0;
    for (uint32_t k = 0; k < before; k++) if (g_tasks[k].pub.pinned) pins++;
    memmove(&g_tasks[pins + 1], &g_tasks[pins], (before - pins) * sizeof(Task));
    g_tasks[pins] = t;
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
    case DO_PIN_APP: pin_app((wchar_t *)w); free((void *)w); return 0;
    case DO_LIST:
        if (!g_apps || GetTickCount64() - g_listed > 30000) list_apps();
        else { InterlockedIncrement(&g_list_rev); bar_changed(); }
        return 0;
    case DO_ICONS: find_icons(); return 0;
    case DO_DROP: { // Start has closed: trim excess icons and tidy the heap; keep the compact app list for 30 s.
        if (g_face_n > 24) forget_icons();
        CoFreeUnusedLibrariesEx(0, 0);
        bar_tidy();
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
    g_tile_icon = min(96u, (uint32_t)MulDiv(40, (int)(dpi ? dpi : 96), 96));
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
    bar_utf8(t, (char *)out, 512);
    return strlen((const char *)out);
}

bool bar_has_button(HWND h) { return on_taskbar(h); }
uint8_t *bar_program_icon(const wchar_t *path, uint32_t side) { return item_icon(path, (int)side); }
static const Task *task_of(HWND h) {
    for (uint32_t i = 0; i < g_count; i++) for (uint32_t k = 0; k < g_tasks[i].pub.windows; k++) if (g_tasks[i].win[k] == h) return &g_tasks[i];
    return NULL;
}
uint8_t *bar_window_icon(HWND h, uint32_t *side, char name[96]) {
    uint8_t *px = NULL;
    AcquireSRWLockShared(&g_mu);
    const Task *t = task_of(h);
    if (t) {
        size_t n = (size_t)t->pub.side * t->pub.side * 4;
        memcpy(name, t->pub.name, NAME);
        *side = t->pub.side;
        if (t->px && (px = malloc(n)) != NULL) memcpy(px, t->px, n);
    }
    ReleaseSRWLockShared(&g_mu);
    return px;
}
uint8_t *bar_window_big_icon(HWND h, uint32_t want, uint32_t *side) {
    wchar_t key[KEY] = L"";
    AcquireSRWLockShared(&g_mu);
    const Task *t = task_of(h);
    if (t) memcpy(key, t->key, sizeof key);
    ReleaseSRWLockShared(&g_mu);
    *side = want;
    return key[0] ? item_icon(key, (int)want) : NULL;
}

// The name and icon of an app by its id, for its notifications. From a thread with COM.
void bar_name_of(const wchar_t *id, char *out, int cap) {
    wchar_t name[256];
    IShellItem2 *it = item(id);
    name_of(it, SIGDN_NORMALDISPLAY, name, 256);
    bar_drop(it);
    bar_utf8(name, out, cap);
}
uint8_t *bar_icon_of(const wchar_t *id, uint32_t *side) { *side = g_row_icon; return item_icon(id, (int)g_row_icon); }

enum { ADDRESS = 2100 };                          // Windows takes no longer ones.
typedef struct { bool link, admin; wchar_t key[ADDRESS]; } Start;
static DWORD WINAPI launch(void *arg) {
    Start *s = arg;
    wchar_t what[ADDRESS + 24];
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (swprintf_s(what, ADDRESS + 24, s->link || is_path(s->key) ? L"%s" : L"shell:AppsFolder\\%s", s->key) > 0) (void)ShellExecuteW(NULL, s->admin ? L"runas" : NULL, what, NULL, NULL, SW_SHOWNORMAL);
    CoUninitialize();
    free(s);
    return 0;
}
// Opens a link, or starts an app by its id or path, as administrator if asked to.
static void open_as(const wchar_t *key, bool link, bool admin) {
    if (!link && same(key, SAFE_APP)) { bar_safe_ask(); return; }
    Start *s = malloc(sizeof *s);
    if (!s) return;
    s->link = link;
    s->admin = admin;
    (void)wcsncpy_s(s->key, ADDRESS, key, _TRUNCATE);
    (void)AllowSetForegroundWindow(ASFW_ANY);
    if (!bar_spawn(launch, s, 512)) free(s);
}
void bar_open(const wchar_t *key, bool link) { open_as(key, link, false); }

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

// The window a click on the app is about: the one in front, to put it out of the way, or else the one to bring back.
static HWND window_for(uint32_t id, bool *in_front) {
    HWND front = GetAncestor(GetForegroundWindow(), GA_ROOTOWNER), best = NULL;
    bool known = front == GetShellWindow();
    int most = -1;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; i < g_count && !known; i++) for (uint32_t k = 0; k < g_tasks[i].pub.windows; k++) known |= g_tasks[i].win[k] == front;
    // A panel of ours or an overlay without a button: the app behind it still counts as the one in front.
    if (!known) front = g_front;
    const Task *t = by_id(id);
    for (uint32_t k = 0; t && k < t->pub.windows; k++) {
        HWND h = t->win[k];
        if (h == front && !IsIconic(h)) { best = h; *in_front = true; break; }
        // A small picture that floats above everything is not what is meant, nor one that was put away while another is open.
        int good = ((GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) ? 0 : 2) + (IsIconic(h) ? 0 : 1);
        if (good > most) { most = good; best = h; }
    }
    ReleaseSRWLockShared(&g_mu);
    return best;
}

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
        bool in_front = false;
        h = window_for(id, &in_front);
        if (!h) return;
        if (!in_front) show(h);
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

// The installed apps as text: id, name, program and whether it is somebody else's (1) with tabs between, one to a line. Says how long that is.
size_t bar_list(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    size_t n = g_apps_utf8 ? g_apps_utf8_n : 0;
    if (n && n <= cap) memcpy(out, g_apps_utf8, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
static uint32_t face_at(const wchar_t *id, bool big) { uint32_t i = 0; while (i < g_face_n && (g_faces[i].big != big || wcscmp(g_faces[i].id, id) != 0)) i++; return i; }
static bool wide_id(const uint8_t *s, size_t n, wchar_t out[KEY]) {
    int m = n && n < KEY * 3 ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, out, KEY - 1) : 0;
    out[m > 0 ? m : 0] = 0;
    return m > 0;
}
// big: as large as for the pinned apps in Start.
void bar_want_icons(const uint8_t *ids, size_t len, uint32_t big) {
    bool need_load = false;
    AcquireSRWLockExclusive(&g_mu);
    for (size_t i = 0; i < len && g_face_n < MAX_FACES;) {
        const uint8_t *end = memchr(ids + i, '\n', len - i);
        size_t n = end ? (size_t)(end - ids) - i : len - i;
        wchar_t id[KEY];
        if (wide_id(ids + i, n, id) && face_at(id, big != 0) == g_face_n) {
            if (g_face_n == g_face_cap) {
                uint32_t next = g_face_cap ? g_face_cap * 2 : 16;
                if (next > MAX_FACES) next = MAX_FACES;
                Face *more = realloc(g_faces, next * sizeof *more);
                if (!more) break;
                memset(more + g_face_cap, 0, (next - g_face_cap) * sizeof *more);
                g_faces = more;
                g_face_cap = next;
            }
            g_faces[g_face_n].big = big != 0;
            (void)wcscpy_s(g_faces[g_face_n++].id, KEY, id);
            need_load = true;
        }
        i += n + 1;
    }
    ReleaseSRWLockExclusive(&g_mu);
    if (need_load) (void)PostMessageW(g_me, DO_ICONS, 0, 0);
}
// Its side, or 0 while it isn't there.
uint32_t bar_icon(const uint8_t *s, size_t len, uint32_t big, uint8_t *px, size_t cap) {
    wchar_t id[KEY];
    uint32_t side = 0, full = big ? g_tile_icon : g_row_icon;
    if (!wide_id(s, len, id) || cap < full * full * 4) return 0;
    AcquireSRWLockShared(&g_mu);
    uint32_t i = face_at(id, big != 0);
    if (i < g_face_n && g_faces[i].px) { side = full; memcpy(px, g_faces[i].px, side * side * 4); }
    ReleaseSRWLockShared(&g_mu);
    return side;
}
// In a test what would be done to other programs is only written down.
bool bar_noted(const char *how, const uint8_t *what, size_t len) {
    if (!bar_testing()) return false;
    char text[2200];
    wchar_t path[MAX_PATH + 40];
    int n = snprintf(text, sizeof text, "%s %.*s", how, (int)min(len, 2100u), (const char *)what);
    if (n > 0 && bar_data_path(L"opened.txt", path, true)) bar_write(path, text, strlen(text));
    return true;
}
// how: 0 an app, a file or a page, 1 a link, 2 as administrator
void bar_start_app(const uint8_t *what, size_t len, uint32_t how) {
    static const char *const k_how[] = { "start", "link", "admin" };
    wchar_t w[1024];
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)what, (int)len, w, 1023) : 0;
    if (n > 0 && how < 3 && !bar_noted(k_how[how], what, len)) { w[n] = 0; open_as(w, how == 1, how == 2); }
}

// ---- What the menu of an app in Start can do ----

// The keys of the apps that are pinned to the bar, one to a line.
size_t bar_pins(uint8_t *out, size_t cap) {
    size_t n = 0;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; i < g_count; i++) if (g_tasks[i].pub.pinned) {
        int m = n < cap ? WideCharToMultiByte(CP_UTF8, 0, g_tasks[i].key, -1, (char *)out + n, (int)(cap - n), NULL, NULL) : 0;
        if (m <= 1) continue;
        n += (size_t)m;
        out[n - 1] = '\n';
    }
    ReleaseSRWLockShared(&g_mu);
    return n;
}
void bar_pin_app(const uint8_t *s, size_t len) {
    wchar_t *id = calloc(KEY, sizeof *id);
    if (!id) return;
    if (!wide_id(s, len, id) || !g_me || !PostMessageW(g_me, DO_PIN_APP, (WPARAM)id, 0)) free(id);
}

// The full name of the package an app id belongs to, if Windows lets go of it.
static bool package_of(const wchar_t *id, wchar_t full[PACKAGE_FULL_NAME_MAX_LENGTH + 1]) {
    wchar_t family[KEY], *names[1] = { NULL }, room[PACKAGE_FULL_NAME_MAX_LENGTH + 1];
    UINT32 count = 1, len = ARRAYSIZE(room);
    PackageOrigin from = PackageOrigin_Unknown;
    (void)wcsncpy_s(family, KEY, id, _TRUNCATE);
    wchar_t *bang = wcschr(family, L'!');
    if (!bang) return false;
    *bang = 0;
    if (GetPackagesByPackageFamily(family, &count, names, &len, room) != ERROR_SUCCESS || count != 1) return false;
    // These come from the Store, but Windows says no.
    if (StrCmpNIW(names[0], L"Microsoft.SecHealthUI_", 22) == 0 || StrCmpNIW(names[0], L"Microsoft.DesktopAppInstaller_", 30) == 0) return false;
    // The import library of the SDK for this one is not among those the linker finds.
    LONG (WINAPI *origin)(PCWSTR, PackageOrigin *) = (LONG (WINAPI *)(PCWSTR, PackageOrigin *))(void *)GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "GetStagedPackageOrigin");
    if (!origin || origin(names[0], &from) != ERROR_SUCCESS || from == PackageOrigin_Inbox) return false;
    return wcscpy_s(full, PACKAGE_FULL_NAME_MAX_LENGTH + 1, names[0]) == 0;
}
uint32_t bar_package(const uint8_t *s, size_t len) {
    wchar_t id[KEY], full[PACKAGE_FULL_NAME_MAX_LENGTH + 1];
    return wide_id(s, len, id) && package_of(id, full);
}

static const GUID k_manager = { 0x9a7d4b65, 0x5e8f, 0x4fc7, { 0xa2, 0xe5, 0x7f, 0x69, 0x25, 0xcb, 0x8b, 0x53 } };
static const GUID k_info = { 0x00000036, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static bool take_off(const wchar_t *full) {
    static const wchar_t k_class[] = L"Windows.Management.Deployment.PackageManager";
    typedef __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager Manager;
    HSTRING_HEADER h, h2;
    HSTRING class = NULL, name = NULL;
    IInspectable *any = NULL;
    Manager *m = NULL;
    IAsyncInfo *info = NULL;
    AsyncStatus st = Error;
    __FIAsyncOperationWithProgress_2_Windows__CManagement__CDeployment__CDeploymentResult_Windows__CManagement__CDeployment__CDeploymentProgress *op = NULL;
    if (SUCCEEDED(WindowsCreateStringReference(k_class, ARRAYSIZE(k_class) - 1, &h, &class)) && SUCCEEDED(WindowsCreateStringReference(full, (UINT32)wcslen(full), &h2, &name))
        && SUCCEEDED(RoActivateInstance(class, &any)) && SUCCEEDED(IUnknown_QueryInterface((IUnknown *)any, &k_manager, (void **)&m))
        && SUCCEEDED(m->lpVtbl->RemovePackageAsync(m, name, &op)) && op && SUCCEEDED(IUnknown_QueryInterface((IUnknown *)op, &k_info, (void **)&info))) {
        for (ULONGLONG end = GetTickCount64() + 180000; SUCCEEDED(info->lpVtbl->get_Status(info, &st)) && st == Started && GetTickCount64() < end;) Sleep(100);
    }
    bar_drop(info); bar_drop(op); bar_drop(m); bar_drop(any);
    return st == Completed || st == Started;
}
static DWORD WINAPI removing(void *arg) {
    wchar_t *full = arg;
    if (SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) {
        // Windows' own list says why it doesn't want to.
        if (!take_off(full)) bar_open(L"ms-settings:appsfeatures", true);
        g_listed = 0;                             // Start asks again, although it was only just told.
        CoUninitialize();
    }
    free(full);
    return 0;
}
// Takes an app from the Store off this PC.
void bar_remove_package(const uint8_t *s, size_t len) {
    wchar_t id[KEY], full[PACKAGE_FULL_NAME_MAX_LENGTH + 1];
    if (bar_noted("remove", s, len) || !wide_id(s, len, id) || !package_of(id, full)) return;
    wchar_t *own = _wcsdup(full);
    HANDLE t = own ? CreateThread(NULL, 512 * 1024, removing, own, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (t) (void)CloseHandle(t); else free(own);
}

typedef struct { wchar_t program[MAX_PATH], args[ADDRESS]; } Command;
static DWORD WINAPI running(void *arg) {
    Command *c = arg;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (void)ShellExecuteW(NULL, NULL, c->program, c->args[0] ? c->args : NULL, NULL, SW_SHOWNORMAL);
    CoUninitialize();
    free(c);
    return 0;
}
// Runs an uninstaller, which asks its own questions.
void bar_run(const uint8_t *program, size_t len, const uint8_t *args, size_t args_len) {
    Command *c = calloc(1, sizeof *c);
    if (!c || !len || args_len >= ADDRESS || bar_noted("run", program, len) || MultiByteToWideChar(CP_UTF8, 0, (const char *)program, (int)len, c->program, MAX_PATH - 1) <= 0) { free(c); return; }
    if (args_len) (void)MultiByteToWideChar(CP_UTF8, 0, (const char *)args, (int)args_len, c->args, ADDRESS - 1);
    (void)AllowSetForegroundWindow(ASFW_ANY);
    if (!bar_spawn(running, c, 512)) free(c);
}
uint32_t bar_is_file(const uint8_t *path, size_t len) {
    wchar_t w[MAX_PATH];
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)len, w, MAX_PATH - 1) : 0;
    w[n > 0 ? n : 0] = 0;
    DWORD a = n > 0 ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// What Windows' list of installed programs says about each: name, folder, icon and the command that removes it, with tabs between, one to a line.
static size_t reg_words(HKEY k, const wchar_t *value, char *out, size_t cap) {
    wchar_t w[1024];
    DWORD size = sizeof w;
    if (RegGetValueW(k, NULL, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, w, &size) != ERROR_SUCCESS) return 0;
    for (wchar_t *p = w; *p; p++) if (*p == L'\t' || *p == L'\n' || *p == L'\r') *p = L' ';
    int m = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    return m > 0 ? (size_t)m - 1 : 0;
}
static bool reg_on(HKEY k, const wchar_t *value) {
    DWORD v = 0, size = sizeof v;
    return RegGetValueW(k, NULL, value, RRF_RT_REG_DWORD, NULL, &v, &size) == ERROR_SUCCESS && v == 1;
}
size_t bar_removals(uint8_t *out, size_t cap) {
    static const struct { HKEY root; const wchar_t *at; } k_lists[] = {
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
        { HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
    };
    enum { LINE = 4 * 3072 + 8 };
    char *t = (char *)out;
    size_t n = 0;
    for (int l = 0; l < 3; l++) {
        HKEY list = NULL, k = NULL;
        wchar_t name[256];
        if (RegOpenKeyExW(k_lists[l].root, k_lists[l].at, 0, KEY_READ | KEY_WOW64_64KEY, &list) != ERROR_SUCCESS) continue;
        for (DWORD i = 0, len = 256; n + LINE < cap && RegEnumKeyExW(list, i, name, &len, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; i++, len = 256) {
            char parent[8];
            if (RegOpenKeyExW(list, name, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
            size_t from = n, m = reg_words(k, L"DisplayName", t + n, 3072);
            if (m && !reg_on(k, L"SystemComponent") && !reg_on(k, L"NoRemove") && reg_words(k, L"ParentKeyName", parent, sizeof parent) == 0) {
                n += m;
                t[n++] = '\t';
                n += reg_words(k, L"InstallLocation", t + n, 3072);
                t[n++] = '\t';
                n += reg_words(k, L"DisplayIcon", t + n, 3072);
                t[n++] = '\t';
                m = reg_words(k, L"UninstallString", t + n, 3072);
                if (!m && reg_on(k, L"WindowsInstaller")) m = (size_t)max(0, snprintf(t + n, 3072, "MsiExec.exe /X%ls", name));
                n += m;
                t[n++] = '\n';
                if (!m) n = from;
            }
            (void)RegCloseKey(k);
        }
        (void)RegCloseKey(list);
    }
    return n;
}
