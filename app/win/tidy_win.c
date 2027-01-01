// The files tab of Home: what is in Downloads, sorting it into folders and back, what can be cleaned up on every drive, and the
// largest files there are. Which file is of what kind, and all that is shown, is in files.blood.
//
// Clean-up only ever touches the places listed in `look_places`: what programs keep to be faster and make again by themselves. Every
// place is looked up when it is needed, never follows a link, and is left alone while the program it belongs to is running.
//
// In a test nothing of the PC is looked at: AORTA_TIDY is a folder with a stand-in for every drive, "C", "D" and so on. Without it
// there are no drives at all.
#include "bar_win.h"
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <shlwapi.h>
#include <stdio.h>

enum { LONGEST = 2000, DRIVES = 8, GROUPS = 8, PLACES = 400, LIST = 512 * 1024, LARGE = 40, DEEP = 60 };
enum { G_TEMP, G_BROWSER, G_APPS, G_GRAPHICS, G_CRASH, G_BIN, G_MADE, G_SETUPS };   // As in files.blood
enum { H_ALL, H_OLD_UNITS, H_BIN, H_SETUPS };
enum { S_NONE, S_LOOKING, S_READY, S_CLEANING, S_DONE };                           // As in files.blood
#define DAY 864000000000uLL
typedef struct BarCleanDrive { uint64_t room, all, sizes[GROUPS]; uint32_t letter, busy; char name[40]; } BarCleanDrive; // busy: a bit for each group with a program that is running
typedef struct { uint32_t group, drive, how; wchar_t path[600]; } Place;
typedef struct { uint64_t size; wchar_t path[700]; } Big;

static SRWLOCK g_mu = SRWLOCK_INIT;
static volatile LONG g_rev = 1, g_listing, g_working, g_state, g_moved, g_failed, g_can_undo = -1, g_finding;
static char *g_list;                              // Downloads, a line for each
static size_t g_list_n;
static BarCleanDrive g_drives[DRIVES];
static wchar_t g_roots[DRIVES][MAX_PATH];         // "C:\"
static uint32_t g_drives_n;
static uint64_t g_freed;
static uint32_t g_want_groups, g_want_drives;
static Big g_big[LARGE];
static uint32_t g_big_n;
static char *g_moves;                             // The plan to sort

// Like swprintf_s, which ends the program when something doesn't fit. This leaves it empty: half a path may be somebody else's.
static int put(wchar_t *out, size_t cap, const wchar_t *how, ...) {
    va_list a;
    va_start(a, how);
    int n = _vsnwprintf_s(out, cap, _TRUNCATE, how, a);
    va_end(a);
    if (n < 0) out[0] = 0;
    return n;
}
static void news(void) { (void)InterlockedIncrement(&g_rev); bar_changed(); }
uint32_t bar_tidy_rev(void) { return (uint32_t)g_rev; }

// ---- Where things are ----

