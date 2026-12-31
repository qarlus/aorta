// Tray icons. Programs send theirs to the first window called `Shell_TrayWnd`. The bar puts one in front, keeps a
// copy of what arrives, and passes every message on to the taskbar behind it, which stays fully up to date.
// The approach, and what is known of the messages, come from Smooth (GPL-3.0), crates/platform/src/tray.rs.
#include "bar_win.h"
#include <shellapi.h>

#define CLASS L"Shell_TrayWnd"
enum { MAX_ICONS = 96, MAX_SIDE = 64, SIGNATURE = 0x34753423, START_TASKBAR = 0x574, CALM_MS = 2000, CONTESTED_MS = 500 };

typedef struct Icon {
    BarIcon  pub;                                 // id 0: free
    HWND     owner;
    uint32_t uid, callback, version;
    GUID     guid;
    bool     hidden;
    wchar_t  tip[128];
    uint8_t *px;                                  // Straight RGBA
} Icon;

// NOTIFYICONDATAW as it travels between processes: handles are 32 bits wide.
#pragma pack(push, 4)
typedef struct Wire {
    uint32_t signature, what;
    uint32_t size, hwnd, uid, flags, callback, hicon;
    wchar_t  tip[128];
    uint32_t state, mask;
    wchar_t  info[256];
    uint32_t version;
    wchar_t  title[64];
    uint32_t info_flags;
    GUID     guid;
    uint32_t balloon;
} Wire;
typedef struct Where { uint32_t signature, what, size, unused, hwnd, uid; GUID guid; } Where;
#pragma pack(pop)
_Static_assert(offsetof(Wire, tip) == 32 && offsetof(Wire, state) == 288 && offsetof(Wire, version) == 808 && offsetof(Wire, guid) == 944, "tray message layout");
_Static_assert(offsetof(Where, guid) == 24, "tray question layout");

typedef struct AppBarData { uint32_t size, hwnd, callback, edge; RECT rect; int64_t param; } AppBarData;
typedef struct AppBarMsg { AppBarData data; uint32_t message, pad0; int64_t shared; uint32_t pid, pad1; } AppBarMsg;
_Static_assert(sizeof(AppBarData) == 40 && sizeof(AppBarMsg) == 64, "app bar message layout");

static SRWLOCK g_mu = SRWLOCK_INIT;
static Icon g_icons[MAX_ICONS];                   // In order of arrival
static uint32_t g_count, g_next_id = 1;
static volatile LONG g_rev;
static struct { HWND owner; uint32_t uid; GUID guid; RECT place; bool any; } g_clicked;
static UINT g_created;
static HWND g_explorer, g_taskband;
static int g_settling;
static UINT g_pace;

uint32_t bar_tray_rev(void) { return (uint32_t)g_rev; }
static void changed(void) { InterlockedIncrement(&g_rev); bar_changed(); }

static HWND handle(uint32_t h) { return (HWND)(intptr_t)(int32_t)h; }
static bool no_guid(const GUID *g) { static const GUID zero; return IsEqualGUID(g, &zero); }

// The taskbar behind ours: another shell's stand-in like this one, or Explorer's own.
static HWND behind(HWND me) { return FindWindowExW(NULL, me, CLASS, NULL); }

static HWND explorer(void) {
    DWORD shell = 0, pid = 0;
    HWND s = GetShellWindow();
    if (!s) return NULL;
    (void)GetWindowThreadProcessId(s, &shell);
    for (HWND h = NULL; (h = FindWindowExW(NULL, h, CLASS, NULL)) != NULL;) {
        (void)GetWindowThreadProcessId(h, &pid);
        if (pid == shell) return h;
    }
    return NULL;
}

static HWND next_bar(HWND me) {
    HWND h = behind(me);
    return h ? h : explorer();
}

static LRESULT pass_on(HWND me, UINT m, WPARAM w, LPARAM l) {
    HWND h = next_bar(me);
    DWORD_PTR out = 0;
    if (!h) return 0;
    // Explorer sends this to itself while it starts. Sent, its startup would run inside our call and fail.
    if (m == START_TASKBAR) { (void)PostMessageW(h, m, w, l); return 0; }
    (void)SendMessageTimeoutW(h, m, w, l, SMTO_ABORTIFHUNG | SMTO_NOTIMEOUTIFNOTHUNG, 1500, &out);
    return (LRESULT)out;
}

// Windows makes the memory of an app bar call readable for the process that owns the first taskbar, which is ours.
// Whoever is behind needs its own copy, and the answer has to come back.
typedef HANDLE (WINAPI *AllocShared)(const void *, DWORD, DWORD);
typedef void *(WINAPI *LockShared)(HANDLE, DWORD);
typedef BOOL (WINAPI *UnlockShared)(void *);
typedef BOOL (WINAPI *FreeShared)(HANDLE, DWORD);

