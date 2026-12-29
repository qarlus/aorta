// Why the bar has ended when it shouldn't have: a few lines in `ended.txt` for each time, so that it can be looked into.
// They say what stopped it, which calls led there, the version, for how long it had run and which panel was open. Nothing of
// what was in the panels, no names of files or people, and it never goes anywhere by itself. `ended.blood` reads it.
#include "bar_win.h"
#include <stdio.h>

enum { MOST = 65536, CALLS = 24 };
static char g_doing[120] = "starting";            // "Aorta 1.2.3, Home open"
static ULONGLONG g_since;
static bool g_updated;
static HANDLE g_said_in, g_said;                  // What Blood says before it stops the program

// ---- The file ----

static void add(const char *text, size_t n) {
    wchar_t path[MAX_PATH + 40];
    DWORD did;
    if (!bar_data_path(L"ended.txt", path, true)) return;
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    if (GetFileSize(f, NULL) >= MOST) {           // The old ones make room.
        wchar_t old[MAX_PATH + 40];
        (void)CloseHandle(f);
        if (!bar_data_path(L"ended-before.txt", old, true) || !MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING)) return;
        f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) return;
    }
    (void)WriteFile(f, text, (DWORD)n, &did, NULL);
    (void)CloseHandle(f);
}
void bar_write_down(const char *what) {
    char line[300];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = _snprintf_s(line, sizeof line, _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, what);
    if (n > 0) add(line, (size_t)n);
}
static void describe(void) {
    char line[300];
    DWORD n;
    char text[16] = "";
    ULONGLONG s = (GetTickCount64() - g_since) / 1000;
    n = sizeof text;
    (void)RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber", RRF_RT_REG_SZ, NULL, text, &n);
    int k = _snprintf_s(line, sizeof line, _TRUNCATE, "  %s, after %llu h %llu min %llu s%s, Windows build %s\r\n", g_doing, s / 3600, s / 60 % 60, s % 60, g_updated ? ", started by an update" : "", text);
    if (k > 0) add(line, (size_t)k);
}

// ---- Which calls led there ----

static const char *place(const void *at, char out[80]) {
    HMODULE m = NULL;
    char file[MAX_PATH] = "";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (const wchar_t *)at, &m)) (void)GetModuleFileNameA(m, file, MAX_PATH);
    const char *name = strrchr(file, '\\');       // Folders have people's names.
    if (m) (void)_snprintf_s(out, 80, _TRUNCATE, "%.40s+%llx", name ? name + 1 : "?", (unsigned long long)((uintptr_t)at - (uintptr_t)m));
    else (void)strcpy_s(out, 80, "?");
    return out;
}
static void calls(void *const *at, int n) {
    char line[80 * CALLS] = "  ", one[80];
    if (n <= 0) return;
    for (int i = 0; i < n; i++) {
        if (i) (void)strcat_s(line, sizeof line, " < ");
        (void)strcat_s(line, sizeof line, place(at[i], one));
    }
    (void)strcat_s(line, sizeof line, "\r\n");
    add(line, strlen(line));
}
static LONG WINAPI crashed(EXCEPTION_POINTERS *e) {
    static volatile LONG once;
    char what[120], where[80];
    void *at[CALLS];
    int n = 0;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    (void)_snprintf_s(what, sizeof what, _TRUNCATE, "crash %08lx in %s", e->ExceptionRecord->ExceptionCode, place(e->ExceptionRecord->ExceptionAddress, where));
    bar_write_down(what);
    describe();
    // If the stack is damaged this may crash in its turn. What is above is written by then.
#if defined(_M_X64)
    CONTEXT c = *e->ContextRecord;
    while (n < CALLS && c.Rip) {
        DWORD64 base = 0, frame = 0;
        void *data = NULL;
        at[n++] = (void *)c.Rip;
        RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(c.Rip, &base, NULL);
        if (f) (void)RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, NULL);
        else if (n == 1 && c.Rsp) { c.Rip = *(const DWORD64 *)c.Rsp; c.Rsp += 8; } // Nowhere, or in a function without a frame
        else break;
    }
#endif
    calls(at, n);
    return EXCEPTION_CONTINUE_SEARCH;
}

// ---- When Blood stops the program ----

