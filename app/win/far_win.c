// Fetches what Tailscale, `ssh`, the user's list and boxd say about other computers, and opens the terminals to them.
// What any of it means is worked out in Blood: `servers.blood`, called from the threads here.
// Tailscale is asked through its own pipe, which costs next to nothing; boxd only while the list is on screen.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "bar_win.h"
#include <stdio.h>

enum { WANT_SIGN = 0, WANT_TAIL = 1, WANT_SERVERS = 2 };
enum { REST_MS = 10000, LOOK_MS = 2000, ABSENT_MS = 60000, CLOUD_MS = 30000, FLIP_MS = 15000, QUIET_MS = 15000, AGAIN_MS = 10000 };
enum { MOST = 64, MAX_TEXT = 4 * 1024 * 1024, SCRIPT = 2400, ADDED = 65536 };
enum { TAIL_MISSING, TAIL_OFF, TAIL_WAITING, TAIL_SIGNED_OUT, TAIL_ON };       // Both the same in servers.blood
enum { BOXD_MISSING = 1, BOXD_SIGNED_OUT, BOXD_SILENT, BOXD_TOLD };
enum { V_ASKING = 1, V_LIVE, V_LOCKED, V_REFUSED, V_STRANGER, V_CHANGED, V_SILENT };      // In vitals.blood
#define TEXT_OF(s) (const uint8_t *)(s), strlen(s)

typedef struct { char *text; size_t len; } Text;

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarFar g_far;
static Way g_rows[3][MOST];                       // Devices, servers, machines of boxd
static uint32_t g_n[3];
static char g_said[3][160];                       // This PC, what Tailscale complains about, what boxd does
static volatile LONG g_want, g_flip;              // g_flip: 0 nothing, 1 switch off, 2 switch on
static BarVitals g_vitals;
static volatile LONG g_asked;                     // The server whose page is open
static HANDLE g_wake, g_cloud_wake, g_ask_wake;

// ---- Files ----

