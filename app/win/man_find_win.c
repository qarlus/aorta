// What the task manager looks up when it is asked to: who listens on which port, and who holds a file or a folder.
#include "man_win.h"
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <restartmanager.h>
#include <stdio.h>
#include <stdlib.h>

// ---- Ports ----

static bool have(const ManPort *all, uint32_t n, uint32_t pid, uint32_t port, uint32_t udp, uint32_t reach, ManPort *o) {
    for (uint32_t i = 0; i < n; i++) if (all[i].pid == pid && all[i].port == port && all[i].udp == udp) { if (reach) o[i].reach = 1; return true; }
    return false;
}
static bool home6(const uint8_t *a) { static const uint8_t one[16] = { [15] = 1 }; return memcmp(a, one, 16) == 0; }
static uint8_t *table(bool udp, ULONG family) {
    DWORD size = 64 * 1024, e;
    for (int i = 0; i < 6; i++) {
        uint8_t *t = malloc(size);
        if (!t) return NULL;
        e = udp ? GetExtendedUdpTable(t, &size, FALSE, family, UDP_TABLE_OWNER_PID, 0) : GetExtendedTcpTable(t, &size, FALSE, family, TCP_TABLE_OWNER_PID_LISTENER, 0);
        if (!e) return t;
        free(t);
        if (e != ERROR_INSUFFICIENT_BUFFER) return NULL;
        size += 16 * 1024;
    }
    return NULL;
}
// Who waits for others to connect. A program that listens on several addresses is told of once.
uint64_t bar_man_ports(ManPort *out, size_t cap) {
    uint32_t n = 0;
#define ADD(who, p, u, open) do { uint32_t pid_ = (who), port_ = ntohs((u_short)(p)), reach_ = (open) ? 1u : 0u; if (n < cap && !have(out, n, pid_, port_, u, reach_, out)) out[n++] = (ManPort){ pid_, port_, u, reach_ }; } while (0)
    uint8_t *t = table(false, AF_INET);
    if (t) { const MIB_TCPTABLE_OWNER_PID *a = (const void *)t; for (DWORD i = 0; i < a->dwNumEntries; i++) ADD(a->table[i].dwOwningPid, a->table[i].dwLocalPort, 0u, (a->table[i].dwLocalAddr & 0xFF) != 127); free(t); }
    t = table(false, AF_INET6);
    if (t) { const MIB_TCP6TABLE_OWNER_PID *a = (const void *)t; for (DWORD i = 0; i < a->dwNumEntries; i++) ADD(a->table[i].dwOwningPid, a->table[i].dwLocalPort, 0u, !home6(a->table[i].ucLocalAddr)); free(t); }
    // The high ones are only the near end of something a program has asked for.
    t = table(true, AF_INET);
    if (t) { const MIB_UDPTABLE_OWNER_PID *a = (const void *)t; for (DWORD i = 0; i < a->dwNumEntries; i++) if (ntohs((u_short)a->table[i].dwLocalPort) < 49152) ADD(a->table[i].dwOwningPid, a->table[i].dwLocalPort, 1u, (a->table[i].dwLocalAddr & 0xFF) != 127); free(t); }
    t = table(true, AF_INET6);
    if (t) { const MIB_UDP6TABLE_OWNER_PID *a = (const void *)t; for (DWORD i = 0; i < a->dwNumEntries; i++) if (ntohs((u_short)a->table[i].dwLocalPort) < 49152) ADD(a->table[i].dwOwningPid, a->table[i].dwLocalPort, 1u, !home6(a->table[i].ucLocalAddr)); free(t); }
#undef ADD
    return n;
}

// ---- Who holds a file ----

enum { HOLDERS = 256, IN_FOLDER = 4000 };
static SRWLOCK g_mu = SRWLOCK_INIT;
static ManHolder g_holders[HOLDERS];
static uint32_t g_n, g_busy, g_more;
static wchar_t g_path[1024];
static volatile LONG g_rev, g_turn;
static HWND g_host;

