// The pictures of the people in the voice channel and of who wrote a message, from Discord's website: anybody can get those there, so nothing about the user
// goes along. They stay in memory only. A thread fetches what is wanted and ends when there is nothing left.
#include "bar_win.h"
#include <objbase.h>
#include <stdio.h>

enum { FACES = 64, AT = 120, BIG = 512 * 1024, AGAIN_MS = 60000 };
enum { F_EMPTY, F_WANTED, F_HERE, F_FAILED };
typedef struct Face { uint32_t state; char at[AT]; uint8_t *file; size_t len; uint64_t when; } Face; // `when`: last asked for, or failed

static SRWLOCK g_mu = SRWLOCK_INIT;
static Face g_faces[FACES];
static bool g_busy;
static char g_site[80] = "https://cdn.discordapp.com";

void bar_faces_from(const char *site) { (void)strcpy_s(g_site, sizeof g_site, site); }

static DWORD WINAPI fetch(void *arg) {
    (void)arg;
    for (;;) {
        char at[AT], url[AT + 80], *t = NULL;
        size_t n = 0;
        int i = 0;
        AcquireSRWLockExclusive(&g_mu);
        while (i < FACES && g_faces[i].state != F_WANTED) i++;
        if (i == FACES) g_busy = false; else (void)strcpy_s(at, sizeof at, g_faces[i].at);
        ReleaseSRWLockExclusive(&g_mu);
        if (i == FACES) return 0;
        (void)_snprintf_s(url, sizeof url, _TRUNCATE, "%s%s", g_site, at);
        bool ok = bar_web("GET", url, "", NULL, &t, &n) == 200 && n > 0 && n <= BIG;
        AcquireSRWLockExclusive(&g_mu);
        Face *f = &g_faces[i];
        // Nobody else takes the place of one that is wanted.
        f->state = ok ? F_HERE : F_FAILED;
        f->when = GetTickCount64();
        if (ok) { f->file = (uint8_t *)t; f->len = n; t = NULL; }
        ReleaseSRWLockExclusive(&g_mu);
        free(t);
        if (ok) bar_discord_news();
    }
}

// Makes a circle of a square: how much of a pixel is left is counted at 8 x 8 places in it.
void bar_circle(uint8_t *px, uint32_t width) {
    int side = (int)width, r = side * 8;
    for (int y = 0; y < side; y++) for (int x = 0; x < side; x++) {
        int in = 0;
        for (int k = 0; k < 64; k++) {
            int dx = x * 16 + k % 8 * 2 + 1 - r, dy = y * 16 + k / 8 * 2 + 1 - r;
            in += dx * dx + dy * dy <= r * r;
        }
        uint8_t *a = &px[(y * side + x) * 4 + 3];
        *a = (uint8_t)(*a * in / 64);
    }
}

// The picture at `at` as a circle, `points` wide, as RGBA. Gives how many pixels wide that is, or 0 if it isn't here yet; then it is fetched.
uint32_t bar_face(const uint8_t *at, size_t len, uint32_t points, uint8_t *px, size_t cap) {
    UINT dpi = GetDpiForSystem();
    uint32_t side = (uint32_t)MulDiv((int)points, (int)(dpi ? dpi : 96), 96);
    uint8_t *file = NULL, *got = NULL;
    size_t n = 0;
    bool start = false;
    if (len == 0 || len >= AT || side == 0 || (size_t)side * side * 4 > cap) return 0;
    AcquireSRWLockExclusive(&g_mu);
    uint64_t now = GetTickCount64();
    Face *f = NULL, *old = NULL;
    for (int i = 0; i < FACES; i++) {
        Face *e = &g_faces[i];
        if (e->state != F_EMPTY && strlen(e->at) == len && memcmp(e->at, at, len) == 0) { f = e; break; }
        if (e->state != F_WANTED && (!old || e->when < old->when)) old = e;
    }
    if (!f && old) {
        free(old->file);
        memset(old, 0, sizeof *old);
        memcpy(old->at, at, len);
        old->state = F_WANTED;
        start = true;
    } else if (f && f->state == F_FAILED && now - f->when > AGAIN_MS) { f->state = F_WANTED; start = true; }
    else if (f && f->state == F_HERE) {
        f->when = now;
        file = malloc(f->len);
        if (file) { memcpy(file, f->file, f->len); n = f->len; }
    }
    if (start && !g_busy) {
        HANDLE h = CreateThread(NULL, 256 * 1024, fetch, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        g_busy = h != NULL;
        if (h) (void)CloseHandle(h);
    }
    ReleaseSRWLockExclusive(&g_mu);
    if (file) {
        HRESULT up = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        got = bar_square(file, n, side);
        if (got) { bar_circle(got, side); memcpy(px, got, (size_t)side * side * 4); }
        if (SUCCEEDED(up)) CoUninitialize();
    }
    free(file);
    free(got);
    return got ? side : 0;
}
