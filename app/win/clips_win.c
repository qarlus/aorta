// What was copied, newest first. It stays in memory: only what is pinned goes to clips.bin, encrypted by Windows for this
// user. What a password manager marks as secret is never read. Rules after Smooth (GPL-3.0): crates/platform/src/clipboard.rs.
#include "bar_win.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <stdio.h>

enum { MOST = 60, LONGEST = 200000, MOST_FILES = 2000, SIDE = 72, PICTURES = 24 << 20, BIGGEST = 256 << 20 };
enum { K_TEXT = 1, K_FILES, K_PICTURE };
enum { DO_USE = WM_APP + 1, DO_PIN, DO_REMOVE, DO_CLEAR, DO_PREFS, DO_COPY, DO_LOOK, DO_DRAG, DO_GIVE, DO_SECRET, DO_SECRET_GONE };
enum { SECRET_MS = 30000 };

// data: UTF-16 with a zero for text, the same with two at the end for files, a PNG file for a picture.
// path: where a screenshot of ours was saved, or NULL.
typedef struct Clip { uint32_t id, kind, pinned, w, h; FILETIME at; uint8_t *data, *px; size_t len; wchar_t *path; } Clip;

static SRWLOCK g_mu = SRWLOCK_INIT;
static Clip g_clips[MOST];
static uint32_t g_n, g_next = 1;
static volatile LONG g_rev;
static wchar_t g_find[128];
static HWND g_me;
static bool g_test;

static void news(void) { (void)InterlockedIncrement(&g_rev); bar_changed(); }
static void forget(Clip *c) { SecureZeroMemory(c->data, c->data ? c->len : 0); free(c->data); free(c->px); free(c->path); memset(c, 0, sizeof *c); }

static bool open_board(void) {
    for (int i = 0; i < 10; i++) { if (OpenClipboard(g_me)) return true; Sleep(5); } // Another program may hold it for a moment.
    return false;
}
static uint8_t *copy_of(UINT format, size_t *len) {
    HGLOBAL g = GetClipboardData(format);
    size_t n = g ? GlobalSize(g) : 0;
    const void *p = n && n < BIGGEST ? GlobalLock(g) : NULL;
    uint8_t *out = p ? malloc(n + 4) : NULL;
    if (out) { memcpy(out, p, n); memset(out + n, 0, 4); *len = n; }
    if (p) (void)GlobalUnlock(g);
    return out;
}

// ---- Pictures ----

