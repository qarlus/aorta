// Which part of an app hears about its notifications, and telling it that one was pressed or answered. An app names that part, a COM class,
// in one of three places Microsoft's documentation for notifications gives: the registry, the manifest of its package, or its shortcut in
// the Start menu. https://learn.microsoft.com/windows/apps/develop/notifications
#include "bar_win.h"
#include <appmodel.h>
#include <knownfolders.h>
#include <notificationactivationcallback.h>
#include <propkey.h>
#include <shlobj.h>
#include <shlwapi.h>

typedef struct Ear { struct Ear *next; GUID class; wchar_t app[]; } Ear;
typedef struct Dir { struct Dir *next; int depth; wchar_t path[]; } Dir;
enum { DEEPEST = 5, FRESH_MS = 600000 };

static bool parse(const wchar_t *t, size_t n, GUID *out) { // With or without its braces
    static const GUID none;
    wchar_t s[39] = L"{";
    while (n && (*t == L'{' || *t == L' ')) { t++; n--; }
    if (n < 36) return false;
    memcpy(s + 1, t, 36 * sizeof *t);
    s[37] = L'}';
    return SUCCEEDED(CLSIDFromString(s, out)) && !IsEqualGUID(out, &none);
}

// ---- The registry ----

static bool from_registry(const wchar_t *app, GUID *out) {
    static const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    wchar_t key[300] = L"Software\\Classes\\AppUserModelId\\", value[48];
    if (wcslen(app) > 200 || wcscat_s(key, 300, app) != 0) return false;
    for (size_t i = 0; i < ARRAYSIZE(roots); i++) {
        DWORD size = sizeof value;
        if (RegGetValueW(roots[i], key, L"CustomActivator", RRF_RT_REG_SZ, NULL, value, &size) == ERROR_SUCCESS && parse(value, wcslen(value), out)) return true;
    }
    return false;
}

// ---- The package ----

// `app` is the family of the package, an exclamation mark, and which of its apps.
static bool from_package(const wchar_t *app, GUID *out) {
    static const char want[] = "ToastActivatorCLSID";
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1], full[PACKAGE_FULL_NAME_MAX_LENGTH + 1], at[MAX_PATH + 20], *names[1];
    size_t cut = wcscspn(app, L"!");
    UINT32 n = 1, room = ARRAYSIZE(full), size = MAX_PATH;
    DWORD len;
    if (cut >= ARRAYSIZE(family)) return false;
    wmemcpy(family, app, cut);
    family[cut] = 0;
    if (GetPackagesByPackageFamily(family, &n, names, &room, full) != ERROR_SUCCESS || n == 0 || GetPackagePathByFullName(names[0], &size, at) != ERROR_SUCCESS) return false;
    (void)wcscat_s(at, ARRAYSIZE(at), L"\\AppxManifest.xml");
    char *xml = bar_whole(at, 2 * 1024 * 1024, &len), *p = xml ? strstr(xml, want) : NULL;
    bool ok = false;
    // A package with several says nowhere which of its apps each is for.
    if (p && !strstr(p + 1, want)) {
        wchar_t id[40];
        size_t k = 0;
        p = strpbrk(p, "\"'");
        if (p) for (p++; k < 39 && *p && *p != '"' && *p != '\''; p++) id[k++] = (wchar_t)*p;
        ok = p && parse(id, k, out);
    }
    free(xml);
    return ok;
}

// ---- The shortcuts ----

// Reading every shortcut of the Start menu takes up to a second, so what they say is kept. An app that isn't among them may just have been
// installed: then they are read again, but not too often.
static Ear *g_ears;
static ULONGLONG g_read;

