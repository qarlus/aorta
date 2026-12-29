// Fetches the weather and lists of towns from Open-Meteo, on a thread that sleeps in between. What to ask and what the answers
// mean is in `weather.blood`. Without a chosen town nothing is ever asked.
#include "bar_win.h"
#include <stdio.h>

enum { AGAIN_MS = 20 * 60 * 1000, RETRY_MS = 60 * 1000, OLD_MS = 3 * 60 * 60 * 1000, NAP_MS = 5 * 60 * 1000, TYPING_MS = 300, MOST = 256 * 1024 };
enum { S_NOTHING, S_ASKING, S_TOLD, S_SILENT };   // In sky.blood

typedef struct { uint8_t *t; size_t n; } Text;
static SRWLOCK g_mu = SRWLOCK_INIT;
static char g_town[500], g_find[300];             // What to ask, or nothing
static Text g_sky, g_towns;
static uint32_t g_state, g_finding, g_looking;
static volatile LONG g_rev = 1, g_asked;          // g_asked: another town since the last look
static HANDLE g_wake;

static bool take(void *who, const uint8_t *b, DWORD n) {
    Text *o = who;
    uint8_t *more = o->n + n <= MOST ? realloc(o->t, o->n + n) : NULL;
    if (!more) return false;
    memcpy(more + o->n, b, n);
    o->t = more;
    o->n += n;
    return true;
}
static bool get(const char *host, const char *path, Text *out) {
    wchar_t url[900], base[200];
    // A test only ever asks a server of its own.
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) {
        DWORD n = GetEnvironmentVariableW(L"AORTA_SKY", base, ARRAYSIZE(base));
        if (n == 0 || n >= ARRAYSIZE(base)) return false;
        if (wcscmp(base, L"real") == 0) (void)swprintf_s(base, ARRAYSIZE(base), L"https://%hs", host);
    } else (void)swprintf_s(base, ARRAYSIZE(base), L"https://%hs", host);
    if (_snwprintf_s(url, ARRAYSIZE(url), _TRUNCATE, L"%s%hs", base, path) < 0) return false;
    if (bar_fetch(url, take, out)) return true;
    free(out->t);
    *out = (Text){ 0 };
    return false;
}
static void news(void) { (void)InterlockedIncrement(&g_rev); bar_changed(); }
static void put(Text *at, Text t) { free(at->t); *at = t; }

static DWORD WINAPI run(void *arg) {
    (void)arg;
    ULONGLONG due = 0, told = 0;
    for (;;) {
        char town[sizeof g_town], find[sizeof g_find];
        ULONGLONG now = GetTickCount64();
        AcquireSRWLockShared(&g_mu);
        bool some = g_town[0] != 0, seek = g_finding != 0;
        ReleaseSRWLockShared(&g_mu);
        if (InterlockedExchange(&g_asked, 0)) { due = 0; told = 0; }
        if (!seek && (!some || due > now)) {
            // Short naps: the time a PC sleeps doesn't count for a wait, but does for the clock.
            (void)WaitForSingleObject(g_wake, !some ? INFINITE : due - now < NAP_MS ? (DWORD)(due - now) : NAP_MS);
            continue;
        }
        if (seek) {
            while (WaitForSingleObject(g_wake, TYPING_MS) == WAIT_OBJECT_0) { }
            AcquireSRWLockExclusive(&g_mu);
            memcpy(find, g_find, sizeof find);
            g_finding = 0;
            ReleaseSRWLockExclusive(&g_mu);
            Text t = { 0 };
            if (find[0]) (void)get("geocoding-api.open-meteo.com", find, &t);
            AcquireSRWLockExclusive(&g_mu);
            // Somebody typed on in the meantime: the next turn sees to that.
            if (strcmp(find, g_find) == 0) { put(&g_towns, t); g_looking = 0; } else free(t.t);
            ReleaseSRWLockExclusive(&g_mu);
            news();
            continue;
        }
        AcquireSRWLockShared(&g_mu);
        memcpy(town, g_town, sizeof town);
        ReleaseSRWLockShared(&g_mu);
        Text t = { 0 };
        bool ok = get("api.open-meteo.com", town, &t);
        now = GetTickCount64();
        AcquireSRWLockExclusive(&g_mu);
        bool same = strcmp(town, g_town) == 0;
        if (same && ok) { put(&g_sky, t); told = now; g_state = S_TOLD; }
        else {
            free(t.t);
            if (same) g_state = S_SILENT;
            // What it was hours ago isn't the weather.
            if (same && told + OLD_MS < now) put(&g_sky, (Text){ 0 });
        }
        ReleaseSRWLockExclusive(&g_mu);
        due = same ? now + (ok ? AGAIN_MS : RETRY_MS) : 0;
        news();
    }
}
static void wake(void) {
    if (g_wake) { (void)SetEvent(g_wake); return; }
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE h = g_wake ? CreateThread(NULL, 256 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (h) (void)CloseHandle(h);
}

void bar_sky_town(const uint8_t *path, size_t n) {
    if (n >= sizeof g_town) return;
    AcquireSRWLockExclusive(&g_mu);
    bool other = strlen(g_town) != n || memcmp(g_town, path, n) != 0;
    if (other) {
        memcpy(g_town, path, n);
        g_town[n] = 0;
        put(&g_sky, (Text){ 0 });
        g_state = n ? S_ASKING : S_NOTHING;
    }
    ReleaseSRWLockExclusive(&g_mu);
    if (!other) return;
    (void)InterlockedIncrement(&g_rev);
    (void)InterlockedExchange(&g_asked, 1);
    if (n || g_wake) wake();
}
void bar_sky_find(const uint8_t *path, size_t n) {
    if (n >= sizeof g_find) return;
    AcquireSRWLockExclusive(&g_mu);
    memcpy(g_find, path, n);
    g_find[n] = 0;
    put(&g_towns, (Text){ 0 });
    g_finding = g_looking = n != 0;
    ReleaseSRWLockExclusive(&g_mu);
    (void)InterlockedIncrement(&g_rev);
    if (n) wake();
}
uint32_t bar_sky_rev(void) { return (uint32_t)g_rev; }
// 0: still looking for towns. 1: that is over.
uint32_t bar_sky_found(void) { return !g_looking; }
uint32_t bar_sky_state(void) { return g_state; }
// 0: the weather. 1: the towns. Says how long it is, also when it doesn't fit.
size_t bar_sky_read(uint32_t which, uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    const Text *t = which ? &g_towns : &g_sky;
    size_t n = t->n;
    if (n && n <= cap) memcpy(out, t->t, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