static IWICImagingFactory *factory(void) {
    IWICImagingFactory *f = NULL;
    (void)CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f);
    return f;
}
static IWICBitmapFrameDecode *frame_of(IWICImagingFactory *f, const uint8_t *file, size_t len, UINT *w, UINT *h) {
    IWICStream *s = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    if (FAILED(IWICImagingFactory_CreateStream(f, &s)) || FAILED(IWICStream_InitializeFromMemory(s, (BYTE *)file, (DWORD)len))
        || FAILED(IWICImagingFactory_CreateDecoderFromStream(f, (IStream *)s, NULL, WICDecodeMetadataCacheOnDemand, &d))
        || FAILED(IWICBitmapDecoder_GetFrame(d, 0, &frame)) || FAILED(IWICBitmapFrameDecode_GetSize(frame, w, h))
        || *w == 0 || *h == 0 || *w > 20000 || *h > 20000) { bar_drop(frame); frame = NULL; }
    bar_drop(d); bar_drop(s);
    return frame;
}
// The middle of it, `to` pixels square.
static uint8_t *thumb_of(IWICImagingFactory *f, IWICBitmapFrameDecode *frame, UINT w, UINT h, UINT to) {
    IWICBitmapClipper *cut = NULL;
    IWICBitmapScaler *fit = NULL;
    IWICFormatConverter *rgba = NULL;
    INT side = (INT)(w < h ? w : h);
    WICRect r = { ((INT)w - side) / 2, ((INT)h - side) / 2, side, side };
    uint8_t *px = malloc((size_t)to * to * 4);
    if (px && (FAILED(IWICImagingFactory_CreateBitmapClipper(f, &cut)) || FAILED(IWICImagingFactory_CreateBitmapScaler(f, &fit)) || FAILED(IWICImagingFactory_CreateFormatConverter(f, &rgba))
        || FAILED(IWICBitmapClipper_Initialize(cut, (IWICBitmapSource *)frame, &r))
        || FAILED(IWICBitmapScaler_Initialize(fit, (IWICBitmapSource *)cut, to, to, WICBitmapInterpolationModeFant))
        || FAILED(IWICFormatConverter_Initialize(rgba, (IWICBitmapSource *)fit, &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))
        || FAILED(IWICFormatConverter_CopyPixels(rgba, NULL, to * 4, to * to * 4, px)))) { free(px); px = NULL; }
    bar_drop(rgba); bar_drop(fit); bar_drop(cut);
    return px;
}
uint8_t *bar_square(const uint8_t *file, size_t len, uint32_t side) {
    UINT w, h;
    IWICImagingFactory *f = factory();
    IWICBitmapFrameDecode *frame = f ? frame_of(f, file, len, &w, &h) : NULL;
    uint8_t *px = frame ? thumb_of(f, frame, w, h, side) : NULL;
    bar_drop(frame); bar_drop(f);
    return px;
}
// Fills in the size and the small picture of a clip whose data is a PNG file.
static bool look_at(Clip *c) {
    IWICImagingFactory *f = factory();
    IWICBitmapFrameDecode *frame = f ? frame_of(f, c->data, c->len, &c->w, &c->h) : NULL;
    if (frame) c->px = thumb_of(f, frame, c->w, c->h, SIDE);
    bar_drop(frame); bar_drop(f);
    return c->px != NULL;
}
// The usual bitmap of the clipboard is a BMP file without its first 14 bytes.
static bool from_dib(Clip *c, const uint8_t *dib, size_t len) {
    BITMAPINFOHEADER h;
    if (len < sizeof h) return false;
    memcpy(&h, dib, sizeof h);
    if (h.biSize < 40 || h.biSize > len || h.biBitCount > 32) return false;
    DWORD colours = h.biBitCount <= 8 ? (h.biClrUsed ? h.biClrUsed : 1u << h.biBitCount) : h.biClrUsed;
    if (colours > 256) return false;
    BITMAPFILEHEADER top = { .bfType = 0x4D42, .bfSize = (DWORD)(14 + len), .bfOffBits = 14 + h.biSize + (h.biCompression == BI_BITFIELDS && h.biSize == 40 ? 12 : 0) + colours * 4 };
    uint8_t *file = malloc(14 + len);
    if (!file) return false;
    memcpy(file, &top, 14);
    memcpy(file + 14, dib, len);
    IWICImagingFactory *f = factory();
    IWICBitmapFrameDecode *frame = f ? frame_of(f, file, 14 + len, &c->w, &c->h) : NULL;
    if (frame) { c->px = thumb_of(f, frame, c->w, c->h, SIDE); c->data = bar_png(f, frame, NULL, &c->len); }
    bar_drop(frame); bar_drop(f);
    free(file);
    return c->px && c->data;
}
// Back to a bitmap, on white where the picture lets something through.
static uint8_t *to_dib(const Clip *c, size_t *len) {
    IWICImagingFactory *f = factory();
    UINT w = 0, h = 0;
    IWICBitmapFrameDecode *frame = f ? frame_of(f, c->data, c->len, &w, &h) : NULL;
    IWICFormatConverter *bgra = NULL;
    uint8_t *out = NULL;
    size_t row = (size_t)w * 4, n = row * h;
    if (frame && n < BIGGEST && (out = malloc(40 + n))) {
        BITMAPINFOHEADER b = { .biSize = 40, .biWidth = (LONG)w, .biHeight = (LONG)h, .biPlanes = 1, .biBitCount = 32 };
        memcpy(out, &b, 40);
        bool ok = SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &bgra)) && SUCCEEDED(IWICFormatConverter_Initialize(bgra, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom));
        for (UINT y = 0; ok && y < h; y++) {
            WICRect r = { 0, (INT)y, (INT)w, 1 };
            uint8_t *p = out + 40 + (h - 1 - y) * row;
            ok = SUCCEEDED(IWICFormatConverter_CopyPixels(bgra, &r, (UINT)row, (UINT)row, p));
            for (UINT x = 0; ok && x < w; x++, p += 4) { uint8_t rest = 255 - p[3]; p[0] += rest; p[1] += rest; p[2] += rest; p[3] = 255; }
        }
        *len = 40 + n;
        if (!ok) { free(out); out = NULL; }
    }
    bar_drop(bgra); bar_drop(frame); bar_drop(f);
    return out;
}

