// Wi-Fi networks and Bluetooth devices for the controls panel: a thread that only looks while the panel is open.
#include "bar_win.h"
#include <roapi.h>
#include <winstring.h>
#include <windows.devices.radios.h>
#include <wlanapi.h>
#include <cfgmgr32.h>
#include <mmdeviceapi.h>
#include <devicetopology.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksproxy.h>
#include <stdio.h>

#define R(x) __x_ABI_CWindows_CDevices_CRadios_C##x
typedef __FIVectorView_1_Windows__CDevices__CRadios__CRadio Radios;
typedef __FIAsyncOperation_1___FIVectorView_1_Windows__CDevices__CRadios__CRadio RadiosOp;
typedef __FIAsyncOperation_1_Windows__CDevices__CRadios__CRadioAccessStatus AccessOp;

static const GUID k_radio_statics = { 0x5fb6a12e, 0x67cb, 0x46ae, { 0xaa, 0xe9, 0x65, 0x91, 0x9f, 0x86, 0xef, 0xf4 } };
static const GUID k_async = { 0x00000036, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const GUID k_enumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const GUID k_ienumerator = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const GUID k_topology = { 0x2a07407e, 0x6497, 0x4a18, { 0x97, 0x87, 0x32, 0xf7, 0x9b, 0xd0, 0xd9, 0x8f } };
static const GUID k_ks_control = { 0x28f54685, 0x06fd, 0x11d2, { 0xb2, 0x7a, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96 } };
static const GUID k_bt_audio = { 0x7fa06c40, 0xb8f6, 0x4c7e, { 0x85, 0x56, 0xe8, 0xc3, 0x3a, 0x12, 0xe5, 0x4d } };
static const PROPERTYKEY k_container = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };
static const DEVPROPKEY k_dev_container = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };
static const DEVPROPKEY k_dev_name = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
static const DEVPROPKEY k_dev_class = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 9 };
static const DEVPROPKEY k_dev_connected = { { 0x83da6326, 0x97a6, 0x4088, { 0x94, 0x53, 0xa1, 0x92, 0x3f, 0x57, 0x3b, 0x29 } }, 15 };
static const DEVPROPKEY k_dev_battery = { { 0x104ea319, 0x6ee2, 0x4701, { 0xbd, 0x47, 0x8d, 0xdb, 0xf4, 0x25, 0xbb, 0xe5 } }, 2 };
static const DEVPROPKEY k_dev_kind = { { 0x2bd67d8b, 0x8beb, 0x48d5, { 0x87, 0xe0, 0x6c, 0xda, 0x34, 0x28, 0x04, 0x0a } }, 10 };

enum { WANT_NOTHING, WANT_SUMMARY, WANT_WIFI, WANT_BLUE };
enum { LOOK_MS = 2000, SOON_MS = 400, SCAN_MS = 12000, JOIN_MS = 20000, LINK_MS = 12000, ANSWER_MS = 5000 };
enum { MAX_NETS = 40, MAX_BLUE = 24, MAX_KEY = 128 };
enum { DO_WIFI_OFF, DO_WIFI_ON, DO_BLUE_OFF, DO_BLUE_ON, DO_JOIN, DO_LEAVE, DO_LINK, DO_UNLINK };
enum { STILL, BUSY, FAILED };                     // `state` of a network or a device
enum { LOCK_NONE, LOCK_PASSWORD, LOCK_OTHER };

typedef struct { BarNear b; uint8_t ssid[DOT11_SSID_MAX_LENGTH]; ULONG len; wchar_t profile[WLAN_MAX_NAME_LENGTH]; DOT11_AUTH_ALGORITHM auth; DOT11_CIPHER_ALGORITHM cipher; ULONG quality; } Near;
typedef struct { BarBlue b; GUID box; } Blue;
typedef struct { uint32_t what, id; size_t len; char key[MAX_KEY]; } Order;

// What the UI thread reads and asks for, under g_mu.
static SRWLOCK g_mu = SRWLOCK_INIT;
static BarNet g_net;
static BarNear g_near[MAX_NETS];
static BarBlue g_blue[MAX_BLUE];
static uint32_t g_near_n, g_blue_n;
static Order g_orders[4];
static uint32_t g_order_n;
static volatile LONG g_want, g_scanned, g_joined; // g_joined: 0 no answer yet, 1 joined, 2 did not
static HANDLE g_wake;
static SRWLOCK g_join_mu = SRWLOCK_INIT;
static wchar_t g_joining[WLAN_MAX_NAME_LENGTH];

static void drop(void *p) { if (p) (void)IUnknown_Release((IUnknown *)p); }
static uint32_t hash(const void *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 16777619u;
    return h ? h : 1;
}

// ---- Radios: Wi-Fi and Bluetooth, on or off. ----

#ifndef NET_FAKE
static R(IRadio) *g_radio[2];                     // Wi-Fi, Bluetooth