static bool stand_in(wchar_t out[MAX_PATH]) { DWORD n = GetEnvironmentVariableW(L"AORTA_TIDY", out, MAX_PATH); return n > 3 && n < MAX_PATH - 60; }
static bool known(const KNOWNFOLDERID *id, const wchar_t *fake, wchar_t out[MAX_PATH]) {
    wchar_t *t = NULL, root[MAX_PATH];
    out[0] = 0;
    if (bar_testing()) return stand_in(root) && put(out, MAX_PATH, L"%ls\\C\\Users\\me\\%ls", root, fake) > 0;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, NULL, &t)) && t && wcslen(t) > 3 && wcslen(t) < MAX_PATH) (void)wcscpy_s(out, MAX_PATH, t);
    CoTaskMemFree(t);
    return out[0] != 0;
}
static bool downloads(wchar_t out[MAX_PATH]) { return known(&FOLDERID_Downloads, L"Downloads", out); }
static bool is_folder(const wchar_t *p) { DWORD a = GetFileAttributesW(p); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT); }
static bool there(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static uint64_t time_of(FILETIME t) { return (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime; }
static uint64_t size_of(const WIN32_FIND_DATAW *d) { return (uint64_t)d->nFileSizeHigh << 32 | d->nFileSizeLow; }
static bool dots(const wchar_t *n) { return n[0] == L'.' && (!n[1] || (n[1] == L'.' && !n[2])); }
static HANDLE first_in(const wchar_t *what, WIN32_FIND_DATAW *d) { return FindFirstFileExW(what, FindExInfoBasic, d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH); }

// ---- Downloads ----

// "size <tab> seconds since 1970 <tab> name", in the order Windows has them.
static DWORD WINAPI list(void *arg) {
    (void)arg;
    wchar_t dir[MAX_PATH], what[MAX_PATH + 4], one[700];
    WIN32_FIND_DATAW d;
    char *b = malloc(LIST);
    size_t n = 0;
    if (b && downloads(dir)) {
        (void)put(what, MAX_PATH + 4, L"%ls\\*", dir);
        HANDLE h = first_in(what, &d);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if ((d.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT)) || n + 900 > LIST) continue;
                char name[800];
                bar_utf8(d.cFileName, name, sizeof name);
                // Windows tells how large a file is that somebody still writes to only if it is asked about that one.
                const wchar_t *dot = wcsrchr(d.cFileName, L'.');
                if (dot && (_wcsicmp(dot, L".crdownload") == 0 || _wcsicmp(dot, L".part") == 0 || _wcsicmp(dot, L".opdownload") == 0) && put(one, 700, L"%ls\\%ls", dir, d.cFileName) > 0) {
                    HANDLE f = CreateFileW(one, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
                    LARGE_INTEGER now;
                    if (f != INVALID_HANDLE_VALUE) { if (GetFileSizeEx(f, &now)) { d.nFileSizeHigh = (DWORD)now.HighPart; d.nFileSizeLow = now.LowPart; } (void)CloseHandle(f); }
                }
                int k = snprintf(b + n, LIST - n, "%llu\t%lld\t%s\n", (unsigned long long)size_of(&d), (long long)(time_of(d.ftLastWriteTime) / 10000000) - 11644473600, name);
                if (k > 0) n += (size_t)k;
            } while (FindNextFileW(h, &d));
            (void)FindClose(h);
        }
    }
    if (g_can_undo < 0) { wchar_t p[MAX_PATH + 40]; (void)InterlockedExchange(&g_can_undo, bar_data_path(L"sorted.txt", p, false) && there(p)); }
    char *kept = b ? realloc(b, n ? n : 1) : NULL;
    AcquireSRWLockExclusive(&g_mu);
    bool other = kept && (n != g_list_n || !g_list || memcmp(kept, g_list, n) != 0);
    if (other) { char *was = g_list; g_list = kept; g_list_n = n; kept = was; }
    ReleaseSRWLockExclusive(&g_mu);
    free(kept);
    (void)InterlockedExchange(&g_listing, 0);
    if (other) news();
    return 0;
}
void bar_tidy_look(void) { if (!InterlockedExchange(&g_listing, 1) && !bar_spawn(list, NULL, 128)) (void)InterlockedExchange(&g_listing, 0); }
size_t bar_tidy_list(uint8_t *out, size_t cap) { // With no room: how much there is
    AcquireSRWLockShared(&g_mu);
    size_t n = g_list_n;
    if (cap >= n && n) memcpy(out, g_list, n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
size_t bar_tidy_home(uint8_t *out, size_t cap) {
    wchar_t dir[MAX_PATH];
    if (!downloads(dir) || cap < 4) return 0;
    bar_utf8(dir, (char *)out, (int)min(cap, 2000u));
    return strlen((char *)out);
}

// ---- Sorting ----

static bool plain(const wchar_t *n) { return n[0] && !dots(n) && !wcspbrk(n, L"\\/:*?\"<>|"); }
static bool put_line(HANDLE f, const wchar_t *a, const wchar_t *b) {
    char t[2400];
    wchar_t w[800];
    DWORD did;
    (void)put(w, 800, L"%ls\t%ls\n", a, b);
    bar_utf8(w, t, sizeof t);
    return WriteFile(f, t, (DWORD)strlen(t), &did, NULL) != 0;
}
// A name that is free in `dir`: "a.txt", or "a (2).txt".
static bool free_name(const wchar_t *dir, const wchar_t *name, wchar_t out[LONGEST], wchar_t base[300]) {
    const wchar_t *dot = wcsrchr(name, L'.');
    size_t stem = dot && dot != name ? (size_t)(dot - name) : wcslen(name);
    for (int i = 1; i < 100; i++) {
        int n = i == 1 ? put(base, 300, L"%ls", name) : put(base, 300, L"%.*ls (%d)%ls", (int)stem, name, i, name + stem);
        if (n <= 0 || put(out, LONGEST, L"%ls\\%ls", dir, base) <= 0) return false;
        if (!there(out)) return true;
    }
    return false;
}
// `g_moves`: "name <tab> folder" lines. Each move is written down before it is done, so that even a power cut leaves a way back.
static DWORD WINAPI sort_all(void *arg) {
    (void)arg;
    wchar_t home[MAX_PATH], path[MAX_PATH + 40] = L"", name[300], into[80], dir[MAX_PATH + 90], from[LONGEST], to[LONGEST], base[300], note[400];
    LONG moved = 0, failed = 0;
    HANDLE f = INVALID_HANDLE_VALUE;
    if (downloads(home) && bar_data_path(L"sorted.txt", path, true)) f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    for (char *l = g_moves, *next; f != INVALID_HANDLE_VALUE && l && *l; l = next) {
        char *end = strchr(l, '\n'), *tab = strchr(l, '\t');
        next = end ? end + 1 : l + strlen(l);
        if (!end || !tab || tab > end) continue;
        *tab = *end = 0;
        if (!MultiByteToWideChar(CP_UTF8, 0, l, -1, name, 300) || !MultiByteToWideChar(CP_UTF8, 0, tab + 1, -1, into, 80) || !plain(name) || !plain(into)) { failed++; continue; }
        (void)put(dir, MAX_PATH + 90, L"%ls\\%ls", home, into);
        (void)put(from, LONGEST, L"%ls\\%ls", home, name);
        if (CreateDirectoryW(dir, NULL)) (void)put_line(f, L"+", into);
        (void)put(note, 400, L"%ls\\", into);
        if (!is_folder(dir) || !free_name(dir, name, to, base) || wcscat_s(note, 400, base) != 0 || !put_line(f, note, name) || !MoveFileExW(from, to, 0)) failed++; else moved++; // One that is open stays.
    }
    if (f != INVALID_HANDLE_VALUE) (void)CloseHandle(f);
    if (!moved && path[0]) (void)DeleteFileW(path);
    free(g_moves);
    g_moves = NULL;
    (void)InterlockedExchange(&g_moved, moved);
    (void)InterlockedExchange(&g_failed, failed);
    (void)InterlockedExchange(&g_can_undo, moved > 0);
    (void)InterlockedExchange(&g_working, 0);
    (void)list(NULL);
    news();
    return 0;
}
// Everything back to where it was. What has gone elsewhere since stays there, and nothing is ever written over.
static DWORD WINAPI undo_all(void *arg) {
    (void)arg;
    wchar_t home[MAX_PATH], path[MAX_PATH + 40], a[400], b[300], from[LONGEST], to[LONGEST], base[300], made[16][80];
    int folders = 0;
    LONG moved = 0;
    DWORD n = 0;
    char *t = downloads(home) && bar_data_path(L"sorted.txt", path, false) ? bar_whole(path, 8 * 1024 * 1024, &n) : NULL;
    for (char *l = t, *next; l && *l; l = next) {
        char *end = strchr(l, '\n'), *tab = strchr(l, '\t');
        next = end ? end + 1 : l + strlen(l);
        if (!end || !tab || tab > end) continue;
        *tab = *end = 0;
        if (!MultiByteToWideChar(CP_UTF8, 0, l, -1, a, 400) || !MultiByteToWideChar(CP_UTF8, 0, tab + 1, -1, b, 300) || !plain(b)) continue;
        if (wcscmp(a, L"+") == 0) { if (folders < 16 && wcslen(b) < 80) (void)wcscpy_s(made[folders++], 80, b); continue; }
        wchar_t *cut = wcschr(a, L'\\');
        if (!cut) continue;
        *cut = 0;
        if (!plain(a) || !plain(cut + 1)) continue;
        (void)put(from, LONGEST, L"%ls\\%ls\\%ls", home, a, cut + 1);
        if (there(from) && free_name(home, b, to, base) && MoveFileExW(from, to, 0)) moved++;
    }
    // Only folders we made ourselves, and Windows only removes empty ones.
    for (int i = 0; i < folders; i++) { (void)put(from, LONGEST, L"%ls\\%ls", home, made[i]); (void)RemoveDirectoryW(from); }
    if (t) (void)DeleteFileW(path);
    free(t);
    (void)InterlockedExchange(&g_moved, -moved);
    (void)InterlockedExchange(&g_failed, 0);
    (void)InterlockedExchange(&g_can_undo, 0);
    (void)InterlockedExchange(&g_working, 0);
    (void)list(NULL);
    news();
    return 0;
}
void bar_tidy_sort(const uint8_t *plan, size_t len) {
    if (InterlockedExchange(&g_working, 1)) return;
    g_moves = calloc(len + 1, 1);
    if (g_moves) memcpy(g_moves, plan, len);
    if (!g_moves || !bar_spawn(sort_all, NULL, 256)) { free(g_moves); g_moves = NULL; (void)InterlockedExchange(&g_working, 0); }
}
void bar_tidy_undo(void) { if (!InterlockedExchange(&g_working, 1) && !bar_spawn(undo_all, NULL, 256)) (void)InterlockedExchange(&g_working, 0); }
// out: how many were moved, below zero for back, how many were not, whether there is a way back, and whether it is going on.
void bar_tidy_did(int32_t *out, size_t four) {
    if (four < 4) return;
    out[0] = g_moved; out[1] = g_failed; out[2] = g_can_undo > 0; out[3] = g_working;
}
void bar_tidy_forget(void) { (void)InterlockedExchange(&g_moved, 0); (void)InterlockedExchange(&g_failed, 0); }

// To the recycle bin of its drive. Where there is none Windows asks first.
static bool to_bin(const wchar_t *path) {
    wchar_t two[LONGEST + 2] = L"";
    if (wcslen(path) < 4 || wcscpy_s(two, LONGEST, path) != 0) return false;
    two[wcslen(two) + 1] = 0;
    if (bar_testing()) return DeleteFileW(path);  // Only ever a stand-in
    SHFILEOPSTRUCTW o = { .wFunc = FO_DELETE, .pFrom = two, .fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT | FOF_NOERRORUI };
    return SHFileOperationW(&o) == 0 && !o.fAnyOperationsAborted;
}
static DWORD WINAPI bin_one(void *arg) {
    wchar_t *p = arg;
    HRESULT up = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (to_bin(p)) {
        AcquireSRWLockExclusive(&g_mu);
        for (uint32_t i = 0; i < g_big_n; i++) if (_wcsicmp(g_big[i].path, p) == 0) { memmove(&g_big[i], &g_big[i + 1], (g_big_n - i - 1) * sizeof *g_big); g_big_n--; break; }
        ReleaseSRWLockExclusive(&g_mu);
    }
    free(p);
    if (SUCCEEDED(up)) CoUninitialize();
    (void)list(NULL);
    news();
    return 0;
}
void bar_tidy_bin(const uint8_t *path, size_t len) {
    wchar_t *p = calloc(LONGEST, sizeof *p), root[MAX_PATH];
    if (!p) return;
    bool ok = len && MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)len, p, LONGEST - 1) > 0;
    if (ok && bar_testing()) ok = stand_in(root) && _wcsnicmp(p, root, wcslen(root)) == 0;
    DWORD a = ok ? GetFileAttributesW(p) : INVALID_FILE_ATTRIBUTES;
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) || !bar_spawn(bin_one, p, 256)) free(p);
}

