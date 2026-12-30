// Whether Discord has the microphone, which it does while the user is in a voice channel or a call, muted or not. Windows writes
// down who uses it, for its own settings page, and tells when that changes; nothing here ever listens to the microphone.
#include "bar_win.h"
#include <tlhelp32.h>
#include <stdio.h>

// Another channel closes the microphone for a moment. Nobody tells when a program that crashed has let go of it.
enum { GAP_MS = 20000, CHECK_MS = 10000, HERE_MS = 1000, ASKS = 8 };
static const wchar_t k_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\microphone\\NonPackaged";
static SRWLOCK g_mu = SRWLOCK_INIT;
static uint64_t g_since, g_open;                  // As a file time, or 0: the visit, and the microphone, which another channel opens anew
static wchar_t g_app[80];
static HANDLE g_news;

// Has the microphone been opened since Discord last said that the user has left? Then they are in voice again, whether or not
// Discord has said so by now. It may hold on to the microphone for a moment after they have left.
static bool anew(uint64_t open, uint64_t left) { return open > left; }
// The key is named after the path of the program, with # for \.
static bool is_discord(const wchar_t *key) {
    static const wchar_t *const k_names[] = { L"Discord.exe", L"DiscordCanary.exe", L"DiscordPTB.exe", L"discord_media.exe", L"Vesktop.exe" };
    const wchar_t *n = wcsrchr(key, L'#');
    for (size_t i = 0; n && i < ARRAYSIZE(k_names); i++) if (_wcsicmp(n + 1, k_names[i]) == 0) return true;
    return false;
}
static bool runs(const wchar_t *key) {
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    wchar_t path[1024];
    bool yes = false;
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return false;
    for (BOOL ok = Process32FirstW(all, &e); ok && !yes; ok = Process32NextW(all, &e)) {
        if (_wcsicmp(wcsrchr(key, L'#') + 1, e.szExeFile) != 0) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
        DWORD n = ARRAYSIZE(path);
        if (p && QueryFullProcessImageNameW(p, 0, path, &n)) {
            for (wchar_t *c = path; *c; c++) if (*c == L'\\') *c = L'#';
            yes = _wcsicmp(path, key) == 0;
        }
        if (p) (void)CloseHandle(p);
    }
    (void)CloseHandle(all);
    return yes;
}
// ...#AppData#Local#DiscordCanary#app-1.0#Discord.exe: the folder two up is what its id is made of.
static void app_of(const wchar_t *key, wchar_t out[80]) {
    wchar_t t[256];
    out[0] = 0;
    if (wcscpy_s(t, 256, key) != 0) return;
    for (int i = 0; i < 2; i++) { wchar_t *c = wcsrchr(t, L'#'); if (!c) return; *c = 0; }
    const wchar_t *f = wcsrchr(t, L'#');
    if (f && _wcsnicmp(f + 1, L"Discord", 7) == 0) (void)swprintf_s(out, 80, L"com.squirrel.%.30s.%.30s", f + 1, f + 1);
}
void bar_voice_app(const wchar_t *path, wchar_t out[80]) {
    wchar_t t[256];
    out[0] = 0;
    if (wcscpy_s(t, 256, path) != 0) return;
    for (wchar_t *c = t; *c; c++) if (*c == L'\\') *c = L'#';
    app_of(t, out);
}
static uint64_t since(HKEY all, wchar_t app[80]) {
    wchar_t name[256];
    uint64_t best = 0;
    for (DWORD i = 0, n = 256; ; i++, n = 256) {
        LSTATUS st = RegEnumKeyExW(all, i, name, &n, NULL, NULL, NULL, NULL);
        if (st == ERROR_MORE_DATA) continue;
        if (st != ERROR_SUCCESS) return best;
        if (!is_discord(name)) continue;
        uint64_t from = 0, to = 1;
        DWORD len = sizeof to;
        if (RegGetValueW(all, name, L"LastUsedTimeStop", RRF_RT_REG_QWORD, NULL, &to, &len) != ERROR_SUCCESS || to != 0) continue;
        len = sizeof from;
        if (RegGetValueW(all, name, L"LastUsedTimeStart", RRF_RT_REG_QWORD, NULL, &from, &len) == ERROR_SUCCESS && from > best && runs(name)) { best = from; app_of(name, app); }
    }
}

