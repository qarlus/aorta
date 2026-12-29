// Volume, network and media for the bar: one thread that sleeps until Windows reports a change.
#include "bar_win.h"
#include <initguid.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <roapi.h>
#include <winstring.h>
#include <shellapi.h>
#include <wincodec.h>
#include <windows.media.control.h>
#include <windows.networking.connectivity.h>
#include <windows.storage.streams.h>
#include "ids.h"

#define M(x) __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSession##x
#define N(x) __x_ABI_CWindows_CNetworking_CConnectivity_C##x
typedef M(Manager) Media;
typedef M() Session;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReference StreamRef;

enum { VOLUME = 1, DEVICE = 2, NET = 4, SESSION = 8, SONG = 16, PLAY = 32, SET_VOLUME = 64, SET_MUTE = 128, PREV = 256, TOGGLE = 512, NEXT = 1024, TIME = 2048, SEEK = 4096, BIG = 8192, APPS = 16384, APP_SET = 32768, OUTS = 65536, OUT_SET = 131072 };
enum { COVER = 56, BIG_COVER = 340, MAX_APPS = 6, APPS_REFRESH_MS = 1000, WIFI_REFRESH_MS = 15000, WINRT_TIMEOUT_MS = 3000 };

void bar_drop(void *p) { if (p) (void)IUnknown_Release((IUnknown *)p); }
static SRWLOCK g_mu = SRWLOCK_INIT;
static BarStatus g_now;
static char g_text[4][256];                       // network, title, artist, what plays the sound
static uint8_t *g_cover;
static uint8_t *g_big;
static BarApp g_apps[MAX_APPS];
static uint32_t g_app_n;
enum { FACES = 16 };
typedef struct { uint32_t id, side; uint8_t *px; } Face;
static Face g_faces[FACES];                       // Icons of programs with sound
static double g_pos, g_len;                       // Seconds, `g_pos` as of `g_pos_at`
static ULONGLONG g_pos_at;
static volatile LONG g_todo, g_rev, g_want_volume, g_want_mute, g_want_big, g_want_apps, g_want_seek, g_app_volume;
static volatile LONG g_app_id, g_out_id;
static HANDLE g_wake;
static DWORD g_ui_thread;

void bar_changed(void) {
    InterlockedIncrement(&g_rev);
    // Any message ends the UI thread's wait; this one means nothing to a window.
    (void)PostThreadMessageW(g_ui_thread, WM_NULL, 0, 0);
}

void bar_here(void) { g_ui_thread = GetCurrentThreadId(); }

static void todo(LONG what) {
    (void)InterlockedOr(&g_todo, what);
    (void)SetEvent(g_wake);
}


// ---- Events: one fit object per subscription, kept for as long as the program runs. ----

typedef struct Ear Ear;
typedef struct EarVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Ear *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(Ear *);
    ULONG (STDMETHODCALLTYPE *Release)(Ear *);
    HRESULT (STDMETHODCALLTYPE *Invoke)(Ear *, void *);
} EarVtbl;
struct Ear { const EarVtbl *vt; const GUID *iid; LONG what; };

DEFINE_GUID(IID_Agile, 0x94ea2b94, 0xe9cc, 0x49e0, 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90);

static HRESULT STDMETHODCALLTYPE ear_query(Ear *e, REFIID iid, void **out) {
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_Agile) || IsEqualIID(iid, e->iid)) { *out = e; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ear_ref(Ear *e) { (void)e; return 2; }
static HRESULT STDMETHODCALLTYPE ear_invoke(Ear *e, void *sender) { (void)sender; todo(e->what); return S_OK; }
static const EarVtbl k_ear = { ear_query, ear_ref, ear_ref, ear_invoke };

// ---- Sound ----

typedef struct { IAudioEndpointVolumeCallbackVtbl *vt; } OnVolume;
static HRESULT STDMETHODCALLTYPE vol_query(IAudioEndpointVolumeCallback *me, REFIID iid, void **out) {
    bool ok = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IAudioEndpointVolumeCallback);
    *out = ok ? me : NULL;
    return ok ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE vol_ref(IAudioEndpointVolumeCallback *me) { (void)me; return 2; }
static HRESULT STDMETHODCALLTYPE vol_notify(IAudioEndpointVolumeCallback *me, AUDIO_VOLUME_NOTIFICATION_DATA *d) { (void)me; (void)d; todo(VOLUME); return S_OK; }
static IAudioEndpointVolumeCallbackVtbl k_vol = { vol_query, vol_ref, vol_ref, vol_notify };
static IAudioEndpointVolumeCallback g_on_volume = { &k_vol };

static HRESULT STDMETHODCALLTYPE dev_query(IMMNotificationClient *me, REFIID iid, void **out) {
    bool ok = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IMMNotificationClient);
    *out = ok ? me : NULL;
    return ok ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE dev_ref(IMMNotificationClient *me) { (void)me; return 2; }
static HRESULT STDMETHODCALLTYPE dev_state(IMMNotificationClient *me, LPCWSTR id, DWORD s) { (void)me; (void)id; (void)s; todo(DEVICE); return S_OK; }
static HRESULT STDMETHODCALLTYPE dev_some(IMMNotificationClient *me, LPCWSTR id) { (void)me; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE dev_default(IMMNotificationClient *me, EDataFlow flow, ERole role, LPCWSTR id) {
    (void)me; (void)id;
    if (flow == eRender && role == eMultimedia) todo(DEVICE);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE dev_prop(IMMNotificationClient *me, LPCWSTR id, const PROPERTYKEY k) { (void)me; (void)id; (void)k; return S_OK; }
static IMMNotificationClientVtbl k_dev = { dev_query, dev_ref, dev_ref, dev_state, dev_some, dev_some, dev_default, dev_prop };
static IMMNotificationClient g_on_device = { &k_dev };

static IAudioEndpointVolume *open_sound(IMMDeviceEnumerator *all) {
    IMMDevice *d = NULL;
    IAudioEndpointVolume *v = NULL;
    if (all && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eMultimedia, &d)) && d) {
        if (SUCCEEDED(IMMDevice_Activate(d, &IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&v)) && v) {
            (void)IAudioEndpointVolume_RegisterControlChangeNotify(v, &g_on_volume);
        }
        (void)IMMDevice_Release(d);
    }
    return v;
}

static void read_sound(IAudioEndpointVolume *v, BarStatus *s) {
    float level = 0;
    BOOL mute = FALSE;
    s->has_sound = v && SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(v, &level)) && SUCCEEDED(IAudioEndpointVolume_GetMute(v, &mute));
    s->volume = level;
    s->muted = mute != FALSE;
    // Some headsets keep the volume to themselves: Windows offers no range, and quietly ignores a change.
    float lo = 0, hi = 0, step = 0;
    s->fixed = s->has_sound && SUCCEEDED(IAudioEndpointVolume_GetVolumeRange(v, &lo, &hi, &step)) && !(hi > lo);
}
// The device behind the sound: what is the same for all parts of one headset. The volume of one such we can still turn.
static void find_dial(IMMDeviceEnumerator *all, bool fixed) {
    static const PROPERTYKEY k = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };
    IMMDevice *d = NULL;
    IPropertyStore *p = NULL;
    PROPVARIANT v = { 0 };
    bool ok = fixed && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eMultimedia, &d)) && d && SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &p))
        && SUCCEEDED(IPropertyStore_GetValue(p, &k, &v)) && v.vt == VT_CLSID && v.puuid;
    bar_dial_use(ok ? v.puuid : NULL);
    (void)PropVariantClear(&v);
    bar_drop(p); bar_drop(d);
}