static LRESULT pass_on_appbar(HWND me, WPARAM w, const COPYDATASTRUCT *c) {
    static AllocShared alloc;
    static LockShared lock;
    static UnlockShared unlock;
    static FreeShared release;
    if (!alloc) {
        HMODULE m = LoadLibraryExW(L"shlwapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (m) {
            lock = (LockShared)(void *)GetProcAddress(m, "SHLockShared");
            unlock = (UnlockShared)(void *)GetProcAddress(m, "SHUnlockShared");
            release = (FreeShared)(void *)GetProcAddress(m, "SHFreeShared");
            if (lock && unlock && release) alloc = (AllocShared)(void *)GetProcAddress(m, "SHAllocShared");
        }
    }
    AppBarMsg msg;
    HWND next = next_bar(me);
    DWORD pid = 0;
    if (next) (void)GetWindowThreadProcessId(next, &pid);
    if (!alloc || !pid || !c->lpData || c->cbData != sizeof msg) return pass_on(me, WM_COPYDATA, w, (LPARAM)c);
    memcpy(&msg, c->lpData, sizeof msg);
    if (msg.data.size != sizeof(AppBarData) || !msg.shared || !msg.pid) return pass_on(me, WM_COPYDATA, w, (LPARAM)c);
    void *theirs = lock((HANDLE)(intptr_t)msg.shared, msg.pid);
    HANDLE copy = theirs ? alloc(theirs, sizeof(AppBarData), pid) : NULL;
    if (!copy) {
        if (theirs) (void)unlock(theirs);
        return pass_on(me, WM_COPYDATA, w, (LPARAM)c);
    }
    msg.shared = (int64_t)(intptr_t)copy;
    msg.pid = pid;
    COPYDATASTRUCT fwd = { c->dwData, sizeof msg, &msg };
    DWORD_PTR out = 0;
    if (SendMessageTimeoutW(next, WM_COPYDATA, w, (LPARAM)&fwd, SMTO_ABORTIFHUNG | SMTO_NOTIMEOUTIFNOTHUNG, 1500, &out)) {
        void *back = lock(copy, pid);
        if (back) { memcpy(theirs, back, sizeof(AppBarData)); (void)unlock(back); }
    }
    (void)release(copy, pid);
    (void)unlock(theirs);
    return (LRESULT)out;
}

// ---- Pictures ----

static uint8_t *bits(HDC dc, HBITMAP b, int w, int h) {
    BITMAPINFO bi = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32 } };
    uint8_t *px = malloc((size_t)w * (size_t)h * 4u);
    if (px && GetDIBits(dc, b, 0, (UINT)h, px, &bi, DIB_RGB_COLORS) != h) { free(px); px = NULL; }
    return px;
}

// The icon as straight RGBA, at most MAX_SIDE wide or high.
static uint8_t *picture(HICON icon, uint32_t *ow, uint32_t *oh) {
    ICONINFO i;
    if (!icon || !GetIconInfo(icon, &i)) return NULL;
    BITMAP b = { 0 };
    uint8_t *px = NULL, *mask = NULL;
    HDC dc = GetDC(NULL);
    if (i.hbmColor && GetObjectW(i.hbmColor, sizeof b, &b) && b.bmWidth > 0 && b.bmHeight > 0 && b.bmWidth <= 256 && b.bmHeight <= 256) px = bits(dc, i.hbmColor, b.bmWidth, b.bmHeight);
    if (px) {
        size_t n = (size_t)b.bmWidth * (size_t)b.bmHeight;
        bool alpha = false;
        for (size_t k = 0; k < n && !alpha; k++) alpha = px[k * 4 + 3] != 0;
        // An old icon without alpha: the mask says what is transparent.
        if (!alpha) mask = bits(dc, i.hbmMask, b.bmWidth, b.bmHeight);
        for (size_t k = 0; k < n; k++) {
            uint8_t *p = px + k * 4, t = p[0];
            p[0] = p[2];
            p[2] = t;
            if (!alpha) p[3] = mask && mask[k * 4] ? 0 : 255;
        }
        uint32_t w = (uint32_t)b.bmWidth, h = (uint32_t)b.bmHeight, by = 1;
        while (w / by > MAX_SIDE || h / by > MAX_SIDE) by++;
        if (by > 1) {
            uint32_t nw = w / by, nh = h / by;
            for (uint32_t y = 0; y < nh; y++) for (uint32_t x = 0; x < nw; x++) {
                uint32_t c[4] = { 0 };
                for (uint32_t v = 0; v < by; v++) for (uint32_t u = 0; u < by; u++) {
                    const uint8_t *p = px + ((y * by + v) * w + x * by + u) * 4;
                    for (int q = 0; q < 3; q++) c[q] += (uint32_t)p[q] * p[3];
                    c[3] += p[3];
                }
                uint8_t *o = px + (y * nw + x) * 4;
                for (int q = 0; q < 3; q++) o[q] = c[3] ? (uint8_t)(c[q] / c[3]) : 0;
                o[3] = (uint8_t)(c[3] / (by * by));
            }
            w = nw;
            h = nh;
        }
        *ow = w;
        *oh = h;
    }
    free(mask);
    (void)ReleaseDC(NULL, dc);
    if (i.hbmColor) (void)DeleteObject(i.hbmColor);
    if (i.hbmMask) (void)DeleteObject(i.hbmMask);
    return px;
}

