// What starts with Windows, the services and who is signed in, for the task manager. Read by the thread in man_win.c; what the
// user asks for is done on a thread of its own, as a service may take its time.
#include "man_win.h"
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <winsvc.h>
#include <wtsapi32.h>
#include <appmodel.h>
#include <stdio.h>

enum { SERVICES = 1024, STARTS = 128, SESSIONS = 32 };
static SRWLOCK g_mu = SRWLOCK_INIT;
static ManService *g_services;
static ManStart g_starts[STARTS];
static wchar_t g_start_key[STARTS][300];          // Its value, file or place in the registry
static ManSession g_sessions[SESSIONS];
static uint32_t g_service_n, g_start_n, g_session_n;

static void utf8(const wchar_t *t, char *out, int cap) { if (!WideCharToMultiByte(CP_UTF8, 0, t, -1, out, cap, NULL, NULL)) { wchar_t less[400]; (void)wcsncpy_s(less, 400, t, (size_t)cap / 3); (void)WideCharToMultiByte(CP_UTF8, 0, less, -1, out, cap, NULL, NULL); } }

// ---- Services ----

void man_services(void) {
    static uint8_t *raw;
    static DWORD cap;
    static struct { char name[80], group[40]; uint32_t start; } known[SERVICES]; // Asked once
    static uint32_t known_n;
    DWORD need = 0, n = 0, again = 0;
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (!m) return;
    while (!EnumServicesStatusExW(m, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, raw, cap, &need, &n, &again, NULL)) {
        if (GetLastError() != ERROR_MORE_DATA) { (void)CloseServiceHandle(m); return; }
        free(raw);
        again = 0;
        cap += need + 8192;
        raw = malloc(cap);
        if (!raw) { cap = 0; (void)CloseServiceHandle(m); return; }
    }
    ManService *all = calloc(SERVICES, sizeof *all);
    const ENUM_SERVICE_STATUS_PROCESSW *s = (const ENUM_SERVICE_STATUS_PROCESSW *)(const void *)raw;
    if (n > SERVICES) n = SERVICES;
    for (DWORD i = 0; all && i < n; i++) {
        ManService *o = &all[i];
        o->pid = s[i].ServiceStatusProcess.dwProcessId;
        o->state = s[i].ServiceStatusProcess.dwCurrentState;
        o->more = s[i].ServiceStatusProcess.dwControlsAccepted;
        utf8(s[i].lpServiceName, o->name, sizeof o->name);
        utf8(s[i].lpDisplayName, o->shown, sizeof o->shown);
        uint32_t k = i < known_n && strcmp(known[i].name, o->name) == 0 ? i : 0;
        while (k < known_n && strcmp(known[k].name, o->name) != 0) k++;
        if (k == known_n && known_n < SERVICES) {
            union { QUERY_SERVICE_CONFIGW c; uint8_t b[8192]; } u;
            DWORD got;
            SC_HANDLE h = OpenServiceW(m, s[i].lpServiceName, SERVICE_QUERY_CONFIG);
            memcpy(known[k].name, o->name, sizeof o->name);
            if (h && QueryServiceConfigW(h, &u.c, sizeof u, &got)) {
                known[k].start = u.c.dwStartType;
                const wchar_t *g = StrStrIW(u.c.lpBinaryPathName, L"svchost.exe"); // The group it shares a process with
                if (g && (g = wcsstr(g, L"-k ")) != NULL) { wchar_t t[40]; (void)wcsncpy_s(t, 40, g + 3, _TRUNCATE); wchar_t *e = wcschr(t, L' '); if (e) *e = 0; utf8(t, known[k].group, sizeof known[k].group); }
            }
            if (h) (void)CloseServiceHandle(h);
            known_n++;
        }
        if (k < known_n) { memcpy(o->group, known[k].group, sizeof o->group); o->start = known[k].start; }
    }
    (void)CloseServiceHandle(m);
    if (!all) return;
    AcquireSRWLockExclusive(&g_mu);
    ManService *old = g_services;
    g_services = all;
    g_service_n = n;
    ReleaseSRWLockExclusive(&g_mu);
    free(old);
}
uint64_t bar_man_services(ManService *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    uint32_t n = g_service_n < cap ? g_service_n : (uint32_t)cap;
    if (n) memcpy(out, g_services, n * sizeof *out);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
void bar_man_want(uint32_t page, uint32_t every, uint32_t again);
void bar_man_again(void);
typedef struct Order { uint32_t what; wchar_t name[600]; } Order;
static bool wait_for(SC_HANDLE s, DWORD state) {
    SERVICE_STATUS_PROCESS p;
    DWORD got;
    for (int i = 0; i < 300 && QueryServiceStatusEx(s, SC_STATUS_PROCESS_INFO, (BYTE *)&p, sizeof p, &got); i++) { if (p.dwCurrentState == state) return true; Sleep(100); }
    return false;
}
// what: 1 start, 2 stop, 3 restart
static DWORD WINAPI service(void *arg) {
    Order *o = arg;
    wchar_t say[260];
    DWORD e = 0;
    SERVICE_STATUS st;
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), s = m ? OpenServiceW(m, o->name, SERVICE_QUERY_STATUS | (o->what != 2 ? SERVICE_START : 0) | (o->what != 1 ? SERVICE_STOP : 0)) : NULL;
    if (!s) e = GetLastError();
    if (!e && o->what != 1) { if (!ControlService(s, SERVICE_CONTROL_STOP, &st) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE) e = GetLastError(); else if (!wait_for(s, SERVICE_STOPPED)) e = ERROR_TIMEOUT; }
    if (!e && o->what != 2) { if (!StartServiceW(s, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) e = GetLastError(); else if (!wait_for(s, SERVICE_RUNNING)) e = ERROR_TIMEOUT; }
    if (s) (void)CloseServiceHandle(s);
    if (m) (void)CloseServiceHandle(m);
    if (e == ERROR_ACCESS_DENIED) (void)swprintf_s(say, 260, L"Only an administrator can do that with %.80s", o->name);
    else if (e == ERROR_DEPENDENT_SERVICES_RUNNING) (void)swprintf_s(say, 260, L"Other services still need %.80s", o->name);
    else if (e) (void)swprintf_s(say, 260, L"That didn't work with %.80s (error %lu)", o->name, e);
    else (void)swprintf_s(say, 260, L"%.80s is %s", o->name, o->what == 2 ? L"stopped" : L"running");
    man_say(e, say);
    bar_man_again();
    free(o);
    return 0;
}
static void order(LPTHREAD_START_ROUTINE how, uint32_t what, const uint8_t *text, size_t len) {
    Order *o = calloc(1, sizeof *o);
    if (!o) return;
    o->what = what;
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, o->name, 599) : 0;
    HANDLE t = n > 0 ? CreateThread(NULL, 0, how, o, 0, NULL) : NULL;
    if (t) (void)CloseHandle(t); else free(o);
}
void bar_man_service(uint32_t what, const uint8_t *name, size_t len) { if (!bar_noted(what == 1 ? "service start" : what == 2 ? "service stop" : "service restart", name, len)) order(service, what, name, len); }

