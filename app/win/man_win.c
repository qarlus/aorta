// The processes for the task manager and what can be done with them. One thread measures, as often as the user wants; what it
// found is copied out under a lock. Windows tells of every process in one call, so none has to be opened just to be measured.
#include "man_win.h"
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <sddl.h>
#include <dbghelp.h>
#include <appmodel.h>
#include <processthreadsapi.h>
#include <tlhelp32.h>
#include <stdio.h>

extern uint64_t blood_ui_win_hwnd(uint64_t host);

typedef struct NtName { USHORT len, cap; wchar_t *text; } NtName;
typedef struct NtThread { LARGE_INTEGER kernel, user, born; ULONG waited; void *start; HANDLE pid, tid; LONG prio, base; ULONG switches, state, reason; } NtThread;
typedef struct NtProc {                           // SYSTEM_PROCESS_INFORMATION
    ULONG next, threads; LARGE_INTEGER own; ULONG faults, most; ULONGLONG cycles;
    LARGE_INTEGER born, user, kernel; NtName name; LONG prio; HANDLE pid, parent; ULONG handles, session; ULONG_PTR key;
    SIZE_T peak_virtual, virtual_; ULONG page_faults; SIZE_T peak_set, set, q1, q2, q3, q4, page, peak_page, private_;
    LARGE_INTEGER reads, writes, others, read, written, other;
    NtThread thread[1];
} NtProc;
typedef LONG (NTAPI *Query)(ULONG what, void *out, ULONG cap, ULONG *got);

typedef struct Known { uint32_t pid; int file; uint64_t born, cpu, io, net; bool admin, seen; char user[40]; } Known;
typedef struct File { wchar_t *path; char what[96], maker[64]; uint8_t *px; uint16_t arch; bool looked; } File;
enum { SIDE = 32, FILES = 2048 };

static SRWLOCK g_mu = SRWLOCK_INIT;
static ManProc *g_rows, *g_next;
static uint32_t g_row_n;
static Known *g_known;
static uint32_t g_known_n;
static File g_files[FILES];
static int g_file_n;
static ManPerf g_perf;
static ManDisk g_disks[MAN_DISKS];
static ManNet g_nets[MAN_NETS];
static ManGpu g_gpus[MAN_GPUS];
static volatile LONG g_rev, g_icon_rev, g_page, g_every = 1000, g_look_again;
static HANDLE g_wake;
static Query g_query;
static HWND g_host;
static wchar_t g_said[260];
static uint32_t g_code;
static volatile LONG g_said_rev;
static bool g_full;                               // We are an administrator, and Windows tells of the traffic.

bool man_testing(void) { static int t = -1; if (t < 0) t = GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0) != 0; return t != 0; }
static void utf8(const wchar_t *t, char *out, int cap) {
    out[0] = 0;
    if (WideCharToMultiByte(CP_UTF8, 0, t, -1, out, cap, NULL, NULL)) return;
    wchar_t less[128];                            // Too long: whole characters only
    (void)wcsncpy_s(less, 128, t, (size_t)cap / 3 < 127 ? (size_t)cap / 3 : 127);
    (void)WideCharToMultiByte(CP_UTF8, 0, less, -1, out, cap, NULL, NULL);
}
void man_say(uint32_t code, const wchar_t *text) {
    AcquireSRWLockExclusive(&g_mu);
    g_code = code;
    (void)wcsncpy_s(g_said, ARRAYSIZE(g_said), text, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_mu);
    (void)InterlockedIncrement(&g_said_rev);
    bar_changed();
}

// ---- Programs: what a file says about itself, looked up once ----

static uint16_t machine(const wchar_t *path) {
    uint8_t b[1024];
    DWORD n = 0;
    uint16_t m = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (ReadFile(f, b, sizeof b, &n, NULL) && n > 64 && b[0] == 'M') { uint32_t at; memcpy(&at, b + 60, 4); if (at + 6 <= n) memcpy(&m, b + at + 4, 2); }
    (void)CloseHandle(f);
    return m;
}
static void about(File *f) {
    DWORD none, n = GetFileVersionInfoSizeExW(FILE_VER_GET_LOCALISED, f->path, &none);
    void *v = n ? malloc(n) : NULL;
    struct { WORD lang, page; } *t = NULL;
    UINT len = 0;
    if (v && GetFileVersionInfoExW(FILE_VER_GET_LOCALISED, f->path, 0, n, v)) {
        WORD lang = 0x409, page = 1200;
        if (VerQueryValueW(v, L"\\VarFileInfo\\Translation", (void **)&t, &len) && len >= 4) { lang = t->lang; page = t->page; }
        for (int k = 0; k < 2; k++) {
            wchar_t name[64], *s = NULL;
            (void)swprintf_s(name, 64, L"\\StringFileInfo\\%04x%04x\\%s", lang, page, k ? L"CompanyName" : L"FileDescription");
            if (VerQueryValueW(v, name, (void **)&s, &len) && s && len > 1) { while (*s == L' ') s++; if (k) utf8(s, f->maker, sizeof f->maker); else utf8(s, f->what, sizeof f->what); }
        }
    }
    free(v);
}
int man_file(const wchar_t *path) {
    if (!path || !path[0]) return -1;
    for (int i = 0; i < g_file_n; i++) if (_wcsicmp(g_files[i].path, path) == 0) return i;
    if (g_file_n == FILES) return -1;
    File f = { .path = _wcsdup(path), .arch = machine(path) };
    if (!f.path) return -1;
    about(&f);
    AcquireSRWLockExclusive(&g_mu);
    g_files[g_file_n++] = f;
    ReleaseSRWLockExclusive(&g_mu);
    return g_file_n - 1;
}
const char *man_file_what(int at) { return at >= 0 && at < g_file_n ? g_files[at].what : ""; }
const char *man_file_maker(int at) { return at >= 0 && at < g_file_n ? g_files[at].maker : ""; }
// Pictures come after the numbers, a few at a time: the first list is there at once.
static bool icons(void) {
    ULONGLONG until = GetTickCount64() + 60;
    bool more = false, some = false;
    for (int i = 0; i < g_file_n; i++) {
        if (g_files[i].looked) continue;
        if (GetTickCount64() > until) { more = true; break; }
        g_files[i].looked = true;
        uint8_t *px = bar_program_icon(g_files[i].path, SIDE);
        AcquireSRWLockExclusive(&g_mu);
        g_files[i].px = px;
        ReleaseSRWLockExclusive(&g_mu);
        some |= px != NULL;
    }
    if (some) { (void)InterlockedIncrement(&g_icon_rev); bar_changed(); }
    return more;
}

