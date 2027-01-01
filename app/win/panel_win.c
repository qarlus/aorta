// What an open panel needs from Windows: room, the keyboard, and a few one-shot actions.
#include "bar_win.h"
#include <shellapi.h>
#include <shlobj.h>
#include <powrprof.h>
#include <stdio.h>

// In Blood's Windows shell (pkg/ui/win/shell_win.c).
extern uint64_t blood_ui_win_set_layer_frame(uint64_t host, int32_t x, int32_t y, uint32_t w_pt, uint32_t h_pt);
extern uint64_t blood_ui_win_hwnd(uint64_t host);
extern void blood_ui_glass(const uint32_t *rgb, int sw, int sh, int bottom, int lift);

bool bar_spawn(LPTHREAD_START_ROUTINE f, void *arg, uint32_t stack_kb) {
    HANDLE t = CreateThread(NULL, stack_kb * 1024, f, arg, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (t) (void)CloseHandle(t);
    return t != NULL;
}

static HWND g_me, g_before;
static volatile LONG g_left, g_front_rev;
static bool g_open, g_under;
static volatile LONG g_hold;
enum { LOW = 60, TALL = 830, WIDEST = 2900 };      // Points. The tallest Start below the bar, and its shadow

bool bar_panel_open(void) { return g_open; }
bool bar_under(void) { return g_under; }
uint32_t bar_is_under(void) { return g_under; }
HWND bar_window(void) { return g_me; }
void bar_hold(bool on) { (void)InterlockedExchange(&g_hold, on); }

// A window came to the front. Runs on the UI thread, between messages.
static void CALLBACK fronted(HWINEVENTHOOK hook, DWORD ev, HWND h, LONG obj, LONG kid, DWORD tid, DWORD ms) {
    (void)hook; (void)ev; (void)obj; (void)kid; (void)tid; (void)ms;
    if (g_open && h != g_me && !g_hold) { g_open = false; g_left = 1; }
    InterlockedIncrement(&g_front_rev);
    bar_changed();
}
// A click for one of our menus on the desktop never gets there, so what is in front may stay the same.
static void CALLBACK menu_came(HWINEVENTHOOK hook, DWORD ev, HWND h, LONG obj, LONG kid, DWORD tid, DWORD ms) {
    wchar_t name[16];
    if (g_open && GetClassNameW(h, name, ARRAYSIZE(name)) && wcscmp(name, L"AortaMenu") == 0) fronted(hook, ev, h, obj, kid, tid, ms);
}

void bar_front_start(void) {
    (void)SetWinEventHook(EVENT_SYSTEM_MENUPOPUPSTART, EVENT_SYSTEM_MENUPOPUPSTART, NULL, menu_came, 0, 0, WINEVENT_OUTOFCONTEXT);
    (void)SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, fronted, 0, 0, WINEVENT_OUTOFCONTEXT);
}
uint32_t bar_front_rev(void) { return (uint32_t)g_front_rev; }

// True once after another window took the front while a panel was open.
uint32_t bar_left(void) { return InterlockedExchange(&g_left, 0) != 0; }

void bar_host(uint64_t host) { g_me = (HWND)(uintptr_t)blood_ui_win_hwnd(host); }

