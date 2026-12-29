// `aorta todo add "Call Ada"`: asks the bar that is running to do something, from a terminal, a script or an agent. The
// words go through a pipe that only this user can write to, the UI thread does it, and what it says is printed here.
// `aorta mcp` offers the same to agents as tools, line by line over standard input and output (Model Context Protocol).
// What the words mean is in `orders.blood`.
#include "bar_win.h"
#include <shellapi.h>
#include <stdio.h>

enum { WORDS = 8192, SAID = 65536, LONGEST = 1 << 20, PATIENCE = 5000 };

static bool pipe_name(wchar_t out[96]) {
    wchar_t only[64];                             // Each data folder has its own bar.
    return bar_only_name(only) && swprintf_s(out, 96, L"\\\\.\\pipe\\%s", wcschr(only, L'\\') + 1) > 0;
}

// ---- In the bar ----

static SRWLOCK g_mu = SRWLOCK_INIT;
static HANDLE g_done;
static char g_words[WORDS], g_said[SAID];
static size_t g_words_n, g_said_n;                // Of the words: 0 once the UI thread has taken them.

// Reads or writes, but not for longer than it takes a program that means it.
static bool move(HANDLE p, HANDLE ev, bool out, void *b, DWORD n, DWORD *did) {
    OVERLAPPED o = { .hEvent = ev };
    (void)ResetEvent(ev);
    if (!(out ? WriteFile(p, b, n, NULL, &o) : ReadFile(p, b, n, NULL, &o)) && GetLastError() != ERROR_IO_PENDING) return false;
    if (WaitForSingleObject(ev, PATIENCE) != WAIT_OBJECT_0) (void)CancelIoEx(p, &o);
    return GetOverlappedResult(p, &o, did, TRUE);
}
static DWORD WINAPI serve(void *arg) {
    static char in[WORDS], out[SAID];
    wchar_t name[96];
    HANDLE p = INVALID_HANDLE_VALUE, ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    (void)arg;
    if (!ev || !pipe_name(name)) return 1;
    // During an update the older copy still has it for a moment.
    while ((p = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, SAID, WORDS, 0, NULL)) == INVALID_HANDLE_VALUE) Sleep(1000);
    for (;;) {
        OVERLAPPED o = { .hEvent = ev };
        DWORD n = 0, k;
        (void)ResetEvent(ev);
        if (!ConnectNamedPipe(p, &o) && GetLastError() == ERROR_IO_PENDING) (void)GetOverlappedResult(p, &o, &k, TRUE);
        if (move(p, ev, false, in, sizeof in, &n) && n) {
            (void)ResetEvent(g_done);
            AcquireSRWLockExclusive(&g_mu);
            memcpy(g_words, in, n);
            g_words_n = n;
            ReleaseSRWLockExclusive(&g_mu);
            bar_changed();
            bool ok = WaitForSingleObject(g_done, PATIENCE) == WAIT_OBJECT_0;
            AcquireSRWLockExclusive(&g_mu);
            g_words_n = 0;                        // Too late is not at all.
            size_t m = ok ? g_said_n : 0;
            memcpy(out, g_said, m);
            ReleaseSRWLockExclusive(&g_mu);
            // The other side takes it before the pipe is let go, or has gone itself.
            if (m && move(p, ev, true, out, (DWORD)m, &k)) (void)move(p, ev, false, in, 1, &k);
        }
        (void)DisconnectNamedPipe(p);
    }
}