// "Speakers", "WH-1000XM5": the device itself, without what drives it.
static void device_name(IMMDeviceEnumerator *all, char out[256]) {
    static const PROPERTYKEY said = { { 0xb3f8fa53, 0x0004, 0x438e, { 0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc } }, 6 }, kind = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 2 };
    IMMDevice *d = NULL;
    IPropertyStore *p = NULL;
    out[0] = 0;
    if (all && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eMultimedia, &d)) && d && SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &p))) {
        char part[2][128] = { "", "" };
        for (int i = 0; i < 2; i++) {
            PROPVARIANT v = { 0 };
            if (SUCCEEDED(IPropertyStore_GetValue(p, i ? &said : &kind, &v)) && v.vt == VT_LPWSTR && WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, part[i], 128, NULL, NULL) == 0) part[i][0] = 0;
            (void)PropVariantClear(&v);
        }
        // "Headphones" says little by itself, "Realtek(R) Audio" even less.
        bool dull = !part[1][0] || strstr(part[1], "High Definition") || strstr(part[1], "Realtek");
        memcpy(out, dull && part[0][0] ? part[0] : part[1], 128);
    }
    bar_drop(p); bar_drop(d);
}

// ---- The volume of each program ----

typedef struct { DWORD pid; uint32_t id; char name[64]; wchar_t path[MAX_PATH]; } Program;

static bool path_of(DWORD pid, wchar_t out[MAX_PATH]) {
    DWORD n = MAX_PATH;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool ok = p && QueryFullProcessImageNameW(p, 0, out, &n);
    if (p) (void)CloseHandle(p);
    if (!ok) out[0] = 0;
    return ok;
}
// "Spotify" rather than "Spotify.exe": what the program calls itself, if it does. Its helpers go by its own name.
static const Program *program(DWORD pid) {
    static Program known[24];
    static uint32_t turn;
    wchar_t path[MAX_PATH], *name = path;
    if (!path_of(pid, path)) return NULL;
    for (uint32_t i = 0; i < ARRAYSIZE(known); i++) if (known[i].pid == pid && _wcsicmp(known[i].path, path) == 0) return &known[i];
    Program *o = &known[turn++ % ARRAYSIZE(known)];
    *o = (Program){ .pid = pid };
    (void)wcscpy_s(o->path, MAX_PATH, path);
    DWORD size = GetFileVersionInfoSizeW(path, NULL);
    void *info = size ? malloc(size) : NULL;
    struct { WORD lang, page; } *tr = NULL;
    UINT len = 0;
    wchar_t *said = NULL, cut[41] = L"";
    if (info && GetFileVersionInfoW(path, 0, size, info) && VerQueryValueW(info, L"\\VarFileInfo\\Translation", (void **)&tr, &len) && len >= sizeof *tr) {
        wchar_t key[64];
        swprintf_s(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->page);
        if (!VerQueryValueW(info, key, (void **)&said, &len) || len < 2) said = NULL;
    }
    for (wchar_t *c = path; *c; c++) if (*c == L'\\') name = c + 1;
    wchar_t *dot = wcsrchr(name, L'.');
    if (dot) *dot = 0;
    (void)wcsncpy_s(cut, 41, said ? said : name, _TRUNCATE);
    // "Discord Helper", "Discord Helper (Renderer)"
    wchar_t *help = wcsstr(cut, L" Helper");
    if (help && help > cut && (!help[7] || help[7] == L' ')) *help = 0;
    if (WideCharToMultiByte(CP_UTF8, 0, cut, -1, o->name, sizeof o->name, NULL, NULL) == 0) o->name[sizeof o->name - 1] = 0;
    free(info);
    o->id = 2166136261u;
    for (const char *c = o->name; *c; c++) o->id = (o->id ^ (uint8_t)*c) * 16777619u;
    return o;
}

enum { MANY = 24 };
typedef struct { BarApp a; bool loud, window; wchar_t path[MAX_PATH]; } Group;
typedef struct { Group *g; uint32_t n; } Groups;
// Whether two programs are in one folder, as an app and its helpers are.
static bool together(const wchar_t *a, const wchar_t *b) {
    const wchar_t *x = wcsrchr(a, L'\\'), *y = wcsrchr(b, L'\\');
    return x && y && x - a == y - b && _wcsnicmp(a, b, (size_t)(x - a)) == 0;
}
static BOOL CALLBACK has_window(HWND h, LPARAM arg) {
    Groups *all = (Groups *)arg;
    wchar_t path[MAX_PATH];
    DWORD pid = 0;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || GetWindowTextLengthW(h) == 0) return TRUE;
    (void)GetWindowThreadProcessId(h, &pid);
    if (path_of(pid, path)) for (uint32_t i = 0; i < all->n; i++) if (together(all->g[i].path, path)) all->g[i].window = true;
    return TRUE;
}
static int by_app(const void *x, const void *y) {
    const Group *a = x, *b = y;
    return a->a.active != b->a.active ? (a->a.active ? -1 : 1) : _stricmp(a->a.name, b->a.name);
}