static bool under(const wchar_t *var, const wchar_t *rest, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(var, dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH || _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\%s", dir, rest) < 0) return false;
    DWORD a = GetFileAttributesW(out);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static char *read_file(const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER n = { 0 };
    DWORD got = 0;
    char *out = NULL;
    if (f == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(f, &n) && n.QuadPart < MAX_TEXT && (out = malloc((size_t)n.QuadPart + 1))) {
        if (!ReadFile(f, out, (DWORD)n.QuadPart, &got, NULL)) got = 0;
        out[got] = 0;
    }
    (void)CloseHandle(f);
    return out;
}
// Tests have a folder of their own, and nothing to look for in the user's.
static bool testing(void) { return GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0) > 0; }

#ifndef FAR_FAKE
// ---- Asking: Tailscale through its pipe, other programs by running them. ----

static bool grow(Text *t, size_t more) {
    if (t->len + more + 1 > MAX_TEXT) return false;
    char *p = realloc(t->text, t->len + more + 1);
    if (p) t->text = p;
    return p != NULL;
}
static bool piped(HANDLE h, bool send, void *b, DWORD n, DWORD *got, HANDLE done) {
    OVERLAPPED o = { .hEvent = done };
    BOOL ok = send ? WriteFile(h, b, n, NULL, &o) : ReadFile(h, b, n, NULL, &o);
    if (!ok && GetLastError() != ERROR_IO_PENDING) return false;
    if (WaitForSingleObject(done, 5000) != WAIT_OBJECT_0) (void)CancelIoEx(h, &o);
    return GetOverlappedResult(h, &o, got, TRUE) && *got > 0;
}
// 0: Tailscale isn't on this PC. 1: it doesn't answer. 2: `out` is what it said, to be freed.
static int tailscale(const char *method, const char *path, const char *body, char **out) {
    wchar_t exe[MAX_PATH];
    char ask[512];
    *out = NULL;
    // Only administrators can make a pipe of this name. It may see who we are, but not act for us.
    HANDLE h = CreateFileW(L"\\\\.\\pipe\\ProtectedPrefix\\Administrators\\Tailscale\\tailscaled", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (h == INVALID_HANDLE_VALUE) return under(L"ProgramFiles", L"Tailscale\\tailscale.exe", exe) ? 1 : 0;
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    Text t = { 0 };
    DWORD got = 0;
    int n = sprintf_s(ask, sizeof ask, "%s /localapi/v0/%s HTTP/1.0\r\nHost: local-tailscaled.sock\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s", method, path, strlen(body), body);
    bool ok = done && n > 0 && piped(h, true, ask, (DWORD)n, &got, done);
    while (ok && grow(&t, 32768) && piped(h, false, t.text + t.len, 32768, &got, done)) t.len += got;
    if (done) (void)CloseHandle(done);
    (void)CloseHandle(h);
    if (t.text) t.text[t.len] = 0;
    char *start = t.text ? strstr(t.text, "\r\n\r\n") : NULL;
    ok = start && strncmp(t.text, "HTTP/1.", 7) == 0 && strncmp(t.text + 8, " 200", 4) == 0;
    if (ok) { memmove(t.text, start + 4, strlen(start + 4) + 1); *out = t.text; } else free(t.text);
    return ok ? 2 : 1;
}

// Runs a program without a window and waits for it, but not forever. Its exit code, or -1.
// `extra`: one more NAME=value for its environment. Never for ours, which every app started from the bar gets too.
wchar_t *bar_env_with(const wchar_t *extra) {
    wchar_t *all = GetEnvironmentStringsW(), *out = NULL;
    size_t n = 0, k = wcslen(extra) + 1;
    if (!all) return NULL;
    while (all[n]) n += wcslen(all + n) + 1;
    out = calloc(k + n + 1, sizeof *out);
    if (out) { memcpy(out, extra, k * sizeof *out); memcpy(out + k, all, n * sizeof *out); }
    (void)FreeEnvironmentStringsW(all);
    return out;
}
// Somebody who talks for as long as we listen. `heard` takes what it wants out of the text: -1 to hang up, 1 if there was something.
typedef struct Talk { const char *say; int (*heard)(struct Talk *, Text *); BarVitals v; } Talk;
static int run_with(wchar_t *line, const wchar_t *dir, const wchar_t *extra, DWORD ms, char **out, char **err, Talk *talk) {
    wchar_t *env = extra ? bar_env_with(extra) : NULL;
    Text t[2] = { 0 };
    HANDLE r[2] = { 0 }, w[3] = { 0 }, say = NULL;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOEXW si = { .StartupInfo = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES } };
    PROCESS_INFORMATION p = { 0 };
    SIZE_T size = 0;
    DWORD code = (DWORD)-1;
    bool ok = CreatePipe(&r[0], &w[0], &sa, 0) && CreatePipe(&r[1], &w[1], &sa, 0);
    if (talk) ok = ok && CreatePipe(&w[2], &say, &sa, 16384);
    else w[2] = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    // Only these three go to the program, and not to another one that is started right now.
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    si.lpAttributeList = calloc(1, size);
    si.StartupInfo.hStdInput = w[2];
    si.StartupInfo.hStdOutput = w[0];
    si.StartupInfo.hStdError = w[1];
    ok = ok && w[2] != INVALID_HANDLE_VALUE && si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)
        && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, w, sizeof w, NULL, NULL)
        && CreateProcessW(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, env, dir, &si.StartupInfo, &p);
    for (int i = 0; i < 3; i++) if (w[i] && w[i] != INVALID_HANDLE_VALUE) (void)CloseHandle(w[i]);
    // Should the bar end in the middle of it, this ends too.
    static HANDLE job;
    if (talk && !job && (job = CreateJobObjectW(NULL, NULL))) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION all = { .BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE };
        (void)SetInformationJobObject(job, JobObjectExtendedLimitInformation, &all, sizeof all);
    }
    if (talk && ok && job) (void)AssignProcessToJobObject(job, p.hProcess);
    // It fits in the pipe, so this doesn't wait for anybody to read it.
    if (say) { DWORD did = 0; if (ok) (void)WriteFile(say, talk->say, (DWORD)strlen(talk->say), &did, NULL); (void)CloseHandle(say); }
    for (ULONGLONG until = GetTickCount64() + ms; ok;) {
        bool over = WaitForSingleObject(p.hProcess, talk ? 100 : 10) == WAIT_OBJECT_0;
        for (int i = 0; i < 2; i++) for (DWORD n = 0, got = 0; PeekNamedPipe(r[i], NULL, 0, NULL, &n, NULL) && n > 0 && grow(&t[i], n) && ReadFile(r[i], t[i].text + t[i].len, n, &got, NULL) && got;) t[i].len += got;
        int more = talk ? talk->heard(talk, &t[0]) : 0;
        if (more > 0) until = GetTickCount64() + ms;
        if (more < 0 && !over) { (void)TerminateProcess(p.hProcess, 1); break; }
        if (over) { (void)GetExitCodeProcess(p.hProcess, &code); break; }
        if (GetTickCount64() >= until) { (void)TerminateProcess(p.hProcess, 1); break; }
    }
    if (p.hProcess) { (void)CloseHandle(p.hProcess); (void)CloseHandle(p.hThread); }
    free(si.lpAttributeList);
    free(env);
    for (int i = 0; i < 2; i++) {
        char **to = i ? err : out;
        if (r[i]) (void)CloseHandle(r[i]);
        if (t[i].text) t[i].text[t[i].len] = 0;
        if (to) *to = t[i].text; else free(t[i].text);
    }
    return (int)code;
}
static int run(wchar_t *line, const wchar_t *dir, const wchar_t *extra, DWORD ms, char **out, char **err) { return run_with(line, dir, extra, ms, out, err, NULL); }
static bool boxd_program(wchar_t exe[MAX_PATH]) {
    return under(L"USERPROFILE", L".local\\bin\\boxd.exe", exe) || SearchPathW(NULL, L"boxd.exe", NULL, MAX_PATH, exe, NULL) > 0;
}
// With BOXD_TOLD, `out` is its list, to be freed.
static uint32_t boxd_list(char **out, char **why) {
    wchar_t exe[MAX_PATH], login[MAX_PATH], line[MAX_PATH + 80];
    *out = *why = NULL;
    if (!boxd_program(exe)) return BOXD_MISSING;
    // Without a login it would open the browser, out of nowhere. The file is only looked for, not read.
    if (!under(L"APPDATA", L"boxd\\credentials.json", login)) return BOXD_SIGNED_OUT;
    (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" machine list --region all --json", exe);
    // It counts how often it is used. This isn't the user using it.
    return run(line, NULL, L"BOXD_TELEMETRY=0", 20000, out, why) == 0 && *out ? BOXD_TOLD : BOXD_SILENT;
}

