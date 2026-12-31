// The right-click menu of the desktop and of File Explorer, in the look of the bar. Nothing of ours runs inside Explorer: a
// program of its own, `Aorta.exe --menus`, sees the click first, asks Explorer what is under the pointer, and has Windows
// put the menu together as for any other program. What programs bring to such a menu can crash, and then takes only this one
// with it: Windows' own menu is back at once. So it is with Shift held, and whenever something here doesn't work out.
#include "bar_win.h"
#include <shlobj.h>
#include <shlguid.h>
#include <shlwapi.h>
#include <exdisp.h>
#include <servprov.h>
#include <shobjidl.h>
#include <uiautomationclient.h>
#include <stdio.h>
#include <dwmapi.h>

#define OURS ((ULONG_PTR)0x414f5254)
typedef struct Hue { volatile LONG light, accent, base; } Hue;

static const GUID k_ui = { 0x3981e225, 0xf559, 0x11d3, { 0x8e, 0x3a, 0, 0xc0, 0x4f, 0x68, 0x37, 0xd5 } }, k_folder = { 0x3981e224, 0xf559, 0x11d3, { 0x8e, 0x3a, 0, 0xc0, 0x4f, 0x68, 0x37, 0xd5 } };
static const GUID k_top = { 0x4c96be40, 0x915c, 0x11cf, { 0x99, 0xd3, 0, 0xaa, 0, 0x4a, 0xe8, 0x37 } }, k_new = { 0xdcb07fdc, 0x3bb5, 0x451c, { 0x90, 0xbe, 0x96, 0x66, 0x44, 0xfe, 0xd7, 0xb0 } };
static const GUID k_auto = { 0xe22ad333, 0xb25f, 0x460c, { 0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9 } }, k_auto2 = { 0x34723aff, 0x0c9d, 0x49d0, { 0x98, 0x96, 0x7a, 0xb5, 0x2d, 0xf8, 0xcd, 0x8a } };
static const GUID k_choice = { 0xa8efa66a, 0x0fda, 0x421a, { 0x91, 0x94, 0x38, 0x02, 0x1f, 0x35, 0x78, 0xea } };
static const PROPERTYKEY k_by[] = { // What a folder can be sorted by: name, date, type and size
    { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 10 }, { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 14 },
    { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 4 }, { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 12 },
};
static const struct { const wchar_t *name; UINT mode; int size; } k_views[] = {
    { L"E&xtra large icons", FVM_ICON, 256 }, { L"La&rge icons", FVM_ICON, 96 }, { L"&Medium icons", FVM_ICON, 48 }, { L"Smal&l icons", FVM_SMALLICON, 16 }, { L"&List", FVM_LIST, 16 }, { L"&Details", FVM_DETAILS, 16 }, { L"Tile&s", FVM_TILE, 48 },
};
enum { M_CLICK = WM_APP + 1, M_LOOK, M_LEFT, T_LEFT = 1 };

static HWND g_me;                                 // Of the helper: a window nobody sees
static Hue *g_hue;
static volatile LONG g_busy;                      // Menus and what was started from them
static volatile LONG g_shown;                     // How many menus there have been

// ---- What was clicked ----

typedef struct Place { HWND root, view; bool desk; IShellBrowser *browser; IShellView *shell; IFolderView2 *folder; } Place;

