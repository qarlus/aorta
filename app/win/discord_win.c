// Talks to Discord on this PC, through the pipe it has for that. The user makes an app of their own there, which Discord then
// asks them about once; what comes of it is kept encrypted for this Windows account. What is said, and what it means, is in
// `discord.blood`. One thread, asleep until Discord has something to say or, every ten seconds, to see whether it runs.
#include "bar_win.h"
#include <wincrypt.h>
#include <stdio.h>

enum { D_NONE, D_AWAY, D_BUSY, D_ASKS, D_ON, D_NO, D_KEYS, D_ADDRESS, D_OLD, D_SILENT };              // In talk.blood
enum { C_READY = 1, C_CODE, C_IN, C_NO, C_OLD, C_ADDRESS, C_ILL, C_MESSAGE };                         // In discord.blood
enum { SAY_HELLO, SAY_ASK, SAY_TOKEN, SAY_SHOW = 8, SAY_WHERE };
enum { OP_HELLO, OP_TEXT, OP_CLOSE, OP_PING, OP_PONG };
enum { MARK = 0x44530001, MOST = 4 * 1024 * 1024, PIECE = 65536, SAID = 16384, ACTS = 8, TOLDS = 8, AWAY_MS = 10000, FAIL_MS = 60000, WRITE_MS = 3000, A_DAY = 86400 };
#define TEXT_OF(s) (const uint8_t *)(s), strlen(s)

typedef struct Kept { uint32_t mark; char id[24], secret[100], token[512], again[512]; int64_t until; } Kept;
typedef struct Act { uint32_t what; char to[24]; } Act;

static SRWLOCK g_mu = SRWLOCK_INIT;
static uint32_t g_rev, g_state;
static BarCall g_call;
static uint64_t g_since;                          // As a file time: when the user was first seen in voice, or 0
static uint64_t g_left;                           // When Discord last said that they have left
static wchar_t g_app[80];
static BarTold g_told[TOLDS];
static uint32_t g_tolds;
static Act g_acts[ACTS];
static uint32_t g_n;
static Kept g_new;                                // What the user has just filled in
static bool g_fresh, g_drop, g_where;
static HANDLE g_go;
static Kept g_kept;                               // Belongs to the thread
static bool g_ask;                                // The user has pressed the button, so Discord may ask them
static wchar_t g_pipe[80] = L"\\\\.\\pipe\\discord-ipc-";
static char g_web[80] = "https://discord.com";

static void news(void) {
    AcquireSRWLockExclusive(&g_mu);
    g_rev++;
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
}
void bar_discord_news(void) { news(); }
static void is(uint32_t state) {
    AcquireSRWLockExclusive(&g_mu);
    bool same = g_state == state;
    g_state = state;
    ReleaseSRWLockExclusive(&g_mu);
    if (!same) news();
}

// ---- What is kept ----