static void shortcut(const wchar_t *path) {
    IPropertyStore *store = NULL;
    PROPVARIANT class = { 0 }, app = { 0 };
    if (FAILED(SHGetPropertyStoreFromParsingName(path, NULL, GPS_DEFAULT, &IID_IPropertyStore, (void **)&store))) return;
    (void)IPropertyStore_GetValue(store, &PKEY_AppUserModel_ToastActivatorCLSID, &class);
    (void)IPropertyStore_GetValue(store, &PKEY_AppUserModel_ID, &app);
    if (class.vt == VT_CLSID && app.vt == VT_LPWSTR) {
        size_t n = (wcslen(app.pwszVal) + 1) * sizeof(wchar_t);
        Ear *e = malloc(sizeof *e + n);
        if (e) { e->class = *class.puuid; memcpy(e->app, app.pwszVal, n); e->next = g_ears; g_ears = e; }
    }
    (void)PropVariantClear(&class);
    (void)PropVariantClear(&app);
    bar_drop(store);
}
static Dir *dir_of(const wchar_t *in, const wchar_t *name, int depth, Dir *next) {
    size_t n = wcslen(in) + wcslen(name) + 2;
    Dir *d = malloc(sizeof *d + n * sizeof(wchar_t));
    if (!d) return next;
    (void)wcscpy_s(d->path, n, in);
    if (name[0]) { (void)wcscat_s(d->path, n, L"\\"); (void)wcscat_s(d->path, n, name); }
    d->depth = depth;
    d->next = next;
    return d;
}
static void read_menus(void) {
    static const GUID *const menus[] = { &FOLDERID_CommonPrograms, &FOLDERID_Programs }; // The user's own come last, and so are found first.
    while (g_ears) { Ear *e = g_ears; g_ears = e->next; free(e); }
    for (size_t i = 0; i < ARRAYSIZE(menus); i++) {
        wchar_t *root = NULL;
        Dir *todo = SUCCEEDED(SHGetKnownFolderPath(menus[i], 0, NULL, &root)) ? dir_of(root, L"", 0, NULL) : NULL;
        CoTaskMemFree(root);
        while (todo) {
            Dir *d = todo, *all = dir_of(d->path, L"*", 0, NULL);
            WIN32_FIND_DATAW f;
            todo = d->next;
            HANDLE h = all ? FindFirstFileW(all->path, &f) : INVALID_HANDLE_VALUE;
            free(all);
            for (BOOL more = h != INVALID_HANDLE_VALUE; more; more = FindNextFileW(h, &f)) {
                if (f.cFileName[0] == L'.') continue;
                if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (d->depth < DEEPEST) todo = dir_of(d->path, f.cFileName, d->depth + 1, todo); continue; }
                if (!PathMatchSpecW(f.cFileName, L"*.lnk")) continue;
                Dir *one = dir_of(d->path, f.cFileName, 0, NULL);
                if (one) shortcut(one->path);
                free(one);
            }
            if (h != INVALID_HANDLE_VALUE) (void)FindClose(h);
            free(d);
        }
    }
    g_read = GetTickCount64();
}
static bool from_shortcut(const wchar_t *app, GUID *out) {
    for (int again = 0; again < 2; again++) {
        for (const Ear *e = g_ears; e; e = e->next) if (_wcsicmp(e->app, app) == 0) { *out = e->class; return true; }
        if (again || (g_read && GetTickCount64() - g_read < FRESH_MS)) return false;
        read_menus();
    }
    return false;
}

// From one thread only, with COM.
bool bar_ear(const wchar_t *app, GUID *out) {
    if (!app[0] || wcspbrk(app, L"\\/:")) return false; // A path: nobody has given it an id.
    return from_registry(app, out) || (wcschr(app, L'!') ? from_package(app, out) : from_shortcut(app, out));
}
// Tells it what was pressed, and with a `field` what was typed there. Windows starts the app if it has to. Waits for it, so not on the bar's threads.
bool bar_ear_tell(const GUID *class, const wchar_t *app, const wchar_t *args, const wchar_t *field, const wchar_t *text) {
    INotificationActivationCallback *ear = NULL;
    NOTIFICATION_USER_INPUT_DATA typed = { .Key = field, .Value = text };
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED), did = CoCreateInstance(class, NULL, CLSCTX_LOCAL_SERVER, &IID_INotificationActivationCallback, (void **)&ear);
    if (SUCCEEDED(did)) {
        (void)CoAllowSetForegroundWindow((IUnknown *)ear, NULL); // Or its window would stay behind the others.
        did = ear->lpVtbl->Activate(ear, app, args, field ? &typed : NULL, field ? 1 : 0);
        bar_drop(ear);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return SUCCEEDED(did);
}
