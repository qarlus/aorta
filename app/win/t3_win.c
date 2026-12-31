// The threads of T3 Code. Those of this PC come from the database it keeps, which is only read, and only when it has changed.
// Those of servers come over the web: a link for pairing is traded once for a session that may read and nothing else. The
// session belongs to a key made here, and every request proves that with a signature. What the texts mean, and what they have
// to say, is in `agents.blood`. One thread for this PC, one for the servers, both asleep in between.
#include "bar_win.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <stdio.h>

enum { T_NONE, T_TOLD, T_MISSING, T_NEW, T_SILENT, T_ENDED };                          // In agents.blood
enum { L_NONE, L_BUSY, L_DONE, L_SILENT, L_REFUSED, L_OWN, L_FULL, L_NOBODY = 8, L_MANY }; // In t3.blood
enum { PEERS = 8, SITES = PEERS + 1, ROWS = 64, TOKEN = 4096, MOST = 8 * 1024 * 1024 };
enum { HERE_MS = 2000, AWAY_MS = 10000, GONE_MS = 60000, OPEN_MS = 5000, FAR_MS = 15000, IDLE_FAR_MS = 120000, FAIL_MS = 30000, IDLE_MS = 10 * 60000, MARK = 0x33540001 };
#define TEXT_OF(s) (const uint8_t *)(s), strlen(s)

// ---- SQLite comes with Windows ----
typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
int sqlite3_open_v2(const char *path, sqlite3 **db, int flags, const char *vfs);
int sqlite3_close(sqlite3 *db);
int sqlite3_busy_timeout(sqlite3 *db, int ms);
int sqlite3_prepare_v2(sqlite3 *db, const char *sql, int n, sqlite3_stmt **st, const char **tail);
int sqlite3_step(sqlite3_stmt *st);
const unsigned char *sqlite3_column_text(sqlite3_stmt *st, int i);
int sqlite3_column_bytes(sqlite3_stmt *st, int i);
int sqlite3_finalize(sqlite3_stmt *st);

// A server as it is kept: all of it encrypted for this Windows account.
typedef struct Peer { char id[64], name[48], address[224]; uint8_t key[sizeof(BCRYPT_ECCKEY_BLOB) + 96]; char token[TOKEN]; int64_t until; } Peer;

static SRWLOCK g_mu = SRWLOCK_INIT;
static BarSite g_site[SITES];                     // 0 is this PC
static BarAgent *g_rows[SITES];                   // As many as g_site[i].n
static uint32_t g_rev, g_link_state;
static char g_link[2048], g_drop[64];             // What the thread of the servers has to do next
static uint32_t g_peers;
static volatile LONG g_want;                      // 0 nobody looks, 1 only the bar, 2 the panel
static HANDLE g_here, g_far;
static Peer *g_peer;                              // Belongs to the thread of the servers
static BCRYPT_KEY_HANDLE g_peer_key[PEERS];       // Cached P256 handles, owned by look_far
static uint64_t g_far_hash[PEERS];
static size_t g_far_len[PEERS];
static int64_t g_far_at[PEERS];
static char g_far_etag[PEERS][128];
static bool g_far_more[PEERS];

