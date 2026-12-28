// The bar's place on the desktop: room for it at the edge of the screen, the Windows taskbar out of sight while the bar
// stands in for it, and starting with Windows.
// Before anything is hidden, what it was like goes into a file. As long as that file is there the taskbar is ours to give
// back: when the bar ends, by the guard (this program again, waiting for the bar to end in whatever way), or at the next start.
// After Smooth (GPL-3.0): crates/platform/src/taskbar.rs and crates/shell/src/guard.rs.
#include "bar_win.h"
#include <shellapi.h>
#include <stdio.h>

#ifndef TASKBAR                                   // Tests put windows of their own here.
#define TASKBAR L"Shell_TrayWnd"
#define TASKBARS L"Shell_SecondaryTrayWnd"
#define TASKBAR_OWNER L"\\explorer.exe"
#define APPBAR SHAppBarMessage
#endif

enum { ROOM = 54, WM_EDGE = WM_APP + 1, WM_REPLACE };
static HWND g_edge;                               // Holds the room; its messages are this thread's.
static volatile LONG g_on, g_returned;            // On: we stand in for the taskbar.
static bool g_room;
static UINT g_reborn;

// ---- Files ----

static bool note_path(wchar_t out[MAX_PATH + 40], bool make) { return bar_data_path(L"taskbar.txt", out, make); }
static int first_number(const wchar_t *path) {    // -1: no such file
    char t[16] = "";
    DWORD n = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (!ReadFile(f, t, sizeof t - 1, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    t[n] = 0;
    return t[0] >= '0' && t[0] <= '9' ? atoi(t) : ABS_ALWAYSONTOP;
}
static int noted(void) { wchar_t p[MAX_PATH + 40]; return note_path(p, false) ? first_number(p) : -1; }
// While Smooth stands in for the taskbar it is not ours to touch.
static bool smooth_has_it(void) {
    wchar_t dir[MAX_PATH], p[MAX_PATH + 40];
    DWORD n = GetEnvironmentVariableW(L"SMOOTH_NOTE", dir, MAX_PATH); // For tests
    if (n && n < MAX_PATH) return first_number(dir) >= 0;
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    return n && n < MAX_PATH && swprintf_s(p, MAX_PATH + 40, L"%s\\Smooth\\taskbar.txt", dir) > 0 && first_number(p) >= 0;
}

// ---- The taskbar ----

// Explorer's own. Our host for tray icons has the same class and must be left alone.
static int taskbars(HWND out[16]) {
    static const wchar_t *const k[] = { TASKBAR, TASKBARS };
    int n = 0;
    for (int i = 0; i < 2; i++) for (HWND h = NULL; (h = FindWindowExW(NULL, h, k[i], NULL)) != NULL && n < 16;) {
        wchar_t path[MAX_PATH] = L"";
        DWORD pid = 0, len = MAX_PATH;
        (void)GetWindowThreadProcessId(h, &pid);
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!p) continue;
        bool ok = QueryFullProcessImageNameW(p, 0, path, &len) && len >= wcslen(TASKBAR_OWNER) && _wcsicmp(path + len - wcslen(TASKBAR_OWNER), TASKBAR_OWNER) == 0;
        (void)CloseHandle(p);
        if (ok) out[n++] = h;
    }
    return n;
}
static UINT state(void) { APPBARDATA d = { .cbSize = sizeof d }; return (UINT)APPBAR(ABM_GETSTATE, &d); }
static void set_state(UINT to) {
    HWND all[16];
    if (taskbars(all) == 0) return;
    APPBARDATA d = { .cbSize = sizeof d, .hWnd = all[0], .lParam = (LPARAM)to };
    (void)APPBAR(ABM_SETSTATE, &d);
}
static void cover(void) {
    HWND all[16];
    if (g_returned || noted() < 0) return;
    // Not waiting: if Explorer hangs, the bar must not hang with it.
    for (int i = taskbars(all); i-- > 0;) if (IsWindowVisible(all[i])) (void)ShowWindowAsync(all[i], SW_HIDE);
}
static void restore(void) {
    wchar_t path[MAX_PATH + 40];
    HWND all[16];
    int was = noted(), n = taskbars(all);
    if (was < 0 || n == 0) return;                // Without Explorer the note stays, for later.
    (void)InterlockedExchange(&g_returned, 1);
    for (int i = 0; i < n; i++) (void)ShowWindowAsync(all[i], SW_SHOWNA);
    set_state((UINT)was);
    if (note_path(path, false)) (void)DeleteFileW(path);
    for (int i = 0; i < n; i++) (void)ShowWindowAsync(all[i], SW_SHOWNA);
}
// One that hides itself can come back stuck in view until the pointer passes over it.
static void settle(void) {
    HWND all[16];
    UINT now = state();
    if (!(now & ABS_AUTOHIDE) || noted() >= 0) return;
    for (int i = taskbars(all); i-- > 0;) {
        RECT r, in;
        POINT p;
        MONITORINFO m = { .cbSize = sizeof m };
        if (!IsWindowVisible(all[i]) || !GetWindowRect(all[i], &r) || !GetMonitorInfoW(MonitorFromWindow(all[i], MONITOR_DEFAULTTONEAREST), &m) || !GetCursorPos(&p)) continue;
        if (!IntersectRect(&in, &r, &m.rcMonitor) || PtInRect(&r, p)) continue;
        if ((int64_t)(in.right - in.left) * (in.bottom - in.top) * 2 <= (int64_t)(r.right - r.left) * (r.bottom - r.top)) continue;
        set_state(ABS_ALWAYSONTOP);
        set_state(now);
        return;
    }
}

// ---- The guard ----

// Each data folder has its own copy of the bar.
static HANDLE g_only;
static bool only_name(wchar_t out[64]) {
    wchar_t p[MAX_PATH + 40];
    uint64_t x = 14695981039346656037uLL;
    if (!note_path(p, false)) return false;
    (void)CharLowerW(p);
    for (const wchar_t *c = p; *c; c++) x = (x ^ *c) * 1099511628211uLL;
    return swprintf_s(out, 64, L"Local\\Valance-%016llx", (unsigned long long)x) > 0;
}
static bool running(void) {
    wchar_t name[64];
    HANDLE m = only_name(name) ? OpenMutexW(SYNCHRONIZE, FALSE, name) : NULL;
    if (m) (void)CloseHandle(m);
    return m != NULL;
}
static void again(const wchar_t *args) {
    wchar_t exe[MAX_PATH], line[MAX_PATH + 80];
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH || swprintf_s(line, MAX_PATH + 80, L"\"%s\" %s", exe, args) <= 0) return;
    if (!CreateProcessW(exe, line, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP | DETACHED_PROCESS, NULL, NULL, &si, &pi)) return;
    (void)CloseHandle(pi.hThread);
    (void)CloseHandle(pi.hProcess);
}
static void start_guard(void) {
    static bool there;
    wchar_t a[64];
    if (there) return;
    there = true;
    if (swprintf_s(a, 64, L"--watch %lu%s", GetCurrentProcessId(), bar_bottom() ? L" --bottom" : L"") > 0) again(a);
}
static void guard(DWORD pid) {
    DWORD code = 0;
    ULONGLONG from = GetTickCount64();
    HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) {
        (void)SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); // Next to nothing while it waits
        (void)WaitForSingleObject(p, INFINITE);
        (void)GetExitCodeProcess(p, &code);
        (void)CloseHandle(p);
    }
    // The next copy may be there already. It looks after the taskbar itself.
    if (!running()) restore();
    Sleep(2000);
    settle();
    // Back after a crash, but not in circles, and not when somebody ended it on purpose.
    if ((code == 0x65 || code >= 0xC0000000u) && GetTickCount64() - from > 60000 && !running()) { again(bar_bottom() ? L"--bottom" : L""); return; }
    // Explorer may be down itself, or just starting.
    for (int i = 0; i < 600 && noted() >= 0 && !running(); i++) {
        Sleep(1000);
        restore();
        if (noted() < 0) { Sleep(2000); settle(); }
    }
}
// Called first of all. Not 0: this copy isn't the bar, and what it was for is done.
uint32_t bar_helper(void) {
    const wchar_t *line = GetCommandLineW(), *a;
    wchar_t next[64], name[64];
    // The guard is started by a copy that ends at once. So it belongs to nobody, and "End process tree" doesn't reach it.
    if ((a = wcsstr(line, L"--watch ")) != NULL) {
        if (swprintf_s(next, 64, L"--guard %lu%s", wcstoul(a + 8, NULL, 10), bar_bottom() ? L" --bottom" : L"") > 0) again(next);
        return 1;
    }
    if ((a = wcsstr(line, L"--guard ")) != NULL) { guard(wcstoul(a + 8, NULL, 10)); return 1; }
    if (!only_name(name)) return 0;
    g_only = CreateMutexW(NULL, FALSE, name);
    return g_only && GetLastError() == ERROR_ALREADY_EXISTS;
}

