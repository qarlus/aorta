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

enum { WM_EDGE = WM_APP + 1, WM_PREFS, WM_LEAVE, WM_COME, T_LOOK = 1, LOOK_MS = 150, OUT_MS = 40, LINGERS = 2, SLIDE_MS = 110, CLOSE_BY = 34 };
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
bool bar_only_name(wchar_t out[64]) {
    wchar_t p[MAX_PATH + 40];
    uint64_t x = 14695981039346656037uLL;
    if (!note_path(p, false)) return false;
    (void)CharLowerW(p);
    for (const wchar_t *c = p; *c; c++) x = (x ^ *c) * 1099511628211uLL;
    return swprintf_s(out, 64, L"Local\\Aorta-%016llx", (unsigned long long)x) > 0;
}
static bool running(void) {
    wchar_t name[64];
    HANDLE m = bar_only_name(name) ? OpenMutexW(SYNCHRONIZE, FALSE, name) : NULL;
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
        bar_write_down(what);
    }
    // A newer copy has taken over. If it doesn't last, for whatever reason, it gets another chance.
    for (int i = 0; i < 240 && taken_over(false); i++) {
        if (!running()) {
            settled_in();
            bar_write_down("the newer copy was gone, starting it again");
            again(L"--again");
            return;
        }
        Sleep(250);
    }
    settled_in();
    // The next copy may be there already. It looks after the taskbar itself.
    if (!running()) { restore(); bar_hush_back(); }
    Sleep(2000);
    settle();
    // Back after a crash, also right after it has started, but not in circles, and not when somebody ended it on purpose.
    if ((code == 0x65 || code >= 0xC0000000u) && !running()) {
        bool lasted = GetTickCount64() - from > 60000;
        if (lasted || !twice) { again(lasted ? L"" : L"--again"); return; }
    }
    // Explorer may be down itself, or just starting.
    for (int i = 0; i < 600 && (noted() >= 0 || bar_hush_noted()) && !running(); i++) {
        bool had = noted() >= 0;
        Sleep(1000);
        restore();
        bar_hush_back();
        if (had && noted() < 0) { Sleep(2000); settle(); }
    }
}
// Called first of all. Not 0: this copy isn't the bar, and what it was for is done.
uint32_t bar_helper(void) {
    const wchar_t *line = GetCommandLineW(), *a;
    wchar_t next[64], name[64];
    bar_command_line();
    bar_update_line(line);
    // The guard is started by a copy that ends at once. So it belongs to nobody, and "End process tree" doesn't reach it.
    if ((a = wcsstr(line, L"--watch ")) != NULL) {
        if (swprintf_s(next, 64, L"--guard %lu%s", wcstoul(a + 8, NULL, 10), wcsstr(line, L"--again") ? L" --again" : L"") > 0) again(next);
        return 1;
    }
    if ((a = wcsstr(line, L"--guard ")) != NULL) { guard(wcstoul(a + 8, NULL, 10), wcsstr(line, L"--again") != NULL); return 1; }
    if ((a = wcsstr(line, L"--menus ")) != NULL) { bar_menus_run(a + 8); return 1; }
    bar_ended_start();
    // Windows starts us before Explorer is ready. With a taskbar of ours there first, Explorer would take us for the desktop
    // and stay away, so wait until it has its own.
    if (wcsstr(line, L"--logon")) {
        HWND all[16];
        for (int i = 0; i < 6000 && !(GetShellWindow() && taskbars(all) > 0); i++) Sleep(50);
    }
    if (!bar_only_name(name)) return 0;
    g_only = CreateMutexW(NULL, FALSE, name);
    // A newer copy that takes over is there beside the older one for a moment.
    return g_only && GetLastError() == ERROR_ALREADY_EXISTS && !bar_update_after();
}

// ---- The room at the edge ----

static int px(int pt) { UINT dpi = GetDpiForSystem(); return MulDiv(pt, (int)(dpi ? dpi : 96), 96); }
// The pill, the gap at the edge, and a little more than that on the other side. Same numbers as in `look.blood`.
int bar_room(void) { uint32_t i = bar_pref(P_SIZE); return i == 0 ? 44 : i == 1 ? 50 : 60; }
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