static bool is_view(HWND h, Place *p) {           // Whether `h` is where Explorer shows files, not its toolbar or the tree at the side
    wchar_t name[40];
    HWND up = h;
    for (int i = 0; up && i < 4; i++, up = GetAncestor(up, GA_PARENT)) if (GetClassNameW(up, name, ARRAYSIZE(name)) && wcscmp(name, L"SHELLDLL_DefView") == 0) break;
    if (!up || wcscmp(name, L"SHELLDLL_DefView") != 0) return false;
    p->view = up;
    p->root = GetAncestor(up, GA_ROOT);
    if (!GetClassNameW(p->root, name, ARRAYSIZE(name))) return false;
    p->desk = wcscmp(name, L"Progman") == 0 || wcscmp(name, L"WorkerW") == 0;
    return p->desk || wcscmp(name, L"CabinetWClass") == 0;
}
static bool browser_of(IDispatch *d, Place *p) {
    IServiceProvider *sp = NULL;
    HWND view = NULL;
    bool ok = SUCCEEDED(IDispatch_QueryInterface(d, &IID_IServiceProvider, (void **)&sp)) && SUCCEEDED(IServiceProvider_QueryService(sp, &k_top, &IID_IShellBrowser, (void **)&p->browser))
        && SUCCEEDED(IShellBrowser_QueryActiveShellView(p->browser, &p->shell)) && SUCCEEDED(IShellView_GetWindow(p->shell, &view)) && view == p->view
        && SUCCEEDED(IShellView_QueryInterface(p->shell, &IID_IFolderView2, (void **)&p->folder));
    bar_drop(sp);
    if (!ok) { bar_drop(p->shell); bar_drop(p->browser); p->shell = NULL; p->browser = NULL; }
    return ok;
}
// A test has a window of its own, which Windows doesn't list. It hands it over in a file.
static IDispatch *test_window(void) {
    wchar_t path[MAX_PATH + 40];
    IStream *f = NULL;
    IDispatch *d = NULL;
    if (bar_testing() && bar_data_path(L"window.bin", path, false) && SUCCEEDED(SHCreateStreamOnFileW(path, STGM_READ, &f))) (void)CoUnmarshalInterface(f, &IID_IDispatch, (void **)&d);
    bar_drop(f);
    return d;
}
static bool find(Place *p) {                      // Each tab of a window is one of these.
    IShellWindows *all = NULL;
    IDispatch *d = test_window();
    if (d) { bool got = browser_of(d, p); bar_drop(d); return got; }
    VARIANT i = { .vt = VT_I4 }, none = { 0 };
    long n = 0, h = 0;
    bool ok = false;
    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER, &IID_IShellWindows, (void **)&all))) return false;
    if (p->desk) {
        i.lVal = CSIDL_DESKTOP;
        if (IShellWindows_FindWindowSW(all, &i, &none, SWC_DESKTOP, &h, SWFO_NEEDDISPATCH, &d) == S_OK && d) { ok = browser_of(d, p); bar_drop(d); }
    } else for (i.lVal = 0, (void)IShellWindows_get_Count(all, &n); i.lVal < n && !ok; i.lVal++) {
        IWebBrowserApp *app = NULL;
        SHANDLE_PTR win = 0;
        d = NULL;
        if (IShellWindows_Item(all, i, &d) != S_OK || !d) continue;
        if (FAILED(IDispatch_QueryInterface(d, &IID_IWebBrowserApp, (void **)&app)) || (SUCCEEDED(IWebBrowserApp_get_HWND(app, &win)) && (HWND)win == p->root)) ok = browser_of(d, p);
        bar_drop(app);
        bar_drop(d);
    }
    bar_drop(all);
    return ok;
}
// Which file of the view that is, going by its name. Its number is most often in there, too. -1: none.
static bool named(const Place *p, int i, const wchar_t *name) {
    IShellItem *it = NULL;
    wchar_t *t = NULL;
    bool same = SUCCEEDED(IFolderView2_GetItem(p->folder, i, &IID_IShellItem, (void **)&it)) && SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_NORMALDISPLAY, &t)) && wcscmp(t, name) == 0;
    CoTaskMemFree(t);
    bar_drop(it);
    return same;
}
static int number_of(const Place *p, IUIAutomationElement *e) {
    BSTR name = NULL, id = NULL;
    int n = 0, at = -1;
    (void)IUIAutomationElement_get_CurrentName(e, &name);
    (void)IUIAutomationElement_get_CurrentAutomationId(e, &id);
    (void)IFolderView2_ItemCount(p->folder, SVGIO_ALLVIEW, &n);
    if (name && id) {
        const wchar_t *d = id + wcslen(id);
        while (d > id && iswdigit(d[-1])) d--;
        if (*d && (at = _wtoi(d)) < n && named(p, at, name)) goto done;
    }
    int found = 0;                                // Two can have one name, on the desktop or in a search.
    for (int i = 0; name && n <= 300 && i < n; i++) if (named(p, i, name)) { at = i; found++; }
    if (found != 1) at = -1;
done:
    SysFreeString(name);
    SysFreeString(id);
    return at;
}
// What of the view is there, by the places its files have. For when something see-through is above it, like the room around the pills.
static int beneath(IUIAutomation2 *u, const Place *p, POINT at, IUIAutomationElement **out) {
    IUIAutomationElement *all = NULL;
    IUIAutomationElementArray *files = NULL;
    IUIAutomationCacheRequest *ask = NULL;
    IUIAutomationCondition *any = NULL;
    VARIANT kind = { .vt = VT_I4, .lVal = UIA_ListItemControlTypeId };
    RECT r;
    int n = 0, got = 0;
    if (FAILED(IFolderView2_ItemCount(p->folder, SVGIO_ALLVIEW, &n)) || n > 500) return 0;
    if (SUCCEEDED(IUIAutomation2_ElementFromHandle(u, p->view, &all)) && SUCCEEDED(IUIAutomation2_CreateCacheRequest(u, &ask)) && SUCCEEDED(IUIAutomationCacheRequest_AddProperty(ask, UIA_BoundingRectanglePropertyId))
        && SUCCEEDED(IUIAutomation2_CreatePropertyCondition(u, UIA_ControlTypePropertyId, kind, &any)) && SUCCEEDED(IUIAutomationElement_FindAllBuildCache(all, TreeScope_Descendants, any, ask, &files)) && files) {
        got = 2;
        n = 0;
        (void)IUIAutomationElementArray_get_Length(files, &n);
        for (int i = 0; i < n && got == 2; i++) {
            IUIAutomationElement *e = NULL;
            if (FAILED(IUIAutomationElementArray_GetElement(files, i, &e)) || !e) continue;
            if (SUCCEEDED(IUIAutomationElement_get_CachedBoundingRectangle(e, &r)) && PtInRect(&r, at)) { *out = e; got = 1; } else bar_drop(e);
        }
    }
    bar_drop(files); bar_drop(any); bar_drop(ask); bar_drop(all);
    return got;
}
// What is under the pointer. 1: a file, 2: the empty room, 0: something else, like the head of a column.
// With `choose` it is selected, too, as Windows does before its menu comes.
static int select_at(const Place *p, POINT at, bool choose) {
    IUIAutomation2 *u = NULL;
    IUIAutomationElement *e = NULL, *up;
    IUIAutomationTreeWalker *walk = NULL;
    DWORD theirs = 0;
    int got = 0, whose = 0;
    if (FAILED(CoCreateInstance(&k_auto, NULL, CLSCTX_INPROC_SERVER, &k_auto2, (void **)&u))) return 0;
    (void)IUIAutomation2_put_ConnectionTimeout(u, 700);
    (void)IUIAutomation2_put_TransactionTimeout(u, 700);
    (void)IUIAutomation2_get_RawViewWalker(u, &walk);
    if (FAILED(IUIAutomation2_ElementFromPoint(u, at, &e))) e = NULL;
    (void)GetWindowThreadProcessId(p->view, &theirs);
    if (!e || FAILED(IUIAutomationElement_get_CurrentProcessId(e, &whose)) || (DWORD)whose != theirs) {
        bar_drop(e);
        e = NULL;
        if (beneath(u, p, at, &e) == 2) got = 2;
    }
    for (int i = 0; walk && e && i < 5 && !got; i++) {
        IUIAutomationSelectionItemPattern *s = NULL;
        CONTROLTYPEID kind = 0;
        BOOL on = FALSE;
        (void)IUIAutomationElement_get_CurrentControlType(e, &kind);
        if (kind == UIA_HeaderControlTypeId || kind == UIA_HeaderItemControlTypeId || kind == UIA_ScrollBarControlTypeId || kind == UIA_ThumbControlTypeId) break;
        if (kind == UIA_ListItemControlTypeId || kind == UIA_DataItemControlTypeId) {
            if (!choose) { got = 1; break; }
            if (SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(e, UIA_SelectionItemPatternId, &k_choice, (void **)&s)) && s) {
                (void)IUIAutomationSelectionItemPattern_get_CurrentIsSelected(s, &on);
                int n = on ? 0 : number_of(p, e);
                // Its own way to select takes two seconds in Explorer.
                if (on || (n >= 0 && SUCCEEDED(IFolderView2_SelectItem(p->folder, n, SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_FOCUSED))) || SUCCEEDED(IUIAutomationSelectionItemPattern_Select(s))) got = 1;
                bar_drop(s);
            }
            break;
        }
        if (kind == UIA_ListControlTypeId || kind == UIA_DataGridControlTypeId || kind == UIA_PaneControlTypeId) { got = 2; break; }
        up = NULL;
        (void)IUIAutomationTreeWalker_GetParentElement(walk, e, &up);
        bar_drop(e);
        e = up;
    }
    bar_drop(e);
    bar_drop(walk);
    bar_drop(u);
    return got;
}