// Hands back the pages Windows' heaps hold on to although nothing is in them.
void bar_tidy(void) {
    HEAP_OPTIMIZE_RESOURCES_INFORMATION all = { HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0 };
    (void)HeapSetInformation(NULL, HeapOptimizeResources, &all, sizeof all);
}
// Puts the window at its edge of the main screen, in the middle, with room for a panel or not. Says how wide it is, in
// points. Called every turn, so that a screen that changes its size or scale is followed too.
float bar_frame(uint64_t host, uint32_t tall) {
    static int was[4] = { -1, -1, -1, -1 };
    HWND me = (HWND)(uintptr_t)blood_ui_win_hwnd(host);
    if (!me) return 0;
    g_me = me;
    UINT dpi = GetDpiForWindow(me);
    float scale = dpi ? (float)dpi / 96.0f : 1.0f;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int w = (int)((float)sw / scale), h = tall ? TALL : LOW, most = (int)((float)sh / scale);
    if (w > WIDEST) w = WIDEST;
    if (h > most) h = most;
    int pw = (int)((float)w * scale + 0.5f), ph = (int)((float)h * scale + 0.5f), off = (int)(bar_slide() * (float)bar_room() * scale + 0.5f);
    int now[4] = { (sw - pw) / 2, bar_bottom() ? sh - ph - bar_lift() + off : -off, w, h };
    static int lay[4];
    int under[4] = { sw, sh, (int)bar_bottom(), bar_lift() };
    if (memcmp(under, lay, sizeof lay) != 0) { memcpy(lay, under, sizeof lay); blood_ui_glass(NULL, sw, sh, under[2], under[3]); }
    if (bar_update_after()) now[1] = -20000;      // Not our turn yet
    if (memcmp(now, was, sizeof now) == 0) return (float)w;
    bool same_size = now[2] == was[2] && now[3] == was[3];
    if (blood_ui_win_set_layer_frame(host, now[0], now[1], (uint32_t)w, (uint32_t)h) == 0) return (float)w;
    // Nothing new to paint: only the window moves.
    if (same_size) (void)SetWindowPos(me, NULL, now[0], now[1], 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    memcpy(was, now, sizeof was);
    return (float)w;
}

// An open panel takes the keyboard; a closed one gives it back to whoever had it.
void bar_keyboard(uint32_t on) {
    if (!g_me) return;
    LONG_PTR ex = GetWindowLongPtrW(g_me, GWL_EXSTYLE);
    // `fronted` may have closed it already. Even then a click on the bar must not take the keyboard from the window in use.
    if (!on && !(ex & WS_EX_NOACTIVATE)) (void)SetWindowLongPtrW(g_me, GWL_EXSTYLE, ex |= WS_EX_NOACTIVATE);
    if (g_open == (on != 0)) return;
    g_open = on != 0;
    g_left = 0;
    if (on) {
        g_before = GetForegroundWindow();
        bar_come();
        if (g_under) { g_under = false; (void)SetWindowPos(g_me, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
        // Windows lets whoever sent the last input choose what is in front. After a key that is not us.
        INPUT nothing = { .type = INPUT_MOUSE };
        (void)SendInput(1, &nothing, sizeof nothing);
        (void)SetWindowLongPtrW(g_me, GWL_EXSTYLE, ex & ~(LONG_PTR)WS_EX_NOACTIVATE);
        (void)SetForegroundWindow(g_me);
        (void)SetFocus(g_me);
    } else {
        if (GetForegroundWindow() == g_me && g_before && g_before != g_me && IsWindow(g_before)) (void)SetForegroundWindow(g_before);
    }
}

typedef struct { float used, total; } Share;
// Memory, then the Windows drive, both in GB.
void bar_shares(Share out[2]) {
    MEMORYSTATUSEX m = { .dwLength = sizeof m };
    ULARGE_INTEGER all = { 0 }, left = { 0 };
    if (GlobalMemoryStatusEx(&m)) out[0] = (Share){ (float)((double)(m.ullTotalPhys - m.ullAvailPhys) / 1073741824.0), (float)((double)m.ullTotalPhys / 1073741824.0) };
    if (GetDiskFreeSpaceExW(L"C:\\", NULL, &all, &left)) out[1] = (Share){ (float)((double)(all.QuadPart - left.QuadPart) / 1073741824.0), (float)((double)all.QuadPart / 1073741824.0) };
}

static const wchar_t k_look[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
uint32_t bar_dark(void) {
    DWORD light = 1, n = sizeof light;
    (void)RegGetValueW(HKEY_CURRENT_USER, k_look, L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &n);
    return light == 0;
}

// ---- Actions, each on a thread of its own: starting a program can take a moment. ----

enum { DO_DARK = 100, DO_LOCK, DO_SLEEP, DO_RESTART, DO_OFF, DO_FOLDER };
static const wchar_t *const k_open[] = {
    L"ms-availablenetworks:", L"ms-settings:sound", L"ms-settings:bluetooth", L"ms-settings:display", L"ms-screenclip:",
    L"ms-settings:powersleep", L"ms-settings:", L"ms-settings:nightlight", L"taskmgr.exe", L"ms-settings:dateandtime",
    L"https://github.com/qarlus/aorta", L"ms-settings:privacy-location", L"ms-settings:network-wifi",
    L"ms-settings:notifications",
};

static DWORD WINAPI act(void *arg) {
    size_t what = (size_t)arg;
    if (what < sizeof k_open / sizeof k_open[0]) {
        (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        (void)ShellExecuteW(NULL, L"open", k_open[what], NULL, NULL, SW_SHOWNORMAL);
        CoUninitialize();
    } else if (what == DO_DARK) {
        DWORD light = bar_dark();
        (void)RegSetKeyValueW(HKEY_CURRENT_USER, k_look, L"AppsUseLightTheme", REG_DWORD, &light, sizeof light);
        (void)RegSetKeyValueW(HKEY_CURRENT_USER, k_look, L"SystemUsesLightTheme", REG_DWORD, &light, sizeof light);
        DWORD_PTR r;
        (void)SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet", SMTO_ABORTIFHUNG, 200, &r);
        bar_changed();
    } else if (what == DO_LOCK) {
        (void)LockWorkStation();
    } else if (what == DO_SLEEP) {
        (void)SetSuspendState(FALSE, FALSE, FALSE);
    } else if (what == DO_RESTART || what == DO_OFF) {
        // Programs with unsaved work may still object.
        (void)ShellExecuteW(NULL, NULL, L"shutdown.exe", what == DO_OFF ? L"/s /t 0" : L"/r /t 0", NULL, SW_HIDE);
    } else if (what == DO_FOLDER) {
        wchar_t dir[MAX_PATH + 40];
        if (bar_data_path(L"", dir, true)) (void)ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
    }
    return 0;
}
void bar_do(uint32_t what) {
    char t[12];
    int n = sprintf_s(t, sizeof t, "%u", what);
    if (n > 0 && bar_noted("do", (const uint8_t *)t, (size_t)n)) return;
    (void)bar_spawn(act, (void *)(size_t)what, 256);
}

// ---- The files Blood reads and writes: text, so they can be read and changed without the bar. ----

static const wchar_t *const k_files[] = { L"to-do.txt", L"calendar.txt", L"order.txt", L"settings.txt", L"weather.txt", L"start.txt", L"tasks.txt", L"passwords.txt" };

bool bar_data_path(const wchar_t *file, wchar_t out[MAX_PATH + 40], bool make) {
    // AORTA_DATA: another folder, for tests.
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"AORTA_DATA", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH - 12);
        if (n == 0 || n >= MAX_PATH - 12) return false;
        wcscat_s(dir, MAX_PATH, L"\\Aorta");
    }
    if (make) (void)CreateDirectoryW(dir, NULL);
    return swprintf_s(out, MAX_PATH + 40, L"%s\\%s", dir, file) > 0;
}
// Written beside the old file first, so a crash never leaves half of one.
void bar_write(const wchar_t *path, const void *text, size_t len) {
    wchar_t next[MAX_PATH + 48];
    DWORD n = 0;
    if (swprintf_s(next, MAX_PATH + 48, L"%s.new", path) <= 0) return;
    HANDLE f = CreateFileW(next, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    bool ok = WriteFile(f, text, (DWORD)len, &n, NULL) && n == len;
    (void)CloseHandle(f);
    if (ok) (void)MoveFileExW(next, path, MOVEFILE_REPLACE_EXISTING);
}
void *bar_whole(const wchar_t *path, uint32_t most, DWORD *n) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    *n = 0;
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size;
    uint8_t *b = GetFileSizeEx(f, &size) && size.QuadPart >= 0 && size.QuadPart < (LONGLONG)most ? malloc((size_t)size.QuadPart + 1) : NULL;
    if (b && !ReadFile(f, b, (DWORD)size.QuadPart, n, NULL)) { free(b); b = NULL; *n = 0; }
    if (b) b[*n] = 0;
    (void)CloseHandle(f);
    return b;
}
void bar_utf8(const wchar_t *t, char *out, int cap) {
    int n = (int)wcslen(t), m = 0;
    if (n >= cap) n = cap - 1;                    // A letter takes at least a byte
    while (n > 0 && WideCharToMultiByte(CP_UTF8, 0, t, n, NULL, 0, NULL, NULL) >= cap) n--;
    if (n > 0 && t[n - 1] >= 0xD800 && t[n - 1] < 0xDC00) n--;
    if (n > 0) m = WideCharToMultiByte(CP_UTF8, 0, t, n, out, cap - 1, NULL, NULL);
    out[m > 0 ? m : 0] = 0;
}
size_t bar_load(uint32_t which, uint8_t *out, size_t cap) {
    wchar_t path[MAX_PATH + 40];
    DWORD n = 0;
    if (which >= ARRAYSIZE(k_files) || !bar_data_path(k_files[which], path, false)) return 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(f, out, (DWORD)cap, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    return n;
}
void bar_save(uint32_t which, const uint8_t *text, size_t len) {
    wchar_t path[MAX_PATH + 40];
    if (which < ARRAYSIZE(k_files) && bar_data_path(k_files[which], path, true)) bar_write(path, text, len);
}

// A program that fills the whole screen goes over the bar; anything else goes under it.
void bar_make_way(void) {
    HWND h = GetForegroundWindow();
    RECT r;
    MONITORINFO m = { .cbSize = sizeof m };
    wchar_t c[64] = L"";
    if (!g_me || h == g_me) return;
    bool full = false;
    if (h && IsWindowVisible(h) && GetWindowRect(h, &r) && GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &m) && (m.dwFlags & MONITORINFOF_PRIMARY)) {
        LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE), ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        (void)GetClassNameW(h, c, 64);
        bool shell = wcscmp(c, L"Progman") == 0 || wcscmp(c, L"WorkerW") == 0 || wcscmp(c, L"Shell_TrayWnd") == 0 || wcscmp(c, L"XamlExplorerHostIslandWindow") == 0
            || wcscmp(c, L"Windows.UI.Core.CoreWindow") == 0 || wcscmp(c, L"ForegroundStaging") == 0 || wcscmp(c, L"MultitaskingViewFrame") == 0;
        // While the taskbar hides itself a maximised window is as large as the screen too, but keeps its frame.
        bool framed = (IsZoomed(h) && (st & (WS_THICKFRAME | WS_CAPTION))) || ((st & WS_THICKFRAME) && !(st & WS_POPUP));
        full = !shell && !framed && !(ex & (WS_EX_NOACTIVATE | WS_EX_TRANSPARENT))
            && r.left <= m.rcMonitor.left && r.top <= m.rcMonitor.top && r.right >= m.rcMonitor.right && r.bottom >= m.rcMonitor.bottom;
    }
    if (full == g_under) return;
    g_under = full;
    (void)SetWindowPos(g_me, full ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}
