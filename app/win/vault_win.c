// Password managers: Bitwarden's and Proton Pass' own command-line tools are started without a window, asked, and ended. What to
// say to them and what their answers mean is worked out in `keeper.blood`. Names and user names are kept in memory while a manager
// is open; a password or a code is fetched when it is copied, goes to the clipboard, and is wiped here at once. Saved, encrypted
// for this Windows account, are only the token of Secrets Manager and, if the user wants that, the key Bitwarden's tool gave us.
#include "bar_win.h"
#include <roapi.h>
#include <winstring.h>
#include <windows.security.credentials.ui.h>
#include <userconsentverifierinterop.h>
#include <wincrypt.h>
#include <wtsapi32.h>
#include <stdio.h>

enum { BIT, PROTON, SECRETS, N };                                                             // In keeper.blood
enum { VA_NEW, VA_MISSING, VA_OUT, VA_LOCKED, VA_OPEN, VA_SILENT };                   // In keeper.blood
enum { VQ_STATE, VQ_LIST, VQ_VAULTS, VQ_UNLOCK, VQ_SYNC, VQ_USER, VQ_PASS, VQ_CODE, VQ_MAIL, VQ_ALL, VQ_SHELVES }; // In keeper.blood
// What the panel says at its foot. In vault.blood.
enum { SAY_NOTHING, SAY_COPYING, SAY_USER, SAY_PASS, SAY_CODE, SAY_WRONG, SAY_NONE, SAY_FAILED, SAY_NO_HELLO, SAY_HELLO };
enum { KIND_LOGIN = 1 };                          // In keeper.blood
enum { HOW_WORD, HOW_HELLO, HOW_FREE };           // What opens Bitwarden again
// `g_want`: a bit for each manager, whether what they keep is on screen, when to lock, one of HOW_, whether that is the panel, and
// whether they have a window. That may stay open all day, so it doesn't count as being used.
enum { WANT_ALL = 7, WANT_PANEL = 8, WANT_TIME = 16, WANT_HOW = 64, WANT_HELLO = 256, WANT_SAFE = 512 };
enum { MOST = 5000, SHELVES = 500, BIGGEST = 64 * 1024 * 1024, WORD_MOST = 512, KEY = 256, FRESH_MS = 10 * 60000, LOOK_MS = 5000 };

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarVault g_now;                            // Like all here that isn't said otherwise, under g_mu
static BarKept *g_all[N];
static uint32_t g_n[N];
static BarShelf *g_shelf[N];                      // What the logins are sorted into
static uint32_t g_shelf_n[N];
static wchar_t g_word[WORD_MOST];                      // The master password, from the panel to the tool
static char g_take_key[200];                      // What is to be copied, or nothing
static uint32_t g_take_site, g_take_what;
static bool g_unlock;
static uint8_t g_key[KEY];                        // Bitwarden's, for this session. Only the thread uses it, and it is encrypted in between
static bool g_has_key;
static int g_kept_how;                            // How the key was saved, or 0: it isn't
static char g_server[256];                        // Where Bitwarden's tool is signed in, once `g_asked_server`
static bool g_asked_server;
static volatile LONG g_want, g_opened, g_shut, g_again, g_fixing, g_used, g_ask;
static HANDLE g_wake, g_bell;                     // g_bell: rung from a terminal, which finds it by name

// ---- Where the tools are ----

