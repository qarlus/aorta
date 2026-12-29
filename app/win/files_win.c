// Files for Start, from the index Windows keeps for its own search, and from our own list of the other drives. Blood writes the question and sorts out the answer.
#include "bar_win.h"
#include <oledb.h>
#include <oledberr.h>
#include <shlobj.h>

enum { ASK = 2048, PATH = 600, TYPE = 40, ROOM = 128 * 1024 };
static const GUID k_index = { 0x9e175b8b, 0xf52a, 0x11d8, { 0xb9, 0xa5, 0x50, 0x50, 0x54, 0x50, 0x30, 0x30 } };
static const GUID k_init = { 0x0c733a8b, 0x2a1c, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };
static const GUID k_sessions = { 0x0c733a5d, 0x2a1c, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };
static const GUID k_commands = { 0x0c733a1d, 0x2a1c, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };
static const GUID k_command = { 0x0c733a27, 0x2a1c, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };
static const GUID k_rowset = { 0x0c733a7c, 0x2a1c, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };
static const GUID k_accessor = { 0x0c733a8c, 0x2a1c, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };
static const GUID k_sql = { 0xc8b521fb, 0x5cf3, 0x11ce, { 0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d } };

static SRWLOCK g_mu = SRWLOCK_INIT;
static wchar_t g_ask[ASK];                        // The latest question; an older one is never answered.
static char g_words[300];                         // The same as it was typed, for our own list
static uint32_t g_asked;
static char *g_told;
static size_t g_len;
static volatile LONG g_rev;
static HANDLE g_wake;

static void drop(void *p) { if (p) (void)IUnknown_Release((IUnknown *)p); }

static IDBCreateCommand *connect_index(void) {
    IDBInitialize *db = NULL;
    IDBCreateSession *s = NULL;
    IDBCreateCommand *c = NULL;
    if (SUCCEEDED(CoCreateInstance(&k_index, NULL, CLSCTX_INPROC_SERVER, &k_init, (void **)&db)) && SUCCEEDED(IDBInitialize_Initialize(db))
        && SUCCEEDED(IDBInitialize_QueryInterface(db, &k_sessions, (void **)&s))) (void)IDBCreateSession_CreateSession(s, NULL, &k_commands, (IUnknown **)&c);
    drop(s); drop(db);
    return c;
}
static bool newer(uint32_t than) { AcquireSRWLockShared(&g_mu); bool yes = g_asked != than; ReleaseSRWLockShared(&g_mu); return yes; }

// One line for each row: its path, a tab, what kind of thing it is.
static size_t query(IDBCreateCommand *index, const wchar_t *sql, uint32_t turn, char *out) {
    typedef struct { DBSTATUS st[2]; wchar_t path[PATH], type[TYPE]; } Row;
    ICommandText *t = NULL;
    IRowset *r = NULL;
    IAccessor *a = NULL;
    HACCESSOR h = 0;
    size_t n = 0;
    DBBINDING b[2] = { 0 };
    for (int i = 0; i < 2; i++) b[i] = (DBBINDING){ .iOrdinal = (DBORDINAL)i + 1, .obStatus = offsetof(Row, st) + (size_t)i * sizeof(DBSTATUS), .obValue = i ? offsetof(Row, type) : offsetof(Row, path),
        .cbMaxLen = (i ? TYPE : PATH) * sizeof(wchar_t), .dwPart = DBPART_VALUE | DBPART_STATUS, .dwMemOwner = DBMEMOWNER_CLIENTOWNED, .eParamIO = DBPARAMIO_NOTPARAM, .wType = DBTYPE_WSTR };
    if (SUCCEEDED(IDBCreateCommand_CreateCommand(index, NULL, &k_command, (IUnknown **)&t)) && SUCCEEDED(ICommandText_SetCommandText(t, &k_sql, sql))
        && SUCCEEDED(ICommandText_Execute(t, NULL, &k_rowset, NULL, NULL, (IUnknown **)&r)) && r && SUCCEEDED(IRowset_QueryInterface(r, &k_accessor, (void **)&a))
        && SUCCEEDED(IAccessor_CreateAccessor(a, DBACCESSOR_ROWDATA, 2, b, sizeof(Row), &h, NULL))) {
        static Row row;
        HROW some[32], *rows = some;
        DBCOUNTITEM got = 0;
        while (!newer(turn) && SUCCEEDED(IRowset_GetNextRows(r, DB_NULL_HCHAPTER, 0, 32, &got, &rows)) && got) {
            for (DBCOUNTITEM i = 0; i < got; i++) {
                if (FAILED(IRowset_GetData(r, rows[i], h, &row)) || row.st[0] != DBSTATUS_S_OK) continue;
                if (row.st[1] != DBSTATUS_S_OK) row.type[0] = 0;
                if (n + PATH * 3 + TYPE * 3 + 2 > ROOM) break;
                n += (size_t)WideCharToMultiByte(CP_UTF8, 0, row.path, -1, out + n, PATH * 3, NULL, NULL);
                if (n) out[n - 1] = '\t';
                n += (size_t)WideCharToMultiByte(CP_UTF8, 0, row.type, -1, out + n, TYPE * 3, NULL, NULL);
                if (n) out[n - 1] = '\n';
            }
            (void)IRowset_ReleaseRows(r, got, rows, NULL, NULL, NULL);
            got = 0;
        }
        (void)IAccessor_ReleaseAccessor(a, h, NULL);
    }
    drop(a); drop(r); drop(t);
    return n;
}

