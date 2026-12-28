// What an open panel needs from Windows: room, the keyboard, and a few one-shot actions.
#include "bar_win.h"
#include <shellapi.h>
#include <shlobj.h>
#include <powrprof.h>
#include <stdio.h>

// In Blood's Windows shell (pkg/ui/win/shell_win.c).
extern uint64_t blood_ui_win_set_layer_frame(uint64_t host, int32_t x, int32_t y, uint32_t w_pt, uint32_t h_pt);
extern uint64_t blood_ui_win_hwnd(uint64_t host);

static HWND g_me, g_before;
static volatile LONG g_left, g_front_rev;
static bool g_open;

// A window came to the front. Runs on the UI thread, between messages.
static void CALLBACK fronted(HWINEVENTHOOK hook, DWORD ev, HWND h, LONG obj, LONG kid, DWORD tid, DWORD ms) {
    (void)hook; (void)ev; (void)obj; (void)kid; (void)tid; (void)ms;
    if (g_open && h != g_me) { g_open = false; g_left = 1; }
    InterlockedIncrement(&g_front_rev);
    bar_changed();
}

void bar_front_start(void) {
    (void)SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, fronted, 0, 0, WINEVENT_OUTOFCONTEXT);
}
uint32_t bar_front_rev(void) { return (uint32_t)g_front_rev; }

// True once after another window took the front while a panel was open.
uint32_t bar_left(void) { return InterlockedExchange(&g_left, 0) != 0; }

void bar_host(uint64_t host) { g_me = (HWND)(uintptr_t)blood_ui_win_hwnd(host); }

// `h` points of height at the chosen edge of the main screen, `w` wide, in the middle.
void bar_frame(uint64_t host, float w, float h, uint32_t bottom) {
    HWND me = (HWND)(uintptr_t)blood_ui_win_hwnd(host);
    if (!me) return;
    g_me = me;
    float scale = (float)GetDpiForWindow(me) / 96.0f;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int pw = (int)(w * scale + 0.5f), ph = (int)(h * scale + 0.5f);
    (void)blood_ui_win_set_layer_frame(host, (sw - pw) / 2, bottom ? sh - ph : 0, (uint32_t)(w + 0.5f), (uint32_t)(h + 0.5f));
}

// An open panel takes the keyboard; a closed one gives it back to whoever had it.
void bar_keyboard(uint32_t on) {
    if (!g_me || g_open == (on != 0)) return;
    LONG_PTR ex = GetWindowLongPtrW(g_me, GWL_EXSTYLE);
    g_open = on != 0;
    g_left = 0;
    if (on) {
        g_before = GetForegroundWindow();
        (void)SetWindowLongPtrW(g_me, GWL_EXSTYLE, ex & ~(LONG_PTR)WS_EX_NOACTIVATE);
        (void)SetForegroundWindow(g_me);
        (void)SetFocus(g_me);
    } else {
        (void)SetWindowLongPtrW(g_me, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE);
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

enum { DO_DARK = 100, DO_LOCK, DO_SLEEP, DO_RESTART, DO_OFF };
static const wchar_t *const k_open[] = {
    L"ms-availablenetworks:", L"ms-settings:sound", L"ms-settings:bluetooth", L"ms-settings:display", L"ms-screenclip:",
    L"ms-settings:powersleep", L"ms-settings:", L"ms-settings:nightlight", L"taskmgr.exe", L"ms-settings:dateandtime",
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
    }
    return 0;
}
void bar_do(uint32_t what) {
    HANDLE h = CreateThread(NULL, 256 * 1024, act, (void *)(size_t)what, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h);
}

// ---- The to-do list: one line of text each, so it can be read without the bar. ----

bool bar_data_path(const wchar_t *file, wchar_t out[MAX_PATH + 40], bool make) {
    // VALANCE_DATA: another folder, for tests.
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"VALANCE_DATA", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH - 12);
        if (n == 0 || n >= MAX_PATH - 12) return false;
        wcscat_s(dir, MAX_PATH, L"\\Valance");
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
size_t bar_load(uint8_t *out, size_t cap) {
    wchar_t path[MAX_PATH + 40];
    DWORD n = 0;
    if (!bar_data_path(L"to-do.txt", path, false)) return 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(f, out, (DWORD)cap, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    return n;
}
void bar_save(const uint8_t *text, size_t len) {
    wchar_t path[MAX_PATH + 40];
    if (bar_data_path(L"to-do.txt", path, true)) bar_write(path, text, len);
}

// A program that fills the whole screen goes over the bar; anything else goes under it.
void bar_make_way(void) {
    static bool under;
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
    if (full == under) return;
    under = full;
    (void)SetWindowPos(g_me, full ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

uint32_t bar_bottom(void) { return wcsstr(GetCommandLineW(), L"--bottom") != NULL; }