// ---- "New", which has the name of what it made changed at once ----

typedef struct Site { IServiceProvider sp; INewMenuClient nm; IShellView *view; PITEMID_CHILD made; } Site; // On the stack of its menu
#define SITE_OF(p, part) ((Site *)((char *)(p) - offsetof(Site, part)))
static HRESULT ask_site(Site *s, REFIID id, void **out) {
    *out = IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_IServiceProvider) ? (void *)&s->sp : IsEqualGUID(id, &k_new) ? (void *)&s->nm : NULL;
    return *out ? S_OK : E_NOINTERFACE;
}
static HRESULT STDMETHODCALLTYPE sp_ask(IServiceProvider *p, REFIID id, void **out) { return ask_site(SITE_OF(p, sp), id, out); }
static ULONG STDMETHODCALLTYPE sp_ref(IServiceProvider *p) { (void)p; return 2; }
static HRESULT STDMETHODCALLTYPE sp_service(IServiceProvider *p, REFGUID what, REFIID id, void **out) { *out = NULL; return IsEqualGUID(what, &k_new) ? ask_site(SITE_OF(p, sp), id, out) : E_NOINTERFACE; }
static HRESULT STDMETHODCALLTYPE nm_ask(INewMenuClient *p, REFIID id, void **out) { return ask_site(SITE_OF(p, nm), id, out); }
static ULONG STDMETHODCALLTYPE nm_ref(INewMenuClient *p) { (void)p; return 2; }
static HRESULT STDMETHODCALLTYPE nm_what(INewMenuClient *p, NMCII_FLAGS *f) { (void)p; *f = NMCII_ITEMS | NMCII_FOLDERS; return S_OK; }
static HRESULT STDMETHODCALLTYPE nm_made(INewMenuClient *p, PCIDLIST_ABSOLUTE id, NMCSAEI_FLAGS f) { Site *s = SITE_OF(p, nm); (void)f; if (!s->made) s->made = ILClone(ILFindLastID(id)); return S_OK; }
static IServiceProviderVtbl k_sp = { sp_ask, sp_ref, sp_ref, sp_service };
static INewMenuClientVtbl k_nm = { nm_ask, nm_ref, nm_ref, nm_what, nm_made };

// ---- The menu ----