static DWORD WINAPI run(void *arg) {
    (void)arg;
    if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) return 1;
    IDBCreateCommand *index = NULL;
    for (uint32_t done = 0;;) {
        static wchar_t sql[ASK];
        static char words[sizeof g_words];
        AcquireSRWLockShared(&g_mu);
        uint32_t turn = g_asked;
        memcpy(sql, g_ask, sizeof sql);
        memcpy(words, g_words, sizeof words);
        ReleaseSRWLockShared(&g_mu);
        if (turn == done) { (void)WaitForSingleObject(g_wake, INFINITE); continue; }
        done = turn;
        char *out = sql[0] ? malloc(ROOM) : NULL;
        size_t n = 0;
        if (out) {
            if (!index) index = connect_index();
            if (index) n = query(index, sql, turn, out);
            if (!newer(turn) && ROOM - n > 64 * 1024 / 2) { out[n++] = 1; out[n++] = '\n'; n += bar_drives_find(words, out + n, ROOM - n); }
        } else if (index) {                       // Start has closed: what this needed goes.
            drop(index);
            index = NULL;
            CoFreeUnusedLibrariesEx(0, 0);
        }
        AcquireSRWLockExclusive(&g_mu);
        bool late = g_asked != turn;
        if (!late) { free(g_told); g_told = out; g_len = n; }
        ReleaseSRWLockExclusive(&g_mu);
        if (late) free(out); else if (out) { InterlockedIncrement(&g_rev); bar_changed(); }
    }
}

// Our list is new: whoever is looking for something gets an answer from this one.
void bar_files_again(void) {
    AcquireSRWLockExclusive(&g_mu);
    if (g_ask[0]) g_asked++;
    ReleaseSRWLockExclusive(&g_mu);
    if (g_wake) (void)SetEvent(g_wake);
}
// Asks for the rows of `sql`, and for `words` in our own list; nothing: Start has no use for files now.
void bar_file_ask(const uint8_t *sql, size_t len, const uint8_t *words, size_t words_n) {
    wchar_t w[ASK] = L"";
    if (len) { int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)sql, (int)len, w, ASK - 1); w[n > 0 ? n : 0] = 0; }
    if (!g_wake) {
        if (!w[0]) return;
        g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE h = g_wake ? CreateThread(NULL, 256 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
        if (h) (void)CloseHandle(h);
    }
    AcquireSRWLockExclusive(&g_mu);
    if (wcscmp(w, g_ask) != 0) {
        memcpy(g_ask, w, sizeof w);
        size_t k = words_n < sizeof g_words ? words_n : 0;
        memcpy(g_words, words, k);
        g_words[k] = 0;
        g_asked++;
    }
    ReleaseSRWLockExclusive(&g_mu);
    if (g_wake) (void)SetEvent(g_wake);
}
uint32_t bar_file_rev(void) { return (uint32_t)g_rev; }
// Copies the answer if it fits, and says how long it is.
size_t bar_files(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    size_t n = g_told ? g_len : 0;
    if (n && n <= cap) memcpy(out, g_told, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}

static DWORD WINAPI reveal(void *arg) {
    wchar_t *path = arg;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PIDLIST_ABSOLUTE at = NULL;
    if (SUCCEEDED(SHParseDisplayName(path, NULL, &at, 0, NULL))) (void)SHOpenFolderAndSelectItems(at, 0, NULL, 0);
    CoTaskMemFree(at);
    CoUninitialize();
    free(path);
    return 0;
}
// Shows a file in its folder.
void bar_file_show(const uint8_t *path, size_t len) {
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) {
        wchar_t at[MAX_PATH + 40];                // In a test it is only written down.
        char *text = malloc(len + 5);
        if (text && bar_data_path(L"opened.txt", at, true)) { memcpy(text, "show ", 5); memcpy(text + 5, path, len); bar_write(at, text, len + 5); }
        free(text);
        return;
    }
    wchar_t *w = calloc(PATH, sizeof *w);
    if (!w || !len || MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)len, w, PATH - 1) <= 0) { free(w); return; }
    (void)AllowSetForegroundWindow(ASFW_ANY);
    HANDLE h = CreateThread(NULL, 512 * 1024, reveal, w, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h); else free(w);
}