// ---- Terminals ----

typedef struct { char target[320], key[160]; wchar_t name[80]; uint32_t port; bool cloud, unlock; } Trip;

// OpenSSH's version, as one number. The one of Windows can be years behind the one that came with Git.
static int version_of(const wchar_t *exe) {
    wchar_t line[MAX_PATH + 8];
    char *said = NULL;
    int a = 0, b = 0;
    (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" -V", exe);
    (void)run(line, NULL, NULL, 3000, NULL, &said);
    const char *n = said ? strstr(said, "OpenSSH_") : NULL;
    if (n) { n += 8; if (strncmp(n, "for_Windows_", 12) == 0) n += 12; (void)sscanf_s(n, "%d.%d", &a, &b); }
    free(said);
    return a * 100 + b;
}
static bool newest_ssh(wchar_t best[MAX_PATH]) {
    static const wchar_t *const k_at[][2] = { { L"SystemRoot", L"System32\\OpenSSH\\ssh.exe" }, { L"ProgramFiles", L"OpenSSH\\ssh.exe" }, { L"ProgramFiles", L"Git\\usr\\bin\\ssh.exe" }, { L"LOCALAPPDATA", L"Programs\\Git\\usr\\bin\\ssh.exe" } };
    int top = -1;
    for (size_t i = 0; i < ARRAYSIZE(k_at); i++) {
        wchar_t exe[MAX_PATH];
        if (!under(k_at[i][0], k_at[i][1], exe)) continue;
        int v = version_of(exe);
        if (v > top) { top = v; (void)wcscpy_s(best, MAX_PATH, exe); }
    }
    return top >= 0;
}
// Does an agent answer? It says so on the other channel when it has no keys yet.
static bool agent_there(const wchar_t *dir, const wchar_t *sock) {
    wchar_t line[MAX_PATH + 24], where[MAX_PATH + 64];
    (void)swprintf_s(where, ARRAYSIZE(where), L"SSH_AUTH_SOCK=%s", sock);
    char *out = NULL;
    (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\\ssh-add.exe\" -l", dir);
    int code = run(line, dir, where, 3000, &out, NULL);
    bool ok = code == 0 || (out && strstr(out, "no identities"));
    free(out);
    return ok;
}
// The agent that came with Git, started if need be. It keeps what the user unlocks in memory, so a passphrase is typed once,
// and ends when they sign out of Windows. The one of Windows is off as a rule, and writes the keys down for good.
static bool agent(const wchar_t *ssh, char at[MAX_PATH]) {
    static SRWLOCK one = SRWLOCK_INIT;
    wchar_t dir[MAX_PATH], sock[MAX_PATH + 40], exe[MAX_PATH + 16], line[MAX_PATH * 2];
    (void)wcscpy_s(dir, MAX_PATH, ssh);
    *wcsrchr(dir, L'\\') = 0;
    size_t n = wcslen(dir);
    (void)swprintf_s(exe, ARRAYSIZE(exe), L"%s\\ssh-agent.exe", dir);
    if (n < 12 || _wcsicmp(dir + n - 12, L"\\Git\\usr\\bin") != 0 || GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES || !bar_data_path(L"agent.sock", sock, true)) return false;
    for (wchar_t *c = sock; *c; c++) if (*c == L'\\') *c = L'/';
    // A socket's name has room for 107 letters.
    if (WideCharToMultiByte(CP_UTF8, 0, sock, -1, at, 100, NULL, NULL) == 0 || strchr(at, '"')) return false;
    AcquireSRWLockExclusive(&one);
    // Somebody with an agent of their own has set it up the way they want it.
    bool ok = GetEnvironmentVariableW(L"SSH_AUTH_SOCK", NULL, 0) == 0;
    if (ok && !agent_there(dir, sock)) {
        STARTUPINFOW si = { .cb = sizeof si };
        PROCESS_INFORMATION p = { 0 };
        (void)DeleteFileW(sock);                  // What the last one left behind would be in the way.
        (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" -D -a \"%s\"", exe, sock);
        ok = CreateProcessW(NULL, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, dir, &si, &p);
        if (ok) { (void)CloseHandle(p.hProcess); (void)CloseHandle(p.hThread); }
        for (int i = 0; ok && !agent_there(dir, sock); i++) { if (i == 20) ok = false; Sleep(50); }
    }
    ReleaseSRWLockExclusive(&one);
    return ok;
}
static BOOL CALLBACK find_rex(HWND h, LPARAM out) {
    wchar_t path[MAX_PATH] = L"";
    DWORD pid = 0, n = MAX_PATH;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || GetWindowTextLengthW(h) == 0) return TRUE;
    (void)GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool ok = p && QueryFullProcessImageNameW(p, 0, path, &n) && n > 11 && _wcsicmp(path + n - 11, L"\\rexapp.exe") == 0;
    if (p) (void)CloseHandle(p);
    if (ok) *(HWND *)out = h;
    return !ok;
}
// Runs a script of PowerShell, which has no double quote in it, in a window: one of Rex if it is there, else the terminal Windows uses.
static void window(const wchar_t *name, const wchar_t *script) {
    static wchar_t line[SCRIPT + MAX_PATH * 2 + 80];
    static SRWLOCK one = SRWLOCK_INIT;
    wchar_t shell[MAX_PATH], rex[MAX_PATH];
    bool done = false;
    if (!under(L"SystemRoot", L"System32\\WindowsPowerShell\\v1.0\\powershell.exe", shell)) return;
    AcquireSRWLockExclusive(&one);
    if (under(L"LOCALAPPDATA", L"Superlogical\\Rex\\bin\\rex.exe", rex)) {
        // A window of the session that is there, or else a new session.
        for (int i = 0; i < 2 && !done; i++) {
            (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" %s \"%s\" --shell=none -- \"%s\" -NoLogo -NoProfile -Command \"%s\"", rex, i ? L"new" : L"run --label", name, shell, script);
            done = run(line, NULL, NULL, 12000, NULL, NULL) == 0;
        }
        HWND h = NULL;
        if (done) (void)EnumWindows(find_rex, (LPARAM)&h);
        if (h) bar_show_window(h);
        else if (done) { (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" app", rex); (void)run(line, NULL, NULL, 12000, NULL, NULL); }
    }
    if (!done) {
        STARTUPINFOW si = { .cb = sizeof si, .lpTitle = (wchar_t *)name };
        PROCESS_INFORMATION p = { 0 };
        (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" -NoLogo -NoProfile -Command \"%s\"", shell, script);
        if (CreateProcessW(NULL, line, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &p)) { (void)CloseHandle(p.hProcess); (void)CloseHandle(p.hThread); } else (void)MessageBeep(MB_ICONWARNING);
    }
    ReleaseSRWLockExclusive(&one);
}
#endif

