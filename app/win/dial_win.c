// The base station of an Arctis Nova Pro Wireless, over USB. Windows offers no volume for that headset: the range it
// reports is nothing wide. The base station does have one, and says so when its knob is turned. The thread here sleeps
// until it speaks or somebody wants another volume. What the messages mean is in dial.blood.
#include "bar_win.h"
#include <cfgmgr32.h>

enum { PIPES = 4, REPORT = 64, TRIES = 8, RETRY_MS = 2000, ANSWER_MS = 1000, WRITE_MS = 1000 };

typedef struct { HANDLE h; OVERLAPPED o; uint8_t in[1024]; } Pipe;
static SRWLOCK g_mu = SRWLOCK_INIT;
static GUID g_box;                                // The device that plays the sound; all zeros: none of ours
static int g_level = -1, g_set = -1;              // -1: not known, nothing to set
static float g_volume;                            // `g_level` as it was asked for
static bool g_ask;
static HANDLE g_wake;

static bool same(const GUID *a, const GUID *b) { return memcmp(a, b, sizeof *a) == 0; }
static bool none(const GUID *a) { static const GUID zero; return same(a, &zero); }

#ifndef DIAL_TEST
static const GUID k_hid = { 0x4d1e55b2, 0xf16f, 0x11cf, { 0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };
static const DEVPROPKEY k_instance = { { 0x78c34fc8, 0x104a, 0x4aca, { 0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57 } }, 256 };
static const DEVPROPKEY k_box = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };

