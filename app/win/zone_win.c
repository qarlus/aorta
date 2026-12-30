// How far the clocks of other places are from the one here. Windows knows zones by their usual names ("Asia/Tokyo") only in its
// copy of ICU, which is large: a short-lived thread loads it, asks, and lets it go again. Nothing is loaded without places.
#include "bar_win.h"
#include <string.h>

enum { ZONES = 6, NAME = 64, UNKNOWN = 100000, ZONE_OFFSET = 15, DST_OFFSET = 16 };   // ZONES, UNKNOWN: in sky.blood

typedef void *(*Open)(const wchar_t *, int32_t, const char *, int32_t, int32_t *);
typedef int32_t (*Get)(const void *, int32_t, int32_t *);
typedef void (*Close)(void *);

static SRWLOCK g_mu = SRWLOCK_INIT;
static char g_names[ZONES][NAME];
static int32_t g_far[ZONES] = { UNKNOWN, UNKNOWN, UNKNOWN, UNKNOWN, UNKNOWN, UNKNOWN };
static uint32_t g_turn;
static bool g_runs;
static volatile LONG g_rev = 1;

// Minutes east of Greenwich, now.
static int32_t here(void) {
    TIME_ZONE_INFORMATION z;
    DWORD k = GetTimeZoneInformation(&z);
    if (k == TIME_ZONE_ID_INVALID) return 0;
    return -(z.Bias + (k == TIME_ZONE_ID_DAYLIGHT ? z.DaylightBias : k == TIME_ZONE_ID_STANDARD ? z.StandardBias : 0));
}
static DWORD WINAPI run(void *arg) {
    (void)arg;
    HMODULE icu = LoadLibraryExW(L"icu.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    Open open = icu ? (Open)(void *)GetProcAddress(icu, "ucal_open") : NULL;
    Get get = icu ? (Get)(void *)GetProcAddress(icu, "ucal_get") : NULL;
    Close close = icu ? (Close)(void *)GetProcAddress(icu, "ucal_close") : NULL;
    for (bool done = false; !done;) {
        char names[ZONES][NAME];
        int32_t far_off[ZONES], own = here();
        AcquireSRWLockShared(&g_mu);
        memcpy(names, g_names, sizeof names);
        uint32_t turn = g_turn;
        ReleaseSRWLockShared(&g_mu);
        for (int i = 0; i < ZONES; i++) {
            wchar_t name[NAME];
            int32_t err = 0;
            far_off[i] = UNKNOWN;
            if (!names[i][0] || !open || !get || !close || !MultiByteToWideChar(CP_UTF8, 0, names[i], -1, name, NAME)) continue;
            void *c = open(name, -1, "en", 0, &err);
            if (!c) continue;
            int32_t ms = err > 0 ? 0 : get(c, ZONE_OFFSET, &err) + get(c, DST_OFFSET, &err);
            if (err <= 0) far_off[i] = ms / 60000 - own;
            close(c);
        }
        bool other = false;
        AcquireSRWLockExclusive(&g_mu);
        done = turn == g_turn;
        if (done) {
            other = memcmp(g_far, far_off, sizeof g_far) != 0;
            memcpy(g_far, far_off, sizeof g_far);
            g_runs = false;
        }
        ReleaseSRWLockExclusive(&g_mu);
        if (other) { (void)InterlockedIncrement(&g_rev); bar_changed(); }
    }
    if (icu) (void)FreeLibrary(icu);
    return 0;
}

// The names, each with a line end behind it.
void bar_zones_ask(const uint8_t *t, size_t n) {
    char names[ZONES][NAME] = { 0 };
    size_t row = 0, at = 0;
    bool any = false;
    for (size_t i = 0; i < n && row < ZONES; i++) {
        if (t[i] == '\n') { row++; at = 0; } else if (at + 1 < NAME) { names[row][at++] = (char)t[i]; any = true; }
    }
    AcquireSRWLockExclusive(&g_mu);
    memcpy(g_names, names, sizeof names);
    g_turn++;
    bool start = any && !g_runs;
    if (start) g_runs = true;
    if (!any && !g_runs) for (int i = 0; i < ZONES; i++) g_far[i] = UNKNOWN;
    ReleaseSRWLockExclusive(&g_mu);
    if (!any) (void)InterlockedIncrement(&g_rev);
    if (start && !bar_spawn(run, NULL, 256)) {
        AcquireSRWLockExclusive(&g_mu);
        g_runs = false;
        ReleaseSRWLockExclusive(&g_mu);
    }
}
uint32_t bar_zones_rev(void) { return (uint32_t)g_rev; }
int32_t bar_zones_far(uint32_t i) {
    AcquireSRWLockShared(&g_mu);
    int32_t m = i < ZONES ? g_far[i] : UNKNOWN;
    ReleaseSRWLockShared(&g_mu);
    return m;
}
