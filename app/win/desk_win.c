// The bar's place on the desktop: room for it at the edge of the screen, the Windows taskbar out of sight while the bar
// stands in for it, and the bar itself out of sight when it isn't used.
// Before anything is hidden, what it was like goes into a file. As long as that file is there the taskbar is ours to give
// back: when the bar ends, by the guard (this program again, waiting for the bar to end in whatever way), or at the next start.
// After Smooth (GPL-3.0): crates/platform/src/taskbar.rs and crates/shell/src/guard.rs.
#include "bar_win.h"
#include <shellapi.h>
#include <stdio.h>
#include <dwmapi.h>
#include <tlhelp32.h>

#ifndef TASKBAR                                   // Tests put windows of their own here.
#define TASKBAR L"Shell_TrayWnd"
#define TASKBARS L"Shell_SecondaryTrayWnd"
#define TASKBAR_OWNER L"\\explorer.exe"
#define APPBAR SHAppBarMessage
#endif

enum { WM_EDGE = WM_APP + 1, WM_PREFS, WM_LEAVE, WM_COME, T_LOOK = 1, LOOK_MS = 150, LINGERS = 4, SLIDE_MS = 190 };
static HWND g_edge;                               // Holds the room; its messages are this thread's.
static volatile LONG g_on, g_returned;            // On: we stand in for the taskbar.
static HWND g_strip;                              // Two pixels at the edge that feel the pointer while the bar is away
static volatile LONG g_slide, g_lift;             // Thousandths; pixels
static bool g_room, g_gone;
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
// Is another program called `name` running for this user?
static bool alive(const wchar_t *name) {
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    DWORD mine = 0, its;
    bool found = false;
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return false;
    (void)ProcessIdToSessionId(GetCurrentProcessId(), &mine);
    for (BOOL ok = Process32FirstW(all, &e); ok && !found; ok = Process32NextW(all, &e)) found = _wcsicmp(e.szExeFile, name) == 0 && ProcessIdToSessionId(e.th32ProcessID, &its) && its == mine;
    (void)CloseHandle(all);
    return found;
}
// What the taskbar was like before Smooth hid it, or -1. The note outlives Smooth when Windows shuts down under it.
static int smooth_noted(void) {
    wchar_t dir[MAX_PATH], p[MAX_PATH + 40];
    DWORD n = GetEnvironmentVariableW(L"SMOOTH_NOTE", dir, MAX_PATH); // For tests
    if (n && n < MAX_PATH) return first_number(dir);
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    return n && n < MAX_PATH && swprintf_s(p, MAX_PATH + 40, L"%s\\Smooth\\taskbar.txt", dir) > 0 ? first_number(p) : -1;
}
// While Smooth stands in for the taskbar it is not ours to touch.
static bool smooth_has_it(void) { return smooth_noted() >= 0 && (GetEnvironmentVariableW(L"SMOOTH_NOTE", NULL, 0) || alive(L"smooth.exe")); }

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
    return swprintf_s(out, 64, L"Local\\Aorta-%016llx", (unsigned long long)x) > 0;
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
// Why a bar has ended when it shouldn't have: a line for each time, so that it can be looked into. Small, and never sent anywhere.
static void write_down(const char *what) {
    wchar_t path[MAX_PATH + 40];
    char line[300];
    SYSTEMTIME t;
    DWORD did;
    if (!bar_data_path(L"ended.txt", path, true)) return;
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    GetLocalTime(&t);
    int n = _snprintf_s(line, sizeof line, _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, what);
    if (n > 0 && GetFileSize(f, NULL) < 65536) (void)WriteFile(f, line, (DWORD)n, &did, NULL);
    (void)CloseHandle(f);
}
static LONG WINAPI crashed(EXCEPTION_POINTERS *e) {
    static volatile LONG once;
    char what[200], file[MAX_PATH] = "?";
    HMODULE m = NULL;
    const void *at = e->ExceptionRecord->ExceptionAddress;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (const wchar_t *)at, &m)) (void)GetModuleFileNameA(m, file, MAX_PATH);
    const char *name = strrchr(file, '\\');
    (void)_snprintf_s(what, sizeof what, _TRUNCATE, "crash %08lx in %s+%llx", e->ExceptionRecord->ExceptionCode, name ? name + 1 : file, (unsigned long long)((uintptr_t)at - (uintptr_t)m));
    write_down(what);
    return EXCEPTION_CONTINUE_SEARCH;
}
// While this file is there a newer copy has just taken over, and whoever sees it gone brings it back. See `bar_leave`.
static bool taken_over(bool still) {
    wchar_t path[MAX_PATH + 40];
    if (!bar_data_path(L"handed-over.txt", path, still)) return false;
    if (still) bar_write(path, "1", 1); else return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
    return true;
}
static void settled_in(void) {
    wchar_t path[MAX_PATH + 40];
    if (bar_data_path(L"handed-over.txt", path, false)) (void)DeleteFileW(path);
}
static void start_guard(void) {
    static bool there;
    wchar_t a[64];
    if (there) return;
    there = true;
    // One that was brought back says so: see the end of `guard`.
    if (swprintf_s(a, 64, L"--watch %lu%s", GetCurrentProcessId(), wcsstr(GetCommandLineW(), L"--again") ? L" --again" : L"") > 0) again(a);
}
static void guard(DWORD pid, bool twice) {
    DWORD code = 0;
    ULONGLONG from = GetTickCount64();
    HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) {
        (void)SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); // Next to nothing while it waits
        (void)WaitForSingleObject(p, INFINITE);
        (void)GetExitCodeProcess(p, &code);
        (void)CloseHandle(p);
    }
    if (code != 0) {
        char what[100];
        (void)_snprintf_s(what, sizeof what, _TRUNCATE, "ended with %lx after %llu s", code, (GetTickCount64() - from) / 1000);
        write_down(what);
    }
    // A newer copy has taken over. If it doesn't last, for whatever reason, it gets another chance.
    for (int i = 0; i < 240 && taken_over(false); i++) {
        if (!running()) {
            settled_in();
            write_down("the newer copy was gone, starting it again");
            again(L"--again");
            return;
        }
        Sleep(250);
    }
    settled_in();
    // The next copy may be there already. It looks after the taskbar itself.
    if (!running()) restore();
    Sleep(2000);
    settle();
    // Back after a crash, also right after it has started, but not in circles, and not when somebody ended it on purpose.
    if ((code == 0x65 || code >= 0xC0000000u) && !running()) {
        bool lasted = GetTickCount64() - from > 60000;
        if (lasted || !twice) { again(lasted ? L"" : L"--again"); return; }
    }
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
    bar_update_line(line);
    // The guard is started by a copy that ends at once. So it belongs to nobody, and "End process tree" doesn't reach it.
    if ((a = wcsstr(line, L"--watch ")) != NULL) {
        if (swprintf_s(next, 64, L"--guard %lu%s", wcstoul(a + 8, NULL, 10), wcsstr(line, L"--again") ? L" --again" : L"") > 0) again(next);
        return 1;
    }
    if ((a = wcsstr(line, L"--guard ")) != NULL) { guard(wcstoul(a + 8, NULL, 10), wcsstr(line, L"--again") != NULL); return 1; }
    (void)SetUnhandledExceptionFilter(crashed);
    // Windows starts us before Explorer is ready. With a taskbar of ours there first, Explorer would take us for the desktop
    // and stay away, so wait until it has its own.
    if (wcsstr(line, L"--logon")) {
        HWND all[16];
        for (int i = 0; i < 6000 && !(GetShellWindow() && taskbars(all) > 0); i++) Sleep(50);
    }
    if (!only_name(name)) return 0;
    g_only = CreateMutexW(NULL, FALSE, name);
    // A newer copy that takes over is there beside the older one for a moment.
    return g_only && GetLastError() == ERROR_ALREADY_EXISTS && !bar_update_after();
}