// AORTA_VAULT: in a test, a program that plays both tools. Nothing or "none" there: they aren't on this PC.
static bool testing(wchar_t fake[MAX_PATH]) {
    fake[0] = 0;
    if (!bar_testing()) return false;
    DWORD n = GetEnvironmentVariableW(L"AORTA_VAULT", fake, MAX_PATH);
    if (n >= MAX_PATH || wcscmp(fake, L"none") == 0) fake[0] = 0;
    return true;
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
static bool program(int k, wchar_t out[MAX_PATH]) {
    static const wchar_t *const k_name[N] = { L"bw", L"pass-cli", L"bws" };
    static wchar_t dirs[32768];
    if (testing(out)) return out[0] != 0;
    // One that was just installed is in the user's PATH, but not yet in ours.
    for (int from = 0; from < 2; from++) {
        DWORD n = sizeof dirs - sizeof *dirs;
        dirs[0] = 0;
        if (from == 0) (void)GetEnvironmentVariableW(L"PATH", dirs, ARRAYSIZE(dirs));
        else if (RegGetValueW(HKEY_CURRENT_USER, L"Environment", L"Path", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, dirs, &n) != ERROR_SUCCESS) dirs[0] = 0;
        // An empty one would mean the folder we happen to be in, and more.
        for (int i = 0; dirs[0] && i < 2; i++) if (SearchPathW(dirs, k_name[k], i ? L".cmd" : L".exe", MAX_PATH, out, NULL) > 0 && there(out) && !wcschr(out, L'"')) return true;
    }
    return under(L"LOCALAPPDATA", k == BIT ? L"Microsoft\\WinGet\\Links\\bw.exe" : k == PROTON ? L"Microsoft\\WinGet\\Links\\pass-cli.exe" : L"Microsoft\\WinGet\\Links\\bws.exe", out) && there(out);
}
// The tool is here, or at least the manager's own app.
static bool known(int k) {
    wchar_t p[MAX_PATH];
    if (program(k, p)) return true;
    if (testing(p) || k == SECRETS) return false;
    if (k == BIT) return (under(L"LOCALAPPDATA", L"Programs\\Bitwarden\\Bitwarden.exe", p) && there(p)) || (under(L"ProgramFiles", L"Bitwarden\\Bitwarden.exe", p) && there(p));
    return under(L"LOCALAPPDATA", L"ProtonPass", p) && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

// ---- What is saved ----

static const wchar_t k_key[] = L"bitwarden.bin", k_token[] = L"bitwarden-secrets.bin";
static bool saved(const wchar_t *name) {
    wchar_t path[MAX_PATH + 40];
    return bar_data_path(name, path, false) && there(path);
}
static void forget(const wchar_t *name) {
    wchar_t path[MAX_PATH + 40];
    if (bar_data_path(name, path, false)) (void)DeleteFileW(path);
}
static bool save(const wchar_t *name, const void *t, size_t n) {
    wchar_t path[MAX_PATH + 40];
    DATA_BLOB in = { (DWORD)n, (BYTE *)t }, out = { 0 };
    if (!bar_data_path(name, path, true) || !CryptProtectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    bar_write(path, out.pbData, out.cbData);
    (void)LocalFree(out.pbData);
    return there(path);
}
// How long it is, or 0. `cap` counts the end of the text.
static size_t load(const wchar_t *name, char *out, size_t cap) {
    wchar_t path[MAX_PATH + 40];
    DWORD n = 0;
    size_t m = 0;
    uint8_t *b = bar_data_path(name, path, false) ? bar_whole(path, 8192, &n) : NULL;
    DATA_BLOB in = { n, b }, o = { 0 };
    if (b && n && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &o) && o.cbData < cap) { memcpy(out, o.pbData, m = o.cbData); out[m] = 0; }
    if (o.pbData) { SecureZeroMemory(o.pbData, o.cbData); (void)LocalFree(o.pbData); }
    free(b);
    return m;
}

// ---- Asking ----

typedef struct { uint8_t *t; size_t n, room; } Said;
static void drop(Said *s) { if (s->t) SecureZeroMemory(s->t, s->room); free(s->t); *s = (Said){ 0 }; }
// Never `realloc`, which would leave a copy behind.
static bool room_for(Said *s, size_t more) {
    if (s->n + more < s->room) return true;
    size_t room = max(s->room * 2, s->n + more + 4096);
    uint8_t *t = room <= BIGGEST ? calloc(1, room) : NULL;
    if (!t) return false;
    if (s->t) { memcpy(t, s->t, s->n); SecureZeroMemory(s->t, s->room); free(s->t); }
    s->t = t;
    s->room = room;
    return true;
}
// Our environment and these. `size`: how much of it to wipe.
static wchar_t *env_of(const wchar_t *const *extra, int n, size_t *size) {
    wchar_t *all = GetEnvironmentStringsW(), *out = NULL;
    size_t old = 0, more = 0, at = 0;
    if (!all) return NULL;
    while (all[old]) old += wcslen(all + old) + 1;
    for (int i = 0; i < n; i++) more += wcslen(extra[i]) + 1;
    *size = (old + more + 1) * sizeof *out;
    if ((out = calloc(1, *size))) {
        for (int i = 0; i < n; i++) { size_t m = wcslen(extra[i]) + 1; memcpy(out + at, extra[i], m * sizeof *out); at += m; }
        memcpy(out + at, all, old * sizeof *out);
    }
    (void)FreeEnvironmentStringsW(all);
    return out;
}
// Asks `k`'s tool one thing and waits for it, but not forever. Its exit code, or -1. A secret goes in through the environment of
// that one program, which nobody but this user can read; a command line can be read by others.
static int ask(int k, uint32_t what, const char *key, const wchar_t *word, DWORD ms, Said *out, Said *ill) {
    wchar_t exe[MAX_PATH], line[MAX_PATH + 600], words[480] = L"", secret[WORD_MOST + 40] = L"", dir[MAX_PATH] = L"";
    char ask8[480];
    *out = *ill = (Said){ 0 };
    size_t m = aorta_vault_words((uint32_t)k, what, (const uint8_t *)key, strlen(key), (uint8_t *)ask8, sizeof ask8 - 1);
    if (!m || !program(k, exe) || MultiByteToWideChar(CP_UTF8, 0, ask8, (int)m, words, ARRAYSIZE(words) - 1) <= 0) return -1;
    size_t e = wcslen(exe);
    bool script = e > 4 && _wcsicmp(exe + e - 4, L".cmd") == 0, fake = bar_testing();
    (void)swprintf_s(line, ARRAYSIZE(line), script ? L"cmd.exe /d /s /c \"\"%s\"%s %s\"" : L"\"%s\"%s %s", exe, fake ? k == BIT ? L" bw" : k == PROTON ? L" pass-cli" : L" bws" : L"", words);
    wchar_t server[280];
    const wchar_t *extra[3] = { L"PROTON_PASS_DISABLE_TELEMETRY=1", L"PROTON_PASS_NO_UPDATE_CHECK=1" };
    int extras = k == PROTON ? 2 : 0;
    if (word) { (void)swprintf_s(secret, ARRAYSIZE(secret), L"AORTA_VAULT_WORD=%s", word); extra[extras++] = secret; }
    else if (k == BIT && g_has_key && CryptUnprotectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS)) {
        (void)swprintf_s(secret, ARRAYSIZE(secret), L"BW_SESSION=%hs", (char *)g_key);
        (void)CryptProtectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS);
        extra[extras++] = secret;
    } else if (k == SECRETS) {
        char token[WORD_MOST];
        extras = 0;
        if (!load(k_token, token, sizeof token)) return -1;
        (void)swprintf_s(secret, ARRAYSIZE(secret), L"BWS_ACCESS_TOKEN=%hs", token);
        SecureZeroMemory(token, sizeof token);
        extra[extras++] = secret;
        if (g_server[0]) { (void)swprintf_s(server, ARRAYSIZE(server), L"BWS_SERVER_URL=%hs", g_server); extra[extras++] = server; }
    }
    size_t env_n = 0, size = 0;
    wchar_t *env = env_of(extra, extras, &env_n);
    SecureZeroMemory(secret, sizeof secret);
    (void)GetEnvironmentVariableW(L"USERPROFILE", dir, MAX_PATH);
    HANDLE r[2] = { 0 }, w[3] = { 0 }, job = CreateJobObjectW(NULL, NULL);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    STARTUPINFOEXW si = { .StartupInfo = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES } };
    PROCESS_INFORMATION p = { 0 };
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION all = { .BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE };
    DWORD code = (DWORD)-1;
    bool ok = env && job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &all, sizeof all) && CreatePipe(&r[0], &w[0], &sa, 65536) && CreatePipe(&r[1], &w[1], &sa, 0);
    w[2] = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    // Only these three go to the program, and not to another one that is started right now.
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    si.lpAttributeList = calloc(1, size);
    si.StartupInfo.hStdInput = w[2];
    si.StartupInfo.hStdOutput = w[0];
    si.StartupInfo.hStdError = w[1];
    ok = ok && w[2] != INVALID_HANDLE_VALUE && si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)
        && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, w, sizeof w, NULL, NULL)
        && CreateProcessW(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, env, dir[0] ? dir : NULL, &si.StartupInfo, &p);
    if (env) { SecureZeroMemory(env, env_n); free(env); }
    if (ok && !AssignProcessToJobObject(job, p.hProcess)) { (void)TerminateProcess(p.hProcess, 1); ok = false; }
    if (p.hThread) (void)ResumeThread(p.hThread);
    for (int i = 0; i < 3; i++) if (w[i] && w[i] != INVALID_HANDLE_VALUE) (void)CloseHandle(w[i]);
    for (ULONGLONG until = GetTickCount64() + ms; ok;) {
        bool over = WaitForSingleObject(p.hProcess, 10) == WAIT_OBJECT_0;
        for (int i = 0; i < 2; i++) {
            Said *s = i ? ill : out;
            for (DWORD n = 0, got = 0; ok && PeekNamedPipe(r[i], NULL, 0, NULL, &n, NULL) && n > 0;) {
                if (!room_for(s, n) || !ReadFile(r[i], s->t + s->n, n, &got, NULL) || !got) { ok = false; break; }
                s->n += got;
            }
        }
        if (over && ok) (void)GetExitCodeProcess(p.hProcess, &code);
        if (over || GetTickCount64() >= until) break;
    }
    // Whatever it has started ends with it.
    if (job) (void)CloseHandle(job);
    if (p.hProcess) { (void)TerminateProcess(p.hProcess, 1); (void)CloseHandle(p.hProcess); (void)CloseHandle(p.hThread); }
    for (int i = 0; i < 2; i++) if (r[i]) (void)CloseHandle(r[i]);
    if (si.lpAttributeList) free(si.lpAttributeList);
    return (int)code;
}