static bool finished(void *op) {
    IAsyncInfo *i = NULL;
    if (!op || FAILED(IUnknown_QueryInterface((IUnknown *)op, &k_async, (void **)&i))) return false;
    AsyncStatus st = Started;
    for (ULONGLONG end = GetTickCount64() + ANSWER_MS; SUCCEEDED(i->lpVtbl->get_Status(i, &st)) && st == Started && GetTickCount64() < end;) Sleep(2);
    drop(i);
    return st == Completed;
}
static void find_radios(void) {
    HSTRING_HEADER h;
    HSTRING name = NULL;
    static const wchar_t k_name[] = L"Windows.Devices.Radios.Radio";
    R(IRadioStatics) *all = NULL;
    RadiosOp *op = NULL;
    Radios *list = NULL;
    for (int i = 0; i < 2; i++) { drop(g_radio[i]); g_radio[i] = NULL; }
    if (FAILED(WindowsCreateStringReference(k_name, ARRAYSIZE(k_name) - 1, &h, &name)) || FAILED(RoGetActivationFactory(name, &k_radio_statics, (void **)&all))) return;
    if (SUCCEEDED(all->lpVtbl->GetRadiosAsync(all, &op)) && finished(op) && SUCCEEDED(op->lpVtbl->GetResults(op, &list)) && list) {
        unsigned n = 0;
        (void)list->lpVtbl->get_Size(list, &n);
        for (unsigned i = 0; i < n; i++) {
            R(IRadio) *r = NULL;
            R(RadioKind) kind = RadioKind_Other;
            if (FAILED(list->lpVtbl->GetAt(list, i, &r)) || !r) continue;
            (void)r->lpVtbl->get_Kind(r, &kind);
            int at = kind == RadioKind_WiFi ? 0 : kind == RadioKind_Bluetooth ? 1 : -1;
            if (at >= 0 && !g_radio[at]) g_radio[at] = r; else drop(r);
        }
    }
    drop(list); drop(op); drop(all);
}
// 0: there is none. 1: off. 2: on.
static uint32_t radio_state(int which) {
    R(RadioState) st = RadioState_Unknown;
    if (!g_radio[which] || FAILED(g_radio[which]->lpVtbl->get_State(g_radio[which], &st))) return 0;
    return st == RadioState_On ? 2 : 1;
}
static void radio_set(int which, bool on) {
    HSTRING_HEADER h;
    HSTRING name = NULL;
    static const wchar_t k_name[] = L"Windows.Devices.Radios.Radio";
    R(IRadioStatics) *all = NULL;
    AccessOp *op = NULL;
    if (!g_radio[which]) find_radios();
    if (!g_radio[which]) return;
    if (SUCCEEDED(WindowsCreateStringReference(k_name, ARRAYSIZE(k_name) - 1, &h, &name)) && SUCCEEDED(RoGetActivationFactory(name, &k_radio_statics, (void **)&all)) && SUCCEEDED(all->lpVtbl->RequestAccessAsync(all, &op))) (void)finished(op);
    drop(op); drop(all);
    op = NULL;
    if (SUCCEEDED(g_radio[which]->lpVtbl->SetStateAsync(g_radio[which], on ? RadioState_On : RadioState_Off, &op))) (void)finished(op);
    drop(op);
}

// ---- Headphones and speakers: the only Bluetooth devices Windows lets others connect. ----

// Calls `hit` for every sound device that belongs to the Bluetooth device `box`, until it says stop.
static bool each_sound(const GUID *box, bool (*hit)(IMMDeviceEnumerator *, IMMDevice *, int), int arg) {
    IMMDeviceEnumerator *all = NULL;
    IMMDeviceCollection *list = NULL;
    UINT n = 0;
    bool any = false, stop = false;
    if (FAILED(CoCreateInstance(&k_enumerator, NULL, CLSCTX_ALL, &k_ienumerator, (void **)&all))) return false;
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(all, eAll, DEVICE_STATE_ACTIVE | DEVICE_STATE_UNPLUGGED, &list))) (void)IMMDeviceCollection_GetCount(list, &n);
    for (UINT i = 0; i < n && !stop; i++) {
        IMMDevice *d = NULL;
        IPropertyStore *p = NULL;
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IMMDeviceCollection_Item(list, i, &d)) && SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &p)) && SUCCEEDED(IPropertyStore_GetValue(p, &k_container, &v)) && v.vt == VT_CLSID && IsEqualGUID(v.puuid, box)) {
            any = true;
            stop = !hit || hit(all, d, arg);
        }
        (void)PropVariantClear(&v);
        drop(p); drop(d);
    }
    drop(list); drop(all);
    return any;
}
static bool has_sound(const GUID *box) { return each_sound(box, NULL, 0); }
static bool link_one(IMMDeviceEnumerator *all, IMMDevice *d, int on) {
    IDeviceTopology *t = NULL;
    IConnector *c = NULL;
    IMMDevice *far_end = NULL;
    IKsControl *ks = NULL;
    LPWSTR id = NULL;
    ULONG got = 0;
    if (SUCCEEDED(IMMDevice_Activate(d, &k_topology, CLSCTX_ALL, NULL, (void **)&t)) && SUCCEEDED(t->lpVtbl->GetConnector(t, 0, &c)) && SUCCEEDED(c->lpVtbl->GetDeviceIdConnectedTo(c, &id))
        && SUCCEEDED(IMMDeviceEnumerator_GetDevice(all, id, &far_end)) && SUCCEEDED(IMMDevice_Activate(far_end, &k_ks_control, CLSCTX_ALL, NULL, (void **)&ks))) {
        KSPROPERTY ask = { .Set = k_bt_audio, .Id = on ? 0 : 1, .Flags = KSPROPERTY_TYPE_GET };  // KSPROPERTY_ONESHOT_RECONNECT, _DISCONNECT
        (void)ks->lpVtbl->KsProperty(ks, &ask, sizeof ask, NULL, 0, &got);
    }
    CoTaskMemFree(id);
    drop(ks); drop(far_end); drop(c); drop(t);
    return false;                                 // Music and calls are two.
}
static bool link_sound(const GUID *box, bool on) { return each_sound(box, link_one, on); }
#endif

