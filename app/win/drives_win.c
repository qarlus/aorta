// A list of the names on every drive, for what Windows' own search leaves out: it only knows the user's folders. Walking the
// folders costs a second or a few, so it is done at the lowest priority, when Start opens and the list is a while old. What is
// in the list and how it is searched: `drives.blood`. It stays on this PC, in the bar's own folder.
#include "bar_win.h"
#include <stdio.h>

enum { OLD_MS = 10 * 60 * 1000, DEEP = 60, LONGEST = 4000, BUFFER = 64 * 1024, MOST_NAMES = 3000000 };
static volatile LONG g_walking, g_off;
static ULONGLONG g_walked;                        // When the last walk ended

typedef struct { HANDLE f; char *b; size_t n; uint32_t names; bool ok; wchar_t path[LONGEST + 300]; } Walk;

static void flush(Walk *w) {
    DWORD did = 0;
    if (w->n && w->ok) w->ok = WriteFile(w->f, w->b, (DWORD)w->n, &did, NULL) && did == w->n;
    w->n = 0;
}
static void text(Walk *w, const wchar_t *t) {
    if (w->n + LONGEST * 3 + 400 > BUFFER) flush(w);
    int n = WideCharToMultiByte(CP_UTF8, 0, t, -1, w->b + w->n, LONGEST * 3 + 300, NULL, NULL);
    if (n > 1) w->n += (size_t)n - 1;
}
static void byte(Walk *w, char c) { if (w->n + 1 > BUFFER) flush(w); w->b[w->n++] = c; }