// The part of the screen the bar needs.
static bool bar_zone(RECT *zone) {
    if (!screen(zone)) return false;
    if (bar_bottom()) { zone->bottom -= g_lift; zone->top = zone->bottom - px(bar_room()); } else zone->bottom = zone->top + px(bar_room());
    return true;
}

// ---- Windows that make way while a bar that hides is out ----

// Below a bar at the top a window only moves along with it, which costs its program nothing, and is made smaller once,
// when it is there; on the way back once it is back. At the bottom it is made smaller before the bar comes, and larger again after it has gone.
typedef struct { HWND h; RECT was, now; int by, last, age; bool zoomed, lost; } Moved;
enum { MOVED = 8, SETTLES = 15, LEAST = 200, QUIET = SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS };
static Moved g_moved[MOVED];
static int g_moved_n;

// One after the other: told both at once, a maximised browser goes back to where Windows had put it.
static void put(const Moved *m, int top, int high) {
    (void)SetWindowPos(m->h, NULL, m->was.left, top, 0, 0, QUIET | SWP_NOSIZE);
    (void)SetWindowPos(m->h, NULL, 0, 0, m->was.right - m->was.left, high, QUIET | SWP_NOMOVE);
}
// Does this window stand where the bar goes, and can it be made smaller?
static bool in_way(HWND h, const RECT *zone, int *by) {
    static const wchar_t *const k_shell[] = { L"Progman", L"WorkerW", TASKBAR, TASKBARS, L"Windows.UI.Core.CoreWindow" };
    wchar_t c[40] = L"";
    RECT r, in;
    DWORD cloaked = 0;
    LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE), ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (!(st & WS_VISIBLE) || (st & (WS_MINIMIZE | WS_CHILD)) || !(st & (WS_THICKFRAME | WS_MAXIMIZE)) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) || h == bar_window()) return false;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return false;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) && !GetWindowRect(h, &r)) return false;
    if (!IntersectRect(&in, &r, zone) || IsHungAppWindow(h)) return false;
    (void)GetClassNameW(h, c, 40);
    for (size_t i = 0; i < ARRAYSIZE(k_shell); i++) if (wcscmp(c, k_shell[i]) == 0) return false;
    *by = bar_bottom() ? min(r.bottom, zone->bottom) - zone->top : zone->bottom - max(r.top, zone->top);
    return r.bottom - r.top - *by >= LEAST;
}
// From the front to the back. Below one that fills the screen nothing else can be seen.
static BOOL CALLBACK gather(HWND h, LPARAM zone) {
    int by;
    if (!in_way(h, (const RECT *)zone, &by)) return TRUE;
    bool zoomed = IsZoomed(h) != 0;
    for (int i = 0; i < g_moved_n; i++) if (g_moved[i].h == h) return !zoomed;
    Moved m = { .h = h, .by = by, .zoomed = zoomed };
    if (!GetWindowRect(h, &m.was)) return TRUE;
    m.now = m.was;
    if (bar_bottom()) m.now.bottom -= by; else m.now.top += by;
    m.last = m.was.top;
    g_moved[g_moved_n++] = m;
    return !zoomed && g_moved_n < MOVED;
}
// Those that aren't there yet. True if there is anything to do.
static bool make_way(void) {
    RECT zone;
    int had = g_moved_n;
    if (bar_pref(P_ROOM) && g_moved_n < MOVED && !bar_under() && bar_zone(&zone)) (void)EnumWindows(gather, (LPARAM)&zone);
    return g_moved_n > had;
}
static void arrive(int from) {
    for (int i = from; i < g_moved_n; i++) put(&g_moved[i], g_moved[i].now.top, g_moved[i].now.bottom - g_moved[i].now.top);
}
// Aorta only ever moves them up and down.
static bool elsewhere(const Moved *m, const RECT *r) { return r->left != m->was.left || r->right - r->left != m->was.right - m->was.left; }
// Along with the bar, which is `away` of its way out of sight. A program that is slow to follow gets fewer steps.
static void go_along(float away) {
    for (int i = 0; i < g_moved_n; i++) {
        Moved *m = &g_moved[i];
        RECT r;
        int top = m->was.top + (int)((float)m->by * (1.0f - away) + 0.5f);
        if (m->lost || top == m->last || !GetWindowRect(m->h, &r) || r.top != m->last || elsewhere(m, &r)) continue;
        m->last = top;
        (void)SetWindowPos(m->h, NULL, m->was.left, top, 0, 0, QUIET | SWP_NOSIZE);
    }
}
// What somebody has moved, or put to another size, stays as they left it.
static void check_moved(void) {
    RECT r, zone;
    int by, n = 0;
    if (g_moved_n == 0 || !bar_zone(&zone)) return;
    for (int i = 0; i < g_moved_n; i++) {
        Moved m = g_moved[i];
        if (!GetWindowRect(m.h, &r) || IsIconic(m.h)) continue;
        // Some only take certain sizes, and one of an administrator none from us.
        if (elsewhere(&m, &r)) m.lost = true;
        if (!m.lost && m.age < SETTLES && ++m.age == SETTLES) { m.lost = EqualRect(&r, &m.was) || abs(r.top - m.now.top) > CLOSE_BY || abs(r.bottom - m.now.bottom) > CLOSE_BY; m.now = r; }
        if (m.age == SETTLES && (!EqualRect(&r, &m.now) || (IsZoomed(m.h) != 0) != m.zoomed)) m.lost = true;
        if (m.lost && !in_way(m.h, &zone, &by)) continue;
        g_moved[n++] = m;
    }
    g_moved_n = n;
}
static void go_back(void) {
    RECT r;
    for (int i = 0; i < g_moved_n; i++) {
        const Moved *m = &g_moved[i];
        if (!m->lost && !IsIconic(m->h) && GetWindowRect(m->h, &r) && !elsewhere(m, &r) && (IsZoomed(m->h) != 0) == m->zoomed) put(m, m->was.top, m->was.bottom - m->was.top);
    }
    g_moved_n = 0;
}