// Lists the programs that have sound open on the default device; with `set`, changes one of them too. `to` below 0: mutes it, or not.
static uint32_t read_apps(IMMDeviceEnumerator *all, BarApp out[MAX_APPS], uint32_t set, float to) {
    static Group g[MANY];
    IMMDevice *d = NULL;
    IAudioSessionManager2 *m = NULL;
    IAudioSessionEnumerator *e = NULL;
    uint32_t n = 0, shown = 0;
    int count = 0, mute = -1;
    memset(g, 0, sizeof g);
    if (all && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eMultimedia, &d)) && d
        && SUCCEEDED(IMMDevice_Activate(d, &IID_IAudioSessionManager2, CLSCTX_ALL, NULL, (void **)&m))
        && SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(m, &e))) (void)IAudioSessionEnumerator_GetCount(e, &count);
    if (set && to < 0) {
        AcquireSRWLockShared(&g_mu);
        for (uint32_t i = 0; i < g_app_n; i++) if (g_apps[i].id == set) mute = !g_apps[i].muted;
        ReleaseSRWLockShared(&g_mu);
    }
    for (int i = 0; i < count; i++) {
        IAudioSessionControl *c = NULL;
        IAudioSessionControl2 *c2 = NULL;
        ISimpleAudioVolume *v = NULL;
        AudioSessionState st = AudioSessionStateExpired;
        const Program *p = NULL;
        DWORD pid = 0;
        float level = 0;
        BOOL still = FALSE;
        if (SUCCEEDED(IAudioSessionEnumerator_GetSession(e, i, &c))
            && SUCCEEDED(IAudioSessionControl_QueryInterface(c, &IID_IAudioSessionControl2, (void **)&c2))
            && SUCCEEDED(IAudioSessionControl_QueryInterface(c, &IID_ISimpleAudioVolume, (void **)&v))
            && SUCCEEDED(IAudioSessionControl2_GetState(c2, &st)) && st != AudioSessionStateExpired
            && IAudioSessionControl2_IsSystemSoundsSession(c2) != S_OK
            && SUCCEEDED(IAudioSessionControl2_GetProcessId(c2, &pid)) && pid != 0 && (p = program(pid)) != NULL && p->name[0]) {
            if (p->id == set) {
                if (to >= 0) (void)ISimpleAudioVolume_SetMasterVolume(v, to, NULL);
                if (to > 0) (void)ISimpleAudioVolume_SetMute(v, FALSE, NULL); else if (mute >= 0) (void)ISimpleAudioVolume_SetMute(v, mute, NULL);
            }
            (void)ISimpleAudioVolume_GetMasterVolume(v, &level);
            (void)ISimpleAudioVolume_GetMute(v, &still);
            uint32_t at = 0;
            while (at < n && g[at].a.id != p->id) at++;
            if (at == n && n < MANY) {
                g[n++].a = (BarApp){ .id = p->id, .muted = 1 };
                (void)wcscpy_s(g[at].path, MAX_PATH, p->path);
                memcpy(g[at].a.name, p->name, sizeof p->name);
            }
            if (at < n) {
                if (level > g[at].a.volume) g[at].a.volume = level;
                if (!still) g[at].a.muted = 0;
                if (st == AudioSessionStateActive) g[at].a.active = 1;
            }
        }
        bar_drop(v); bar_drop(c2); bar_drop(c);
    }
    bar_drop(e); bar_drop(m); bar_drop(d);
    // Many a service keeps sound open without ever making any: a silent one counts only if it has a window.
    (void)EnumWindows(has_window, (LPARAM)&(Groups){ g, n });
    qsort(g, n, sizeof *g, by_app);
    for (uint32_t i = 0; i < n && shown < MAX_APPS; i++) if (g[i].a.active || g[i].window) {
        out[shown] = g[i].a;
        // Its icon is looked up once.
        Face *f = NULL;
        for (int k = 0; k < FACES && !f; k++) if (g_faces[k].id == g[i].a.id) f = &g_faces[k];
        if (!f) {
            static uint32_t turn;
            uint32_t side = 0;
            uint8_t *px = bar_icon_of(g[i].path, &side);
            AcquireSRWLockExclusive(&g_mu);
            f = &g_faces[turn++ % FACES];
            free(f->px);
            *f = (Face){ g[i].a.id, px ? side : 0, px };
            ReleaseSRWLockExclusive(&g_mu);
        }
        out[shown++].side = f->side;
    }
    return shown;
}

// ---- WinRT helpers ----

static void *statics(const wchar_t *name, const GUID *iid) {
    HSTRING_HEADER h;
    HSTRING s = NULL;
    void *out = NULL;
    if (FAILED(WindowsCreateStringReference(name, (UINT32)wcslen(name), &h, &s))) return NULL;
    return SUCCEEDED(RoGetActivationFactory(s, iid, &out)) ? out : NULL;
}

// The bar's own thread may simply wait for an operation; a program that never answers must not hold it forever.
static bool finished(void *op) {
    IAsyncInfo *i = NULL;
    if (!op || FAILED(IUnknown_QueryInterface((IUnknown *)op, &IID_AsyncInfo_, (void **)&i))) return false;
    AsyncStatus st = Started;
    for (ULONGLONG end = GetTickCount64() + WINRT_TIMEOUT_MS; SUCCEEDED(i->lpVtbl->get_Status(i, &st)) && st == Started && GetTickCount64() < end;) Sleep(2);
    if (st == Started) (void)i->lpVtbl->Cancel(i);
    bar_drop(i);
    return st == Completed;
}