// ---- Keeping ----

static void save(void) {
    wchar_t path[MAX_PATH + 40];
    size_t n = 4;
    uint32_t count = 0;
    if (!bar_data_path(L"clips.bin", path, true)) return;
    for (uint32_t i = 0; i < g_n; i++) if (g_clips[i].pinned) { n += 16 + g_clips[i].len; count++; }
    if (!count) { (void)DeleteFileW(path); return; }
    uint8_t *all = malloc(n), *p = all;
    if (!all) return;
    memcpy(p, &count, 4);
    p += 4;
    for (uint32_t i = 0; i < g_n; i++) if (g_clips[i].pinned) {
        uint32_t len = (uint32_t)g_clips[i].len;
        memcpy(p, &g_clips[i].kind, 4); memcpy(p + 4, &g_clips[i].at, 8); memcpy(p + 12, &len, 4);
        memcpy(p + 16, g_clips[i].data, len);
        p += 16 + len;
    }
    DATA_BLOB in = { (DWORD)n, all }, out = { 0 };
    if (CryptProtectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) { bar_write(path, out.pbData, out.cbData); (void)LocalFree(out.pbData); }
    SecureZeroMemory(all, n);
    free(all);
}
static void load(void) {
    wchar_t path[MAX_PATH + 40];
    if (!bar_data_path(L"clips.bin", path, false)) return;
    DWORD got;
    uint8_t *raw = bar_whole(path, BIGGEST, &got);
    DATA_BLOB in = { got, raw }, out = { 0 };
    if (got && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        const uint8_t *p = out.pbData, *end = p + out.cbData;
        uint32_t count = 0, len;
        if (out.cbData >= 4) memcpy(&count, p, 4);
        p += 4;
        while (count-- && g_n < MOST && end - p >= 16) {
            Clip c = { .pinned = 1 };
            memcpy(&c.kind, p, 4); memcpy(&c.at, p + 4, 8); memcpy(&len, p + 12, 4);
            p += 16;
            if (len > (size_t)(end - p)) break;
            c.data = malloc((size_t)len + 4);
            if (!c.data) break;
            memcpy(c.data, p, len);
            memset(c.data + len, 0, 4);
            c.len = len;
            p += len;
            if (c.kind < K_TEXT || c.kind > K_PICTURE || (c.kind == K_PICTURE && !look_at(&c))) { forget(&c); continue; }
            c.id = g_next++;
            g_clips[g_n++] = c;
        }
        SecureZeroMemory(out.pbData, out.cbData);
        (void)LocalFree(out.pbData);
    }
    free(raw);
}
static void take_out(uint32_t i) {
    AcquireSRWLockExclusive(&g_mu);
    forget(&g_clips[i]);
    memmove(&g_clips[i], &g_clips[i + 1], (g_n - i - 1) * sizeof(Clip));
    memset(&g_clips[--g_n], 0, sizeof(Clip));
    ReleaseSRWLockExclusive(&g_mu);
}
static void keep(Clip c) {
    for (uint32_t i = 0; i < g_n; i++) if (g_clips[i].kind == c.kind && g_clips[i].len == c.len && memcmp(g_clips[i].data, c.data, c.len) == 0) { // The same again: to the front.
        AcquireSRWLockExclusive(&g_mu);
        Clip old = g_clips[i];
        old.at = c.at;
        if (c.path) { wchar_t *was = old.path; old.path = c.path; c.path = was; }
        memmove(&g_clips[1], &g_clips[0], i * sizeof(Clip));
        g_clips[0] = old;
        ReleaseSRWLockExclusive(&g_mu);
        forget(&c);
        news();
        return;
    }
    if (g_n == MOST) {
        uint32_t i = g_n - 1;
        while (i > 0 && g_clips[i].pinned) i--;
        if (g_clips[i].pinned) { forget(&c); return; }
        take_out(i);
    }
    c.id = g_next++;
    AcquireSRWLockExclusive(&g_mu);
    memmove(&g_clips[1], &g_clips[0], g_n * sizeof(Clip));
    g_clips[0] = c;
    g_n++;
    ReleaseSRWLockExclusive(&g_mu);
    size_t sum = 0;
    for (uint32_t i = 0; i < g_n;) {              // Old pictures go before they take up much memory.
        sum += g_clips[i].kind == K_PICTURE ? g_clips[i].len : 0;
        if (i && sum > PICTURES && g_clips[i].kind == K_PICTURE && !g_clips[i].pinned) { sum -= g_clips[i].len; take_out(i); } else i++;
    }
    news();
}
static void read_board(void) {
    static DWORD last;
    if (!bar_pref(P_CLIPS) || !open_board()) return;
    DWORD now = GetClipboardSequenceNumber();
    Clip c = { 0 };
    uint8_t *dib = NULL;
    size_t dib_len = 0, n = 0;
    bool png = false;
    bool secret = IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing")) || IsClipboardFormatAvailable(RegisterClipboardFormatW(L"Clipboard Viewer Ignore"));
    UINT may = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"), png_format = RegisterClipboardFormatW(L"PNG");
    if (!secret && IsClipboardFormatAvailable(may)) {
        uint8_t *v = copy_of(may, &n);
        secret = v && n && v[0] == 0;
        free(v);
    }
    if (!secret && now != last) {
        if (IsClipboardFormatAvailable(CF_HDROP)) {
            HDROP d = GetClipboardData(CF_HDROP);
            UINT files = d ? DragQueryFileW(d, UINT_MAX, NULL, 0) : 0;
            size_t chars = 1;
            if (files && files <= MOST_FILES) {
                for (UINT i = 0; i < files; i++) chars += DragQueryFileW(d, i, NULL, 0) + 1;
                wchar_t *p = calloc(chars + 1, sizeof *p);
                c = (Clip){ .kind = K_FILES, .data = (uint8_t *)p, .len = chars * sizeof *p };
                for (UINT i = 0; p && i < files; i++) p += DragQueryFileW(d, i, p, (UINT)(chars - (size_t)(p - (wchar_t *)c.data))) + 1;
            }
        } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            c.data = copy_of(CF_UNICODETEXT, &n);
            c.kind = K_TEXT;
            const wchar_t *t = (const wchar_t *)c.data;
            c.len = t ? (wcslen(t) + 1) * sizeof *t : 0;
            if (!t || c.len > LONGEST * sizeof *t || !t[wcsspn(t, L" \t\r\n")]) { free(c.data); c.data = NULL; }
        } else if (IsClipboardFormatAvailable(png_format)) {
            c.data = copy_of(png_format, &c.len);
            c.kind = K_PICTURE;
            c.path = (wchar_t *)copy_of(RegisterClipboardFormatW(BAR_SHOT_FORMAT), &n);
            png = c.data && c.len > 8 && memcmp(c.data, "\x89PNG", 4) == 0;
        } else if (IsClipboardFormatAvailable(CF_DIB)) {
            dib = copy_of(CF_DIB, &dib_len);
            c.kind = K_PICTURE;
        }
    }
    (void)CloseClipboard();                       // Before the slow part.
    last = now;
    if (c.kind == K_PICTURE && !(png ? look_at(&c) : dib && from_dib(&c, dib, dib_len))) { forget(&c); }
    free(dib);
    if (!c.data) return;
    GetSystemTimeAsFileTime(&c.at);
    keep(c);
}

