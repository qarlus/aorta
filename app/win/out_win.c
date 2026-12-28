// What the sound can come out of: the devices Windows knows, and which of them it uses.
#include "bar_win.h"
#include <mmdeviceapi.h>

enum { MAX_OUTS = 6, MANY_OUTS = 16, ID = 200 };
typedef struct { BarOut o; wchar_t id[ID]; } Output;
static SRWLOCK g_mu = SRWLOCK_INIT;
static Output g_outs[MAX_OUTS];
static uint32_t g_n;

// Windows' settings change the device through this. It isn't documented, but has been the same since Windows 7.
typedef struct Policy Policy;
typedef struct PolicyVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Policy *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(Policy *);
    ULONG (STDMETHODCALLTYPE *Release)(Policy *);
    void *formats[10];
    HRESULT (STDMETHODCALLTYPE *SetDefaultEndpoint)(Policy *, LPCWSTR, ERole);
} PolicyVtbl;
struct Policy { const PolicyVtbl *vt; };
static const GUID k_policy_class = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } };
static const GUID k_policy = { 0xf8679f50, 0x850a, 0x41cf, { 0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8 } };

static void drop(void *p) { if (p) (void)IUnknown_Release((IUnknown *)p); }

static void text_in(IPropertyStore *p, const PROPERTYKEY *k, char *out, int cap) {
    PROPVARIANT v = { 0 };
    if (FAILED(IPropertyStore_GetValue(p, k, &v)) || v.vt != VT_LPWSTR || WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, out, cap, NULL, NULL) == 0) out[0] = 0;
    (void)PropVariantClear(&v);
}
static bool describe(IMMDevice *d, BarOut *o) {
    static const PROPERTYKEY said = { { 0xb3f8fa53, 0x0004, 0x438e, { 0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc } }, 6 }, part = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 2 },
        form = { { 0x1da5d803, 0xd492, 0x4edd, { 0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e } }, 0 };
    IPropertyStore *p = NULL;
    if (FAILED(IMMDevice_OpenPropertyStore(d, STGM_READ, &p)) || !p) return false;
    text_in(p, &said, o->maker, sizeof o->maker);
    text_in(p, &part, o->part, sizeof o->part);
    PROPVARIANT v = { 0 };
    if (SUCCEEDED(IPropertyStore_GetValue(p, &form, &v)) && v.vt == VT_UI4) o->form = v.ulVal;
    (void)PropVariantClear(&v);
    drop(p);
    return true;
}
static bool used(IMMDeviceEnumerator *all, ERole role, wchar_t out[ID]) {
    IMMDevice *d = NULL;
    LPWSTR id = NULL;
    bool ok = SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, role, &d)) && d && SUCCEEDED(IMMDevice_GetId(d, &id)) && wcscpy_s(out, ID, id) == 0;
    if (!ok) out[0] = 0;
    CoTaskMemFree(id);
    drop(d);
    return ok;
}

// Looks at the devices again. True if something about them is new.
bool bar_out_look(void *enumerator) {
    static Output now[MANY_OUTS];
    IMMDeviceEnumerator *all = enumerator;
    IMMDeviceCollection *c = NULL;
    wchar_t main[ID];
    UINT count = 0;
    uint32_t n = 0;
    if (!all) return false;
    memset(now, 0, sizeof now);
    (void)used(all, eMultimedia, main);
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(all, eRender, DEVICE_STATE_ACTIVE, &c)) && c) (void)IMMDeviceCollection_GetCount(c, &count);
    for (UINT i = 0; i < count && n < MANY_OUTS; i++) {
        IMMDevice *d = NULL;
        LPWSTR id = NULL;
        Output *o = &now[n];
        if (SUCCEEDED(IMMDeviceCollection_Item(c, i, &d)) && d && SUCCEEDED(IMMDevice_GetId(d, &id)) && wcslen(id) < ID && describe(d, &o->o)) {
            (void)wcscpy_s(o->id, ID, id);
            o->o.id = 2166136261u;
            for (const wchar_t *k = id; *k; k++) o->o.id = (o->o.id ^ *k) * 16777619u;
            o->o.used = wcscmp(id, main) == 0;
            n++;
        }
        CoTaskMemFree(id);
        drop(d);
    }
    drop(c);
    // The one in use is always among those that are kept.
    for (uint32_t i = MAX_OUTS; i < n; i++) if (now[i].o.used) now[MAX_OUTS - 1] = now[i];
    if (n > MAX_OUTS) n = MAX_OUTS;
    AcquireSRWLockExclusive(&g_mu);
    bool news = n != g_n || memcmp(g_outs, now, sizeof g_outs) != 0;
    memcpy(g_outs, now, sizeof g_outs);
    g_n = n;
    ReleaseSRWLockExclusive(&g_mu);
    return news;
}

// Plays on this one from now on. Calls move along, unless they were on a device of their own.
bool bar_out_use(void *enumerator, uint32_t id) {
    wchar_t to[ID] = L"", main[ID], calls[ID];
    Policy *p = NULL;
    AcquireSRWLockShared(&g_mu);
    for (uint32_t i = 0; i < g_n; i++) if (g_outs[i].o.id == id) memcpy(to, g_outs[i].id, sizeof to);
    ReleaseSRWLockShared(&g_mu);
    if (!enumerator || !to[0] || FAILED(CoCreateInstance(&k_policy_class, NULL, CLSCTX_ALL, &k_policy, (void **)&p)) || !p) return false;
    bool along = used(enumerator, eMultimedia, main) && used(enumerator, eCommunications, calls) && wcscmp(main, calls) == 0;
    bool ok = SUCCEEDED(p->vt->SetDefaultEndpoint(p, to, eConsole));
    ok = SUCCEEDED(p->vt->SetDefaultEndpoint(p, to, eMultimedia)) && ok;
    if (along) ok = SUCCEEDED(p->vt->SetDefaultEndpoint(p, to, eCommunications)) && ok;
    drop(p);
    return ok;
}

uint32_t bar_out_at(size_t i, BarOut *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_n;
    if (ok) *out = g_outs[i].o;
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