// ---- What is known ----

static void news(void) { g_now.rev++; }
static void busy(int k, bool on) {
    AcquireSRWLockExclusive(&g_mu);
    g_now.busy = on ? g_now.busy | 1u << k : g_now.busy & ~(1u << k);
    news();
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
}
static void say(uint32_t what) {
    AcquireSRWLockExclusive(&g_mu);
    g_now.say = what;
    news();
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
}
// Takes the place of what was there. `all` is ours from then on.
static void set(int k, uint32_t state, BarKept *all, uint32_t n) {
    AcquireSRWLockExclusive(&g_mu);
    BarKept *old = g_all[k];
    uint32_t had = g_n[k];
    g_all[k] = all;
    g_n[k] = n;
    g_now.state[k] = state;
    if (state != VA_OPEN) { free(g_shelf[k]); g_shelf[k] = NULL; g_shelf_n[k] = 0; }
    news();
    ReleaseSRWLockExclusive(&g_mu);
    if (old) { SecureZeroMemory(old, had * sizeof *old); free(old); }
    bar_changed();
}
// The names of what they are sorted into. Without a name they are still kept apart.
static void sort_out(int k, const Said *s) {
    BarShelf *rows = s->n ? calloc(SHELVES, sizeof *rows) : NULL, *fit = NULL;
    size_t n = rows ? aorta_vault_shelves((uint32_t)k, s->t, s->n, rows, SHELVES) : 0;
    if (n && (fit = malloc(n * sizeof *fit))) memcpy(fit, rows, n * sizeof *fit);
    free(rows);
    if (!fit) return;
    AcquireSRWLockExclusive(&g_mu);
    free(g_shelf[k]);
    g_shelf[k] = fit;
    g_shelf_n[k] = (uint32_t)n;
    news();
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
}
static void ask_shelves(int k) {
    Said out, ill;
    if (ask(k, VQ_SHELVES, "", NULL, 20000, &out, &ill) == 0) sort_out(k, &out);
    drop(&out);
    drop(&ill);
}
static void lose_key(void) { SecureZeroMemory(g_key, sizeof g_key); g_has_key = false; }
static void note_saved(void) {
    uint32_t now = (g_kept_how ? 1u : 0u) | (saved(k_token) ? 2u : 0u);
    AcquireSRWLockExclusive(&g_mu);
    bool other = g_now.saved != now;
    if (other) { g_now.saved = now; news(); }
    ReleaseSRWLockExclusive(&g_mu);
    if (other) bar_changed();
}
// The saved key begins with how it was saved. So nobody gets round Windows Hello by choosing another way in the settings.
static void drop_kept(void) { forget(k_key); g_kept_how = 0; note_saved(); }
static bool keep_key(int how) {
    char t[KEY + 1] = { (char)('0' + how) };
    if (how == HOW_WORD || !g_has_key || !CryptUnprotectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS)) return false;
    memcpy(t + 1, g_key, KEY);
    (void)CryptProtectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS);
    bool ok = save(k_key, t, strnlen(t, KEY));
    SecureZeroMemory(t, sizeof t);
    g_kept_how = ok ? how : 0;
    note_saved();
    return ok;
}
static bool kept_key(int how) {
    char t[KEY + 1];
    size_t n = load(k_key, t, sizeof t);
    bool ok = n > 20 && n <= KEY && t[0] == '0' + how;
    if (ok) {
        lose_key();
        memcpy(g_key, t + 1, n - 1);
        g_has_key = CryptProtectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS);
        if (!g_has_key) lose_key();
    }
    SecureZeroMemory(t, sizeof t);
    return ok && g_has_key;
}
static uint32_t state_of(int k) {
    AcquireSRWLockShared(&g_mu);
    uint32_t s = g_now.state[k];
    ReleaseSRWLockShared(&g_mu);
    return s;
}
// Adds the logins of `text` to `rows`. False: that was no list.
static bool add(int k, const Said *s, const char *share, BarKept *rows, uint32_t *n) {
    size_t room = MOST - *n;
    if (!s->t || !s->n) return false;
    size_t got = aorta_vault_logins((uint32_t)k, s->t, s->n, (const uint8_t *)share, strlen(share), rows + *n, room);
    if (got > room) return false;
    *n += (uint32_t)got;
    return true;
}
static uint32_t told(int k, int code, const Said *out, const Said *ill) {
    static const uint8_t none[1];
    return aorta_vault_state((uint32_t)k, code, out->t ? out->t : none, out->n, ill->t ? ill->t : none, ill->n);
}
// Secrets Manager is on the server Bitwarden is on, and there is no other way to know.
static void learn_server(const Said *s) {
    size_t n = s->t ? aorta_vault_server(s->t, s->n, (uint8_t *)g_server, sizeof g_server - 1) : 0;
    g_server[n] = 0;
    g_asked_server = true;
}
// All logins of one that is open. Anything but VA_OPEN: it isn't, and why.
static uint32_t list(int k, BarKept *rows, uint32_t *n) {
    Said out, ill;
    uint32_t state = VA_OPEN;
    int code = ask(k, k == PROTON ? VQ_VAULTS : VQ_LIST, "", NULL, 30000, &out, &ill);
    if (k == SECRETS) { if ((state = told(k, code, &out, &ill)) == VA_OPEN && !add(k, &out, "", rows, n)) state = VA_SILENT; }
    else if (k == BIT) state = code == 0 && add(k, &out, "", rows, n) ? VA_OPEN : VA_SILENT;
    else if ((state = told(k, code, &out, &ill)) == VA_OPEN) {
        char shares[8192], *next = NULL;
        sort_out(k, &out);
        size_t m = aorta_vault_shares(out.t, out.n, (uint8_t *)shares, sizeof shares - 1);
        shares[m] = 0;
        for (char *one = strtok_s(shares, "\n", &next); one && state == VA_OPEN; one = strtok_s(NULL, "\n", &next)) {
            drop(&out);
            drop(&ill);
            code = ask(k, VQ_LIST, one, NULL, 30000, &out, &ill);
            if ((state = told(k, code, &out, &ill)) == VA_OPEN && !add(k, &out, one, rows, n)) state = VA_SILENT;
        }
    }
    drop(&out);
    drop(&ill);
    return state;
}
static void look_at(int k) {
    wchar_t exe[MAX_PATH];
    uint32_t n = 0, state;
    if (!program(k, exe)) { if (k == BIT) lose_key(); set(k, VA_MISSING, NULL, 0); return; }
    BarKept *rows = calloc(MOST, sizeof *rows);
    if (!rows) return;
    busy(k, true);
    Said out, ill;
    if (k == SECRETS && !g_asked_server && program(BIT, exe)) {
        if (ask(BIT, VQ_STATE, "", NULL, 20000, &out, &ill) == 0) learn_server(&out);
        drop(&out);
        drop(&ill);
    }
    if (k == BIT && !g_has_key) state = VA_SILENT; else if (k == SECRETS && !saved(k_token)) state = VA_OUT; else state = list(k, rows, &n);
    if (k == BIT && state != VA_OPEN) {
        // No key, or one that isn't good any more.
        bool had = g_has_key;
        int code = ask(k, VQ_STATE, "", NULL, 20000, &out, &ill);
        state = told(k, code, &out, &ill);
        learn_server(&out);
        // Open, and still no list: then it isn't the key.
        if (state == VA_OPEN) state = had ? VA_SILENT : VA_LOCKED;
        if (state != VA_SILENT) { lose_key(); if (had) drop_kept(); }
        drop(&out);
        drop(&ill);
    }
    if (state != VA_OPEN) { SecureZeroMemory(rows, n * sizeof *rows); n = 0; }
    bool sorted = false;
    for (uint32_t i = 0; k != PROTON && i < n && !sorted; i++) sorted = rows[i].of[0] != 0;
    // Its tool is quick, and without the names of the projects the list would jump. Bitwarden's takes a second for anything.
    if (sorted && k == SECRETS) ask_shelves(k);
    BarKept *fit = n ? malloc(n * sizeof *fit) : NULL;
    if (fit) memcpy(fit, rows, n * sizeof *fit); else n = 0;
    SecureZeroMemory(rows, MOST * sizeof *rows);
    free(rows);
    set(k, state, fit, n);
    if (sorted && k == BIT) ask_shelves(k);
    if (state >= VA_LOCKED && state <= VA_OPEN) (void)InterlockedAnd(&g_fixing, ~(1 << k));
    busy(k, false);
}
// With the master password. True: Bitwarden is open, and there is a new key.
static bool unlock(const wchar_t *word) {
    Said out, ill;
    int code = ask(BIT, VQ_UNLOCK, "", word, 40000, &out, &ill);
    while (out.n && out.t[out.n - 1] <= ' ') out.n--;
    bool ok = code == 0 && out.n > 20 && out.n < KEY;
    if (ok) {
        lose_key();
        memcpy(g_key, out.t, out.n);
        g_has_key = CryptProtectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS);
        if (!g_has_key) lose_key();
    }
    drop(&out);
    drop(&ill);
    return ok && g_has_key;
}
// Lets Windows ask who is there. 1: the user, 0: somebody else or nobody, -1: Windows Hello isn't set up.
static int hello(void) {
    typedef __x_ABI_CWindows_CSecurity_CCredentials_CUI_CIUserConsentVerifierStatics Statics;
    typedef __FIAsyncOperation_1_Windows__CSecurity__CCredentials__CUI__CUserConsentVerifierAvailability ReadyOp;
    typedef __FIAsyncOperation_1_Windows__CSecurity__CCredentials__CUI__CUserConsentVerificationResult AskOp;
    static const wchar_t k_class[] = L"Windows.Security.Credentials.UI.UserConsentVerifier", k_why[] = L"Aorta wants to open Bitwarden";
    static const GUID k_statics = { 0xaf4f3f91, 0x564c, 0x4ddc, { 0xb8, 0xb5, 0x97, 0x34, 0x47, 0x62, 0x7c, 0x65 } };
    static const GUID k_interop = { 0x39e050c3, 0x4e74, 0x441a, { 0x8d, 0xc0, 0xb8, 0x11, 0x04, 0xdf, 0x94, 0x9c } };
    static const GUID k_op = { 0xfd596ffd, 0x2318, 0x558f, { 0x9d, 0xbe, 0xd2, 0x1d, 0xf4, 0x37, 0x64, 0xa5 } };
    if (bar_testing()) { // Never the real one: AORTA_HELLO says what the user did.
        wchar_t t[8] = L"";
        (void)GetEnvironmentVariableW(L"AORTA_HELLO", t, ARRAYSIZE(t));
        Sleep(600);
        return wcscmp(t, L"yes") == 0 ? 1 : wcscmp(t, L"no") == 0 ? 0 : -1;
    }
    HSTRING_HEADER h, h2;
    HSTRING class = NULL, why = NULL;
    Statics *all = NULL;
    IUserConsentVerifierInterop *with = NULL;
    ReadyOp *ready = NULL;
    AskOp *op = NULL;
    int got = -1;
    // In front of whichever of the two was clicked
    HWND at = GetForegroundWindow();
    if (!at || at != bar_safe_window()) at = bar_window();
    HRESULT in = RoInitialize(RO_INIT_MULTITHREADED);
    if (SUCCEEDED(WindowsCreateStringReference(k_class, ARRAYSIZE(k_class) - 1, &h, &class)) && SUCCEEDED(WindowsCreateStringReference(k_why, ARRAYSIZE(k_why) - 1, &h2, &why))
        && SUCCEEDED(RoGetActivationFactory(class, &k_statics, (void **)&all)) && SUCCEEDED(RoGetActivationFactory(class, &k_interop, (void **)&with))
        && SUCCEEDED(all->lpVtbl->CheckAvailabilityAsync(all, &ready)) && bar_waited(ready, 5000, true) == Completed) {
        __x_ABI_CWindows_CSecurity_CCredentials_CUI_CUserConsentVerifierAvailability can = UserConsentVerifierAvailability_DeviceNotPresent;
        if (SUCCEEDED(ready->lpVtbl->GetResults(ready, &can)) && can == UserConsentVerifierAvailability_Available) {
            __x_ABI_CWindows_CSecurity_CCredentials_CUI_CUserConsentVerificationResult is = UserConsentVerificationResult_Canceled;
            got = 0;
            bar_hold(true);
            if (SUCCEEDED(with->lpVtbl->RequestVerificationForWindowAsync(with, at, why, &k_op, (void **)&op)) && bar_waited(op, 90000, true) == Completed && SUCCEEDED(op->lpVtbl->GetResults(op, &is))) got = is == UserConsentVerificationResult_Verified;
            Sleep(150); // Its window is on its way out, and we come to the front again.
            bar_hold(false);
        }
    }
    bar_drop(op); bar_drop(ready); bar_drop(with); bar_drop(all);
    if (SUCCEEDED(in)) RoUninitialize();
    return got;
}
// With the saved key. False: it stays locked.
static bool open_kept(int how) {
    if (g_kept_how != how || how == HOW_WORD) return false;
    if (how == HOW_HELLO) {
        say(SAY_HELLO);
        int is = hello();
        say(is < 0 ? SAY_NO_HELLO : SAY_NOTHING);
        if (is != 1) return false;
    }
    if (kept_key(how)) return true;
    drop_kept();
    return false;
}
static void take(uint32_t site, const char *key, uint32_t what, const wchar_t *word) {
    static const uint32_t k_ask[] = { VQ_USER, VQ_PASS, VQ_CODE }, k_say[] = { SAY_USER, SAY_PASS, SAY_CODE };
    BarKept one = { 0 };
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; site < N && i < g_n[site]; i++) if (strcmp(g_all[site][i].key, key) == 0) one = g_all[site][i];
    ReleaseSRWLockShared(&g_mu);
    if (!one.key[0] || what >= ARRAYSIZE(k_ask)) return;
    say(SAY_COPYING);
    // Its owner wants to be asked each time.
    if (one.again && (what > 0 || one.kind != KIND_LOGIN)) {
        if (!(word[0] && unlock(word))) { say(SAY_WRONG); return; }
        // The new key has taken the place of the one that was saved.
        (void)keep_key((g_want / WANT_HOW) & 3);
    }
    Said out, ill;
    int code = 0;
    if (one.kind != KIND_LOGIN) {
        Said all;
        code = ask((int)one.site, VQ_ALL, one.key, NULL, 30000, &all, &ill);
        out = (Said){ code == 0 && all.n ? calloc(1, all.n) : NULL, 0, all.n };
        if (out.t) out.n = aorta_vault_part(one.kind, what, all.t, all.n, out.t, out.room);
        drop(&all);
    } else for (int turn = 0; turn < 2; turn++) {
        code = ask((int)one.site, turn ? VQ_MAIL : k_ask[what], one.key, NULL, 30000, &out, &ill);
        // The end of the line isn't part of it.
        if (out.n && out.t[out.n - 1] == '\n') out.n--;
        if (out.n && out.t[out.n - 1] == '\r') out.n--;
        // Many logins of Proton Pass have an address instead of a user name.
        if (turn || what || one.site != PROTON || (code == 0 && out.n)) break;
        drop(&out);
        drop(&ill);
    }
    bool ok = code == 0 && out.n > 0;
    if (ok) bar_copy_secret(out.t, out.n);
    drop(&out);
    drop(&ill);
    // Nothing there is one thing, a tool that has been signed out meanwhile another.
    say(ok ? k_say[what] : code == 0 || what == 2 ? SAY_NONE : SAY_FAILED);
    if (code != 0 && what != 2) look_at((int)one.site);
    SecureZeroMemory(&one, sizeof one);
}