#ifndef FAR_FAKE
// The key as `ssh` wants it. One that is gone must not keep `ssh` from trying the others: then it is empty.
static void key_path(const char *from, char *key, int cap) {
    wchar_t k[MAX_PATH] = L"", full[MAX_PATH];
    key[0] = 0;
    (void)MultiByteToWideChar(CP_UTF8, 0, from, -1, k, MAX_PATH);
    bool there = k[0] == L'~' ? k[1] && under(L"USERPROFILE", k + 2, full) : k[0] && wcscpy_s(full, MAX_PATH, k) == 0 && GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES;
    if (there) { for (wchar_t *c = full; *c; c++) if (*c == L'\\') *c = L'/'; (void)WideCharToMultiByte(CP_UTF8, 0, full, -1, key, cap, NULL, NULL); }
}
static DWORD WINAPI travel(void *arg) {
    Trip *t = arg;
    char exe[MAX_PATH * 3] = "", sock[MAX_PATH] = "", key[MAX_PATH * 3] = "";
    uint8_t script[SCRIPT];
    wchar_t path[MAX_PATH], wide[SCRIPT];
    size_t n = 0;
    if (t->cloud) {
        if (boxd_program(path) && WideCharToMultiByte(CP_UTF8, 0, path, -1, exe, sizeof exe, NULL, NULL)) n = aorta_boxd_line(TEXT_OF(exe), TEXT_OF(t->target), script, sizeof script);
    } else if (newest_ssh(path)) {
        (void)WideCharToMultiByte(CP_UTF8, 0, path, -1, exe, sizeof exe, NULL, NULL);
        key_path(t->key, key, sizeof key);
        if (!agent(path, sock)) sock[0] = 0;
        n = aorta_ssh_line(TEXT_OF(exe), TEXT_OF(t->target), TEXT_OF(key), t->port, TEXT_OF(sock), t->unlock, script, sizeof script);
    }
    int m = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)script, (int)n, wide, SCRIPT - 1) : 0;
    if (m > 0) { wide[m] = 0; window(t->name, wide); } else (void)MessageBeep(MB_ICONWARNING);
    free(t);
    return 0;
}
// Without a row it signs in to boxd. `unlock`: only there and back, so that the agent has the key.
static void go(const Way *w, bool cloud, bool unlock) {
    Trip *t = calloc(1, sizeof *t);
    if (!t) return;
    t->cloud = cloud;
    t->unlock = unlock;
    if (w) { memcpy(t->target, w->target, sizeof t->target); memcpy(t->key, w->key, sizeof t->key); t->port = w->port; }
    (void)MultiByteToWideChar(CP_UTF8, 0, w ? w->row.name : "boxd", -1, t->name, 79);
    for (wchar_t *c = t->name; *c; c++) if (*c == L'"' || *c == L'\\') *c = L' ';
    (void)AllowSetForegroundWindow(ASFW_ANY);
    HANDLE h = CreateThread(NULL, 512 * 1024, travel, t, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h); else free(t);
}