// An index out of bounds, a number that doesn't fit: Blood says which and where, and ends the program with 101. It asks for
// the place to say it with `GetStdHandle`, and there is none in a program without a console. Making one with `SetStdHandle`
// would hand it to every program started from here, so the answer is changed for ourselves only.
static HANDLE WINAPI where_to(DWORD which) {
    if (which != STD_ERROR_HANDLE) return GetStdHandle(which);
    if (!g_said) {
        HANDLE in, out;
        DWORD full = PIPE_READMODE_BYTE | PIPE_NOWAIT; // Never waits for a reader: we are the reader.
        if (CreatePipe(&in, &out, NULL, 8192)) { (void)SetNamedPipeHandleState(out, &full, NULL, NULL); g_said_in = in; g_said = out; }
    }
    return g_said;
}
static void listen(void) {
    BYTE *me = (BYTE *)GetModuleHandleW(NULL);
    const IMAGE_NT_HEADERS *h = (const IMAGE_NT_HEADERS *)(me + ((const IMAGE_DOS_HEADER *)me)->e_lfanew);
    DWORD rva = h->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress, was;
    if (!rva) return;
    for (const IMAGE_IMPORT_DESCRIPTOR *d = (const IMAGE_IMPORT_DESCRIPTOR *)(me + rva); d->Name; d++) {
        if (_stricmp((const char *)me + d->Name, "kernel32.dll") != 0 || !d->OriginalFirstThunk) continue;
        const IMAGE_THUNK_DATA *name = (const IMAGE_THUNK_DATA *)(me + d->OriginalFirstThunk);
        for (IMAGE_THUNK_DATA *to = (IMAGE_THUNK_DATA *)(me + d->FirstThunk); name->u1.AddressOfData; name++, to++) {
            if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal) || strcmp((const char *)((const IMAGE_IMPORT_BY_NAME *)(me + name->u1.AddressOfData))->Name, "GetStdHandle") != 0) continue;
            if (!VirtualProtect(to, sizeof *to, PAGE_READWRITE, &was)) return;
            to->u1.Function = (ULONGLONG)(uintptr_t)where_to;
            (void)VirtualProtect(to, sizeof *to, was, &was);
            return;
        }
    }
}
// Blood's runtime calls this once it has said what is wrong, right before it ends the program.
void blood_restore_abnormal_exit(void) {
    static volatile LONG once;
    char said[1200], line[1300];
    void *at[CALLS];
    DWORD n = 0;
    if (!g_since || InterlockedExchange(&once, 1)) return;
    bar_write_down("stopped by Blood");
    if (g_said_in && PeekNamedPipe(g_said_in, NULL, 0, NULL, &n, NULL) && n && ReadFile(g_said_in, said, sizeof said - 1, &n, NULL)) {
        while (n && (uint8_t)said[n - 1] <= ' ') n--;
        for (DWORD i = 0; i < n; i++) if ((uint8_t)said[i] < ' ') said[i] = ' ';
        said[n] = 0;
        int k = _snprintf_s(line, sizeof line, _TRUNCATE, "  %s\r\n", said);
        if (k > 0) add(line, (size_t)k);
    }
    describe();
    calls(at, RtlCaptureStackBackTrace(1, CALLS, at, NULL));
}

// ---- For the UI thread ----

void bar_ended_start(void) {
    ULONG room = 32768;                           // Enough to write it down when the stack is what has run out
    g_since = GetTickCount64();
    g_updated = wcsstr(GetCommandLineW(), L"--after ") != NULL;
    (void)SetThreadStackGuarantee(&room);
    (void)SetUnhandledExceptionFilter(crashed);
    listen();
}
void bar_ended_doing(const uint8_t *text, size_t n) {
    if (n >= sizeof g_doing) n = sizeof g_doing - 1;
    g_doing[n] = 0;
    memcpy(g_doing, text, n);
}
// The end of the file. What it begins with may be half a line.
size_t bar_ended_read(uint8_t *out, size_t cap) {
    wchar_t path[MAX_PATH + 40];
    DWORD n = 0, size;
    if (!bar_data_path(L"ended.txt", path, false)) return 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    size = GetFileSize(f, NULL);
    if (size != INVALID_FILE_SIZE && size > cap) (void)SetFilePointer(f, -(LONG)cap, NULL, FILE_END);
    if (!ReadFile(f, out, (DWORD)cap, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    return n;
}
void bar_ended_show(void) {
    wchar_t path[MAX_PATH + 40];
    if (!bar_data_path(L"ended.txt", path, false)) return;
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) bar_link((const uint8_t *)"ended.txt", 9); else bar_open(path, true);
}
// Kept, but no longer spoken of.
void bar_ended_forget(void) {
    wchar_t path[MAX_PATH + 40], old[MAX_PATH + 40];
    if (bar_data_path(L"ended.txt", path, false) && bar_data_path(L"ended-before.txt", old, false)) (void)MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
}
// Opens an address. In a test it is only written down.
void bar_link(const uint8_t *text, size_t n) {
    wchar_t wide[2100], path[MAX_PATH + 40];
    if (n == 0 || n >= ARRAYSIZE(wide)) return;
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) { if (bar_data_path(L"opened.txt", path, true)) bar_write(path, text, n); return; }
    int k = MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)n, wide, ARRAYSIZE(wide) - 1);
    wide[k] = 0;
    if (k > 0) bar_open(wide, true);
}