// ---- The room at the edge ----

static void set_room(void) {
    MONITORINFO m = { .cbSize = sizeof m };
    POINT zero = { 0, 0 };
    UINT dpi = GetDpiForSystem();
    if (!g_room || !GetMonitorInfoW(MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY), &m)) return;
    APPBARDATA d = { .cbSize = sizeof d, .hWnd = g_edge, .uEdge = bar_bottom() ? ABE_BOTTOM : ABE_TOP, .rc = m.rcMonitor };
    int h = MulDiv(ROOM, (int)(dpi ? dpi : 96), 96);
    if (bar_bottom()) d.rc.top = d.rc.bottom - h; else d.rc.bottom = d.rc.top + h;
    (void)APPBAR(ABM_SETPOS, &d);
}
static void take_room(bool on) {
    APPBARDATA d = { .cbSize = sizeof d, .hWnd = g_edge, .uCallbackMessage = WM_EDGE };
    if (on == g_room) return;
    (void)APPBAR(on ? ABM_NEW : ABM_REMOVE, &d);
    g_room = on;
    set_room();
}

static void CALLBACK shown(HWINEVENTHOOK k, DWORD e, HWND h, LONG o, LONG c, DWORD t, DWORD ms);
// Only what Explorer shows is of interest, and only while its taskbar is meant to stay away.
static void hear_explorer(void) {
    static HWINEVENTHOOK hook;
    HWND all[16];
    DWORD pid = 0;
    if (hook) { (void)UnhookWinEvent(hook); hook = NULL; }
    if (!g_on || taskbars(all) == 0) return;
    (void)GetWindowThreadProcessId(all[0], &pid);
    hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, NULL, shown, pid, 0, WINEVENT_OUTOFCONTEXT);
}