// ---- The list. Only the tray thread writes it, and always under the lock. ----

static int find(const GUID *guid, HWND owner, uint32_t uid) {
    for (uint32_t i = 0; i < g_count; i++) {
        const Icon *o = &g_icons[i];
        if (guid ? IsEqualGUID(&o->guid, guid) : (o->owner == owner && o->uid == uid)) return (int)i;
    }
    return -1;
}

static void remove_at(uint32_t i) {
    free(g_icons[i].px);
    memmove(&g_icons[i], &g_icons[i + 1], (g_count - i - 1) * sizeof(Icon));
    memset(&g_icons[--g_count], 0, sizeof(Icon));
}

// Volume, network, battery and notifications, which Windows itself puts there: the bar has its own.
static bool of_windows(const GUID *g) { return g->Data1 >= 0x7820AE73u && g->Data1 <= 0x7820AE76u; }

static bool of_tailscale(HWND owner) {
    wchar_t path[MAX_PATH] = L"";
    static const wchar_t k_end[] = L"\\tailscale-ipn.exe";
    DWORD pid = 0, n = MAX_PATH;
    (void)GetWindowThreadProcessId(owner, &pid);
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    bool ok = p && QueryFullProcessImageNameW(p, 0, path, &n) && n >= ARRAYSIZE(k_end) - 1 && _wcsicmp(path + n - (ARRAYSIZE(k_end) - 1), k_end) == 0;
    if (p) (void)CloseHandle(p);
    return ok;
}

// 1: done, 0: there is no such icon.
static LRESULT apply(const Wire *r) {
    GUID id = r->guid;
    const GUID *guid = (r->flags & NIF_GUID) && !no_guid(&id) ? &id : NULL;
    HWND owner = handle(r->hwnd);
    uint8_t *px = NULL;
    uint32_t w = 0, h = 0;
    if (r->what <= NIM_MODIFY && (r->flags & NIF_ICON) && r->hicon) px = picture((HICON)handle(r->hicon), &w, &h);
    bool news = false;
    LRESULT ok = 1;
    AcquireSRWLockExclusive(&g_mu);
    int at = find(guid, owner, r->uid);
    if (r->what == NIM_ADD && at < 0 && g_count < MAX_ICONS) {
        at = (int)g_count++;
        g_icons[at].pub.id = g_next_id++;
        g_icons[at].owner = owner;
        g_icons[at].uid = r->uid;
        if (guid) g_icons[at].guid = *guid;
        g_icons[at].pub.tail = of_tailscale(owner);
        news = true;
    }
    if (at < 0) ok = 0;
    else if (r->what == NIM_DELETE) { remove_at((uint32_t)at); news = true; }
    else if (r->what == NIM_SETVERSION) g_icons[at].version = r->version;
    else if (r->what <= NIM_MODIFY) {
        Icon *o = &g_icons[at];
        // Named by GUID, a program may leave its window out of later requests.
        if (r->hwnd) { o->owner = owner; o->uid = r->uid; }
        if (r->flags & NIF_MESSAGE) o->callback = r->callback;
        if ((r->flags & NIF_TIP) && wcsncmp(o->tip, r->tip, 127) != 0) {
            memcpy(o->tip, r->tip, sizeof o->tip);
            o->tip[127] = 0;
            news = true;
        }
        if ((r->flags & NIF_STATE) && (r->mask & NIS_HIDDEN)) {
            bool hide = (r->state & NIS_HIDDEN) != 0;
            news |= hide != o->hidden;
            o->hidden = hide;
        }
        if (px && !(o->px && o->pub.w == w && o->pub.h == h && memcmp(o->px, px, (size_t)w * h * 4u) == 0)) {
            uint8_t *old = o->px;
            o->px = px;
            px = old;
            o->pub.w = w;
            o->pub.h = h;
            o->pub.rev++;
            news = true;
        }
    }
    ReleaseSRWLockExclusive(&g_mu);
    free(px);
    if (news) changed();
    return ok;
}

