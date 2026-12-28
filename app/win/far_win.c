// Other computers: those of the user's Tailscale network, those `ssh` knows, and machines rented from boxd.
// Tailscale is asked through its own pipe, which costs next to nothing; boxd only while the list is on screen.
#include "bar_win.h"
#include <stdio.h>
#include <stdarg.h>

enum { WANT_SIGN = 0, WANT_TAIL = 1, WANT_SERVERS = 2 };
enum { REST_MS = 10000, LOOK_MS = 2000, ABSENT_MS = 60000, CLOUD_MS = 30000, FLIP_MS = 15000 };
enum { MOST = 64, MAX_TEXT = 4 * 1024 * 1024, NAME = 160, SCRIPT = 2400 };

typedef struct { char name[NAME], full[NAME], ip[64]; uint32_t online, ago, slow, shell, os; } Peer;
typedef struct { char alias[NAME], name[NAME], user[64]; } Host;
typedef struct { char name[NAME], user[64], address[NAME], key[NAME]; int port; } Login;
typedef struct { BarFarRow b; char target[NAME * 2], key[NAME], url[NAME]; int port; } Row;
typedef struct { char *text; size_t len; } Text;

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarFar g_far;
static Row g_rows[3][MOST];                       // Devices, servers, machines of boxd
static uint32_t g_n[3];
static char g_said[3][160];                       // This PC, what Tailscale complains about, what boxd does
static volatile LONG g_want, g_flip;              // g_flip: 0 nothing, 1 switch off, 2 switch on
static HANDLE g_wake, g_cloud_wake;

// ---- Text ----

static bool same(const char *a, const char *b) { return *a && _stricmp(a, b) == 0; }
static bool ends(const char *s, const char *with) { size_t n = strlen(s), k = strlen(with); return n >= k && _stricmp(s + n - k, with) == 0; }
static void set(char *out, size_t cap, const char *s) { (void)strncpy_s(out, cap, s, _TRUNCATE); }
static uint32_t hash(uint32_t h, const char *s) {
    for (h ^= 2166136261u; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h ? h : 1;
}
// Fit to be handed to `ssh` or `boxd`: nothing they would take for an option, and nothing a command line would.
static bool plain(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n >= NAME || *s == '-' || *s == '.') return false;
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || strchr("._-", *s))) return false;
    return true;
}
static bool add(char *out, size_t cap, const char *how, ...) {
    size_t n = strlen(out);
    va_list a;
    va_start(a, how);
    int k = _vsnprintf_s(out + n, cap - n, _TRUNCATE, how, a);
    va_end(a);
    return k >= 0;
}

// ---- JSON: only finds its way. A value is a pointer to its first letter; NULL is one that isn't there. ----