// Takes `h`. Cuts at a whole character.
static void take_text(HSTRING h, char out[256]) {
    UINT32 n = 0;
    const wchar_t *w = WindowsGetStringRawBuffer(h, &n);
    int len = 0;
    while (n > 0 && (len = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, NULL, 0, NULL, NULL)) > 255) {
        n -= n > 85 ? 1 + (UINT32)(len - 255) / 4 : 1;
        if (n > 0 && IS_HIGH_SURROGATE(w[n - 1])) n--;
    }
    len = n > 0 ? WideCharToMultiByte(CP_UTF8, 0, w, (int)n, out, 255, NULL, NULL) : 0;
    out[len] = 0;
    (void)WindowsDeleteString(h);
}

// ---- Network ----

static void read_net(N(INetworkInformationStatics) *net, BarStatus *s, char name[256]) {
    N(IConnectionProfile) *p = NULL;
    s->online = s->wireless = s->bars = 0;
    name[0] = 0;
    if (!net || FAILED(net->lpVtbl->GetInternetConnectionProfile(net, &p)) || !p) return;
    enum N(NetworkConnectivityLevel) level = 0;
    s->online = SUCCEEDED(p->lpVtbl->GetNetworkConnectivityLevel(p, &level)) && level == NetworkConnectivityLevel_InternetAccess;
    HSTRING h = NULL;
    if (SUCCEEDED(p->lpVtbl->get_ProfileName(p, &h))) take_text(h, name);
    N(IConnectionProfile2) *q = NULL;
    if (SUCCEEDED(p->lpVtbl->QueryInterface(p, &IID_Profile2, (void **)&q)) && q) {
        boolean wlan = 0;
        s->wireless = SUCCEEDED(q->lpVtbl->get_IsWlanConnectionProfile(q, &wlan)) && wlan;
        __FIReference_1_byte *r = NULL;
        BYTE bars = 4;
        if (SUCCEEDED(q->lpVtbl->GetSignalBars(q, &r)) && r) (void)r->lpVtbl->get_Value(r, &bars);
        s->bars = bars > 4 ? 4 : bars;
        bar_drop(r);
        bar_drop(q);
    }
    bar_drop(p);
}

// ---- Media ----

// The middle square of the picture, `size` pixels wide, as straight RGBA.
static uint8_t *decode(IStream *file, UINT size) {
    IWICImagingFactory *f = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapClipper *cut = NULL;
    IWICBitmapScaler *fit = NULL;
    IWICFormatConverter *rgba = NULL;
    uint8_t *px = NULL;
    UINT w = 0, h = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))
        && SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(f, file, NULL, WICDecodeMetadataCacheOnDemand, &d))
        && SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &frame))
        && SUCCEEDED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) && w > 0 && h > 0 && w <= 8192 && h <= 8192
        && SUCCEEDED(IWICImagingFactory_CreateBitmapClipper(f, &cut))
        && SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(f, &fit))
        && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &rgba))) {
        INT side = (INT)(w < h ? w : h);
        WICRect r = { ((INT)w - side) / 2, ((INT)h - side) / 2, side, side };
        px = malloc(size * size * 4);
        if (px && (FAILED(IWICBitmapClipper_Initialize(cut, (IWICBitmapSource *)frame, &r))
            || FAILED(IWICBitmapScaler_Initialize(fit, (IWICBitmapSource *)cut, size, size, WICBitmapInterpolationModeFant))
            || FAILED(IWICFormatConverter_Initialize(rgba, (IWICBitmapSource *)fit, &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))
            || FAILED(IWICFormatConverter_CopyPixels(rgba, NULL, size * 4, size * size * 4, px)))) {
            free(px);
            px = NULL;
        }
    }
    bar_drop(rgba); bar_drop(fit); bar_drop(cut); bar_drop(frame); bar_drop(d); bar_drop(f);
    return px;
}

typedef HRESULT (WINAPI *StreamOver)(IUnknown *, REFIID, void **);