// Where is my icon? Asked twice, for the corner and for the size, usually to place a menu.
static bool whereabouts(const void *data, size_t n, LRESULT *out) {
    Where q;
    if (n < sizeof q) return false;
    memcpy(&q, data, sizeof q);
    if (q.signature != SIGNATURE || (q.what != 1 && q.what != 2)) return false;
    AcquireSRWLockShared(&g_mu);
    bool same = g_clicked.any && (no_guid(&q.guid) ? (g_clicked.owner == handle(q.hwnd) && g_clicked.uid == q.uid) : IsEqualGUID(&q.guid, &g_clicked.guid));
    RECT p = g_clicked.place;
    ReleaseSRWLockShared(&g_mu);
    if (same) *out = q.what == 1 ? MAKELONG(p.left, p.top) : MAKELONG(p.right - p.left, p.bottom - p.top);
    return same;
}

// Programs find the window with the list of tasks through the first taskbar. Lend out the real one.
static void lend_tasks(HWND me) {
    HWND h = next_bar(me);
    HANDLE real = h ? GetPropW(h, L"TaskbandHWND") : NULL;
    g_taskband = (HWND)real;
    if (real == GetPropW(me, L"TaskbandHWND")) return;
    if (real) (void)SetPropW(me, L"TaskbandHWND", real);
    else (void)RemovePropW(me, L"TaskbandHWND");
}

static void look_after(HWND me) {
    HWND first = FindWindowW(CLASS, NULL);
    bool lost = first != me;
    if (lost) (void)SetWindowPos(me, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    // Another shell may want the front as well. While it does, look more often; it hears everything through us.
    UINT pace = lost ? CONTESTED_MS : CALM_MS;
    if (pace != g_pace) { g_pace = pace; (void)SetTimer(me, 1, pace, NULL); }

    // Explorer started again: programs sent it their icons before we were back in front. Ask once more.
    bool explorer_ok = g_explorer && IsWindow(g_explorer);
    HWND e = explorer_ok ? g_explorer : explorer();
    if (e != g_explorer) { g_explorer = e; g_settling = 3; explorer_ok = false; }
    else if (g_settling > 0 && --g_settling == 0 && e) (void)SendNotifyMessageW(HWND_BROADCAST, g_created, 0, 0);

    if (lost || !explorer_ok || !g_taskband || !IsWindow(g_taskband)) lend_tasks(me);

    // Only this thread mutates g_count / g_icons, so check liveness unlocked and lock only to prune.
    bool any_dead = false;
    for (uint32_t i = 0; i < g_count; i++) if (!IsWindow(g_icons[i].owner)) { any_dead = true; break; }
    if (any_dead) {
        bool gone = false;
        AcquireSRWLockExclusive(&g_mu);
        for (uint32_t i = g_count; i-- > 0;) if (!IsWindow(g_icons[i].owner)) { remove_at(i); gone = true; }
        ReleaseSRWLockExclusive(&g_mu);
        if (gone) changed();
    }
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COPYDATA: {
        const COPYDATASTRUCT *c = (const COPYDATASTRUCT *)l;
        if (!c) return 0;
        LRESULT out = 0;
        if (c->dwData == 3 && c->lpData && whereabouts(c->lpData, c->cbData, &out)) return out;
        if (c->dwData == 0) return pass_on_appbar(h, w, c);
        out = pass_on(h, m, w, l);
        // The icon may be known to only one of us, so our own answer counts.
        if (c->dwData == 1 && c->lpData && c->cbData >= offsetof(Wire, guid) + sizeof(GUID)) {
            Wire r = { 0 };
            memcpy(&r, c->lpData, c->cbData < sizeof r ? c->cbData : sizeof r);
            if (r.signature == SIGNATURE && r.what <= NIM_SETVERSION && r.what != NIM_SETFOCUS) out = apply(&r);
        }
        return out;
    }
    case WM_TIMER: look_after(h); return 0;
    default: return m >= WM_USER ? pass_on(h, m, w, l) : DefWindowProcW(h, m, w, l);
    }
}

