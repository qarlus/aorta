// Password managers: Bitwarden's and Proton Pass' own command-line tools are started without a window, asked, and ended. What to
// say to them and what their answers mean is worked out in `keeper.blood`. Names and user names are kept in memory while a manager
// is open; a password or a code is fetched when it is copied, goes to the clipboard, and is wiped here at once. Nothing is saved.
#include "bar_win.h"
#include <wincrypt.h>
#include <wtsapi32.h>
#include <stdio.h>

enum { BIT, PROTON, N };                                                              // In keeper.blood
enum { VA_NEW, VA_MISSING, VA_OUT, VA_LOCKED, VA_OPEN, VA_SILENT };                   // In keeper.blood
enum { VQ_STATE, VQ_LIST, VQ_VAULTS, VQ_UNLOCK, VQ_SYNC, VQ_USER, VQ_PASS, VQ_CODE, VQ_MAIL }; // In keeper.blood
// What the panel says at its foot. In vault.blood.
enum { SAY_NOTHING, SAY_COPYING, SAY_USER, SAY_PASS, SAY_CODE, SAY_WRONG, SAY_NONE, SAY_FAILED };
enum { WANT_PANEL = 4, WANT_TIME = 8 };           // `g_want`: a bit for each manager, whether its panel is open, and when to lock
enum { MOST = 5000, BIGGEST = 64 * 1024 * 1024, WORD_MOST = 512, KEY = 256, FRESH_MS = 10 * 60000, LOOK_MS = 5000 };

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarVault g_now;                            // Like all here that isn't said otherwise, under g_mu
static BarKept *g_all[N];
static uint32_t g_n[N];
static wchar_t g_word[WORD_MOST];                      // The master password, from the panel to the tool
static char g_take_key[200];                      // What is to be copied, or nothing
static uint32_t g_take_site, g_take_what;
static bool g_unlock;
static uint8_t g_key[KEY];                        // Bitwarden's, for this session. Only the thread uses it, and it is encrypted in between
static bool g_has_key;
static volatile LONG g_want, g_opened, g_shut, g_again, g_fixing, g_used;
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
    static const wchar_t *const k_name[N] = { L"bw", L"pass-cli" };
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
    return under(L"LOCALAPPDATA", k == BIT ? L"Microsoft\\WinGet\\Links\\bw.exe" : L"Microsoft\\WinGet\\Links\\pass-cli.exe", out) && there(out);
}
// The tool is here, or at least the manager's own app.
static bool known(int k) {
    wchar_t p[MAX_PATH];
    if (program(k, p)) return true;
    if (testing(p)) return false;
    if (k == BIT) return (under(L"LOCALAPPDATA", L"Programs\\Bitwarden\\Bitwarden.exe", p) && there(p)) || (under(L"ProgramFiles", L"Bitwarden\\Bitwarden.exe", p) && there(p));
    return under(L"LOCALAPPDATA", L"ProtonPass", p) && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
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
    (void)swprintf_s(line, ARRAYSIZE(line), script ? L"cmd.exe /d /s /c \"\"%s\"%s %s\"" : L"\"%s\"%s %s", exe, fake ? k == BIT ? L" bw" : L" pass-cli" : L"", words);
    const wchar_t *extra[3] = { L"PROTON_PASS_DISABLE_TELEMETRY=1", L"PROTON_PASS_NO_UPDATE_CHECK=1" };
    int extras = k == PROTON ? 2 : 0;
    if (word) { (void)swprintf_s(secret, ARRAYSIZE(secret), L"AORTA_VAULT_WORD=%s", word); extra[extras++] = secret; }
    else if (k == BIT && g_has_key && CryptUnprotectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS)) {
        (void)swprintf_s(secret, ARRAYSIZE(secret), L"BW_SESSION=%hs", (char *)g_key);
        (void)CryptProtectMemory(g_key, KEY, CRYPTPROTECTMEMORY_SAME_PROCESS);
        extra[extras++] = secret;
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
    news();
    ReleaseSRWLockExclusive(&g_mu);
    if (old) { SecureZeroMemory(old, had * sizeof *old); free(old); }
    bar_changed();
}
static void lose_key(void) { SecureZeroMemory(g_key, sizeof g_key); g_has_key = false; }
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
// All logins of one that is open. Anything but VA_OPEN: it isn't, and why.
static uint32_t list(int k, BarKept *rows, uint32_t *n) {
    Said out, ill;
    uint32_t state = VA_OPEN;
    int code = ask(k, k == BIT ? VQ_LIST : VQ_VAULTS, "", NULL, 30000, &out, &ill);
    if (k == BIT) state = code == 0 && add(k, &out, "", rows, n) ? VA_OPEN : VA_SILENT;
    else if ((state = told(k, code, &out, &ill)) == VA_OPEN) {
        char shares[8192], *next = NULL;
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
    if (k == BIT && !g_has_key) state = VA_SILENT; else state = list(k, rows, &n);
    if (k == BIT && state != VA_OPEN) {
        // No key, or one that isn't good any more.
        Said out, ill;
        lose_key();
        int code = ask(k, VQ_STATE, "", NULL, 20000, &out, &ill);
        state = told(k, code, &out, &ill);
        drop(&out);
        drop(&ill);
    }
    if (state != VA_OPEN) { SecureZeroMemory(rows, n * sizeof *rows); n = 0; }
    BarKept *fit = n ? malloc(n * sizeof *fit) : NULL;
    if (fit) memcpy(fit, rows, n * sizeof *fit); else n = 0;
    SecureZeroMemory(rows, MOST * sizeof *rows);
    free(rows);
    set(k, state, fit, n);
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
static void take(uint32_t site, const char *key, uint32_t what, const wchar_t *word) {
    static const uint32_t k_ask[] = { VQ_USER, VQ_PASS, VQ_CODE }, k_say[] = { SAY_USER, SAY_PASS, SAY_CODE };
    BarKept one = { 0 };
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; site < N && i < g_n[site]; i++) if (strcmp(g_all[site][i].key, key) == 0) one = g_all[site][i];
    ReleaseSRWLockShared(&g_mu);
    if (!one.key[0] || what >= ARRAYSIZE(k_ask)) return;
    say(SAY_COPYING);
    // Its owner wants to be asked each time.
    if (one.again && what > 0 && !(word[0] && unlock(word))) { say(SAY_WRONG); return; }
    Said out, ill;
    int code = 0;
    for (int turn = 0; turn < 2; turn++) {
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
static bool open_any(void) { return state_of(BIT) == VA_OPEN || state_of(PROTON) == VA_OPEN; }
static void shut(bool asked) {
    bool proton = state_of(PROTON) == VA_OPEN;
    lose_key();
    if (state_of(BIT) == VA_OPEN) set(BIT, VA_LOCKED, NULL, 0);
    // Proton Pass only has a lock if its owner has made one. Without that it is asked anew when the panel opens.
    if (proton) set(PROTON, VA_NEW, NULL, 0);
    if (asked) bar_secret_gone();
}
static DWORD WINAPI look(void *arg) {
    static const DWORD k_minutes[] = { 5, 15, 60, 0 };
    LONG opened = 0;
    ULONGLONG listed[N] = { 0 }, synced = 0;
    (void)arg;
    for (int k = 0; k < N; k++) if (known(k)) { AcquireSRWLockExclusive(&g_mu); g_now.there |= 1u << k; news(); ReleaseSRWLockExclusive(&g_mu); }
    bar_changed();
    for (;;) {
        HANDLE any[2] = { g_bell, g_wake };
        DWORD got = WaitForMultipleObjects(g_bell ? 2 : 1, g_bell ? any : any + 1, FALSE, open_any() ? LOOK_MS : INFINITE);
        LONG want = g_want, on = g_opened, again = InterlockedExchange(&g_again, 0);
        if (want & WANT_PANEL) (void)InterlockedExchange(&g_used, (LONG)GetTickCount());
        DWORD most = k_minutes[(want / WANT_TIME) & 3] * 60000;
        bool asked = InterlockedExchange(&g_shut, 0) != 0;
        if (asked || (open_any() && (!(want & 3) || (most && GetTickCount() - (DWORD)g_used > most) || pc_locked()))) { shut(asked); opened = on; continue; }
        if (got == WAIT_OBJECT_0 && g_bell) again |= g_fixing;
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
            say(SAY_NOTHING);
            busy(BIT, true);
            if (unlock(word)) { look_at(BIT); listed[BIT] = GetTickCount64(); synced = 0; } else say(SAY_WRONG);
            busy(BIT, false);
        } else if (key[0]) take(site, key, what, word);
        SecureZeroMemory(word, sizeof word);
        for (int k = 0; k < N; k++) {
            if (!(want & 1 << k)) { if (state_of(k) != VA_NEW) { if (k == BIT) lose_key(); set(k, VA_NEW, NULL, 0); } continue; }
            bool old = state_of(k) != VA_OPEN || GetTickCount64() - listed[k] > FRESH_MS;
            if (again & 1 << k || (on != opened && old && want & WANT_PANEL)) { look_at(k); listed[k] = GetTickCount64(); }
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
    static const wchar_t *const k_title[N] = { L"Bitwarden", L"Proton Pass" };
    int k = (int)((uintptr_t)arg & 15);
    uint32_t state = (uint32_t)((uintptr_t)arg >> 4);
    wchar_t exe[MAX_PATH] = L"", bell[40], wide[1600];
    char path[MAX_PATH * 3], name[80];
    uint8_t script[1600];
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
    if (what & WANT_PANEL && !(was & WANT_PANEL)) (void)InterlockedIncrement(&g_opened);
    if (g_wake) { if ((uint32_t)was != what) (void)SetEvent(g_wake); return; }
    if (!(what & 3)) return;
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