static void drop_peer_key(uint32_t i) {
    if (i < PEERS && g_peer_key[i]) { (void)BCryptDestroyKey(g_peer_key[i]); g_peer_key[i] = NULL; }
}
static BCRYPT_KEY_HANDLE peer_key(uint32_t i) {
    if (i >= PEERS) return NULL;
    if (!g_peer_key[i]) {
        (void)BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, NULL, BCRYPT_ECCPRIVATE_BLOB, &g_peer_key[i], (PUCHAR)g_peer[i].key, sizeof g_peer[i].key, 0);
    }
    return g_peer_key[i];
}
static uint64_t fnv64(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static bool nobody(void) {
    LASTINPUTINFO in = { .cbSize = sizeof in };
    return GetLastInputInfo(&in) && GetTickCount() - in.dwTime > IDLE_MS;
}
static void news(void) {
    AcquireSRWLockExclusive(&g_mu);
    g_rev++;
    ReleaseSRWLockExclusive(&g_mu);
    bar_changed();
}
// What a computer has said. Only a difference wakes the bar.
static void tell(uint32_t site, uint32_t state, const BarAgent *rows, uint32_t n) {
    BarAgent *copy = n ? malloc(n * sizeof *copy) : NULL;
    if (copy) memcpy(copy, rows, n * sizeof *copy); else n = 0;
    AcquireSRWLockExclusive(&g_mu);
    BarSite *s = &g_site[site];
    bool same = s->state == state && s->n == n && (n == 0 || memcmp(g_rows[site], copy, n * sizeof *copy) == 0);
    BarAgent *old = same ? copy : g_rows[site];
    if (!same) { g_rows[site] = copy; s->n = n; s->state = state; g_rev++; }
    ReleaseSRWLockExclusive(&g_mu);
    free(old);
    if (!same) bar_changed();
}

// ---- This PC ----

// AORTA_T3: in a test, the folder of T3 Code. "real": the user's own after all.
static bool home(const wchar_t *rest, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH] = L"";
    DWORD n = 0;
    if (bar_testing()) {
        n = GetEnvironmentVariableW(L"AORTA_T3", dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return false;
        if (wcscmp(dir, L"real") != 0) return _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\%s", dir, rest) >= 0;
    }
    n = GetEnvironmentVariableW(L"T3CODE_HOME", dir, MAX_PATH);
    if (n && n < MAX_PATH) return _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\%s", dir, rest) >= 0;
    n = GetEnvironmentVariableW(L"USERPROFILE", dir, MAX_PATH);
    return n && n < MAX_PATH && _snwprintf_s(out, MAX_PATH, _TRUNCATE, L"%s\\.t3\\%s", dir, rest) >= 0;
}
static HANDLE peep(const wchar_t *path) { return CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL); }
// Another number whenever something was written, and next to nothing to ask for. 0: there is no database.
static uint64_t stamp(const wchar_t *db) {
    wchar_t wal[MAX_PATH + 8];
    BY_HANDLE_FILE_INFORMATION i;
    // What is new goes to a second file first. The time in the folder lags behind; only an open file tells the real one.
    (void)swprintf_s(wal, ARRAYSIZE(wal), L"%s-wal", db);
    HANDLE f = peep(wal);
    if (f == INVALID_HANDLE_VALUE) f = peep(db);
    if (f == INVALID_HANDLE_VALUE) return 0;
    bool ok = GetFileInformationByHandle(f, &i);
    (void)CloseHandle(f);
    return ok ? (((uint64_t)i.ftLastWriteTime.dwHighDateTime << 32 | i.ftLastWriteTime.dwLowDateTime) ^ (uint64_t)i.nFileSizeLow << 40) | 1 : 0;
}
static bool own_id(char out[64]) {
    wchar_t path[MAX_PATH];
    DWORD n = 0;
    out[0] = 0;
    HANDLE f = home(L"userdata\\environment-id", path) ? peep(path) : INVALID_HANDLE_VALUE;
    if (f == INVALID_HANDLE_VALUE) return false;
    if (!ReadFile(f, out, 63, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    while (n && (uint8_t)out[n - 1] <= ' ') n--;
    out[n] = 0;
    return n > 0;
}
static uint32_t read_here(const wchar_t *path, BarAgent rows[ROWS], uint32_t *n) {
    static char ask[8192];
    char utf[MAX_PATH * 3];
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    uint32_t state = T_SILENT;
    if (!ask[0]) ask[aorta_t3_ask((uint8_t *)ask, sizeof ask - 1)] = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, path, -1, utf, sizeof utf, NULL, NULL)) return state;
    // Open only as long as it takes: T3 Code may want to replace the file.
    if (sqlite3_open_v2(utf, &db, 1, NULL) == 0) {
        (void)sqlite3_busy_timeout(db, 500);
        // A question that makes no sense there: T3 Code has changed since this was written.
        if (sqlite3_prepare_v2(db, ask, -1, &st, NULL) == 1) state = T_NEW;
        else if (st && sqlite3_step(st) == 100) {
            const unsigned char *t = sqlite3_column_text(st, 0);
            size_t got = t ? aorta_t3_threads(t, (size_t)sqlite3_column_bytes(st, 0), bar_now_s(), 0, rows, ROWS) : ROWS + 1;
            state = got > ROWS ? T_NEW : T_TOLD;
            *n = got > ROWS ? 0 : (uint32_t)got;
        }
        if (st) (void)sqlite3_finalize(st);
    }
    (void)sqlite3_close(db);
    return state;
}
static DWORD WINAPI look_here(void *arg) {
    BarAgent *rows = calloc(ROWS, sizeof *rows);
    uint64_t was = 0;
    ULONGLONG asked = 0;
    int failed = 0;
    (void)arg;
    if (!rows) return 0;
    for (;;) {
        DWORD rest = INFINITE;
        if (g_want) {
            wchar_t path[MAX_PATH];
            uint64_t now = home(L"userdata\\statev2.sqlite", path) ? stamp(path) : 0;
            rest = now == 0 ? GONE_MS : nobody() ? AWAY_MS : HERE_MS;
            if (now == 0) { tell(0, T_MISSING, NULL, 0); was = 0; }
            // Once in a while also without news: what is old leaves the list.
            else if (now != was || GetTickCount64() - asked > 10 * 60000) {
                uint32_t n = 0;
                memset(rows, 0, ROWS * sizeof *rows);
                uint32_t state = read_here(path, rows, &n);
                failed = state == T_SILENT ? failed + 1 : 0;
                // It may be busy for a moment.
                if (state != T_SILENT || failed > 5) tell(0, state, rows, n);
                if (state != T_SILENT) { was = now; asked = GetTickCount64(); }
                if (state == T_NEW) rest = GONE_MS;
                char id[64];
                if (own_id(id)) {
                    AcquireSRWLockExclusive(&g_mu);
                    memcpy(g_site[0].id, id, sizeof id);
                    ReleaseSRWLockExclusive(&g_mu);
                }
            }
        }
        (void)WaitForSingleObject(g_here, rest);
    }
}