static uint8_t *read_cover(StreamRef *ref, UINT size) {
    __FIAsyncOperation_1_Windows__CStorage__CStreams__CIRandomAccessStreamWithContentType *op = NULL;
    __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamWithContentType *s = NULL;
    IStream *file = NULL;
    uint8_t *px = NULL;
    HMODULE m = LoadLibraryExW(L"shcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    StreamOver over = m ? (StreamOver)(void *)GetProcAddress(m, "CreateStreamOverRandomAccessStream") : NULL;
    if (over && SUCCEEDED(ref->lpVtbl->OpenReadAsync(ref, &op)) && finished(op) && SUCCEEDED(op->lpVtbl->GetResults(op, &s)) && s
        && SUCCEEDED(over((IUnknown *)s, &IID_IStream, (void **)&file))) px = decode(file, size);
    bar_drop(file); bar_drop(s); bar_drop(op);
    return px;
}

typedef struct { char title[256], artist[256]; uint8_t *cover; } Song;

static bool read_song(Session *s, Song *out) {
    __FIAsyncOperation_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSessionMediaProperties *op = NULL;
    M(MediaProperties) *p = NULL;
    memset(out, 0, sizeof *out);
    if (SUCCEEDED(s->lpVtbl->TryGetMediaPropertiesAsync(s, &op)) && finished(op) && SUCCEEDED(op->lpVtbl->GetResults(op, &p)) && p) {
        HSTRING h = NULL;
        if (SUCCEEDED(p->lpVtbl->get_Title(p, &h))) take_text(h, out->title);
        h = NULL;
        if (SUCCEEDED(p->lpVtbl->get_Artist(p, &h))) take_text(h, out->artist);
        StreamRef *ref = NULL;
        if (SUCCEEDED(p->lpVtbl->get_Thumbnail(p, &ref)) && ref) out->cover = read_cover(ref, COVER);
        bar_drop(ref);
    }
    bool ok = p != NULL;
    bar_drop(p); bar_drop(op);
    return ok;
}

// Only while the music panel is open: the small one is all the bar needs.
static uint8_t *read_big(Session *s) {
    __FIAsyncOperation_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSessionMediaProperties *op = NULL;
    M(MediaProperties) *p = NULL;
    StreamRef *ref = NULL;
    uint8_t *px = NULL;
    if (s && SUCCEEDED(s->lpVtbl->TryGetMediaPropertiesAsync(s, &op)) && finished(op) && SUCCEEDED(op->lpVtbl->GetResults(op, &p)) && p
        && SUCCEEDED(p->lpVtbl->get_Thumbnail(p, &ref)) && ref) px = read_cover(ref, BIG_COVER);
    bar_drop(ref); bar_drop(p); bar_drop(op);
    return px;
}

// The colour a cover is remembered by: its pixels, the vivid ones counting most.
static uint32_t accent_of(const uint8_t *px) {
    double sum[3] = { 0 }, all = 0;
    for (int i = 0; px && i < COVER * COVER; i++, px += 4) {
        int hi = max(px[0], max(px[1], px[2])), lo = min(px[0], min(px[1], px[2]));
        double w = (double)(hi - lo) * (double)(hi - lo) / 255.0 * (hi / 255.0) + 0.5;
        for (int k = 0; k < 3; k++) sum[k] += px[k] * w;
        all += w;
    }
    if (all <= 0) return 0;
    return (uint32_t)(sum[0] / all) << 16 | (uint32_t)(sum[1] / all) << 8 | (uint32_t)(sum[2] / all);
}

// Where the song is, and how long. Programs report it now and then; in between it runs on by itself.
static void read_time(Session *s, bool playing) {
    M(TimelineProperties) *t = NULL;
    struct __x_ABI_CWindows_CFoundation_CTimeSpan at = { 0 }, from = { 0 }, to = { 0 };
    struct __x_ABI_CWindows_CFoundation_CDateTime when = { 0 };
    FILETIME ft;
    double pos = 0, len = 0;
    if (s && SUCCEEDED(s->lpVtbl->GetTimelineProperties(s, &t)) && t) {
        (void)t->lpVtbl->get_Position(t, &at);
        (void)t->lpVtbl->get_StartTime(t, &from);
        (void)t->lpVtbl->get_EndTime(t, &to);
        (void)t->lpVtbl->get_LastUpdatedTime(t, &when);
        GetSystemTimeAsFileTime(&ft);
        double age = (double)((int64_t)((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - when.UniversalTime) / 1e7;
        len = (double)(to.Duration - from.Duration) / 1e7;
        pos = (double)(at.Duration - from.Duration) / 1e7;
        if (playing && age > 0 && age < 86400) pos += age;
    }
    bar_drop(t);
    AcquireSRWLockExclusive(&g_mu);
    g_len = len > 0 ? len : 0;
    g_pos = pos > 0 ? pos : 0;
    g_pos_at = GetTickCount64();
    ReleaseSRWLockExclusive(&g_mu);
}

static void read_play(Session *s, BarStatus *b) {
    b->playing = b->can_prev = b->can_next = b->can_seek = 0;
    M(PlaybackInfo) *i = NULL;
    M(PlaybackControls) *c = NULL;
    if (!s || FAILED(s->lpVtbl->GetPlaybackInfo(s, &i)) || !i) return;
    enum __x_ABI_CWindows_CMedia_CControl_CGlobalSystemMediaTransportControlsSessionPlaybackStatus st = 0;
    b->playing = SUCCEEDED(i->lpVtbl->get_PlaybackStatus(i, &st)) && st == GlobalSystemMediaTransportControlsSessionPlaybackStatus_Playing;
    if (SUCCEEDED(i->lpVtbl->get_Controls(i, &c)) && c) {
        boolean yes = 0;
        b->can_prev = SUCCEEDED(c->lpVtbl->get_IsPreviousEnabled(c, &yes)) && yes;
        yes = 0;
        b->can_next = SUCCEEDED(c->lpVtbl->get_IsNextEnabled(c, &yes)) && yes;
        yes = 0;
        b->can_seek = SUCCEEDED(c->lpVtbl->get_IsPlaybackPositionEnabled(c, &yes)) && yes;
    }
    bar_drop(c); bar_drop(i);
}

static volatile LONG g_held;                      // Paused from here.

// s: what the bar shows. other: what Windows would show instead, while it is quiet.
typedef struct { Session *s, *other; EventRegistrationToken song, play, time, starts; bool other_played; } Watched;

// Closed 0, opened 1, changing 2, stopped 3, playing 4, paused 5; -1 when it is gone.
static int status_of(Session *s) {
    M(PlaybackInfo) *i = NULL;
    enum __x_ABI_CWindows_CMedia_CControl_CGlobalSystemMediaTransportControlsSessionPlaybackStatus st = 0;
    bool ok = s && SUCCEEDED(s->lpVtbl->GetPlaybackInfo(s, &i)) && i && SUCCEEDED(i->lpVtbl->get_PlaybackStatus(i, &st));
    bar_drop(i);
    return ok ? (int)st : -1;
}
static bool alive(Session *s) { int st = status_of(s); return st == 2 || st == 4 || st == 5; }
static bool same_app(Session *a, Session *b) {
    HSTRING x = NULL, y = NULL;
    INT32 cmp = 1;
    if (SUCCEEDED(a->lpVtbl->get_SourceAppUserModelId(a, &x)) && SUCCEEDED(b->lpVtbl->get_SourceAppUserModelId(b, &y))) (void)WindowsCompareStringOrdinal(x, y, &cmp);
    (void)WindowsDeleteString(x);
    (void)WindowsDeleteString(y);
    return cmp == 0;
}

// Windows moves on to another program as soon as the one that played pauses, and the next press would go there. So we stay
// with ours until another one plays; and after a press on pause here, until another one starts to. True when it is another one now.
static bool watch(Watched *w, Media *m) {
    static Ear song = { &k_ear, &IID_SongChanged, SONG }, play = { &k_ear, &IID_PlayChanged, PLAY }, time = { &k_ear, &IID_TimeChanged, TIME }, starts = { &k_ear, &IID_PlayChanged, SESSION };
    Session *now = NULL, *before = w->other;
    if (before) {
        (void)before->lpVtbl->remove_PlaybackInfoChanged(before, w->starts);
        w->other = NULL;
    }
    if (m && FAILED(m->lpVtbl->GetCurrentSession(m, &now))) now = NULL;
    if (w->s && now && alive(w->s)) {
        bool same = same_app(w->s, now), plays = status_of(now) == 4;
        bool knew = before ? w->other_played && same_app(before, now) : g_held != 0;
        if (same || !plays || knew) {
            bar_drop(before);
            if (same) bar_drop(now);
            else { w->other = now; w->other_played = plays; (void)now->lpVtbl->add_PlaybackInfoChanged(now, (void *)&starts, &w->starts); }
            return false;
        }
    }
    bar_drop(before);
    (void)InterlockedExchange(&g_held, 0);
    if (w->s) {
        (void)w->s->lpVtbl->remove_MediaPropertiesChanged(w->s, w->song);
        (void)w->s->lpVtbl->remove_PlaybackInfoChanged(w->s, w->play);
        (void)w->s->lpVtbl->remove_TimelinePropertiesChanged(w->s, w->time);
        bar_drop(w->s);
    }
    w->s = now;
    if (now) {
        (void)now->lpVtbl->add_MediaPropertiesChanged(now, (void *)&song, &w->song);
        (void)now->lpVtbl->add_PlaybackInfoChanged(now, (void *)&play, &w->play);
        (void)now->lpVtbl->add_TimelinePropertiesChanged(now, (void *)&time, &w->time);
    }
    return true;
}

static Media *open_media(void) {
    static Ear changed = { &k_ear, &IID_SessionChanged, SESSION };
    M(ManagerStatics) *st = statics(L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager", &IID_MediaStatics);
    __FIAsyncOperation_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSessionManager *op = NULL;
    Media *m = NULL;
    if (st && SUCCEEDED(st->lpVtbl->RequestAsync(st, &op)) && finished(op)) (void)op->lpVtbl->GetResults(op, &m);
    EventRegistrationToken t;
    if (m) (void)m->lpVtbl->add_CurrentSessionChanged(m, (void *)&changed, &t);
    static Ear list = { &k_ear, &IID_SessionsChanged, SESSION };
    if (m) (void)m->lpVtbl->add_SessionsChanged(m, (void *)&list, &t);
    bar_drop(op); bar_drop(st);
    return m;
}

// ---- Buttons: a thread of their own, so that they never wait for a cover or a slow program. ----

enum { HOPE_MS = 1500, CHECK_MS = 700, TRUTH_MS = 1000, ANSWER_MS = 400 };
static Session *g_session;                        // What the buttons are for. Under g_mu, like the next two.
static bool g_hope;                               // What play or pause was pressed for,
static ULONGLONG g_hope_until;                    // and until when that is shown, whatever the program still says.
static HANDLE g_press;
static volatile LONG g_pressed;

static bool is_playing(Session *s) {
    M(PlaybackInfo) *i = NULL;
    enum __x_ABI_CWindows_CMedia_CControl_CGlobalSystemMediaTransportControlsSessionPlaybackStatus st = 0;
    bool yes = SUCCEEDED(s->lpVtbl->GetPlaybackInfo(s, &i)) && i && SUCCEEDED(i->lpVtbl->get_PlaybackStatus(i, &st)) && st == GlobalSystemMediaTransportControlsSessionPlaybackStatus_Playing;
    bar_drop(i);
    return yes;
}
static bool took(HRESULT hr, __FIAsyncOperation_1_boolean *op) {
    IAsyncInfo *i = NULL;
    AsyncStatus st = Started;
    boolean yes = 0;
    if (FAILED(hr) || !op) return false;
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)op, &IID_AsyncInfo_, (void **)&i))) {
        for (ULONGLONG end = GetTickCount64() + ANSWER_MS; SUCCEEDED(i->lpVtbl->get_Status(i, &st)) && st == Started && GetTickCount64() < end;) Sleep(2);
        bar_drop(i);
    }
    // A slow program has at least been told, and the next press must not wait for it.
    bool ok = st == Started || (st == Completed && SUCCEEDED(op->lpVtbl->GetResults(op, &yes)) && yes);
    bar_drop(op);
    return ok;
}
// Says which of the two it should be. "The other one" would undo itself when pressed twice or when the state is old.
static void play_or_pause(Session *s, bool play) {
    __FIAsyncOperation_1_boolean *op = NULL;
    HRESULT hr = play ? s->lpVtbl->TryPlayAsync(s, &op) : s->lpVtbl->TryPauseAsync(s, &op);
    if (took(hr, op) || is_playing(s) == play) return;
    op = NULL;                                    // Some programs only know the one button.
    hr = s->lpVtbl->TryTogglePlayPauseAsync(s, &op);
    (void)took(hr, op);
}
static DWORD WINAPI buttons(void *arg) {
    (void)arg;
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return 1;
    int check = 0;                                // 2: did it work? 1: what is it now?
    for (;;) {
        bool late = WaitForSingleObject(g_press, check == 2 ? CHECK_MS : check == 1 ? TRUTH_MS : INFINITE) == WAIT_TIMEOUT;
        LONG what = InterlockedExchange(&g_pressed, 0);
        __FIAsyncOperation_1_boolean *op = NULL;
        AcquireSRWLockShared(&g_mu);
        Session *s = g_session;
        bool play = g_hope;
        if (s) (void)s->lpVtbl->AddRef(s);
        ReleaseSRWLockShared(&g_mu);
        if (s && (what & TOGGLE)) play_or_pause(s, play);
        else if (s && late && check == 2 && is_playing(s) != play) play_or_pause(s, play); // It got lost: once more.
        if (late && check == 1) todo(PLAY);       // By now it is what it is.
        check = (what & TOGGLE) ? 2 : late ? check - 1 : check;
        if (s && (what & PREV)) { HRESULT hr = s->lpVtbl->TrySkipPreviousAsync(s, &op); (void)took(hr, op); }
        op = NULL;
        if (s && (what & NEXT)) { HRESULT hr = s->lpVtbl->TrySkipNextAsync(s, &op); (void)took(hr, op); }
        bar_drop(s);
    }
}

