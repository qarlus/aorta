// What is left of the plans of AI tools. Each tool is started without a window now and then, asked, and ended; what to say
// to it and what its answers mean is worked out in `ai.blood`. OpenCode Go has no such tool: its web address is asked, with
// the user's key. One thread, one tool at a time, asleep in between.
#include "bar_win.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <stdio.h>

enum { CODEX, CLAUDE, AGY, VIBE, GROK, GO, N };                                       // In ai.blood
enum { A_NEVER, A_TOLD, A_MISSING, A_SIGNED_OUT, A_OLD, A_SILENT, A_NO_PLAN, A_NO_KEY, A_BAD_KEY }; // In ai.blood
enum { REST_MS = 10 * 60000, SEEN_MS = 60000, IDLE_MS = 10 * 60000, SOON_MS = 5000, MOST = 1024 * 1024, KEY = 320 };
#define TEXT_OF(s) (const uint8_t *)(s), strlen(s)

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarUsage g_all[N];
static uint32_t g_rev, g_busy;                    // g_busy: a bit for each that is being asked
static volatile LONG g_want, g_which, g_again;    // g_want: 0 nobody looks, 1 only the bar, 2 the panel. g_which: a bit for each
static volatile LONG g_fixing;                    // Those the user has been given a terminal for
static HANDLE g_wake, g_bell;                     // g_bell: rung from such a terminal, which finds it by name

// ---- Files ----

