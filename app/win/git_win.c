// What GitHub knows of the user, through the `gh` they are signed in with: Aorta never sees a token. What to ask and what the
// answers mean is worked out in `git.blood`. One thread, asleep in between; it only ever reads.
#include "bar_win.h"
#include <stdio.h>

enum { GH_TOLD = 1, GH_MISSING, GH_OUT, GH_SILENT };                                   // In git.blood
enum { REST_MS = 30 * 60000, SEEN_MS = 5 * 60000, RETRY_MS = 2 * 60000, IDLE_MS = 10 * 60000, SOON_MS = 5000, FIRST_MS = 5000, PAGES = 40 };
#define TEXT_OF(s) (const uint8_t *)(s), strlen(s)

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarGit g_git;
static bool g_busy;
static volatile LONG g_want, g_again, g_fixing, g_rev;
static HANDLE g_wake, g_bell;                     // g_bell: rung from the terminal for signing in

static bool there(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
// AORTA_GIT: in a test, a program that plays gh. "real": the user's own after all.
static bool program(wchar_t out[MAX_PATH]) {
    static wchar_t dirs[32768];
    if (bar_testing()) {
        DWORD n = GetEnvironmentVariableW(L"AORTA_GIT", out, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return false;
        if (wcscmp(out, L"real") != 0) return there(out);
    }
    // The folders of PATH only, not the one we happen to be in. It may have come since we started.
    if (GetEnvironmentVariableW(L"PATH", dirs, ARRAYSIZE(dirs)) && SearchPathW(dirs, L"gh.exe", NULL, MAX_PATH, out, NULL) > 0 && there(out)) return true;
    DWORD n = GetEnvironmentVariableW(L"ProgramFiles", out, MAX_PATH - 24);
    return n > 0 && n < MAX_PATH - 24 && wcscat_s(out, MAX_PATH, L"\\GitHub CLI\\gh.exe") == 0 && there(out);
}
// One question. True if that was an answer; `more` is what it left to ask for. Otherwise `state` says why not.
static bool ask(const wchar_t *exe, uint32_t step, const char *next, BarGit *g, char *more, size_t room, uint32_t *state) {
    static uint8_t say[4096];
    static wchar_t line[4096 + MAX_PATH + 8];
    size_t n = aorta_git_say(step, g, TEXT_OF(next), say, sizeof say);
    int at = swprintf_s(line, MAX_PATH + 8, L"\"%s\" ", exe);
    int k = n && at > 0 ? MultiByteToWideChar(CP_UTF8, 0, (const char *)say, (int)n, line + at, 4096) : 0;
    char *out = NULL, *err = NULL;
    if (k <= 0) { *state = GH_SILENT; return false; }
    line[at + k] = 0;
    int code = bar_ask_program(line, L"GH_PROMPT_DISABLED=1", 40000, &out, &err);
    TIME_ZONE_INFORMATION z;
    DWORD summer = GetTimeZoneInformation(&z);
    int64_t ahead = -60ll * (z.Bias + (summer == TIME_ZONE_ID_DAYLIGHT ? z.DaylightBias : summer == TIME_ZONE_ID_STANDARD ? z.StandardBias : 0));
    // An organization that wants another sign-in makes it end with an error, although the rest is there.
    g->state = 0;
    n = out ? aorta_git_heard(step, TEXT_OF(out), bar_now_s(), ahead, g, (uint8_t *)more, room - 1) : 0;
    more[n] = 0;
    bool ok = g->state == GH_TOLD;
    if (!ok) *state = aorta_git_why(TEXT_OF(err ? err : ""), code);
    free(out);
    free(err);
    return ok;
}
static uint32_t look(BarGit *g) {
    static char more[8192], next[256];
    wchar_t exe[MAX_PATH];
    uint32_t state = GH_MISSING;
    if (!program(exe) || !ask(exe, 0, "", g, more, sizeof more, &state) || !ask(exe, 1, "", g, more, sizeof more, &state)) return state;
    // What a repository has beyond its first hundred. Too much of that is left out rather than asked for all day.
    char *rest = NULL;
    int left = PAGES;
    for (char *one = strtok_s(more, "\n", &rest); one && left > 0 && g_want; one = strtok_s(NULL, "\n", &rest)) {
        (void)strcpy_s(next, sizeof next, strlen(one) < sizeof next ? one : "");
        while (next[0] && left-- > 0 && g_want) {
            char on[256];
            // Half of it would look like days without work.
            if (!ask(exe, 2, next, g, on, sizeof on, &state)) return state;
            memcpy(next, on, sizeof next);
        }
    }
    return GH_TOLD;
}
static void tell(bool busy) {
    g_busy = busy;
    (void)InterlockedIncrement(&g_rev);
    bar_changed();
}
static DWORD WINAPI run(void *arg) {
    static BarGit work;
    ULONGLONG asked = 0, due = GetTickCount64() + FIRST_MS;    // The start of the PC, or of the bar, has enough to do.
    (void)arg;
    for (;;) {
        ULONGLONG now = GetTickCount64();
        LONG want = g_want;
        LASTINPUTINFO in = { .cbSize = sizeof in };
        if (InterlockedExchange(&g_again, 0) && (!asked || asked + SOON_MS < now)) due = 0;
        if (want == 2 && (!asked || (g_git.state != GH_TOLD ? asked + SOON_MS : asked + SEEN_MS) < now)) due = 0;
        // Nobody is there to see it.
        if (want == 1 && asked && due <= now && due && GetLastInputInfo(&in) && GetTickCount() - in.dwTime > IDLE_MS) due = now + 60000;
        if (want && due <= now) {
            AcquireSRWLockExclusive(&g_mu);
            work = g_git;
            tell(true);
            ReleaseSRWLockExclusive(&g_mu);
            uint32_t state = look(&work);
            asked = GetTickCount64();
            AcquireSRWLockExclusive(&g_mu);
            if (state == GH_TOLD) { work.state = state; work.asked = bar_now_s(); g_git = work; (void)InterlockedExchange(&g_fixing, 0); }
            // When it doesn't answer once, what it said before stays.
            else if (state != GH_SILENT || g_git.state != GH_TOLD) { memset(&g_git, 0, sizeof g_git); g_git.state = state; }
            tell(false);
            ReleaseSRWLockExclusive(&g_mu);
            due = asked + (state == GH_SILENT ? RETRY_MS : REST_MS);
            continue;
        }
        HANDLE any[2] = { g_wake, g_bell };
        if (WaitForMultipleObjects(g_bell ? 2 : 1, any, FALSE, want ? (due - now < 60000 ? (DWORD)(due - now) : 60000) : INFINITE) == WAIT_OBJECT_0 + 1 && g_fixing) due = 0;
    }
}

// ---- For the Blood side ----

static void bell_name(wchar_t out[40]) { (void)swprintf_s(out, 40, L"Local\\Aorta.Git.%lu", GetCurrentProcessId()); }
void bar_git_want(uint32_t what) {
    if (what == 0 && !g_wake) return;
    (void)InterlockedExchange(&g_want, (LONG)what);
    if (g_wake) { (void)SetEvent(g_wake); return; }
    wchar_t bell[40];
    bell_name(bell);
    g_bell = CreateEventW(NULL, FALSE, FALSE, bell);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wake) (void)bar_spawn(run, NULL, 256);
}
void bar_git_again(void) {
    (void)InterlockedExchange(&g_again, 1);
    if (g_wake) (void)SetEvent(g_wake);
}
uint32_t bar_git_rev(void) { return (uint32_t)g_rev; }
// Whether it is being asked right now.
uint32_t bar_git_read(BarGit *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_git;
    bool busy = g_busy;
    ReleaseSRWLockShared(&g_mu);
    return busy;
}
static DWORD WINAPI fix(void *arg) {
    (void)arg;
    wchar_t exe[MAX_PATH], bell[40], wide[1600];
    char path[MAX_PATH * 3], name[80];
    uint8_t script[1600];
    bell_name(bell);
    size_t n = program(exe) && WideCharToMultiByte(CP_UTF8, 0, exe, -1, path, sizeof path, NULL, NULL) && WideCharToMultiByte(CP_UTF8, 0, bell, -1, name, sizeof name, NULL, NULL)
        ? aorta_git_fix(TEXT_OF(path), TEXT_OF(name), script, sizeof script) : 0;
    int m = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)script, (int)n, wide, ARRAYSIZE(wide) - 1) : 0;
    if (m <= 0) { (void)MessageBeep(MB_ICONWARNING); return 0; }
    wide[m] = 0;
    (void)InterlockedExchange(&g_fixing, 1);
    if (!bar_noted("terminal", script, n)) bar_terminal(L"GitHub", wide);
    return 0;
}
void bar_git_fix(void) {
    (void)AllowSetForegroundWindow(ASFW_ANY);
    (void)bar_spawn(fix, NULL, 512);
}
