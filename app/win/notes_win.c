// The notifications Windows keeps, for the panel behind the bell. Which there are comes from the official listener,
// what they say from the list Windows itself keeps: the official way to the words brings some builds of Windows 11
// down. The rules come from Smooth (GPL-3.0): crates/platform/src/notify.rs, sqlite.rs and crates/core/src/toast.rs.
// How an app hears of a press is in ears_win.c, and what the XML means in toast.blood.
// Nothing here is ever written down, and only the app a notification is from is told anything.
#include "bar_win.h"
#include <roapi.h>
#include <winstring.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <propkey.h>
#include <appmodel.h>
#include <notificationactivationcallback.h>
#include <stdio.h>

enum { MAX_NOTES = 40, MAX_GONE = 256, LOOK_MS = 1000, WM_REMOVE = WM_APP + 1, WM_REMOVE_ALL };

// ---- The listener, as far as it is needed ----

typedef struct Any { void **v; } Any;             // Slots 0 to 2 are IUnknown, 3 to 5 IInspectable
#define CALL(o, slot, ...) (((HRESULT (STDMETHODCALLTYPE *)(void *, ##__VA_ARGS__))(o)->v[slot]))
static const GUID k_statics = { 0xff6123cf, 0x4386, 0x4aa3, { 0xb7, 0x3d, 0xb8, 0x04, 0xe5, 0xb6, 0x3b, 0x23 } };
static const GUID k_async = { 0x00000036, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

static HRESULT request_access(Any *l, Any **op) { return CALL(l, 6, Any **)(l, op); }
static bool allowed(Any *l) { int32_t s = 0; return SUCCEEDED(CALL(l, 7, int32_t *)(l, &s)) && s == 1; }
static HRESULT all_notes(Any *l, Any **op) { return CALL(l, 10, uint32_t, Any **)(l, 1u, op); }  // Toasts
static void clear_notes(Any *l) { (void)CALL(l, 12)(l); }
static void remove_note(Any *l, uint32_t id) { (void)CALL(l, 13, uint32_t)(l, id); }

static bool finished(Any *op, DWORD most) {
    Any *info = NULL;
    int32_t status = 0;
    if (FAILED(CALL(op, 0, const GUID *, void **)(op, &k_async, (void **)&info)) || !info) return false;
    ULONGLONG from = GetTickCount64();
    while (SUCCEEDED(CALL(info, 7, int32_t *)(info, &status)) && status == 0 && GetTickCount64() - from < most) {
        MSG m;
        (void)MsgWaitForMultipleObjects(0, NULL, FALSE, 5, QS_SENDMESSAGE);
        (void)PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    bar_drop(info);
    return status == 1;
}

// ---- The list ----

typedef struct Note {
    BarNote pub;
    int64_t at;
    wchar_t app[256];
    bool heard;                                   // `ear` is the part of the app that hears about clicks and answers
    GUID ear;
    uint32_t open, how[3];                        // A_APP or A_LINK, what a click does and its buttons do
    char launch[1024], args[3][1024], field[128], send[1024];
    uint8_t *px;
    char picture[520];                            // Where the app keeps the one of who wrote
    bool round;
} Note;
static SRWLOCK g_mu = SRWLOCK_INIT;
static Note g_notes[MAX_NOTES];
static uint32_t g_n;
static volatile LONG g_rev;
static DWORD g_thread;

typedef int (WINAPI *Open)(const char *, void **, int, const char *);
typedef int (WINAPI *Close)(void *);
typedef int (WINAPI *Prepare)(void *, const char *, int, void **, const char **);
typedef int (WINAPI *Bind)(void *, int, int64_t);
typedef int (WINAPI *Step)(void *);
typedef const void *(WINAPI *Blob)(void *, int);
typedef int (WINAPI *Bytes)(void *, int);
typedef int64_t (WINAPI *Int)(void *, int);
static struct { Open open; Close close, finalize; Prepare prepare; Bind bind; Step step; Blob blob; Bytes bytes; Int num; } q;

static bool sqlite(void) {
    if (q.open) return true;
    HMODULE m = LoadLibraryExW(L"winsqlite3.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return false;
    q.close = (Close)(void *)GetProcAddress(m, "sqlite3_close");
    q.finalize = (Close)(void *)GetProcAddress(m, "sqlite3_finalize");
    q.prepare = (Prepare)(void *)GetProcAddress(m, "sqlite3_prepare_v2");
    q.bind = (Bind)(void *)GetProcAddress(m, "sqlite3_bind_int64");
    q.step = (Step)(void *)GetProcAddress(m, "sqlite3_step");
    q.blob = (Blob)(void *)GetProcAddress(m, "sqlite3_column_blob");
    q.bytes = (Bytes)(void *)GetProcAddress(m, "sqlite3_column_bytes");
    q.num = (Int)(void *)GetProcAddress(m, "sqlite3_column_int64");
    if (q.close && q.finalize && q.prepare && q.bind && q.step && q.blob && q.bytes && q.num) q.open = (Open)(void *)GetProcAddress(m, "sqlite3_open_v2");
    return q.open != NULL;
}

// ---- Reading ----

// A test has a list of its own.
static bool pretend(void) { return GetEnvironmentVariableW(L"AORTA_NOTES", NULL, 0) != 0; }
static bool place(const wchar_t *file, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"AORTA_NOTES", dir, MAX_PATH);
    if (n) return n < MAX_PATH - 64 && swprintf_s(out, MAX_PATH, L"%s\\%s", dir, file) > 0;
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    return n && n < MAX_PATH - 64 && swprintf_s(out, MAX_PATH, L"%s\\Microsoft\\Windows\\Notifications\\%s", dir, file) > 0;
}
// Changes whenever a notification comes or goes. The folder lags behind; only an open file tells its real time.
// Opening costs far more than asking, so both stay open (which keeps nobody from anything) for a minute at a time.
static uint64_t stamp(void) {
    static const wchar_t *const k[] = { L"wpndatabase.db", L"wpndatabase.db-wal" };
    static HANDLE file[2];
    static uint32_t turn;
    uint64_t x = 1;
    bool fresh = turn++ % 60 == 0;
    for (int i = 0; i < 2; i++) {
        wchar_t path[MAX_PATH];
        FILETIME t = { 0 };
        FILE_STANDARD_INFO of = { 0 };
        bool have = false;
        if (file[i]) {
            if (fresh || !GetFileInformationByHandleEx(file[i], FileStandardInfo, &of, sizeof of) || of.DeletePending) { (void)CloseHandle(file[i]); file[i] = NULL; }
            else have = true;
        }
        if (!file[i] && place(k[i], path)) {
            file[i] = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
            if (file[i] == INVALID_HANDLE_VALUE) file[i] = NULL;
        }
        if (file[i]) {
            (void)GetFileTime(file[i], NULL, NULL, &t);
            if (!have) (void)GetFileInformationByHandleEx(file[i], FileStandardInfo, &of, sizeof of);
        }
        x = (x ^ t.dwLowDateTime) * 1099511628211uLL;
        x = (x ^ t.dwHighDateTime ^ (uint64_t)of.EndOfFile.QuadPart << 16) * 1099511628211uLL;
    }
    return x;
}

static void app_name(const wchar_t *id, char *out, int cap) {
    wchar_t key[320], name[128] = L"";
    DWORD n = sizeof name;
    out[0] = 0;
    if (swprintf_s(key, 320, L"Software\\Classes\\AppUserModelId\\%s", id) > 0
        && (RegGetValueW(HKEY_CURRENT_USER, key, L"DisplayName", RRF_RT_REG_SZ, NULL, name, &n) == 0
            || (n = sizeof name, RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DisplayName", RRF_RT_REG_SZ, NULL, name, &n) == 0))
        && name[0] && (name[0] != L'@' || SUCCEEDED(SHLoadIndirectString(name, name, 128, NULL))) && _wcsnicmp(name, L"ms-resource:", 12) != 0)
        (void)WideCharToMultiByte(CP_UTF8, 0, name, -1, out, cap, NULL, NULL);
    if (!out[0]) bar_name_of(id, out, cap);
    if (!out[0]) (void)strcpy_s(out, (size_t)cap, "Windows");
    out[cap - 1] = 0;
}

// The words of one notification. False when it isn't written down yet, or says nothing.
static bool read_note(void *db, uint32_t id, Note *o) {
    void *st = NULL;
    bool ok = false;
    if (q.prepare(db, "SELECT n.Payload, h.PrimaryId, n.ArrivalTime FROM Notification n JOIN NotificationHandler h ON h.RecordId = n.HandlerId WHERE n.Id = ?1 ORDER BY n.ArrivalTime DESC LIMIT 1", -1, &st, NULL) != 0) return false;
    (void)q.bind(st, 1, id);
    if (q.step(st) == 100) {
        static BarToast t;                        // For the one thread that reads
        const uint8_t *xml = q.blob(st, 0);
        size_t len = (size_t)q.bytes(st, 0);
        const char *who;
        memset(&t, 0, sizeof t);
        if (xml && len) aorta_toast(xml, len, &t);
        who = q.blob(st, 1);
        int n = q.bytes(st, 1);
        if (who && n > 0 && n < 255) o->app[MultiByteToWideChar(CP_UTF8, 0, who, n, o->app, 255)] = 0;
        o->at = q.num(st, 2);
        o->pub.id = id;
        // Finding out takes a moment, so only for a notification that has something to say to its app.
        bool talks = (t.flags & T_REPLY) || (t.open == A_APP && t.launch[0]);
        for (uint32_t i = 0; i < t.count; i++) talks |= t.how[i] == A_APP;
        o->heard = talks && bar_ear(o->app, &o->ear);
        memcpy(o->pub.title, t.title, sizeof t.title);
        memcpy(o->pub.body, t.body, sizeof t.body);
        memcpy(o->pub.hint, t.hint, sizeof t.hint);
        memcpy(o->picture, t.picture, sizeof t.picture);
        o->round = t.round != 0 || StrStrIW(o->app, L"discord");
        memcpy(o->launch, t.launch, sizeof t.launch);
        memcpy(o->field, t.field, sizeof t.field);
        memcpy(o->send, t.send, sizeof t.send);
        o->open = t.open == A_LINK || (t.open == A_APP && t.launch[0] && o->heard) ? t.open : 0;
        // Nobody would hear about the rest.
        o->pub.flags = o->heard ? t.flags : t.flags & ~(uint32_t)T_REPLY;
        for (uint32_t i = 0; i < t.count && i < 3; i++) if (t.how[i] == A_LINK || o->heard) {
            uint32_t k = o->pub.count++;
            o->how[k] = t.how[i];
            memcpy(o->pub.labels[k], t.labels[i], sizeof t.labels[i]);
            memcpy(o->args[k], t.args[i], sizeof t.args[i]);
        }
        ok = o->pub.title[0] || o->pub.body[0];
    }
    (void)q.finalize(st);
    return ok;
}

// Where a picture is, if that is on a drive of this PC: asking a server for it would tell that server who asks.
static bool path_of(const Note *n, wchar_t out[MAX_PATH]) {
    wchar_t t[520], dir[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, n->picture, -1, t, ARRAYSIZE(t))) return false;
    static const wchar_t k_data[] = L"ms-appdata:///";
    size_t k = ARRAYSIZE(k_data) - 1;
    if (_wcsnicmp(t, k_data, k) == 0) {           // The app's own folder: its name is the id up to the '!'.
        bool local = _wcsnicmp(t + k, L"local/", 6) == 0;
        size_t family = wcscspn(n->app, L"!");
        if ((!local && _wcsnicmp(t + k, L"temp/", 5) != 0) || !n->app[family] || wcspbrk(n->app, L"\\/:") || wcsstr(t, L"..")) return false;
        DWORD got = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
        if (!got || got >= MAX_PATH || _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\Packages\\%.*s\\%s\\%s", dir, (int)family, n->app, local ? L"LocalState" : L"TempState", t + k + (local ? 6 : 5)) < 0) return false;
        if (FAILED(UrlUnescapeW(out, NULL, NULL, URL_UNESCAPE_INPLACE))) return false;
        for (wchar_t *c = out; *c; c++) if (*c == L'/') *c = L'\\';
    } else if (_wcsnicmp(t, L"file:", 5) == 0) {
        DWORD len = MAX_PATH;
        if (FAILED(PathCreateFromUrlW(t, out, &len, 0))) return false;
    } else if (wcscpy_s(out, MAX_PATH, wcslen(t) < MAX_PATH ? t : L"") != 0) return false;
    wchar_t root[4] = { out[0], L':', L'\\', 0 };
    UINT kind = iswalpha(out[0]) && out[1] == L':' && (out[2] == L'\\' || out[2] == L'/') ? GetDriveTypeW(root) : DRIVE_UNKNOWN;
    return kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE || kind == DRIVE_RAMDISK;
}
static uint8_t *picture_of(const Note *n, uint32_t *side) {
    enum { BIG = 4 << 20 };
    wchar_t path[MAX_PATH];
    LARGE_INTEGER size;
    DWORD got = 0;
    UINT dpi = GetDpiForSystem();
    uint8_t *file = NULL, *px = NULL;
    if (!n->picture[0] || !path_of(n, path)) return NULL;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    *side = min(64u, (uint32_t)MulDiv(28, (int)(dpi ? dpi : 96), 96));
    if (GetFileType(f) == FILE_TYPE_DISK && GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart <= BIG && (file = malloc((size_t)size.QuadPart)) != NULL
        && ReadFile(f, file, (DWORD)size.QuadPart, &got, NULL) && got == size.QuadPart) px = bar_square(file, got, *side);
    if (px && n->round) bar_circle(px, *side);
    free(file);
    (void)CloseHandle(f);
    return px;
}

static void *open_list(void) {
    wchar_t path[MAX_PATH];
    char name[MAX_PATH * 3];
    void *db = NULL;
    if (!sqlite() || !place(L"wpndatabase.db", path) || !WideCharToMultiByte(CP_UTF8, 0, path, -1, name, sizeof name, NULL, NULL)) return NULL;
    if (q.open(name, &db, 1, NULL) == 0) return db; // To read only
    if (db) (void)q.close(db);
    return NULL;
}
// Asking the listener writes to the files as well, and so does every other program that asks it. This is what tells
// whether one came or went. 0: can't tell.
static uint64_t sum(void) {
    void *db = open_list(), *st = NULL;
    uint64_t x = 0;
    if (!db) return 0;
    if (q.prepare(db, "SELECT COUNT(*), MAX(Id), MAX(ArrivalTime) FROM Notification", -1, &st, NULL) == 0) {
        if (q.step(st) == 100) for (int i = 0; i < 3; i++) x = (x ^ (uint64_t)q.num(st, i) ^ 0x9e3779b97f4a7c15uLL) * 1099511628211uLL;
        (void)q.finalize(st);
    }
    (void)q.close(db);
    return x;
}

static uint32_t g_gone[MAX_GONE];                 // Removed here, but Windows keeps listing some of them.
static uint32_t g_gone_n;
static bool is_gone(uint32_t id) { for (uint32_t i = 0; i < g_gone_n; i++) if (g_gone[i] == id) return true; return false; }
static void add_gone(uint32_t id) { if (!is_gone(id) && g_gone_n < MAX_GONE) g_gone[g_gone_n++] = id; }

static int newest_first(const void *a, const void *b) {
    int64_t x = ((const Note *)a)->at, y = ((const Note *)b)->at;
    return x < y ? 1 : x > y ? -1 : 0;
}

// False when it has to be tried again.
static bool look(Any *l, uint32_t *ids, uint32_t *count) {
    Any *op = NULL, *list = NULL;
    uint32_t n = 0;
    if (FAILED(all_notes(l, &op)) || !op) return false;
    bool ok = finished(op, 5000) && SUCCEEDED(CALL(op, 8, Any **)(op, &list)) && list && SUCCEEDED(CALL(list, 7, uint32_t *)(list, &n));
    *count = 0;
    for (uint32_t i = 0; ok && i < n && *count < MAX_GONE; i++) {
        Any *one = NULL;
        uint32_t id = 0;
        if (SUCCEEDED(CALL(list, 6, uint32_t, Any **)(list, i, &one)) && one && SUCCEEDED(CALL(one, 8, uint32_t *)(one, &id))) ids[(*count)++] = id;
        bar_drop(one);
    }
    bar_drop(list);
    bar_drop(op);
    return ok;
}

// The same from the list of a test.
static bool look_there(uint32_t *ids, uint32_t *count) {
    void *db = open_list(), *st = NULL;
    *count = 0;
    if (!db) return false;
    bool ok = q.prepare(db, "SELECT Id FROM Notification", -1, &st, NULL) == 0;
    while (ok && *count < MAX_GONE && q.step(st) == 100) ids[(*count)++] = (uint32_t)q.num(st, 0);
    if (st) (void)q.finalize(st);
    (void)q.close(db);
    return ok;
}

static bool refresh(const uint32_t *ids, uint32_t count) {
    uint32_t cap = count < MAX_NOTES ? count : MAX_NOTES;
    Note *next = cap ? calloc(cap, sizeof *next) : NULL;
    if (cap && !next) return false;
    // Once Windows forgets one so do we: a later one may get its number.
    uint32_t kept = 0;
    for (uint32_t i = 0; i < g_gone_n; i++) for (uint32_t k = 0; k < count; k++) if (ids[k] == g_gone[i]) { g_gone[kept++] = g_gone[i]; break; }
    g_gone_n = kept;
    uint32_t n = 0, missing = 0;
    void *db = open_list();
    if (!db) { free(next); return false; }
    for (uint32_t i = 0; i < count && n < cap; i++) {
        if (is_gone(ids[i])) continue;
        memset(&next[n], 0, sizeof next[n]);
        if (read_note(db, ids[i], &next[n])) n++; else missing++;
    }
    (void)q.close(db);
    if (n > 1) qsort(next, n, sizeof *next, newest_first);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t from = MAX_NOTES;
        for (uint32_t k = 0; k < i && from == MAX_NOTES; k++) if (_wcsicmp(next[k].app, next[i].app) == 0) from = k;
        if (from < i) {
            memcpy(next[i].pub.app, next[from].pub.app, sizeof next[i].pub.app);
            next[i].pub.side = next[from].pub.side;
            if (next[from].px) {
                size_t len = (size_t)next[from].pub.side * next[from].pub.side * 4u;
                if ((next[i].px = malloc(len)) != NULL) memcpy(next[i].px, next[from].px, len); else next[i].pub.side = 0;
            }
        } else {
            uint32_t side = 0;
            app_name(next[i].app, next[i].pub.app, sizeof next[i].pub.app);
            next[i].px = picture_of(&next[i], &side);
            if (!next[i].px) next[i].px = bar_icon_of(next[i].app, &side);
            next[i].pub.side = next[i].px ? side : 0;
        }
    }
    AcquireSRWLockExclusive(&g_mu);
    static bool told;                             // The bell shows up with the first answer, even an empty one.
    bool same = told && n == g_n;
    told = true;
    for (uint32_t i = 0; same && i < n; i++) same = next[i].pub.id == g_notes[i].pub.id && strcmp(next[i].pub.title, g_notes[i].pub.title) == 0 && strcmp(next[i].pub.body, g_notes[i].pub.body) == 0;
    if (!same) {
        for (uint32_t i = 0; i < g_n; i++) free(g_notes[i].px);
        memcpy(g_notes, next, n * sizeof *next);
        g_n = n;
        (void)InterlockedIncrement(&g_rev);
    }
    ReleaseSRWLockExclusive(&g_mu);
    if (same) for (uint32_t i = 0; i < n; i++) free(next[i].px);
    else bar_changed();
    free(next);
    return missing == 0;
}

static volatile LONG g_there;
bool bar_notes_there(void) { return g_there != 0; }

static DWORD WINAPI run(void *arg) {
    static uint32_t ids[MAX_GONE];
    (void)arg;
    (void)RoInitialize(RO_INIT_SINGLETHREADED);
    HSTRING_HEADER hd;
    HSTRING name = NULL;
    static const wchar_t k_class[] = L"Windows.UI.Notifications.Management.UserNotificationListener";
    Any *st = NULL, *l = NULL, *op = NULL;
    (void)WindowsCreateStringReference(k_class, ARRAYSIZE(k_class) - 1, &hd, &name);
    bool fake = pretend();
    if (!fake && (FAILED(RoGetActivationFactory(name, &k_statics, (void **)&st)) || FAILED(CALL(st, 6, Any **)(st, &l)) || !l)) return 1;
    bar_drop(st);
    // Windows asks the user the first time, or says no by itself. Settings, Privacy, Notifications changes it.
    if (!fake && !allowed(l) && SUCCEEDED(request_access(l, &op)) && op) { (void)finished(op, 60000); bar_drop(op); }
    uint64_t seen = 0, told = 0;
    uint32_t count = 0, late = 0;
    for (;;) {
        uint64_t now = stamp();
        if (now != seen || late) {
            uint64_t is = sum();
            seen = now;
            if ((is != told || is == 0 || late) && (fake || allowed(l))) {
                // One that isn't written down yet is there the next time. If it never is, that is that.
                late = (fake ? look_there(ids, &count) : look(l, ids, &count)) && refresh(ids, count) ? 0 : late < 5 ? late + 1 : 0;
                told = is;
                if (!late && !InterlockedExchange(&g_there, 1)) bar_desk_prefs();
            }
        }
        (void)MsgWaitForMultipleObjects(0, NULL, FALSE, LOOK_MS, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.hwnd) { (void)DispatchMessageW(&m); continue; }
            if (m.message == WM_REMOVE) { if (!fake) remove_note(l, (uint32_t)m.wParam); add_gone((uint32_t)m.wParam); (void)refresh(ids, count); }
            if (m.message == WM_REMOVE_ALL) { if (!fake) clear_notes(l); for (uint32_t i = 0; i < count; i++) add_gone(ids[i]); (void)refresh(ids, count); }
        }
    }
}

void bar_notes_start(void) {
    HANDLE t = CreateThread(NULL, 512 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_thread);
    if (t) (void)CloseHandle(t);
}

// ---- For the Blood side ----

uint32_t bar_note_rev(void) { return (uint32_t)g_rev; }
uint32_t bar_note_at(uint64_t i, BarNote *out) {
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_n;
    if (ok) {
        *out = g_notes[i].pub;
        int64_t ago = (((int64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) - g_notes[i].at) / 600000000;
        out->minutes = ago < 0 ? 0 : ago > 1000000 ? 1000000 : (uint32_t)ago;
    }
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
size_t bar_note_pixels(uint32_t id, uint8_t *out, size_t cap) {
    size_t n = 0;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; i < g_n; i++) if (g_notes[i].pub.id == id && g_notes[i].px) {
        n = (size_t)g_notes[i].pub.side * g_notes[i].pub.side * 4u;
        if (n <= cap) memcpy(out, g_notes[i].px, n); else n = 0;
    }
    ReleaseSRWLockShared(&g_mu);
    return n;
}
// ---- What a press does ----

// How the last answer went. Same numbers as in notes.blood.
enum { SENT_NOT, SENT_BUSY, SENT, SENT_FAILED };
static volatile LONG g_sent;
// D_OPEN: brings the app up. D_LINK: `args` is an address. D_TELL: `args` is for the part of the app that hears about it.
enum { D_NONE, D_OPEN, D_LINK, D_TELL };
typedef struct Deed { uint32_t id, kind; bool answer; GUID ear; wchar_t app[256], args[1024], field[128], text[]; } Deed;

static void sent(LONG how) { (void)InterlockedExchange(&g_sent, how); bar_changed(); }
static void take_away(uint32_t id) { (void)PostThreadMessageW(g_thread, WM_REMOVE, id, 0); }
static DWORD WINAPI tell(void *arg) {
    Deed *d = arg;
    bool heard = bar_ear_tell(&d->ear, d->app, d->args, d->answer ? d->field : NULL, d->text);
    if (d->answer) sent(heard ? SENT : SENT_FAILED); // Then it stays with the user, who has typed it.
    else if (!heard) bar_open(d->app, false);
    if (heard || !d->answer) take_away(d->id);
    free(d);
    return 0;
}
static void as_deed(Deed *d, const Note *n, uint32_t how, const char *args) {
    (void)wcscpy_s(d->app, ARRAYSIZE(d->app), n->app);
    d->ear = n->ear;
    d->kind = how == A_LINK ? D_LINK : how == A_APP ? D_TELL : D_NONE;
    if (!MultiByteToWideChar(CP_UTF8, 0, args, -1, d->args, ARRAYSIZE(d->args))) d->args[0] = 0;
    if (!MultiByteToWideChar(CP_UTF8, 0, n->field, -1, d->field, ARRAYSIZE(d->field))) d->field[0] = 0;
}
// 0: open where it leads, or the app that sent it. 1: remove it. 2: remove all. 10 and up: press its button. 20: answer with `text`.
void bar_note_do(uint32_t id, uint32_t what, const uint8_t *text, size_t len) {
    enum { REMOVE = 1, REMOVE_ALL = 2, BUTTON = 10, ANSWER = 20, LONGEST = 8000 };
    if (what == REMOVE) { take_away(id); return; }
    if (what == REMOVE_ALL) { (void)PostThreadMessageW(g_thread, WM_REMOVE_ALL, 0, 0); return; }
    bool answer = what == ANSWER;
    Deed *d = len <= LONGEST ? calloc(1, sizeof *d + (len + 1) * sizeof(wchar_t)) : NULL;
    if (!d) { if (answer) sent(SENT_FAILED); return; }
    d->id = id;
    d->answer = answer;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; i < g_n; i++) {
        const Note *n = &g_notes[i];
        uint32_t k = what - BUTTON;
        if (n->pub.id != id) continue;
        if (answer) { if (n->pub.flags & T_REPLY) as_deed(d, n, A_APP, n->send); }
        else if (what >= BUTTON) { if (k < n->pub.count) as_deed(d, n, n->how[k], n->args[k]); }
        else { as_deed(d, n, n->open, n->launch); if (d->kind == D_NONE) d->kind = D_OPEN; }
    }
    ReleaseSRWLockShared(&g_mu);
    if (answer && (!len || !MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, d->text, (int)len))) d->kind = D_NONE;
    if (d->kind == D_NONE) { if (answer) sent(SENT_FAILED); free(d); return; }
    char note[2100];                              // In a test it is only written down.
    int n = d->kind == D_TELL ? _snprintf_s(note, sizeof note, _TRUNCATE, "%ls %ls %ls=%ls", d->app, d->args, answer ? d->field : L"", d->text) : _snprintf_s(note, sizeof note, _TRUNCATE, "%ls", d->kind == D_LINK ? d->args : d->app);
    if (bar_noted(answer ? "answer" : what ? "button" : "open", (const uint8_t *)note, n < 0 ? strlen(note) : (size_t)n)) { if (answer) sent(SENT); }
    else if (d->kind == D_TELL) {
        if (answer) (void)InterlockedExchange(&g_sent, SENT_BUSY);
        (void)AllowSetForegroundWindow(ASFW_ANY);
        if (bar_spawn(tell, d, 512)) return;      // The rest is up to it.
        if (answer) sent(SENT_FAILED);
        free(d);
        return;
    } else bar_open(d->kind == D_LINK ? d->args : d->app, d->kind == D_LINK);
    take_away(id);
    free(d);
}
// How the last answer went, or 0 once it has been asked.
uint32_t bar_note_sent(void) {
    LONG s = g_sent;
    return (uint32_t)(s == SENT || s == SENT_FAILED ? InterlockedCompareExchange(&g_sent, SENT_NOT, s) : s);
}

// 0: a new one may be shown. 1: the user has turned on do not disturb. 2: Windows' notifications are switched off, so there never is one.
// Windows has no official way to ask; this is the note its own parts leave for each other.
uint32_t bar_quiet(void) {
    typedef LONG (NTAPI *Query)(const uint64_t *, const void *, const void *, ULONG *, void *, ULONG *);
    static const uint64_t k_profile = 0x0D83063EA3BF1C75uLL;
    HMODULE m = GetModuleHandleW(L"ntdll.dll");
    Query q_state = m ? (Query)(void *)GetProcAddress(m, "NtQueryWnfStateData") : NULL;
    ULONG turn = 0, n = sizeof(uint32_t);
    uint32_t v = 0;
    DWORD on = 1, len = sizeof on;
    wchar_t test[4];
    if (pretend()) return GetEnvironmentVariableW(L"AORTA_NOTES", test, 4) == 3 && wcscmp(test, L"off") == 0 ? 2 : 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications", L"ToastEnabled", RRF_RT_REG_DWORD, NULL, &on, &len) == ERROR_SUCCESS && on == 0) return 2;
    return !bar_hushed() && q_state && q_state(&k_profile, NULL, NULL, &turn, &v, &n) >= 0 && n == sizeof v && v != 0;
}