// ---- Files that were open lately ----

enum { LINKS = 1024, RECENT = 24 };
typedef struct { FILETIME at; wchar_t name[MAX_PATH]; } Link;
static char *g_recent;
static size_t g_recent_n;
static volatile LONG g_recent_rev, g_recent_busy;

static int newest(const void *a, const void *b) { return -CompareFileTime(&((const Link *)a)->at, &((const Link *)b)->at); }

// Windows leaves a link to every file that is opened in one folder. A test has a folder of its own.
static size_t read_recent(char *out, size_t cap) {
    wchar_t dir[MAX_PATH + 40], path[2 * MAX_PATH + 48], to[PATH];
    size_t n = 0;
    uint32_t count = 0, given = 0;
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) { if (!bar_data_path(L"recent", dir, false)) return 0; }
    else if (FAILED(SHGetFolderPathW(NULL, CSIDL_RECENT, NULL, SHGFP_TYPE_CURRENT, dir))) return 0;
    Link *v = malloc(LINKS * sizeof *v);
    WIN32_FIND_DATAW f;
    if (!v || swprintf_s(path, ARRAYSIZE(path), L"%s\\*.lnk", dir) <= 0) { free(v); return 0; }
    HANDLE h = FindFirstFileW(path, &f);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (count < LINKS) { v[count].at = f.ftLastWriteTime; (void)wcscpy_s(v[count++].name, MAX_PATH, f.cFileName); } } while (FindNextFileW(h, &f));
        (void)FindClose(h);
    }
    qsort(v, count, sizeof *v, newest);
    IShellLinkW *l = NULL;
    IPersistFile *p = NULL;
    static const GUID k_link = { 0x00021401, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
    static const GUID k_link_w = { 0x000214f9, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
    static const GUID k_file = { 0x0000010b, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
    if (SUCCEEDED(CoCreateInstance(&k_link, NULL, CLSCTX_INPROC_SERVER, &k_link_w, (void **)&l)) && SUCCEEDED(IShellLinkW_QueryInterface(l, &k_file, (void **)&p))) {
        for (uint32_t i = 0; i < count && i < 160 && given < RECENT; i++) {
            to[0] = 0;
            if (swprintf_s(path, ARRAYSIZE(path), L"%s\\%s", dir, v[i].name) <= 0 || FAILED(IPersistFile_Load(p, path, STGM_READ)) || FAILED(IShellLinkW_GetPath(l, to, PATH, NULL, SLGP_RAWPATH))) continue;
            // Only this PC's own drives: a share that sleeps, or is gone, would hold everything up.
            wchar_t root[4] = { to[0], L':', L'\\', 0 };
            if (!to[0] || to[1] != L':' || GetDriveTypeW(root) == DRIVE_REMOTE) continue;
            DWORD a = GetFileAttributesW(to);
            if (a == INVALID_FILE_ATTRIBUTES || (a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) || n + PATH * 3 + 2 > cap) continue;
            int m = WideCharToMultiByte(CP_UTF8, 0, to, -1, out + n, PATH * 3, NULL, NULL);
            if (m <= 1) continue;
            n += (size_t)m;
            out[n - 1] = '\t';
            out[n++] = '\n';
            given++;
        }
    }
    drop(p); drop(l);
    free(v);
    return n;
}
static DWORD WINAPI recent(void *arg) {
    (void)arg;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    char *t = malloc(ROOM), *old;
    size_t n = t ? read_recent(t, ROOM) : 0;
    AcquireSRWLockExclusive(&g_mu);
    old = g_recent;
    g_recent = t;
    g_recent_n = n;
    ReleaseSRWLockExclusive(&g_mu);
    free(old);
    CoUninitialize();
    (void)InterlockedExchange(&g_recent_busy, 0);
    (void)InterlockedIncrement(&g_recent_rev);
    bar_changed();
    return 0;
}
// Reads them, or forgets them. `bar_recent_rev` changes once they are there.
void bar_recent_ask(uint32_t on) {
    if (!on) {
        AcquireSRWLockExclusive(&g_mu);
        free(g_recent);
        g_recent = NULL;
        g_recent_n = 0;
        ReleaseSRWLockExclusive(&g_mu);
        return;
    }
    if (InterlockedExchange(&g_recent_busy, 1)) return;
    HANDLE t = CreateThread(NULL, 512 * 1024, recent, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (t) (void)CloseHandle(t); else (void)InterlockedExchange(&g_recent_busy, 0);
}
uint32_t bar_recent_rev(void) { return (uint32_t)g_recent_rev; }
size_t bar_recent(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    size_t n = g_recent ? g_recent_n : 0;
    if (n && n <= cap) memcpy(out, g_recent, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