// ---- What starts with Windows ----

static const wchar_t k_run[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", k_run32[] = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t *approved(uint32_t from) { return from == 2 ? L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32" : from >= 3 ? L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder" : L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"; }
static HKEY root(uint32_t from) { return from == 0 || from == 3 ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE; }
// The program a command line starts, which may have spaces in its path without quotes around it.
static void program(const wchar_t *line, wchar_t out[MAX_PATH]) {
    wchar_t t[1024];
    out[0] = 0;
    if (!ExpandEnvironmentStringsW(line, t, 1024)) return;
    wchar_t *a = t;
    while (*a == L' ') a++;
    if (*a == L'"') { wchar_t *e = wcschr(++a, L'"'); if (e) *e = 0; (void)wcsncpy_s(out, MAX_PATH, a, _TRUNCATE); return; }
    for (wchar_t *e = a;; e++) {
        if (*e != L' ' && *e) continue;
        wchar_t was = *e;
        *e = 0;
        DWORD at = GetFileAttributesW(a);
        if (at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY)) { (void)wcsncpy_s(out, MAX_PATH, a, _TRUNCATE); return; }
        if (!was) break;
        *e = was;
    }
    wchar_t *e = wcschr(a, L' ');
    if (e) *e = 0;
    if (!SearchPathW(NULL, a, L".exe", MAX_PATH, out, NULL)) (void)wcsncpy_s(out, MAX_PATH, a, _TRUNCATE);
}
static void target(const wchar_t *link, wchar_t out[MAX_PATH]) {
    static const GUID k_link = { 0x00021401, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } }, k_link_w = { 0x000214F9, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } }, k_file = { 0x0000010b, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
    IShellLinkW *l = NULL;
    IPersistFile *f = NULL;
    out[0] = 0;
    if (FAILED(CoCreateInstance(&k_link, NULL, CLSCTX_INPROC_SERVER, &k_link_w, (void **)&l))) return;
    if (SUCCEEDED(IShellLinkW_QueryInterface(l, &k_file, (void **)&f))) { if (SUCCEEDED(IPersistFile_Load(f, link, STGM_READ))) (void)IShellLinkW_GetPath(l, out, MAX_PATH, NULL, 0); (void)IPersistFile_Release(f); }
    (void)IShellLinkW_Release(l);
}
static ManStart g_new[STARTS];
static wchar_t g_new_key[STARTS][300];
static uint32_t g_new_n;
static void add(uint32_t from, const wchar_t *key, const wchar_t *name, const wchar_t *path, bool on) {
    if (g_new_n == STARTS) return;
    ManStart *o = &g_new[g_new_n];
    memset(o, 0, sizeof *o);
    (void)wcsncpy_s(g_new_key[g_new_n], 300, key, _TRUNCATE);
    o->id = ++g_new_n;
    o->from = from;
    o->on = on;
    int at = path[0] ? man_file(path) : -1;
    o->file = (uint32_t)(at + 1);
    (void)strncpy_s(o->name, sizeof o->name, man_file_what(at), _TRUNCATE);
    (void)strncpy_s(o->maker, sizeof o->maker, man_file_maker(at), _TRUNCATE);
    if (!o->name[0] || (name[0] && from == 5)) utf8(name, o->name, sizeof o->name);
    utf8(path, o->path, sizeof o->path);
}
static bool is_on(uint32_t from, const wchar_t *key) {
    uint8_t b[64];
    DWORD n = sizeof b;
    return RegGetValueW(root(from), approved(from), key, RRF_RT_REG_BINARY, NULL, b, &n) != ERROR_SUCCESS || n == 0 || !(b[0] & 1);
}
static void run_key(uint32_t from) {
    HKEY k;
    if (RegOpenKeyExW(root(from), from == 2 ? k_run32 : k_run, 0, KEY_READ | KEY_WOW64_64KEY, &k)) return;
    for (DWORD i = 0;; i++) {
        wchar_t name[300], path[MAX_PATH];
        static wchar_t line[4096];
        DWORD n = 300, len = sizeof line - 2, type;
        LONG e = RegEnumValueW(k, i, name, &n, NULL, &type, (BYTE *)line, &len);
        if (e == ERROR_MORE_DATA) continue;
        if (e) break;
        if ((type != REG_SZ && type != REG_EXPAND_SZ) || !name[0]) continue;
        line[len / 2] = 0;
        program(line, path);
        add(from, name, name, path, is_on(from, name));
    }
    (void)RegCloseKey(k);
}
static void folder(uint32_t from) {
    static const GUID k_mine = { 0xB97D20BB, 0xF46A, 0x4C97, { 0xBA, 0x10, 0x5E, 0x36, 0x08, 0x43, 0x08, 0x54 } }, k_all = { 0x82A5EA35, 0xD9CD, 0x47C5, { 0x96, 0x29, 0xE1, 0x5D, 0x2F, 0x71, 0x4E, 0x6E } };
    wchar_t *dir = NULL, path[MAX_PATH], to[MAX_PATH];
    WIN32_FIND_DATAW f;
    if (FAILED(SHGetKnownFolderPath(from == 3 ? &k_mine : &k_all, 0, NULL, &dir))) return;
    (void)swprintf_s(path, MAX_PATH, L"%s\\*", dir);
    HANDLE h = FindFirstFileW(path, &f);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY || _wcsicmp(f.cFileName, L"desktop.ini") == 0) continue;
            wchar_t name[MAX_PATH];
            (void)swprintf_s(path, MAX_PATH, L"%s\\%s", dir, f.cFileName);
            wcscpy_s(name, MAX_PATH, f.cFileName);
            wchar_t *dot = wcsrchr(name, L'.');
            bool link = dot && _wcsicmp(dot, L".lnk") == 0;
            if (link) target(path, to); else (void)wcscpy_s(to, MAX_PATH, path);
            if (dot) *dot = 0;
            add(from, f.cFileName, name, to, is_on(from, f.cFileName));
        } while (FindNextFileW(h, &f));
        (void)FindClose(h);
    }
    CoTaskMemFree(dir);
}
static const wchar_t k_store[] = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData";
// The name of a Store app: as it is, or where in its package it is written.
static void called(const wchar_t *full, const wchar_t *from, wchar_t name[128]) {
    wchar_t at[900], own[128];
    if (from[0] == L'@') { if (FAILED(SHLoadIndirectString(from, name, 128, NULL))) name[0] = 0; return; }
    if (_wcsnicmp(from, L"ms-resource:", 12) != 0) { (void)wcsncpy_s(name, 128, from, _TRUNCATE); return; }
    (void)wcsncpy_s(own, 128, full, _TRUNCATE);
    wchar_t *u = wcschr(own, L'_');
    if (u) *u = 0;
    const wchar_t *key = from + 12;
    for (int k = 0; k < 3; k++) {
        if (wcsncmp(key, L"//", 2) == 0) (void)swprintf_s(at, 900, L"@{%s?%s}", full, from);
        else { while (*key == L'/') key++; (void)swprintf_s(at, 900, k == 0 ? L"@{%s?ms-resource://%s/resources/%s}" : k == 1 ? L"@{%s?ms-resource://%s/%s}" : L"@{%s?ms-resource:///%.0s%s}", full, own, key); }
        if (SUCCEEDED(SHLoadIndirectString(at, name, 128, NULL)) && name[0] && _wcsnicmp(name, L"ms-resource", 11) != 0) return;
    }
    name[0] = 0;
}
static void store(void) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, k_store, 0, KEY_READ, &k)) return;
    for (DWORD i = 0;; i++) {
        wchar_t fam[256];
        DWORD n = 256;
        HKEY f;
        if (RegEnumKeyExW(k, i, fam, &n, NULL, NULL, NULL, NULL)) break;
        if (RegOpenKeyExW(k, fam, 0, KEY_READ, &f)) continue;
        for (DWORD j = 0;; j++) {
            wchar_t task[128], key[300], full[256] = L"", name[128] = L"", place[400];
            DWORD t = 128, state, four = 4;
            if (RegEnumKeyExW(f, j, task, &t, NULL, NULL, NULL, NULL)) break;
            if (RegGetValueW(f, task, L"State", RRF_RT_REG_DWORD, NULL, &state, &four) || state > 4) continue;
            (void)swprintf_s(key, 300, L"%s\\%s", fam, task);
            UINT32 count = 1, len = 256;          // What it is called
            PWSTR one = NULL;
            LONG e = GetPackagesByPackageFamily(fam, &count, &one, &len, full);
            if (e == ERROR_SUCCESS && count == 0) continue; // Uninstalled; Windows keeps its choice.
            if (full[0]) {
                (void)swprintf_s(place, 400, L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages\\%s", full);
                DWORD size = sizeof name;
                wchar_t from[600];
                size = sizeof from;
                if (!RegGetValueW(HKEY_CURRENT_USER, place, L"DisplayName", RRF_RT_REG_SZ, NULL, from, &size)) called(full, from, name);
            }
            if (!name[0]) { const wchar_t *dot = wcschr(fam, L'.'); (void)wcsncpy_s(name, 128, dot ? dot + 1 : fam, _TRUNCATE); wchar_t *u = wcschr(name, L'_'); if (u) *u = 0; }
            add(5, key, name, L"", state == 2 || state == 4);
        }
        (void)RegCloseKey(f);
    }
    (void)RegCloseKey(k);
}
void man_starts(void) {
    g_new_n = 0;
    run_key(0); run_key(1); run_key(2);
    folder(3); folder(4);
    store();
    AcquireSRWLockExclusive(&g_mu);
    memcpy(g_starts, g_new, sizeof g_starts);
    memcpy(g_start_key, g_new_key, sizeof g_start_key);
    g_start_n = g_new_n;
    ReleaseSRWLockExclusive(&g_mu);
}
uint32_t bar_man_start_at(uint64_t i, ManStart *out) { AcquireSRWLockShared(&g_mu); bool ok = i < g_start_n; if (ok) *out = g_starts[i]; ReleaseSRWLockShared(&g_mu); return ok; }
// Switches it on or off the way Windows does: the entry stays, a note beside it says whether it counts.
void bar_man_start_set(uint32_t id, uint32_t on) {
    wchar_t key[300], place[700];
    uint32_t from;
    char name[96];
    AcquireSRWLockShared(&g_mu);
    bool ok = id > 0 && id <= g_start_n;
    if (ok) { (void)wcscpy_s(key, 300, g_start_key[id - 1]); from = g_starts[id - 1].from; memcpy(name, g_starts[id - 1].name, sizeof name); }
    ReleaseSRWLockShared(&g_mu);
    if (!ok || bar_noted(on ? "startup on" : "startup off", (const uint8_t *)name, strlen(name))) return;
    LONG e;
    if (from == 5) {
        DWORD state = on ? 2 : 1;
        (void)swprintf_s(place, 700, L"%s\\%s", k_store, key);
        e = RegSetKeyValueW(HKEY_CURRENT_USER, place, L"State", REG_DWORD, &state, sizeof state);
    } else {
        uint8_t b[12] = { on ? 2 : 3 };
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        if (!on) memcpy(b + 4, &now, 8);
        e = RegSetKeyValueW(root(from), approved(from), key, REG_BINARY, b, sizeof b);
    }
    if (e) { wchar_t say[260]; (void)swprintf_s(say, 260, e == ERROR_ACCESS_DENIED ? L"This one starts for everybody on this PC, so only an administrator can change it" : L"That didn't work (error %ld)", e); man_say((uint32_t)e, say); }
    bar_man_again();
}

