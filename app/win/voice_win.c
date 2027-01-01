// Whether the user is talking on Discord, and since when, for the pill that says so. Windows notes down which program has the microphone
// open, for its own page in Settings, and Discord keeps it open in a channel or a call, muted or not. The microphone itself is never
// touched here. Once the user has connected Discord, it says so itself (discord_win.c), and the two are put together.
#include "bar_win.h"
#include <psapi.h>

// Going to another channel closes the microphone for a moment: within PAUSE it is still the same talk.
enum { SECOND = 10000000, PAUSE_S = 20, LOOK_MS = 10000, SOON_MS = 1000, SOON_TIMES = 8 };
#define MICROPHONE L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\microphone\\NonPackaged"

// All times are file times. talk: since when the user talks, 0 if not. open: since when the microphone is open this time.
typedef struct { uint64_t talk, open; wchar_t app[80]; } Voice;
static SRWLOCK g_mu = SRWLOCK_INIT;
static Voice g_voice;
static HANDLE g_wake;

static bool is_discord(const wchar_t *exe) {
    static const wchar_t *const names[] = { L"Discord.exe", L"DiscordPTB.exe", L"DiscordCanary.exe", L"discord_media.exe", L"Vesktop.exe" };
    for (size_t i = 0; i < ARRAYSIZE(names); i++) if (_wcsicmp(exe, names[i]) == 0) return true;
    return false;
}
// "...\DiscordCanary\app-1.0\Discord.exe": Discord's installer makes the id of the app from the folder above the version.
void bar_voice_app(const wchar_t *path, wchar_t out[80]) {
    const wchar_t *part[3] = { path, path, path }; // The last three parts of it
    out[0] = 0;
    for (const wchar_t *c = path; *c; c++) if (*c == L'\\') { part[0] = part[1]; part[1] = part[2]; part[2] = c + 1; }
    int n = (int)wcscspn(part[0], L"\\");
    if (part[0] == path || _wcsnicmp(part[0], L"Discord", 7) != 0 || n > 30) return;
    (void)_snwprintf_s(out, 80, _TRUNCATE, L"com.squirrel.%.*ls.%.*ls", n, part[0], n, part[0]);
}
// A program that crashed never told that it let go of the microphone.
static bool is_running(const wchar_t *path) {
    DWORD ids[4096], bytes = 0;
    bool found = false;
    if (!EnumProcesses(ids, sizeof ids, &bytes)) return false;
    for (DWORD i = 0; i < bytes / sizeof *ids && !found; i++) {
        wchar_t its[1024];
        DWORD n = ARRAYSIZE(its);
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ids[i]);
        if (!p) continue;
        found = QueryFullProcessImageNameW(p, 0, its, &n) && _wcsicmp(its, path) == 0;
        (void)CloseHandle(p);
    }
    return found;
}
static uint64_t when(HKEY of, const wchar_t *name, const wchar_t *value) {
    uint64_t t = ~0uLL;
    DWORD n = sizeof t;
    return RegGetValueW(of, name, value, RRF_RT_REG_QWORD, NULL, &t, &n) == ERROR_SUCCESS ? t : ~0uLL;
}
// Since when a Discord has the microphone open, or 0. There is a key for every program, called like its path, with '#' for '\'.
static uint64_t microphone(HKEY all, wchar_t app[80]) {
    wchar_t path[256];
    uint64_t latest = 0;
    for (DWORD i = 0;; i++) {
        DWORD n = ARRAYSIZE(path);
        LSTATUS got = RegEnumKeyExW(all, i, path, &n, NULL, NULL, NULL, NULL);
        if (got == ERROR_MORE_DATA) continue;     // No Discord has a path that long.
        if (got != ERROR_SUCCESS) return latest;
        const wchar_t *exe = wcsrchr(path, L'#');
        if (!exe || !is_discord(exe + 1) || when(all, path, L"LastUsedTimeStop") != 0) continue; // 0: not yet
        uint64_t from = when(all, path, L"LastUsedTimeStart");
        if (from == ~0uLL || from <= latest) continue;
        wchar_t real[256];
        for (DWORD k = 0; k <= n; k++) real[k] = path[k] == L'#' ? L'\\' : path[k];
        if (is_running(real)) { latest = from; bar_voice_app(real, app); }
    }
}
// Opened after Discord said that the user has left: they are talking again, whatever it says. It holds on to the microphone for a moment after that.
static bool is_back(uint64_t open, uint64_t left) { return open > left; }