// ---- The thread ----

static DWORD WINAPI run(void *arg) {
    (void)arg;
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return 1;
    IMMDeviceEnumerator *all = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&all))) (void)IMMDeviceEnumerator_RegisterEndpointNotificationCallback(all, &g_on_device);
    IAudioEndpointVolume *vol = NULL;
    N(INetworkInformationStatics) *net = NULL;
    Media *media = NULL;
    Watched at = { 0 };
    BarStatus s = { 0 };
    char name[256] = "", device[256] = "";
    Song song = { 0 };
    bool first = true;
    for (LONG what = DEVICE;;) {
        if ((what & OUT_SET) && bar_out_use(all, (uint32_t)g_out_id)) what |= DEVICE;
        if (what & DEVICE) {
            if (vol) { (void)IAudioEndpointVolume_UnregisterControlChangeNotify(vol, &g_on_volume); bar_drop(vol); }
            vol = open_sound(all);
        }
        if (what & DEVICE) { read_sound(vol, &s); find_dial(all, s.fixed != 0); }
        if (vol && (what & SET_VOLUME) && !bar_dial_set((float)g_want_volume / 10000.0f)) (void)IAudioEndpointVolume_SetMasterVolumeLevelScalar(vol, (float)g_want_volume / 10000.0f, NULL);
        if (vol && (what & SET_MUTE)) (void)IAudioEndpointVolume_SetMute(vol, g_want_mute != 0, NULL);
        if (what & (DEVICE | VOLUME | SET_VOLUME | SET_MUTE)) {
            read_sound(vol, &s);
            if (s.fixed && bar_dial_volume(&s.volume)) s.fixed = 0;
            if (what & DEVICE) device_name(all, device);
        }
        if (what & NET) { read_net(net, &s, name); bar_far_news(); }
        if ((what & PLAY) && at.other && !alive(at.s)) what |= SESSION;
        if ((what & SESSION) && watch(&at, media)) {
            if (at.s) (void)at.s->lpVtbl->AddRef(at.s);
            AcquireSRWLockExclusive(&g_mu);
            Session *was = g_session;
            g_session = at.s;
            g_hope_until = 0;
            ReleaseSRWLockExclusive(&g_mu);
            bar_drop(was);
        }
        uint8_t *old = NULL;
        bool new_song = (what & (SESSION | SONG)) != 0;
        if (new_song) {
            old = song.cover;
            Song next = { 0 };
            if (at.s) (void)read_song(at.s, &next);
            song = next;
            s.has_media = song.title[0] != 0;
        }
        if (what & (SESSION | SONG | PLAY)) read_play(at.s, &s);
        if (at.s && (what & SEEK)) {
            __FIAsyncOperation_1_boolean *op = NULL;
            (void)at.s->lpVtbl->TryChangePlaybackPositionAsync(at.s, (INT64)g_want_seek * 10000LL, &op);
            bar_drop(op);
        }
        if (what & (SESSION | SONG | PLAY | TIME)) read_time(at.s, s.playing != 0);
        uint8_t *big = NULL;
        bool new_big = (what & BIG) != 0 || (new_song && g_want_big != 0);
        if (new_big && g_want_big != 0) big = read_big(at.s);
        BarApp apps[MAX_APPS] = { 0 };
        uint32_t app_n = 0;
        bool new_apps = g_want_apps != 0 && (what & (APPS | APP_SET | DEVICE)) != 0;
        if (new_apps) app_n = read_apps(all, apps, (what & APP_SET) ? (uint32_t)g_app_id : 0, (float)g_app_volume / 10000.0f);

        bool new_outs = g_want_apps != 0 && (what & (OUTS | OUT_SET | DEVICE)) != 0 && bar_out_look(all);

        AcquireSRWLockExclusive(&g_mu);
        // Just pressed: the program may still be saying what was before.
        if (g_hope_until && (((what & (SESSION | SONG | PLAY)) && (s.playing != 0) == g_hope) || GetTickCount64() >= g_hope_until)) g_hope_until = 0;
        if (g_hope_until) s.playing = g_hope; else if (s.playing) g_held = 0;
        if (new_song) {
            bool same = old && song.cover && memcmp(old, song.cover, COVER * COVER * 4) == 0;
            uint32_t rev = g_now.cover_rev;
            static uint32_t covers;
            s.cover_rev = !song.cover ? 0 : same ? rev : ++covers;
            g_cover = song.cover;
            if (!same) s.accent = accent_of(song.cover);
        }
        if (new_big) {
            static uint32_t bigs;
            free(g_big);
            g_big = big;
            s.big_rev = big ? ++bigs : 0;
        }
        if (new_apps && (app_n != g_app_n || memcmp(apps, g_apps, sizeof apps) != 0)) {
            memcpy(g_apps, apps, sizeof apps);
            g_app_n = app_n;
            s.apps_rev++;
        }
        if (new_outs) s.apps_rev++;
        bool changed = first || (what & (TIME | SEEK)) != 0 || memcmp(&g_now, &s, sizeof s) != 0 || strcmp(g_text[0], name) != 0 || strcmp(g_text[1], song.title) != 0 || strcmp(g_text[2], song.artist) != 0 || strcmp(g_text[3], device) != 0;
        g_now = s;
        memcpy(g_text[0], name, 256);
        memcpy(g_text[1], song.title, 256);
        memcpy(g_text[2], song.artist, 256);
        memcpy(g_text[3], device, 256);
        ReleaseSRWLockExclusive(&g_mu);
        free(old);
        if (changed) bar_changed();

        if (first) {
            // The slower two come after the volume is already up.
            static Ear moved = { &k_ear, &IID_NetChanged, NET };
            first = false;
            net = statics(L"Windows.Networking.Connectivity.NetworkInformation", &IID_NetStatics);
            EventRegistrationToken t;
            if (net) (void)net->lpVtbl->add_NetworkStatusChanged(net, (void *)&moved, &t);
            what = NET;
            media = open_media();
            if (media) (void)InterlockedOr(&g_todo, SESSION);
            continue;
        }
        while ((what = InterlockedExchange(&g_todo, 0)) == 0) {
            // Nothing reports a change in signal strength, so look now and then while on Wi-Fi.
            // Nor when a program starts to play, so look while the list is on screen.
            DWORD wait = g_want_apps ? APPS_REFRESH_MS : s.wireless ? WIFI_REFRESH_MS : INFINITE;
            if (WaitForSingleObject(g_wake, wait) == WAIT_TIMEOUT) { what = g_want_apps ? APPS : NET; break; }
        }
    }
}