// ---- Processes ----

// Where the program of a process is, also of one that may not be opened.
static bool path_of(uint32_t pid, wchar_t out[MAX_PATH]) {
    struct { HANDLE pid; NtName name; } ask;
    wchar_t raw[1024], name[MAX_PATH];
    ask.pid = (HANDLE)(uintptr_t)pid;
    ask.name = (NtName){ .cap = sizeof raw - 2, .text = raw };
    if (pid <= 4 || g_query(88, &ask, sizeof ask, NULL) < 0 || ask.name.len == 0) return false; // SystemProcessIdInformation
    raw[ask.name.len / 2] = 0;
    for (wchar_t d[3] = L"A:"; d[0] <= L'Z'; d[0]++) {
        if (!QueryDosDeviceW(d, name, MAX_PATH)) continue;
        size_t n = wcslen(name);
        if (_wcsnicmp(raw, name, n) == 0 && raw[n] == L'\\') return swprintf_s(out, MAX_PATH, L"%s%s", d, raw + n) > 0;
    }
    return false;
}
static void whose(Known *k) {
    static struct { char sid[80], name[40]; } names[32];
    static int n;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, k->pid), t = NULL;
    if (!p) return;
    if (OpenProcessToken(p, TOKEN_QUERY, &t)) {
        union { TOKEN_USER u; uint8_t b[256]; } u;
        TOKEN_ELEVATION up = { 0 };
        DWORD got;
        char *sid = NULL;
        if (GetTokenInformation(t, TokenElevation, &up, sizeof up, &got)) k->admin = up.TokenIsElevated != 0;
        if (GetTokenInformation(t, TokenUser, &u, sizeof u, &got) && ConvertSidToStringSidA(u.u.User.Sid, &sid)) {
            int i = 0;
            while (i < n && strcmp(names[i].sid, sid) != 0) i++;
            if (i == n) {
                wchar_t name[64] = L"", dom[64];
                DWORD a = 64, b = 64;
                SID_NAME_USE use;
                (void)LookupAccountSidW(NULL, u.u.User.Sid, name, &a, dom, &b, &use);
                if (n < 32) n++; else i = 0;
                (void)strncpy_s(names[i].sid, 80, sid, _TRUNCATE);
                utf8(name, names[i].name, 40);
            }
            memcpy(k->user, names[i].name, 40);
            (void)LocalFree(sid);
        }
        (void)CloseHandle(t);
    }
    (void)CloseHandle(p);
}
static Known *known(const NtProc *p, uint32_t *hint) {
    uint32_t pid = (uint32_t)(uintptr_t)p->pid;
    uint64_t born = (uint64_t)p->born.QuadPart;
    for (uint32_t i = 0; i < g_known_n; i++) {    // They come in the same order every time.
        uint32_t at = (*hint + i) % g_known_n;
        if (g_known[at].pid == pid && g_known[at].born == born) { *hint = at + 1; return &g_known[at]; }
    }
    if (g_known_n == MAN_PIDS) return NULL;
    Known *k = &g_known[g_known_n++];
    *k = (Known){ .pid = pid, .born = born, .cpu = (uint64_t)(p->user.QuadPart + p->kernel.QuadPart), .io = (uint64_t)(p->read.QuadPart + p->written.QuadPart), .file = -1 };
    wchar_t path[MAX_PATH];
    if (path_of(pid, path)) k->file = man_file(path);
    whose(k);
    return k;
}
// Whether something holds this thread back. A thread that waits for a device doesn't stop there, so its state alone doesn't tell.
static bool held(uint32_t tid) {
    typedef LONG (NTAPI *Ask)(HANDLE, ULONG, void *, ULONG, ULONG *);
    static Ask ask;
    ULONG n = 0;
    if (!ask) ask = (Ask)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
    bool yes = t && ask && ask(t, 35, &n, sizeof n, NULL) >= 0 && n > 0; // ThreadSuspendCount
    if (t) (void)CloseHandle(t);
    return yes;
}
// Suspended, by its threads: most of them say so, the others are asked.
static bool stands(const NtProc *p) {
    ULONG some = 0;
    for (ULONG i = 0; i < p->threads; i++) some += p->thread[i].state == 5 && p->thread[i].reason == 5;
    if (!some) return false;
    for (ULONG i = 0; i < p->threads && some < p->threads; i++) if ((p->thread[i].state != 5 || p->thread[i].reason != 5) && !held((uint32_t)(uintptr_t)p->thread[i].tid)) return false;
    return true;
}
typedef struct Seen { HWND h; uint32_t pid; bool hung; } Seen;
static Seen g_wins[256];
static uint32_t g_win_n;
static BOOL CALLBACK window(HWND h, LPARAM l) {
    DWORD pid = 0;
    wchar_t c[64] = L"";
    (void)l;
    if (g_win_n == ARRAYSIZE(g_wins) || !bar_has_button(h)) return TRUE;
    // Windows puts a picture of its own in the place of a window that doesn't answer. It is still that program's.
    if (GetClassNameW(h, c, 64) && wcscmp(c, L"Ghost") == 0) {
        static HWND (WINAPI *real)(HWND);
        if (!real) real = (HWND (WINAPI *)(HWND))(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "HungWindowFromGhostWindow");
        HWND r = real ? real(h) : NULL;
        if (r) h = r;
    }
    (void)GetWindowThreadProcessId(h, &pid);
    if (GetClassNameW(h, c, 64) && wcscmp(c, L"ApplicationFrameWindow") == 0) { HWND in = FindWindowExW(h, NULL, L"Windows.UI.Core.CoreWindow", NULL); if (in) (void)GetWindowThreadProcessId(in, &pid); }
    g_wins[g_win_n++] = (Seen){ h, pid, IsHungAppWindow(h) != 0 };
    return TRUE;
}
static void sample(void) {
    static uint8_t *raw;
    static ULONG cap;
    static ULONGLONG last;
    static LARGE_INTEGER freq, before;
    static ManGpuUse gpu[512];
    LARGE_INTEGER now;
    ULONG got = 0;
    if (!freq.QuadPart) (void)QueryPerformanceFrequency(&freq);
    while (!raw || g_query(5, raw, cap, &got) == (LONG)0xC0000004) { // SystemProcessInformation
        free(raw);
        cap = (got > cap ? got : cap) + 256 * 1024;
        raw = malloc(cap);
        if (!raw) { cap = 0; return; }
    }
    (void)QueryPerformanceCounter(&now);
    double s = before.QuadPart ? (double)(now.QuadPart - before.QuadPart) / (double)freq.QuadPart : 0;
    before = now;
    last = GetTickCount64();
    (void)last;
    ManPerf perf = g_perf;                        // Only this thread writes it.
    ManDisk disks[MAN_DISKS];
    ManNet nets[MAN_NETS];
    ManGpu gpus[MAN_GPUS];
    memcpy(disks, g_disks, sizeof disks); memcpy(nets, g_nets, sizeof nets); memcpy(gpus, g_gpus, sizeof gpus);
    man_perf_sample(&perf, disks, nets, gpus, s);
    uint32_t gpu_n = man_gpu_uses(gpu, ARRAYSIZE(gpu)), n = 0, hint = 0;
    double span = s * 1e7 * (perf.logical ? perf.logical : 1);
    g_win_n = 0;
    (void)EnumWindows(window, 0);
    for (uint32_t i = 0; i < g_known_n; i++) g_known[i].seen = false;
    perf.threads = perf.handles = 0;
    for (const NtProc *p = (const NtProc *)raw; n < MAN_PIDS; p = (const NtProc *)((const uint8_t *)p + p->next)) {
        Known *k = known(p, &hint);
        if (k) {
            ManProc *r = &g_next[n++];
            uint64_t cpu = (uint64_t)(p->user.QuadPart + p->kernel.QuadPart), io = (uint64_t)(p->read.QuadPart + p->written.QuadPart), net = g_full ? man_net_of(k->pid) : 0;
            const File *f = k->file >= 0 ? &g_files[k->file] : NULL;
            k->seen = true;
            *r = (ManProc){ .born = k->born, .mem = (uint64_t)p->own.QuadPart, .time = cpu, .pid = k->pid, .parent = (uint32_t)(uintptr_t)p->parent, .file = (uint32_t)(k->file + 1), .threads = p->threads, .handles = p->handles, .session = p->session, .prio = (uint32_t)p->prio };
            if (s > 0 && cpu >= k->cpu) r->cpu = (float)((double)(cpu - k->cpu) * 100.0 / span);
            if (r->cpu > 100) r->cpu = 100;
            if (s > 0 && io >= k->io) r->disk = (uint64_t)((double)(io - k->io) / s);
            if (s > 0 && net >= k->net) r->net = (uint64_t)((double)(net - k->net) / s);
            k->cpu = cpu; k->io = io; k->net = net;
            for (uint32_t i = 0; i < gpu_n; i++) if (gpu[i].pid == k->pid) r->gpu = gpu[i].use;
            bool still = k->pid > 4 && stands(p);
            if (still) r->flags |= M_SUSPENDED;
            if (k->admin) r->flags |= M_ADMIN;
            if (p->prio <= 4 && k->pid > 4) {
                HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, k->pid);
                PROCESS_POWER_THROTTLING_STATE t = { .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION };
                if (h) { if (GetProcessInformation(h, ProcessPowerThrottling, &t, sizeof t) && (t.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED)) r->flags |= M_SAVING; (void)CloseHandle(h); }
            }
            if (f) {
                static wchar_t home[MAX_PATH];
                if (!home[0]) (void)GetWindowsDirectoryW(home, MAX_PATH);
                memcpy(r->what, f->what, sizeof r->what);
                r->arch = f->arch;
                if (_wcsnicmp(f->path, home, wcslen(home)) == 0) r->flags |= M_WINDOWS;
            } else r->flags |= M_WINDOWS;
            if (p->name.text && p->name.len) { wchar_t name[128]; (void)wcsncpy_s(name, 128, p->name.text, p->name.len / 2 < 127 ? p->name.len / 2 : 127); utf8(name, r->exe, sizeof r->exe); } else if (k->pid == 0) (void)strcpy_s(r->exe, sizeof r->exe, "System Idle Process");
            memcpy(r->user, k->user, sizeof r->user);
            for (uint32_t i = 0; i < g_win_n; i++) if (g_wins[i].pid == k->pid) {
                if (!r->window) { wchar_t t[160]; r->window = (uint64_t)(uintptr_t)g_wins[i].h; r->flags |= M_WINDOW; if (InternalGetWindowText(g_wins[i].h, t, 160)) utf8(t, r->title, sizeof r->title); }
                if (g_wins[i].hung && !still) r->flags |= M_HUNG;
            }
            perf.threads += p->threads;
            perf.handles += p->handles;
        }
        if (!p->next) break;
    }
    perf.procs = n;
    uint32_t left = 0;
    for (uint32_t i = 0; i < g_known_n; i++) if (g_known[i].seen) g_known[left++] = g_known[i];
    g_known_n = left;
    AcquireSRWLockExclusive(&g_mu);
    ManProc *t = g_rows; g_rows = g_next; g_next = t;
    g_row_n = n;
    g_perf = perf;
    memcpy(g_disks, disks, sizeof disks); memcpy(g_nets, nets, sizeof nets); memcpy(g_gpus, gpus, sizeof gpus);
    ReleaseSRWLockExclusive(&g_mu);
}
static DWORD WINAPI run(void *none) {
    (void)none;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); // So that it still tells when everything is busy
    g_full = IsUserAnAdmin() && man_net_start();
    for (uint32_t turn = 0;; turn++) {
        LONG every = g_every, page = g_page, again = InterlockedExchange(&g_look_again, 0);
        if (every > 0 || again || turn < 2) {
            if (turn < 2 || again || page == 5 || turn % 10 == 0) man_services();
            sample();
            if (page == 3 || again || turn % 10 == 0) man_sessions();
            if (page == 2 && (again || turn % 5 == 0)) man_starts();
            (void)InterlockedIncrement(&g_rev);
            bar_changed();
        }
        ULONGLONG until = GetTickCount64() + (ULONGLONG)(turn == 0 ? 300 : every > 0 ? every : 60000);
        for (bool more = true; more && GetTickCount64() < until;) more = icons();
        ULONGLONG now = GetTickCount64();
        if (now < until) (void)WaitForSingleObject(g_wake, (DWORD)(until - now));
    }
}

