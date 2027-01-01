// A newer Aorta: asks GitHub what the newest release is, fetches it when the user says so, and lets it take over without the
// bar ever being away. The new copy starts out of sight, gets everything it shows, says so, and only then does the old one go.
// What the release's small file means is worked out in `update.blood`. Nothing is fetched but from the address below, and
// nothing is run that hasn't the checksum the release tells.
#include "bar_win.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <dwmapi.h>
#include <stdio.h>

#define HOME L"https://github.com/qarlus/aorta"
enum { U_NOTHING, U_LOOKING, U_NEWEST, U_THERE, U_FETCHING, U_STARTING, U_NO_ANSWER, U_BROKEN, U_NO_ROOM, U_FAILED }; // In settings.blood
enum { DAY_MS = 24 * 60 * 60 * 1000, SETTLE_MS = 60000, START_MS = 20000 };

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarUpdate g_now;
static Release g_release;
static char g_mine[20];
static volatile LONG g_busy, g_gone, g_waiting;
static ULONGLONG g_began, g_looked;
static uint64_t g_keep[3], g_kept[3];             // The focus timer: when it ends, what is left, the whole of it
static HANDLE g_old, g_ready_ev, g_left_ev;

static void say(uint32_t state, uint32_t done) {
    AcquireSRWLockExclusive(&g_mu);
    bool new = g_now.state != state || g_now.done != done;
    g_now.state = state;
    g_now.done = done;
    memcpy(g_now.version, g_release.version, sizeof g_now.version);
    g_now.rev += new;
    ReleaseSRWLockExclusive(&g_mu);
    if (new) bar_changed();
}
static bool base(wchar_t out[300]) {
    DWORD n = bar_testing() ? GetEnvironmentVariableW(L"AORTA_UPDATES", out, 300) : 0;
    if (n == 0 || n >= 300) (void)wcscpy_s(out, 300, HOME);
    return n > 0;
}

// Hands what is at `url` to `take`, piece by piece. False if it isn't there, or `take` says so.
bool bar_fetch(const wchar_t *url, bool (*take)(void *, const uint8_t *, DWORD), void *who) {
    wchar_t host[200], path[600];
    URL_COMPONENTS u = { .dwStructSize = sizeof u, .lpszHostName = host, .dwHostNameLength = ARRAYSIZE(host), .lpszUrlPath = path, .dwUrlPathLength = ARRAYSIZE(path) };
    if (!WinHttpCrackUrl(url, 0, 0, &u)) return false;
    bool ok = false;
    DWORD code = 0, n = sizeof code;
    HINTERNET s = WinHttpOpen(L"Aorta", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0), c = NULL, r = NULL;
    if (s) (void)WinHttpSetTimeouts(s, 10000, 10000, 10000, 20000);
    if (s) c = WinHttpConnect(s, host, u.nPort, 0);
    if (c) r = WinHttpOpenRequest(c, L"GET", path, NULL, NULL, NULL, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (r && WinHttpSendRequest(r, L"Cache-Control: no-cache", (DWORD)-1, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL)
        && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &n, NULL) && code == 200) {
        uint8_t b[32768];
        DWORD got = 0;
        for (;;) {
            if (!WinHttpReadData(r, b, sizeof b, &got)) break;
            if (got == 0) { ok = true; break; }
            if (!take(who, b, got)) break;
        }
    }
    if (r) (void)WinHttpCloseHandle(r);
    if (c) (void)WinHttpCloseHandle(c);
    if (s) (void)WinHttpCloseHandle(s);
    return ok;
}

// ---- What the newest one is ----

