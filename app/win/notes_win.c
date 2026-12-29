// The notifications Windows keeps, for the panel behind the bell. Which there are comes from the official listener,
// what they say from the list Windows itself keeps: the official way to the words brings some builds of Windows 11
// down. The rules come from Smooth (GPL-3.0): crates/platform/src/notify.rs, sqlite.rs and crates/core/src/toast.rs.
// Nothing here is ever written down or sent.
#include "bar_win.h"
#include <roapi.h>
#include <winstring.h>
#include <shlwapi.h>
#include <ctype.h>
#include <stdio.h>

enum { MAX_NOTES = 40, MAX_GONE = 256, LOOK_MS = 1000, WM_REMOVE = WM_APP + 1, WM_REMOVE_ALL };

// ---- The listener, as far as it is needed ----

typedef struct Any { void **v; } Any;             // Slots 0 to 2 are IUnknown, 3 to 5 IInspectable
#define CALL(o, slot, ...) (((HRESULT (STDMETHODCALLTYPE *)(void *, ##__VA_ARGS__))(o)->v[slot]))
static const GUID k_statics = { 0xff6123cf, 0x4386, 0x4aa3, { 0xb7, 0x3d, 0xb8, 0x04, 0xe5, 0xb6, 0x3b, 0x23 } };
static const GUID k_async = { 0x00000036, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static void drop(Any *o) { if (o) (void)((ULONG (STDMETHODCALLTYPE *)(void *))o->v[2])(o); }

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
    drop(info);
    return status == 1;
}

// ---- The list ----

typedef struct Note { BarNote pub; int64_t at; wchar_t app[256]; char link[512]; uint8_t *px; } Note;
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

// ---- What a notification says, from its XML ----