static void rename_it(const Place *p) {
    int i = -1;
    if (IFolderView2_GetSelectedItem(p->folder, -1, &i) == S_OK && i >= 0) (void)IFolderView2_SelectItem(p->folder, i, SVSI_EDIT | SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE | SVSI_FOCUSED);
}
// What the empty room of a window has on top of what the folder itself brings.
static void add_ours(HMENU m, const Place *p, bool paste) {
    HMENU view = CreatePopupMenu(), sort = CreatePopupMenu();
    static const wchar_t *const by[] = { L"&Name", L"&Date modified", L"T&ype", L"&Size" };
    UINT mode = 0;
    int size = 0;
    SORTCOLUMN c = { 0 };
    (void)IFolderView2_GetViewModeAndIconSize(p->folder, (FOLDERVIEWMODE *)&mode, &size);
    (void)IFolderView2_GetSortColumns(p->folder, &c, 1);
    for (UINT i = 0; i < ARRAYSIZE(k_views); i++) {
        if (p->desk && (i == 0 || i > 3)) continue;
        bool now = p->desk || k_views[i].mode == FVM_ICON ? (mode == FVM_ICON || mode == FVM_SMALLICON) && (i == 0 ? size > 96 : i == 1 ? size > 48 && size <= 96 : i == 2 ? size > 32 && size <= 48 : size <= 32) : mode == k_views[i].mode;
        (void)AppendMenuW(view, MF_STRING | (now ? MF_CHECKED : 0), MENU_VIEW + 1 + i, k_views[i].name);
    }
    for (UINT i = 0; i < ARRAYSIZE(k_by); i++) (void)AppendMenuW(sort, MF_STRING | (memcmp(&c.propkey, &k_by[i], sizeof(PROPERTYKEY)) == 0 ? MF_CHECKED : 0), MENU_SORT + 1 + i, by[i]);
    (void)AppendMenuW(sort, MF_SEPARATOR, 0, NULL);
    (void)AppendMenuW(sort, MF_STRING | (c.direction == SORT_ASCENDING ? MF_CHECKED : 0), MENU_SORT + 8, L"&Ascending");
    (void)AppendMenuW(sort, MF_STRING | (c.direction == SORT_DESCENDING ? MF_CHECKED : 0), MENU_SORT + 9, L"D&escending");
    int at = 0;
    const struct { HMENU sub; UINT id; const wchar_t *name; } add[] = { { view, MENU_VIEW, L"&View" }, { sort, MENU_SORT, L"S&ort by" }, { NULL, MENU_REFRESH, L"R&efresh" }, { NULL, MENU_PASTE, L"&Paste" } };
    for (int i = 0; i < 4; i++) {
        if (i == 3 && !paste) break;
        MENUITEMINFOW q = { .cbSize = sizeof q, .fMask = MIIM_ID | MIIM_STRING | (add[i].sub ? MIIM_SUBMENU : 0u), .wID = add[i].id, .hSubMenu = add[i].sub, .dwTypeData = (wchar_t *)(uintptr_t)add[i].name };
        (void)InsertMenuItemW(m, (UINT)at++, TRUE, &q);
    }
    (void)InsertMenuW(m, (UINT)at, MF_BYPOSITION | MF_SEPARATOR, 0, NULL);
}
static void ours(const Place *p, uint32_t id) {
    if (id == MENU_REFRESH) (void)IShellView_Refresh(p->shell);
    if (id > MENU_VIEW && id <= MENU_VIEW + ARRAYSIZE(k_views)) {
        UINT i = id - MENU_VIEW - 1;
        (void)IFolderView2_SetViewModeAndIconSize(p->folder, p->desk ? FVM_ICON : k_views[i].mode, p->desk && i == 3 ? 32 : k_views[i].size);
    }
    if (id > MENU_SORT && id <= MENU_SORT + 9) {
        SORTCOLUMN c = { 0 };
        (void)IFolderView2_GetSortColumns(p->folder, &c, 1);
        if (id >= MENU_SORT + 8) c.direction = id == MENU_SORT + 8 ? SORT_ASCENDING : SORT_DESCENDING; else c.propkey = k_by[id - MENU_SORT - 1];
        (void)IFolderView2_SetSortColumns(p->folder, &c, 1);
    }
}
static void run_verb(IContextMenu *cm, HWND owner, const char *verb, const wchar_t *wide, const wchar_t *in, POINT at) {
    CMINVOKECOMMANDINFOEX i = { .cbSize = sizeof i, .fMask = 0x4000u /* CMIC_MASK_UNICODE */ | CMIC_MASK_PTINVOKE, .hwnd = owner, .lpVerb = verb, .lpVerbW = wide, .lpDirectoryW = in[0] ? in : NULL, .nShow = SW_SHOWNORMAL, .ptInvoke = at };
    if (GetKeyState(VK_SHIFT) < 0) i.fMask |= CMIC_MASK_SHIFT_DOWN;
    (void)SetForegroundWindow(owner);
    (void)IContextMenu_InvokeCommand(cm, (CMINVOKECOMMANDINFO *)&i);
}
static IContextMenu *menu_of(IUnknown *folder_item, bool inside) { // Of the folder as a thing, or of the room inside it
    IShellItem *it = NULL;
    IShellFolder *f = NULL;
    IContextMenu *cm = NULL;
    if (FAILED(IUnknown_QueryInterface(folder_item, &IID_IShellItem, (void **)&it))) return NULL;
    if (!inside) (void)IShellItem_BindToHandler(it, NULL, &k_ui, &IID_IContextMenu, (void **)&cm);
    else if (SUCCEEDED(IShellItem_BindToHandler(it, NULL, &k_folder, &IID_IShellFolder, (void **)&f))) (void)IShellFolder_CreateViewObject(f, g_me, &IID_IContextMenu, (void **)&cm);
    bar_drop(f);
    bar_drop(it);
    return cm;
}
// There is one menu at a time, that of the last click.
static volatile LONG g_last;                      // Goes up with every press, wherever it is
static SRWLOCK g_one = SRWLOCK_INIT;
static uint32_t show(HMENU m, IContextMenu *cm, POINT at, LONG turn) {
    uint32_t id = 0;
    while (g_last == turn && !TryAcquireSRWLockExclusive(&g_one)) { bar_menu_close(); Sleep(5); }
    if (g_last != turn) return 0;
    id = bar_menu_pick(m, cm, at, &g_last, turn);
    ReleaseSRWLockExclusive(&g_one);
    return id;
}
// Gives false if Windows has to do it.
static bool menu(Place *p, POINT at, LONG turn) {
    IShellItemArray *some = NULL;
    IShellItem *folder = NULL, *one = NULL;
    IContextMenu *cm = NULL;
    IObjectWithSite *with = NULL;
    Site site = { .sp = { &k_sp }, .nm = { &k_nm } };
    wchar_t in[MAX_PATH] = L"", *path = NULL;
    DWORD n = 0;
    int what = find(p) ? select_at(p, at, true) : 0;
    if (!what) return false;
    site.view = p->shell;
    if (what == 2) (void)IFolderView2_SelectItem(p->folder, -1, SVSI_DESELECTOTHERS);
    if (FAILED(IFolderView2_GetFolder(p->folder, &IID_IShellItem, (void **)&folder))) return false;
    if (SUCCEEDED(IShellItem_GetDisplayName(folder, SIGDN_FILESYSPATH, &path)) && path) { (void)wcsncpy_s(in, MAX_PATH, path, _TRUNCATE); CoTaskMemFree(path); }
    if (what == 1) {
        if (SUCCEEDED(IFolderView2_Items(p->folder, SVGIO_SELECTION, &IID_IShellItemArray, (void **)&some)) && SUCCEEDED(IShellItemArray_GetCount(some, &n)) && n) (void)IShellItemArray_BindToHandler(some, NULL, &k_ui, &IID_IContextMenu, (void **)&cm);
        if (n == 1) (void)IShellItemArray_GetItemAt(some, 0, &one);
    } else cm = menu_of((IUnknown *)folder, true);
    HMENU m = cm ? CreatePopupMenu() : NULL;
    bool ok = false;
    if (m) {
        if (what == 2 && SUCCEEDED(IContextMenu_QueryInterface(cm, &IID_IObjectWithSite, (void **)&with))) (void)IObjectWithSite_SetSite(with, (IUnknown *)&site.sp);
        ok = SUCCEEDED(IContextMenu_QueryContextMenu(cm, m, 0, 1, MENU_OURS - 1, what == 1 ? CMF_EXPLORE | CMF_CANRENAME | CMF_ITEMMENU : CMF_EXPLORE)) && GetMenuItemCount(m) > 0;
        if (ok && what == 2) add_ours(m, p, in[0] && (IsClipboardFormatAvailable(CF_HDROP) || IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_SHELLIDLIST)) || IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW))));
    }
    uint32_t id = ok ? show(m, cm, at, turn) : 0;
    HWND owner = id ? CreateWindowExW(WS_EX_TOOLWINDOW, L"AortaMenus", L"Aorta", WS_POPUP, at.x, at.y, 0, 0, NULL, NULL, GetModuleHandleW(NULL), NULL) : NULL;
    if (id == MENU_PASTE) {
        IContextMenu *whole = menu_of((IUnknown *)folder, false);
        HMENU t = CreatePopupMenu();
        if (whole && SUCCEEDED(IContextMenu_QueryContextMenu(whole, t, 0, 1, MENU_OURS - 1, CMF_NORMAL))) run_verb(whole, owner, "paste", L"paste", in, at);
        (void)DestroyMenu(t);
        bar_drop(whole);
    } else if (id > MENU_OURS) ours(p, id);
    else if (id) {
        char verb[80] = "";
        SFGAOF is = 0;
        PIDLIST_ABSOLUTE to = NULL;
        (void)IContextMenu_GetCommandString(cm, id - 1, GCS_VERBA, NULL, verb, sizeof verb);
        verb[sizeof verb - 1] = 0;
        // A folder opens where the user is, not in another window.
        bool enters = one && !p->desk && _stricmp(verb, "open") == 0 && SUCCEEDED(IShellItem_GetAttributes(one, SFGAO_FOLDER | SFGAO_LINK, &is)) && is == SFGAO_FOLDER && SUCCEEDED(SHGetIDListFromObject((IUnknown *)one, &to));
        if (_stricmp(verb, "rename") == 0) rename_it(p);
        else if (!enters || FAILED(IShellBrowser_BrowseObject(p->browser, to, SBSP_ABSOLUTE | SBSP_SAMEBROWSER))) run_verb(cm, owner, MAKEINTRESOURCEA(id - 1), MAKEINTRESOURCEW(id - 1), in, at);
        ILFree(to);
        // Explorer needs a moment to see what is new.
        for (int i = 0; site.made && i < 15; i++) { if (i) Sleep(100); if (SUCCEEDED(IShellView_SelectItem(p->shell, site.made, SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE | SVSI_FOCUSED | SVSI_EDIT)) && i > 1) break; }
    }
    if (owner) (void)DestroyWindow(owner);
    if (with) (void)IObjectWithSite_SetSite(with, NULL);
    ILFree(site.made);
    if (m) (void)DestroyMenu(m);
    bar_drop(with); bar_drop(cm); bar_drop(one); bar_drop(some); bar_drop(folder);
    return ok;
}
// A menu Windows has open, if any: it isn't told of a click that we keep for ourselves, and would stay beside ours.
static volatile LONG g_let;                       // A click went on to Explorer, which may have opened the newer kind
static BOOL CALLBACK is_theirs(HWND h, LPARAM out) {
    wchar_t name[60];
    if (!IsWindowVisible(h) || !GetClassNameW(h, name, ARRAYSIZE(name))) return TRUE;
    if (wcscmp(name, L"#32768") != 0) {
        DWORD cloaked = 0, pid = 0, shell = 0;
        // What tips are shown in, too: only looked for after such a click.
        if (!g_let || (wcscmp(name, L"Xaml_WindowedPopupClass") != 0 && wcscmp(name, L"Microsoft.UI.Content.PopupWindowSiteBridge") != 0)) return TRUE;
        (void)GetWindowThreadProcessId(h, &pid);
        (void)GetWindowThreadProcessId(GetShellWindow(), &shell);
        if (pid != shell || (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked)) return TRUE;
    }
    *(HWND *)out = h;
    return FALSE;
}
static HWND theirs_open(void) { HWND h = NULL; (void)EnumWindows(is_theirs, (LPARAM)&h); return h; }
static bool close_theirs(void) {                  // False: it won't go.
    HWND h;
    for (int i = 0; (h = theirs_open()) != NULL; i++) {
        GUITHREADINFO g = { .cbSize = sizeof g };
        if (i == 6) return false;
        if (i < 2 && GetGUIThreadInfo(GetWindowThreadProcessId(h, NULL), &g) && g.hwndMenuOwner) (void)PostMessageW(g.hwndMenuOwner, WM_CANCELMODE, 0, 0);
        else {
            INPUT k[2] = { { .type = INPUT_KEYBOARD, .ki = { .wVk = VK_ESCAPE, .dwExtraInfo = OURS } }, { .type = INPUT_KEYBOARD, .ki = { .wVk = VK_ESCAPE, .dwFlags = KEYEVENTF_KEYUP, .dwExtraInfo = OURS } } };
            (void)SendInput(2, k, sizeof *k);
        }
        for (int n = 0; n < 15 && IsWindow(h) && IsWindowVisible(h); n++) Sleep(10);
    }
    (void)InterlockedExchange(&g_let, 0);
    return true;
}
static void as_windows_does(void) {
    (void)InterlockedExchange(&g_let, 1);
    INPUT i[2] = { { .type = INPUT_MOUSE, .mi = { .dwFlags = MOUSEEVENTF_RIGHTDOWN, .dwExtraInfo = OURS } }, { .type = INPUT_MOUSE, .mi = { .dwFlags = MOUSEEVENTF_RIGHTUP, .dwExtraInfo = OURS } } };
    if (GetSystemMetrics(SM_SWAPBUTTON)) { i[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN; i[1].mi.dwFlags = MOUSEEVENTF_LEFTUP; }
    (void)SendInput(2, i, sizeof *i);
}
// One click. It has a thread to itself: what it started, like asking whether to delete, may take as long as it wants.
static DWORD WINAPI click(void *arg) {
    POINT at = { (short)LOWORD((DWORD_PTR)arg), (short)HIWORD((DWORD_PTR)arg) };
    Place p = { 0 };
    LONG refs = 1;
    IUnknown *mine = NULL;
    MSG m;
    (void)OleInitialize(NULL);
    if (SUCCEEDED(SHCreateThreadRef(&refs, &mine))) (void)SHSetThreadRef(mine);
    if (g_hue) bar_hue_tell((uint32_t)g_hue->light, (uint32_t)g_hue->accent, (uint32_t)g_hue->base);
    LONG turn = InterlockedIncrement(&g_last);
    (void)InterlockedIncrement(&g_shown);
    bar_menu_close();
    // One that won't go gets the click after all, and closes for that.
    if (close_theirs() && is_view(WindowFromPoint(at), &p)) {
        INPUT nothing = { .type = INPUT_MOUSE, .mi = { .dwExtraInfo = OURS } };
        if (GetForegroundWindow() != p.root && SendInput(1, &nothing, sizeof nothing) == 1) (void)SetForegroundWindow(p.root);
        if (!menu(&p, at, turn) && g_last == turn) as_windows_does();
    } else as_windows_does();
    bar_drop(p.folder); bar_drop(p.shell); bar_drop(p.browser);
    // Some of what was started still needs this thread, a page of properties for one.
    bar_drop(mine);
    while (refs > 0 && GetMessageW(&m, NULL, 0, 0) > 0) { (void)TranslateMessage(&m); (void)DispatchMessageW(&m); }
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) (void)DispatchMessageW(&m);
    (void)SHSetThreadRef(NULL);
    (void)OleFlushClipboard();                    // What was copied stays when we go.
    OleUninitialize();
    (void)InterlockedDecrement(&g_busy);
    return 0;
}