typedef struct { uint8_t t[400]; size_t n; } Note;
static bool take_note(void *who, const uint8_t *b, DWORD n) {
    Note *o = who;
    if (o->n + n > sizeof o->t) return false;
    memcpy(o->t + o->n, b, n);
    o->n += n;
    return true;
}
static bool newest(Release *out) {
    wchar_t url[400], at[300];
    Note o = { 0 };
    (void)base(at);
    (void)swprintf_s(url, ARRAYSIZE(url), L"%s/releases/latest/download/version.txt", at);
    return bar_fetch(url, take_note, &o) && aorta_release(o.t, o.n, (const uint8_t *)g_mine, strlen(g_mine), out);
}
static DWORD WINAPI look(void *arg) {
    bool asked = arg != NULL;
    Release r = { 0 };
    if (asked) say(U_LOOKING, 0);
    bool ok = newest(&r);
    if (ok) { AcquireSRWLockExclusive(&g_mu); g_release = r; ReleaseSRWLockExclusive(&g_mu); say(r.newer ? U_THERE : U_NEWEST, 0); }
    else if (asked) say(U_NO_ANSWER, 0);
    (void)InterlockedExchange(&g_busy, 0);
    return 0;
}

// ---- What is new in each version ----

enum { CHANGES_MOST = 256 * 1024 };
static char *g_changes;                           // Under g_mu, as is its length
static size_t g_changes_n;
static volatile LONG g_changes_state;             // 1 on its way, 2 there, 3 no answer. In settings.blood
typedef struct { char *t; size_t n; } Text;
static bool take_text(void *who, const uint8_t *b, DWORD n) {
    Text *o = who;
    char *more = o->n + n <= CHANGES_MOST ? realloc(o->t, o->n + n) : NULL;
    if (!more) return false;
    memcpy(more + o->n, b, n);
    o->t = more;
    o->n += n;
    return true;
}
static DWORD WINAPI read_changes(void *arg) {
    wchar_t url[400], at[300];
    Text o = { 0 };
    (void)arg;
    bool ok = (base(at) || !bar_testing()) && swprintf_s(url, ARRAYSIZE(url), L"%s/releases/latest/download/changes.md", at) > 0 && bar_fetch(url, take_text, &o) && o.n > 0;
    AcquireSRWLockExclusive(&g_mu);
    if (ok) { char *old = g_changes; g_changes = o.t; g_changes_n = o.n; o.t = old; }
    g_changes_state = ok || g_changes ? 2 : 3;
    g_now.rev++;
    ReleaseSRWLockExclusive(&g_mu);
    free(o.t);
    bar_changed();
    return 0;
}
void bar_changes_want(void) {
    if (InterlockedExchange(&g_changes_state, 1) == 1) return;
    if (!bar_spawn(read_changes, NULL, 256)) g_changes_state = 3;
}
uint32_t bar_changes_state(void) { return (uint32_t)g_changes_state; }
// How long it is, also when it doesn't fit.
size_t bar_changes(uint8_t *out, size_t room) {
    AcquireSRWLockShared(&g_mu);
    size_t n = g_changes_n;
    if (n && n <= room) memcpy(out, g_changes, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}

// ---- Getting it ----

typedef struct { HANDLE f; BCRYPT_HASH_HANDLE hash; uint64_t n; } Load;
static bool take_load(void *who, const uint8_t *b, DWORD n) {
    Load *l = who;
    DWORD did = 0;
    l->n += n;
    if (l->n > g_release.size || BCryptHashData(l->hash, (PUCHAR)b, n, 0) != 0 || !WriteFile(l->f, b, n, &did, NULL) || did != n) return false;
    say(U_FETCHING, (uint32_t)(l->n * 100 / g_release.size));
    return true;
}
// The program next to ours, as `to`, if it is what the release says.
static uint32_t load(const wchar_t *to) {
    wchar_t url[400], at[300];
    BCRYPT_ALG_HANDLE alg = NULL;
    uint8_t sum[32] = { 0 };
    Load l = { .f = CreateFileW(to, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) };
    if (l.f == INVALID_HANDLE_VALUE) return U_NO_ROOM;
    (void)base(at);
    (void)swprintf_s(url, ARRAYSIZE(url), L"%s/releases/download/v%hs/Aorta.exe", at, g_release.version);
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 && BCryptCreateHash(alg, &l.hash, NULL, 0, NULL, 0, 0) == 0;
    bool came = ok && bar_fetch(url, take_load, &l);
    ok = came && l.n == g_release.size && BCryptFinishHash(l.hash, sum, sizeof sum, 0) == 0 && memcmp(sum, g_release.sum, sizeof sum) == 0 && FlushFileBuffers(l.f);
    if (l.hash) (void)BCryptDestroyHash(l.hash);
    if (alg) (void)BCryptCloseAlgorithmProvider(alg, 0);
    (void)CloseHandle(l.f);
    if (!ok) (void)DeleteFileW(to);
    return ok ? U_STARTING : came || l.n > g_release.size ? U_BROKEN : U_NO_ANSWER;
}
static HANDLE event_of(const wchar_t *what, DWORD pid, bool make) {
    wchar_t name[80];
    (void)swprintf_s(name, ARRAYSIZE(name), L"Local\\Aorta-%s-%lu", what, pid);
    return make ? CreateEventW(NULL, TRUE, FALSE, name) : OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, name);
}
// Clears away what earlier copies of `exe` are called, and gives the first such name that is free. More than one, as a window
// of its own (the task manager) can still run from a copy of two updates ago. False if there is none.
bool bar_old_name(const wchar_t *exe, wchar_t *out, size_t room, bool *left) {
    wchar_t name[MAX_PATH + 48];
    bool found = false, stays = false;
    for (int i = 1; i <= 20; i++) {
        if (swprintf_s(name, ARRAYSIZE(name), i == 1 ? L"%s.old" : L"%s.old%d", exe, i) <= 0) return false;
        if (!DeleteFileW(name) && GetLastError() != ERROR_FILE_NOT_FOUND) stays = true;
        else if (!found) found = wcscpy_s(out, room, name) == 0;
    }
    if (left) *left = stays;
    return found;
}
// A program that runs can't be written to, but it can be called something else.
static uint32_t take_over(const wchar_t *exe, const wchar_t *new, const wchar_t *old) {
    wchar_t line[MAX_PATH + 160];
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION p = { 0 };
    DWORD me = GetCurrentProcessId();
    if (!MoveFileExW(exe, old, 0)) return U_NO_ROOM;
    if (!MoveFileExW(new, exe, 0)) { (void)MoveFileExW(old, exe, 0); return U_NO_ROOM; }
    // New ones: a copy that came with an update itself still has those of the copy before it, which say that all is ready.
    g_ready_ev = event_of(L"ready", me, true);
    g_left_ev = event_of(L"left", me, true);
    if (g_ready_ev) (void)ResetEvent(g_ready_ev);
    if (g_left_ev) (void)ResetEvent(g_left_ev);
    (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" --after %lu %llu %llu %llu", exe, me, (unsigned long long)g_keep[0], (unsigned long long)g_keep[1], (unsigned long long)g_keep[2]);
    bool ok = g_ready_ev && g_left_ev && CreateProcessW(exe, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &p);
    if (ok) {
        HANDLE any[2] = { g_ready_ev, p.hProcess };
        ok = WaitForMultipleObjects(2, any, FALSE, START_MS) == WAIT_OBJECT_0;
        if (!ok) { (void)TerminateProcess(p.hProcess, 1); (void)WaitForSingleObject(p.hProcess, 5000); }
        (void)CloseHandle(p.hThread);
        (void)CloseHandle(p.hProcess);
    }
    if (ok) return U_STARTING;
    // Back to how it was.
    (void)MoveFileExW(exe, new, MOVEFILE_REPLACE_EXISTING);
    (void)MoveFileExW(old, exe, 0);
    (void)DeleteFileW(new);
    return U_FAILED;
}
static DWORD WINAPI get(void *arg) {
    wchar_t exe[MAX_PATH], new[MAX_PATH + 8], old[MAX_PATH + 8];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    (void)arg;
    uint32_t st = U_NO_ROOM;
    say(U_FETCHING, 0);
    if (n && n < MAX_PATH) {
        (void)swprintf_s(new, ARRAYSIZE(new), L"%s.new", exe);
        st = load(new);
        if (st == U_STARTING && !bar_old_name(exe, old, ARRAYSIZE(old), NULL)) st = U_NO_ROOM;
        if (st == U_STARTING) { say(st, 0); st = take_over(exe, new, old); }
    }
    if (st == U_STARTING) { (void)InterlockedExchange(&g_gone, 1); bar_changed(); return 0; }
    say(st, 0);
    (void)InterlockedExchange(&g_busy, 0);
    return 0;
}