// ---- Every drive ----

static void find_drives(void) {
    wchar_t base[MAX_PATH], path[MAX_PATH + 8], name[40];
    BarCleanDrive d[DRIVES] = { 0 };
    wchar_t roots[DRIVES][MAX_PATH] = { 0 };
    uint32_t n = 0;
    bool test = bar_testing();
    if (test && !stand_in(base)) return;
    DWORD mask = test ? 0x3FFFFFF : GetLogicalDrives();
    for (uint32_t i = 2; i < 26 && n < DRIVES; i++) {
        ULARGE_INTEGER room, all;
        if (!(mask >> i & 1)) continue;
        if (test) (void)put(path, MAX_PATH + 8, L"%ls\\%lc\\", base, (wchar_t)(L'A' + i)); else (void)put(path, MAX_PATH + 8, L"%lc:\\", (wchar_t)(L'A' + i));
        if (test ? !is_folder(path) : GetDriveTypeW(path) != DRIVE_FIXED) continue;
        if (!GetDiskFreeSpaceExW(path, NULL, &all, &room)) continue;
        name[0] = 0;
        if (test || !GetVolumeInformationW(path, name, 40, NULL, NULL, NULL, NULL, 0)) name[0] = 0;
        d[n] = (BarCleanDrive){ .letter = L'A' + i, .room = room.QuadPart, .all = all.QuadPart };
        bar_utf8(name, d[n].name, sizeof d[n].name);
        (void)wcscpy_s(roots[n++], MAX_PATH, path);
    }
    AcquireSRWLockExclusive(&g_mu);
    for (uint32_t i = 0; i < n; i++) for (uint32_t k = 0; k < g_drives_n; k++) if (g_drives[k].letter == d[i].letter) { memcpy(d[i].sizes, g_drives[k].sizes, sizeof d[i].sizes); d[i].busy = g_drives[k].busy; }
    memcpy(g_drives, d, sizeof d);
    memcpy(g_roots, roots, sizeof roots);
    g_drives_n = n;
    ReleaseSRWLockExclusive(&g_mu);
}