// ---- How a server is doing: one `ssh` that stays there and reports, while its page is open. ----

static void publish_vitals(const BarVitals *v) {
    AcquireSRWLockExclusive(&g_mu);
    g_vitals = *v;
    g_far.rev++;
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
}
static int hear(Talk *k, Text *t) {
    int some = 0;
    if ((uint32_t)g_asked != k->v.id) return -1;
    for (char *end; t->text && (t->text[t->len] = 0, end = strstr(t->text, "@end\n"));) {
        size_t n = (size_t)(end - t->text) + 5;
        if (aorta_vitals((const uint8_t *)t->text, n - 5, &k->v)) { k->v.state = V_LIVE; publish_vitals(&k->v); some = 1; }
        memmove(t->text, t->text + n, t->len -= n);
    }
    return t->len > 256 * 1024 ? -1 : some;       // Whatever that is, it isn't an answer.
}
static DWORD WINAPI listen_there(void *arg) {
    static char ask[4096];
    static Talk k;
    static Way w;
    wchar_t ssh[MAX_PATH] = L"";
    (void)arg;
    ask[aorta_vitals_ask((uint8_t *)ask, sizeof ask - 1)] = 0;
    k.say = ask;
    k.heard = hear;
    for (;;) {
        uint32_t id = (uint32_t)g_asked;
        bool found = false;
        AcquireSRWLockShared(&g_mu);
        for (uint32_t i = 0; id && i < g_n[1]; i++) if (g_rows[1][i].row.id == id) { w = g_rows[1][i]; found = true; }
        ReleaseSRWLockShared(&g_mu);
        // One that is off, or that nobody signs in to, has nothing to say.
        if (!found || !w.row.ready || !w.row.online) { (void)WaitForSingleObject(g_ask_wake, id ? 1000 : INFINITE); continue; }
        if (k.v.id != id || k.v.state != V_LIVE) {
            if (k.v.id != id) memset(&k.v, 0, sizeof k.v);
            k.v.id = id;
            k.v.state = V_ASKING;
            publish_vitals(&k.v);
        }
        char exe[MAX_PATH * 3] = "", key[MAX_PATH * 3], sock[MAX_PATH], *said = NULL;
        uint8_t text[2400];
        wchar_t line[2400], env[MAX_PATH + 40];
        int code = -1, n = 0;
        if (ssh[0] || newest_ssh(ssh)) {
            (void)WideCharToMultiByte(CP_UTF8, 0, ssh, -1, exe, sizeof exe, NULL, NULL);
            key_path(w.key, key, sizeof key);
            n = MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)aorta_vitals_line(TEXT_OF(exe), TEXT_OF(w.target), TEXT_OF(key), w.port, text, sizeof text), line, ARRAYSIZE(line) - 1);
        }
        k.v.state = V_ASKING;
        if (n > 0) {
            line[n] = 0;
            bool agent_is = agent(ssh, sock);
            if (agent_is) (void)swprintf_s(env, ARRAYSIZE(env), L"SSH_AUTH_SOCK=%hs", sock);
            if ((uint32_t)g_asked == id) code = run_with(line, NULL, agent_is ? env : NULL, QUIET_MS, NULL, &said, &k);
        }
        if ((uint32_t)g_asked == id) {
            // It told something: this was only the end of a long talk, or of the line. Ask again before saying so.
            bool told = k.v.state == V_LIVE;
            if (!told) { k.v.state = aorta_vitals_why(TEXT_OF(said ? said : ""), code); publish_vitals(&k.v); }
            // Knocking again and again with a key it doesn't take gets one locked out.
            (void)WaitForSingleObject(g_ask_wake, told ? 1000 : k.v.state == V_SILENT ? AGAIN_MS : INFINITE);
        }
        free(said);
    }
}
#endif

// ---- Who signs in where: servers.toml. It is only ever added to. ----