// ---- The bar out of sight ----

float bar_slide(void) { return (float)g_slide / 1000.0f; }
// How much of the way is left after `t` of the time.
#define EARLY 10.0f
static float ahead(float t) { t = t < 0.0f ? 1.0f : t > 1.0f ? 0.0f : 1.0f - t; return t * t * t; }
// One step for each picture the screen shows, until it is there. `way`: what it would cover makes way for it.
static void slide(bool away, bool way) {
    LONG from = g_slide, to = away ? 1000 : 0;
    LARGE_INTEGER start, now, each;
    RECT r;
    if (g_gone == away) return;
    g_gone = away;
    (void)SetTimer(g_edge, T_LOOK, away ? LOOK_MS : OUT_MS, NULL);
    if (away && screen(&r)) (void)SetWindowPos(g_strip, HWND_TOPMOST, r.left, bar_bottom() ? r.bottom - 2 : r.top, r.right - r.left, 2, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    else (void)ShowWindow(g_strip, SW_HIDE);
    if (away) {
        check_moved();
        for (int i = 0; i < g_moved_n; i++) g_moved[i].last = g_moved[i].now.top;
    } else if (way && make_way() && bar_bottom()) arrive(0);
    BOOL move = TRUE;
    (void)SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &move, 0);
    (void)QueryPerformanceFrequency(&each);
    (void)QueryPerformanceCounter(&start);
    while (move) {
        (void)QueryPerformanceCounter(&now);
        float t = (float)((double)(now.QuadPart - start.QuadPart) * 1000.0 / (double)each.QuadPart / SLIDE_MS);
        if (t >= 1.0f) break;
        (void)InterlockedExchange(&g_slide, to + (LONG)((float)(from - to) * ahead(t)));
        // A program needs a moment to follow, so the windows are told early when the bar comes, and late when it goes.
        if (!bar_bottom()) go_along(((float)to + (float)(from - to) * ahead(t + (away ? -EARLY : EARLY) / SLIDE_MS)) / 1000.0f);
        bar_changed();
        if (FAILED(DwmFlush())) Sleep(8);
    }
    (void)InterlockedExchange(&g_slide, to);
    if (away) go_back(); else if (!bar_bottom()) arrive(0);
    bar_changed();
}
// Is a window where the bar is? The desktop and what belongs to Windows itself don't count.
static bool covered(const RECT *zone) {
    wchar_t c[40] = L"";
    RECT r, in;
    HWND h = GetForegroundWindow();
    if (g_moved_n > 0) return true;               // It would be, had it not made way.
    if (!h || h == GetShellWindow() || IsIconic(h) || !GetClassNameW(h, c, 40) || wcscmp(c, L"WorkerW") == 0 || wcscmp(c, L"Windows.UI.Core.CoreWindow") == 0) return false;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) && !GetWindowRect(h, &r)) return false;
    return IntersectRect(&in, &r, zone);
}
static void look(void) {
    static int idle;
    RECT zone, near_it;
    POINT p;
    uint32_t how = bar_pref(P_HIDE);
    if (how == 0) { go_back(); slide(false, false); (void)KillTimer(g_edge, T_LOOK); return; }
    if (!bar_zone(&zone)) return;
    // Nothing comes out over a film or a game.
    if (g_gone) { (void)ShowWindow(g_strip, bar_under() ? SW_HIDE : SW_SHOWNA); if (how == 2 && !bar_under() && !covered(&zone)) { idle = 0; slide(false, false); } return; }
    check_moved();
    near_it = zone;
    // Tabs and the address are just below. They must not move away while the pointer is on them.
    if (g_moved_n > 0) { if (bar_bottom()) near_it.top -= px(CLOSE_BY); else near_it.bottom += px(CLOSE_BY); }
    bool wanted = bar_panel_open() || bar_peeking() || (GetCursorPos(&p) && PtInRect(&near_it, p)), stay = wanted || (how == 2 && !covered(&zone));
    // Another window has come to the front. Not while one is being dragged.
    int had = g_moved_n;
    if (wanted && GetAsyncKeyState(VK_LBUTTON) >= 0 && make_way()) arrive(had);
    idle = stay ? 0 : idle + 1;
    if (idle >= LINGERS) { idle = 0; slide(true, false); }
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
        go_back();
        g_gone = false;
        (void)InterlockedExchange(&g_slide, 0);
        (void)ShowWindow(g_strip, SW_HIDE);
    }
    if (!bar_pref(P_ROOM)) go_back();
    take_room(bar_pref(P_ROOM) != 0 && bar_pref(P_HIDE) == 0);
    if (bar_pref(P_HIDE)) (void)SetTimer(g_edge, T_LOOK, g_gone ? LOOK_MS : OUT_MS, NULL); else look();
    // Only once Home can tell instead.
    bool asked = bar_pref(P_POPUPS) && bar_pref(P_NEWS) && bar_pref(P_BELL) && bar_pref(P_HOME), can = bar_notes_there();
    if (asked && can) start_guard();
    if (!asked || can) bar_hush(asked);
    float loud;
    bar_menus(bar_pref(P_MENUS) != 0);
    bar_switch_prefs(!other && bar_pref(P_SWITCH));
    bar_keys(!other && (bar_pref(P_SWITCH) || bar_pref(P_TASKS) || bar_pref(P_SHOT) || bar_pref(P_WIN) || bar_pref(P_KEYS) || bar_dial_volume(&loud)));
    bar_changed();
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (h == g_strip && g_strip) {
        if (m == WM_MOUSEMOVE) { slide(false, true); return 0; }
        return DefWindowProcW(h, m, w, l);
    }
    if (m == WM_PREFS) { follow(); return 0; }
    // A newer copy goes on from here: then the taskbar stays as it is.
    if (m == WM_LEAVE) { go_back(); bar_keys(false); bar_menus(false); if (g_on && !bar_update_leaving()) replace(false); take_room(false); if (!bar_update_leaving()) bar_hush_back(); return 0; }
    if (m == WM_COME) { slide(false, true); return 0; }
    if (m == WM_TIMER && w == T_LOOK) { look(); return 0; }
    if (m == WM_EDGE && w == ABN_POSCHANGED) { set_room(); return 0; }
    if (m == WM_DISPLAYCHANGE) g_moved_n = 0;     // Windows puts everything in its place itself.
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
    bar_orders_start();
    (void)bar_spawn(run, NULL, 256);
}

// ---- For the Blood side ----

// 0: the taskbar is there. 1: we stand in for it. 2: Smooth does, so we can't.
uint32_t bar_replacing(void) { return g_on ? 1u : smooth_has_it() ? 2u : 0u; }
void bar_desk_prefs(void) { if (g_edge) (void)PostMessageW(g_edge, WM_PREFS, 0, 0); }
// The bar is about to end. Gives everything back, but doesn't wait long for it: the guard does the rest.
void bar_leave(void) {
    DWORD_PTR r;
    bar_secret_end();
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
    if (i == P_VOICE) bar_voice_prefs();
    bar_changed();
}