// ---- For the Blood side ----

static void thread(LPTHREAD_START_ROUTINE f) {
    (void)bar_spawn(f, NULL, 256);
}

void bar_start(void) {
    if (g_wake) return;
    g_ui_thread = GetCurrentThreadId();
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_wake) return;
    g_press = CreateEventW(NULL, FALSE, FALSE, NULL);
    thread(run);
    if (g_press) thread(buttons);
    bar_front_start();
    bar_apps_start();
    bar_notes_start();
    bar_voice_start();
    bar_discord_start();
    bar_clips_start();
    bar_shots_start();
    bar_desk_start();
    if (GetEnvironmentVariableW(L"AORTA_NO_TRAY", NULL, 0) == 0) bar_tray_start();
}
uint32_t bar_rev(void) { return (uint32_t)g_rev; }
void bar_read(BarStatus *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_now;
    ReleaseSRWLockShared(&g_mu);
    out->tray_rev = bar_tray_rev();
}
size_t bar_text(uint32_t which, uint8_t *out, size_t cap) {
    if (which > 3) return 0;
    AcquireSRWLockShared(&g_mu);
    size_t n = strlen(g_text[which]);
    if (n > cap) n = 0;
    memcpy(out, g_text[which], n);
    ReleaseSRWLockShared(&g_mu);
    return n;
}
// Copies the cover and says how wide it is, or 0.
uint32_t bar_cover(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_mu);
    bool ok = g_cover && cap >= COVER * COVER * 4;
    if (ok) memcpy(out, g_cover, COVER * COVER * 4);
    ReleaseSRWLockShared(&g_mu);
    return ok ? COVER : 0;
}
void bar_set_volume(float v) {
    v = v > 0 ? (v < 1 ? v : 1) : 0;
    (void)InterlockedExchange(&g_want_volume, (LONG)(v * 10000.0f + 0.5f));
    todo(SET_VOLUME);
}
void bar_sound_news(void) { todo(VOLUME); }
void bar_set_mute(uint32_t on) { (void)InterlockedExchange(&g_want_mute, on != 0); todo(SET_MUTE); }
void bar_media(uint32_t button) {
    if (button == 1) {                            // Shown at once; the program follows.
        AcquireSRWLockExclusive(&g_mu);
        if (g_now.playing) g_pos += (double)(GetTickCount64() - g_pos_at) / 1000.0;
        g_pos_at = GetTickCount64();
        g_now.playing = !g_now.playing;
        g_hope = g_now.playing != 0;
        g_held = !g_hope;
        g_hope_until = GetTickCount64() + HOPE_MS;
        ReleaseSRWLockExclusive(&g_mu);
        bar_changed();
    }
    (void)InterlockedOr(&g_pressed, button == 0 ? PREV : button == 1 ? TOGGLE : NEXT);
    (void)SetEvent(g_press);
}