static DWORD WINAPI watch(void *arg) {
    HKEY all = NULL;
    Voice is = { 0 };
    uint64_t closed = 0, asked_for = 0;           // When the microphone was last seen closed; what Discord was asked about
    int asked = 0;
    wchar_t other[80];
    DWORD n = bar_testing() ? GetEnvironmentVariableW(L"AORTA_VOICE_KEY", other, 80) : 0;
    (void)arg;
    // The key comes with the first program that uses a microphone.
    while (RegOpenKeyExW(HKEY_CURRENT_USER, n && n < 80 ? other : MICROPHONE, 0, KEY_READ | KEY_NOTIFY, &all) != ERROR_SUCCESS) Sleep(60000);
    for (;;) {
        // First to be told, then a look: what changes in between is told.
        (void)RegNotifyChangeKeyValue(all, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, g_wake, TRUE);
        uint64_t now = bar_now(), left = 0, start = is.talk;
        is.open = bar_pref(P_VOICE) ? microphone(all, is.app) : 0;
        if (!is.open) { if (!closed) closed = now; }
        else {
            if (!start || (closed && now - closed >= (uint64_t)PAUSE_S * SECOND)) is.talk = is.open;
            closed = 0;
        }
        Voice told = is;
        if (!is.open) told.talk = 0;
        AcquireSRWLockExclusive(&g_mu);
        bool changed = g_voice.talk != told.talk || g_voice.open != told.open;
        g_voice = told;
        ReleaseSRWLockExclusive(&g_mu);
        if (changed) bar_changed();
        // Discord may not have noticed yet: a few questions soon after each other, then it is left in peace.
        if (is.open != asked_for) { if (!is.open) bar_discord_where(); asked_for = is.open; asked = 0; }
        bool unsure = is.open && bar_discord_inside(&left, NULL) == 1 && is_back(is.open, left);
        if (unsure) { bar_discord_where(); if (asked < SOON_TIMES) asked++; }
        (void)WaitForSingleObject(g_wake, !is.open ? INFINITE : unsure && asked < SOON_TIMES ? SOON_MS : LOOK_MS);
        Sleep(100);                               // Its values are written one by one.
    }
}
void bar_voice_start(void) {
    wchar_t t[16];
    DWORD n = GetEnvironmentVariableW(L"AORTA_VOICE", t, 16); // A test says for how many minutes, or 0.
    if (n && n < 16 && wcscmp(t, L"real") != 0) {
        int minutes = _wtoi(t);
        if (minutes > 0) { g_voice.talk = bar_now() - (uint64_t)minutes * 60 * SECOND; (void)wcscpy_s(g_voice.app, 80, L"com.squirrel.Discord.Discord"); }
        return;
    }
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wake) (void)bar_spawn(watch, NULL, 256);
}
void bar_voice_prefs(void) { if (g_wake) (void)SetEvent(g_wake); }

// ---- For the Blood side ----

static Voice voice(void) { AcquireSRWLockShared(&g_mu); Voice v = g_voice; ReleaseSRWLockShared(&g_mu); return v; }
// For how many minutes the user has been talking, and one more, or 0.
uint32_t bar_voice(void) {
    Voice v = voice();
    uint64_t at = 0, now = bar_now();
    uint32_t discord = bar_discord_inside(&at, NULL);
    if (!bar_pref(P_VOICE)) return 0;
    if (discord == 1 && !is_back(v.open, at)) return 0;
    if (discord == 2 && !v.talk) v.talk = at;     // Listening without a microphone
    return !v.talk ? 0 : now <= v.talk ? 1 : 1 + (uint32_t)((now - v.talk) / (60uLL * SECOND));
}
// Brings Discord to the front.
void bar_voice_show(void) {
    Voice v = voice();
    wchar_t its[80] = L"";
    char app[240];
    (void)bar_discord_inside(NULL, its);
    bar_utf8(its[0] ? its : v.app, app, sizeof app);
    if (app[0] && !bar_noted("open", (const uint8_t *)app, strlen(app))) bar_open(its[0] ? its : v.app, false);
}