// ---- The room at the edge ----

static int px(int pt) { UINT dpi = GetDpiForSystem(); return MulDiv(pt, (int)(dpi ? dpi : 96), 96); }
// The pill, the gap at the edge, and a little less than that on the other side. Same numbers as in `look.blood`.
int bar_room(void) { uint32_t i = bar_pref(P_SIZE); return i == 0 ? 39 : i == 1 ? 45 : 54; }
static bool screen(RECT *r) {
    MONITORINFO m = { .cbSize = sizeof m };
    POINT zero = { 0, 0 };
    if (!GetMonitorInfoW(MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY), &m)) return false;
    *r = m.rcMonitor;
    return true;
}
static void set_room(void) {
    RECT all, bar;
    HWND bars[16];
    LONG lift = 0;
    if (!screen(&all)) return;
    // Side by side with the Windows taskbar, the bar stands on top of it.
    if (!g_on && bar_bottom() && taskbars(bars) > 0 && IsWindowVisible(bars[0]) && !(state() & ABS_AUTOHIDE) && GetWindowRect(bars[0], &bar) && bar.top > (all.top + all.bottom) / 2) lift = all.bottom - bar.top;
    if (InterlockedExchange(&g_lift, lift) != lift) bar_changed();
    if (!g_room) return;
    APPBARDATA d = { .cbSize = sizeof d, .hWnd = g_edge, .uEdge = bar_bottom() ? ABE_BOTTOM : ABE_TOP, .rc = all };
    if (bar_bottom()) { d.rc.bottom -= lift; d.rc.top = d.rc.bottom - px(bar_room()); } else d.rc.bottom = d.rc.top + px(bar_room());
    (void)APPBAR(ABM_SETPOS, &d);
}
static void take_room(bool on) {
    APPBARDATA d = { .cbSize = sizeof d, .hWnd = g_edge, .uCallbackMessage = WM_EDGE };
    if (on != g_room) (void)APPBAR(on ? ABM_NEW : ABM_REMOVE, &d);
    g_room = on;
    set_room();
}
int bar_lift(void) { return (int)g_lift; }