// ---- Using ----

static bool put(UINT format, const void *data, size_t len) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, len);
    void *p = g ? GlobalLock(g) : NULL;
    if (!p) return false;
    memcpy(p, data, len);
    (void)GlobalUnlock(g);
    if (SetClipboardData(format, g)) return true;
    (void)GlobalFree(g);
    return false;
}
static bool to_board(const Clip *c) {
    if (bar_noted("clip", (const uint8_t *)"copied", 6)) return false; // Never the user's clipboard in a test
    size_t len = 0;
    uint8_t *dib = c->kind == K_PICTURE ? to_dib(c, &len) : NULL;
    bool ok = open_board();
    if (ok) {
        (void)EmptyClipboard();
        if (c->kind == K_TEXT) ok = put(CF_UNICODETEXT, c->data, c->len);
        else if (c->kind == K_PICTURE) { ok = put(RegisterClipboardFormatW(L"PNG"), c->data, c->len); if (dib) (void)put(CF_DIB, dib, len); if (c->path) (void)put(RegisterClipboardFormatW(BAR_SHOT_FORMAT), c->path, (wcslen(c->path) + 1) * sizeof(wchar_t)); }
        else {
            uint8_t *d = calloc(1, sizeof(DROPFILES) + c->len);
            if (d) { *(DROPFILES *)d = (DROPFILES){ .pFiles = sizeof(DROPFILES), .fWide = TRUE }; memcpy(d + sizeof(DROPFILES), c->data, c->len); ok = put(CF_HDROP, d, sizeof(DROPFILES) + c->len); }
            free(d);
        }
        (void)CloseClipboard();
    }
    free(dib);
    return ok;
}
// A password: other programs that keep a history are told not to, like with one from its manager's own app. The mark says it is ours.
static UINT mark(void) { return RegisterClipboardFormatW(L"Aorta secret"); }
static void secret_to_board(const wchar_t *w) {
    static const DWORD no = 0;
    if (!open_board()) return;
    (void)EmptyClipboard();
    (void)put(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), &no, sizeof no);
    (void)put(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"), &no, sizeof no);
    (void)put(RegisterClipboardFormatW(L"CanUploadToCloudClipboard"), &no, sizeof no);
    (void)put(mark(), &no, sizeof no);
    (void)put(CF_UNICODETEXT, w, (wcslen(w) + 1) * sizeof *w);
    (void)CloseClipboard();
}
// Takes it off again, unless something else was copied since.
static void secret_gone(void) {
    if (!g_test && IsClipboardFormatAvailable(mark()) && open_board()) {
        if (IsClipboardFormatAvailable(mark())) (void)EmptyClipboard();
        (void)CloseClipboard();
    }
    bar_vault_gone();
}
static bool down(int vk) { return GetAsyncKeyState(vk) < 0; }
// Ctrl+V for the user, once the window they were in is in front again and nothing is held that would turn it into something else.
static void paste(void) {
    for (int i = 0; i < 80; i++) {
        DWORD pid = 0;
        (void)GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        if (pid && pid != GetCurrentProcessId() && !down(VK_LWIN) && !down(VK_RWIN) && !down(VK_SHIFT) && !down(VK_CONTROL) && !down(VK_MENU) && !down(VK_RETURN) && !down('V')) {
            Sleep(30);
            INPUT k[4] = { 0 };
            for (int n = 0; n < 4; n++) { k[n].type = INPUT_KEYBOARD; k[n].ki.wVk = n == 0 || n == 3 ? VK_CONTROL : 'V'; k[n].ki.dwFlags = n > 1 ? KEYEVENTF_KEYUP : 0; }
            (void)SendInput(4, k, sizeof *k);
            return;
        }
        Sleep(10);
    }
}
// Files, or a picture, for the card or for the pointer. Without them the pointer still has to be let go of.
static void hand_on(int i, DWORD ui) {
    BarLook *k = calloc(1, sizeof *k);
    if (!k) return;
    k->ui = ui;
    if (i >= 0) {
        const Clip *c = &g_clips[i];
        bool file = c->path && PathFileExistsW(c->path);
        const void *from = file ? (const void *)c->path : c->data;
        size_t n = file ? (wcslen(c->path) + 1) * sizeof(wchar_t) : c->kind == K_TEXT ? 0 : c->len;
        uint8_t *p = n ? calloc(1, n + 4) : NULL;
        if (p) memcpy(p, from, n);
        k->clip = c->id;
        k->at = c->at;
        if (file || c->kind == K_FILES) k->files = (wchar_t *)p; else { k->png = p; k->len = p ? n : 0; }
    }
    bar_look(k);
}
static int at_id(uint32_t id) { for (uint32_t i = 0; i < g_n; i++) if (g_clips[i].id == id) return (int)i; return -1; }

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    int i;
    switch (m) {
    case WM_CLIPBOARDUPDATE: read_board(); return 0;
    case DO_USE: if ((i = at_id((uint32_t)w)) >= 0 && to_board(&g_clips[i]) && l) paste(); return 0;
    case DO_LOOK: if ((i = at_id((uint32_t)w)) >= 0 && g_clips[i].kind == K_PICTURE) hand_on(i, 0); return 0;
    case DO_DRAG: hand_on(at_id((uint32_t)w), (DWORD)l); return 0;
    case DO_GIVE: { Clip *c = (Clip *)l; if (look_at(c)) { GetSystemTimeAsFileTime(&c->at); keep(*c); } else forget(c); free(c); return 0; }
    case DO_PIN: if ((i = at_id((uint32_t)w)) >= 0) { g_clips[i].pinned ^= 1; save(); news(); } return 0;
    case DO_REMOVE: if ((i = at_id((uint32_t)w)) >= 0) { bool p = g_clips[i].pinned; take_out((uint32_t)i); if (p) save(); news(); } return 0;
    case DO_PREFS: if (bar_pref(P_CLIPS)) return 0; // Switched off: nothing is kept that isn't pinned.
        [[fallthrough]];
    case DO_CLEAR: for (uint32_t k = g_n; k-- > 0;) if (!g_clips[k].pinned) take_out(k); news(); return 0;
    case DO_COPY: { Clip c = { .kind = K_TEXT, .data = (uint8_t *)l, .len = (wcslen((wchar_t *)l) + 1) * sizeof(wchar_t) }; (void)to_board(&c); free((void *)l); return 0; }
    case DO_SECRET: {
        wchar_t *t = (wchar_t *)l;
        if (!g_test) secret_to_board(t);
        SecureZeroMemory(t, wcslen(t) * sizeof *t);
        free(t);
        (void)SetTimer(h, 1, SECRET_MS, NULL);
        return 0;
    }
    case WM_TIMER:
    case DO_SECRET_GONE: (void)KillTimer(h, 1); secret_gone(); return 0;
    default: return DefWindowProcW(h, m, w, l);
    }
}
static DWORD WINAPI run(void *arg) {
    (void)arg;
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaClips" };
    (void)RegisterClassW(&wc);
    load();
    g_me = CreateWindowExW(0, L"AortaClips", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
    if (!g_me) return 1;
    g_test = bar_testing();
    if (!g_test) (void)AddClipboardFormatListener(g_me); // What the user copies is none of a test's business.
    news();
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    return 0;
}
void bar_clips_start(void) {
    (void)bar_spawn(run, NULL, 512);
}
void bar_clips_prefs(void) { if (g_me) (void)PostMessageW(g_me, DO_PREFS, 0, 0); }

// ---- For the Blood side ----

uint32_t bar_clip_rev(void) { return (uint32_t)g_rev; }
static bool fits(const Clip *c) {
    if (!g_find[0]) return true;
    if (c->kind == K_PICTURE) return false;
    if (c->kind == K_TEXT) return StrStrIW((const wchar_t *)c->data, g_find) != NULL;
    for (const wchar_t *p = (const wchar_t *)c->data; *p; p += wcslen(p) + 1) if (StrStrIW(p, g_find)) return true;
    return false;
}
void bar_clip_find(const uint8_t *text, size_t len) {
    int n = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)(len < 120 ? len : 120), g_find, 127) : 0;
    g_find[n > 0 ? n : 0] = 0;
    (void)InterlockedIncrement(&g_rev);
}
// One line of it: every run of blanks is one space.
static void line_of(const wchar_t *s, char *out, int cap) {
    wchar_t w[200];
    int n = 0;
    while (*s && n < 150) {
        if (*s <= L' ' || *s == 0xA0) { if (n && w[n - 1] != L' ') w[n++] = L' '; } else w[n++] = *s;
        s++;
    }
    if (n && w[n - 1] == L' ') n--;
    if (n && w[n - 1] >= 0xD800 && w[n - 1] < 0xDC00) n--;
    int m = 0;
    while (n > 0 && (m = WideCharToMultiByte(CP_UTF8, 0, w, n, NULL, 0, NULL, NULL)) >= cap) n--;
    m = n > 0 ? WideCharToMultiByte(CP_UTF8, 0, w, n, out, cap - 1, NULL, NULL) : 0;
    out[m > 0 ? m : 0] = 0;
}
uint32_t bar_clip_at(uint64_t i, BarClip *out) {
    FILETIME t;
    bool ok = false;
    GetSystemTimeAsFileTime(&t);
    AcquireSRWLockShared(&g_mu);
    for (uint32_t k = 0; k < g_n && !ok; k++) if (fits(&g_clips[k]) && i-- == 0) {
        const Clip *c = &g_clips[k];
        ULARGE_INTEGER a = { .LowPart = t.dwLowDateTime, .HighPart = t.dwHighDateTime }, b = { .LowPart = c->at.dwLowDateTime, .HighPart = c->at.dwHighDateTime };
        memset(out, 0, sizeof *out);
        out->id = c->id; out->kind = c->kind; out->pinned = c->pinned; out->side = c->px ? SIDE : 0;
        out->minutes = a.QuadPart > b.QuadPart ? (uint32_t)((a.QuadPart - b.QuadPart) / 600000000ull) : 0;
        const wchar_t *s = (const wchar_t *)c->data;
        if (c->kind == K_PICTURE) (void)sprintf_s(out->text, sizeof out->text, "%s, %u \xC3\x97 %u", c->path ? "Screenshot" : "Picture", c->w, c->h);
        else if (c->kind == K_FILES) {
            const wchar_t *name = wcsrchr(s, L'\\');
            unsigned n = 0;
            for (const wchar_t *p = s; *p; p += wcslen(p) + 1) n++;
            line_of(name && name[1] ? name + 1 : s, out->text, 140);
            if (n > 1) (void)sprintf_s(out->text + strlen(out->text), 24, " and %u more", n - 1);
        } else line_of(s, out->text, sizeof out->text);
        ok = true;
    }
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
size_t bar_clip_pixels(uint32_t id, uint8_t *out, size_t cap) {
    size_t n = 0;
    AcquireSRWLockShared(&g_mu);
    int i = at_id(id);
    if (i >= 0 && g_clips[i].px && cap >= SIDE * SIDE * 4) memcpy(out, g_clips[i].px, n = SIDE * SIDE * 4);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
// what: 0 copies it, 1 copies it and presses Ctrl+V where the user was, 2 pins or unpins, 3 removes, 4 removes all but the
// pinned, 5 has the card show a picture.
void bar_clip_do(uint32_t id, uint32_t what) {
    if (g_me) (void)PostMessageW(g_me, what <= 1 ? DO_USE : what == 2 ? DO_PIN : what == 3 ? DO_REMOVE : what == 5 ? DO_LOOK : DO_CLEAR, id, what == 1);
}
void bar_clip_drag(uint32_t id) {
    if (g_me && bar_drag_begin() && !PostMessageW(g_me, DO_DRAG, id, (LPARAM)GetCurrentThreadId())) hand_on(-1, GetCurrentThreadId());
}
void bar_clip_give(const uint8_t *png, size_t len, const wchar_t *path) {
    Clip *c = calloc(1, sizeof *c);
    if (!c) return;
    *c = (Clip){ .kind = K_PICTURE, .data = malloc(len), .len = len, .path = path[0] ? _wcsdup(path) : NULL };
    if (c->data) memcpy(c->data, png, len);
    if (!g_me || !c->data || !PostMessageW(g_me, DO_GIVE, 0, (LPARAM)c)) { forget(c); free(c); }
}
void bar_copy(const uint8_t *text, size_t len) {
    wchar_t *w = len && len < 4096 ? calloc(len + 1, sizeof *w) : NULL;
    if (!w) return;
    (void)MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, w, (int)len);
    if (!g_me || !PostMessageW(g_me, DO_COPY, 0, (LPARAM)w)) free(w);
}
// Something nobody else should keep, for half a minute.
void bar_copy_secret(const uint8_t *text, size_t len) {
    if (bar_noted("secret", text, len) || !g_me || !len || len > 65536) { if (g_me && len) (void)SetTimer(g_me, 1, SECRET_MS, NULL); return; }
    wchar_t *w = calloc(len + 1, sizeof *w);
    if (!w) return;
    (void)MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, w, (int)len);
    if (!PostMessageW(g_me, DO_SECRET, 0, (LPARAM)w)) { SecureZeroMemory(w, len * sizeof *w); free(w); }
}
void bar_secret_gone(void) { if (g_me) (void)PostMessageW(g_me, DO_SECRET_GONE, 0, 0); }
// We end: nobody would take it off after that.
void bar_secret_end(void) { DWORD_PTR r; if (g_me) (void)SendMessageTimeoutW(g_me, DO_SECRET_GONE, 0, 0, SMTO_ABORTIFHUNG, 500, &r); }