typedef struct Look { LONG turn; wchar_t path[1024]; } Look;
typedef struct Files { wchar_t **all; uint32_t n; bool more; } Files;
static void gather(Files *f, const wchar_t *dir, int deep) {
    wchar_t p[1024];
    WIN32_FIND_DATAW d;
    if (swprintf_s(p, 1024, L"%s\\*", dir) < 0) return;
    HANDLE h = FindFirstFileExW(p, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0 || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || swprintf_s(p, 1024, L"%s\\%s", dir, d.cFileName) < 0) continue;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (deep < 24) gather(f, p, deep + 1); }
        else if (f->n == IN_FOLDER) f->more = true;
        else if ((f->all[f->n] = _wcsdup(p)) != NULL) f->n++;
    } while (!f->more && FindNextFileW(h, &d));
    (void)FindClose(h);
}
static void add(ManHolder *all, uint32_t *n, uint32_t pid, uint32_t how) {
    for (uint32_t i = 0; i < *n; i++) if (all[i].pid == pid) return;
    if (*n < HOLDERS && pid > 4) all[(*n)++] = (ManHolder){ pid, how };
}
// Windows' Restart Manager knows it, the one installers ask.
static void ask(PCWSTR *files, uint32_t n, ManHolder *all, uint32_t *found) {
    DWORD s;
    wchar_t key[CCH_RM_SESSION_KEY + 1] = L"";
    if (!n || RmStartSession(&s, 0, key)) return;
    if (!RmRegisterResources(s, n, files, 0, NULL, 0, NULL)) {
        UINT need = 0, got = 0;
        DWORD why, e = RmGetList(s, &need, &got, NULL, &why);
        for (int i = 0; e == ERROR_MORE_DATA && i < 5; i++) {
            got = need + 8;
            RM_PROCESS_INFO *p = calloc(got, sizeof *p);
            if (!p) break;
            e = RmGetList(s, &need, &got, p, &why);
            if (!e) for (UINT k = 0; k < got; k++) add(all, found, p[k].Process.dwProcessId, 0);
            free(p);
        }
    }
    (void)RmEndSession(s);
}
static bool inside(const wchar_t *p, const wchar_t *dir) { size_t n = wcslen(dir); return _wcsnicmp(p, dir, n) == 0 && (p[n] == 0 || p[n] == L'\\'); }
// The folder a process works in keeps that folder from being removed, and no other list tells of it.
static bool works_in(uint32_t pid, wchar_t out[1024]) {
    typedef LONG (NTAPI *Ask)(HANDLE, ULONG, void *, ULONG, ULONG *);
    static Ask info;
    struct { LONG_PTR a; uint8_t *peb; LONG_PTR b[2]; ULONG_PTR pid; LONG_PTR c; } basic = { 0 };
    struct { USHORT len, cap; wchar_t *text; } dir = { 0 };
    uint8_t *args = NULL;
    SIZE_T got;
    ULONG n;
    if (!info) info = (Ask)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    bool ok = p && info && info(p, 0, &basic, sizeof basic, &n) >= 0 && basic.peb && ReadProcessMemory(p, basic.peb + 0x20, &args, sizeof args, &got) && args && ReadProcessMemory(p, args + 0x38, &dir, sizeof dir, &got)
        && dir.text && dir.len >= 4 && dir.len < 2046 && ReadProcessMemory(p, dir.text, out, dir.len, &got);
    if (ok) { out[dir.len / 2] = 0; size_t k = wcslen(out); if (k > 3 && out[k - 1] == L'\\') out[k - 1] = 0; }
    if (p) (void)CloseHandle(p);
    return ok;
}
static DWORD WINAPI look(void *arg) {
    Look *l = arg;
    ManHolder *all = calloc(HOLDERS, sizeof *all);
    ManProc *procs = malloc(MAN_PIDS * sizeof *procs);
    uint32_t n = 0;
    bool more = false;
    DWORD a = GetFileAttributesW(l->path);
    if (all && procs && a != INVALID_FILE_ATTRIBUTES) {
        if (a & FILE_ATTRIBUTE_DIRECTORY) {
            Files f = { .all = calloc(IN_FOLDER, sizeof *f.all) };
            if (f.all) {
                gather(&f, l->path, 0);
                for (uint32_t i = 0; i < f.n; i += 500) ask((PCWSTR *)(void *)(f.all + i), f.n - i < 500 ? f.n - i : 500, all, &n);
                for (uint32_t i = 0; i < f.n; i++) free(f.all[i]);
                more = f.more;
                free(f.all);
            }
            uint32_t k = (uint32_t)bar_man_procs(procs, MAN_PIDS);
            for (uint32_t i = 0; i < k; i++) {
                wchar_t dir[1024], exe[MAX_PATH];
                if (works_in(procs[i].pid, dir) && inside(dir, l->path)) add(all, &n, procs[i].pid, 1);
                if (man_path(procs[i].file, exe) && inside(exe, l->path)) add(all, &n, procs[i].pid, 2);
            }
        } else { PCWSTR one = l->path; ask(&one, 1, all, &n); }
    }
    AcquireSRWLockExclusive(&g_mu);
    if (g_turn == l->turn) { if (all) memcpy(g_holders, all, sizeof g_holders); g_n = n; g_busy = 0; g_more = a == INVALID_FILE_ATTRIBUTES ? 2 : more; (void)InterlockedIncrement(&g_rev); }
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
    free(all); free(procs); free(l);
    return 0;
}
static void find(const wchar_t *path) {
    Look *l = calloc(1, sizeof *l);
    if (!l) return;
    while (*path == L' ' || *path == L'"') path++;
    (void)wcsncpy_s(l->path, 1024, path, _TRUNCATE);
    size_t k = wcslen(l->path);
    while (k > 1 && (l->path[k - 1] == L' ' || l->path[k - 1] == L'"' || (l->path[k - 1] == L'\\' && k > 3))) l->path[--k] = 0;
    AcquireSRWLockExclusive(&g_mu);
    l->turn = ++g_turn;
    g_n = 0; g_busy = 1; g_more = 0;
    (void)wcsncpy_s(g_path, 1024, l->path, _TRUNCATE);
    (void)InterlockedIncrement(&g_rev);
    ReleaseSRWLockExclusive(&g_mu);
    HANDLE t = CreateThread(NULL, 0, look, l, 0, NULL);
    if (t) (void)CloseHandle(t); else free(l);
    bar_changed();
}
void bar_man_find(const uint8_t *text, size_t len) { wchar_t w[1024]; int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, w, 1023) : 0; if (n > 0) { w[n] = 0; find(w); } }
uint32_t bar_man_find_rev(void) { return (uint32_t)g_rev; }
// state: 0 done, 1 looking, 2 there is no such thing, 3 done, but the folder has more in it than was looked at.
uint64_t bar_man_found(uint32_t *state, ManHolder *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    uint32_t n = g_n < cap ? g_n : (uint32_t)cap;
    if (n) memcpy(out, g_holders, n * sizeof *out);
    *state = g_busy ? 1 : g_more == 2 ? 2 : g_more ? 3 : 0;
    ReleaseSRWLockShared(&g_mu);
    return n;
}
uint64_t bar_man_find_path(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    int n = WideCharToMultiByte(CP_UTF8, 0, g_path, -1, (char *)out, (int)cap, NULL, NULL);
    ReleaseSRWLockShared(&g_mu);
    return n > 0 ? (uint64_t)n - 1 : 0;
}
static DWORD WINAPI choose(void *folder) {
    IFileOpenDialog *d = NULL;
    IShellItem *i = NULL;
    PWSTR path = NULL;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d))) {
        FILEOPENDIALOGOPTIONS o = 0;
        (void)IFileOpenDialog_GetOptions(d, &o);
        // Opening it here would only make us one more that holds it.
        (void)IFileOpenDialog_SetOptions(d, o | FOS_FORCEFILESYSTEM | FOS_NOVALIDATE | FOS_DONTADDTORECENT | (folder ? FOS_PICKFOLDERS : 0));
        if (SUCCEEDED(IFileOpenDialog_Show(d, g_host)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &i))) {
            if (SUCCEEDED(IShellItem_GetDisplayName(i, SIGDN_FILESYSPATH, &path))) { find(path); CoTaskMemFree(path); }
            (void)IShellItem_Release(i);
        }
        (void)IFileOpenDialog_Release(d);
    }
    CoUninitialize();
    return 0;
}
void bar_man_browse(uint32_t folder) {
    if (bar_noted("browse", (const uint8_t *)(folder ? "folder" : "file"), folder ? 6 : 4)) return;
    HANDLE t = CreateThread(NULL, 0, choose, folder ? (void *)1 : NULL, 0, NULL);
    if (t) (void)CloseHandle(t);
}
static LRESULT CALLBACK dropped(HWND h, UINT m, WPARAM w, LPARAM l) {
    WNDPROC old = (WNDPROC)GetPropW(h, L"AortaWas");
    if (m == WM_DROPFILES) {
        wchar_t p[1024];
        if (DragQueryFileW((HDROP)w, 0, p, 1024)) find(p);
        DragFinish((HDROP)w);
        return 0;
    }
    return CallWindowProcW(old ? old : DefWindowProcW, h, m, w, l);
}
void man_drops(HWND h) {
    g_host = h;
    if (GetPropW(h, L"AortaWas") || !SetPropW(h, L"AortaWas", (HANDLE)GetWindowLongPtrW(h, GWLP_WNDPROC))) return;
    (void)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)dropped);
    DragAcceptFiles(h, TRUE);
    // As administrator Windows would keep what Explorer drops from us.
    (void)ChangeWindowMessageFilterEx(h, WM_DROPFILES, MSGFLT_ALLOW, NULL);
    (void)ChangeWindowMessageFilterEx(h, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    (void)ChangeWindowMessageFilterEx(h, 0x0049, MSGFLT_ALLOW, NULL); // WM_COPYGLOBALDATA
}