static bool one_of(const wchar_t *name, const wchar_t *const *k, size_t n) { for (size_t i = 0; i < n; i++) if (_wcsicmp(name, k[i]) == 0) return true; return false; }
// What nobody looks for by name: what belongs to Windows and to programs, and what can be fetched or built again.
static bool dull(const WIN32_FIND_DATAW *d, bool top) {
    static const wchar_t *const k_any[] = { L"node_modules", L"AppData", L"__pycache__", L"site-packages", L"steamapps", L"WindowsApps", L"XboxGames" };
    static const wchar_t *const k_top[] = { L"Windows", L"Program Files", L"Program Files (x86)", L"ProgramData", L"Recovery", L"PerfLogs" };
    const wchar_t *n = d->cFileName;
    return (d->dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) || n[0] == L'.' || n[0] == L'$' || wcsstr(n, L"@v")
        || one_of(n, k_any, ARRAYSIZE(k_any)) || (top && one_of(n, k_top, ARRAYSIZE(k_top)));
}
static void walk(Walk *w, size_t n, int depth, const wchar_t *skip) {
    WIN32_FIND_DATAW d;
    if (depth > DEEP || n > LONGEST - 260 || !w->ok || g_off) return;
    // Tools mark the folders they can fill again themselves.
    (void)wcscpy_s(w->path + n, 20, L"\\CACHEDIR.TAG");
    if (depth && GetFileAttributesW(w->path) != INVALID_FILE_ATTRIBUTES) return;
    (void)wcscpy_s(w->path + n, 3, L"\\*");
    HANDLE h = FindFirstFileExW(w->path, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    bool some = false, more = false;
    do {
        bool dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (dir ? dull(&d, depth == 0) : (d.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0) continue;
        if (w->names++ >= MOST_NAMES) break;
        if (!some) { some = true; w->path[n] = 0; byte(w, 1); text(w, w->path + 4); byte(w, '\n'); }
        char t[32];
        uint64_t at = ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime) / 600000000uLL;
        text(w, d.cFileName);
        (void)sprintf_s(t, sizeof t, "\t%llu%s\n", (unsigned long long)at, dir ? "d" : "");
        for (const char *c = t; *c; c++) byte(w, *c);
        more |= dir;
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
    if (!more) return;
    // The folders in it, one after the other, so that the list says each folder once.
    (void)wcscpy_s(w->path + n, 3, L"\\*");
    h = FindFirstFileExW(w->path, FindExInfoBasic, &d, FindExSearchLimitToDirectories, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || dull(&d, depth == 0)) continue;
        w->path[n] = L'\\';
        size_t len = wcslen(d.cFileName);
        memcpy(w->path + n + 1, d.cFileName, (len + 1) * sizeof(wchar_t));
        if (skip && _wcsicmp(w->path + 4, skip) == 0) continue;
        walk(w, n + 1 + len, depth + 1, skip);
    } while (FindNextFileW(h, &d) && w->ok && !g_off);
    (void)FindClose(h);
}

static DWORD WINAPI run(void *arg) {
    wchar_t to[MAX_PATH + 40], next[MAX_PATH + 48], users[MAX_PATH] = L"";
    Walk *w = calloc(1, sizeof *w);
    (void)arg;
    (void)SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    // The folder of all users is Windows' own: its search covers it.
    if (GetEnvironmentVariableW(L"USERPROFILE", users, MAX_PATH)) { wchar_t *e = wcsrchr(users, L'\\'); if (e) *e = 0; }
    if (w && (w->b = malloc(BUFFER)) && bar_data_path(L"files.idx", to, true) && swprintf_s(next, ARRAYSIZE(next), L"%s.new", to) > 0) {
        w->f = CreateFileW(next, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        w->ok = w->f != INVALID_HANDLE_VALUE;
        wchar_t only[MAX_PATH];                   // For tests: one folder instead of all drives
        DWORD one = GetEnvironmentVariableW(L"AORTA_DRIVES", only, MAX_PATH), all = GetLogicalDrives();
        for (int i = 0; i < 26 && w->ok; i++) {
            wchar_t root[4] = { (wchar_t)(L'A' + i), L':', L'\\', 0 };
            if (one ? i > 0 : !(all & 1u << i) || GetDriveTypeW(root) != DRIVE_FIXED) continue;
            root[2] = 0;
            (void)swprintf_s(w->path, ARRAYSIZE(w->path), L"\\\\?\\%s", one ? only : root);
            walk(w, wcslen(w->path), 0, users);
        }
        flush(w);
        if (w->f != INVALID_HANDLE_VALUE) (void)CloseHandle(w->f);
        bool done = false;
        // A search may be reading the old one just now.
        for (int i = 0; i < 20 && w->ok && !g_off && !done; i++) { done = MoveFileExW(next, to, MOVEFILE_REPLACE_EXISTING); if (!done) Sleep(100); }
        if (!done) (void)DeleteFileW(next);
        if (g_off) (void)DeleteFileW(to);
        if (done) { g_walked = GetTickCount64(); bar_files_again(); }
    }
    if (w) free(w->b);
    free(w);
    (void)InterlockedExchange(&g_walking, 0);
    return 0;
}

// 0: forget the list. 1: nothing. 2: Start is open, so see to it that the list isn't old.
void bar_drives(uint32_t how) {
    wchar_t to[MAX_PATH + 40];
    if (how == 0) { if (!InterlockedExchange(&g_off, 1) && bar_data_path(L"files.idx", to, false)) (void)DeleteFileW(to); g_walked = 0; return; }
    (void)InterlockedExchange(&g_off, 0);
    if (how < 2 || (g_walked && GetTickCount64() - g_walked < OLD_MS) || InterlockedExchange(&g_walking, 1)) return;
    HANDLE h = CreateThread(NULL, 512 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h); else (void)InterlockedExchange(&g_walking, 0);
}

// What is there for `words`, a line each. The list is looked through where it is, so it takes no memory of ours.
size_t bar_drives_find(const char *words, char *out, size_t cap) {
    wchar_t path[MAX_PATH + 40];
    size_t n = 0;
    LARGE_INTEGER len = { 0 };
    if (g_off || !bar_data_path(L"files.idx", path, false)) return 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    HANDLE m = GetFileSizeEx(f, &len) && len.QuadPart > 0 ? CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
    const uint8_t *all = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (all) {
        n = aorta_drives(all, (size_t)len.QuadPart, (const uint8_t *)words, strlen(words), (uint8_t *)out, cap);
        (void)UnmapViewOfFile(all);
    }
    if (m) (void)CloseHandle(m);
    (void)CloseHandle(f);
    return n;
}