// ---- The bar out of sight ----

float bar_slide(void) { return (float)g_slide / 1000.0f; }
// One step for each picture the screen shows, until it is there.
static void slide(bool away) {
    LONG from = g_slide, to = away ? 1000 : 0;
    LARGE_INTEGER start, now, each;
    RECT r;
    if (g_gone == away) return;
    g_gone = away;
    if (away && screen(&r)) (void)SetWindowPos(g_strip, HWND_TOPMOST, r.left, bar_bottom() ? r.bottom - 2 : r.top, r.right - r.left, 2, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    else (void)ShowWindow(g_strip, SW_HIDE);
    BOOL move = TRUE;
    (void)SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &move, 0);
    (void)QueryPerformanceFrequency(&each);
    (void)QueryPerformanceCounter(&start);
    while (move) {
        (void)QueryPerformanceCounter(&now);
        float t = (float)((double)(now.QuadPart - start.QuadPart) * 1000.0 / (double)each.QuadPart / SLIDE_MS);
        if (t >= 1.0f) break;
        float left = (1.0f - t) * (1.0f - t) * (1.0f - t);
        (void)InterlockedExchange(&g_slide, to + (LONG)((float)(from - to) * left));
        bar_changed();
        if (FAILED(DwmFlush())) Sleep(8);
    }
    (void)InterlockedExchange(&g_slide, to);
    bar_changed();
}
// Is a window where the bar is? The desktop and what belongs to Windows itself don't count.
static bool covered(const RECT *zone) {
    wchar_t c[40] = L"";
    RECT r, in;
    HWND h = GetForegroundWindow();
    if (!h || h == GetShellWindow() || IsIconic(h) || !GetClassNameW(h, c, 40) || wcscmp(c, L"WorkerW") == 0 || wcscmp(c, L"Windows.UI.Core.CoreWindow") == 0) return false;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) && !GetWindowRect(h, &r)) return false;
    return IntersectRect(&in, &r, zone);
}
static void look(void) {
    static int idle;
    RECT zone;
    POINT p;
    uint32_t how = bar_pref(P_HIDE);
    if (how == 0) { (void)KillTimer(g_edge, T_LOOK); slide(false); return; }
    if (!screen(&zone)) return;
    if (bar_bottom()) { zone.bottom -= g_lift; zone.top = zone.bottom - px(bar_room()); } else zone.bottom = zone.top + px(bar_room());
    // Nothing comes out over a film or a game.
    if (g_gone) { (void)ShowWindow(g_strip, bar_under() ? SW_HIDE : SW_SHOWNA); if (how == 2 && !bar_under() && !covered(&zone)) { idle = 0; slide(false); } return; }
    bool stay = bar_panel_open() || bar_peeking() || (GetCursorPos(&p) && PtInRect(&zone, p)) || (how == 2 && !covered(&zone));
    idle = stay ? 0 : idle + 1;
    if (idle >= LINGERS) { idle = 0; slide(true); }
}
// From any thread.
void bar_come(void) { if (g_edge && bar_pref(P_HIDE)) (void)PostMessageW(g_edge, WM_COME, 0, 0); }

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
            int smooth = smooth_noted(), n = sprintf_s(t, sizeof t, "%u", smooth >= 0 ? (UINT)smooth : state());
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
    } else {
        (void)InterlockedExchange(&g_on, 0);
        hear_explorer();
        restore();
    }
}