static void keep(void) {
    wchar_t path[MAX_PATH + 40];
    if (!bar_data_path(L"discord.bin", path, true)) return;
    if (!g_kept.id[0]) { (void)DeleteFileW(path); return; }
    g_kept.mark = MARK;
    DATA_BLOB in = { sizeof g_kept, (BYTE *)&g_kept }, out = { 0 };
    if (CryptProtectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) { bar_write(path, out.pbData, out.cbData); (void)LocalFree(out.pbData); }
}
static void fetch(void) {
    wchar_t path[MAX_PATH + 40];
    static uint8_t b[8192];
    DWORD n = 0;
    HANDLE f = bar_data_path(L"discord.bin", path, false) ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    if (f == INVALID_HANDLE_VALUE) return;
    if (!ReadFile(f, b, sizeof b, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    DATA_BLOB in = { n, b }, out = { 0 };
    if (!n || !CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return;
    if (out.cbData == sizeof g_kept && *(uint32_t *)out.pbData == MARK) memcpy(&g_kept, out.pbData, sizeof g_kept);
    g_kept.id[sizeof g_kept.id - 1] = g_kept.secret[sizeof g_kept.secret - 1] = g_kept.token[sizeof g_kept.token - 1] = g_kept.again[sizeof g_kept.again - 1] = 0;
    SecureZeroMemory(out.pbData, out.cbData);
    (void)LocalFree(out.pbData);
}

// Trades the code of the user's consent, or what the last token came with, for a token. The number of the answer, 200 for one that is any good.
static int trade(bool first, const char *what) {
    static char form[2400];
    char url[120], *t = NULL;
    size_t n = 0;
    int code = 0;
    (void)_snprintf_s(url, sizeof url, _TRUNCATE, "%s/api/v10/oauth2/token", g_web);
    form[aorta_discord_form(first, TEXT_OF(g_kept.id), TEXT_OF(g_kept.secret), TEXT_OF(what), (uint8_t *)form, sizeof form - 1)] = 0;
    if (form[0]) code = bar_web("POST", url, "Content-Type: application/x-www-form-urlencoded\r\n", form, &t, &n);
    if (code == 200) {
        if (aorta_discord_token((const uint8_t *)t, n, bar_now_s(), &g_kept.until, (uint8_t *)g_kept.token, sizeof g_kept.token, (uint8_t *)g_kept.again, sizeof g_kept.again)) keep(); else code = 0;
    }
    SecureZeroMemory(form, sizeof form);
    if (t) SecureZeroMemory(t, n);
    free(t);
    return code;
}

// ---- The pipe ----

typedef struct Pipe { HANDLE h, read, wrote; OVERLAPPED at; uint8_t *b; size_t n, cap; bool asked; } Pipe;

static bool put(Pipe *p, uint32_t op, const void *text, size_t len) {
    OVERLAPPED o = { .hEvent = p->wrote };
    DWORD n = 0;
    uint8_t *b = malloc(8 + len);
    if (!b) return false;
    ((uint32_t *)b)[0] = op;
    ((uint32_t *)b)[1] = (uint32_t)len;
    memcpy(b + 8, text, len);
    bool ok = WriteFile(p->h, b, (DWORD)(8 + len), NULL, &o) || GetLastError() == ERROR_IO_PENDING;
    if (ok && WaitForSingleObject(p->wrote, WRITE_MS) != WAIT_OBJECT_0) { (void)CancelIoEx(p->h, &o); ok = false; (void)GetOverlappedResult(p->h, &o, &n, TRUE); }
    else if (ok) ok = GetOverlappedResult(p->h, &o, &n, FALSE) && n == 8 + len;
    SecureZeroMemory(b, 8 + len);
    free(b);
    return ok;
}
static bool say(Pipe *p, uint32_t op, uint32_t what, const char *t) {
    char out[1024];
    size_t n = aorta_discord_say(what, TEXT_OF(t), (uint8_t *)out, sizeof out);
    bool ok = n && put(p, op, out, n);
    SecureZeroMemory(out, sizeof out);
    return ok;
}
// Asks for the next piece, unless that has been done.
static bool listen(Pipe *p) {
    if (p->asked) return true;
    if (p->cap - p->n < PIECE) {
        uint8_t *more = p->cap < MOST + 2 * PIECE ? realloc(p->b, p->cap + 2 * PIECE) : NULL;
        if (!more) return false;
        p->b = more;
        p->cap += 2 * PIECE;
    }
    memset(&p->at, 0, sizeof p->at);
    p->at.hEvent = p->read;
    p->asked = ReadFile(p->h, p->b + p->n, PIECE, NULL, &p->at) || GetLastError() == ERROR_IO_PENDING;
    return p->asked;
}
static bool got(Pipe *p) {
    DWORD n = 0;
    p->asked = false;
    if (!GetOverlappedResult(p->h, &p->at, &n, FALSE) || n == 0) return false;
    p->n += n;
    return true;
}
static bool open_pipe(Pipe *p) {
    for (int i = 0; i < 10; i++) {
        wchar_t name[96], path[MAX_PATH] = L"";
        (void)swprintf_s(name, ARRAYSIZE(name), L"%s%d", g_pipe, i);
        // Whoever is at the other end may know who asks, but not act as them.
        p->h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (p->h == INVALID_HANDLE_VALUE) continue;
        ULONG who = 0;
        DWORD n = MAX_PATH;
        wchar_t app[80] = L"";
        HANDLE its = GetNamedPipeServerProcessId(p->h, &who) ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, who) : NULL;
        if (its && QueryFullProcessImageNameW(its, 0, path, &n)) bar_voice_app(path, app);
        if (its) (void)CloseHandle(its);
        AcquireSRWLockExclusive(&g_mu);
        (void)wcscpy_s(g_app, 80, app);
        ReleaseSRWLockExclusive(&g_mu);
        return true;
    }
    return false;
}
static void close_pipe(Pipe *p) {
    DWORD n;
    if (p->asked) { (void)CancelIoEx(p->h, &p->at); (void)GetOverlappedResult(p->h, &p->at, &n, TRUE); p->asked = false; }
    (void)CloseHandle(p->h);
    p->n = 0;
}

// What the last message has changed, for the Blood side.
static void share(const BarCall *c, const BarTold *told) {
    AcquireSRWLockExclusive(&g_mu);
    bool talks = false, other = false;
    // Who talks changes all the time, and matters only to who looks.
    BarCall was = g_call;
    for (int i = 0; i < 24; i++) { talks |= was.people[i].talks != c->people[i].talks; was.people[i].talks = c->people[i].talks; }
    was.step = c->step;
    memcpy(was.code, c->code, sizeof was.code);
    other = memcmp(&was, c, sizeof was) != 0;
    g_call = *c;
    memset(g_call.code, 0, sizeof g_call.code);
    if (!c->inside) { if (g_since && c->known) g_left = bar_now(); g_since = 0; } else if (!g_since) g_since = bar_now();
    if (c->step == C_MESSAGE) {
        if (g_tolds == TOLDS) { memmove(g_told, g_told + 1, (TOLDS - 1) * sizeof *g_told); g_tolds--; }
        g_told[g_tolds++] = *told;
        other = true;
    }
    ReleaseSRWLockExclusive(&g_mu);
    if (other || (talks && bar_pref(P_VOICE))) news();
}

// One connection, from the first word to the last. How long to wait before the next: INFINITE until the user has done something.
static DWORD talk(Pipe *p) {
    static uint8_t out[SAID];
    BarCall c = { 0 };
    BarTold told;
    bool again = false;                           // The token has been renewed once
    HANDLE on[2] = { p->read, g_go };
    if (!say(p, OP_HELLO, SAY_HELLO, g_kept.id)) return AWAY_MS;
    for (;;) {
        if (!listen(p)) return AWAY_MS;
        DWORD w = WaitForMultipleObjects(2, on, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 + 1) {
            Act acts[ACTS];
            AcquireSRWLockExclusive(&g_mu);
            bool other = g_fresh || g_drop, where = g_where;
            uint32_t n = g_n;
            memcpy(acts, g_acts, sizeof acts);
            g_n = 0;
            g_where = false;
            ReleaseSRWLockExclusive(&g_mu);
            if (other) return 0;
            if (where && c.known && !say(p, OP_TEXT, SAY_WHERE, "")) return AWAY_MS;
            for (uint32_t i = 0; i < n; i++) if (c.known && !say(p, OP_TEXT, acts[i].what, acts[i].to)) return AWAY_MS;
            continue;
        }
        if (w != WAIT_OBJECT_0 || !got(p)) return AWAY_MS;
        size_t at = 0;
        while (p->n - at >= 8) {
            uint32_t op, len;
            memcpy(&op, p->b + at, 4);
            memcpy(&len, p->b + at + 4, 4);
            if (len > MOST) return FAIL_MS;
            if (p->n - at - 8 < len) break;
            const uint8_t *text = p->b + at + 8;
            at += 8 + len;
            if (op == OP_PING) { if (!put(p, OP_PONG, text, len)) return AWAY_MS; continue; }
            // It doesn't know the app: the id is wrong. Later on it is only closing.
            if (op == OP_CLOSE) { if (c.step == 0 && !c.known) { is(D_KEYS); return INFINITE; } return AWAY_MS; }
            if (op != OP_TEXT) continue;
            size_t n = aorta_discord_heard(text, len, &c, &told, out, sizeof out);
            for (size_t i = 0, from = 0; i < n; i++) if (out[i] == '\n') { if (!put(p, OP_TEXT, out + from, i - from)) return AWAY_MS; from = i + 1; }
            if (c.step == C_READY) {
                if (g_ask) { g_ask = false; is(D_ASKS); if (!say(p, OP_TEXT, SAY_ASK, g_kept.id)) return AWAY_MS; continue; }
                if (!g_kept.token[0]) { is(D_OLD); return INFINITE; }
            }
            if (c.step == C_READY || c.step == C_OLD || c.step == C_CODE) {
                if (c.step == C_OLD && again) { is(D_OLD); return INFINITE; }
                if (c.step != C_READY || g_kept.until - bar_now_s() < A_DAY) {
                    bool first = c.step == C_CODE;
                    char what[512];
                    (void)strcpy_s(what, sizeof what, first ? c.code : g_kept.again);
                    is(D_BUSY);
                    int code = trade(first, what);
                    SecureZeroMemory(what, sizeof what);
                    memset(c.code, 0, sizeof c.code);
                    again = true;
                    // An old one that still has some hours will do when the web doesn't answer.
                    if (code >= 400 && code < 500 && code != 408 && code != 429) { is(first ? D_KEYS : D_OLD); return INFINITE; }
                    if (code != 200 && (first || c.step == C_OLD || g_kept.until <= bar_now_s())) { is(D_SILENT); return first ? INFINITE : FAIL_MS; }
                }
                if (!say(p, OP_TEXT, SAY_TOKEN, g_kept.token)) return AWAY_MS;
                continue;
            }
            if (c.step == C_NO || c.step == C_ADDRESS || c.step == C_ILL) { is(c.step == C_NO ? D_NO : c.step == C_ADDRESS ? D_ADDRESS : D_KEYS); return INFINITE; }
            if (c.step == C_IN) is(D_ON);
            share(&c, &told);
        }
        memmove(p->b, p->b + at, p->n - at);
        p->n -= at;
    }
}

static DWORD WINAPI run(void *arg) {
    Pipe p = { .read = CreateEventW(NULL, TRUE, FALSE, NULL), .wrote = CreateEventW(NULL, TRUE, FALSE, NULL) };
    BarCall none = { 0 };
    (void)arg;
    if (!p.read || !p.wrote) return 0;
    fetch();
    for (;;) {
        DWORD rest = INFINITE;
        AcquireSRWLockExclusive(&g_mu);
        if (g_drop) memset(&g_kept, 0, sizeof g_kept);
        if (g_fresh) { g_kept = g_new; g_ask = true; }
        bool save = g_drop || g_fresh;
        SecureZeroMemory(&g_new, sizeof g_new);
        g_drop = g_fresh = g_where = false;
        g_n = 0;
        ReleaseSRWLockExclusive(&g_mu);
        if (save) keep();
        if (!g_kept.id[0]) is(D_NONE);
        else if (!open_pipe(&p)) { is(D_AWAY); rest = AWAY_MS; }
        else {
            is(D_BUSY);
            rest = talk(&p);
            close_pipe(&p);
            share(&none, NULL);
            if (rest == AWAY_MS) is(D_AWAY);
        }
        (void)WaitForSingleObject(g_go, rest);
    }
}
void bar_discord_start(void) {
    // A test has a Discord of its own, or, with "real", the user's to look at only: what the user does is written down then.
    if (bar_testing()) {
        wchar_t t[64];
        DWORD n = GetEnvironmentVariableW(L"AORTA_DISCORD", t, 64);
        if (n == 0 || n >= 64) return;
        if (wcscmp(t, L"real") != 0) {
            (void)swprintf_s(g_pipe, ARRAYSIZE(g_pipe), L"\\\\.\\pipe\\%s-", t);
            n = GetEnvironmentVariableA("AORTA_DISCORD_WEB", g_web, sizeof g_web);
            if (n == 0 || n >= sizeof g_web) (void)strcpy_s(g_web, sizeof g_web, "http://127.0.0.1:9");
            bar_faces_from(g_web);
        }
    }
    g_go = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_go) (void)bar_spawn(run, NULL, 256);
}

// Discord says the user isn't in voice, but the microphone says otherwise: asks once more. What it first answers can be too early.
void bar_discord_where(void) {
    if (!g_go) return;
    AcquireSRWLockExclusive(&g_mu);
    g_where = true;
    ReleaseSRWLockExclusive(&g_mu);
    (void)SetEvent(g_go);
}
uint32_t bar_discord_inside(uint64_t *since, wchar_t app[80]) {
    AcquireSRWLockShared(&g_mu);
    uint32_t in = !g_call.known ? 0 : g_call.inside ? 2 : 1;
    if (since) *since = in == 1 ? g_left : g_since;
    if (app) (void)wcscpy_s(app, 80, g_app);
    ReleaseSRWLockShared(&g_mu);
    return in;
}

// ---- For the Blood side ----

uint32_t bar_discord_rev(void) { return g_rev; }
uint32_t bar_discord_read(BarCall *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_call;
    uint32_t state = g_state;
    ReleaseSRWLockShared(&g_mu);
    return state;
}
// The next message, once.
uint32_t bar_discord_told(BarTold *out) {
    AcquireSRWLockExclusive(&g_mu);
    uint32_t n = g_tolds;
    if (n) { *out = g_told[0]; g_tolds--; memmove(g_told, g_told + 1, g_tolds * sizeof *g_told); }
    ReleaseSRWLockExclusive(&g_mu);
    return n;
}
void bar_discord_act(uint32_t what, const uint8_t *to, size_t len) {
    char line[48];
    Act a = { .what = what };
    if (!g_go || len >= sizeof a.to) return;
    memcpy(a.to, to, len);
    int n = snprintf(line, sizeof line, "%u %s", what, a.to);
    // Never the user's own Discord in a test.
    if (wcscmp(g_pipe, L"\\\\.\\pipe\\discord-ipc-") == 0 && bar_noted("discord", (const uint8_t *)line, (size_t)n)) return;
    AcquireSRWLockExclusive(&g_mu);
    if (g_n < ACTS) g_acts[g_n++] = a;
    ReleaseSRWLockExclusive(&g_mu);
    (void)SetEvent(g_go);
}
// Without a secret: once more with what there is.
void bar_discord_connect(const uint8_t *id, size_t id_n, const uint8_t *secret, size_t secret_n) {
    if (!g_go || id_n >= sizeof g_new.id || secret_n >= sizeof g_new.secret) return;
    AcquireSRWLockExclusive(&g_mu);
    if (id_n && secret_n) {
        memset(&g_new, 0, sizeof g_new);
        memcpy(g_new.id, id, id_n);
        memcpy(g_new.secret, secret, secret_n);
    } else {
        g_new = g_kept;
        g_new.token[0] = g_new.again[0] = 0;
        g_new.until = 0;
    }
    g_fresh = g_new.id[0] != 0;
    ReleaseSRWLockExclusive(&g_mu);
    (void)SetEvent(g_go);
}
void bar_discord_drop(void) {
    if (!g_go) return;
    AcquireSRWLockExclusive(&g_mu);
    g_drop = true;
    ReleaseSRWLockExclusive(&g_mu);
    (void)SetEvent(g_go);
}