static bool book_path(wchar_t out[MAX_PATH + 40]) { return bar_data_path(L"servers.toml", out, true); }
static char *read_book(void) {
    wchar_t path[MAX_PATH + 40];
    return book_path(path) ? read_file(path) : NULL;
}
static void add_to_book(const uint8_t *t, size_t n) {
    wchar_t path[MAX_PATH + 40];
    DWORD did = 0;
    if (n == 0 || !book_path(path)) return;
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) { (void)WriteFile(f, t, (DWORD)n, &did, NULL); (void)CloseHandle(f); }
}
// The commands somebody has typed, of both shells, one after the other.
static char *read_history(void) {
    static const wchar_t *const k_at[][2] = { { L"USERPROFILE", L".bash_history" }, { L"APPDATA", L"Microsoft\\Windows\\PowerShell\\PSReadLine\\ConsoleHost_history.txt" } };
    char *t[2] = { 0 }, *out = NULL;
    if (testing()) return NULL;
    for (int i = 0; i < 2; i++) { wchar_t path[MAX_PATH]; if (under(k_at[i][0], k_at[i][1], path)) t[i] = read_file(path); }
    size_t a = t[0] ? strlen(t[0]) : 0, b = t[1] ? strlen(t[1]) : 0;
    if ((out = calloc(1, a + b + 2))) { if (a) memcpy(out, t[0], a); out[a] = '\n'; if (b) memcpy(out + a + 1, t[1], b); }
    free(t[0]); free(t[1]);
    return out;
}

// ---- The threads ----

static void publish(int list, const Way *rows, uint32_t n) {
    AcquireSRWLockExclusive(&g_mu);
    bool new = g_n[list] != n;
    for (uint32_t i = 0; i < n && !new; i++) new = memcmp(&g_rows[list][i].row, &rows[i].row, sizeof rows->row) != 0;
    if (n) memcpy(g_rows[list], rows, n * sizeof *rows);
    g_n[list] = n;
    g_far.rev += new;
    ReleaseSRWLockExclusive(&g_mu);
    if (new) bar_changed();
}
static void publish_signs(const BarFar *f, const Looked *o) {
    AcquireSRWLockExclusive(&g_mu);
    bool new = g_far.tail != f->tail || g_far.busy != f->busy || g_far.there != f->there || g_far.rents != f->rents || strcmp(g_said[0], o->me) != 0 || strcmp(g_said[1], o->ill) != 0;
    g_far.rents = f->rents;
    g_far.tail = f->tail; g_far.busy = f->busy; g_far.there = f->there;
    memcpy(g_said[0], o->me, 160);
    memcpy(g_said[1], o->ill, 160);
    g_far.rev += new;
    ReleaseSRWLockExclusive(&g_mu);
    if (new) bar_changed();
}