// ---- Bluetooth: what is paired. ----

static bool prop(DEVINST d, const DEVPROPKEY *key, void *out, ULONG size) {
    DEVPROPTYPE t = 0;
    return CM_Get_DevNode_PropertyW(d, key, &t, out, &size, 0) == CR_SUCCESS;
}
// All present devices below the bus `bus`, as a list of names that ends in an empty one.
static wchar_t *devices(const wchar_t *bus) {
    const ULONG how = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    ULONG n = 0;
    wchar_t *ids = NULL;
    if (CM_Get_Device_ID_List_SizeW(&n, bus, how) != CR_SUCCESS || n < 2) return NULL;
    n += 512;                                     // One more may have come since
    ids = calloc(n, sizeof *ids);
    if (ids && CM_Get_Device_ID_ListW(bus, ids, n, how) != CR_SUCCESS) { free(ids); ids = NULL; }
    return ids;
}
static uint32_t kind_of(uint32_t c) {
    uint32_t major = (c >> 8) & 31, minor = (c >> 2) & 63;
    if (major == 1) return BLUE_PC;
    if (major == 2) return BLUE_PHONE;
    if (major == 4) return minor == 5 || minor == 7 || minor == 10 ? BLUE_SPEAKER : BLUE_HEADPHONES;
    if (major == 5) return (minor & 16) ? BLUE_KEYBOARD : (minor & 32) ? BLUE_MOUSE : BLUE_OTHER;
    return BLUE_OTHER;
}
static int by_blue(const void *a, const void *b) {
    const Blue *x = a, *y = b;
    if (x->b.connected != y->b.connected) return x->b.connected ? -1 : 1;
    int c = _stricmp(x->b.name, y->b.name);
    return c ? c : x->b.id < y->b.id ? -1 : x->b.id > y->b.id;
}
static uint32_t read_blue(Blue out[MAX_BLUE]) {
    static const wchar_t *const k_bus[] = { L"BTHENUM", L"BTHLE" };
    static const GUID keyboard = { 0x4d36e96b, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } }, mouse = { 0x4d36e96f, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };
    uint32_t n = 0;
    memset(out, 0, sizeof(Blue) * MAX_BLUE);
    for (int bus = 0; bus < 2; bus++) {
        wchar_t *ids = devices(k_bus[bus]);
        for (int pass = 0; pass < 2; pass++) for (wchar_t *id = ids; id && *id; id += wcslen(id) + 1) {
            DEVINST d = 0;
            GUID box;
            BYTE on = 0, power = 0;
            if (CM_Locate_DevNodeW(&d, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS || !prop(d, &k_dev_container, &box, sizeof box)) continue;
            uint32_t at = 0;
            while (at < n && !IsEqualGUID(&out[at].box, &box)) at++;
            if (pass == 0) {
                // The device itself; its services are listed beside it.
                wchar_t name[96] = L"", *slash = wcschr(id, L'\\');
                uint32_t c = 0;
                if (!slash || _wcsnicmp(slash, L"\\DEV_", 5) != 0 || !prop(d, &k_dev_name, name, sizeof name - 2) || !name[0]) continue;
                if (at == n) {
                    if (n == MAX_BLUE) continue;
                    n++;
                    out[at].box = box;
                    out[at].b.id = hash(&box, sizeof box);
                    out[at].b.battery = 101;
                    if (WideCharToMultiByte(CP_UTF8, 0, name, -1, out[at].b.name, sizeof out[at].b.name, NULL, NULL) == 0) out[at].b.name[sizeof out[at].b.name - 1] = 0;
                }
                if (prop(d, &k_dev_connected, &on, 1) && on) out[at].b.connected = 1;
                if (!out[at].b.kind && prop(d, &k_dev_kind, &c, sizeof c)) out[at].b.kind = kind_of(c);
            }
            if (at < n && prop(d, &k_dev_battery, &power, 1) && power <= 100) out[at].b.battery = power;
        }
        free(ids);
    }
    // A low energy device doesn't say what it is; what Windows made of it does.
    bool unknown = false;
    for (uint32_t i = 0; i < n; i++) unknown |= !out[i].b.kind;
    wchar_t *ids = unknown ? devices(L"HID") : NULL;
    for (wchar_t *id = ids; id && *id; id += wcslen(id) + 1) {
        DEVINST d = 0;
        GUID box, what;
        if (CM_Locate_DevNodeW(&d, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS || !prop(d, &k_dev_container, &box, sizeof box) || !prop(d, &k_dev_class, &what, sizeof what)) continue;
        for (uint32_t i = 0; i < n; i++) if (!out[i].b.kind && IsEqualGUID(&out[i].box, &box)) out[i].b.kind = IsEqualGUID(&what, &keyboard) ? BLUE_KEYBOARD : IsEqualGUID(&what, &mouse) ? BLUE_MOUSE : 0;
    }
    free(ids);
    for (uint32_t i = 0; i < n; i++) {
        // An old level says nothing about now.
        if (!out[i].b.connected) out[i].b.battery = 101;
        out[i].b.sound = has_sound(&out[i].box);
    }
    qsort(out, n, sizeof *out, by_blue);
    return n;
}

// ---- Wi-Fi ----

typedef struct { HANDLE h; GUID card; } Wlan;

static void WINAPI told(PWLAN_NOTIFICATION_DATA d, PVOID arg) {
    (void)arg;
    if (!d || d->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM) return;
    if (d->NotificationCode == wlan_notification_acm_scan_complete || d->NotificationCode == wlan_notification_acm_scan_fail) (void)InterlockedExchange(&g_scanned, 1);
    else if (d->NotificationCode == wlan_notification_acm_connection_complete && d->pData && d->dwDataSize >= offsetof(WLAN_CONNECTION_NOTIFICATION_DATA, strProfileXml)) {
        const WLAN_CONNECTION_NOTIFICATION_DATA *c = d->pData;
        AcquireSRWLockShared(&g_join_mu);
        // Windows may be joining another one of its own accord.
        if (g_joining[0] && wcscmp(c->strProfileName, g_joining) == 0) (void)InterlockedExchange(&g_joined, c->wlanReasonCode == WLAN_REASON_CODE_SUCCESS ? 1 : 2);
        ReleaseSRWLockShared(&g_join_mu);
    } else if (d->NotificationCode != wlan_notification_acm_disconnected) return;
    (void)SetEvent(g_wake);
}
static void wlan_close(Wlan *w) {
    if (w->h) (void)WlanCloseHandle(w->h, NULL);
    w->h = NULL;
}
static bool wlan_open(Wlan *w) {
    DWORD v = 0;
    PWLAN_INTERFACE_INFO_LIST l = NULL;
    if (w->h) return true;
    if (WlanOpenHandle(2, NULL, &v, &w->h) != ERROR_SUCCESS) { w->h = NULL; return false; }
    int best = -1;
    if (WlanEnumInterfaces(w->h, NULL, &l) == ERROR_SUCCESS && l) {
        for (DWORD i = 0; i < l->dwNumberOfItems; i++) {
            WLAN_INTERFACE_STATE st = l->InterfaceInfo[i].isState;
            int rank = st == wlan_interface_state_connected ? 2 : st != wlan_interface_state_not_ready ? 1 : 0;
            if (rank > best) { best = rank; w->card = l->InterfaceInfo[i].InterfaceGuid; }
        }
        WlanFreeMemory(l);
    }
    if (best < 0) { wlan_close(w); return false; }
    (void)WlanRegisterNotification(w->h, WLAN_NOTIFICATION_SOURCE_ACM, TRUE, told, NULL, NULL, NULL);
    return true;
}
static int by_near(const void *a, const void *b) {
    const Near *x = a, *y = b;
    if (x->b.connected != y->b.connected) return x->b.connected ? -1 : 1;
    if (x->b.known != y->b.known) return x->b.known ? -1 : 1;
    // By bars, not by the exact strength: rows must not dance under the pointer.
    if (x->b.bars != y->b.bars) return x->b.bars > y->b.bars ? -1 : 1;
    int c = _stricmp(x->b.name, y->b.name);
    return c ? c : x->b.id < y->b.id ? -1 : x->b.id > y->b.id;
}
static uint32_t lock_of(BOOL secured, DOT11_AUTH_ALGORITHM a) {
    if (!secured) return LOCK_NONE;
    return a == DOT11_AUTH_ALGO_RSNA_PSK || a == DOT11_AUTH_ALGO_WPA_PSK || a == DOT11_AUTH_ALGO_WPA3_SAE ? LOCK_PASSWORD : LOCK_OTHER;
}
// Fills `out` and says how many there are; -1 when Windows keeps the list to itself, because location is switched off.
static int read_near(Wlan *w, Near out[MAX_NETS]) {
    PWLAN_AVAILABLE_NETWORK_LIST l = NULL;
    DWORD r = WlanGetAvailableNetworkList(w->h, &w->card, 0, NULL, &l);
    int n = 0;
    memset(out, 0, sizeof(Near) * MAX_NETS);
    if (r != ERROR_SUCCESS || !l) return r == ERROR_ACCESS_DENIED ? -1 : 0;
    for (DWORD i = 0; i < l->dwNumberOfItems; i++) {
        const WLAN_AVAILABLE_NETWORK *f = &l->Network[i];
        ULONG len = f->dot11Ssid.uSSIDLength;
        if (len == 0 || len > DOT11_SSID_MAX_LENGTH || f->dot11Ssid.ucSSID[0] == 0) continue;     // Hidden
        int at = 0;
        while (at < n && (out[at].len != len || memcmp(out[at].ssid, f->dot11Ssid.ucSSID, len) != 0)) at++;
        if (at == n && n == MAX_NETS) continue;
        Near *o = &out[at];
        uint32_t lock = lock_of(f->bSecurityEnabled, f->dot11DefaultAuthAlgorithm);
        bool better = at == n || (!o->b.lock && lock) || (lock && f->wlanSignalQuality > o->quality);
        if (at == n) {
            n++;
            memcpy(o->ssid, f->dot11Ssid.ucSSID, len);
            o->len = len;
            o->b.id = hash(o->ssid, len);
            memcpy(o->b.name, o->ssid, len);      // The Blood side mends what isn't UTF-8.
        }
        // Two networks can have one name. Better to ask for a password in vain than to join the wrong one.
        if (better) { o->auth = f->dot11DefaultAuthAlgorithm; o->cipher = f->dot11DefaultCipherAlgorithm; o->b.lock = lock; }
        if (f->wlanSignalQuality > o->quality) o->quality = f->wlanSignalQuality;
        if (f->dwFlags & WLAN_AVAILABLE_NETWORK_HAS_PROFILE) o->b.known = 1;
        if (f->dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED) o->b.connected = 1;
        if (f->strProfileName[0] && (!o->profile[0] || (f->dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED))) (void)wcscpy_s(o->profile, ARRAYSIZE(o->profile), f->strProfileName);
        o->b.bars = o->quality >= 75 ? 4 : o->quality >= 50 ? 3 : o->quality >= 25 ? 2 : 1;
    }
    WlanFreeMemory(l);
    qsort(out, (size_t)n, sizeof *out, by_near);
    return n;
}
// The saved ones, which Windows tells of in any case. Nobody knows whether they are near.
static int read_saved(Wlan *w, Near out[MAX_NETS]) {
    PWLAN_PROFILE_INFO_LIST l = NULL;
    int n = 0;
    memset(out, 0, sizeof(Near) * MAX_NETS);
    if (WlanGetProfileList(w->h, &w->card, NULL, &l) != ERROR_SUCCESS || !l) return 0;
    for (DWORD i = 0; i < l->dwNumberOfItems && n < MAX_NETS; i++) {
        Near *o = &out[n];
        (void)wcscpy_s(o->profile, ARRAYSIZE(o->profile), l->ProfileInfo[i].strProfileName);
        char name[WLAN_MAX_NAME_LENGTH * 3] = "";
        (void)WideCharToMultiByte(CP_UTF8, 0, o->profile, -1, name, sizeof name, NULL, NULL);
        if (!name[0]) continue;
        memcpy(o->b.name, name, sizeof o->b.name - 1);
        o->b.id = hash(name, strlen(name));
        o->b.known = 1;
        o->b.lock = LOCK_PASSWORD;
        n++;
    }
    WlanFreeMemory(l);
    return n;
}
static bool wlan_up(Wlan *w) {
    PWLAN_INTERFACE_INFO_LIST l = NULL;
    bool up = false;
    if (WlanEnumInterfaces(w->h, NULL, &l) != ERROR_SUCCESS || !l) return false;
    for (DWORD i = 0; i < l->dwNumberOfItems; i++) if (IsEqualGUID(&l->InterfaceInfo[i].InterfaceGuid, &w->card)) up = l->InterfaceInfo[i].isState == wlan_interface_state_connected;
    WlanFreeMemory(l);
    return up;
}
static void xml_text(wchar_t *out, size_t cap, const wchar_t *s) {
    size_t n = wcslen(out);
    for (; *s; s++) {
        const wchar_t *as = *s == L'&' ? L"&amp;" : *s == L'<' ? L"&lt;" : *s == L'>' ? L"&gt;" : *s == L'"' ? L"&quot;" : NULL;
        size_t more = as ? wcslen(as) : 1;
        if (n + more >= cap) break;
        if (as) (void)wcscpy_s(out + n, cap - n, as); else if (*s >= 32) { out[n] = *s; out[n + 1] = 0; } else more = 0;
        n += more;
    }
}
enum { XML = 4096 };
// The text Windows keeps for a network. False for one that needs more than a password.
static bool profile_for(const Near *o, const wchar_t *name, const wchar_t *key, wchar_t out[XML]) {
    const wchar_t *enc = o->cipher == DOT11_CIPHER_ALGO_TKIP ? L"TKIP" : L"AES", *auth = o->auth == DOT11_AUTH_ALGO_WPA3_SAE ? L"WPA3SAE" : o->auth == DOT11_AUTH_ALGO_WPA_PSK ? L"WPAPSK" : L"WPA2PSK";
    wchar_t hex[DOT11_SSID_MAX_LENGTH * 2 + 1] = L"";
    size_t len = wcslen(key);
    if (o->b.lock == LOCK_OTHER || (o->b.lock == LOCK_PASSWORD) != (len > 0)) return false;
    if (o->b.lock == LOCK_NONE) { auth = L"open"; enc = L"none"; }
    else if (o->auth == DOT11_AUTH_ALGO_WPA3_SAE) enc = L"AES";
    for (ULONG i = 0; i < o->len; i++) (void)swprintf_s(hex + i * 2, 3, L"%02X", o->ssid[i]);
    (void)wcscpy_s(out, XML, L"<?xml version=\"1.0\"?><WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\"><name>");
    xml_text(out, XML, name);
    (void)wcscat_s(out, XML, L"</name><SSIDConfig><SSID><hex>");
    (void)wcscat_s(out, XML, hex);
    // Anybody can put up an open network with the same name, so those are never joined unasked.
    (void)wcscat_s(out, XML, o->b.lock ? L"</hex></SSID></SSIDConfig><connectionType>ESS</connectionType><connectionMode>auto</connectionMode><MSM><security><authEncryption><authentication>" : L"</hex></SSID></SSIDConfig><connectionType>ESS</connectionType><connectionMode>manual</connectionMode><MSM><security><authEncryption><authentication>");
    (void)wcscat_s(out, XML, auth);
    (void)wcscat_s(out, XML, L"</authentication><encryption>");
    (void)wcscat_s(out, XML, enc);
    (void)wcscat_s(out, XML, L"</encryption><useOneX>false</useOneX></authEncryption>");
    if (o->b.lock) {
        // 64 hexadecimal digits are the key itself.
        bool raw = len == 64 && wcsspn(key, L"0123456789abcdefABCDEF") == 64 && o->auth != DOT11_AUTH_ALGO_WPA3_SAE;
        (void)wcscat_s(out, XML, raw ? L"<sharedKey><keyType>networkKey</keyType><protected>false</protected><keyMaterial>" : L"<sharedKey><keyType>passPhrase</keyType><protected>false</protected><keyMaterial>");
        xml_text(out, XML, key);
        (void)wcscat_s(out, XML, L"</keyMaterial></sharedKey>");
    }
    (void)wcscat_s(out, XML, L"</security></MSM></WLANProfile>");
    return true;
}
// Starts joining. `forget`: the network was new, so what was saved for it goes again if this fails.
static bool join(Wlan *w, const Near *o, const char *key, size_t len, bool *forget) {
    wchar_t name[WLAN_MAX_NAME_LENGTH] = L"", pass[MAX_KEY + 1] = L"", *xml = NULL;
    DWORD why = 0;
    bool ok = true, save = len > 0 || !o->b.known;
    *forget = false;
    if (o->profile[0]) (void)wcscpy_s(name, ARRAYSIZE(name), o->profile);
    else (void)MultiByteToWideChar(CP_UTF8, 0, o->b.name, -1, name, ARRAYSIZE(name));
    if (save) {
        if (len) (void)MultiByteToWideChar(CP_UTF8, 0, key, (int)len, pass, MAX_KEY);
        xml = calloc(XML, sizeof *xml);
        ok = xml && profile_for(o, name, pass, xml) && WlanSetProfile(w->h, &w->card, 0, xml, NULL, TRUE, NULL, &why) == ERROR_SUCCESS;
        *forget = ok && !o->b.known;
        SecureZeroMemory(pass, sizeof pass);
        if (xml) SecureZeroMemory(xml, XML * sizeof *xml);
        free(xml);
    }
    if (!ok) return false;
    AcquireSRWLockExclusive(&g_join_mu);
    (void)wcscpy_s(g_joining, ARRAYSIZE(g_joining), name);
    (void)InterlockedExchange(&g_joined, 0);
    ReleaseSRWLockExclusive(&g_join_mu);
    WLAN_CONNECTION_PARAMETERS c = { .wlanConnectionMode = wlan_connection_mode_profile, .strProfile = name, .dot11BssType = dot11_BSS_type_any };
    return WlanConnect(w->h, &w->card, &c, NULL) == ERROR_SUCCESS;
}

// ---- The thread ----

typedef struct { uint32_t id, state; bool to; ULONGLONG until; } Task;  // Being joined or connected, or what failed last

static DWORD WINAPI run(void *arg) {
    (void)arg;
    (void)RoInitialize(RO_INIT_MULTITHREADED);
    static Near near_[MAX_NETS];
    static Blue blue[MAX_BLUE];
    Wlan w = { 0 };
    BarNet net = { 0 };
    int near_n = 0;
    uint32_t blue_n = 0;
    Task join_ = { 0 }, link_ = { 0 };
    bool forget = false;
    uint32_t here = 0;                            // The network we are on, as far as we know, when Windows hides the list
    LONG was = WANT_NOTHING;
    ULONGLONG scanned = 0, soon = 0, looked = 0;
    for (;;) {
        Order o = { .what = UINT32_MAX };
        LONG want = g_want;
        ULONGLONG now = GetTickCount64();
        AcquireSRWLockExclusive(&g_mu);
        if (g_order_n) {
            o = g_orders[0];
            g_order_n--;
            memmove(g_orders, g_orders + 1, g_order_n * sizeof *g_orders);
            SecureZeroMemory(&g_orders[g_order_n], sizeof *g_orders);
        }
        ReleaseSRWLockExclusive(&g_mu);
        if (want != was && was == WANT_NOTHING) find_radios();
        if (want != was) { looked = 0; if (want == WANT_WIFI) scanned = 0; }
        if (want != was && want == WANT_NOTHING) { if (join_.state == FAILED) join_.state = STILL; if (link_.state == FAILED) link_.state = STILL; }
        was = want;

        const Near *n = NULL;
        for (int i = 0; i < near_n; i++) if (near_[i].b.id == o.id) n = &near_[i];
        if (o.what <= DO_BLUE_ON) { radio_set(o.what >= DO_BLUE_OFF, o.what & 1); soon = now + 4000; scanned = 0; }
        else if (o.what == DO_JOIN && n) {
            bool ok = wlan_open(&w) && join(&w, n, o.key, o.len, &forget);
            join_ = (Task){ o.id, ok ? BUSY : FAILED, true, now + JOIN_MS };
            if (!ok && forget) (void)WlanDeleteProfile(w.h, &w.card, g_joining, NULL);
        } else if (o.what == DO_LEAVE && wlan_open(&w)) { (void)WlanDisconnect(w.h, &w.card, NULL); soon = now + 3000; join_.state = STILL; }
        else if (o.what == DO_LINK || o.what == DO_UNLINK) for (uint32_t i = 0; i < blue_n; i++) if (blue[i].b.id == o.id) {
            bool on = o.what == DO_LINK, ok = link_sound(&blue[i].box, on);
            link_ = (Task){ o.id, ok ? BUSY : FAILED, on, GetTickCount64() + LINK_MS };
        }
        SecureZeroMemory(o.key, sizeof o.key);

        LONG answer = InterlockedExchange(&g_joined, 0);
        now = GetTickCount64();
        net.wifi = want || join_.state == BUSY ? radio_state(0) : net.wifi;
        net.blue = want ? radio_state(1) : net.blue;
        bool wifi = net.wifi == 2 && (want == WANT_WIFI || join_.state == BUSY);
        if (wifi && wlan_open(&w)) {
            if (now - scanned >= SCAN_MS || scanned == 0) {
                (void)InterlockedExchange(&g_scanned, 0);
                net.scanning = WlanScan(w.h, &w.card, NULL, NULL, NULL) == ERROR_SUCCESS;
                scanned = now;
            }
            // Windows is done within four seconds, whether it says so or not.
            if (InterlockedExchange(&g_scanned, 0) || now - scanned > 4000) net.scanning = 0;
            near_n = read_near(&w, near_);
            net.blocked = near_n < 0;
            if (near_n < 0) {
                near_n = read_saved(&w, near_);
                net.scanning = 0;
                // It doesn't say which one it is on either; the one that was joined from here is known.
                bool up = wlan_up(&w);
                if (!up) here = 0;
                if (join_.state == BUSY && up && now + JOIN_MS >= join_.until + 1500) answer = answer ? answer : 1;
                if (join_.state == BUSY && answer == 1) here = join_.id;
                for (int i = 0; i < near_n; i++) near_[i].b.connected = here && near_[i].b.id == here;
                net.up = up;
            } else net.up = 0;
        } else if (net.wifi != 2) { near_n = 0; net.scanning = net.blocked = 0; }
        if (join_.state == BUSY) {
            for (int i = 0; i < near_n; i++) if (near_[i].b.id == join_.id && near_[i].b.connected) answer = 1;
            if (answer == 1) join_.state = STILL;
            else if (answer == 2 || now >= join_.until || net.wifi != 2) {
                // A wrong password must not stay, or nobody would be asked for the right one.
                if (forget && w.h) { (void)WlanDeleteProfile(w.h, &w.card, g_joining, NULL); for (int i = 0; i < near_n; i++) if (near_[i].b.id == join_.id) { near_[i].b.known = 0; near_[i].profile[0] = 0; } }
                join_.state = FAILED;
            }
            if (join_.state != BUSY) { forget = false; AcquireSRWLockExclusive(&g_join_mu); g_joining[0] = 0; ReleaseSRWLockExclusive(&g_join_mu); }
        }
        if (want && net.blue == 2) {
            if (now - looked >= (link_.state == BUSY || now < soon ? SOON_MS : LOOK_MS) - 50u || looked == 0) { blue_n = read_blue(blue); looked = now; }
        } else if (want) blue_n = 0;
        if (link_.state == BUSY) {
            for (uint32_t i = 0; i < blue_n; i++) if (blue[i].b.id == link_.id && (blue[i].b.connected != 0) == link_.to) link_.state = STILL;
            if (link_.state == BUSY && now >= link_.until) link_.state = FAILED;
        }
        for (int i = 0; i < near_n; i++) near_[i].b.state = near_[i].b.id == join_.id ? join_.state : STILL;
        for (uint32_t i = 0; i < blue_n; i++) blue[i].b.state = blue[i].b.id == link_.id ? link_.state : STILL;

        bool changed = false;
        AcquireSRWLockExclusive(&g_mu);
        if (!g_order_n) {                         // Else this is already old.
            uint32_t rev = g_net.rev;
            net.rev = rev;
            changed = memcmp(&g_net, &net, sizeof net) != 0 || g_near_n != (uint32_t)near_n || g_blue_n != blue_n;
            for (int i = 0; i < near_n; i++) { changed |= memcmp(&g_near[i], &near_[i].b, sizeof *g_near) != 0; g_near[i] = near_[i].b; }
            for (uint32_t i = 0; i < blue_n; i++) { changed |= memcmp(&g_blue[i], &blue[i].b, sizeof *g_blue) != 0; g_blue[i] = blue[i].b; }
            g_near_n = (uint32_t)near_n;
            g_blue_n = blue_n;
            net.rev = rev + changed;
            g_net = net;
        }
        bool more = g_order_n > 0;
        ReleaseSRWLockExclusive(&g_mu);
        if (changed) bar_changed();
        if (more) continue;
        if (!want && join_.state != BUSY) wlan_close(&w);
        DWORD wait = join_.state == BUSY || link_.state == BUSY || now < soon || net.scanning ? SOON_MS : want ? LOOK_MS : INFINITE;
        (void)WaitForSingleObject(g_wake, wait);
    }
}

// ---- For the Blood side ----

void bar_net_want(uint32_t what) {
    if (InterlockedExchange(&g_want, (LONG)what) == (LONG)what) return;
    if (!g_wake) {
        g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE h = g_wake ? CreateThread(NULL, 256 * 1024, run, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
        if (h) (void)CloseHandle(h);
    }
    (void)SetEvent(g_wake);
}
uint32_t bar_net_rev(void) {
    AcquireSRWLockShared(&g_mu);
    uint32_t r = g_net.rev;
    ReleaseSRWLockShared(&g_mu);
    return r;
}
void bar_net_read(BarNet *out) {
    AcquireSRWLockShared(&g_mu);
    *out = g_net;
    ReleaseSRWLockShared(&g_mu);
}
uint32_t bar_near_at(size_t i, BarNear *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_near_n;
    if (ok) *out = g_near[i];
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
uint32_t bar_blue_at(size_t i, BarBlue *out) {
    AcquireSRWLockShared(&g_mu);
    bool ok = i < g_blue_n;
    if (ok) *out = g_blue[i];
    ReleaseSRWLockShared(&g_mu);
    return ok;
}
// `id` is a network or a device, `key` a password; see DO_.
void bar_net_do(uint32_t what, uint32_t id, const uint8_t *key, size_t len) {
    AcquireSRWLockExclusive(&g_mu);
    if (g_order_n < ARRAYSIZE(g_orders) && len < MAX_KEY) {
        Order *o = &g_orders[g_order_n++];
        *o = (Order){ .what = what, .id = id, .len = len };
        if (len) memcpy(o->key, key, len);
        // Shown at once; the thread corrects it if Windows says no.
        if (what <= DO_WIFI_ON) g_net.wifi = 1 + (what & 1); else if (what <= DO_BLUE_ON) g_net.blue = 1 + (what & 1);
        else for (uint32_t i = 0; i < MAX_NETS; i++) {
            if (what == DO_JOIN && i < g_near_n) g_near[i].state = g_near[i].id == id ? BUSY : STILL;
            if (what >= DO_LINK && i < g_blue_n) g_blue[i].state = g_blue[i].id == id ? BUSY : STILL;
        }
        g_net.rev++;
    }
    ReleaseSRWLockExclusive(&g_mu);
    (void)SetEvent(g_wake);
}