// ---- The newer one, that takes over ----

void bar_update_line(const wchar_t *line) {
    g_began = GetTickCount64();
    const wchar_t *a = wcsstr(line, L"--after ");
    if (!a) return;
    wchar_t *at = NULL;
    DWORD pid = wcstoul(a + 8, &at, 10);
    for (int i = 0; i < 3; i++) g_kept[i] = _wcstoui64(at, &at, 10);
    // The one before us keeps these for as long as it waits for us.
    g_ready_ev = event_of(L"ready", pid, false);
    g_left_ev = event_of(L"left", pid, false);
    g_old = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
    g_waiting = g_ready_ev && g_left_ev && g_old;
}
bool bar_update_after(void) { return g_waiting != 0; }
uint32_t bar_update_waiting(void) { return (uint32_t)g_waiting; }
uint64_t bar_update_kept(uint32_t which) { return which < 3 ? g_kept[which] : 0; }
static DWORD WINAPI follow_on(void *arg) {
    wchar_t exe[MAX_PATH], old[MAX_PATH + 8];
    bool left = true;
    HANDLE any[2] = { g_left_ev, g_old };
    (void)arg;
    if (WaitForMultipleObjects(2, any, FALSE, 8000) == WAIT_TIMEOUT) (void)TerminateProcess(g_old, 0); // It hangs, and two bars are one too many.
    bar_desk_begin();
    // The guard of the old one stays for a minute, in case we don't last. Then its file can go.
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n && n < MAX_PATH) for (int i = 0; i < 60 && left; i++) { (void)bar_old_name(exe, old, ARRAYSIZE(old), &left); if (left) Sleep(1500); }
    return 0;
}
void bar_update_ready(uint64_t host) {
    extern float bar_frame(uint64_t, uint32_t);
    if (!InterlockedExchange(&g_waiting, 0)) return;
    (void)bar_frame(host, 0);
    HWND me = bar_window();
    if (me) (void)SetWindowPos(me, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    (void)DwmFlush();
    (void)SetEvent(g_ready_ev);
    (void)bar_spawn(follow_on, NULL, 256);
}

// ---- The older one, that goes ----

uint32_t bar_update_gone(void) { return (uint32_t)InterlockedCompareExchange(&g_gone, 2, 1) == 1u; }
bool bar_update_leaving(void) { return g_gone != 0; }
void bar_update_left(void) { if (g_left_ev) (void)SetEvent(g_left_ev); }
void bar_update_keep(uint64_t ends, uint64_t left, uint64_t whole) { g_keep[0] = ends; g_keep[1] = left; g_keep[2] = whole; }

// ---- For the Blood side ----

static void start(LPTHREAD_START_ROUTINE f, void *arg) {
    if (InterlockedExchange(&g_busy, 1)) return;
    if (!bar_spawn(f, arg, 512)) (void)InterlockedExchange(&g_busy, 0);
}
// `now`: the user asks. Otherwise once a day, and not while the PC is still starting.
void bar_update_look(const uint8_t *mine, size_t len, uint32_t now) {
    wchar_t at[300];
    ULONGLONG t = GetTickCount64();
    if (g_busy || len >= sizeof g_mine) return;
    if (!now && (t - g_began < SETTLE_MS || (g_looked && t - g_looked < DAY_MS) || (bar_testing() && !base(at)))) return;
    memcpy(g_mine, mine, len);
    g_mine[len] = 0;
    g_looked = t;
    start(look, now ? &g_now : NULL);
}
void bar_update_go(void) { if (g_release.newer) start(get, NULL); }
uint32_t bar_update_rev(void) { return g_now.rev; }
void bar_update_read(BarUpdate *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_now;
    ReleaseSRWLockShared(&g_mu);
}