// The `aorta` command: this program, marked as one for a terminal so that shells wait for it, in a folder that is in the PATH.
static bool command_path(wchar_t out[MAX_PATH + 40]) {
    wchar_t dir[MAX_PATH];
    if (GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0)) return bar_data_path(L"aorta.exe", out, true);
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    return n && n < MAX_PATH && swprintf_s(out, MAX_PATH + 40, L"%s\\Microsoft\\WindowsApps\\aorta.exe", dir) > 0;
}
static WORD *subsystem(uint8_t *b, size_t n) {
    IMAGE_DOS_HEADER *d = (IMAGE_DOS_HEADER *)b;
    if (n < sizeof *d || d->e_magic != IMAGE_DOS_SIGNATURE || (size_t)d->e_lfanew + sizeof(IMAGE_NT_HEADERS) > n) return NULL;
    IMAGE_NT_HEADERS *h = (IMAGE_NT_HEADERS *)(b + d->e_lfanew);
    return h->Signature == IMAGE_NT_SIGNATURE ? &h->OptionalHeader.Subsystem : NULL;
}
static uint8_t *whole(const wchar_t *path, DWORD *n) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    DWORD size = GetFileSize(f, NULL);
    uint8_t *b = size != INVALID_FILE_SIZE && size < 64000000 ? malloc(size) : NULL;
    if (b && (!ReadFile(f, b, size, n, NULL) || *n != size)) { free(b); b = NULL; }
    (void)CloseHandle(f);
    return b;
}
// Only a file that is this program in some version is ever replaced or removed.
static bool ours(const wchar_t *path) {
    static const wchar_t mark[] = L"AortaEdge";
    DWORD n = 0;
    uint8_t *b = whole(path, &n);
    bool found = false;
    for (DWORD i = 0; b && !found && i + sizeof mark <= n; i += 2) found = memcmp(b + i, mark, sizeof mark) == 0;
    free(b);
    return found;
}
static volatile LONG g_command;                   // Whether it is there
static DWORD WINAPI command(void *arg) {
    size_t what = (size_t)arg;                    // 0: brings one that is there up to date. 1: takes it away. 2: puts it there.
    wchar_t to[MAX_PATH + 40], me[MAX_PATH], new[MAX_PATH + 48], old[MAX_PATH + 48];
    DWORD n = 0, was = 0, did, k = GetModuleFileNameW(NULL, me, MAX_PATH);
    if (!k || k >= MAX_PATH || !command_path(to)) return 1;
    (void)swprintf_s(new, ARRAYSIZE(new), L"%s.new", to);
    (void)swprintf_s(old, ARRAYSIZE(old), L"%s.old", to);
    bool there = GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES;
    (void)DeleteFileW(old);
    if ((there && !ours(to)) || (!there && what != 2)) { (void)InterlockedExchange(&g_command, 0); bar_changed(); return 1; }
    if (what == 1) {
        // One that runs can't be deleted, but it can be called something else.
        if (!DeleteFileW(to)) (void)MoveFileExW(to, old, MOVEFILE_REPLACE_EXISTING);
    } else {
        uint8_t *b = whole(me, &n), *now = there ? whole(to, &was) : NULL;
        WORD *s = b ? subsystem(b, n) : NULL;
        if (s) {
            *s = IMAGE_SUBSYSTEM_WINDOWS_CUI;
            if (!now || was != n || memcmp(now, b, n) != 0) {
                HANDLE f = CreateFileW(new, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, b, n, &did, NULL) && did == n;
                if (f != INVALID_HANDLE_VALUE) (void)CloseHandle(f);
                if (ok && !MoveFileExW(new, to, MOVEFILE_REPLACE_EXISTING) && MoveFileExW(to, old, MOVEFILE_REPLACE_EXISTING)) ok = MoveFileExW(new, to, 0);
                (void)DeleteFileW(new);
            }
        }
        free(b);
        free(now);
    }
    (void)InterlockedExchange(&g_command, GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES);
    bar_changed();
    return 0;
}
static void do_command(size_t what) {
    HANDLE h = CreateThread(NULL, 256 * 1024, command, (void *)what, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h);
}
uint32_t bar_command(void) { return g_command != 0; }
void bar_set_command(uint32_t on) { do_command(on ? 2 : 1); }

void bar_orders_start(void) {
    if (g_done) return;
    if ((g_done = CreateEventW(NULL, TRUE, FALSE, NULL)) == NULL) return;
    HANDLE h = CreateThread(NULL, 128 * 1024, serve, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h) (void)CloseHandle(h);
    do_command(0);
}
// What somebody asks for, one word per line. 0: nothing.
size_t bar_order(uint8_t *out, size_t cap) {
    if (!g_words_n) return 0;                     // Nearly always
    AcquireSRWLockExclusive(&g_mu);
    size_t n = g_words_n <= cap ? g_words_n : 0;
    memcpy(out, g_words, n);
    g_words_n = 0;
    ReleaseSRWLockExclusive(&g_mu);
    return n;
}
void bar_order_done(uint32_t code, const uint8_t *text, size_t n) {
    AcquireSRWLockExclusive(&g_mu);
    if (n > SAID - 1) n = SAID - 1;
    g_said[0] = (char)('0' + (code & 7));
    memcpy(g_said + 1, text, n);
    g_said_n = n + 1;
    ReleaseSRWLockExclusive(&g_mu);
    (void)SetEvent(g_done);
}

// ---- In the copy that asks ----