// AORTA_AI: in a test, a program that plays all of the tools. "real": the user's own tools after all.
static bool testing(wchar_t fake[MAX_PATH]) {
    fake[0] = 0;
    if (!bar_testing()) return false;
    DWORD n = GetEnvironmentVariableW(L"AORTA_AI", fake, MAX_PATH);
    if (n >= MAX_PATH) fake[0] = 0;
    return wcscmp(fake, L"real") != 0;
}
static bool there(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool under(const wchar_t *var, const wchar_t *rest, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(var, dir, MAX_PATH);
    return n > 0 && n < MAX_PATH && _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\%s", dir, rest) >= 0;
}
// The newest of the folders that T3 Code keeps a tool in, if it has one: `3.2.10` is newer than `3.2.9`.
static bool of_t3(const wchar_t *tool, const wchar_t *rest, wchar_t out[MAX_PATH]) {
    wchar_t all[MAX_PATH], part[MAX_PATH];
    uint64_t best = 0;
    WIN32_FIND_DATAW d;
    (void)swprintf_s(part, MAX_PATH, L".t3\\tools\\%s\\*", tool);
    if (!under(L"USERPROFILE", part, all)) return false;
    HANDLE h = FindFirstFileW(all, &d);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        unsigned a = 0, b = 0, c = 0;
        wchar_t at[MAX_PATH];
        if (swscanf_s(d.cFileName, L"%u.%u.%u", &a, &b, &c) != 3) continue;
        uint64_t v = (uint64_t)a << 40 | (uint64_t)b << 20 | c;
        if (_snwprintf_s(part, MAX_PATH, _TRUNCATE, L".t3\\tools\\%s\\%s\\%s", tool, d.cFileName, rest) >= 0 && v >= best && under(L"USERPROFILE", part, at) && there(at)) { best = v; (void)wcscpy_s(out, MAX_PATH, at); }
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
    return best > 0;
}
static bool program(int k, wchar_t out[MAX_PATH]) {
    static const wchar_t *const k_name[N] = { L"codex", L"claude", L"agy", L"vibe-acp", L"grok", NULL };
    static const wchar_t *const k_home[N] = { L".bun\\bin\\codex.exe", L".local\\bin\\claude.exe", L"AppData\\Local\\agy\\bin\\agy.exe", L".local\\bin\\vibe-acp.exe", L".grok\\bin\\grok.exe", NULL };
    // The folders of PATH only, not the one we happen to be in.
    static wchar_t dirs[32768];
    if (!GetEnvironmentVariableW(L"PATH", dirs, ARRAYSIZE(dirs))) dirs[0] = 0;
    for (int i = 0; i < 2; i++) if (SearchPathW(dirs, k_name[k], i ? L".cmd" : L".exe", MAX_PATH, out, NULL) > 0 && there(out) && !wcschr(out, L'"')) return true;
    if (under(L"USERPROFILE", k_home[k], out) && there(out)) return true;
    return k == VIBE && of_t3(L"mistral-vibe", L"windows-x86_64\\vibe-acp.exe", out);
}

// ---- The key for OpenCode Go: ours, encrypted for this Windows account, or the one opencode itself has. ----

static bool plain(const char *t, size_t n) {
    for (size_t i = 0; i < n; i++) if (t[i] <= ' ' || t[i] > '~') return false;
    return n >= 8 && n < KEY;
}
static bool own_key(char out[KEY]) {
    wchar_t path[MAX_PATH + 40];
    DWORD n = 0;
    uint8_t *b = bar_data_path(L"go.bin", path, false) ? bar_whole(path, MOST, &n) : NULL;
    DATA_BLOB in = { n, b }, o = { 0 };
    bool ok = b && n && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &o) && o.cbData < KEY;
    if (ok) { memcpy(out, o.pbData, o.cbData); out[o.cbData] = 0; ok = plain(out, o.cbData); }
    if (o.pbData) { SecureZeroMemory(o.pbData, o.cbData); (void)LocalFree(o.pbData); }
    free(b);
    return ok;
}
static bool go_key(char out[KEY]) {
    wchar_t path[MAX_PATH], fake[MAX_PATH];
    if (own_key(out)) return true;
    if (testing(fake)) return false;
    DWORD n = GetEnvironmentVariableA("OPENCODE_API_KEY", out, KEY);
    if (n && n < KEY && plain(out, n)) return true;
    uint8_t *b = under(L"USERPROFILE", L".local\\share\\opencode\\auth.json", path) ? bar_whole(path, MOST, &n) : NULL;
    size_t m = b ? aorta_ai_key(b, n, (uint8_t *)out, KEY - 1) : 0;
    out[m] = 0;
    if (b) SecureZeroMemory(b, n);
    free(b);
    return m > 0;
}
// 1: there is one that was typed here.
uint32_t bar_ai_has_key(void) {
    wchar_t path[MAX_PATH + 40];
    return bar_data_path(L"go.bin", path, false) && there(path);
}
// Keeps the key, or forgets it when there is none.
uint32_t bar_ai_key(const uint8_t *key, size_t n) {
    wchar_t path[MAX_PATH + 40];
    if (!bar_data_path(L"go.bin", path, true)) return 0;
    if (n == 0) (void)DeleteFileW(path);
    else {
        if (!plain((const char *)key, n)) return 0;
        DATA_BLOB in = { (DWORD)n, (BYTE *)key }, out = { 0 };
        if (!CryptProtectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return 0;
        bar_write(path, out.pbData, out.cbData);
        (void)LocalFree(out.pbData);
    }
    (void)InterlockedOr(&g_again, 1 << GO);
    if (g_wake) (void)SetEvent(g_wake);
    return 1;
}
// The answer to a question with that key, and its number. 0: nobody answered.
static int ask_web(const char *key, uint8_t *out, size_t cap, size_t *len) {
    wchar_t head[KEY + 40];
    DWORD code = 0, n = sizeof code, got = 0;
    *len = 0;
    (void)swprintf_s(head, ARRAYSIZE(head), L"Authorization: Bearer %hs", key);
    HINTERNET s = WinHttpOpen(L"Aorta", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0), c = NULL, r = NULL;
    if (s) (void)WinHttpSetTimeouts(s, 8000, 8000, 8000, 8000);
    if (s) c = WinHttpConnect(s, L"opencode.ai", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (c) r = WinHttpOpenRequest(c, L"GET", L"/zen/go/v1/usage", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    // The key goes to this address and nowhere else.
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (r && WinHttpSetOption(r, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never) && WinHttpSendRequest(r, head, (DWORD)-1, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL)
        && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &n, NULL))
        while (*len < cap && WinHttpReadData(r, out + *len, (DWORD)(cap - *len), &got) && got) *len += got;
    if (r) (void)WinHttpCloseHandle(r);
    if (c) (void)WinHttpCloseHandle(c);
    if (s) (void)WinHttpCloseHandle(s);
    SecureZeroMemory(head, sizeof head);
    return (int)code;
}

// ---- Talking to a tool ----

typedef struct { uint8_t *t; size_t n, from; } Heard;
// Runs `line` and answers what it says until it has told, ends, or has taken too long.
static void talk(int k, wchar_t *line, const wchar_t *dir, const wchar_t *extra, DWORD ms, BarUsage *u) {
    HANDLE r = NULL, w = NULL, in = NULL, say = NULL, nul, job = CreateJobObjectW(NULL, NULL);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOEXW si = { .StartupInfo = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES } };
    PROCESS_INFORMATION p = { 0 };
    SIZE_T size = 0;
    DWORD code = 1, did = 0;
    Heard h = { .t = malloc(MOST) };
    static uint8_t next[2048];
    const bool whole = k == AGY || k == GO;       // Says one thing and ends. GO only in a test.
    char here[MAX_PATH * 3] = "";
    wchar_t *env = extra ? bar_env_with(extra) : NULL;
    (void)WideCharToMultiByte(CP_UTF8, 0, dir, -1, here, sizeof here, NULL, NULL);
    for (char *c = here; *c; c++) if (*c == '\\') *c = '/';
    // It may start others: they all end with it, and with us.
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION all = { .BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE };
    bool ok = h.t && job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &all, sizeof all) && CreatePipe(&r, &w, &sa, 65536) && CreatePipe(&in, &say, &sa, 16384);
    nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    // Only what Antigravity's says when it can't is worth hearing.
    HANDLE give[3] = { in, w, nul };
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    si.lpAttributeList = calloc(1, size);
    si.StartupInfo.hStdInput = in;
    si.StartupInfo.hStdOutput = w;
    si.StartupInfo.hStdError = k == AGY ? w : nul;
    ok = ok && nul != INVALID_HANDLE_VALUE && si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)
        && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, sizeof give, NULL, NULL)
        && CreateProcessW(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, env, dir, &si.StartupInfo, &p);
    if (ok && !AssignProcessToJobObject(job, p.hProcess)) { (void)TerminateProcess(p.hProcess, 1); ok = false; }
    if (p.hThread) (void)ResumeThread(p.hThread);
    if (w) (void)CloseHandle(w);
    if (in) (void)CloseHandle(in);
    if (nul != INVALID_HANDLE_VALUE) (void)CloseHandle(nul);
    size_t n = ok ? aorta_ai_first((uint32_t)k, next, sizeof next) : 0;
    if (n) (void)WriteFile(say, next, (DWORD)n, &did, NULL);
    else if (say) { (void)CloseHandle(say); say = NULL; }
    for (ULONGLONG until = GetTickCount64() + ms; ok && u->state == 0;) {
        bool over = WaitForSingleObject(p.hProcess, 25) == WAIT_OBJECT_0;
        for (DWORD some = 0, got = 0; PeekNamedPipe(r, NULL, 0, NULL, &some, NULL) && some && h.n < MOST;) {
            if (!ReadFile(r, h.t + h.n, some < MOST - h.n ? some : (DWORD)(MOST - h.n), &got, NULL) || got == 0) break;
            h.n += got;
        }
        for (uint8_t *end; !whole && u->state == 0 && (end = memchr(h.t + h.from, '\n', h.n - h.from));) {
            size_t a = h.from, len = (size_t)(end - h.t) - a;
            h.from += len + 1;
            if (len < 2 || h.t[a] != '{') continue;
            n = aorta_ai_heard((uint32_t)k, h.t + a, len, TEXT_OF(here), u, next, sizeof next);
            if (n && !WriteFile(say, next, (DWORD)n, &did, NULL)) over = true;
        }
        // A tool can say a lot before it comes to the point.
        if (!whole && h.from) { memmove(h.t, h.t + h.from, h.n -= h.from); h.from = 0; }
        if (over) { (void)GetExitCodeProcess(p.hProcess, &code); (void)aorta_ai_ended((uint32_t)k, h.t, h.n, k == GO && code == 0 ? 200 : (int32_t)code, u); break; }
        if (h.n == MOST || GetTickCount64() >= until) break;
    }
    if (u->state == 0) u->state = A_SILENT;
    if (say) (void)CloseHandle(say);
    if (job) (void)CloseHandle(job);
    if (p.hProcess) { (void)TerminateProcess(p.hProcess, 1); (void)CloseHandle(p.hProcess); (void)CloseHandle(p.hThread); }
    if (r) (void)CloseHandle(r);
    free(si.lpAttributeList);
    free(env);
    free(h.t);
}