// ---- The mouse and the keys ----

static bool g_down;                               // The right button is held, and Explorer doesn't know.
static POINT g_from;
static DWORD g_looker;
static volatile LONG g_press, g_on_file;          // The number of the last press, and of the last one that was on a file
// Only a file can be dragged. A hand is never quite still: in the empty room it stays a click, however far the mouse goes.
static DWORD WINAPI look(void *arg) {
    MSG m;
    (void)arg;
    (void)OleInitialize(NULL);
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        Place p = { 0 };
        POINT at = { (short)LOWORD(m.lParam), (short)HIWORD(m.lParam) };
        if (m.message != M_LOOK) { (void)DispatchMessageW(&m); continue; }
        if ((LONG)m.wParam == g_press && is_view(WindowFromPoint(at), &p) && find(&p) && select_at(&p, at, false) == 1) (void)InterlockedExchange(&g_on_file, (LONG)m.wParam);
        bar_drop(p.folder); bar_drop(p.shell); bar_drop(p.browser);
    }
    OleUninitialize();
    return 0;
}
static LRESULT CALLBACK mouse(int code, WPARAM w, LPARAM l) {
    const MSLLHOOKSTRUCT *i = (const MSLLHOOKSTRUCT *)l;
    if (code != HC_ACTION || i->dwExtraInfo == OURS) return CallNextHookEx(NULL, code, w, l);
    if (w == WM_MOUSEMOVE) {
        if (g_down && g_on_file == g_press && (abs(i->pt.x - g_from.x) > GetSystemMetrics(SM_CXDRAG) || abs(i->pt.y - g_from.y) > GetSystemMetrics(SM_CYDRAG))) {
            // Files dragged with the right button: Explorer gets the press after all.
            INPUT d = { .type = INPUT_MOUSE, .mi = { .dwFlags = GetSystemMetrics(SM_SWAPBUTTON) ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_RIGHTDOWN, .dwExtraInfo = OURS } };
            g_down = false;
            (void)InterlockedExchange(&g_let, 1);
            (void)SendInput(1, &d, sizeof d);
        }
        return CallNextHookEx(NULL, code, w, l);
    }
    bool press = w == WM_LBUTTONDOWN || w == WM_RBUTTONDOWN || w == WM_MBUTTONDOWN || w == WM_XBUTTONDOWN;
    if (press && !(bar_menu_open() && bar_menu_over(i->pt))) { // One that is still being made doesn't come any more.
        (void)InterlockedIncrement(&g_last);
        bar_menu_close();
        (void)PostMessageW(g_me, M_LEFT, 0, MAKELPARAM(i->pt.x, i->pt.y));
    }
    if (w == WM_RBUTTONDOWN && !bar_menu_over(i->pt)) {
        Place p = { 0 };
        if (GetAsyncKeyState(VK_SHIFT) < 0) (void)InterlockedExchange(&g_let, 1);
        else if (is_view(WindowFromPoint(i->pt), &p)) {
            g_down = true;
            g_from = i->pt;
            (void)PostThreadMessageW(g_looker, M_LOOK, (WPARAM)InterlockedIncrement(&g_press), MAKELPARAM(i->pt.x, i->pt.y));
            return 1;
        }
    }
    if (w == WM_RBUTTONUP && g_down) { g_down = false; (void)PostMessageW(g_me, M_CLICK, 0, MAKELPARAM(g_from.x, g_from.y)); return 1; }
    return CallNextHookEx(NULL, code, w, l);
}
static LRESULT CALLBACK keys(int code, WPARAM w, LPARAM l) {
    const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)l;
    if (code == HC_ACTION && k->dwExtraInfo != OURS && bar_menu_open() && bar_menu_key(k->vkCode, w == WM_KEYDOWN || w == WM_SYSKEYDOWN)) return 1;
    return CallNextHookEx(NULL, code, w, l);
}
static DWORD WINAPI listen(void *arg) {
    MSG m;
    (void)arg;
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HHOOK a = SetWindowsHookExW(WH_MOUSE_LL, mouse, GetModuleHandleW(NULL), 0), b = SetWindowsHookExW(WH_KEYBOARD_LL, keys, GetModuleHandleW(NULL), 0);
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    if (a) (void)UnhookWindowsHookEx(a);
    if (b) (void)UnhookWindowsHookEx(b);
    return 0;
}