static void print(const char *t, size_t n) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD did;
    if (!h || h == INVALID_HANDLE_VALUE) {        // The program for the bar, typed in a terminal
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
        h = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return;
    }
    DWORD mode;
    if (GetConsoleMode(h, &mode)) {
        wchar_t *w = malloc((n + 1) * sizeof *w);
        int k = w ? MultiByteToWideChar(CP_UTF8, 0, t, (int)n, w, (int)n) : 0;
        if (k > 0) (void)WriteConsoleW(h, w, (DWORD)k, &did, NULL);
        free(w);
        return;
    }
    while (n && WriteFile(h, t, (DWORD)n, &did, NULL) && did) { t += did; n -= did; }
}
// Gives the number the bar answers with, and its text.
static uint32_t tell(const char *words, size_t n, char *said, size_t *said_n) {
    static const char none[] = "Aorta isn't running.", busy[] = "Aorta doesn't answer.";
    wchar_t name[96];
    DWORD got = 0, mode = PIPE_READMODE_MESSAGE, did;
    HANDLE p = INVALID_HANDLE_VALUE;
    bool there = true;
    if (pipe_name(name)) for (ULONGLONG t = GetTickCount64(); GetTickCount64() - t < PATIENCE;) {
        p = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (p != INVALID_HANDLE_VALUE) break;
        there = GetLastError() == ERROR_PIPE_BUSY; // Between two questions it isn't there for a blink.
        if (!there && GetTickCount64() - t > 600) break;
        Sleep(20);
    }
    if (p != INVALID_HANDLE_VALUE) {
        if (SetNamedPipeHandleState(p, &mode, NULL, NULL) && WriteFile(p, words, (DWORD)n, &did, NULL) && ReadFile(p, said, SAID, &got, NULL) && got) (void)WriteFile(p, "", 1, &did, NULL); else got = 0;
        (void)CloseHandle(p);
        there = true;
    }
    if (got) { *said_n = got - 1; uint32_t code = (uint32_t)(said[0] - '0'); memmove(said, said + 1, got - 1); return code; }
    const char *why = there ? busy : none;
    *said_n = strlen(why);
    memcpy(said, why, *said_n);
    return 3;
}
// One request a line, one answer a line, until whoever started this has enough.
static void mcp(char *said) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    size_t have = 0, cap = 65536, n;
    char *b = malloc(cap), *out = malloc(SAID * 2 + 4096), words[WORDS];
    DWORD got;
    while (b && out && ReadFile(in, b + have, (DWORD)(cap - have), &got, NULL) && got) {
        have += got;
        for (char *end; (end = memchr(b, '\n', have)) != NULL;) {
            size_t line = (size_t)(end - b), k = aorta_mcp_words((const uint8_t *)b, line, (uint8_t *)words, sizeof words);
            uint32_t code = 0;
            n = 0;
            if (k) code = tell(words, k, said, &n);
            size_t m = aorta_mcp_answer((const uint8_t *)b, line, code, (const uint8_t *)said, n, (uint8_t *)out, SAID * 2 + 4096);
            if (m) print(out, m);
            have -= line + 1;
            memmove(b, end + 1, have);
        }
        if (have == cap) {
            if (cap >= LONGEST) break;
            char *more = realloc(b, cap * 2);
            if (!more) break;
            b = more;
            cap *= 2;
        }
    }
}
// Called before anything else. Comes back only when this copy is to be the bar.
void bar_command_line(void) {
    static char said[SAID];
    char words[WORDS];
    int c = 0;
    size_t n = 0, m = 0;
    uint8_t *me = (uint8_t *)GetModuleHandleW(NULL);
    const WORD *sub = subsystem(me, 4096);
    bool terminal = sub && *sub == IMAGE_SUBSYSTEM_WINDOWS_CUI;
    // Nearly every start is that of the bar. Splitting the line properly takes shell32, which the bar can do without until its
    // first picture is there, so only look at how the first word begins.
    const wchar_t *w = GetCommandLineW();
    for (bool in = false; *w && (in || (*w != L' ' && *w != L'\t')); w++) if (*w == L'"') in = !in;
    while (*w == L' ' || *w == L'\t') w++;
    if (!terminal && (!*w || (*w == L'-' && wcsncmp(w, L"--help", 6) != 0))) return;
    wchar_t **v = CommandLineToArgvW(GetCommandLineW(), &c);
    if (v && c > 1 && _wcsicmp(v[1], L"mcp") == 0) { mcp(said); ExitProcess(0); }
    for (int i = 1; v && i < c; i++) {
        int k = WideCharToMultiByte(CP_UTF8, 0, v[i], -1, words + n, (int)(sizeof words - n), NULL, NULL);
        if (k <= 0) { print("That is too long.\r\n", 19); ExitProcess(2); }
        for (char *p = words + n; *p; p++) if ((uint8_t)*p < ' ') *p = ' ';
        n += (size_t)k;
        words[n - 1] = '\n';
    }
    // Help needs no bar.
    uint32_t code = 0;
    m = aorta_order_alone((const uint8_t *)words, n, (uint8_t *)said, sizeof said);
    if (!m) code = tell(words, n, said, &m);
    print(said, m);
    print("\r\n", 2);
    ExitProcess(code);
}