static DWORD WINAPI run(void *arg) {
    (void)arg;
    HINSTANCE me = GetModuleHandleW(NULL);
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = me, .lpszClassName = CLASS };
    (void)RegisterClassW(&wc);
    g_created = RegisterWindowMessageW(L"TaskbarCreated");
    g_explorer = explorer();
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CLASS, NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, me, NULL);
    if (!h) return 1;
    // Programs that run as administrator may talk to us too.
    (void)ChangeWindowMessageFilterEx(h, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    lend_tasks(h);
    (void)SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    g_pace = CALM_MS;
    (void)SetTimer(h, 1, g_pace, NULL);
    // Programs answer this by sending their icons again.
    (void)SendNotifyMessageW(HWND_BROADCAST, g_created, 0, 0);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}

void bar_tray_start(void) {
    (void)bar_spawn(run, NULL, 256);
}

// ---- For the Blood side ----

// Icons to show, in order. False past the last one.
uint32_t bar_tray_at(uint64_t want, BarIcon *out) {
    uint32_t found = 0;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; i < g_count && !found; i++) {
        const Icon *o = &g_icons[i];
        if (o->hidden || !o->px || of_windows(&o->guid)) continue;
        if (want-- == 0) { *out = o->pub; found = 1; }
    }
    ReleaseSRWLockShared(&g_mu);
    return found;
}

static const Icon *by_id(uint32_t id) {
    for (uint32_t i = 0; i < g_count; i++) if (g_icons[i].pub.id == id) return &g_icons[i];
    return NULL;
}

size_t bar_tray_pixels(uint32_t id, uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    const Icon *o = by_id(id);
    size_t n = o && o->px ? (size_t)o->pub.w * o->pub.h * 4u : 0;
    if (n > cap) n = 0;
    if (n) memcpy(out, o->px, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}

// The first line of the tooltip.
size_t bar_tray_tip(uint32_t id, uint8_t *out, size_t cap) {
    wchar_t tip[128] = L"";
    AcquireSRWLockShared(&g_mu);
    const Icon *o = by_id(id);
    if (o) memcpy(tip, o->tip, sizeof tip);
    ReleaseSRWLockShared(&g_mu);
    int n = (int)wcscspn(tip, L"\r\n");
    int len = n > 0 ? WideCharToMultiByte(CP_UTF8, 0, tip, n, (char *)out, (int)(cap < 4096 ? cap : 4096), NULL, NULL) : 0;
    return len > 0 ? (size_t)len : 0;
}

// button: 0 left, 1 right, 2 middle. (x, y): where in the icon, whose size is w by h, all in points.
void bar_tray_click(uint32_t id, uint32_t button, uint32_t again, float x, float y, float w, float h) {
    POINT at;
    if (!GetCursorPos(&at)) at = (POINT){ 0, 0 };
    float k = (float)GetDpiForWindow(WindowFromPoint(at)) / 96.0f;
    if (!(k >= 0.5f)) k = 1.0f;
    AcquireSRWLockExclusive(&g_mu);
    const Icon *o = by_id(id);
    HWND owner = o ? o->owner : NULL;
    uint32_t uid = o ? o->uid : 0, callback = o ? o->callback : 0, version = o ? o->version : 0;
    if (o) {
        LONG left = at.x - (LONG)(x * k), top = at.y - (LONG)(y * k);
        g_clicked.owner = owner;
        g_clicked.uid = uid;
        g_clicked.guid = o->guid;
        g_clicked.place = (RECT){ left, top, left + (LONG)(w * k), top + (LONG)(h * k) };
        g_clicked.any = true;
    }
    ReleaseSRWLockExclusive(&g_mu);
    if (!callback || !IsWindow(owner)) return;
    DWORD pid = 0;
    (void)GetWindowThreadProcessId(owner, &pid);
    (void)AllowSetForegroundWindow(pid);           // So that its menu can come to the front
    bool modern = version >= 4;
    WPARAM wp = modern ? (WPARAM)MAKELONG(at.x, at.y) : (WPARAM)uid;
#define TELL(msg) (void)SendNotifyMessageW(owner, callback, wp, modern ? (LPARAM)MAKELONG((msg), uid) : (LPARAM)(msg))
    TELL(WM_MOUSEMOVE);
    if (button == 0 && again) { TELL(WM_LBUTTONDBLCLK); TELL(WM_LBUTTONUP); }
    else if (button == 0) { TELL(WM_LBUTTONDOWN); TELL(WM_LBUTTONUP); if (version >= 3) TELL(NIN_SELECT); }
    else if (button == 1) { TELL(WM_RBUTTONDOWN); TELL(WM_RBUTTONUP); if (version >= 3) TELL(WM_CONTEXTMENU); }
    else { TELL(WM_MBUTTONDOWN); TELL(WM_MBUTTONUP); }
#undef TELL
}
