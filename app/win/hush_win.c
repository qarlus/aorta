// Windows' own pop-ups in the corner stay away while Home tells of notifications. Windows has a state for that, "do not disturb" with
// calls and reminders let through: it keeps every notification, which is where notes_win.c finds them, and shows none.
// It is only ever asked for where nothing else is set, and given back when the bar ends. A file says that it was us, so that the guard
// of desk_win.c or the next start can give it back after a crash. Windows has no documented call for this: the class below is the one
// its own Settings page uses, and if it ever goes nothing happens here at all.
#include "bar_win.h"
#include <objbase.h>

typedef struct Settings Settings;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Settings *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(Settings *), (STDMETHODCALLTYPE *Release)(Settings *);
    HRESULT (STDMETHODCALLTYPE *get_profile)(Settings *, LPWSTR *), (STDMETHODCALLTYPE *put_profile)(Settings *, LPCWSTR);
} SettingsVtbl;
struct Settings { const SettingsVtbl *v; };

typedef enum { M_UNKNOWN, M_EVERYTHING, M_IMPORTANT, M_OTHER } Mode;
static const wchar_t *const k_names[] = { [M_EVERYTHING] = L"Microsoft.QuietHoursProfile.Unrestricted", [M_IMPORTANT] = L"Microsoft.QuietHoursProfile.PriorityOnly" };

static SRWLOCK g_one = SRWLOCK_INIT;              // Whoever asks or changes, one at a time
static HANDLE g_wake;
static volatile LONG g_want, g_ours;

static Mode mode_of(const wchar_t *name) { return !name || !*name ? M_UNKNOWN : wcscmp(name, k_names[M_EVERYTHING]) == 0 ? M_EVERYTHING : wcscmp(name, k_names[M_IMPORTANT]) == 0 ? M_IMPORTANT : M_OTHER; }

// A test has a file in the place of Windows.
static Mode pretend(Mode to) {
    wchar_t path[MAX_PATH + 40], name[96] = L"";
    char out[96];
    DWORD n = 0;
    if (!bar_data_path(L"windows-quiet.txt", path, true)) return M_UNKNOWN;
    char *now = bar_whole(path, 180, &n);
    if (n) (void)MultiByteToWideChar(CP_UTF8, 0, now, -1, name, 96); else (void)wcscpy_s(name, 96, k_names[M_EVERYTHING]);
    free(now);
    if (to != M_UNKNOWN) { bar_utf8(k_names[to], out, sizeof out); bar_write(path, out, strlen(out)); return to; }
    return mode_of(name);
}
// How it is, after setting it to `to` unless that is M_UNKNOWN.
static Mode windows(Mode to) {
    static const CLSID class = { 0xF53321FA, 0x34F8, 0x4B7F, { 0xB9, 0xA3, 0x36, 0x18, 0x77, 0xCB, 0x94, 0xCF } };
    static const IID iid = { 0x6BFF4732, 0x81EC, 0x4FFB, { 0xAE, 0x67, 0xB6, 0xC1, 0xBC, 0x29, 0x63, 0x1F } };
    if (bar_testing()) return pretend(to);
    Mode is = M_UNKNOWN;
    Settings *s = NULL;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(CoCreateInstance(&class, NULL, CLSCTX_LOCAL_SERVER, &iid, (void **)&s))) {
        LPWSTR name = NULL;
        if (to != M_UNKNOWN) is = SUCCEEDED(s->v->put_profile(s, k_names[to])) ? to : M_UNKNOWN;
        else if (SUCCEEDED(s->v->get_profile(s, &name))) is = mode_of(name);
        CoTaskMemFree(name);
        (void)s->v->Release(s);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return is;
}

static bool note_at(wchar_t path[MAX_PATH + 40], bool make) { return bar_data_path(L"pop-ups.txt", path, make); }
bool bar_hush_noted(void) { wchar_t p[MAX_PATH + 40]; return note_at(p, false) && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static void forget(void) { wchar_t p[MAX_PATH + 40]; if (note_at(p, false)) (void)DeleteFileW(p); (void)InterlockedExchange(&g_ours, 0); }

void bar_hush_back(void) {
    AcquireSRWLockExclusive(&g_one);
    if (bar_hush_noted()) {
        Mode is = windows(M_UNKNOWN);
        // Anything else than what we asked for is the user's own doing since, and stays. No answer: the note stays for the next try.
        if (is == M_IMPORTANT) is = windows(M_EVERYTHING);
        if (is != M_UNKNOWN) forget();
    }
    ReleaseSRWLockExclusive(&g_one);
}
static void take(void) {
    wchar_t path[MAX_PATH + 40];
    AcquireSRWLockExclusive(&g_one);
    Mode is = windows(M_UNKNOWN);
    if (bar_hush_noted()) (void)InterlockedExchange(&g_ours, is == M_IMPORTANT); // A copy before this one has asked.
    if (!g_ours && is == M_EVERYTHING && note_at(path, true)) {
        bar_write(path, "1", 1);                  // The note first: what nobody remembers nobody gives back.
        if (bar_hush_noted()) { if (windows(M_IMPORTANT) == M_IMPORTANT) (void)InterlockedExchange(&g_ours, 1); else forget(); }
    }
    ReleaseSRWLockExclusive(&g_one);
}
// Windows may take seconds to answer, so this has a thread, which sleeps until something else is wanted.
static DWORD WINAPI run(void *arg) {
    (void)arg;
    for (;;) { if (g_want) take(); else bar_hush_back(); (void)WaitForSingleObject(g_wake, INFINITE); }
}
// After every change of the settings, and once the notifications can be read.
void bar_hush(bool want) {
    LONG was = InterlockedExchange(&g_want, want);
    if (g_wake) { if (was != (LONG)want) (void)SetEvent(g_wake); return; }
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wake && !bar_spawn(run, NULL, 128)) { (void)CloseHandle(g_wake); g_wake = NULL; }
}
// Whether it is quiet only because we asked for it.
bool bar_hushed(void) { return g_ours != 0; }