// ---- The helper ----

// A menu of Explorer that stays although the user went on in another program: it goes a moment later.
static HWND g_left;
static HWND left_open(POINT at) {
    DWORD shell = 0, theirs = 0, pid = 0;
    HWND h = WindowFromPoint(at);
    (void)GetWindowThreadProcessId(h, &pid);
    (void)GetWindowThreadProcessId(GetShellWindow(), &shell);
    for (h = NULL; (h = FindWindowExW(NULL, h, L"#32768", NULL)) != NULL;) if (IsWindowVisible(h) && GetWindowThreadProcessId(h, &theirs) && theirs != pid && (theirs == shell || bar_testing())) return h;
    return NULL;
}
static void close_left(HWND h) {
    GUITHREADINFO g = { .cbSize = sizeof g };
    if (IsWindowVisible(h) && GetGUIThreadInfo(GetWindowThreadProcessId(h, NULL), &g) && g.hwndMenuOwner) (void)PostMessageW(g.hwndMenuOwner, WM_CANCELMODE, 0, 0);
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == M_LEFT && h == g_me) {
        g_left = left_open((POINT){ (short)LOWORD(l), (short)HIWORD(l) });
        if (g_left) (void)SetTimer(h, T_LEFT, 150, NULL); else (void)KillTimer(h, T_LEFT);
        return 0;
    }
    if (m == WM_TIMER && w == T_LEFT) { (void)KillTimer(h, T_LEFT); close_left(g_left); return 0; }
    if (m == M_CLICK && h == g_me) {
        (void)InterlockedIncrement(&g_busy);
        HANDLE t = CreateThread(NULL, 1024 * 1024, click, (void *)(DWORD_PTR)(DWORD)l, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (t) (void)CloseHandle(t); else (void)InterlockedDecrement(&g_busy);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static bool hue(bool make) {
    wchar_t name[80];
    if (g_hue || !bar_only_name(name) || wcscat_s(name, ARRAYSIZE(name), L"-hue") != 0) return g_hue != NULL;
    HANDLE f = make ? CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(Hue), name) : OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (f) g_hue = MapViewOfFile(f, make ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, sizeof(Hue));
    return g_hue != NULL;
}
// The programs that bring something to these menus are loaded now, not when the user waits for the first.
static IContextMenu *warm(void) {
    wchar_t path[MAX_PATH];
    IShellItem *it = NULL;
    IContextMenu *cm = NULL;
    IUIAutomation2 *u = NULL;
    IUIAutomationElement *e = NULL;
    HMENU m = CreatePopupMenu();
    if (SUCCEEDED(CoCreateInstance(&k_auto, NULL, CLSCTX_INPROC_SERVER, &k_auto2, (void **)&u)) && SUCCEEDED(IUIAutomation2_GetRootElement(u, &e))) bar_drop(e);
    if (GetModuleFileNameW(NULL, path, MAX_PATH) && SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&it)) && (cm = menu_of((IUnknown *)it, false)) != NULL) (void)IContextMenu_QueryContextMenu(cm, m, 0, 1, MENU_OURS - 1, CMF_EXPLORE);
    (void)DestroyMenu(m);
    bar_drop(it);
    return cm;                                    // Kept, so that they stay
}
// What programs bring to a menu leaves something behind every time: a thread that never ran, and room between what is in use.
// While nobody is there the room is given back, and after many menus a fresh helper takes over.
enum { MANY = 20, FRESH = 3 };                    // FRESH: what it ends with then
static void give_back(void) {
    bar_tidy();
    (void)SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}
