// The quick controls Windows has no slider or button for in one place: how bright the screens are, night light and the power mode.
// Screens answer over their cable and take their time, so all of it happens on a thread that sleeps until it is needed.
#include "bar_win.h"
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <stdio.h>
#include <time.h>

enum { SCREENS = 8, FIRST_MS = 5000, REST_MS = 50 };
// night: 0 not known, 1 off, 2 on. power: 0 not to be chosen, 1 efficient, 2 balanced, 3 fast, 4 something else.
typedef struct { float level; uint32_t bright, night, power; } BarQuick;
typedef struct { HANDLE h; DWORD low, high; } Lit;

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarQuick g_now;
static float g_level = -1;                        // Still to be done, or below zero
static uint32_t g_night, g_power;                 // The same, or 0
static uint32_t g_turn;                           // Counts what the user did, so that an older look doesn't undo it
static volatile LONG g_rev = 1, g_look;
static bool g_on;
static HANDLE g_wake;
static int g_test;                                // 1: only pretends. 2: as if nothing of it was there

// ---- Screens ----

static Lit g_lit[SCREENS];
static uint32_t g_lits;

static void let_go(void) {
    for (uint32_t i = 0; i < g_lits; i++) (void)DestroyPhysicalMonitor(g_lit[i].h);
    g_lits = 0;
}
// The main screen comes first: its brightness is the one shown.
static BOOL CALLBACK screen(HMONITOR m, HDC dc, LPRECT r, LPARAM to) {
    (void)dc;
    float *level = (float *)to;
    PHYSICAL_MONITOR p[SCREENS];
    DWORD n = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(m, &n) || !n || n > SCREENS || !GetPhysicalMonitorsFromHMONITOR(m, n, p)) return TRUE;
    for (DWORD i = 0; i < n; i++) {
        DWORD low = 0, now = 0, high = 0;
        bool ok = false;
        // The cable is shared with others, and a single question is lost now and then.
        for (int t = 0; t < 3 && !ok && g_lits < SCREENS; t++) { if (t) Sleep(REST_MS); ok = GetMonitorBrightness(p[i].hPhysicalMonitor, &low, &now, &high) && high > low; }
        if (!ok) { (void)DestroyPhysicalMonitor(p[i].hPhysicalMonitor); continue; }
        g_lit[g_lits++] = (Lit){ p[i].hPhysicalMonitor, low, high };
        if (*level < 0 || (r->left == 0 && r->top == 0)) *level = (float)(now - low) / (float)(high - low);
    }
    return TRUE;
}
static float look_at_screens(void) {
    float level = -1;
    let_go();
    (void)EnumDisplayMonitors(NULL, NULL, screen, (LPARAM)&level);
    return level;
}
static void light(float level) {
    if (!g_lits) (void)look_at_screens();
    for (uint32_t i = 0; i < g_lits; i++) (void)SetMonitorBrightness(g_lit[i].h, g_lit[i].low + (DWORD)(level * (float)(g_lit[i].high - g_lit[i].low) + 0.5f));
}

// ---- Night light ----