// Vibe keeps a folder for every conversation in its home. Ours are empty but for a note of its own, and of no use to anybody.
static void tidy(const wchar_t *dir, int deep) {
    wchar_t one[MAX_PATH * 2];
    WIN32_FIND_DATAW d;
    if (_snwprintf_s(one, ARRAYSIZE(one), _TRUNCATE, L"%s\\*", dir) < 0) return;
    HANDLE h = FindFirstFileW(one, &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0 || _snwprintf_s(one, ARRAYSIZE(one), _TRUNCATE, L"%s\\%s", dir, d.cFileName) < 0) continue;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { if (wcscmp(d.cFileName, L".install-keys.json") == 0) (void)DeleteFileW(one); }
        else if (deep < 5) { tidy(one, deep + 1); (void)RemoveDirectoryW(one); }              // Only once it is empty
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
}
static void ask(int k, BarUsage *u) {
    static uint8_t web[65536];
    static const wchar_t *const k_say[N] = {
        L"app-server",
        // Without the user's hooks and servers, and without a trace among the conversations.
        L"-p --input-format stream-json --output-format stream-json --verbose --no-session-persistence --strict-mcp-config --settings \"{\\\"disableAllHooks\\\":true}\"",
        L"usage --json", L"", L"agent --no-leader stdio", NULL,
    };
    wchar_t exe[MAX_PATH], line[MAX_PATH + 300], dir[MAX_PATH + 40], home[MAX_PATH + 100], fake[MAX_PATH];
    bool test = testing(fake);
    if (test && !fake[0]) { u->state = A_MISSING; return; }
    // A folder with nothing in it, so that no tool takes it for a project.
    if (!bar_data_path(L"ai", dir, true)) return;
    (void)CreateDirectoryW(dir, NULL);
    if (test) {
        (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" %d", fake, k);
        talk(k, line, dir, NULL, 10000, u);
    } else if (k == GO) {
        char key[KEY];
        size_t n = 0;
        if (!go_key(key)) { u->state = A_NO_KEY; return; }
        int code = ask_web(key, web, sizeof web, &n);
        SecureZeroMemory(key, sizeof key);
        (void)aorta_ai_ended(GO, web, n, code, u);
    } else {
        if (!program(k, exe)) { u->state = A_MISSING; return; }
        size_t n = wcslen(exe);
        bool script = n > 4 && _wcsicmp(exe + n - 4, L".cmd") == 0;
        (void)swprintf_s(line, ARRAYSIZE(line), script ? L"cmd.exe /d /s /c \"\"%s\" %s\"" : L"\"%s\" %s", exe, k_say[k]);
        // One with a home of its own doesn't fill the user's with conversations that never were. Its sign-in is in Windows.
        (void)swprintf_s(home, ARRAYSIZE(home), L"VIBE_HOME=%s\\vibe", dir);
        talk(k, line, dir, k == VIBE ? home : k == GROK ? L"GROK_DISABLE_AUTOUPDATER=1" : k == CLAUDE ? L"DISABLE_AUTOUPDATER=1" : NULL, k == VIBE ? 40000 : 20000, u);
        if (k == VIBE) { (void)wcscat_s(home, ARRAYSIZE(home), L"\\logs\\session\\plugins\\data"); tidy(home + 10, 0); }
    }
    if (k == CLAUDE && u->state == A_TOLD && u->tokens == 0) {
        DWORD n = 0;
        uint8_t *b = NULL;
        if (test) { if (bar_data_path(L"tokens.json", home, false)) b = bar_whole(home, MOST, &n); }
        else if (under(L"USERPROFILE", L".t3\\caches\\claudeAgent.json", exe)) b = bar_whole(exe, MOST, &n);
        if (b) (void)aorta_ai_tokens(b, n, bar_now_s(), u);
        free(b);
    }
}