void bar_want_big(uint32_t on) { (void)InterlockedExchange(&g_want_big, on != 0); todo(BIG); }
// Hands over the large cover once and forgets it: the UI keeps its own copy.
uint32_t bar_big(uint8_t *out, size_t cap) {
    AcquireSRWLockExclusive(&g_mu);
    bool ok = g_big && cap >= BIG_COVER * BIG_COVER * 4;
    if (ok) memcpy(out, g_big, BIG_COVER * BIG_COVER * 4);
    free(g_big);
    g_big = NULL;
    ReleaseSRWLockExclusive(&g_mu);
    return ok ? BIG_COVER : 0;
}
void bar_want_apps(uint32_t on) { (void)InterlockedExchange(&g_want_apps, on != 0); todo(APPS | OUTS); if (on) bar_dial_look(); }
uint32_t bar_app_at(size_t i, BarApp *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_app_n;
    if (ok) *out = g_apps[i];
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
size_t bar_app_pixels(uint32_t id, uint8_t *out, size_t cap) {
    size_t n = 0;
    AcquireSRWLockShared(&g_mu);
    for (int i = 0; i < FACES; i++) if (g_faces[i].id == id && g_faces[i].px && (size_t)g_faces[i].side * g_faces[i].side * 4 <= cap) { n = (size_t)g_faces[i].side * g_faces[i].side * 4; memcpy(out, g_faces[i].px, n); }
    ReleaseSRWLockShared(&g_mu);
    return n;
}
void bar_play_on(uint32_t id) { (void)InterlockedExchange(&g_out_id, (LONG)id); todo(OUT_SET); }
// Below 0: mutes it, or lets it be heard again.
void bar_app_volume(uint32_t id, float v) {
    v = v < 1 ? v : 1;
    (void)InterlockedExchange(&g_app_volume, v < 0 ? -10000 : (LONG)(v * 10000.0f + 0.5f));
    (void)InterlockedExchange(&g_app_id, (LONG)id);
    todo(APP_SET);
}
// Seconds into the song now, and its length; 0 when the program doesn't say.
void bar_time(float out[2]) {
    AcquireSRWLockShared(&g_mu);
    double at = g_pos + (g_now.playing ? (double)(GetTickCount64() - g_pos_at) / 1000.0 : 0);
    out[1] = (float)g_len;
    out[0] = (float)(g_len > 0 && at > g_len ? g_len : at);
    ReleaseSRWLockShared(&g_mu);
}
void bar_seek(float seconds) {
    (void)InterlockedExchange(&g_want_seek, (LONG)(seconds * 1000.0f));
    AcquireSRWLockExclusive(&g_mu);
    g_pos = seconds;
    g_pos_at = GetTickCount64();
    ReleaseSRWLockExclusive(&g_mu);
    todo(SEEK);
}