static DWORD quiet_ms(void) {                     // Since the mouse or a key was last used
    LASTINPUTINFO i = { .cbSize = sizeof i };
    return GetLastInputInfo(&i) ? GetTickCount() - i.dwTime : 0;
}
// `Aorta.exe --menus <the bar>`: there until the bar has gone, or says that it is no longer wanted.
void bar_menus_run(const wchar_t *line) {
    wchar_t name[80];
    MSG m;
    DWORD id = 0;
    HANDLE bar = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(line, NULL, 10)), end[2] = { bar, NULL }, t;
    if (!bar || !bar_only_name(name) || wcscat_s(name, ARRAYSIZE(name), L"-menus") != 0) return;
    end[1] = CreateEventW(NULL, TRUE, FALSE, name);
    if (!end[1]) return;
    (void)SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    (void)hue(false);
    (void)OleInitialize(NULL);
    (void)RegisterClassW(&(WNDCLASSW){ .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"AortaMenus" });
    g_me = CreateWindowExW(WS_EX_TOOLWINDOW, L"AortaMenus", NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, GetModuleHandleW(NULL), NULL);
    IContextMenu *kept = warm();
    HANDLE eyes = CreateThread(NULL, 1024 * 1024, look, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_looker);
    if (eyes) (void)CloseHandle(eyes);
    t = g_me ? CreateThread(NULL, 64 * 1024, listen, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, &id) : NULL;
    DWORD rest = 10000, still = 60000, with = 0;
    wchar_t say[12];
    if (GetEnvironmentVariableW(L"AORTA_MENUS_REST", say, ARRAYSIZE(say))) { rest = wcstoul(say, NULL, 10); still = 0; } // For a test
    for (LONG tidy = -1; t;) {
        DWORD r = MsgWaitForMultipleObjects(2, end, FALSE, tidy == g_shown ? INFINITE : rest, QS_ALLINPUT);
        if (r == WAIT_TIMEOUT) {
            if (g_busy || quiet_ms() < still) continue;
            if (g_shown >= MANY) { with = FRESH; break; }
            tidy = g_shown;
            give_back();
            continue;
        }
        if (r != WAIT_OBJECT_0 + 2) break;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) (void)DispatchMessageW(&m);
    }
    (void)PostThreadMessageW(id, WM_QUIT, 0, 0);
    bar_menu_close();
    for (int i = 0; g_busy && i < 6000; i++) Sleep(100); // Something may still be asking.
    (void)kept;
    ExitProcess(with);                            // Not one by one: who knows what they all do on their way out.
}