// ---- The places ----

static Place *g_places;
static uint32_t g_places_n;

static void place(uint32_t group, uint32_t how, const wchar_t *path) {
    if (g_places_n == PLACES || wcslen(path) < 6 || wcslen(path) >= 600 || wcsstr(path, L"..")) return;
    for (uint32_t i = 0; i < g_drives_n; i++) {
        size_t n = wcslen(g_roots[i]);
        if (_wcsnicmp(path, g_roots[i], n) != 0) continue;
        if (how != H_BIN && (wcslen(path) < n + 3 || !is_folder(path))) return; // Never a drive itself
        for (uint32_t k = 0; k < g_places_n; k++) if (_wcsicmp(g_places[k].path, path) == 0) return;
        Place *p = &g_places[g_places_n++];
        *p = (Place){ .group = group, .drive = i, .how = how };
        (void)wcscpy_s(p->path, 600, path);
        return;
    }
}
static void place_in(uint32_t group, const wchar_t *dir, const wchar_t *sub) { wchar_t p[700]; if (dir[0] && put(p, 700, L"%ls\\%ls", dir, sub) > 0) place(group, H_ALL, p); }
static void busy(uint32_t group, const wchar_t *path) { for (uint32_t i = 0; i < g_drives_n; i++) if (_wcsnicmp(path, g_roots[i], wcslen(g_roots[i])) == 0) g_drives[i].busy |= 1u << group; }
// Programs made with Chromium, and Firefox, hold a file open for as long as they run.
static bool is_running(const wchar_t *lock) {
    HANDLE h = CreateFileW(lock, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION || GetLastError() == ERROR_ACCESS_DENIED;
    (void)CloseHandle(h);
    return false;
}
static const wchar_t *const k_caches[] = { L"Cache", L"Code Cache", L"GPUCache", L"DawnCache", L"DawnGraphiteCache", L"DawnWebGPUCache", L"ShaderCache", L"GrShaderCache", L"GraphiteDawnCache", L"CachedData" };
static void caches_in(uint32_t group, const wchar_t *dir) { for (size_t i = 0; i < ARRAYSIZE(k_caches); i++) place_in(group, dir, k_caches[i]); }
// `f` for every folder in `dir`.
static void each(const wchar_t *dir, void (*f)(const wchar_t *path, const wchar_t *name, void *to), void *to) {
    WIN32_FIND_DATAW d;
    wchar_t p[700];
    if (put(p, 700, L"%ls\\*", dir) <= 0) return;
    HANDLE h = first_in(p, &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || dots(d.cFileName)) continue;
        if (wcslen(dir) + wcslen(d.cFileName) < 600 && put(p, 700, L"%ls\\%ls", dir, d.cFileName) > 0) f(p, d.cFileName, to);
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
}
static bool has_file(const wchar_t *dir, const wchar_t *name) { wchar_t p[800]; return put(p, 800, L"%ls\\%ls", dir, name) > 0 && there(p); }
static void one_profile(const wchar_t *path, const wchar_t *name, void *to) { (void)name; (void)to; if (has_file(path, L"Preferences")) caches_in(G_BROWSER, path); }
static void one_browser(const wchar_t *dir) {
    wchar_t p[800];
    if (put(p, 800, L"%ls\\User Data", dir) <= 0 || !has_file(p, L"Local State")) return;
    (void)wcscat_s(p, 800, L"\\lockfile");
    bool runs = is_running(p);
    p[wcslen(p) - 9] = 0;
    if (runs) { busy(G_BROWSER, p); return; }
    caches_in(G_BROWSER, p);
    each(p, one_profile, NULL);
}
static void maker_app(const wchar_t *path, const wchar_t *name, void *to) { (void)name; (void)to; one_browser(path); }
static void maker(const wchar_t *path, const wchar_t *name, void *to) {
    (void)to;
    if (_wcsicmp(name, L"Temp") == 0 || _wcsicmp(name, L"Packages") == 0) return;
    one_browser(path);
    each(path, maker_app, NULL);
}
static void one_app(const wchar_t *path, const wchar_t *name, void *to) {
    (void)name; (void)to;
    wchar_t p[800];
    if ((!has_file(path, L"Local State") && !has_file(path, L"Preferences")) || !has_file(path, L"Cache\\Cache_Data")) return;
    if (put(p, 800, L"%ls\\lockfile", path) > 0 && is_running(p)) { busy(G_APPS, path); return; }
    caches_in(G_APPS, path);
}
static void one_fox(const wchar_t *path, const wchar_t *name, void *roaming) {
    wchar_t p[800];
    if (put(p, 800, L"%ls\\Mozilla\\Firefox\\Profiles\\%ls\\parent.lock", (const wchar_t *)roaming, name) > 0 && is_running(p)) busy(G_BROWSER, path); else place_in(G_BROWSER, path, L"cache2");
}
// A folder the user has moved elsewhere, or `usual` in `dir`.
static void moved(const wchar_t *env, const wchar_t *env_sub, const wchar_t *dir, const wchar_t *usual) {
    wchar_t t[500];
    DWORD n = bar_testing() ? 0 : GetEnvironmentVariableW(env, t, 400);
    if (n && n < 400) { (void)wcscat_s(t, 500, env_sub); place(G_MADE, H_ALL, t); }
    place_in(G_MADE, dir, usual);
}
static void temp(const wchar_t *path) {
    wchar_t p[600];
    size_t n = wcslen(path);
    if (n < 4 || n >= 600) return;
    (void)wcscpy_s(p, 600, path);
    while (n && p[n - 1] == L'\\') p[--n] = 0;
    const wchar_t *last = wcsrchr(p, L'\\');
    // Whatever somebody has set it to: only a folder that says itself what it is for.
    if (last && (StrStrIW(last, L"temp") || StrStrIW(last, L"tmp"))) place(G_TEMP, H_OLD_UNITS, p);
}
static void look_places(void) {
    wchar_t local[MAX_PATH], roaming[MAX_PATH], low[MAX_PATH], me[MAX_PATH], data[MAX_PATH], down[MAX_PATH], p[700];
    g_places_n = 0;
    for (uint32_t i = 0; i < g_drives_n; i++) g_drives[i].busy = 0;
    (void)known(&FOLDERID_LocalAppData, L"AppData\\Local", local);
    (void)known(&FOLDERID_RoamingAppData, L"AppData\\Roaming", roaming);
    (void)known(&FOLDERID_LocalAppDataLow, L"AppData\\LocalLow", low);
    (void)known(&FOLDERID_Profile, L".", me);
    (void)known(&FOLDERID_ProgramData, L"ProgramData", data);
    if (bar_testing() && me[0]) me[wcslen(me) - 2] = 0;
    if (!local[0] || !roaming[0] || !me[0]) return;
    // What programs put down for a moment
    (void)put(p, 700, L"%ls\\Temp", local); temp(p);
    if (!bar_testing()) {
        DWORD n = GetEnvironmentVariableW(L"TEMP", p, 600); if (n && n < 600) temp(p);
        n = GetEnvironmentVariableW(L"TMP", p, 600); if (n && n < 600) temp(p);
        n = GetWindowsDirectoryW(p, 600); if (n && n < 590) { (void)wcscat_s(p, 700, L"\\Temp"); temp(p); }
    }
    // Browsers, and programs that are one inside
    each(local, maker, NULL);
    (void)put(p, 700, L"%ls\\Mozilla\\Firefox\\Profiles", local); each(p, one_fox, roaming);
    each(roaming, one_app, NULL);
    // What the graphics card has worked out
    static const wchar_t *const k_cards[] = { L"D3DSCache", L"NVIDIA\\DXCache", L"NVIDIA\\GLCache", L"AMD\\DxCache", L"AMD\\DxcCache", L"AMD\\VkCache", L"Intel\\ShaderCache" };
    for (size_t i = 0; i < ARRAYSIZE(k_cards); i++) place_in(G_GRAPHICS, local, k_cards[i]);
    place_in(G_GRAPHICS, low, L"NVIDIA\\PerDriverVersion\\DXCache");
    // What programs wrote about how they ended
    place_in(G_CRASH, local, L"CrashDumps");
    place_in(G_CRASH, local, L"Microsoft\\Windows\\WER\\ReportArchive");
    place_in(G_CRASH, local, L"Microsoft\\Windows\\WER\\ReportQueue");
    place_in(G_CRASH, data, L"Microsoft\\Windows\\WER\\ReportArchive");
    // What tools for programmers have fetched, and fetch again
    moved(L"npm_config_cache", L"\\_cacache", local, L"npm-cache\\_cacache");
    moved(L"PIP_CACHE_DIR", L"\\http-v2", local, L"pip\\Cache\\http-v2");
    moved(L"PIP_CACHE_DIR", L"\\http", local, L"pip\\Cache\\http");
    moved(L"CARGO_HOME", L"\\registry\\cache", me, L".cargo\\registry\\cache");
    place_in(G_MADE, local, L"Yarn\\Cache");
    place_in(G_MADE, local, L"NuGet\\v3-cache");
    place_in(G_MADE, local, L"go-build");
    // On every drive
    for (uint32_t i = 0; i < g_drives_n; i++) {
        static const wchar_t *const k_steam[] = { L"SteamLibrary", L"Steam", L"Games\\SteamLibrary", L"Games\\Steam", L"Program Files (x86)\\Steam" };
        for (size_t k = 0; k < ARRAYSIZE(k_steam); k++) { (void)put(p, 700, L"%ls%ls\\steamapps\\shadercache", g_roots[i], k_steam[k]); place(G_GRAPHICS, H_ALL, p); }
        (void)put(p, 700, L"%ls$RECYCLE.BIN", g_roots[i]); place(G_BIN, H_BIN, p);
    }
    if (downloads(down)) place(G_SETUPS, H_SETUPS, down);
}

// ---- Counting and removing ----

typedef struct { uint64_t bytes, newest, before, freed; uint32_t left; bool go; wchar_t p[LONGEST]; } Walk;

static uint64_t when(const WIN32_FIND_DATAW *d) { uint64_t a = time_of(d->ftLastWriteTime), b = time_of(d->ftCreationTime); return a > b ? a : b; }
static void drop(Walk *w, const WIN32_FIND_DATAW *d) {
    if ((d->dwFileAttributes & FILE_ATTRIBUTE_READONLY) && !SetFileAttributesW(w->p, FILE_ATTRIBUTE_NORMAL)) { w->left++; return; }
    if (DeleteFileW(w->p)) w->freed += size_of(d); else w->left++; // Somebody has it open.
}
// Everything below `p`, which ends at `n`. With `go` it goes, files first and then the empty folders. Links are never followed, and stay.
static void tree(Walk *w, size_t n, int depth) {
    WIN32_FIND_DATAW d;
    if (depth > DEEP || n + 270 > LONGEST) { w->left++; return; }
    (void)wcscpy_s(w->p + n, 3, L"\\*");
    HANDLE h = first_in(w->p, &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (dots(d.cFileName)) continue;
        (void)put(w->p + n, LONGEST - n, L"\\%ls", d.cFileName);
        size_t to = n + 1 + wcslen(d.cFileName);
        uint64_t t = when(&d);
        if (t > w->newest) w->newest = t;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { w->left++; continue; }
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            tree(w, to, depth + 1);
            w->p[to] = 0;
            if (w->go) (void)RemoveDirectoryW(w->p);
        } else { w->bytes += size_of(&d); if (w->go) drop(w, &d); }
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
    w->p[n] = 0;
}
// A folder for temporary files: each thing in it counts as one, and only if nothing in it is younger than three days. One that cannot be
// renamed is in use somewhere inside.
static uint64_t old_units(Walk *w, size_t n, bool go) {
    WIN32_FIND_DATAW d;
    uint64_t sum = 0, before = bar_now() - 3 * DAY;
    wchar_t aside[LONGEST];
    (void)wcscpy_s(w->p + n, 3, L"\\*");
    HANDLE h = first_in(w->p, &d);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (dots(d.cFileName) || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        bool dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (when(&d) > before && !dir) continue;
        (void)put(w->p + n, LONGEST - n, L"\\%ls", d.cFileName);
        size_t to = n + 1 + wcslen(d.cFileName);
        w->go = false;
        w->bytes = 0;
        w->newest = when(&d);
        if (dir) tree(w, to, 1); else w->bytes = size_of(&d);
        w->p[to] = 0;
        if (w->newest > before) continue;
        sum += w->bytes;
        if (!go) continue;
        if (!dir) { drop(w, &d); continue; }
        (void)put(aside, LONGEST, L"%.*ls\\aorta-%llx.tmp", (int)n, w->p, (unsigned long long)bar_now());
        if (!MoveFileExW(w->p, aside, 0)) { w->left++; continue; }
        (void)wcscpy_s(w->p, LONGEST, aside);
        to = wcslen(aside);
        w->go = true;
        tree(w, to, 1);
        w->p[to] = 0;
        (void)RemoveDirectoryW(w->p);
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
    return sum;
}
// Programs to install others with that have been in Downloads for a month.
static uint64_t old_setups(Walk *w, size_t n, bool go) {
    WIN32_FIND_DATAW d;
    uint64_t sum = 0, before = bar_now() - 30 * DAY;
    (void)wcscpy_s(w->p + n, 3, L"\\*");
    HANDLE h = first_in(w->p, &d);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        const wchar_t *dot = wcsrchr(d.cFileName, L'.');
        if ((d.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) || when(&d) > before || !dot) continue;
        if (_wcsicmp(dot, L".msi") != 0 && _wcsicmp(dot, L".msix") != 0 && _wcsicmp(dot, L".iso") != 0
            && !(_wcsicmp(dot, L".exe") == 0 && (StrStrIW(d.cFileName, L"setup") || StrStrIW(d.cFileName, L"install")))) continue;
        sum += size_of(&d);
        if (!go) continue;
        (void)put(w->p + n, LONGEST - n, L"\\%ls", d.cFileName);
        if (to_bin(w->p)) w->freed += size_of(&d); else w->left++;
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
    return sum;
}
static uint64_t one_place(Walk *w, const Place *p, bool go) {
    w->bytes = w->newest = w->freed = 0;
    w->go = go;
    (void)wcscpy_s(w->p, LONGEST, p->path);
    size_t n = wcslen(w->p);
    if (p->how == H_BIN && !bar_testing()) {
        SHQUERYRBINFO q = { .cbSize = sizeof q };
        if (FAILED(SHQueryRecycleBinW(g_roots[p->drive], &q)) || q.i64NumItems <= 0) return 0;
        if (go && SUCCEEDED(SHEmptyRecycleBinW(NULL, g_roots[p->drive], SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND))) w->freed = (uint64_t)q.i64Size;
        return (uint64_t)q.i64Size;
    }
    if (!is_folder(w->p)) return 0;
    if (p->how == H_OLD_UNITS) return old_units(w, n, go);
    if (p->how == H_SETUPS) return old_setups(w, n, go);
    tree(w, n, 0);                                // The folder itself stays.
    return w->bytes;
}
static DWORD WINAPI clean(void *arg) {
    bool go = arg != NULL;
    Walk *w = calloc(1, sizeof *w);
    HRESULT up = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (!go) (void)SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    if (!g_places) g_places = calloc(PLACES, sizeof *g_places);
    if (w && g_places) {
        find_drives();
        look_places();
        if (go) for (uint32_t i = 0; i < g_places_n; i++) {
            const Place *p = &g_places[i];
            if (!(g_want_groups >> p->group & 1) || !(g_want_drives >> p->drive & 1)) continue;
            (void)one_place(w, p, true);
            AcquireSRWLockExclusive(&g_mu);
            g_freed += w->freed;
            ReleaseSRWLockExclusive(&g_mu);
            news();
        }
        uint64_t sizes[DRIVES][GROUPS] = { 0 };
        for (uint32_t i = 0; i < g_places_n; i++) sizes[g_places[i].drive][g_places[i].group] += one_place(w, &g_places[i], false);
        if (go) find_drives();                    // There is more room now.
        AcquireSRWLockExclusive(&g_mu);
        for (uint32_t i = 0; i < g_drives_n; i++) memcpy(g_drives[i].sizes, sizes[i], sizeof sizes[i]);
        ReleaseSRWLockExclusive(&g_mu);
    }
    free(w);
    if (!go) (void)SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    if (SUCCEEDED(up)) CoUninitialize();
    (void)InterlockedExchange(&g_state, go ? S_DONE : S_READY);
    news();
    return 0;
}
static void clean_begin(LONG state, void *go) {
    LONG was = g_state;
    if (was == S_LOOKING || was == S_CLEANING || InterlockedCompareExchange(&g_state, state, was) != was) return;
    if (!bar_spawn(clean, go, 512)) (void)InterlockedExchange(&g_state, was);
    news();
}
void bar_clean_look(void) { clean_begin(S_LOOKING, NULL); }
// A bit for each group and each drive.
void bar_clean_go(uint32_t groups, uint32_t drives) {
    if (g_state == S_LOOKING || g_state == S_CLEANING) return;
    g_want_groups = groups;
    g_want_drives = drives;
    g_freed = 0;
    clean_begin(S_CLEANING, (void *)1);
}
uint32_t bar_clean_state(void) { return (uint32_t)g_state; }
uint64_t bar_clean_freed(void) { AcquireSRWLockShared(&g_mu); uint64_t n = g_freed; ReleaseSRWLockShared(&g_mu); return n; }
uint32_t bar_clean_drive(size_t i, BarCleanDrive *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_drives_n;
    if (ok) *out = g_drives[i];
    ReleaseSRWLockShared(&g_mu);
    return ok;
}

// ---- The largest files ----

// What belongs to Windows and to programs is not for anybody to tidy by hand.
static bool not_mine(const WIN32_FIND_DATAW *d, int depth) {
    static const wchar_t *const k_top[] = { L"Windows", L"Program Files", L"Program Files (x86)", L"ProgramData", L"Recovery", L"PerfLogs", L"Windows.old" }, *const k_any[] = { L"AppData", L"node_modules", L"steamapps", L"XboxGames", L"WindowsApps", L".git" };
    if (d->dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_SYSTEM) || d->cFileName[0] == L'$') return true;
    for (size_t i = 0; i < ARRAYSIZE(k_any); i++) if (_wcsicmp(d->cFileName, k_any[i]) == 0) return true;
    for (size_t i = 0; depth == 0 && i < ARRAYSIZE(k_top); i++) if (_wcsicmp(d->cFileName, k_top[i]) == 0) return true;
    return false;
}
typedef struct { Big big[LARGE]; uint32_t n; uint64_t least; wchar_t p[LONGEST]; } Hunt;
static void hunt(Hunt *u, size_t n, int depth) {
    WIN32_FIND_DATAW d;
    if (depth > DEEP || n + 270 > LONGEST) return;
    (void)wcscpy_s(u->p + n, 3, L"\\*");
    HANDLE h = first_in(u->p, &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (dots(d.cFileName) || not_mine(&d, depth)) continue;
        size_t to = n + 1 + wcslen(d.cFileName);
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { (void)put(u->p + n, LONGEST - n, L"\\%ls", d.cFileName); hunt(u, to, depth + 1); continue; }
        uint64_t size = size_of(&d);
        if (size < u->least || to >= 700) continue;
        uint32_t at = u->n;
        while (at > 0 && u->big[at - 1].size < size) at--;
        if (at >= LARGE) continue;
        if (u->n < LARGE) u->n++;
        memmove(&u->big[at + 1], &u->big[at], (u->n - 1 - at) * sizeof *u->big);
        u->big[at].size = size;
        (void)put(u->big[at].path, 700, L"%.*ls\\%ls", (int)n, u->p, d.cFileName);
        if (u->n == LARGE) u->least = u->big[LARGE - 1].size;
    } while (FindNextFileW(h, &d));
    (void)FindClose(h);
}
static DWORD WINAPI find_large(void *arg) {
    (void)arg;
    Hunt *u = calloc(1, sizeof *u);
    (void)SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    if (u) {
        u->least = bar_testing() ? 1 : 50 * 1024 * 1024;
        if (!g_drives_n) find_drives();
        for (uint32_t i = 0; i < g_drives_n; i++) {
            (void)wcscpy_s(u->p, LONGEST, g_roots[i]);
            hunt(u, wcslen(u->p) - 1, 0);
            AcquireSRWLockExclusive(&g_mu);       // Those of the first drive can be looked at meanwhile.
            memcpy(g_big, u->big, sizeof g_big);
            g_big_n = u->n;
            ReleaseSRWLockExclusive(&g_mu);
            news();
        }
    }
    free(u);
    (void)SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    (void)InterlockedExchange(&g_finding, 2);
    news();
    return 0;
}
void bar_large_look(void) {
    LONG was = g_finding;
    if (was == 1 || InterlockedCompareExchange(&g_finding, 1, was) != was) return;
    if (!bar_spawn(find_large, NULL, 512)) (void)InterlockedExchange(&g_finding, was);
    news();
}
uint32_t bar_large_state(void) { return (uint32_t)g_finding; } // 1: looking, 2: done
uint64_t bar_large(size_t i, uint8_t *out, size_t cap) { // Its size, or 0; the path with a zero at its end
    uint64_t size = 0;
    AcquireSRWLockShared(&g_mu);
    if (i < g_big_n && cap > 3) { size = g_big[i].size; bar_utf8(g_big[i].path, (char *)out, (int)min(cap, 2200u)); }
    ReleaseSRWLockShared(&g_mu);
    return size;
}