static DWORD WINAPI look(void *arg) {
    static Way rows[MOST * 2];
    static uint8_t add[ADDED];
    (void)arg;
    ULONGLONG flip_until = 0;
    uint32_t flip_to = 0;
    wchar_t exe[MAX_PATH];
    const bool rents = boxd_program(exe);
    for (;;) {
        LONG want = g_want, flip = InterlockedExchange(&g_flip, 0);
        Looked o = { 0 };
        BarFar f = { .rents = rents };
        char *t = NULL;
        if (flip) {
            (void)tailscale("PATCH", "prefs", flip == 2 ? "{\"WantRunning\":true,\"WantRunningSet\":true}" : "{\"WantRunning\":false,\"WantRunningSet\":true}", &t);
            free(t);
            t = NULL;
            flip_to = flip == 2 ? TAIL_ON : TAIL_OFF;
            flip_until = GetTickCount64() + FLIP_MS;
        }
        int r = tailscale("GET", "status", "", &t);

        wchar_t path[MAX_PATH];
        char *config = !testing() && under(L"USERPROFILE", L".ssh\\config", path) ? read_file(path) : NULL;
        char *book = read_book(), *history = want == WANT_SERVERS ? read_history() : NULL;
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        int64_t at = (int64_t)(((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime) / 10000000) - 11644473600;
        add_to_book(add, aorta_look(TEXT_OF(t ? t : ""), TEXT_OF(config ? config : ""), TEXT_OF(book ? book : ""), TEXT_OF(history ? history : ""), at, rows, MOST * 2, &o, add, sizeof add));
        free(t); free(config); free(book); free(history);

        f.tail = r == 0 ? TAIL_MISSING : r == 1 ? TAIL_WAITING : o.tail;
        f.there = o.there;
        if (flip_to && (f.tail == flip_to || f.tail == TAIL_SIGNED_OUT || GetTickCount64() > flip_until)) flip_to = 0;
        f.busy = flip_to != 0;
        // Who is reached through a relay changes all the time, and is only seen while the list is open.
        for (uint32_t i = 0; !want && i < MOST * 2; i++) rows[i].row.slow = 0;
        publish(0, rows, o.devices);
        publish(1, rows + MOST, o.servers);
        publish_signs(&f, &o);
        if (g_want != want || g_flip) continue;
        (void)WaitForSingleObject(g_wake, flip_to ? 400 : want ? LOOK_MS : !bar_pref(P_FAR) ? INFINITE : f.tail == TAIL_MISSING ? ABSENT_MS : REST_MS);
    }
}

// Addresses in the Tailscale network where the port of T3 Code is open. All are knocked at together, for a second and a half.
uint32_t bar_far_servers(char (*out)[72], uint32_t cap) {
    enum { PORT = 3773, KNOCK_MS = 1500 };
    char fake[256], (*at)[72] = calloc(MOST, sizeof *at), *t = NULL;
    Way *rows = calloc(MOST * 2, sizeof *rows);
    uint8_t *add = malloc(ADDED);
    Looked o = { 0 };
    uint32_t n = 0, found = 0;
    WSADATA w;
    DWORD k = testing() ? GetEnvironmentVariableA("AORTA_T3_NEAR", fake, sizeof fake) : 0;
    if (testing() && (k == 0 || k >= sizeof fake || strcmp(fake, "real") != 0)) {
        // A list of our own: host:port host:port
        char *rest = NULL;
        for (char *p = k && k < sizeof fake ? strtok_s(fake, " ", &rest) : NULL; p && found < cap; p = strtok_s(NULL, " ", &rest)) (void)strncpy_s(out[found++], 72, p, _TRUNCATE);
    } else if (at && rows && add && tailscale("GET", "status", "", &t) == 2) {
        (void)aorta_look(TEXT_OF(t), TEXT_OF(""), TEXT_OF(""), TEXT_OF(""), 0, rows, MOST * 2, &o, add, ADDED);
        for (uint32_t i = 0; i < o.devices && i < MOST && n < FD_SETSIZE; i++) if (rows[i].row.online == 1 && rows[i].row.kind != 4) memcpy(at[n++], rows[i].row.more, sizeof *at);
    }
    if (n && WSAStartup(MAKEWORD(2, 2), &w) == 0) {
        SOCKET s[FD_SETSIZE];
        for (uint32_t i = 0; i < n; i++) {
            struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT) };
            u_long quick = 1;
            s[i] = inet_pton(AF_INET, at[i], &a.sin_addr) == 1 ? socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) : INVALID_SOCKET;
            if (s[i] != INVALID_SOCKET && (ioctlsocket(s[i], FIONBIO, &quick) != 0 || (connect(s[i], (struct sockaddr *)&a, sizeof a) != 0 && WSAGetLastError() != WSAEWOULDBLOCK))) { (void)closesocket(s[i]); s[i] = INVALID_SOCKET; }
        }
        for (ULONGLONG end = GetTickCount64() + KNOCK_MS, now; (now = GetTickCount64()) < end;) {
            fd_set open, shut;
            FD_ZERO(&open); FD_ZERO(&shut);
            for (uint32_t i = 0; i < n; i++) if (s[i] != INVALID_SOCKET) { FD_SET(s[i], &open); FD_SET(s[i], &shut); }
            struct timeval left = { 0, (long)(end - now) % 1000 * 1000 };
            left.tv_sec = (long)(end - now) / 1000;
            if (open.fd_count == 0 || select(0, NULL, &open, &shut, &left) <= 0) break;
            for (uint32_t i = 0; i < n; i++) if (s[i] != INVALID_SOCKET && (FD_ISSET(s[i], &open) || FD_ISSET(s[i], &shut))) {
                if (FD_ISSET(s[i], &open) && found < cap) (void)_snprintf_s(out[found++], 72, _TRUNCATE, "%s:%d", at[i], PORT);
                (void)closesocket(s[i]);
                s[i] = INVALID_SOCKET;
            }
        }
        for (uint32_t i = 0; i < n; i++) if (s[i] != INVALID_SOCKET) (void)closesocket(s[i]);
        (void)WSACleanup();
    }
    free(t); free(at); free(rows); free(add);
    return found;
}

static DWORD WINAPI look_clouds(void *arg) {
    static Way rows[MOST];
    (void)arg;
    for (ULONGLONG last = 0;;) {
        if (g_want != WANT_SERVERS) { (void)WaitForSingleObject(g_cloud_wake, INFINITE); continue; }
        ULONGLONG since = GetTickCount64() - last;
        if (last && since < CLOUD_MS) { (void)WaitForSingleObject(g_cloud_wake, (DWORD)(CLOUD_MS - since)); continue; }
        char *out = NULL, *why = NULL, say[160] = "";
        uint32_t st = boxd_list(&out, &why), n = 0;
        if (st >= BOXD_SILENT) n = (uint32_t)aorta_machines(TEXT_OF(st == BOXD_TOLD ? out : ""), TEXT_OF(why ? why : ""), &st, rows, MOST, (uint8_t *)say, sizeof say);
        free(out); free(why);
        last = GetTickCount64();
        AcquireSRWLockExclusive(&g_mu);
        bool new = g_far.boxd != st || strcmp(g_said[2], say) != 0;
        g_far.boxd = st;
        memcpy(g_said[2], say, sizeof say);
        g_far.rev += new;
        ReleaseSRWLockExclusive(&g_mu);
        // When it doesn't answer once, what it said before stays.
        if (st != BOXD_SILENT) publish(2, rows, n);
        if (new) bar_changed();
    }
}