// ---- The servers, as they are kept ----

static void keep(void) {
    wchar_t path[MAX_PATH + 40];
    if (!bar_data_path(L"t3.bin", path, true)) return;
    if (g_peers == 0) { (void)DeleteFileW(path); return; }
    size_t n = 4 + g_peers * sizeof(Peer);
    uint8_t *all = malloc(n);
    if (!all) return;
    *(uint32_t *)all = MARK;
    memcpy(all + 4, g_peer, n - 4);
    DATA_BLOB in = { (DWORD)n, all }, out = { 0 };
    if (CryptProtectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) { bar_write(path, out.pbData, out.cbData); (void)LocalFree(out.pbData); }
    SecureZeroMemory(all, n);
    free(all);
}
static void fetch(void) {
    wchar_t path[MAX_PATH + 40];
    HANDLE f = bar_data_path(L"t3.bin", path, false) ? peep(path) : INVALID_HANDLE_VALUE;
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD size = GetFileSize(f, NULL), n = 0;
    uint8_t *b = size < 1024 * 1024 ? malloc(size + 1) : NULL;
    if (b && !ReadFile(f, b, size, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    DATA_BLOB in = { n, b }, out = { 0 };
    if (n && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        size_t many = out.cbData > 4 ? (out.cbData - 4) / sizeof(Peer) : 0;
        if (many && many <= PEERS && *(uint32_t *)out.pbData == MARK && out.cbData == 4 + many * sizeof(Peer)) { memcpy(g_peer, out.pbData + 4, many * sizeof(Peer)); g_peers = (uint32_t)many; }
        SecureZeroMemory(out.pbData, out.cbData);
        (void)LocalFree(out.pbData);
    }
    free(b);
}
// The list for the Blood side, after one came or went.
static void show_peers(void) {
    BarAgent *old[PEERS];
    AcquireSRWLockExclusive(&g_mu);
    for (uint32_t i = 0; i < PEERS; i++) {
        BarSite *s = &g_site[i + 1];
        old[i] = g_rows[i + 1];
        g_rows[i + 1] = NULL;
        memset(s, 0, sizeof *s);
        if (i < g_peers) { memcpy(s->id, g_peer[i].id, sizeof s->id); memcpy(s->name, g_peer[i].name, sizeof s->name); }
    }
    g_rev++;
    ReleaseSRWLockExclusive(&g_mu);
    for (int i = 0; i < PEERS; i++) free(old[i]);
    bar_changed();
}

// ---- Talking to them ----

static bool sum(const void *b, size_t n, uint8_t out[32]) { return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)b, (ULONG)n, out, 32) == 0; }
static bool new_key(uint8_t out[sizeof(BCRYPT_ECCKEY_BLOB) + 96]) {
    BCRYPT_KEY_HANDLE k = NULL;
    ULONG n = 0;
    bool ok = BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, &k, 256, 0) == 0 && BCryptFinalizeKeyPair(k, 0) == 0
        && BCryptExportKey(k, NULL, BCRYPT_ECCPRIVATE_BLOB, out, sizeof(BCRYPT_ECCKEY_BLOB) + 96, &n, 0) == 0 && n == sizeof(BCRYPT_ECCKEY_BLOB) + 96;
    if (k) (void)BCryptDestroyKey(k);
    return ok;
}
// The headers that prove a request comes from here, at the end of `head`.
static bool prove(const Peer *p, BCRYPT_KEY_HANDLE cached_k, const char *method, const char *url, const char *token, char *head, size_t cap) {
    static const char k_hex[] = "0123456789abcdef";
    uint8_t chance[16], sig[64], hash[32], ath[32];
    char once[33] = "", said[2048], letters[100];
    BCRYPT_KEY_HANDLE k = cached_k;
    ULONG got = 0;
    if (BCryptGenRandom(NULL, chance, sizeof chance, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0 || (token && !sum(token, strlen(token), ath))) return false;
    for (int i = 0; i < 16; i++) { once[2 * i] = k_hex[chance[i] >> 4]; once[2 * i + 1] = k_hex[chance[i] & 15]; }
    size_t n = aorta_t3_proof(TEXT_OF(method), TEXT_OF(url), p->key + sizeof(BCRYPT_ECCKEY_BLOB), 64, TEXT_OF(once), bar_now_s(), ath, token ? 32 : 0, (uint8_t *)said, sizeof said - 1);
    said[n] = 0;
    if (n == 0 || !sum(said, n, hash)) return false;
    if (!k && BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, NULL, BCRYPT_ECCPRIVATE_BLOB, &k, (PUCHAR)p->key, sizeof p->key, 0) != 0) return false;
    bool ok = BCryptSignHash(k, NULL, hash, sizeof hash, sig, sizeof sig, &got, 0) == 0 && got == sizeof sig;
    if (!cached_k) (void)BCryptDestroyKey(k);
    letters[ok ? aorta_t3_letters(sig, sizeof sig, (uint8_t *)letters, sizeof letters - 1) : 0] = 0;
    size_t at = strlen(head);
    return ok && _snprintf_s(head + at, cap - at, _TRUNCATE, token ? "DPoP: %s.%s\r\nAuthorization: DPoP %s\r\n" : "DPoP: %s.%s\r\n", said, letters, token) > 0;
}
// The answer, to be freed, and its number. 0: nobody answered.
static int bar_web_ex(const char *method, const char *url, const char *head, const char *body, char *etag, size_t etag_cap, char **answer, size_t *len) {
    static HINTERNET volatile g_web;
    HINTERNET s = g_web;
    wchar_t at[400], host[256], verb[8], wbuf[1024];
    URL_COMPONENTS u = { .dwStructSize = sizeof u, .lpszHostName = host, .dwHostNameLength = ARRAYSIZE(host), .dwUrlPathLength = (DWORD)-1 };
    HINTERNET c = NULL, r = NULL;
    DWORD code = 0, n = sizeof code, got = 0, never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER, packed = WINHTTP_DECOMPRESSION_FLAG_ALL;
    size_t cap = 16384;
    *answer = NULL;
    *len = 0;
    if (!s) {
        s = WinHttpOpen(L"Aorta", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
        if (s) (void)WinHttpSetTimeouts(s, 6000, 6000, 10000, 10000);
        if (s) (void)WinHttpSetOption(s, WINHTTP_OPTION_DECOMPRESSION, &packed, sizeof packed);
        // Another thread may have been here in the meantime.
        HINTERNET first = s ? InterlockedCompareExchangePointer(&g_web, s, NULL) : NULL;
        if (first) { (void)WinHttpCloseHandle(s); s = first; }
    }
    if (!s || swprintf_s(at, ARRAYSIZE(at), L"%hs", url) < 0 || !WinHttpCrackUrl(at, 0, 0, &u)) return 0;
    (void)swprintf_s(verb, ARRAYSIZE(verb), L"%hs", method);
    size_t hn = strlen(head) + 1;
    wchar_t *wide = hn <= ARRAYSIZE(wbuf) ? wbuf : calloc(hn, sizeof *wide);
    if (wide) {
        if (hn <= ARRAYSIZE(wbuf)) wide[0] = 0;
        (void)MultiByteToWideChar(CP_UTF8, 0, head, -1, wide, (int)hn);
    }
    c = WinHttpConnect(s, host, u.nPort, 0);
    if (c && wide) r = WinHttpOpenRequest(c, verb, u.lpszUrlPath, NULL, NULL, NULL, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    DWORD bn = body ? (DWORD)strlen(body) : 0;
    // What proves who we are goes to this address and nowhere else.
    if (r && WinHttpSetOption(r, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never) && WinHttpSendRequest(r, hn > 1 ? wide : NULL, hn > 1 ? (DWORD)-1 : 0, (void *)body, bn, bn, 0) && WinHttpReceiveResponse(r, NULL)
        && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &n, NULL)) {
        if (code == 200 && etag && etag_cap > 1) {
            wchar_t we[128];
            DWORD wlen = sizeof we;
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_ETAG, NULL, we, &wlen, NULL)) {
                int m = WideCharToMultiByte(CP_UTF8, 0, we, -1, etag, (int)etag_cap, NULL, NULL);
                if (m <= 0) etag[0] = 0;
            } else {
                etag[0] = 0;
            }
        }
        if (code != 304) {
            char *t = malloc(cap);
            bool whole = false;
            while (t) {
                if (*len == cap) {
                    char *more = cap < MOST ? realloc(t, cap * 2) : NULL;
                    if (!more) break;
                    t = more;
                    cap *= 2;
                }
                if (!WinHttpReadData(r, t + *len, (DWORD)(cap - *len), &got)) break;
                if (got == 0) { whole = true; break; }
                *len += got;
            }
            *answer = t;
            if (!whole) { code = 0; if (etag && etag_cap) etag[0] = 0; } // Half an answer is none, and its tag would vouch for what we don't have.
        }
    }
    if (r) (void)WinHttpCloseHandle(r);
    if (c) (void)WinHttpCloseHandle(c);
    if (wide) SecureZeroMemory(wide, hn * sizeof *wide);
    if (wide != wbuf) free(wide);
    return (int)code;
}
int bar_web(const char *method, const char *url, const char *head, const char *body, char **answer, size_t *len) {
    return bar_web_ex(method, url, head, body, NULL, 0, answer, len);
}
static bool refused(int code) { return code >= 400 && code < 500 && code != 408 && code != 429; }
// Trades a code or an old token for a token. Gives the number of the answer, 200 only for one that is any good.
static int trade(Peer *p, bool first, const char *what) {
    static char form[TOKEN * 3 + 1024];
    char url[300], head[4096] = "Content-Type: application/x-www-form-urlencoded\r\n", *t = NULL;
    size_t n = 0;
    int code = 0;
    (void)_snprintf_s(url, sizeof url, _TRUNCATE, "%soauth/token", p->address);
    form[aorta_t3_form(first, TEXT_OF(what), (uint8_t *)form, sizeof form - 1)] = 0;
    if (form[0] && prove(p, NULL, "POST", url, NULL, head, sizeof head)) code = bar_web("POST", url, head, form, &t, &n);
    if (code == 200) {
        int64_t until = 0;
        static char token[TOKEN];
        size_t m = aorta_t3_token((const uint8_t *)t, n, bar_now_s(), &until, (uint8_t *)token, sizeof token - 1);
        token[m] = 0;
        if (m) { memcpy(p->token, token, sizeof token); p->until = until; } else code = 403;
        SecureZeroMemory(token, sizeof token);
    }
    SecureZeroMemory(form, sizeof form);
    if (t) SecureZeroMemory(t, n);
    free(t);
    return code;
}
static bool who_is(Peer *p) {
    char url[300], *t = NULL;
    size_t n = 0;
    (void)_snprintf_s(url, sizeof url, _TRUNCATE, "%s.well-known/t3/environment", p->address);
    bool ok = bar_web("GET", url, "", NULL, &t, &n) == 200 && aorta_t3_about((const uint8_t *)t, n, (uint8_t *)p->id, sizeof p->id, (uint8_t *)p->name, sizeof p->name);
    free(t);
    return ok;
}
// Whose code it is, when that isn't said: the one server of the Tailscale network that isn't connected yet, or else the one
// that is. A code is never tried on several.
static uint32_t find_server(Peer *p) {
    enum { NEAR_BY = 32 };
    char at[NEAR_BY][72], own[64] = "", id[2][64] = { "" }, address[2][sizeof p->address] = { "" };
    uint32_t n = bar_far_servers(at, NEAR_BY), found[2] = { 0 };
    (void)own_id(own);
    for (uint32_t i = 0; i < n; i++) {
        Peer *q = calloc(1, sizeof *q);
        if (!q) break;
        (void)_snprintf_s(q->address, sizeof q->address, _TRUNCATE, "http://%s/", at[i]);
        if (who_is(q) && strcmp(q->id, own) != 0) {
            uint32_t had = 0;
            for (uint32_t k = 0; k < g_peers; k++) if (strcmp(g_peer[k].id, q->id) == 0) had = 1;
            if (strcmp(id[had], q->id) != 0) { found[had]++; memcpy(id[had], q->id, sizeof q->id); memcpy(address[had], q->address, sizeof q->address); }
        }
        free(q);
    }
    uint32_t which = found[0] == 0;
    if (found[which] == 1) memcpy(p->address, address[which], sizeof p->address);
    return found[which] == 1 ? L_NONE : found[which] ? L_MANY : L_NOBODY;
}
static uint32_t pair(void) {
    char link[sizeof g_link], code[512], own[64];
    Peer *p = calloc(1, sizeof *p);
    uint32_t did = L_SILENT;
    AcquireSRWLockExclusive(&g_mu);
    memcpy(link, g_link, sizeof link);
    SecureZeroMemory(g_link, sizeof g_link);
    ReleaseSRWLockExclusive(&g_mu);
    if (!p || !aorta_t3_pairing(TEXT_OF(link), (uint8_t *)p->address, sizeof p->address, (uint8_t *)code, sizeof code)) { free(p); return L_REFUSED; }
    uint32_t lost = p->address[0] ? L_NONE : find_server(p);
    if (lost != L_NONE) did = lost;
    else if (who_is(p)) {
        uint32_t at = 0;
        while (at < g_peers && strcmp(g_peer[at].id, p->id) != 0) at++;
        // The link is good for one time: nothing is spent on a server that can't be kept.
        if (own_id(own) && strcmp(own, p->id) == 0) did = L_OWN;
        else if (at == PEERS) did = L_FULL;
        else if (new_key(p->key)) {
            int got = trade(p, true, code);
            did = got == 200 ? L_DONE : refused(got) ? L_REFUSED : L_SILENT;
            if (did == L_DONE) {
                drop_peer_key(at);
                g_far_hash[at] = 0; g_far_len[at] = 0; g_far_at[at] = 0; g_far_etag[at][0] = 0;
                g_peer[at] = *p;
                if (at == g_peers) g_peers++;
                keep();
                show_peers();
            }
        }
    }
    SecureZeroMemory(link, sizeof link);
    SecureZeroMemory(code, sizeof code);
    SecureZeroMemory(p, sizeof *p);
    free(p);
    return did;
}
// ---- What threads need from the user ----