// ---- Who is signed in ----

void man_sessions(void) {
    WTS_SESSION_INFOW *all = NULL;
    ManSession s[SESSIONS];
    DWORD n = 0;
    uint32_t k = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &all, &n)) return;
    for (DWORD i = 0; i < n && k < SESSIONS; i++) {
        wchar_t *name = NULL;
        DWORD len;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, all[i].SessionId, WTSUserName, &name, &len) && name && name[0]) {
            memset(&s[k], 0, sizeof s[k]);
            s[k].id = all[i].SessionId;
            s[k].state = (uint32_t)all[i].State;
            utf8(name, s[k].name, sizeof s[k].name);
            utf8(all[i].pWinStationName, s[k].station, sizeof s[k].station);
            k++;
        }
        if (name) WTSFreeMemory(name);
    }
    WTSFreeMemory(all);
    AcquireSRWLockExclusive(&g_mu);
    memcpy(g_sessions, s, k * sizeof *s);
    g_session_n = k;
    ReleaseSRWLockExclusive(&g_mu);
}
uint32_t bar_man_session_at(uint64_t i, ManSession *out) { AcquireSRWLockShared(&g_mu); bool ok = i < g_session_n; if (ok) *out = g_sessions[i]; ReleaseSRWLockShared(&g_mu); return ok; }
static DWORD WINAPI leave(void *arg) {
    Order *o = arg;
    DWORD id = wcstoul(o->name, NULL, 10);
    BOOL ok = o->what == 1 ? WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE, id, FALSE) : WTSLogoffSession(WTS_CURRENT_SERVER_HANDLE, id, FALSE);
    if (!ok) { DWORD e = GetLastError(); man_say(e, e == ERROR_ACCESS_DENIED ? L"Only an administrator can do that to another user" : L"That didn't work"); }
    free(o);
    return 0;
}
// what: 1 disconnect, 2 sign out
void bar_man_session(uint32_t what, uint32_t id) {
    char t[16];
    int n = sprintf_s(t, sizeof t, "%u", id);
    if (n > 0 && !bar_noted(what == 1 ? "disconnect" : "sign out", (const uint8_t *)t, (size_t)n)) order(leave, what, (const uint8_t *)t, (size_t)n);
}