// Windows has no call for it. It keeps the switch in the registry and follows it there: a head with the time of the last change, the
// length of what comes next, and in that two bytes more while it is on. Anything that looks different is left alone.
static const wchar_t k_night[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\CloudStore\\Store\\DefaultAccount\\Current\\default$windows.data.bluelightreduction.bluelightreductionstate\\windows.data.bluelightreduction.bluelightreductionstate";
enum { NIGHT_MOST = 128, NIGHT_TIME = 10, NIGHT_LEN = 18, NIGHT_ON = 23 };

static uint32_t night_of(const uint8_t *b, size_t n) {
    static const uint8_t head[] = { 0x43, 0x42, 1, 0, 0x0A, 2, 1, 0, 0x2A, 6 }, then[] = { 0x2A, 0x2B, 0x0E }, body[] = { 0x43, 0x42, 1, 0 };
    if (n < NIGHT_ON + 6 || memcmp(b, head, sizeof head) || memcmp(b + 15, then, sizeof then) || memcmp(b + 19, body, sizeof body)) return 0;
    // Its length counts from itself, and three zeros close the whole.
    if (b[NIGHT_LEN] >= 0x80 || (size_t)NIGHT_LEN + b[NIGHT_LEN] + 4 != n || b[n - 1] || b[n - 2] || b[n - 3]) return 0;
    if (b[NIGHT_ON] == 0x10 && b[NIGHT_ON + 1] == 0 && b[NIGHT_ON + 2] == 0xD0 && b[NIGHT_ON + 3] == 0x0A) return 2;
    return b[NIGHT_ON] == 0xD0 && b[NIGHT_ON + 1] == 0x0A ? 1 : 0;
}
// Turns it over in `b`, which has room for two bytes more. `now`: seconds since 1970.
static size_t night_turn(uint8_t *b, size_t n, uint64_t now) {
    bool on = night_of(b, n) == 2;
    if (on) { memmove(b + NIGHT_ON, b + NIGHT_ON + 2, n - NIGHT_ON - 2); n -= 2; b[NIGHT_LEN] -= 2; }
    else { memmove(b + NIGHT_ON + 2, b + NIGHT_ON, n - NIGHT_ON); b[NIGHT_ON] = 0x10; b[NIGHT_ON + 1] = 0; n += 2; b[NIGHT_LEN] += 2; }
    // Never the same time as before: Windows only follows what is newer.
    uint64_t was = 0;
    for (int i = 0; i < 5; i++) was |= (uint64_t)(b[NIGHT_TIME + i] & 0x7F) << 7 * i;
    if (now <= was) now = was + 1;
    for (int i = 0; i < 5; i++) b[NIGHT_TIME + i] = (uint8_t)((now >> 7 * i & 0x7F) | (i < 4 ? 0x80 : 0));
    return n;
}
static DWORD night_read(uint8_t b[NIGHT_MOST]) {
    DWORD n = NIGHT_MOST - 2;
    return RegGetValueW(HKEY_CURRENT_USER, k_night, L"Data", RRF_RT_REG_BINARY, NULL, b, &n) == ERROR_SUCCESS ? n : 0;
}
static uint32_t night_now(void) { uint8_t b[NIGHT_MOST]; DWORD n = night_read(b); return n ? night_of(b, n) : 0; }
static void night_set(uint32_t to) {
    uint8_t b[NIGHT_MOST];
    DWORD n = night_read(b);
    uint32_t is = n ? night_of(b, n) : 0;
    if (!is || is == to) return;
    n = (DWORD)night_turn(b, n, (uint64_t)time(NULL));
    if (night_of(b, n) == to) (void)RegSetKeyValueW(HKEY_CURRENT_USER, k_night, L"Data", REG_BINARY, b, n);
}

// ---- Power mode ----

// As under Power in Windows' settings. It only counts with the plan Balanced; the others have a will of their own.
static const GUID k_plan = { 0x381b4222, 0xf694, 0x41f0, { 0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e } };
static const GUID k_mode[3] = {
    { 0x961cc777, 0x2547, 0x4f9d, { 0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a } }, { 0 },
    { 0xded574b5, 0x45a0, 0x4f42, { 0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38 } },
};
// The call of that name for the plug or the battery, whichever it runs on.
static void *power_call(const char *plug, const char *battery) {
    SYSTEM_POWER_STATUS s = { 0 };
    HMODULE lib = LoadLibraryExW(L"powrprof.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return lib ? (void *)GetProcAddress(lib, GetSystemPowerStatus(&s) && s.ACLineStatus == 0 ? battery : plug) : NULL;
}
static uint32_t power_now(void) {
    GUID *plan = NULL, mode;
    DWORD (WINAPI *active)(HKEY, GUID **) = (DWORD (WINAPI *)(HKEY, GUID **))power_call("PowerGetActiveScheme", "PowerGetActiveScheme");
    DWORD (WINAPI *get)(GUID *) = (DWORD (WINAPI *)(GUID *))power_call("PowerGetUserConfiguredACPowerMode", "PowerGetUserConfiguredDCPowerMode");
    if (!active || !get || active(NULL, &plan) || !plan) return 0;
    bool balanced = IsEqualGUID(plan, &k_plan);
    (void)LocalFree(plan);
    if (!balanced || get(&mode)) return 0;
    for (uint32_t i = 0; i < 3; i++) if (IsEqualGUID(&mode, &k_mode[i])) return i + 1;
    return 4;
}
static DWORD power_set(uint32_t to) {
    DWORD (WINAPI *set)(const GUID *) = (DWORD (WINAPI *)(const GUID *))power_call("PowerSetUserConfiguredACPowerMode", "PowerSetUserConfiguredDCPowerMode");
    return set && to >= 1 && to <= 3 ? set(&k_mode[to - 1]) : ERROR_NOT_SUPPORTED;
}

// ---- The thread, and what Blood calls ----

static void note(const char *what, float v) {
    char t[40];
    int n = sprintf_s(t, sizeof t, "%s %.0f", what, (double)v);
    if (n > 0) (void)bar_noted("quick", (const uint8_t *)t, (size_t)n);
}
static void look(void) {
    static int missed;
    AcquireSRWLockShared(&g_mu);
    uint32_t turn = g_turn;
    BarQuick q = g_now;
    ReleaseSRWLockShared(&g_mu);
    float level = look_at_screens();
    // One that sleeps or is busy for a moment doesn't take the slider away.
    missed = level < 0 ? missed + 1 : 0;
    if (level >= 0) { q.level = level; q.bright = 1; } else if (missed > 1) q.bright = 0;
    q.night = night_now();
    q.power = power_now();
    AcquireSRWLockExclusive(&g_mu);
    bool other = turn == g_turn && memcmp(&q, &g_now, sizeof q) != 0;
    if (other) g_now = q;
    ReleaseSRWLockExclusive(&g_mu);
    if (other) { (void)InterlockedIncrement(&g_rev); bar_changed(); }
}
static DWORD WINAPI run(void *arg) {
    (void)arg;
    // Known before the panel is opened for the first time, but not in the way of starting.
    (void)WaitForSingleObject(g_wake, FIRST_MS);
    (void)InterlockedExchange(&g_look, 1);
    for (;;) {
        AcquireSRWLockExclusive(&g_mu);
        float level = g_level;
        uint32_t night = g_night, power = g_power;
        bool on = g_on;
        g_level = -1;
        g_night = g_power = 0;
        ReleaseSRWLockExclusive(&g_mu);
        if (g_test) {
            if (level >= 0) note("light", level * 100);
            if (night) note("night", (float)night);
            if (power) note("power", (float)power);
        } else {
            if (level >= 0) light(level);
            if (night) night_set(night);
            // It may be refused: then the look says what it is.
            if (power && power_set(power)) (void)InterlockedExchange(&g_look, 1);
            if (InterlockedExchange(&g_look, 0)) look();
        }
        if (level >= 0) { Sleep(REST_MS); continue; } // While the slider is held only the latest counts
        if (night || power) continue;
        if (!on) let_go();
        (void)WaitForSingleObject(g_wake, INFINITE);
    }
}

// Called every turn. The panel is open, or not.
void bar_quick_want(uint32_t on) {
    static bool started;
    if (!started) {
        wchar_t t[16] = L"";
        started = true;
        (void)GetEnvironmentVariableW(L"AORTA_QUICK", t, 16);
        if (bar_testing() && wcscmp(t, L"real") != 0) g_test = wcscmp(t, L"none") == 0 ? 2 : 1;
        if (g_test == 1) { g_now = (BarQuick){ 0.7f, 1, 1, 2 }; (void)InterlockedIncrement(&g_rev); }
        g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (g_wake) (void)bar_spawn(run, NULL, 256);
    }
    if (g_on == (on != 0)) return;
    AcquireSRWLockExclusive(&g_mu);
    g_on = on != 0;
    ReleaseSRWLockExclusive(&g_mu);
    if (on) (void)InterlockedExchange(&g_look, 1);
    if (g_wake) (void)SetEvent(g_wake);
}
uint32_t bar_quick_rev(void) { return (uint32_t)g_rev; }
void bar_quick(BarQuick *o) {
    AcquireSRWLockShared(&g_mu);
    *o = g_now;
    ReleaseSRWLockShared(&g_mu);
}
// 0: how bright, from 0 to 1. 1: night light, 1 off or 2 on. 2: the power mode, 1 to 3.
// As long as the thread that says so lives, which is the one of the window.
void bar_awake(uint32_t on) { SetThreadExecutionState(ES_CONTINUOUS | (on ? ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED : 0)); }
void bar_quick_set(uint32_t what, float to) {
    AcquireSRWLockExclusive(&g_mu);
    g_turn++;
    if (what == 0) g_now.level = g_level = to < 0 ? 0 : to > 1 ? 1 : to;
    else if (what == 1) g_now.night = g_night = (uint32_t)to;
    else g_now.power = g_power = (uint32_t)to;
    ReleaseSRWLockExclusive(&g_mu);
    if (g_wake) (void)SetEvent(g_wake);
}