enum { RESULTS = 64, AT_ONCE = 3, LIST = 8192 };
typedef struct Asked { struct Asked *next; BarTasks from; size_t n; uint8_t text[]; } Asked;
static Asked *g_asked, **g_asked_end = &g_asked;  // Lists the Blood side hasn't taken yet
static BarResult g_over[RESULTS];                 // The threads of the server that was asked last
static uint32_t g_overs;
static BarResult g_read[PEERS][RESULTS];          // Those whose messages have been read, and how far

static bool was_read(uint32_t peer, const BarResult *r) {
    for (uint32_t i = 0; i < RESULTS; i++) if (g_read[peer][i].ended == r->ended && strcmp(g_read[peer][i].id, r->id) == 0) return true;
    return false;
}
static void now_read(uint32_t peer, const BarResult *r) {
    uint32_t at = 0;
    for (uint32_t i = 0; i < RESULTS; i++) {
        if (strcmp(g_read[peer][i].id, r->id) == 0) { at = i; break; }
        if (g_read[peer][i].ended < g_read[peer][at].ended) at = i;
    }
    g_read[peer][at] = *r;
}
// Reads the last messages of threads that have ended since, a few at a time. Whether there are more.
static bool read_lists(uint32_t peer) {
    static char head[TOKEN + 4096];
    static uint8_t list[LIST];
    Peer *p = &g_peer[peer];
    int did = 0;
    for (uint32_t i = 0; i < g_overs; i++) {
        BarResult *r = &g_over[i];
        if (was_read(peer, r)) continue;
        if (did++ == AT_ONCE) return true;
        char url[700], full[720], path[400], *t = NULL;
        size_t len = 0;
        path[aorta_t3_thread_path(TEXT_OF(r->id), (uint8_t *)path, sizeof path - 1)] = 0;
        (void)strcpy_s(head, sizeof head, "x-t3-orchestration-protocol: 2\r\n");
        (void)_snprintf_s(url, sizeof url, _TRUNCATE, "%s%s", p->address, path);
        (void)_snprintf_s(full, sizeof full, _TRUNCATE, "%s?deferWork=1", url);
        int code = prove(p, peer_key(peer), "GET", url, p->token, head, sizeof head) ? bar_web("GET", full, head, NULL, &t, &len) : 0;
        SecureZeroMemory(head, sizeof head);
        size_t n = code == 200 ? aorta_t3_tasks((const uint8_t *)t, len, list, sizeof list) : 0;
        free(t);
        // Later, when it is only out of reach. One that isn't there any more has nothing to say.
        if (code != 200 && code != 404) return false;
        now_read(peer, r);
        Asked *a = n ? calloc(1, sizeof *a + n) : NULL;
        if (!a) continue;
        memcpy(a->from.env, p->id, sizeof a->from.env);
        memcpy(a->from.id, r->id, sizeof a->from.id);
        memcpy(a->from.title, r->title, sizeof a->from.title);
        a->n = n - 1;
        memcpy(a->text, list, n - 1);
        AcquireSRWLockExclusive(&g_mu);
        *g_asked_end = a;
        g_asked_end = &a->next;
        ReleaseSRWLockExclusive(&g_mu);
        news();
    }
    return false;
}
// The next list, its items one per line. One more than its length, or 0 if there is none.
size_t bar_t3_tasks(BarTasks *from, uint8_t *out, size_t cap) {
    AcquireSRWLockExclusive(&g_mu);
    Asked *a = g_asked;
    if (a && !(g_asked = a->next)) g_asked_end = &g_asked;
    ReleaseSRWLockExclusive(&g_mu);
    if (!a) return 0;
    size_t n = a->n < cap ? a->n : cap;
    *from = a->from;
    memcpy(out, a->text, n);
    free(a);
    return n + 1;
}