// ---- For the Blood side ----

static void start(LPTHREAD_START_ROUTINE f, HANDLE *wake) {
    *wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE h = *wake ? CreateThread(NULL, 512 * 1024, f, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (h) (void)CloseHandle(h);
}
// 0: only the signs in the bar. 1: the devices are on screen. 2: the servers are.
void bar_far_want(uint32_t what) {
    if ((uint32_t)InterlockedExchange(&g_want, (LONG)what) == what && g_wake) return;
    if (!g_wake) start(look, &g_wake); else (void)SetEvent(g_wake);
    if (what == WANT_SERVERS) { if (!g_cloud_wake) start(look_clouds, &g_cloud_wake); else (void)SetEvent(g_cloud_wake); }
}
// The network of this PC has changed: maybe Tailscale did it.
void bar_far_news(void) { if (g_wake) (void)SetEvent(g_wake); }
// The page of this server is open, or none for 0.
void bar_far_ask(uint32_t id) {
    if ((uint32_t)InterlockedExchange(&g_asked, (LONG)id) == id) return;
#ifndef FAR_FAKE
    if (!g_ask_wake) start(listen_there, &g_ask_wake); else (void)SetEvent(g_ask_wake);
#endif
}
void bar_far_vitals(BarVitals *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_vitals;
    ReleaseSRWLockShared(&g_mu);
}
uint32_t bar_far_rev(void) {
    AcquireSRWLockShared(&g_mu);
    uint32_t r = g_far.rev;
    ReleaseSRWLockShared(&g_mu);
    return r;
}
void bar_far_read(BarFar *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_far;
    ReleaseSRWLockShared(&g_mu);
}
size_t bar_far_text(uint32_t which, uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    size_t n = which < 3 ? strlen(g_said[which]) : 0;
    if (n > cap) n = cap;
    if (n) memcpy(out, g_said[which], n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
uint32_t bar_far_at(uint32_t list, size_t i, BarFarRow *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = list < 3 && i < g_n[list];
    if (ok) *out = g_rows[list][i].row;
    ReleaseSRWLockShared(&g_mu);
    return ok;
}

// Opens the user's list, with a place for `name` in it.
static void edit(const char *name) {
    wchar_t path[MAX_PATH + 40], pad[MAX_PATH], line[MAX_PATH * 2 + 48];
    uint8_t add[1024];
    char *book = read_book();
    add_to_book(add, aorta_book_place(TEXT_OF(book ? book : ""), TEXT_OF(name), add, sizeof add));
    free(book);
#ifndef FAR_FAKE
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION p = { 0 };
    if (!book_path(path) || !under(L"SystemRoot", L"System32\\notepad.exe", pad)) return;
    (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" \"%s\"", pad, path);
    if (CreateProcessW(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &p)) { (void)CloseHandle(p.hProcess); (void)CloseHandle(p.hThread); }
#else
    (void)path; (void)pad; (void)line;
#endif
}
enum { DO_OFF, DO_ON, DO_COPY, DO_GO, DO_EDIT, DO_SIGN_IN, DO_BOXD_IN, DO_SITE, DO_ADMIN, DO_UNLOCK };
// `id` is a row of any list.
void bar_far_do(uint32_t what, uint32_t id) {
    Way *r = calloc(1, sizeof *r);
    int list = -1;
    if (!r) return;
    AcquireSRWLockExclusive(&g_mu);
    for (int k = 0; k < 3; k++) for (uint32_t i = 0; i < g_n[k]; i++) if (g_rows[k][i].row.id == id) { *r = g_rows[k][i]; list = k; }
    if (what <= DO_ON) { g_far.busy = 1; g_far.rev++; }
    ReleaseSRWLockExclusive(&g_mu);
    wchar_t w[160];
    if (what <= DO_ON) { (void)InterlockedExchange(&g_flip, what == DO_ON ? 2 : 1); if (g_wake) (void)SetEvent(g_wake); }
    else if (what == DO_COPY && list >= 0) bar_copy(TEXT_OF(r->row.more));
    else if (what == DO_GO && list >= 1) { if (r->target[0]) go(r, list == 2, false); else edit(r->row.name); }
    else if (what == DO_EDIT) edit("");
    else if (what == DO_SIGN_IN) { wchar_t exe[MAX_PATH]; if (under(L"ProgramFiles", L"Tailscale\\tailscale-ipn.exe", exe)) bar_open(exe, true); }
    else if (what == DO_BOXD_IN) go(NULL, true, false);
    else if (what == DO_SITE && r->url[0] && MultiByteToWideChar(CP_UTF8, 0, r->url, -1, w, 160)) bar_open(w, true);
    else if (what == DO_UNLOCK && list == 1 && r->target[0]) go(r, false, true);
    else if (what == DO_ADMIN) bar_open(L"https://login.tailscale.com/admin/machines", true);
    free(r);
}