static const char *gap(const char *p) { while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++; return p; }
// Behind a value, or NULL when the text ends or makes no sense.
static const char *past(const char *p) {
    int deep = 0;
    do {
        p = gap(p);
        if (*p == '"') {
            for (p++; *p && *p != '"'; p++) if (*p == '\\' && !*++p) return NULL;
            if (!*p) return NULL;
            p++;
        } else if (*p == '{' || *p == '[') { deep++; p++; }
        else if (*p == '}' || *p == ']') { deep--; p++; }
        else if (deep && (*p == ',' || *p == ':')) p++;
        else { size_t n = strcspn(p, ",:{}[]\" \r\n\t"); if (n == 0) return NULL; p += n; }
    } while (deep > 0);
    return deep == 0 ? p : NULL;
}
// Steps through an object or a list. `at` starts as NULL. Gives the next value, and its name in an object.
static const char *next(const char *in, const char **at, const char **name) {
    if (!in) return NULL;
    in = gap(in);
    if (*in != '{' && *in != '[') return NULL;
    const char *p = *at ? past(*at) : in + 1;
    if (!p) return NULL;
    p = gap(p);
    if (*at) { if (*p != ',') return NULL; p = gap(p + 1); }
    if (!*p || *p == '}' || *p == ']') return NULL;
    if (*in == '{') {
        if (name) *name = p;
        p = past(p);
        if (!p || *(p = gap(p)) != ':') return NULL;
        p = gap(p + 1);
    }
    return *at = p;
}
static const char *get(const char *in, const char *name) {
    const char *at = NULL, *key = NULL;
    size_t n = strlen(name);
    if (!in || *gap(in) != '{') return NULL;
    while (next(in, &at, &key)) if (*key == '"' && strncmp(key + 1, name, n) == 0 && key[n + 1] == '"') return at;
    return NULL;
}
static bool yes(const char *v) { return v && strncmp(v, "true", 4) == 0; }
static const char *text(const char *v, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    if (!v || *v != '"') return out;
    for (v++; *v && *v != '"' && n + 5 < cap; v++) {
        unsigned c = (uint8_t)*v;
        if (*v == '\\') {
            char *end = NULL, hex[5] = { 0 };
            v++;
            c = *v == 'n' || *v == 't' || *v == 'r' ? ' ' : (uint8_t)*v;
            if (*v == 'u' && strlen(v) > 4) { memcpy(hex, v + 1, 4); c = strtoul(hex, &end, 16); v += 4; if (c >= 0xD800 && c < 0xE000) c = '?'; if (c < 32) c = ' '; }
            else if (!*v) break;
            if (c >= 0x800) { out[n++] = (char)(0xE0 | c >> 12); out[n++] = (char)(0x80 | (c >> 6 & 63)); out[n++] = (char)(0x80 | (c & 63)); continue; }
            if (c >= 0x80) { out[n++] = (char)(0xC0 | c >> 6); out[n++] = (char)(0x80 | (c & 63)); continue; }
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
    return out;
}

// ---- Files ----

static bool under(const wchar_t *var, const wchar_t *rest, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(var, dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH || _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\%s", dir, rest) < 0) return false;
    DWORD a = GetFileAttributesW(out);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static char *read_file(const wchar_t *path, uint64_t *when) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER n = { 0 };
    FILETIME t = { 0 };
    DWORD got = 0;
    char *out = NULL;
    if (f == INVALID_HANDLE_VALUE) return NULL;
    if (when && GetFileTime(f, NULL, NULL, &t)) *when = *when * 31 + ((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime);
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
static wchar_t *with(const wchar_t *extra) {
    wchar_t *all = GetEnvironmentStringsW(), *out = NULL;
    size_t n = 0, k = wcslen(extra) + 1;
    if (!all) return NULL;
    while (all[n]) n += wcslen(all + n) + 1;
    out = calloc(k + n + 1, sizeof *out);
    if (out) { memcpy(out, extra, k * sizeof *out); memcpy(out + k, all, n * sizeof *out); }
    (void)FreeEnvironmentStringsW(all);
    return out;
}
static int run(wchar_t *line, const wchar_t *dir, const wchar_t *extra, DWORD ms, char **out, char **err) {
    wchar_t *env = extra ? with(extra) : NULL;
    Text t[2] = { 0 };
    HANDLE r[2] = { 0 }, w[3] = { 0 };
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOEXW si = { .StartupInfo = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES } };
    PROCESS_INFORMATION p = { 0 };
    SIZE_T size = 0;
    DWORD code = (DWORD)-1;
    bool ok = CreatePipe(&r[0], &w[0], &sa, 0) && CreatePipe(&r[1], &w[1], &sa, 0);
    w[2] = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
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
    for (ULONGLONG until = GetTickCount64() + ms; ok;) {
        bool over = WaitForSingleObject(p.hProcess, 10) == WAIT_OBJECT_0;
        for (int i = 0; i < 2; i++) for (DWORD n = 0, got = 0; PeekNamedPipe(r[i], NULL, 0, NULL, &n, NULL) && n > 0 && grow(&t[i], n) && ReadFile(r[i], t[i].text + t[i].len, n, &got, NULL) && got;) t[i].len += got;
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
static bool boxd_program(wchar_t exe[MAX_PATH]) {
    return under(L"USERPROFILE", L".local\\bin\\boxd.exe", exe) || SearchPathW(NULL, L"boxd.exe", NULL, MAX_PATH, exe, NULL) > 0;
}
// 1: not on this PC. 2: signed out. 3: no answer. 4: `out` is its list, to be freed.
static uint32_t boxd_list(char **out, char **why) {
    wchar_t exe[MAX_PATH], login[MAX_PATH], line[MAX_PATH + 80];
    *out = *why = NULL;
    if (!boxd_program(exe)) return 1;
    // Without a login it would open the browser, out of nowhere. The file is only looked for, not read.
    if (!under(L"APPDATA", L"boxd\\credentials.json", login)) return 2;
    (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" machine list --region all --json", exe);
    // It counts how often it is used. This isn't the user using it.
    return run(line, NULL, L"BOXD_TELEMETRY=0", 20000, out, why) == 0 && *out ? 4 : 3;
}

// ---- Terminals ----

typedef struct { char target[NAME * 2], key[NAME]; wchar_t name[NAME]; int port; bool cloud, login; } Trip;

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
    static wchar_t line[SCRIPT + MAX_PATH * 2 + NAME];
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

// `s` in single quotes for PowerShell. False if it has something no quoting makes safe on every command line on the way.
static bool quote(char *out, size_t cap, const char *s) {
    size_t n = strlen(out);
    if (strpbrk(s, "\"\r\n") || strlen(s) * 2 + n + 3 > cap) return false;
    out[n++] = '\'';
    for (; *s; s++) { if (*s == '\'') out[n++] = '\''; out[n++] = *s; }
    out[n++] = '\'';
    out[n] = 0;
    return true;
}
static bool good_target(const char *t) {
    char user[NAME * 2];
    const char *at = strchr(t, '@');
    if (!at) return plain(t);
    set(user, sizeof user, t);
    user[at - t] = 0;
    return plain(user) && plain(at + 1);
}
// Signs in, and leaves the reason on the screen when that didn't work. `sock`: an agent that is given what the user unlocks.
static bool ssh_script(char out[SCRIPT], const char *ssh, const char *target, const char *key, int port, const char *sock) {
    out[0] = 0;
    if (!good_target(target)) return false;
    if (*sock && (!add(out, SCRIPT, "$env:SSH_AUTH_SOCK = ") || !quote(out, SCRIPT, sock) || !add(out, SCRIPT, "; "))) return false;
    if (!add(out, SCRIPT, "& ") || !quote(out, SCRIPT, ssh) || !add(out, SCRIPT, " ")) return false;
    if (*sock) (void)add(out, SCRIPT, "-o AddKeysToAgent=yes ");
    if (*key && (!add(out, SCRIPT, "-i ") || !quote(out, SCRIPT, key) || !add(out, SCRIPT, " "))) return false;
    if (port) (void)add(out, SCRIPT, "-p %d ", port);
    return add(out, SCRIPT, "%s; if ($LASTEXITCODE -eq 255) { pause }", target);
}
// The shell there hands on how its last command ended, so only a visit that is over at once has a reason that must stay.
static bool cloud_script(char out[SCRIPT], const char *exe, const char *what) {
    out[0] = 0;
    return add(out, SCRIPT, "$t = Get-Date; & ") && quote(out, SCRIPT, exe) && add(out, SCRIPT, " %s; if ($LASTEXITCODE -ne 0 -and ((Get-Date) - $t).TotalSeconds -lt 15) { pause }", what);
}

#ifndef FAR_FAKE
static DWORD WINAPI travel(void *arg) {
    Trip *t = arg;
    char script[SCRIPT] = "", exe[MAX_PATH * 3] = "", sock[MAX_PATH] = "", key[MAX_PATH * 3] = "", what[NAME * 2 + 16];
    wchar_t path[MAX_PATH], wide[SCRIPT];
    bool ok = false;
    if (t->cloud) {
        (void)sprintf_s(what, sizeof what, t->login ? "auth login" : "connect %s", t->target);
        ok = boxd_program(path) && WideCharToMultiByte(CP_UTF8, 0, path, -1, exe, sizeof exe, NULL, NULL) && (t->login || plain(t->target)) && cloud_script(script, exe, what);
    } else if (newest_ssh(path)) {
        (void)WideCharToMultiByte(CP_UTF8, 0, path, -1, exe, sizeof exe, NULL, NULL);
        wchar_t k[MAX_PATH] = L"", full[MAX_PATH];
        (void)MultiByteToWideChar(CP_UTF8, 0, t->key, -1, k, MAX_PATH);
        // A key that is gone must not keep `ssh` from trying the others.
        bool there = k[0] == L'~' ? under(L"USERPROFILE", k + 2, full) : k[0] && wcscpy_s(full, MAX_PATH, k) == 0 && GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES;
        if (there) { for (wchar_t *c = full; *c; c++) if (*c == L'\\') *c = L'/'; (void)WideCharToMultiByte(CP_UTF8, 0, full, -1, key, sizeof key, NULL, NULL); }
        if (!agent(path, sock)) sock[0] = 0;
        ok = ssh_script(script, exe, t->target, key, t->port, sock);
    }
    if (ok && MultiByteToWideChar(CP_UTF8, 0, script, -1, wide, SCRIPT)) window(t->name, wide); else (void)MessageBeep(MB_ICONWARNING);
    free(t);
    return 0;
}
static void go(const Row *r, bool cloud, bool login) {
    Trip *t = calloc(1, sizeof *t);
    if (!t) return;
    t->cloud = cloud;
    t->login = login;
    if (r) { set(t->target, sizeof t->target, r->target); set(t->key, sizeof t->key, r->key); t->port = r->port; }
    (void)MultiByteToWideChar(CP_UTF8, 0, r ? r->b.name : "boxd", -1, t->name, NAME - 1);
    for (wchar_t *c = t->name; *c; c++) if (*c == L'"' || *c == L'\\') *c = L' ';
    (void)AllowSetForegroundWindow(ASFW_ANY);
    HANDLE h = CreateThread(NULL, 512 * 1024, travel, t, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h); else free(t);
}
#endif

// ---- Who signs in where: servers.toml. It is only ever added to. ----

static const char k_head[] =
    "# Who signs in to which server. Aorta adds servers it finds in the ssh commands you have typed.\r\n"
    "# It never changes or removes what is here, so you can: name and user are enough, the rest is optional.\r\n"
    "#\r\n# [[server]]\r\n# name = \"web\"\r\n# user = \"ada\"\r\n# address = \"203.0.113.7\"\r\n# key = \"~/.ssh/id_ed25519\"\r\n# port = 22\r\n";

static uint32_t read_logins(char *t, Login out[MOST]) {
    uint32_t n = 0;
    bool in = false;
    char *rest = NULL;
    for (char *l = t ? strtok_s(t, "\r\n", &rest) : NULL; l; l = strtok_s(NULL, "\r\n", &rest)) {
        l += strspn(l, " \t");
        if (*l == '[') {
            in = strncmp(l, "[[server]]", 10) == 0 && n < MOST;
            if (in) out[n++] = (Login){ 0 };
            continue;
        }
        char *v = strchr(l, '=');
        if (!in || *l == '#' || !v) continue;
        size_t k = strcspn(l, " \t=");
        v += 1 + strspn(v + 1, " \t");
        Login *o = &out[n - 1];
        if (k == 4 && strncmp(l, "port", 4) == 0) { int p = atoi(v); o->port = p > 0 && p < 65536 ? p : 0; continue; }
        if (*v != '"' && *v != '\'') continue;
        char q = *v++, word[NAME];
        size_t m = 0;
        for (; *v && *v != q && m + 1 < sizeof word; v++) { if (q == '"' && *v == '\\' && v[1]) v++; word[m++] = *v; }
        word[m] = 0;
        if (k == 4 && strncmp(l, "name", 4) == 0) set(o->name, sizeof o->name, word);
        else if (k == 4 && strncmp(l, "user", 4) == 0) set(o->user, sizeof o->user, word);
        else if (k == 7 && strncmp(l, "address", 7) == 0) set(o->address, sizeof o->address, word);
        else if (k == 3 && strncmp(l, "key", 3) == 0) set(o->key, sizeof o->key, word);
    }
    return n;
}
static bool book_path(wchar_t out[MAX_PATH + 40]) { return bar_data_path(L"servers.toml", out, true); }
static void add_logins(const Login *l, uint32_t n) {
    wchar_t path[MAX_PATH + 40];
    size_t cap = sizeof k_head + (size_t)n * 1000 + 1;
    char *t = calloc(1, cap);
    if (!t || !book_path(path)) { free(t); return; }
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) (void)add(t, cap, "%s", k_head);
    for (uint32_t i = 0; i < n; i++) {
        (void)add(t, cap, "\r\n[[server]]\r\nname = \"%s\"\r\nuser = \"%s\"\r\n", l[i].name, l[i].user);
        if (l[i].address[0]) (void)add(t, cap, "address = \"%s\"\r\n", l[i].address);
        if (l[i].key[0]) (void)add(t, cap, "key = '%s'\r\n", l[i].key);
        if (l[i].port) (void)add(t, cap, "port = %d\r\n", l[i].port);
    }
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD did = 0;
    if (f != INVALID_HANDLE_VALUE) { (void)WriteFile(f, t, (DWORD)strlen(t), &did, NULL); (void)CloseHandle(f); }
    free(t);
}

// The next word of a command line, quotes taken off. False at its end, or where another command begins.
static bool word(const char **p, char *out, size_t cap) {
    const char *s = *p + strspn(*p, " \t");
    char q = 0;
    size_t n = 0;
    bool any = false;
    for (; *s && *s != '\r' && *s != '\n'; s++) {
        if (q) { if (*s == q) { q = 0; continue; } }
        else if (*s == '"' || *s == '\'') { q = *s; any = true; continue; }
        else if (*s == ' ' || *s == '\t' || strchr("|;&>", *s)) break;
        any = true;
        if (n + 1 < cap) out[n++] = *s;
    }
    out[n] = 0;
    *p = s;
    return any;
}
// Is this line an `ssh` command that says who signs in where?
static bool typed(const char *l, Login *o) {
    char w[NAME];
    *o = (Login){ 0 };
    if (!word(&l, w, sizeof w) || (_stricmp(w, "ssh") != 0 && _stricmp(w, "ssh.exe") != 0)) return false;
    while (word(&l, w, sizeof w)) {
        if (w[0] != '-') {
            // The computer. What follows is for it to run.
            char *at = strrchr(w, '@');
            if (at) { *at = 0; set(o->user, sizeof o->user, w); }
            set(o->name, sizeof o->name, at ? at + 1 : w);
            return plain(o->name) && plain(o->user) && !strpbrk(o->key, "'\"\r\n");
        }
        // Several options can be in one word, the last of them with its value: `-Nti key`.
        size_t i = 1 + strcspn(w + 1, "BbcDEeFIiJLlmOoPpQRSWw");
        if (!w[i]) continue;
        char what = w[i], v[NAME];
        if (w[i + 1]) set(v, sizeof v, w + i + 1); else if (!word(&l, v, sizeof v)) return false;
        if (what == 'l') set(o->user, sizeof o->user, v);
        else if (what == 'p') { o->port = atoi(v); if (o->port == 22 || o->port < 0 || o->port > 65535) o->port = 0; }
        else if (what == 'i') {
            static const char *const k_home[] = { "$env:userprofile/", "%userprofile%/", "$home/" };
            for (char *c = v; *c; c++) if (*c == '\\') *c = '/';
            set(o->key, sizeof o->key, v);
            for (int k = 0; k < 3; k++) if (_strnicmp(v, k_home[k], strlen(k_home[k])) == 0) (void)sprintf_s(o->key, sizeof o->key, "~/%s", v + strlen(k_home[k]));
        }
    }
    return false;
}

static bool named(const Login *l, const Peer *p, const Host *h) {
    const char *all[5] = { p ? p->name : "", p ? p->full : "", p ? p->ip : "", h ? h->alias : "", h ? h->name : "" };
    for (int i = 0; i < 5; i++) if (same(all[i], l->name) || same(all[i], l->address)) return true;
    return false;
}
static const Host *host_of(const Peer *p, const Host *h, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) if (same(p->name, h[i].alias) || same(p->full, h[i].alias) || same(p->ip, h[i].alias) || same(p->name, h[i].name) || same(p->full, h[i].name) || same(p->ip, h[i].name)) return &h[i];
    return NULL;
}
// Looks among the `ssh` commands somebody has typed for those about computers nothing is known of yet.
static bool learn(const Peer *p, uint32_t pn, const Host *h, uint32_t hn, const Login *known, uint32_t kn) {
    static const wchar_t *const k_at[][2] = { { L"USERPROFILE", L".bash_history" }, { L"APPDATA", L"Microsoft\\Windows\\PowerShell\\PSReadLine\\ConsoleHost_history.txt" } };
    static uint64_t looked;
    Login *new = NULL, l;
    uint32_t n = 0;
    uint64_t when = pn * 131u + hn * 31u + kn;
    char *t[2] = { 0 };
    if (testing()) return false;
    for (int i = 0; i < 2; i++) { wchar_t path[MAX_PATH]; if (under(k_at[i][0], k_at[i][1], path)) t[i] = read_file(path, &when); }
    if (when != looked && (new = calloc(MOST, sizeof *new))) {
        looked = when;
        for (uint32_t i = 0; i < pn + hn && n < MOST; i++) {
            const Host *host = i < pn ? host_of(&p[i], h, hn) : &h[i - pn];
            const Peer *peer = i < pn ? &p[i] : NULL;
            bool have = host && host->user[0];
            for (uint32_t k = 0; k < kn && !have; k++) have = named(&known[k], peer, host);
            for (uint32_t k = 0; k < n && !have; k++) have = named(&new[k], peer, host);
            if (have) continue;
            // What was typed last counts; a key it was once given still fits the same user.
            bool any = false;
            Login best = { 0 };
            for (int f = 0; f < 2; f++) for (const char *line = t[f]; line && *line;) {
                if (typed(line, &l) && named(&l, peer, host)) { if (!l.key[0] && any && same(l.user, best.user)) set(l.key, sizeof l.key, best.key); best = l; any = true; }
                line += strcspn(line, "\n");
                if (*line) line++;
            }
            if (!any) continue;
            const char *name = peer ? peer->name : host->alias;
            if (!same(best.name, name)) set(best.address, sizeof best.address, best.name);
            set(best.name, sizeof best.name, name);
            new[n++] = best;
        }
        if (n) add_logins(new, n);
    }
    free(new); free(t[0]); free(t[1]);
    return n > 0;
}
// The first time, what Smooth had collected comes along.
static void move_in(void) {
    static bool did;
    wchar_t path[MAX_PATH + 40], old[MAX_PATH];
    if (did || testing()) return;
    did = true;
    if (!book_path(path) || GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES || !under(L"LOCALAPPDATA", L"Smooth\\servers.toml", old)) return;
    char *t = read_file(old, NULL);
    Login *l = calloc(MOST, sizeof *l);
    uint32_t n = l ? read_logins(t, l) : 0, k = 0;
    for (uint32_t i = 0; i < n; i++) if (plain(l[i].name) && plain(l[i].user) && (!l[i].address[0] || plain(l[i].address)) && !strpbrk(l[i].key, "'\r\n")) l[k++] = l[i];
    if (k) add_logins(l, k);
    free(l); free(t);
}
static uint32_t read_book(Login out[MOST]) {
    wchar_t path[MAX_PATH + 40];
    char *t = book_path(path) ? read_file(path, NULL) : NULL;
    uint32_t n = read_logins(t, out);
    free(t);
    return n;
}

// ---- The settings of `ssh`: only what a list needs; `ssh` itself reads the rest. ----

static uint32_t read_hosts(char *t, Host out[MOST], char user[64]) {
    uint32_t n = 0, from = 0;
    bool all = true;
    char *rest = NULL;
    user[0] = 0;
    for (char *l = t ? strtok_s(t, "\r\n", &rest) : NULL; l; l = strtok_s(NULL, "\r\n", &rest)) {
        char key[16] = "", w[NAME];
        l += strspn(l, " \t");
        size_t k = strcspn(l, " \t=");
        if (*l == '#' || k == 0 || k >= sizeof key || !l[k]) continue;
        memcpy(key, l, k);
        const char *v = l + k + strspn(l + k, " \t=");
        if (same(key, "host")) {
            from = n;
            all = strcmp(v, "*") == 0;
            while (word(&v, w, sizeof w)) if (plain(w) && n < MOST) { out[n] = (Host){ 0 }; set(out[n].alias, NAME, w); set(out[n++].name, NAME, w); }
        } else if (same(key, "match")) { from = n; all = false; }
        else if (same(key, "hostname") && word(&v, w, sizeof w)) { for (uint32_t i = from; i < n; i++) if (!strstr(w, "%")) set(out[i].name, NAME, w); }
        else if (same(key, "user") && word(&v, w, sizeof w)) {
            // The first word on something is the one that counts.
            if (all) { if (!user[0]) set(user, 64, w); } else for (uint32_t i = from; i < n; i++) if (!out[i].user[0]) set(out[i].user, 64, w);
        }
    }
    return n;
}
// Places for code have no shell, and boxd's machines have a list of their own.
static bool no_server(const Host *h) {
    static const char *const k_code[] = { "github.com", "gitlab.com", "bitbucket.org", "ssh.dev.azure.com" };
    for (int i = 0; i < 4; i++) if (same(h->name, k_code[i])) return true;
    return same(h->user, "git") || same(h->alias, "boxd.sh") || ends(h->alias, ".boxd") || ends(h->alias, ".boxd.sh");
}

// ---- What Tailscale says ----

// Minutes since "2026-12-19T00:48:12.1Z", in steps that get coarser, so that a list at rest stays as it is. 0: never.
static uint32_t ago(const char *s) {
    SYSTEMTIME t = { 0 };
    FILETIME then, now;
    if (sscanf_s(s, "%4hu-%2hu-%2huT%2hu:%2hu:%2hu", &t.wYear, &t.wMonth, &t.wDay, &t.wHour, &t.wMinute, &t.wSecond) != 6 || t.wYear < 1970 || !SystemTimeToFileTime(&t, &then)) return 0;
    GetSystemTimeAsFileTime(&now);
    int64_t m = ((int64_t)((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime) - (int64_t)((uint64_t)then.dwHighDateTime << 32 | then.dwLowDateTime)) / 600000000;
    if (m < 1) m = 1;
    if (m > 5000000) m = 5000000;
    return (uint32_t)(m < 60 ? m : m < 1440 ? m - m % 60 : m - m % 1440);
}
static uint32_t os_of(const char *s) {
    return same(s, "windows") ? 1 : same(s, "macos") ? 2 : same(s, "linux") || same(s, "freebsd") || same(s, "openbsd") ? 3 : same(s, "ios") || same(s, "android") ? 4 : 0;
}
static bool read_peer(const char *v, Peer *o) {
    char w[NAME];
    *o = (Peer){ 0 };
    (void)text(get(v, "DNSName"), o->full, NAME);
    size_t n = strlen(o->full);
    if (n && o->full[n - 1] == '.') o->full[n - 1] = 0;
    set(o->name, NAME, o->full);
    o->name[strcspn(o->name, ".")] = 0;
    // Those that only pass traffic on belong to somebody else.
    if (!o->name[0] || ends(o->full, ".mullvad.ts.net") || yes(get(v, "ShareeNode"))) return false;
    const char *at = NULL, *ips = get(v, "TailscaleIPs"), *keys = get(v, "sshHostKeys");
    if (ips && next(ips, &at, NULL)) (void)text(at, o->ip, sizeof o->ip);
    o->os = os_of(text(get(v, "OS"), w, sizeof w));
    at = NULL;
    o->shell = o->os == 3 || (keys && next(keys, &at, NULL));
    o->online = yes(get(v, "Online"));
    if (!o->online) o->ago = ago(text(get(v, "LastSeen"), w, sizeof w));
    // While something is being sent: straight there, or through a relay.
    else o->slow = yes(get(v, "Active")) && !text(get(v, "CurAddr"), w, sizeof w)[0];
    return true;
}
enum { TAIL_MISSING, TAIL_OFF, TAIL_WAITING, TAIL_SIGNED_OUT, TAIL_ON };
static uint32_t read_status(const char *t, Peer out[MOST], uint32_t *n, bool *names, char me[160], char bad[160]) {
    char w[NAME];
    const char *at = NULL, *list = get(t, "Peer");
    (void)text(get(t, "BackendState"), w, sizeof w);
    uint32_t st = same(w, "Running") ? TAIL_ON : same(w, "Stopped") ? TAIL_OFF : same(w, "NeedsLogin") || same(w, "NeedsMachineAuth") ? TAIL_SIGNED_OUT : TAIL_WAITING;
    *n = 0;
    if (st != TAIL_ON) return st;                 // Without the network nobody can say who is there.
    Peer self;
    if (read_peer(get(t, "Self"), &self)) (void)sprintf_s(me, 160, "%.90s, %s", self.name, self.ip);
    *names = yes(get(get(t, "CurrentTailnet"), "MagicDNSEnabled"));
    while (*n < MOST && next(list, &at, NULL)) if (read_peer(at, &out[*n])) (*n)++;
    at = NULL;
    if (next(get(t, "Health"), &at, NULL)) (void)text(at, bad, 160);
    return st;
}
static int by_row(const void *a, const void *b) {
    static const uint8_t k_rank[] = { 2, 0, 1 };  // There, not known, not there
    const Row *x = a, *y = b;
    if (x->b.online != y->b.online) return k_rank[x->b.online % 3] - k_rank[y->b.online % 3];
    int c = _stricmp(x->b.name, y->b.name);
    return c ? c : x->b.id < y->b.id ? -1 : x->b.id > y->b.id;
}
// Fills in who signs in there and how, as far as anything says so.
static void way_to(Row *r, const Peer *p, const Host *h, const Login *l, uint32_t ln, const char *anywhere, bool names) {
    const Login *k = NULL;
    const char *place = h ? h->alias : names ? p->name : p->ip, *user = "";
    for (uint32_t i = 0; i < ln && !k; i++) if (plain(l[i].user) && named(&l[i], p, h)) k = &l[i];
    if (k) {
        user = k->user;
        if (k->address[0]) place = k->address;
        set(r->key, sizeof r->key, k->key);
        r->port = k->port;
    } else if (!(h && h->user[0]) && !anywhere[0] && p) {
        // Whoever signs in to most of the others most likely does here too.
        uint32_t most = 0;
        for (uint32_t i = 0; i < ln; i++) {
            uint32_t n = 0;
            for (uint32_t j = 0; j < ln; j++) n += same(l[j].user, l[i].user);
            if (n > most && plain(l[i].user)) { most = n; user = l[i].user; }
        }
    }
    // `ssh` knows the way itself when its settings name the user.
    bool own = !k && ((h && h->user[0]) || anywhere[0]);
    if (own) set(r->target, sizeof r->target, place);
    else if (user[0]) (void)sprintf_s(r->target, sizeof r->target, "%s@%s", user, place);
    if (!good_target(r->target)) r->target[0] = 0;
    r->b.ready = r->target[0] != 0;
    set(r->b.user, sizeof r->b.user, own ? (h && h->user[0] ? h->user : anywhere) : user);
}

// ---- The threads ----

static void publish(int list, const Row *rows, uint32_t n, const BarFar *f, const char said[3][160]) {
    AcquireSRWLockExclusive(&g_mu);
    bool new = false;
    if (list >= 0) {
        new = g_n[list] != n;
        for (uint32_t i = 0; i < n && !new; i++) new = memcmp(&g_rows[list][i].b, &rows[i].b, sizeof rows->b) != 0;
        if (n) memcpy(g_rows[list], rows, n * sizeof *rows);
        g_n[list] = n;
    }
    if (f) {
        new |= g_far.tail != f->tail || g_far.busy != f->busy || g_far.there != f->there || g_far.rents != f->rents;
        g_far.rents = f->rents;
        g_far.tail = f->tail; g_far.busy = f->busy; g_far.there = f->there;
        for (int i = 0; i < 2; i++) if (strcmp(g_said[i], said[i]) != 0) { new = true; set(g_said[i], 160, said[i]); }
    }
    g_far.rev += new;
    ReleaseSRWLockExclusive(&g_mu);
    if (new) bar_changed();
}

static DWORD WINAPI look(void *arg) {
    static Peer peers[MOST];
    static Host hosts[MOST];
    static Login logins[MOST];
    static Row rows[MOST];
    (void)arg;
    ULONGLONG flip_until = 0;
    uint32_t flip_to = 0;
    wchar_t exe[MAX_PATH];
    const bool rents = boxd_program(exe);
    for (;;) {
        LONG want = g_want, flip = InterlockedExchange(&g_flip, 0);
        BarFar f = { 0 };
        char said[3][160] = { "", "", "" }, user[64] = "", *t = NULL;
        uint32_t pn = 0, n = 0;
        bool names = false;
        if (flip) {
            (void)tailscale("PATCH", "prefs", flip == 2 ? "{\"WantRunning\":true,\"WantRunningSet\":true}" : "{\"WantRunning\":false,\"WantRunningSet\":true}", &t);
            free(t);
            t = NULL;
            flip_to = flip == 2 ? TAIL_ON : TAIL_OFF;
            flip_until = GetTickCount64() + FLIP_MS;
        }
        f.rents = rents;
        int r = tailscale("GET", "status", "", &t);
        f.tail = r == 0 ? TAIL_MISSING : r == 1 ? TAIL_WAITING : read_status(t, peers, &pn, &names, said[0], said[1]);
        free(t);
        if (flip_to && (f.tail == flip_to || f.tail == TAIL_SIGNED_OUT || GetTickCount64() > flip_until)) flip_to = 0;
        f.busy = flip_to != 0;

        for (uint32_t i = 0; i < pn; i++) {
            rows[i] = (Row){ .b = { .id = hash(1, peers[i].full), .online = peers[i].online, .ago = peers[i].ago, .slow = want && peers[i].slow, .kind = peers[i].os } };
            set(rows[i].b.name, sizeof rows->b.name, peers[i].name);
            set(rows[i].b.more, sizeof rows->b.more, peers[i].ip);
        }
        qsort(rows, pn, sizeof *rows, by_row);
        publish(0, rows, pn, NULL, NULL);

        wchar_t path[MAX_PATH];
        t = !testing() && under(L"USERPROFILE", L".ssh\\config", path) ? read_file(path, NULL) : NULL;
        uint32_t hn = read_hosts(t, hosts, user), k = 0;
        free(t);
        for (uint32_t i = 0; i < hn; i++) if (!no_server(&hosts[i])) hosts[k++] = hosts[i];
        hn = k;
        if (want == WANT_SERVERS) move_in();
        uint32_t ln = read_book(logins);
        if (want == WANT_SERVERS && learn(peers, pn, hosts, hn, logins, ln)) ln = read_book(logins);
        for (uint32_t i = 0; i < pn + hn && n < MOST; i++) {
            const Peer *p = i < pn ? &peers[i] : NULL;
            const Host *h = p ? host_of(p, hosts, hn) : &hosts[i - pn];
            bool known = p && (p->shell || h);
            for (uint32_t j = 0; p && j < ln && !known; j++) known = named(&logins[j], p, h);
            if (p ? !known : false) continue;
            bool twice = false;
            for (uint32_t j = 0; !p && j < pn && !twice; j++) twice = host_of(&peers[j], h, 1) != NULL;
            if (twice) continue;
            Row *o = &rows[n++];
            *o = (Row){ .b = { .id = hash(2, p ? p->full : h->alias), .online = p ? p->online : 2, .ago = p ? p->ago : 0, .slow = p && want && p->slow } };
            set(o->b.name, sizeof o->b.name, p ? p->name : h->alias);
            set(o->b.more, sizeof o->b.more, p ? p->ip : h->name);
            way_to(o, p, h, logins, ln, user, names);
            f.there += o->b.online == 1;
        }
        qsort(rows, n, sizeof *rows, by_row);
        publish(1, rows, n, &f, said);
        if (g_want != want || g_flip) continue;
        (void)WaitForSingleObject(g_wake, flip_to ? 400 : want ? LOOK_MS : !bar_pref(P_FAR) ? INFINITE : f.tail == TAIL_MISSING ? ABSENT_MS : REST_MS);
    }
}

static int by_cloud(const void *a, const void *b) {
    const Row *x = a, *y = b;
    if (x->b.kind != y->b.kind) return x->b.kind < y->b.kind ? -1 : 1;
    int c = _stricmp(x->b.name, y->b.name);
    return c ? c : x->b.id < y->b.id ? -1 : x->b.id > y->b.id;
}
// Only a website, and nothing but its name and path.
static bool site(const char *u, char out[NAME]) {
    char host[NAME];
    if (strncmp(u, "https://", 8) == 0) u += 8;
    set(host, sizeof host, u);
    host[strcspn(host, "/")] = 0;
    for (const char *c = u + strlen(host); *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("._-/", *c))) return false;
    return plain(host) && strlen(u) < NAME - 9 && sprintf_s(out, NAME, "https://%s", u) > 0;
}
// The answer of `boxd machine list --json`. -1: that isn't one.
static int read_clouds(const char *t, Row out[MOST]) {
    static const char *const k_state[] = { "running", "standby", "hibernated", "stopped" };
    const char *at = NULL;
    char name[NAME], region[64], first[64] = "", w[NAME];
    int n = 0;
    bool many = false;
    if (!t || *gap(t) != '[') return -1;
    while (n < MOST && next(t, &at, NULL)) {
        Row *o = &out[n];
        *o = (Row){ .b = { .kind = 4 } };
        (void)text(get(at, "name"), name, sizeof name);
        (void)text(get(at, "region"), region, sizeof region);
        (void)sprintf_s(o->target, sizeof o->target, region[0] ? "%s.%s" : "%s", name, region);
        if (!plain(o->target)) continue;          // It ends up on a command line.
        if (n == 0) set(first, sizeof first, region); else many |= strcmp(first, region) != 0;
        (void)text(get(at, "status"), w, sizeof w);
        if (same(w, "suspended")) set(w, sizeof w, "standby");
        for (uint32_t i = 0; i < 4; i++) if (same(w, k_state[i])) o->b.kind = i;
        o->b.id = hash(3, o->target);
        o->b.online = o->b.kind == 0;
        o->b.ready = o->b.kind != 3;
        (void)text(get(at, "size"), o->b.more, sizeof o->b.more);
        o->b.site = site(text(get(at, "url"), w, sizeof w), o->url);
        set(o->b.name, sizeof o->b.name, name);
        n++;
    }
    // The region only matters where there are several.
    if (many) for (int i = 0; i < n; i++) set(out[i].b.name, sizeof out[i].b.name, out[i].target);
    qsort(out, (size_t)n, sizeof *out, by_cloud);
    return n;
}
static DWORD WINAPI look_clouds(void *arg) {
    static Row rows[MOST];
    (void)arg;
    for (ULONGLONG last = 0;;) {
        if (g_want != WANT_SERVERS) { (void)WaitForSingleObject(g_cloud_wake, INFINITE); continue; }
        ULONGLONG since = GetTickCount64() - last;
        if (last && since < CLOUD_MS) { (void)WaitForSingleObject(g_cloud_wake, (DWORD)(CLOUD_MS - since)); continue; }
        char *out = NULL, *why = NULL;
        uint32_t st = boxd_list(&out, &why);
        int n = st == 4 ? read_clouds(out, rows) : -1;
        char say[160] = "";
        if (st == 4 && n < 0) st = 3;
        if (st == 3 && why) {
            const char *l = why + strspn(why, " \r\n\t");
            if (_strnicmp(l, "error:", 6) == 0) l += 6 + strspn(l + 6, " ");
            set(say, sizeof say, l);
            say[strcspn(say, "\r\n")] = 0;
            if (strstr(why, "auth login") || strstr(why, "logged in") || strstr(why, "login expired") || strstr(why, "invalid or expired")) st = 2;
        }
        free(out); free(why);
        last = GetTickCount64();
        AcquireSRWLockExclusive(&g_mu);
        bool new = g_far.boxd != st || strcmp(g_said[2], say) != 0;
        g_far.boxd = st;
        set(g_said[2], 160, say);
        g_far.rev += new;
        ReleaseSRWLockExclusive(&g_mu);
        // When it doesn't answer once, what it said before stays.
        if (st != 3) publish(2, rows, n > 0 ? (uint32_t)n : 0, NULL, NULL);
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
    if (ok) *out = g_rows[list][i].b;
    ReleaseSRWLockShared(&g_mu);
    return ok;
}

static void edit(const char *name) {
    wchar_t path[MAX_PATH + 40], pad[MAX_PATH], line[MAX_PATH * 2 + 48];
    Login l = { 0 };
    if (!book_path(path)) return;
    if (name) set(l.name, sizeof l.name, name);
    if (name || GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        Login *all = calloc(MOST, sizeof *all);
        bool have = false;
        for (uint32_t i = 0, n = all ? read_book(all) : 0; name && i < n; i++) have |= same(all[i].name, name);
        free(all);
        if (!have) add_logins(&l, name != NULL);
    }
#ifndef FAR_FAKE
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION p = { 0 };
    if (!under(L"SystemRoot", L"System32\\notepad.exe", pad)) return;
    (void)swprintf_s(line, ARRAYSIZE(line), L"\"%s\" \"%s\"", pad, path);
    if (CreateProcessW(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &p)) { (void)CloseHandle(p.hProcess); (void)CloseHandle(p.hThread); }
#else
    (void)pad; (void)line;
#endif
}
enum { DO_OFF, DO_ON, DO_COPY, DO_GO, DO_EDIT, DO_SIGN_IN, DO_BOXD_IN, DO_SITE, DO_ADMIN };
// `id` is a row of any list.
void bar_far_do(uint32_t what, uint32_t id) {
    Row *r = calloc(1, sizeof *r);
    int list = -1;
    if (!r) return;
    AcquireSRWLockExclusive(&g_mu);
    for (int k = 0; k < 3; k++) for (uint32_t i = 0; i < g_n[k]; i++) if (g_rows[k][i].b.id == id) { *r = g_rows[k][i]; list = k; }
    if (what <= DO_ON) { g_far.busy = 1; g_far.rev++; }
    ReleaseSRWLockExclusive(&g_mu);
    wchar_t w[NAME];
    if (what <= DO_ON) { (void)InterlockedExchange(&g_flip, what == DO_ON ? 2 : 1); if (g_wake) (void)SetEvent(g_wake); }
    else if (what == DO_COPY && list >= 0) bar_copy((const uint8_t *)r->b.more, strlen(r->b.more));
    else if (what == DO_GO && list >= 1) { if (r->target[0]) go(r, list == 2, false); else edit(r->b.name); }
    else if (what == DO_EDIT) edit(NULL);
    else if (what == DO_SIGN_IN) { wchar_t exe[MAX_PATH]; if (under(L"ProgramFiles", L"Tailscale\\tailscale-ipn.exe", exe)) bar_open(exe, true); }
    else if (what == DO_BOXD_IN) go(NULL, true, true);
    else if (what == DO_SITE && r->url[0] && MultiByteToWideChar(CP_UTF8, 0, r->url, -1, w, NAME)) bar_open(w, true);
    else if (what == DO_ADMIN) bar_open(L"https://login.tailscale.com/admin/machines", true);
    free(r);
}