static void CALLBACK shown(HWINEVENTHOOK k, DWORD e, HWND h, LONG o, LONG c, DWORD t, DWORD ms) {
    (void)k; (void)e; (void)c; (void)t; (void)ms;
    wchar_t name[40];
    if (o != OBJID_WINDOW || !g_on || !h || !GetClassNameW(h, name, 40)) return;
    if (wcscmp(name, TASKBAR) == 0 || wcscmp(name, TASKBARS) == 0) cover();
}
static void follow(void) {
    static uint32_t bottom = 2;
    bool want = bar_pref(P_REPLACE) != 0, other = smooth_has_it();
    if (want != (g_on != 0) && !(want && other)) replace(want);
    if (bottom != bar_bottom()) {                 // The strip is at the old edge.
        bottom = bar_bottom();
        g_gone = false;
        (void)InterlockedExchange(&g_slide, 0);
        (void)ShowWindow(g_strip, SW_HIDE);
    }
    take_room(bar_pref(P_ROOM) != 0 && bar_pref(P_HIDE) == 0);
    if (bar_pref(P_HIDE)) (void)SetTimer(g_edge, T_LOOK, LOOK_MS, NULL); else look();
    float loud;
    bar_keys(!other && (bar_pref(P_WIN) || bar_pref(P_KEYS) || bar_dial_volume(&loud)));
    bar_changed();
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (h == g_strip && g_strip) {
        if (m == WM_MOUSEMOVE) { slide(false); return 0; }
        return DefWindowProcW(h, m, w, l);
    }
    if (m == WM_PREFS) { follow(); return 0; }
    // A newer copy goes on from here: then the taskbar stays as it is.
    if (m == WM_LEAVE) { bar_keys(false); if (g_on && !bar_update_leaving()) replace(false); take_room(false); return 0; }
    if (m == WM_COME) { slide(false); return 0; }
    if (m == WM_TIMER && w == T_LOOK) { look(); return 0; }
    if (m == WM_EDGE && w == ABN_POSCHANGED) { set_room(); return 0; }
    if (m == WM_DISPLAYCHANGE || m == WM_DPICHANGED) { set_room(); bar_changed(); return 0; }
    if (m == g_reborn && g_reborn) {              // Explorer has started again and knows nothing of what was.
        bool room = g_room;
        if (g_on) {
            hear_explorer();
            cover();
            set_state(ABS_AUTOHIDE);
            cover();
        }
        g_room = false;
        take_room(room);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI run(void *arg) {
    wchar_t p[MAX_PATH + 40];
    (void)arg;
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaEdge" };
    (void)RegisterClassW(&wc);
    g_reborn = RegisterWindowMessageW(L"TaskbarCreated");
    g_edge = CreateWindowExW(WS_EX_TOOLWINDOW, L"AortaEdge", NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (!g_edge) return 1;
    g_strip = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"AortaEdge", NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (g_strip) (void)SetLayeredWindowAttributes(g_strip, 0, 1, LWA_ALPHA);
    if (noted() >= 0 && (!bar_pref(P_REPLACE) || smooth_has_it())) restore(); // Left behind by a copy that no guard looked after
    follow();
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}
void bar_desk_start(void) {
    bar_starts_look();
    if (!bar_update_after()) bar_desk_begin();
}
void bar_desk_begin(void) {
    HANDLE t = CreateThread(NULL, 256 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (t) (void)CloseHandle(t);
}

// ---- For the Blood side ----

// 0: the taskbar is there. 1: we stand in for it. 2: Smooth does, so we can't.
uint32_t bar_replacing(void) { return g_on ? 1u : smooth_has_it() ? 2u : 0u; }
void bar_desk_prefs(void) { if (g_edge) (void)PostMessageW(g_edge, WM_PREFS, 0, 0); }
// The bar is about to end. Gives everything back, but doesn't wait long for it: the guard does the rest.
void bar_leave(void) {
    DWORD_PTR r;
    if (bar_update_leaving()) (void)ShowWindow(bar_window(), SW_HIDE);
    if (g_edge) (void)SendMessageTimeoutW(g_edge, WM_LEAVE, 0, 0, SMTO_ABORTIFHUNG, 1500, &r);
    if (bar_update_leaving()) { (void)taken_over(true); bar_update_left(); } else settled_in();
}

// ---- The settings. Blood reads and writes the file; this copy is for the threads here. ----

static volatile LONG g_prefs[P_N];
uint32_t bar_pref(uint32_t i) { return i < P_N ? (uint32_t)g_prefs[i] : 0; }
uint32_t bar_bottom(void) { return bar_pref(P_BOTTOM); }
void bar_take_prefs(const uint32_t *all, size_t n) { for (size_t i = 0; i < n && i < P_N; i++) (void)InterlockedExchange(&g_prefs[i], (LONG)all[i]); }
void bar_set_pref(uint32_t i, uint32_t v) {
    if (i >= P_N || (uint32_t)InterlockedExchange(&g_prefs[i], (LONG)v) == v) return;
    bar_desk_prefs();
    if (i == P_CLIPS) bar_clips_prefs();
    if (i == P_FAR) bar_far_news();
    bar_changed();
}