static uint32_t read_far(uint32_t peer, Peer *p, uint32_t site, BarAgent rows[ROWS], uint32_t *n, bool *unchanged) {
    bool fresh = false;
    *unchanged = false;
    for (int turn = 0; turn < 2; turn++) {
        if (p->until - bar_now_s() < 300 || turn) {
            if (fresh) break;
            char *old = _strdup(p->token);
            int code = old ? trade(p, false, old) : 0;
            if (old) SecureZeroMemory(old, strlen(old));
            free(old);
            if (code != 200) return refused(code) ? T_ENDED : T_SILENT;
            keep();
            fresh = true;
        }
        char url[300], full[400], *t = NULL;
        size_t len = 0;
        static char head[TOKEN + 4096];
        int64_t now_s = bar_now_s();
        bool warm = !g_far_more[peer] && g_site[site].state == T_TOLD && now_s - g_far_at[peer] < 60;
        if (warm && g_far_etag[peer][0]) (void)_snprintf_s(head, sizeof head, _TRUNCATE, "x-t3-orchestration-protocol: 2\r\nIf-None-Match: %s\r\n", g_far_etag[peer]);
        else (void)strcpy_s(head, sizeof head, "x-t3-orchestration-protocol: 2\r\n");
        (void)_snprintf_s(url, sizeof url, _TRUNCATE, "%sapi/orchestration/shell", p->address);
        (void)_snprintf_s(full, sizeof full, _TRUNCATE, "%s?omitIdleSubagents=1&omitOlderSettled=1", url);
        int code = prove(p, peer_key(peer), "GET", url, p->token, head, sizeof head) ? bar_web_ex("GET", full, head, NULL, g_far_etag[peer], sizeof g_far_etag[peer], &t, &len) : 0;
        // A connection that breaks off early looks like the end to Windows. What's there then isn't the list, and mustn't be kept.
        size_t end = len;
        while (code == 200 && end && strchr(" \r\n\t", t[end - 1])) end--;
        if (code == 200 && (end == 0 || t[end - 1] != '}')) { code = 0; g_far_etag[peer][0] = 0; }
        SecureZeroMemory(head, sizeof head);
        if (code == 304) { g_overs = 0; *unchanged = true; return T_TOLD; }
        if (code == 200) {
            uint64_t h = fnv64(t, len);
            if (warm && g_far_len[peer] == len && g_far_hash[peer] == h) {
                free(t);
                g_overs = 0;
                *unchanged = true;
                return T_TOLD;
            }
            size_t got = aorta_t3_threads((const uint8_t *)t, len, now_s, site, rows, ROWS);
            g_overs = got <= ROWS ? (uint32_t)aorta_t3_results((const uint8_t *)t, len, now_s, g_over, RESULTS) : 0;
            free(t);
            if (got <= ROWS) { g_far_hash[peer] = h; g_far_len[peer] = len; g_far_at[peer] = now_s; }
            else { g_far_hash[peer] = 0; g_far_len[peer] = 0; g_far_at[peer] = 0; }
            *n = got > ROWS ? 0 : (uint32_t)got;
            return got > ROWS ? T_NEW : T_TOLD;
        }
        free(t);
        g_overs = 0;
        // The clocks may differ about when the token runs out.
        if (code != 401) return code == 403 ? T_ENDED : refused(code) ? T_NEW : T_SILENT;
    }
    return T_ENDED;
}
static DWORD WINAPI look_far(void *arg) {
    BarAgent *rows = calloc(ROWS, sizeof *rows);
    ULONGLONG due[PEERS] = { 0 };
    int failed[PEERS] = { 0 };
    (void)arg;
    g_peer = calloc(PEERS + 1, sizeof *g_peer);
    if (!rows || !g_peer) return 0;
    fetch();
    if (g_peers) show_peers();
    for (LONG was = 0;;) {
        char drop[64];
        AcquireSRWLockExclusive(&g_mu);
        bool link = g_link[0] != 0;
        memcpy(drop, g_drop, sizeof drop);
        g_drop[0] = 0;
        ReleaseSRWLockExclusive(&g_mu);
        if (drop[0]) {
            for (uint32_t i = 0; i < g_peers; i++) if (strcmp(g_peer[i].id, drop) == 0) {
                drop_peer_key(i);
                memmove(g_peer + i, g_peer + i + 1, (g_peers - i) * sizeof *g_peer);
                if (i + 1 < PEERS) {
                    memmove(g_peer_key + i, g_peer_key + i + 1, (PEERS - 1 - i) * sizeof *g_peer_key);
                    memmove(g_far_hash + i, g_far_hash + i + 1, (PEERS - 1 - i) * sizeof *g_far_hash);
                    memmove(g_far_len + i, g_far_len + i + 1, (PEERS - 1 - i) * sizeof *g_far_len);
                    memmove(g_far_at + i, g_far_at + i + 1, (PEERS - 1 - i) * sizeof *g_far_at);
                    memmove(g_far_etag + i, g_far_etag + i + 1, (PEERS - 1 - i) * sizeof g_far_etag[0]);
                    memmove(g_far_more + i, g_far_more + i + 1, (PEERS - 1 - i) * sizeof *g_far_more);
                }
                g_peers--;
                g_peer_key[g_peers] = NULL; g_far_hash[g_peers] = 0; g_far_len[g_peers] = 0; g_far_at[g_peers] = 0; g_far_etag[g_peers][0] = 0; g_far_more[g_peers] = false;
                break;
            }
            SecureZeroMemory(g_peer + g_peers, sizeof *g_peer);
            keep();
            show_peers();
        }
        if (link) {
            uint32_t did = pair();
            AcquireSRWLockExclusive(&g_mu);
            g_link_state = did;
            ReleaseSRWLockExclusive(&g_mu);
            news();
        }
        LONG want = g_want;
        // Somebody looks now, or the list isn't the same any more.
        if (drop[0] || link) memset(g_read, 0, sizeof g_read);
        if (drop[0] || link || want > was) { memset(due, 0, sizeof due); memset(failed, 0, sizeof failed); }
        was = want;
        ULONGLONG next = ~0ull;
        for (uint32_t i = 0; want && i < g_peers; i++) {
            if (due[i] <= GetTickCount64()) {
                uint32_t n = 0;
                bool unchanged = false;
                memset(rows, 0, ROWS * sizeof *rows);
                uint32_t state = read_far(i, &g_peer[i], i + 1, rows, &n, &unchanged);
                failed[i] = state == T_SILENT ? failed[i] + 1 : 0;
                // Once may be a hiccup.
                if (!unchanged && (state != T_SILENT || failed[i] > 1 || g_site[i + 1].state == T_NONE)) tell(i + 1, state, rows, n);
                bool more = !unchanged && state == T_TOLD && read_lists(i);
                g_far_more[i] = more;
                due[i] = GetTickCount64() + (more ? 1500 : state == T_TOLD ? want == 2 ? OPEN_MS : nobody() ? IDLE_FAR_MS : FAR_MS : state == T_SILENT ? failed[i] > 1 ? FAIL_MS : OPEN_MS : IDLE_MS);
            }
            if (due[i] < next) next = due[i];
        }
        ULONGLONG now = GetTickCount64();
        (void)WaitForSingleObject(g_far, next == ~0ull ? INFINITE : next <= now ? 0 : (DWORD)(next - now));
    }
}