static const char *find(const char *from, const char *end, const char *what) {
    size_t n = strlen(what);
    for (const char *p = from; p + n <= end; p++) if (memcmp(p, what, n) == 0) return p;
    return NULL;
}
// A '>' inside of quotes does not end a tag.
static const char *end_of_tag(const char *p, const char *end) {
    char quote = 0;
    for (; p < end; p++) {
        if (quote) { if (*p == quote) quote = 0; }
        else if (*p == '>') return p;
        else if (*p == '"' || *p == '\'') quote = *p;
    }
    return NULL;
}
static size_t put(uint32_t c, char *o) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xc0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xe0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
    o[0] = (char)(0xf0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63));
    return 4;
}
// Adds text with its entities resolved and every run of white space as one space. Cuts whole characters only.
static void plain(const char *p, const char *end, char *out, size_t cap) {
    size_t n = strlen(out);
    static const struct { const char *name; char c; } k[] = { { "&quot;", '"' }, { "&apos;", '\'' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' } };
    while (p < end) {
        char one[4];
        size_t len = 1, used = 1;
        one[0] = *p;
        if (*p == '&') {
            for (size_t i = 0; i < 5; i++) { size_t l = strlen(k[i].name); if ((size_t)(end - p) >= l && memcmp(p, k[i].name, l) == 0) { one[0] = k[i].c; used = l; } }
            if (used == 1 && end - p > 3 && p[1] == '#') {
                bool hex = p[2] == 'x' || p[2] == 'X';
                const char *d = p + (hex ? 3 : 2), *s = d;
                uint32_t c = 0;
                for (; d < end && d - s < 8 && (hex ? isxdigit((unsigned char)*d) : isdigit((unsigned char)*d)); d++)
                    c = c * (hex ? 16 : 10) + (uint32_t)(isdigit((unsigned char)*d) ? *d - '0' : (*d | 32) - 'a' + 10);
                if (d > s && d < end && *d == ';' && c > 0 && c < 0x110000 && (c < 0xd800 || c > 0xdfff)) { len = put(c, one); used = (size_t)(d + 1 - p); }
            }
        } else if ((unsigned char)*p >= 0xc0) {
            size_t want = (unsigned char)*p >= 0xf0 ? 4 : (unsigned char)*p >= 0xe0 ? 3 : 2;
            if ((size_t)(end - p) < want) return;
            memcpy(one, p, want);
            len = used = want;
        }
        if (len == 1 && (unsigned char)one[0] <= ' ') { one[0] = ' '; if (n == 0 || out[n - 1] == ' ') { p += used; continue; } }
        if (n + len + 1 > cap) return;
        memcpy(out + n, one, len);
        out[n += len] = 0;
        p += used;
    }
}
static bool attr(const char *tag, const char *end, const char *name, char *out, size_t cap) {
    size_t n = strlen(name);
    char quote = 0;
    out[0] = 0;
    for (const char *p = tag; p + n < end; p++) {
        if (quote) { if (*p == quote) quote = 0; continue; }
        if (*p == '"' || *p == '\'') { quote = *p; continue; }
        if (p == tag || (unsigned char)p[-1] > ' ' || memcmp(p, name, n) != 0) continue;
        const char *v = p + n;
        while (v < end && (unsigned char)*v <= ' ') v++;
        if (v >= end || *v != '=') continue;
        for (v++; v < end && (unsigned char)*v <= ' '; v++) {}
        if (v >= end || (*v != '"' && *v != '\'')) return false;
        const char *z = memchr(v + 1, *v, (size_t)(end - v - 1));
        if (!z) return false;
        plain(v + 1, z, out, cap);
        return true;
    }
    return false;
}
// The first text is the title, the rest the body.
static void words(const char *xml, size_t len, char *title, size_t tcap, char *body, size_t bcap) {
    const char *p = xml, *end = xml + len, *stop = find(xml, end, "</visual");
    title[0] = body[0] = 0;
    if (stop) end = stop;                         // Buttons and fields come after the visible part.
    while ((p = find(p, end, "<text")) != NULL) {
        p += 5;
        const char *z = end_of_tag(p, end);
        if (!z) return;
        bool other = z > p && (z[-1] == '/' || (unsigned char)*p > ' ');
        p = z + 1;
        if (other) continue;
        const char *e = find(p, end, "</text");
        if (!e) return;
        const char *a = p, *b = e;
        while (a < b && (unsigned char)*a <= ' ') a++;
        while (b > a && (unsigned char)b[-1] <= ' ') b--;
        bool raw = b - a >= 12 && memcmp(a, "<![CDATA[", 9) == 0 && memcmp(b - 3, "]]>", 3) == 0;
        if (raw) { a += 9; b -= 3; }
        char *to = title[0] ? body : title;
        size_t cap = title[0] ? bcap : tcap;
        if (to == body && body[0] && strlen(body) + 2 < cap && b > a) strcat_s(body, cap, " ");
        plain(a, b, to, cap);
        p = e;
    }
}
// Where a click leads, if that is an address anybody can open: no file, and nothing that starts a program by its path.
static void link_of(const char *xml, size_t len, char *out, size_t cap) {
    const char *end = xml + len, *p = find(xml, end, "<toast");
    char how[32];
    out[0] = 0;
    if (!p) return;
    p += 6;
    const char *z = end_of_tag(p, end);
    if (!z || !attr(p, z, "activationType", how, sizeof how) || _stricmp(how, "protocol") != 0 || !attr(p, z, "launch", out, cap)) { out[0] = 0; return; }
    size_t n = strcspn(out, ":");
    bool ok = out[n] == ':' && n > 1 && isalpha((unsigned char)out[0]) && _strnicmp(out, "file:", 5) != 0 && _strnicmp(out, "shell:", 6) != 0;
    for (size_t i = 0; i < n; i++) ok &= isalnum((unsigned char)out[i]) || out[i] == '+' || out[i] == '-' || out[i] == '.';
    if (!ok || strlen(out) + 1 >= cap) out[0] = 0;
}

// ---- Reading ----

static bool place(const wchar_t *file, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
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
        if (file[i] && (fresh || !GetFileInformationByHandleEx(file[i], FileStandardInfo, &of, sizeof of) || of.DeletePending)) { (void)CloseHandle(file[i]); file[i] = NULL; }
        if (!file[i] && place(k[i], path)) {
            file[i] = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
            if (file[i] == INVALID_HANDLE_VALUE) file[i] = NULL;
        }
        if (file[i]) {
            (void)GetFileTime(file[i], NULL, NULL, &t);
            (void)GetFileInformationByHandleEx(file[i], FileStandardInfo, &of, sizeof of);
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
        const char *xml = q.blob(st, 0), *who = NULL;
        size_t len = (size_t)q.bytes(st, 0);
        if (xml && len) {
            words(xml, len, o->pub.title, sizeof o->pub.title, o->pub.body, sizeof o->pub.body);
            link_of(xml, len, o->link, sizeof o->link);
        }
        who = q.blob(st, 1);
        int n = q.bytes(st, 1);
        if (who && n > 0 && n < 255) o->app[MultiByteToWideChar(CP_UTF8, 0, who, n, o->app, 255)] = 0;
        o->at = q.num(st, 2);
        o->pub.id = id;
        ok = o->pub.title[0] || o->pub.body[0];
    }
    (void)q.finalize(st);
    return ok;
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
        drop(one);
    }
    drop(list);
    drop(op);
    return ok;
}

static bool refresh(const uint32_t *ids, uint32_t count) {
    static Note next[MAX_NOTES];
    // Once Windows forgets one so do we: a later one may get its number.
    uint32_t kept = 0;
    for (uint32_t i = 0; i < g_gone_n; i++) for (uint32_t k = 0; k < count; k++) if (ids[k] == g_gone[i]) { g_gone[kept++] = g_gone[i]; break; }
    g_gone_n = kept;
    uint32_t n = 0, missing = 0;
    void *db = open_list();
    if (!db) return false;
    for (uint32_t i = 0; i < count && n < MAX_NOTES; i++) {
        if (is_gone(ids[i])) continue;
        memset(&next[n], 0, sizeof next[n]);
        if (read_note(db, ids[i], &next[n])) n++; else missing++;
    }
    (void)q.close(db);
    qsort(next, n, sizeof *next, newest_first);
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
            next[i].px = bar_icon_of(next[i].app, &side);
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
    return missing == 0;
}

static DWORD WINAPI run(void *arg) {
    static uint32_t ids[MAX_GONE];
    (void)arg;
    (void)RoInitialize(RO_INIT_SINGLETHREADED);
    HSTRING_HEADER hd;
    HSTRING name = NULL;
    static const wchar_t k_class[] = L"Windows.UI.Notifications.Management.UserNotificationListener";
    Any *st = NULL, *l = NULL, *op = NULL;
    (void)WindowsCreateStringReference(k_class, ARRAYSIZE(k_class) - 1, &hd, &name);
    if (FAILED(RoGetActivationFactory(name, &k_statics, (void **)&st)) || FAILED(CALL(st, 6, Any **)(st, &l)) || !l) return 1;
    drop(st);
    // Windows asks the user the first time, or says no by itself. Settings, Privacy, Notifications changes it.
    if (!allowed(l) && SUCCEEDED(request_access(l, &op)) && op) { (void)finished(op, 60000); drop(op); }
    uint64_t seen = 0, told = 0;
    uint32_t count = 0, late = 0;
    for (;;) {
        uint64_t now = stamp();
        if (now != seen || late) {
            uint64_t is = sum();
            seen = now;
            if ((is != told || is == 0 || late) && allowed(l)) {
                // One that isn't written down yet is there the next time. If it never is, that is that.
                late = look(l, ids, &count) && refresh(ids, count) ? 0 : late < 5 ? late + 1 : 0;
                told = is;
            }
        }
        (void)MsgWaitForMultipleObjects(0, NULL, FALSE, LOOK_MS, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.hwnd) { (void)DispatchMessageW(&m); continue; }
            if (m.message == WM_REMOVE) { remove_note(l, (uint32_t)m.wParam); add_gone((uint32_t)m.wParam); (void)refresh(ids, count); }
            if (m.message == WM_REMOVE_ALL) { clear_notes(l); for (uint32_t i = 0; i < count; i++) add_gone(ids[i]); (void)refresh(ids, count); }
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
// 0: open where it leads, or the app that sent it. 1: remove it. 2: remove all.
void bar_note_do(uint32_t id, uint32_t what) {
    if (what == 0) {
        wchar_t to[512] = L"";
        AcquireSRWLockShared(&g_mu);
        for (uint32_t i = 0; i < g_n; i++) if (g_notes[i].pub.id == id) {
            if (g_notes[i].link[0]) (void)MultiByteToWideChar(CP_UTF8, 0, g_notes[i].link, -1, to, 512);
            else (void)wcsncpy_s(to, 512, g_notes[i].app, _TRUNCATE);
        }
        ReleaseSRWLockShared(&g_mu);
        if (to[0]) bar_open(to, wcschr(to, L':') != NULL);
    }
    (void)PostThreadMessageW(g_thread, what == 2 ? WM_REMOVE_ALL : WM_REMOVE, id, 0);
}

// 0: a new one may be shown. 1: do not disturb is on. 2: Windows' notifications are switched off, so there never is one.
// Windows has no official way to ask; this is the note its own parts leave for each other.
uint32_t bar_quiet(void) {
    typedef LONG (NTAPI *Query)(const uint64_t *, const void *, const void *, ULONG *, void *, ULONG *);
    static const uint64_t k_profile = 0x0D83063EA3BF1C75uLL;
    HMODULE m = GetModuleHandleW(L"ntdll.dll");
    Query q_state = m ? (Query)(void *)GetProcAddress(m, "NtQueryWnfStateData") : NULL;
    ULONG turn = 0, n = sizeof(uint32_t);
    uint32_t v = 0;
    DWORD on = 1, len = sizeof on;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications", L"ToastEnabled", RRF_RT_REG_DWORD, NULL, &on, &len) == ERROR_SUCCESS && on == 0) return 2;
    return q_state && q_state(&k_profile, NULL, NULL, &turn, &v, &n) >= 0 && n == sizeof v && v != 0;
}