// ---- The thread ----

static bool pc_locked(void) {
    WTSINFOEXW *i = NULL;
    DWORD n = 0;
    bool yes = false;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, (LPWSTR *)&i, &n) && i) {
        yes = i->Level == 1 && i->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
        WTSFreeMemory(i);
    }
    return yes;
}
static bool open_any(void) { return state_of(BIT) == VA_OPEN || state_of(PROTON) == VA_OPEN || state_of(SECRETS) == VA_OPEN; }
static void shut(bool asked) {
    bool proton = state_of(PROTON) == VA_OPEN;
    lose_key();
    if (state_of(BIT) == VA_OPEN) set(BIT, VA_LOCKED, NULL, 0);
    // Proton Pass only has a lock if its owner has made one. Without that it is asked anew when the panel opens.
    if (proton) set(PROTON, VA_NEW, NULL, 0);
    if (state_of(SECRETS) == VA_OPEN) set(SECRETS, VA_NEW, NULL, 0);
    if (asked && g_kept_how == HOW_FREE) drop_kept();
    if (asked) bar_secret_gone();
}
static DWORD WINAPI look(void *arg) {
    static const DWORD k_minutes[] = { 5, 15, 60, 0 };
    LONG opened = 0;
    ULONGLONG listed[N] = { 0 }, synced = 0;
    (void)arg;
    if (saved(k_key)) {
        char t[KEY + 1];
        size_t n = load(k_key, t, sizeof t);
        g_kept_how = n && (t[0] == '0' + HOW_HELLO || t[0] == '0' + HOW_FREE) ? t[0] - '0' : 0;
        SecureZeroMemory(t, sizeof t);
        if (!g_kept_how) forget(k_key);
    }
    note_saved();
    for (int k = 0; k < N; k++) if (known(k) || (k == SECRETS && saved(k_token))) { AcquireSRWLockExclusive(&g_mu); g_now.there |= 1u << k; news(); ReleaseSRWLockExclusive(&g_mu); }
    bar_changed();
    for (;;) {
        HANDLE any[2] = { g_bell, g_wake };
        DWORD got = WaitForMultipleObjects(g_bell ? 2 : 1, g_bell ? any : any + 1, FALSE, open_any() ? LOOK_MS : INFINITE);
        LONG want = g_want, on = g_opened, again = InterlockedExchange(&g_again, 0), asks = InterlockedExchange(&g_ask, 0);
        if (want & WANT_PANEL) (void)InterlockedExchange(&g_used, (LONG)GetTickCount());
        int how = want & 1 ? (want / WANT_HOW) & 3 : HOW_WORD;
        DWORD most = k_minutes[(want / WANT_TIME) & 3] * 60000;
        bool asked = InterlockedExchange(&g_shut, 0) != 0;
        if (asked || (open_any() && (!(want & WANT_ALL) || (how != HOW_FREE && ((most && GetTickCount() - (DWORD)g_used > most) || pc_locked()))))) { shut(asked); opened = on; continue; }
        if (got == WAIT_OBJECT_0 && g_bell) again |= g_fixing;
        if (g_kept_how && g_kept_how != how && !g_has_key) drop_kept();
        if (g_has_key && g_kept_how != how) { if (how == HOW_WORD) drop_kept(); else (void)keep_key(how); }
        wchar_t word[WORD_MOST];
        AcquireSRWLockExclusive(&g_mu);
        memcpy(word, g_word, sizeof word);
        SecureZeroMemory(g_word, sizeof g_word);
        bool open = g_unlock;
        char key[sizeof g_take_key];
        uint32_t site = g_take_site, what = g_take_what;
        memcpy(key, g_take_key, sizeof key);
        g_unlock = false;
        g_take_key[0] = 0;
        ReleaseSRWLockExclusive(&g_mu);
        if (open) {
            bool typed = word[0] != 0;
            say(SAY_NOTHING);
            busy(BIT, true);
            if (typed ? unlock(word) : open_kept(how)) { if (typed) (void)keep_key(how); look_at(BIT); listed[BIT] = GetTickCount64(); synced = 0; } else if (typed) say(SAY_WRONG);
            busy(BIT, false);
        } else if (key[0]) take(site, key, what, word);
        SecureZeroMemory(word, sizeof word);
        for (int k = 0; k < N; k++) {
            if (!(want & 1 << k)) { if (state_of(k) != VA_NEW) { if (k == BIT) lose_key(); set(k, VA_NEW, NULL, 0); } continue; }
            bool old = state_of(k) != VA_OPEN || GetTickCount64() - listed[k] > FRESH_MS, late = false;
            // What was saved opens it as soon as somebody wants to see it. Windows Hello only asks for the panel, not in the settings.
            if (k == BIT && !g_has_key && on != opened && (how == HOW_FREE ? want & (WANT_PANEL | WANT_SAFE) : how == HOW_HELLO && asks) && open_kept(how)) old = late = true;
            // Secrets Manager has no lock, so it has Bitwarden's.
            if (k == SECRETS && want & 1 && state_of(BIT) == VA_LOCKED) { if (state_of(k) != VA_LOCKED) set(k, VA_LOCKED, NULL, 0); continue; }
            if (k == SECRETS && state_of(k) == VA_LOCKED) late = true;
            if (late || again & 1 << k || (on != opened && old && want & (WANT_PANEL | WANT_SAFE))) { look_at(k); listed[k] = GetTickCount64(); }
            // The tool has its own copy of the vault. It is shown at once, and then again as it is by now.
            if (k == BIT && state_of(k) == VA_OPEN && (again & 1 || synced == 0 || GetTickCount64() - synced > FRESH_MS * 3)) {
                Said out, ill;
                busy(k, true);
                int code = ask(k, VQ_SYNC, "", NULL, 30000, &out, &ill);
                drop(&out);
                drop(&ill);
                synced = GetTickCount64();
                if (code == 0) look_at(k);
                busy(k, false);
            }
        }
        opened = on;
    }
}