// ---- In the bar ----

static HANDLE g_helper;
static DWORD WINAPI look_after(void *arg) {
    ULONGLONG from = GetTickCount64();
    int left = 3;
    for (;;) {
        wchar_t exe[MAX_PATH], line[MAX_PATH + 40], name[80];
        STARTUPINFOW si = { .cb = sizeof si };
        PROCESS_INFORMATION p;
        DWORD code = 0;
        if (!GetModuleFileNameW(NULL, exe, MAX_PATH) || swprintf_s(line, ARRAYSIZE(line), L"\"%s\" --menus %lu", exe, GetCurrentProcessId()) <= 0) break;
        if (!bar_only_name(name) || !CreateProcessW(exe, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &p)) break;
        (void)CloseHandle(p.hThread);
        HANDLE any[2] = { p.hProcess, arg };
        from = GetTickCount64();
        DWORD r = WaitForMultipleObjects(2, any, FALSE, INFINITE);
        (void)GetExitCodeProcess(p.hProcess, &code);
        (void)CloseHandle(p.hProcess);
        if (r != WAIT_OBJECT_0) break;            // Switched off
        if (code == FRESH) continue;
        if (GetTickCount64() - from > 60000) left = 3;
        if (code == 0 || left-- == 0) break;      // One that goes down again and again would only be in the way.
        Sleep(1000);
    }
    return 0;
}
// Always from the same thread.
void bar_menus(bool on) {
    wchar_t name[80];
    if (on == (g_helper != NULL)) return;
    if (!on) { (void)SetEvent(g_helper); g_helper = NULL; return; } // The event itself stays for whoever still waits for it.
    if (!bar_only_name(name) || wcscat_s(name, ARRAYSIZE(name), L"-menus") != 0) return;
    (void)hue(true);
    bar_menus_hue();
    g_helper = CreateEventW(NULL, TRUE, FALSE, name);
    if (g_helper) { (void)ResetEvent(g_helper); (void)bar_spawn(look_after, g_helper, 128); }
}
void bar_menus_hue(void) {
    if (!g_hue || g_me) return;
    (void)InterlockedExchange(&g_hue->light, bar_is_light());
    (void)InterlockedExchange(&g_hue->accent, (LONG)bar_accent());
    (void)InterlockedExchange(&g_hue->base, (LONG)bar_base());
}