static DWORD WINAPI run(void *arg) {
    HKEY all = NULL;
    uint64_t start = 0, left = 0, asked = 0;
    uint32_t asks = 0;
    wchar_t app[80] = L"", key[80];
    (void)arg;
    // Without the key nobody has ever used the microphone.
    DWORD n = GetEnvironmentVariableW(L"AORTA_VOICE_KEY", key, 80); // For tests
    while (RegOpenKeyExW(HKEY_CURRENT_USER, n && n < 80 && bar_testing() ? key : k_key, 0, KEY_READ | KEY_NOTIFY, &all) != ERROR_SUCCESS) Sleep(60000);
    for (;;) {
        // Asked for before looking, so that nothing gets lost in between.
        (void)RegNotifyChangeKeyValue(all, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, g_news, TRUE);
        uint64_t is = bar_pref(P_VOICE) ? since(all, app) : 0, t = bar_now(), open = is, gone = 0;
        if (is && start && left && t - left < GAP_MS * 10000uLL) is = start;       // Still the same visit
        else if (is && start && !left) is = start;
        if (is) { start = is; left = 0; } else if (start && !left) left = t;
        AcquireSRWLockExclusive(&g_mu);
        bool other = (g_since != 0) != (is != 0) || (is && g_since != is) || g_open != open;
        g_since = is;
        g_open = open;
        (void)wcscpy_s(g_app, 80, app);
        ReleaseSRWLockExclusive(&g_mu);
        if (other) bar_changed();
        // It is asked soon and often at first, as it says who is there too.
        bool ask = open && bar_discord_inside(&gone, NULL) == 1 && anew(open, gone);
        if (open != asked) { if (!open) bar_discord_where(); asked = open; asks = 0; }
        if (ask) { bar_discord_where(); asks += asks < ASKS; }
        (void)WaitForSingleObject(g_news, !is ? INFINITE : ask && asks < ASKS ? HERE_MS : CHECK_MS);
        Sleep(HERE_MS / 10);                      // Several values change at once
    }
}
void bar_voice_start(void) {
    wchar_t t[16];
    // A test says how many minutes it has been, or doesn't want to know.
    DWORD n = GetEnvironmentVariableW(L"AORTA_VOICE", t, 16);
    if (n && n < 16 && wcscmp(t, L"real") != 0) { int m = _wtoi(t); if (m > 0) { g_since = bar_now() - (uint64_t)m * 600000000uLL; (void)wcscpy_s(g_app, 80, L"com.squirrel.Discord.Discord"); } return; }
    g_news = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_news) (void)bar_spawn(run, NULL, 256);
}

void bar_voice_prefs(void) { if (g_news) (void)SetEvent(g_news); }

// ---- For the Blood side ----

// The minutes the user has been in voice and one, or 0.
uint32_t bar_voice(void) {
    AcquireSRWLockShared(&g_mu);
    uint64_t from = g_since, open = g_open, t = bar_now(), there = 0;
    ReleaseSRWLockShared(&g_mu);
    // Discord itself knows better, once it is connected. The microphone still tells since when.
    uint32_t in = bar_discord_inside(&there, NULL);
    if (in == 1 && !anew(open, there)) from = 0; else if (in == 2 && !from) from = there;
    return !from || !bar_pref(P_VOICE) ? 0 : t < from ? 1u : (uint32_t)((t - from) / 600000000uLL) + 1u;
}
// Brings Discord to the front.
void bar_voice_show(void) {
    wchar_t app[80], other[80];
    char line[160];
    AcquireSRWLockShared(&g_mu);
    (void)wcscpy_s(app, 80, g_app);
    ReleaseSRWLockShared(&g_mu);
    if (bar_discord_inside(NULL, other) && other[0]) (void)wcscpy_s(app, 80, other);
    if (!app[0]) return;
    int n = snprintf(line, sizeof line, "%ls", app);
    if (n > 0 && !bar_noted("open", (const uint8_t *)line, (size_t)n)) bar_open(app, false);
}