// The headsets this was seen to work with, by us or by others: the Nova Pro Wireless and its Xbox versions.
static bool ours(const wchar_t *path) {
    static const wchar_t *const k[] = { L"vid_1038&pid_12e0&mi_04", L"vid_1038&pid_12e5&mi_04", L"vid_1038&pid_225d&mi_04" };
    wchar_t low[400];
    if (wcscpy_s(low, 400, path) != 0) return false;
    (void)_wcslwr_s(low, 400);
    for (size_t i = 0; i < ARRAYSIZE(k); i++) if (wcsstr(low, k[i])) return true;
    return false;
}
static bool in_box(const wchar_t *path, const GUID *box) {
    wchar_t id[MAX_DEVICE_ID_LEN];
    DEVPROPTYPE t;
    DEVINST dev;
    GUID g;
    ULONG n = sizeof id;
    if (CM_Get_Device_Interface_PropertyW(path, &k_instance, &t, (BYTE *)id, &n, 0) != CR_SUCCESS || CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return false;
    n = sizeof g;
    return CM_Get_DevNode_PropertyW(dev, &k_box, &t, (BYTE *)&g, &n, 0) == CR_SUCCESS && t == DEVPROP_TYPE_GUID && same(&g, box);
}
// It answers on one of its pipes and reports the knob on another, so all are heard.
static size_t find(const GUID *box, HANDLE out[PIPES]) {
    size_t n = 0;
    ULONG len = 0;
    if (CM_Get_Device_Interface_List_SizeW(&len, (GUID *)&k_hid, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || len < 2) return 0;
    wchar_t *all = calloc(len, sizeof *all);
    if (all && CM_Get_Device_Interface_ListW((GUID *)&k_hid, NULL, all, len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS) {
        for (const wchar_t *p = all; *p && n < PIPES; p += wcslen(p) + 1) {
            if (!ours(p) || !in_box(p, box)) continue;
            HANDLE h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
            if (h != INVALID_HANDLE_VALUE) out[n++] = h;
        }
    }
    free(all);
    return n;
}
#endif

static bool hear(Pipe *p) { return ReadFile(p->h, p->in, sizeof p->in, NULL, &p->o) || GetLastError() == ERROR_IO_PENDING; }
static void hang_up(Pipe *p, size_t *n) {
    for (size_t i = 0; i < *n; i++) {
        DWORD got;
        (void)CancelIoEx(p[i].h, NULL);
        (void)GetOverlappedResult(p[i].h, &p[i].o, &got, TRUE); // Until then Windows may still write to `in`.
        (void)CloseHandle(p[i].h);
        (void)CloseHandle(p[i].o.hEvent);
    }
    *n = 0;
}
static bool call(const GUID *box, Pipe p[PIPES], size_t *n) {
    HANDLE h[PIPES];
    size_t found = find(box, h);
    bool ok = found > 0;
    for (size_t i = 0; i < found; i++) {
        HANDLE e = CreateEventW(NULL, TRUE, FALSE, NULL);
        p[*n] = (Pipe){ .h = h[i], .o.hEvent = e };
        if (e && hear(&p[*n])) { ++*n; continue; }
        if (e) (void)CloseHandle(e);
        (void)CloseHandle(h[i]);
        ok = false;
    }
    if (!ok) hang_up(p, n);
    return ok;
}
// Only one of the pipes takes this kind of message; the others refuse it without passing it on.
static bool say(Pipe *p, size_t n, int to) {
    uint8_t out[REPORT];
    size_t len = aorta_dial_say(to, out, sizeof out);
    bool sent = false;
    HANDLE e = len ? CreateEventW(NULL, TRUE, FALSE, NULL) : NULL;
    for (size_t i = 0; e && i < n && !sent; i++) {
        OVERLAPPED o = { .hEvent = e };
        DWORD got = 0;
        sent = WriteFile(p[i].h, out, (DWORD)len, NULL, &o) || GetLastError() == ERROR_IO_PENDING;
        if (!sent) continue;
        sent = GetOverlappedResultEx(p[i].h, &o, &got, WRITE_MS, FALSE);
        if (!sent) { (void)CancelIoEx(p[i].h, &o); (void)GetOverlappedResult(p[i].h, &o, &got, TRUE); }
    }
    if (e) (void)CloseHandle(e);
    return sent;
}

// Says what the volume is, unless the sound has moved to another device meanwhile.
static void tell(const GUID *box, int level) {
    AcquireSRWLockExclusive(&g_mu);
    bool fits = same(box, &g_box), news = fits && level != g_level, turned = news && (g_level < 0) != (level < 0);
    if (news) { g_level = level; g_volume = aorta_dial_volume(level); }
    if (news && level < 0) g_set = -1;
    ReleaseSRWLockExclusive(&g_mu);
    if (news) bar_sound_news();
    if (turned) bar_desk_prefs();                 // The volume keys are ours now, or no longer.
}

static DWORD WINAPI run(void *arg) {
    static Pipe p[PIPES];
    size_t n = 0;
    GUID at = { 0 };
    int tries = 0, asked = 0, old = 0;            // old: answers under way from before the last change
    bool known = false;
    (void)arg;
    for (;;) {
        AcquireSRWLockExclusive(&g_mu);
        GUID want = g_box;
        int set = g_set;
        bool ask = g_ask;
        g_set = -1;
        g_ask = false;
        known = known && g_level >= 0;            // Forgotten if the sound went elsewhere, even if it is back already.
        ReleaseSRWLockExclusive(&g_mu);
        bool ok = true;
        if (!same(&want, &at)) { hang_up(p, &n); at = want; tries = 0; }
        if (n == 0 && !none(&at) && (tries < TRIES || ask)) {
            tries++;
            known = false;
            asked = old = 0;
            ask = call(&at, p, &n);
            set = -1;
        }
        if (n && set >= 0 && known) { ok = say(p, n, set); old = asked; }
        if (n && ok && ask) { ok = say(p, n, -1); asked += ok; }

        HANDLE on[PIPES + 1] = { g_wake };
        for (size_t i = 0; i < n; i++) on[i + 1] = p[i].o.hEvent;
        DWORD wait = none(&at) ? INFINITE : n == 0 ? (tries < TRIES ? RETRY_MS : INFINITE) : known ? INFINITE : ANSWER_MS;
        DWORD r = ok ? WaitForMultipleObjects((DWORD)n + 1, on, FALSE, wait) : WAIT_FAILED;
        if (r == WAIT_TIMEOUT && n) ok = false;   // No answer: not a base station as we know it, or it is asleep.
        for (size_t i = 0; i < n && ok; i++) {
            DWORD got = 0;
            if (WaitForSingleObject(p[i].o.hEvent, 0) != WAIT_OBJECT_0) continue;
            ok = GetOverlappedResult(p[i].h, &p[i].o, &got, FALSE);
            if (!ok) break;
            int level = aorta_dial_heard(p[i].in, got);
            bool answer = level >= 0 && p[i].in[0] != 7, stale = false;
            if (answer) { stale = old > 0; old -= stale; asked -= asked > 0; }
            if (level >= 0 && !stale) {
                AcquireSRWLockShared(&g_mu);
                bool moving = g_set >= 0;         // About to change: that is the newer word.
                ReleaseSRWLockShared(&g_mu);
                if (!moving) tell(&at, level);
                known = true;
                tries = 0;
            }
            (void)ResetEvent(p[i].o.hEvent);
            ok = hear(&p[i]);
        }
        if (!ok) {
            hang_up(p, &n);
            known = false;
            tell(&at, -1);
            (void)WaitForSingleObject(g_wake, tries < TRIES ? RETRY_MS : 0);
        }
    }
}

// `box`: the device the sound comes out of, if Windows can't set its volume, or NULL.
void bar_dial_use(const GUID *box) {
    GUID next = { 0 };
    if (box) next = *box;
    if (!g_wake) {
        if (!box) return;
        g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE t = g_wake ? CreateThread(NULL, 128 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
        if (!t) return;
        (void)CloseHandle(t);
    }
    AcquireSRWLockExclusive(&g_mu);
    bool other = !same(&next, &g_box), had = other && g_level >= 0;
    if (other) { g_box = next; g_level = g_set = -1; }
    if (g_level < 0 && box) g_ask = true;         // Also when something was plugged in: perhaps it answers now.
    ReleaseSRWLockExclusive(&g_mu);
    if (had) bar_desk_prefs();
    (void)SetEvent(g_wake);
}
bool bar_dial_volume(float *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = g_level >= 0;
    if (ok) *out = g_volume;
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
// `by` steps louder than now, or with none to `v`. False: there is nothing here to turn.
static bool turn(float v, int by) {
    AcquireSRWLockExclusive(&g_mu);
    bool ok = g_level >= 0;
    int to = by ? g_level - by : aorta_dial_at(v);
    if (ok && by) { to = to < 0 ? 0 : to; v = aorta_dial_volume(to); to = aorta_dial_at(v); }
    if (ok) { if (to != g_level) g_set = to; g_level = to; g_volume = v; }
    ReleaseSRWLockExclusive(&g_mu);
    if (ok) (void)SetEvent(g_wake);
    return ok;
}
// Asks again: in case something was turned without being told.
void bar_dial_look(void) {
    AcquireSRWLockExclusive(&g_mu);
    bool any = !none(&g_box);
    g_ask = any;
    ReleaseSRWLockExclusive(&g_mu);
    if (any) (void)SetEvent(g_wake);
}
bool bar_dial_set(float v) { return turn(v, 0); }
bool bar_dial_step(int by) { return by != 0 && turn(0, by); }