// ---- What the window asks for ----

void bar_man_start(void) {
    if (g_wake) return;
    bar_here();
    g_query = (Query)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    g_rows = calloc(MAN_PIDS, sizeof *g_rows); g_next = calloc(MAN_PIDS, sizeof *g_next); g_known = calloc(MAN_PIDS, sizeof *g_known);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_query || !g_rows || !g_next || !g_known || !g_wake) return;
    HANDLE t = CreateThread(NULL, 0, run, NULL, 0, NULL);
    if (t) (void)CloseHandle(t);
}
uint32_t bar_man_rev(void) { return (uint32_t)g_rev; }
uint32_t bar_man_icon_rev(void) { return (uint32_t)g_icon_rev; }
// every: milliseconds, 0 for not at all. page: as in man.blood; again: look now, whatever `every` says.
void bar_man_want(uint32_t page, uint32_t every, uint32_t again) {
    bool new = InterlockedExchange(&g_page, (LONG)page) != (LONG)page || InterlockedExchange(&g_every, (LONG)every) != (LONG)every;
    if (new || again) { (void)InterlockedExchange(&g_look_again, 1); if (g_wake) (void)SetEvent(g_wake); }
}
uint64_t bar_man_procs(ManProc *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    uint32_t n = g_row_n < cap ? g_row_n : (uint32_t)cap;
    if (n) memcpy(out, g_rows, n * sizeof *out);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
void bar_man_perf(ManPerf *out) { AcquireSRWLockShared(&g_mu); *out = g_perf; ReleaseSRWLockShared(&g_mu); }
uint32_t bar_man_disk(uint64_t i, ManDisk *out) { AcquireSRWLockShared(&g_mu); bool ok = i < g_perf.disks; if (ok) *out = g_disks[i]; ReleaseSRWLockShared(&g_mu); return ok; }
uint32_t bar_man_net(uint64_t i, ManNet *out) { AcquireSRWLockShared(&g_mu); bool ok = i < g_perf.nets; if (ok) *out = g_nets[i]; ReleaseSRWLockShared(&g_mu); return ok; }
uint32_t bar_man_gpu(uint64_t i, ManGpu *out) { AcquireSRWLockShared(&g_mu); bool ok = i < g_perf.gpus; if (ok) *out = g_gpus[i]; ReleaseSRWLockShared(&g_mu); return ok; }
uint32_t bar_man_full(void) { return (IsUserAnAdmin() ? 1u : 0u) | (g_full ? 2u : 0u); }
// The picture of a program, 32 x 32 RGBA. 0: there is none, or not yet.
uint64_t bar_man_icon(uint32_t file, uint8_t *out, size_t cap) {
    uint64_t n = 0;
    AcquireSRWLockShared(&g_mu);
    if (file > 0 && (int)file <= g_file_n && g_files[file - 1].px && cap >= SIDE * SIDE * 4) { n = SIDE * SIDE * 4; memcpy(out, g_files[file - 1].px, n); }
    ReleaseSRWLockShared(&g_mu);
    return n;
}
// 0: where a program is, 1: who made it, both by file. 2: the command line of a process.
uint64_t bar_man_text(uint32_t which, uint32_t id, uint8_t *out, size_t cap) {
    wchar_t t[4096] = L"";
    if (which == 2) {
        typedef LONG (NTAPI *Ask)(HANDLE, ULONG, void *, ULONG, ULONG *);
        Ask ask = (Ask)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
        static union { NtName n; uint8_t b[70000]; } u;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
        ULONG got;
        if (p && ask && ask(p, 60, &u, sizeof u, &got) >= 0 && u.n.text) (void)wcsncpy_s(t, 4096, u.n.text, u.n.len / 2 < 4095 ? u.n.len / 2 : 4095); // ProcessCommandLineInformation
        if (p) (void)CloseHandle(p);
    } else {
        AcquireSRWLockShared(&g_mu);
        if (id > 0 && (int)id <= g_file_n) { if (which == 0) (void)wcsncpy_s(t, 4096, g_files[id - 1].path, _TRUNCATE); else (void)MultiByteToWideChar(CP_UTF8, 0, g_files[id - 1].maker, -1, t, 4096); }
        ReleaseSRWLockShared(&g_mu);
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, t, -1, (char *)out, (int)cap, NULL, NULL);
    return n > 0 ? (uint64_t)n - 1 : 0;
}
bool man_path(uint32_t file, wchar_t out[MAX_PATH]) {
    out[0] = 0;
    AcquireSRWLockShared(&g_mu);
    if (file > 0 && (int)file <= g_file_n) (void)wcsncpy_s(out, MAX_PATH, g_files[file - 1].path, _TRUNCATE);
    ReleaseSRWLockShared(&g_mu);
    return out[0] != 0;
}
uint32_t bar_man_said_rev(void) { return (uint32_t)g_said_rev; }
uint64_t bar_man_said(uint32_t *code, uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    *code = g_code;
    int n = WideCharToMultiByte(CP_UTF8, 0, g_said, -1, (char *)out, (int)cap, NULL, NULL);
    ReleaseSRWLockShared(&g_mu);
    return n > 0 ? (uint64_t)n - 1 : 0;
}

// ---- The window ----

static BOOL CALLBACK other(HWND h, LPARAM l) { if (GetPropW(h, L"AortaTasks") && h != g_host) { *(HWND *)l = h; return FALSE; } return TRUE; }
// Whether this program is to be the task manager. If one is open already, that comes to the front: 2.
// Windows only lets a program in front that has just had some input: any will do.
static void in_front(HWND h) {
    INPUT nothing = { .type = INPUT_MOUSE };
    if (GetForegroundWindow() == h) return;
    if (SendInput(1, &nothing, sizeof nothing) == 1) (void)SetForegroundWindow(h); else SwitchToThisWindow(h, TRUE);
}
uint32_t bar_man_asked(void) {
    HWND there = NULL;
    const wchar_t *a = wcsstr(GetCommandLineW(), L"--tasks");
    if (!a) return 0;
    if (wcsstr(a, L"--instead")) { (void)SetEnvironmentVariableW(L"BLOOD_UI_PAINT_ON_CPU", L"1"); return 1; }        // Of one that is about to close
    (void)EnumWindows(other, (LPARAM)&there);
    if (!there) { (void)SetEnvironmentVariableW(L"BLOOD_UI_PAINT_ON_CPU", L"1"); return 1; } // The graphics card's driver alone takes 100 MB.
    if (IsIconic(there)) (void)ShowWindow(there, SW_RESTORE);
    in_front(there);
    return 2;
}
void bar_man_host(uint64_t h, uint32_t top) {
    static int was = -1;
    HWND to = (HWND)(uintptr_t)blood_ui_win_hwnd(h);
    if (!to) return;
    if (g_host != to) {
        HINSTANCE me = GetModuleHandleW(NULL);
        (void)SetEnvironmentVariableW(L"BLOOD_UI_PAINT_ON_CPU", NULL); // Not for what is started from here
        g_host = to; (void)SetPropW(to, L"AortaTasks", (HANDLE)1); was = 0;
        (void)SendMessageW(to, WM_SETICON, ICON_BIG, (LPARAM)LoadImageW(me, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
        (void)SendMessageW(to, WM_SETICON, ICON_SMALL, (LPARAM)LoadImageW(me, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        man_drops(to);
        in_front(to);
    }
    if (was != (int)top) { was = (int)top; (void)SetWindowPos(to, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
}
// Where the window is: left and top of the whole, width and height of what is inside, in points. 0: it fills the screen or is put away.
uint32_t bar_man_place(float *out) {
    RECT r, in;
    if (!g_host || !GetWindowRect(g_host, &r) || !GetClientRect(g_host, &in) || IsIconic(g_host)) return 0;
    float k = 96.0f / (float)GetDpiForWindow(g_host);
    out[2] = (float)in.right * k; out[3] = (float)in.bottom * k;
    if (IsZoomed(g_host)) return 0;
    out[0] = (float)r.left * k; out[1] = (float)r.top * k;
    return 1;
}
// Whether a window that was there can still be reached: a screen may be gone.
uint32_t bar_man_fits(float x, float y) { return MonitorFromPoint((POINT){ (LONG)x + 120, (LONG)y + 16 }, MONITOR_DEFAULTTONULL) != NULL; }
void bar_man_copy(const uint8_t *text, size_t len) {
    if (bar_noted("copy", text, len) || !len || len > 8192 || !OpenClipboard(g_host)) return;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (len + 1) * 2);
    wchar_t *w = g ? GlobalLock(g) : NULL;
    if (w) { w[MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, w, (int)len)] = 0; (void)GlobalUnlock(g); (void)EmptyClipboard(); if (!SetClipboardData(CF_UNICODETEXT, g)) (void)GlobalFree(g); }
    (void)CloseClipboard();
}
// Opens the task manager from the bar.
void bar_man_open(void) {
    wchar_t exe[MAX_PATH], line[MAX_PATH + 16];
    STARTUPINFOW s = { .cb = sizeof s };
    PROCESS_INFORMATION p;
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH) || swprintf_s(line, MAX_PATH + 16, L"\"%s\" --tasks", exe) < 0) return;
    (void)AllowSetForegroundWindow(ASFW_ANY);
    if (CreateProcessW(exe, line, NULL, NULL, FALSE, 0, NULL, NULL, &s, &p)) { (void)CloseHandle(p.hThread); (void)CloseHandle(p.hProcess); }
}

// ---- What can be done with a process ----

enum { DO_END = 1, DO_TREE, DO_PRIORITY, DO_CORES, DO_SAVE, DO_WAKE, DO_DUMP, DO_FOLDER, DO_ABOUT, DO_SHOW, DO_CLOSE, DO_AGAIN, DO_PAUSE, DO_RESUME, DO_REDO };
typedef struct Job { uint32_t what, pid; uint64_t born, arg; } Job;

static ManProc *copy(uint32_t *n) {
    ManProc *all = malloc(MAN_PIDS * sizeof *all);
    *n = all ? (uint32_t)bar_man_procs(all, MAN_PIDS) : 0;
    return all;
}
// The same process that the user saw, and not another that has its number by now.
static HANDLE open_it(uint32_t pid, uint64_t born, DWORD access) {
    FILETIME a, b, c, d;
    HANDLE p = OpenProcess(access | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p && (!GetProcessTimes(p, &a, &b, &c, &d) || ((uint64_t)a.dwHighDateTime << 32 | a.dwLowDateTime) != born)) { (void)CloseHandle(p); SetLastError(ERROR_NOT_FOUND); return NULL; }
    return p;
}
// In a test nothing but a program made for it is touched; what would have been done is written down.
static bool spared(const ManProc *r, uint32_t what) {
    char t[128];
    if (!man_testing() || strncmp(r->exe, "victim", 6) == 0) return false;
    int n = sprintf_s(t, sizeof t, "%u %s", what, r->exe);
    if (n > 0) (void)bar_noted("man", (const uint8_t *)t, (size_t)n);
    return true;
}
static DWORD end_one(const ManProc *r) {
    if (spared(r, DO_END)) return 0;
    HANDLE p = open_it(r->pid, r->born, PROCESS_TERMINATE);
    if (!p) return GetLastError() == ERROR_NOT_FOUND || GetLastError() == ERROR_INVALID_PARAMETER ? 0 : GetLastError();
    DWORD e = TerminateProcess(p, 1) ? 0 : GetLastError();
    (void)CloseHandle(p);
    return e;
}
static DWORD end_tree(const ManProc *all, uint32_t n, const ManProc *r, int deep) {
    DWORD e = end_one(r);
    for (uint32_t i = 0; i < n && deep < 32 && !e; i++) if (all[i].parent == r->pid && all[i].pid != r->pid && all[i].born >= r->born && all[i].pid != GetCurrentProcessId()) (void)end_tree(all, n, &all[i], deep + 1);
    return e;
}
static BOOL CALLBACK shut(HWND h, LPARAM pid) { DWORD p; (void)GetWindowThreadProcessId(h, &p); if (p == (DWORD)pid && bar_has_button(h)) (void)PostMessageW(h, WM_CLOSE, 0, 0); return TRUE; }
static DWORD dump(const ManProc *r, wchar_t *to) {
    typedef BOOL (WINAPI *Write)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, void *, void *, void *);
    wchar_t dir[MAX_PATH], name[64] = L"";
    HMODULE lib = LoadLibraryExW(L"dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    Write write = lib ? (Write)(void *)GetProcAddress(lib, "MiniDumpWriteDump") : NULL;
    HANDLE p = open_it(r->pid, r->born, PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE);
    if (!p) return GetLastError();
    (void)GetTempPathW(MAX_PATH, dir);
    (void)MultiByteToWideChar(CP_UTF8, 0, r->exe, -1, name, 60);
    wchar_t *dot = wcsrchr(name, L'.');
    if (dot) *dot = 0;
    (void)swprintf_s(to, MAX_PATH, L"%s%s (%u).dmp", dir, name, r->pid);
    HANDLE f = CreateFileW(to, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD e = f == INVALID_HANDLE_VALUE ? GetLastError() : write && write(p, r->pid, f, MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithUnloadedModules | MiniDumpWithFullMemoryInfo | MiniDumpWithThreadInfo, NULL, NULL, NULL) ? 0 : ERROR_GEN_FAILURE;
    if (f != INVALID_HANDLE_VALUE) (void)CloseHandle(f);
    if (e) (void)DeleteFileW(to);
    (void)CloseHandle(p);
    return e;
}
static void in_folder(const wchar_t *path) {
    if (man_testing()) { char t[600]; int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, t, sizeof t, NULL, NULL); if (n > 1) (void)bar_noted("folder", (const uint8_t *)t, (size_t)n - 1); return; }
    PIDLIST_ABSOLUTE id = ILCreateFromPathW(path);
    if (id) { (void)SHOpenFolderAndSelectItems(id, 0, NULL, 0); ILFree(id); }
}
static bool stands_now(uint32_t pid) {
    THREADENTRY32 t = { .dwSize = sizeof t };
    uint32_t n = 0;
    bool all = true;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (s == INVALID_HANDLE_VALUE) return false;
    for (BOOL k = Thread32First(s, &t); k && all; k = Thread32Next(s, &t)) if (t.th32OwnerProcessID == pid) { n++; all = held(t.th32ThreadID); }
    (void)CloseHandle(s);
    return n && all;
}
static DWORD hold(const ManProc *r, bool on) {
    typedef LONG (NTAPI *Do)(HANDLE);
    Do f = (Do)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), on ? "NtSuspendProcess" : "NtResumeProcess");
    if (r->pid == GetCurrentProcessId()) return 0;
    HANDLE p = open_it(r->pid, r->born, PROCESS_SUSPEND_RESUME);
    if (!p) return GetLastError();
    DWORD e = 0;
    // Paused once is enough, and resumed is resumed, however often it was paused.
    for (int i = 0; i < (on ? 1 : 20) && !e && stands_now(r->pid) != on; i++) e = f && f(p) >= 0 ? 0 : ERROR_ACCESS_DENIED;
    (void)CloseHandle(p);
    return e;
}
static BOOL CALLBACK any(HWND h, LPARAM to) { uint32_t *q = (uint32_t *)to; DWORD p; (void)GetWindowThreadProcessId(h, &p); if (p == q[0] && bar_has_button(h)) { q[1] = 1; return FALSE; } return TRUE; }
static bool windows_of(uint32_t pid) { uint32_t q[2] = { pid, 0 }; (void)EnumWindows(any, (LPARAM)q); return q[1] != 0; }
// Starts it as the user, also when we are an administrator: the program wasn't one.
static DWORD start_plain(const wchar_t *path, wchar_t *line, const wchar_t *dir, bool admin) {
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi = { 0 };
    BOOL ok = FALSE;
    if (IsUserAnAdmin() && !admin) {
        DWORD shell = 0;
        HANDLE p = NULL, t = NULL, own = NULL;
        (void)GetWindowThreadProcessId(GetShellWindow(), &shell);
        ok = shell && (p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shell)) != NULL && OpenProcessToken(p, TOKEN_DUPLICATE, &t) && DuplicateTokenEx(t, TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID, NULL, SecurityImpersonation, TokenPrimary, &own)
            && CreateProcessWithTokenW(own, 0, path, line, 0, NULL, dir, &si, &pi);
        DWORD e = ok ? 0 : GetLastError();
        if (own) (void)CloseHandle(own);
        if (t) (void)CloseHandle(t);
        if (p) (void)CloseHandle(p);
        SetLastError(e);
    } else ok = CreateProcessW(path, line, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, dir, &si, &pi);
    if (!ok) return GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    (void)CloseHandle(pi.hThread); (void)CloseHandle(pi.hProcess);
    return 0;
}
// Closes a program as its X would, and starts it again the way it was started. If it asks something first, it stays.
static DWORD redo(const ManProc *r, const wchar_t *path, const wchar_t *name, wchar_t say[260]) {
    static const wchar_t apps[] = L"\\WindowsApps\\";
    wchar_t line[4096] = L"", id[200] = L"", dir[MAX_PATH];
    uint8_t text[8192];
    UINT32 idn = ARRAYSIZE(id);
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)bar_man_text(2, r->pid, text, sizeof text), line, 4095);
    line[n > 0 ? n : 0] = 0;
    if (!path[0]) return ERROR_ACCESS_DENIED;
    if (!line[0]) (void)swprintf_s(line, 4096, L"\"%s\"", path);
    (void)wcscpy_s(dir, MAX_PATH, path);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    HANDLE p = open_it(r->pid, r->born, PROCESS_TERMINATE | SYNCHRONIZE);
    if (!p) return GetLastError();
    (void)hold(r, false);                         // Or it could not close.
    LONG store = GetApplicationUserModelId(p, &idn, id);
    bool gone = false;
    if (windows_of(r->pid)) {
        (void)EnumWindows(shut, (LPARAM)r->pid);
        for (int i = 0; i < 60 && !gone; i++) { gone = WaitForSingleObject(p, 100) == WAIT_OBJECT_0; if (i > 20 && !windows_of(r->pid)) break; }
        if (!gone && windows_of(r->pid)) { (void)CloseHandle(p); (void)swprintf_s(say, 260, L"%.80s is still open. It may be asking you something", name); man_say(0, say); return 0; }
    }
    // Without windows there is nothing left to lose.
    DWORD e = gone || TerminateProcess(p, 1) ? 0 : GetLastError();
    if (!e) (void)WaitForSingleObject(p, 5000);
    (void)CloseHandle(p);
    if (e) return e;
    Sleep(300);                                   // Its helpers go after it; some look for each other when they start.
    if (store == ERROR_SUCCESS && id[0] && wcsstr(path, apps)) {
        wchar_t to[260];
        (void)swprintf_s(to, 260, L"shell:AppsFolder\\%s", id);
        e = (INT_PTR)ShellExecuteW(NULL, NULL, to, NULL, NULL, SW_SHOWNORMAL) > 32 ? 0 : ERROR_FILE_NOT_FOUND;
    } else e = start_plain(path, line, dir, (r->flags & M_ADMIN) != 0);
    if (!e) { (void)swprintf_s(say, 260, L"%.80s has started again", name); man_say(0, say); }
    return e;
}
static DWORD WINAPI work(void *arg) {
    Job j = *(Job *)arg;
    free(arg);
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    uint32_t n;
    ManProc *all = copy(&n), *r = NULL;
    wchar_t path[MAX_PATH] = L"", name[128] = L"", say[260] = L"";
    for (uint32_t i = 0; i < n; i++) if (all[i].pid == j.pid && all[i].born == j.born) r = &all[i];
    if (!r) { free(all); return 0; }              // Gone already
    AcquireSRWLockShared(&g_mu);
    if (r->file) (void)wcsncpy_s(path, MAX_PATH, g_files[r->file - 1].path, _TRUNCATE);
    ReleaseSRWLockShared(&g_mu);
    (void)MultiByteToWideChar(CP_UTF8, 0, r->what[0] ? r->what : r->exe, -1, name, 128);
    DWORD e = 0;
    HANDLE p = NULL;
    switch (j.what) {
    case DO_END: e = end_one(r); break;
    case DO_TREE: e = end_tree(all, n, r, 0); break;
    case DO_CLOSE: if (!spared(r, j.what)) { (void)hold(r, false); (void)EnumWindows(shut, (LPARAM)r->pid); } break;
    case DO_SHOW: if (!man_testing()) bar_show_window((HWND)(uintptr_t)r->window); break;
    case DO_FOLDER: if (path[0]) in_folder(path); break;
    case DO_ABOUT:
        if (path[0] && !man_testing()) {
            SHELLEXECUTEINFOW x = { .cbSize = sizeof x, .fMask = SEE_MASK_INVOKEIDLIST, .lpVerb = L"properties", .lpFile = path, .nShow = SW_SHOW };
            MSG m;
            if (ShellExecuteExW(&x)) while (GetMessageW(&m, NULL, 0, 0) > 0) { (void)TranslateMessage(&m); (void)DispatchMessageW(&m); } // Its page lives as long as this thread.
        }
        break;
    case DO_DUMP:
        if (spared(r, j.what)) break;
        man_say(0, L"Writing the dump...");
        e = dump(r, path);
        if (!e) { (void)swprintf_s(say, 260, L"Dump written: %s", path); man_say(0, say); in_folder(path); }
        break;
    case DO_AGAIN:                                // Explorer: the desktop and Windows' taskbar come back by themselves, or with a little help.
        if (spared(r, j.what)) break;
        e = end_one(r);
        for (int i = 0; i < 40 && !e; i++) { Sleep(100); if (i > 5 && GetShellWindow()) break; if (i == 39) (void)ShellExecuteW(NULL, NULL, L"explorer.exe", NULL, NULL, SW_SHOW); }
        break;
    case DO_PAUSE: case DO_RESUME: if (!spared(r, j.what)) e = hold(r, j.what == DO_PAUSE); break;
    case DO_REDO: if (!spared(r, j.what)) e = redo(r, path, name, say); break;
    case DO_PRIORITY: case DO_CORES: case DO_SAVE: case DO_WAKE:
        if (spared(r, j.what)) break;
        p = open_it(r->pid, r->born, PROCESS_SET_INFORMATION);
        if (!p) { e = GetLastError(); break; }
        BOOL ok = TRUE;
        if (j.what == DO_PRIORITY) ok = SetPriorityClass(p, (DWORD)j.arg);
        else if (j.what == DO_CORES) ok = SetProcessAffinityMask(p, (DWORD_PTR)j.arg);
        else {
            PROCESS_POWER_THROTTLING_STATE t = { .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION, .ControlMask = j.what == DO_SAVE ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0, .StateMask = j.what == DO_SAVE ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0 };
            ok = SetProcessInformation(p, ProcessPowerThrottling, &t, sizeof t) && SetPriorityClass(p, j.what == DO_SAVE ? IDLE_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
        }
        if (!ok) e = GetLastError();
        (void)CloseHandle(p);
        break;
    default: break;
    }
    if (e) {
        if (e == ERROR_ACCESS_DENIED) (void)swprintf_s(say, 260, L"Windows doesn't let you do that with %s", name);
        else (void)swprintf_s(say, 260, L"That didn't work with %s (error %lu)", name, e);
        man_say(e, say);
    }
    free(all);
    bar_man_want((uint32_t)g_page, (uint32_t)g_every, 1);
    return 0;
}
void bar_man_do(uint32_t what, uint32_t pid, uint64_t born, uint64_t arg) {
    Job *j = malloc(sizeof *j);
    if (!j) return;
    *j = (Job){ what, pid, born, arg };
    HANDLE t = CreateThread(NULL, 0, work, j, 0, NULL);
    if (t) (void)CloseHandle(t); else free(j);
}
// Which processors a process may use, and which there are. False: Windows doesn't say.
uint32_t bar_man_cores(uint32_t pid, uint64_t *mine, uint64_t *all) {
    DWORD_PTR a = 0, b = 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool ok = p && GetProcessAffinityMask(p, &a, &b);
    if (p) (void)CloseHandle(p);
    *mine = a; *all = b;
    return ok;
}
void bar_man_again(void) { bar_man_want((uint32_t)g_page, (uint32_t)g_every, 1); }