static void replace(bool on) {
    wchar_t path[MAX_PATH + 40];
    char t[8];
    if (on) {
        if (smooth_has_it()) return;
        if (noted() < 0) {                        // Else a copy that crashed has left it; what it wrote still counts.
            int n = sprintf_s(t, sizeof t, "%u", state());
            if (n <= 0 || !note_path(path, true)) return;
            bar_write(path, t, (size_t)n);
            if (noted() < 0) return;              // Nothing is hidden that couldn't be brought back.
        }
        start_guard();
        (void)InterlockedExchange(&g_returned, 0);
        (void)InterlockedExchange(&g_on, 1);
        hear_explorer();
        cover();
        set_state(ABS_AUTOHIDE);
        cover();
        take_room(true);
    } else {
        (void)InterlockedExchange(&g_on, 0);
        hear_explorer();
        take_room(false);
        restore();
    }
}

static void CALLBACK shown(HWINEVENTHOOK k, DWORD e, HWND h, LONG o, LONG c, DWORD t, DWORD ms) {
    (void)k; (void)e; (void)c; (void)t; (void)ms;
    wchar_t name[40];
    if (o != OBJID_WINDOW || !g_on || !h || !GetClassNameW(h, name, 40)) return;
    if (wcscmp(name, TASKBAR) == 0 || wcscmp(name, TASKBARS) == 0) cover();
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_REPLACE) { replace(w != 0); bar_changed(); return 0; }
    if (m == WM_EDGE && w == ABN_POSCHANGED) { set_room(); return 0; }
    if (m == WM_DISPLAYCHANGE) { set_room(); return 0; }
    if (m == g_reborn && g_reborn && g_on) {      // Explorer has started again and knows nothing of what was.
        hear_explorer();
        cover();
        set_state(ABS_AUTOHIDE);
        cover();
        g_room = false;
        take_room(true);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI run(void *arg) {
    wchar_t p[MAX_PATH + 40];
    (void)arg;
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"ValanceEdge" };
    (void)RegisterClassW(&wc);
    g_reborn = RegisterWindowMessageW(L"TaskbarCreated");
    g_edge = CreateWindowExW(WS_EX_TOOLWINDOW, L"ValanceEdge", NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (!g_edge) return 1;
    bool want = bar_data_path(L"replace.txt", p, false) && first_number(p) == 1;
    if (want) replace(true);
    else if (noted() >= 0) restore();             // Left behind by a copy that no guard looked after
    bar_changed();
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}
void bar_desk_start(void) {
    HANDLE t = CreateThread(NULL, 256 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (t) (void)CloseHandle(t);
}

// ---- For the Blood side ----

// 0: the taskbar is there. 1: we stand in for it. 2: Smooth does, so we can't.
uint32_t bar_replacing(void) { return g_on ? 1u : smooth_has_it() ? 2u : 0u; }
void bar_replace(uint32_t on) {
    wchar_t p[MAX_PATH + 40];
    if (on && smooth_has_it()) return;
    if (bar_data_path(L"replace.txt", p, true)) bar_write(p, on ? "1" : "0", 1);
    (void)PostMessageW(g_edge, WM_REPLACE, on, 0);
}
// The bar is about to end. Gives everything back, but doesn't wait long for it: the guard does the rest.
void bar_leave(void) {
    if (!g_on || !g_edge) return;
    DWORD_PTR r;
    (void)SendMessageTimeoutW(g_edge, WM_REPLACE, 0, 0, SMTO_ABORTIFHUNG, 1500, &r);
}

static const wchar_t k_run[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static bool run_line(wchar_t out[MAX_PATH + 20]) {
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    return n && n < MAX_PATH && swprintf_s(out, MAX_PATH + 20, L"\"%s\"%s", exe, bar_bottom() ? L" --bottom" : L"") > 0;
}
uint32_t bar_starts(void) {
    wchar_t now[MAX_PATH + 20] = L"", want[MAX_PATH + 20];
    DWORD n = sizeof now;
    return RegGetValueW(HKEY_CURRENT_USER, k_run, L"Valance", RRF_RT_REG_SZ, NULL, now, &n) == 0 && run_line(want) && _wcsicmp(now, want) == 0;
}
void bar_set_starts(uint32_t on) {
    wchar_t want[MAX_PATH + 20];
    if (!on) (void)RegDeleteKeyValueW(HKEY_CURRENT_USER, k_run, L"Valance");
    else if (run_line(want)) (void)RegSetKeyValueW(HKEY_CURRENT_USER, k_run, L"Valance", REG_SZ, want, (DWORD)((wcslen(want) + 1) * sizeof *want));
}