// ---- For the Blood side ----

static void start(HANDLE *wake, LPTHREAD_START_ROUTINE run) {
    if (*wake) { (void)SetEvent(*wake); return; }
    *wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE h = *wake ? CreateThread(NULL, 512 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (h) (void)CloseHandle(h);
}
void bar_t3_want(uint32_t what) {
    if ((uint32_t)InterlockedExchange(&g_want, (LONG)what) == what || (what == 0 && !g_here)) return;
    start(&g_here, look_here);
    start(&g_far, look_far);
}
uint32_t bar_t3_rev(void) { return *(const volatile uint32_t *)&g_rev; }
// 0 past the last one. An empty name is this PC.
uint32_t bar_t3_site(uint32_t i, BarSite *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < SITES && (i == 0 || g_site[i].id[0]);
    if (ok) *out = g_site[i];
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
uint32_t bar_t3_at(uint32_t site, uint32_t i, BarAgent *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = site < SITES && i < g_site[site].n;
    if (ok) *out = g_rows[site][i];
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
// Opens a thread in T3 Code.
void bar_t3_open(const uint8_t *id, size_t n, uint32_t site) {
    char env[64] = "", link[600];
    AcquireSRWLockShared(&g_mu);
    if (site < SITES) memcpy(env, g_site[site].id, sizeof env);
    ReleaseSRWLockShared(&g_mu);
    link[aorta_t3_link(TEXT_OF(env), id, n, (uint8_t *)link, sizeof link - 1)] = 0;
    bar_link(TEXT_OF(link));
}
// Connects a server with a code or a link for pairing. 0: that isn't one.
uint32_t bar_t3_pair(const uint8_t *text, size_t n) {
    char address[224], code[512];
    if (n >= sizeof g_link || !aorta_t3_pairing(text, n, (uint8_t *)address, sizeof address, (uint8_t *)code, sizeof code)) return 0;
    SecureZeroMemory(code, sizeof code);
    AcquireSRWLockExclusive(&g_mu);
    memcpy(g_link, text, n);
    g_link[n] = 0;
    g_link_state = L_BUSY;
    g_rev++;
    ReleaseSRWLockExclusive(&g_mu);
    start(&g_far, look_far);
    return 1;
}
uint32_t bar_t3_paired(void) {
    AcquireSRWLockShared(&g_mu);
    uint32_t r = g_link_state;
    ReleaseSRWLockShared(&g_mu);
    return r;
}
void bar_t3_drop(uint32_t site) {
    AcquireSRWLockExclusive(&g_mu);
    if (site > 0 && site < SITES) memcpy(g_drop, g_site[site].id, sizeof g_drop);
    g_link_state = L_NONE;
    ReleaseSRWLockExclusive(&g_mu);
    if (g_far) (void)SetEvent(g_far);
}