// ---- The thread ----

static void local(int64_t t, uint16_t out[8]) {
    FILETIME f;
    SYSTEMTIME a, b = { 0 };
    uint64_t v = (uint64_t)(t + 11644473600) * 10000000;
    f.dwLowDateTime = (DWORD)v;
    f.dwHighDateTime = (DWORD)(v >> 32);
    if (t > 0 && FileTimeToSystemTime(&f, &a)) (void)SystemTimeToTzSpecificLocalTime(NULL, &a, &b);
    memcpy(out, &b, sizeof b);
}
static void busy(int k, bool on) {
    AcquireSRWLockExclusive(&g_mu);
    g_busy = on ? g_busy | 1u << k : g_busy & ~(1u << k);
    g_rev++;
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
}
static DWORD WINAPI look(void *arg) {
    // Those that take long come last.
    static const int k_turn[N] = { CLAUDE, CODEX, GROK, GO, AGY, VIBE };
    ULONGLONG asked[N] = { 0 };
    (void)arg;
    for (;;) {
        LONG want = g_want, which = g_which, again = InterlockedExchange(&g_again, 0);
        ULONGLONG next = ~0ull;
        for (int i = 0; i < N; i++) {
            int k = k_turn[i];
            if (!want || !(which & 1 << k)) continue;
            ULONGLONG now = GetTickCount64(), slow = k == VIBE ? 3 : 1, due = asked[k] ? asked[k] + (want == 2 ? SEEN_MS : REST_MS) * slow : 0;
            LASTINPUTINFO in = { .cbSize = sizeof in };
            // Something has reset since: what we know is old.
            int64_t t = bar_now_s();
            for (uint32_t j = 0; j < g_all[k].n; j++) if (g_all[k].limits[j].resets > g_all[k].asked && g_all[k].limits[j].resets + 15 < t && asked[k] + SEEN_MS < now) due = 0;
            if (again & 1 << k && asked[k] + SOON_MS < now) due = 0;
            // Nobody is there to see it.
            if (want == 1 && asked[k] && due <= now && GetLastInputInfo(&in) && GetTickCount() - in.dwTime > IDLE_MS) due = now + SEEN_MS;
            if (due <= now) {
                BarUsage u = { 0 };
                busy(k, true);
                ask(k, &u);
                asked[k] = GetTickCount64();
                u.asked = bar_now_s();
                local(u.until, u.until_at);
                for (uint32_t j = 0; j < u.n; j++) local(u.limits[j].resets, u.limits[j].at);
                AcquireSRWLockExclusive(&g_mu);
                // When it doesn't answer once, what it said before stays.
                if (u.state == A_TOLD) (void)InterlockedAnd(&g_fixing, ~(1 << k));
                if (u.state != A_SILENT || g_all[k].state != A_TOLD) g_all[k] = u;
                ReleaseSRWLockExclusive(&g_mu);
                busy(k, false);
                due = asked[k] + (want == 2 ? SEEN_MS : REST_MS) * slow;
                again |= InterlockedExchange(&g_again, 0);
                if (g_want != want || g_which != which) next = 0;
            }
            if (due < next) next = due;
        }
        ULONGLONG now = GetTickCount64();
        // Once a minute it looks whether something has reset.
        HANDLE any[2] = { g_bell, g_wake };
        DWORD ms = next == ~0ull ? INFINITE : next <= now ? 0 : next - now < 60000 ? (DWORD)(next - now) : 60000;
        if (WaitForMultipleObjects(g_bell ? 2 : 1, g_bell ? any : any + 1, FALSE, ms) == WAIT_OBJECT_0 && g_bell)
            for (int k = 0; k < N; k++) if (g_fixing & 1 << k) asked[k] = 0;
    }
}

