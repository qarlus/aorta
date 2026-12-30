// Windows' own pop-ups at the corner of the screen stay away while Home tells of new notifications: Windows is asked not to
// disturb, so it shows none and still keeps them all, which is where notes_win.c finds them. Calls and reminders still come through, as
// the user has it in Windows' settings. As with the taskbar in desk_win.c, what it was like goes into a file first, and as long
// as that is there it is ours to give back: when the bar ends, by its guard, or at the next start.
// There is no official way to ask for this. The one here is what Windows' own Settings use; after Pilune (GPL-3.0): crates/platform/src/control/power.rs.
#include "bar_win.h"
#include <objbase.h>
#include <stdio.h>

static const wchar_t k_off[] = L"Microsoft.QuietHoursProfile.Unrestricted", k_on[] = L"Microsoft.QuietHoursProfile.PriorityOnly";
static const GUID k_class = { 0xf53321fa, 0x34f8, 0x4b7f, { 0xb9, 0xa3, 0x36, 0x18, 0x77, 0xcb, 0x94, 0xcf } };
static const GUID k_quiet = { 0x6bff4732, 0x81ec, 0x4ffb, { 0xae, 0x67, 0xb6, 0xc1, 0xbc, 0x29, 0x63, 0x1f } };
typedef struct Quiet Quiet;
struct Quiet { struct { void *query, *add; ULONG (STDMETHODCALLTYPE *release)(Quiet *); HRESULT (STDMETHODCALLTYPE *get)(Quiet *, wchar_t **); HRESULT (STDMETHODCALLTYPE *put)(Quiet *, const wchar_t *); } *v; };

static SRWLOCK g_mu = SRWLOCK_INIT;               // One at a time
static volatile LONG g_ours, g_want, g_running;

static bool note_path(wchar_t out[MAX_PATH + 40], bool make) { return bar_data_path(L"pop-ups.txt", out, make); }
static bool noted(void) { wchar_t p[MAX_PATH + 40]; return note_path(p, false) && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

// What Windows is asked for now, and with `to` something else. A test has a file that stands in for Windows.
static bool profile(wchar_t was[96], const wchar_t *to) {
    bool ok = false;
    was[0] = 0;
    if (bar_testing()) {
        wchar_t path[MAX_PATH + 40], *t;
        DWORD n;
        if (!bar_data_path(L"windows-quiet.txt", path, true)) return false;
        t = bar_whole(path, 180, &n);
        (void)wcscpy_s(was, 96, t && n ? L"" : k_off);
        if (t && n) (void)MultiByteToWideChar(CP_UTF8, 0, (char *)t, -1, was, 96);
        free(t);
        if (to) { char s[96]; bar_utf8(to, s, sizeof s); bar_write(path, s, strlen(s)); }
        return true;
    }
    HRESULT up = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    Quiet *q = NULL;
    wchar_t *now = NULL;
    if (SUCCEEDED(CoCreateInstance(&k_class, NULL, CLSCTX_LOCAL_SERVER, &k_quiet, (void **)&q)) && q) {
        ok = SUCCEEDED(q->v->get(q, &now)) && now && wcscpy_s(was, 96, wcslen(now) < 96 ? now : L"") == 0 && was[0];
        if (ok && to) ok = SUCCEEDED(q->v->put(q, to));
        CoTaskMemFree(now);
        (void)q->v->release(q);
    }
    if (SUCCEEDED(up)) CoUninitialize();
    return ok;
}

// The user may have turned it off in Windows meanwhile, or chosen something else there: then that stays.
void bar_hush_back(void) {
    wchar_t path[MAX_PATH + 40], now[96];
    AcquireSRWLockExclusive(&g_mu);
    if (noted() && profile(now, NULL)) {
        if (wcscmp(now, k_on) != 0 || profile(now, k_off)) { if (note_path(path, false)) (void)DeleteFileW(path); (void)InterlockedExchange(&g_ours, 0); }
    }
    ReleaseSRWLockExclusive(&g_mu);
}
bool bar_hush_noted(void) { return noted(); }
static void hush(void) {
    wchar_t path[MAX_PATH + 40], now[96];
    AcquireSRWLockExclusive(&g_mu);
    if (noted()) (void)InterlockedExchange(&g_ours, profile(now, NULL) && wcscmp(now, k_on) == 0); // From a copy that crashed, or handed over
    if (!g_ours && profile(now, NULL) && wcscmp(now, k_off) == 0 && note_path(path, true)) { // Else the user wants quiet, and so it is.
        bar_write(path, "1", 1);
        // Nothing is asked for that couldn't be taken back.
        if (noted()) { if (profile(now, k_on)) (void)InterlockedExchange(&g_ours, 1); else (void)DeleteFileW(path); }
    }
    ReleaseSRWLockExclusive(&g_mu);
}
// Windows may take its time to answer, so not on the bar's threads.
static DWORD WINAPI run(void *arg) {
    (void)arg;
    LONG did = -1;
    do {
        while (did != g_want) { did = g_want; if (did) hush(); else bar_hush_back(); }
        (void)InterlockedExchange(&g_running, 0);
    } while (did != g_want && !InterlockedExchange(&g_running, 1));
    return 0;
}
// After every change of the settings, and once the notifications can be read.
void bar_hush(bool want) {
    static bool first = true;
    bool other = InterlockedExchange(&g_want, want) != (LONG)want;
    if ((other || first) && !InterlockedExchange(&g_running, 1) && !bar_spawn(run, NULL, 128)) (void)InterlockedExchange(&g_running, 0);
    first = false;
}
// Whether it is quiet only because we asked for it.
bool bar_hushed(void) { return g_ours != 0; }