// ---- For the Blood side ----

static void bell_name(wchar_t out[40]) { (void)swprintf_s(out, 40, L"Local\\Aorta.Vault.%lu", GetCurrentProcessId()); }
static DWORD WINAPI fix(void *arg) {
    static const wchar_t *const k_title[N] = { L"Bitwarden", L"Proton Pass", L"Bitwarden Secrets" };
    int k = (int)((uintptr_t)arg & 15);
    uint32_t state = (uint32_t)((uintptr_t)arg >> 4);
    wchar_t exe[MAX_PATH] = L"", bell[40], wide[2300];
    char path[MAX_PATH * 3], name[80];
    uint8_t script[2300];
    bell_name(bell);
    size_t n = (program(k, exe) || state == VA_MISSING) && WideCharToMultiByte(CP_UTF8, 0, exe, -1, path, sizeof path, NULL, NULL) && WideCharToMultiByte(CP_UTF8, 0, bell, -1, name, sizeof name, NULL, NULL)
        ? aorta_vault_fix_line((uint32_t)k, state, (const uint8_t *)path, strlen(path), (const uint8_t *)name, strlen(name), script, sizeof script) : 0;
    int m = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)script, (int)n, wide, ARRAYSIZE(wide) - 1) : 0;
    if (m <= 0) { (void)MessageBeep(MB_ICONWARNING); return 0; }
    wide[m] = 0;
    (void)InterlockedOr(&g_fixing, 1 << k);
    if (!bar_noted("terminal", script, n)) bar_terminal(k_title[k], wide);
    return 0;
}
// Opens a terminal in which the tool is installed, or its owner signs in.
void bar_vault_fix(uint32_t k, uint32_t state) {
    if (k >= N) return;
    (void)AllowSetForegroundWindow(ASFW_ANY);
    (void)bar_spawn(fix, (void *)(uintptr_t)(k | state << 4), 512);
}
void bar_vault_want(uint32_t what) {
    LONG was = InterlockedExchange(&g_want, (LONG)what);
    uint32_t new = what & ~(uint32_t)was;
    if (new & WANT_SAFE) (void)InterlockedExchange(&g_used, (LONG)GetTickCount());
    if (new & (WANT_HELLO | WANT_SAFE)) (void)InterlockedExchange(&g_ask, 1);
    if (new & (WANT_PANEL | WANT_HELLO | WANT_SAFE)) (void)InterlockedIncrement(&g_opened);
    if (g_wake) { if ((uint32_t)was != what) (void)SetEvent(g_wake); return; }
    if (!(what & WANT_ALL)) return;
    wchar_t name[40];
    bell_name(name);
    g_bell = CreateEventW(NULL, FALSE, FALSE, name);
    g_wake = CreateEventW(NULL, FALSE, TRUE, NULL);
    if (g_wake) (void)bar_spawn(look, NULL, 512);
}
static void word_in(const uint8_t *word, size_t n) {
    SecureZeroMemory(g_word, sizeof g_word);
    int m = n && n < WORD_MOST ? MultiByteToWideChar(CP_UTF8, 0, (const char *)word, (int)n, g_word, WORD_MOST - 1) : 0;
    g_word[m > 0 ? m : 0] = 0;
}
void bar_vault_unlock(const uint8_t *word, size_t n) {
    AcquireSRWLockExclusive(&g_mu);
    word_in(word, n);
    g_unlock = true;
    ReleaseSRWLockExclusive(&g_mu);
    (void)InterlockedExchange(&g_used, (LONG)GetTickCount());
    if (g_wake) (void)SetEvent(g_wake);
}
// Keeps the token for Secrets Manager, or forgets it.
void bar_vault_token(const uint8_t *text, size_t n) {
    if (n >= WORD_MOST) return;
    if (n == 0) forget(k_token); else (void)save(k_token, text, n);
    note_saved();
    (void)InterlockedOr(&g_again, 1 << SECRETS);
    if (g_wake) (void)SetEvent(g_wake);
}
// Copies the user name (0), the password (1) or the one-time code (2) of a login. `word`: the master password, for one that wants it.
void bar_vault_take(uint32_t site, uint32_t what, const uint8_t *key, size_t key_n, const uint8_t *word, size_t n) {
    if (key_n >= sizeof g_take_key) return;
    AcquireSRWLockExclusive(&g_mu);
    word_in(word, n);
    memcpy(g_take_key, key, key_n);
    g_take_key[key_n] = 0;
    g_take_site = site;
    g_take_what = what;
    ReleaseSRWLockExclusive(&g_mu);
    (void)InterlockedExchange(&g_used, (LONG)GetTickCount());
    if (g_wake) (void)SetEvent(g_wake);
}
void bar_vault_used(void) { (void)InterlockedExchange(&g_used, (LONG)GetTickCount()); }
void bar_vault_again(void) {
    (void)InterlockedExchange(&g_again, (1 << N) - 1);
    if (g_wake) (void)SetEvent(g_wake);
}
void bar_vault_lock(void) {
    (void)InterlockedExchange(&g_shut, 1);
    if (g_wake) (void)SetEvent(g_wake);
}
// Our secret has left the clipboard.
void bar_vault_gone(void) {
    AcquireSRWLockExclusive(&g_mu);
    bool ours = g_now.say >= SAY_USER && g_now.say <= SAY_CODE;
    if (ours) { g_now.say = SAY_NOTHING; news(); }
    ReleaseSRWLockExclusive(&g_mu);
    if (ours) bar_changed();
}
uint32_t bar_vault_rev(void) { return *(const volatile uint32_t *)&g_now.rev; }
void bar_vault_read(BarVault *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_now;
    ReleaseSRWLockShared(&g_mu);
}
// The logins, all of one manager and then of the other. 0: that was the last.
uint32_t bar_vault_at(uint64_t i, BarKept *out) {
    bool ok = false;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t k = 0; k < N && !ok; k++) {
        if (i < g_n[k]) { *out = g_all[k][i]; ok = true; } else i -= g_n[k];
    }
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
// What they are sorted into, in the same way.
uint32_t bar_vault_shelf_at(uint64_t i, BarShelf *out) {
    bool ok = false;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t k = 0; k < N && !ok; k++) {
        if (i < g_shelf_n[k]) { *out = g_shelf[k][i]; ok = true; } else i -= g_shelf_n[k];
    }
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