// ---- For the Blood side ----

static void bell_name(wchar_t out[40]) { (void)swprintf_s(out, 40, L"Local\\Aorta.Ai.%lu", GetCurrentProcessId()); }
static DWORD WINAPI fix(void *arg) {
    static const wchar_t *const k_title[N] = { L"Codex", L"Claude", L"Antigravity", L"Mistral Vibe", L"Grok", L"OpenCode" };
    int k = (int)((uintptr_t)arg & 15);
    wchar_t exe[MAX_PATH], bell[40], wide[1600];
    char path[MAX_PATH * 3], name[80];
    uint8_t script[1600];
    bell_name(bell);
    size_t n = program(k, exe) && WideCharToMultiByte(CP_UTF8, 0, exe, -1, path, sizeof path, NULL, NULL) && WideCharToMultiByte(CP_UTF8, 0, bell, -1, name, sizeof name, NULL, NULL)
        ? aorta_ai_fix_line((uint32_t)k, (uint32_t)((uintptr_t)arg >> 4), TEXT_OF(path), TEXT_OF(name), script, sizeof script) : 0;
    int m = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)script, (int)n, wide, ARRAYSIZE(wide) - 1) : 0;
    if (m <= 0) { (void)MessageBeep(MB_ICONWARNING); return 0; }
    wide[m] = 0;
    (void)InterlockedOr(&g_fixing, 1 << k);
    if (!bar_noted("terminal", script, n)) bar_terminal(k_title[k], wide);
    return 0;
}
void bar_ai_fix(uint32_t k, uint32_t state) {
    if (k >= GO) return;                          // Which has no program of its own
    (void)AllowSetForegroundWindow(ASFW_ANY);
    (void)bar_spawn(fix, (void *)(uintptr_t)(k | state << 4), 512);
}

void bar_ai_want(uint32_t what, uint32_t which) {
    if (what == 0 && !g_wake) return;
    bool same = (uint32_t)InterlockedExchange(&g_want, (LONG)what) == what;
    same = (uint32_t)InterlockedExchange(&g_which, (LONG)which) == which && same;
    if (same && g_wake) return;
    if (g_wake) { (void)SetEvent(g_wake); return; }
    wchar_t name[40];
    bell_name(name);
    g_bell = CreateEventW(NULL, FALSE, FALSE, name);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wake) (void)bar_spawn(look, NULL, 512);
}
void bar_ai_again(void) {
    (void)InterlockedExchange(&g_again, (1 << N) - 1);
    if (g_wake) (void)SetEvent(g_wake);
}
int64_t bar_ai_now(void) { return bar_now_s(); }
uint32_t bar_ai_rev(void) { return *(const volatile uint32_t *)&g_rev; }
// Which of them are being asked right now.
uint32_t bar_ai_read(uint32_t k, BarUsage *out) {
    AcquireSRWLockShared(&g_mu);
    if (k < N) *out = g_all[k];
    uint32_t b = g_busy;
    ReleaseSRWLockShared(&g_mu);
    return b;
}