// ---- New programs ----

static DWORD WINAPI start(void *arg) {
    Order *o = arg;
    wchar_t t[600], *file = t, *args = NULL;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (void)ExpandEnvironmentStringsW(o->name, t, 600);
    // As in the Run box: all of it, if there is such a thing, or else a program and what is meant for it.
    if (*file == L'"') { wchar_t *e = wcschr(++file, L'"'); if (e) { *e = 0; args = e + 1; } }
    else if (GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES && !wcsstr(file, L"://")) { wchar_t *e = wcschr(file, L' '); if (e) { *e = 0; args = e + 1; } }
    SHELLEXECUTEINFOW x = { .cbSize = sizeof x, .fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC, .lpVerb = o->what ? L"runas" : NULL, .lpFile = file, .lpParameters = args, .nShow = SW_SHOWNORMAL };
    if (!ShellExecuteExW(&x) && GetLastError() != ERROR_CANCELLED) { wchar_t say[260]; (void)swprintf_s(say, 260, L"Windows can't find or open %.180s", file); man_say(GetLastError(), say); }
    bar_man_again();
    free(o);
    return 0;
}
void bar_man_run(uint32_t admin, const uint8_t *text, size_t len) { if (!bar_noted(admin ? "run admin" : "run", text, len)) order(start, admin, text, len); }
// The task manager again, as administrator. False: the user said no.
uint32_t bar_man_admin(void) {
    wchar_t exe[MAX_PATH];
    if (bar_noted("admin", (const uint8_t *)"tasks", 5) || !GetModuleFileNameW(NULL, exe, MAX_PATH)) return 0;
    SHELLEXECUTEINFOW x = { .cbSize = sizeof x, .fMask = SEE_MASK_NOASYNC, .lpVerb = L"runas", .lpFile = exe, .lpParameters = L"--tasks --instead", .nShow = SW_SHOWNORMAL };
    return ShellExecuteExW(&x) != 0;
}
