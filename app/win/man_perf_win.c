// How the PC as a whole is doing, for the task manager: processor, memory, disks, network and graphics. All of it is asked by
// the thread in man_win.c, and none of it needs an administrator but the traffic of each process, at the end.
#include <winsock2.h>
#include "man_win.h"
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <winioctl.h>
#include <psapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <dxgi1_4.h>
#include <evntrace.h>
#include <evntcons.h>
#include <intrin.h>
#include <stdio.h>
#undef INITGUID

static PDH_HQUERY g_query;
static PDH_HCOUNTER g_speed, g_engine, g_own, g_shared;
static PDH_FMT_COUNTERVALUE_ITEM_W *g_items;
static DWORD g_items_cap;

static void utf8(const wchar_t *t, char *out, int cap) { if (!WideCharToMultiByte(CP_UTF8, 0, t, -1, out, cap, NULL, NULL)) out[cap - 1] = 0; }
static void trim(char *t) { size_t n = strlen(t), a = 0; while (n && (uint8_t)t[n - 1] <= 32) t[--n] = 0; while (t[a] == ' ') a++; memmove(t, t + a, n - a + 1); }

// ---- What doesn't change ----

static void memory_parts(ManPerf *p) {
    static const char *const k_form[] = { [9] = "DIMM", [12] = "TSOP", [13] = "SODIMM", [15] = "FB-DIMM", [16] = "Die" };
    UINT n = GetSystemFirmwareTable('RSMB', 0, NULL, 0);
    uint8_t *b = n ? malloc(n) : NULL;
    if (b && GetSystemFirmwareTable('RSMB', 0, b, n) == n && n > 8) {
        const uint8_t *at = b + 8, *end = b + n;
        while (at + 4 <= end && at[1] >= 4 && at + at[1] <= end) {
            uint8_t len = at[1];
            if (at[0] == 17 && len >= 0x15) {     // A slot for memory
                uint16_t size, speed = 0;
                memcpy(&size, at + 0x0C, 2);
                p->slots++;
                if (size) {
                    p->slots_used++;
                    if (len >= 0x17) memcpy(&speed, at + 0x15, 2);
                    if (len >= 0x22) { uint16_t now; memcpy(&now, at + 0x20, 2); if (now) speed = now; }
                    if (speed && speed != 0xFFFF) p->mem_speed = speed;
                    if (at[0x0E] < ARRAYSIZE(k_form) && k_form[at[0x0E]]) (void)strcpy_s(p->form, sizeof p->form, k_form[at[0x0E]]);
                }
            }
            at += len;
            while (at + 2 <= end && (at[0] || at[1])) at++; // Its texts end with two zeros.
            at += 2;
        }
    }
    free(b);
    ULONGLONG kb = 0;
    if (GetPhysicallyInstalledSystemMemory(&kb)) p->installed = kb * 1024;
}
static void processor_parts(ManPerf *p) {
    wchar_t name[128] = L"";
    DWORD len = sizeof name, mhz = 0, four = 4, n = 0;
    (void)RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, NULL, name, &len);
    (void)RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz", RRF_RT_REG_DWORD, NULL, &mhz, &four);
    utf8(name, p->name, sizeof p->name);
    trim(p->name);
    p->base = (float)mhz / 1000.0f;
    p->logical = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    (void)GetLogicalProcessorInformationEx(RelationAll, NULL, &n);
    uint8_t *b = n ? malloc(n) : NULL;
    if (b && GetLogicalProcessorInformationEx(RelationAll, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(void *)b, &n)) {
        for (DWORD at = 0; at < n;) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *i = (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(const void *)(b + at);
            if (i->Relationship == RelationProcessorCore) p->cores++;
            if (i->Relationship == RelationProcessorPackage) p->sockets++;
            if (i->Relationship == RelationCache) { uint32_t kb = i->Cache.CacheSize / 1024; if (i->Cache.Level == 1) p->l1 += kb; else if (i->Cache.Level == 2) p->l2 += kb; else if (i->Cache.Level == 3) p->l3 += kb; }
            at += i->Size;
        }
    }
    free(b);
    int id[4];
    __cpuid(id, 1);
    p->virt = IsProcessorFeaturePresent(21) || (id[2] >> 31 & 1); // PF_VIRT_FIRMWARE_ENABLED, or something that needs it is at work
}

// ---- Counters ----

static DWORD items(PDH_HCOUNTER c, DWORD how) {
    DWORD size = g_items_cap, n = 0;
    PDH_STATUS s = c ? PdhGetFormattedCounterArrayW(c, how, &size, &n, g_items) : PDH_NO_DATA;
    if (s == (PDH_STATUS)PDH_MORE_DATA) {
        free(g_items);
        g_items_cap = size + 16384;
        g_items = malloc(g_items_cap);
        size = g_items_cap;
        if (!g_items) { g_items_cap = 0; return 0; }
        s = PdhGetFormattedCounterArrayW(c, how, &size, &n, g_items);
    }
    return s == ERROR_SUCCESS ? n : 0;
}
static uint64_t luid_in(const wchar_t *t) { const wchar_t *a = wcsstr(t, L"luid_0x"); if (!a) return 0; wchar_t *e; uint64_t hi = wcstoul(a + 7, &e, 16); return hi << 32 | (*e == L'_' ? wcstoul(e + 3, NULL, 16) : 0); }

static ManGpuUse g_uses[512];
static uint32_t g_use_n;
uint32_t man_gpu_uses(ManGpuUse *out, uint32_t cap) { uint32_t n = g_use_n < cap ? g_use_n : cap; memcpy(out, g_uses, n * sizeof *out); return n; }

static void graphics(ManPerf *p, ManGpu *g) {
    // Of each engine all processes together; a card is as busy as its busiest engine, and so is a process on it.
    static struct { uint64_t luid; uint32_t eng, kind; float use; } e[128];
    uint32_t en = 0;
    DWORD n = items(g_engine, PDH_FMT_DOUBLE);
    g_use_n = 0;
    for (DWORD i = 0; i < n; i++) {
        const wchar_t *t = g_items[i].szName, *a = wcsstr(t, L"_eng_"), *k = wcsstr(t, L"engtype_");
        float use = (float)g_items[i].FmtValue.doubleValue;
        if (g_items[i].FmtValue.CStatus > 1 || !a || use <= 0 || wcsncmp(t, L"pid_", 4) != 0) continue;
        uint64_t luid = luid_in(t);
        uint32_t eng = wcstoul(a + 5, NULL, 10), pid = wcstoul(t + 4, NULL, 10), at = 0;
        while (at < en && (e[at].luid != luid || e[at].eng != eng)) at++;
        if (at == en) {
            if (en == ARRAYSIZE(e)) continue;
            k = k ? k + 8 : L"";
            e[en].luid = luid; e[en].eng = eng; e[en].use = 0;
            e[en].kind = wcsncmp(k, L"3D", 2) == 0 ? 0 : wcsncmp(k, L"Copy", 4) == 0 ? 1 : wcsncmp(k, L"VideoDecode", 11) == 0 ? 2 : wcsncmp(k, L"VideoEncode", 11) == 0 ? 3 : 4;
            en++;
        }
        e[at].use += use;
        for (at = 0; at < g_use_n && g_uses[at].pid != pid;) at++;
        if (at == g_use_n) { if (g_use_n == ARRAYSIZE(g_uses)) continue; g_uses[g_use_n++] = (ManGpuUse){ pid, 0 }; }
        if (use > g_uses[at].use) g_uses[at].use = use > 100 ? 100 : use;
    }
    for (uint32_t i = 0; i < p->gpus; i++) {
        g[i].busy = 0;
        memset(g[i].eng, 0, sizeof g[i].eng);
        for (uint32_t k = 0; k < en; k++) if (e[k].luid == g[i].luid) {
            float u = e[k].use > 100 ? 100 : e[k].use;
            if (u > g[i].busy) g[i].busy = u;
            if (e[k].kind < 4 && u > g[i].eng[e[k].kind]) g[i].eng[e[k].kind] = u;
        }
    }
    for (int k = 0; k < 2; k++) {
        n = items(k ? g_shared : g_own, PDH_FMT_LARGE);
        for (DWORD i = 0; i < n; i++) for (uint32_t q = 0; q < p->gpus; q++) if (luid_in(g_items[i].szName) == g[q].luid) { if (k) g[q].shared = (uint64_t)g_items[i].FmtValue.largeValue; else g[q].used = (uint64_t)g_items[i].FmtValue.largeValue; }
    }
}
static uint32_t cards(ManGpu *g) {
    static const GUID k_factory = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } }; // IDXGIFactory1
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL;
    uint32_t n = 0;
    if (FAILED(CreateDXGIFactory1(&k_factory, (void **)&f)) || !f) return 0;
    for (UINT i = 0; n < MAN_GPUS && IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            uint64_t luid = (uint64_t)(uint32_t)d.AdapterLuid.HighPart << 32 | d.AdapterLuid.LowPart;
            bool twice = false;
            for (uint32_t k = 0; k < n; k++) twice |= g[k].luid == luid;
            if (!twice) {
                ManGpu *o = &g[n++];
                memset(o, 0, sizeof *o);
                o->luid = luid; o->all = d.DedicatedVideoMemory; o->shared_all = d.SharedSystemMemory;
                utf8(d.Description, o->name, sizeof o->name);
                for (int k = 0; k < 32; k++) {    // Its driver
                    wchar_t key[128], t[128] = L"";
                    DWORD len = sizeof t;
                    (void)swprintf_s(key, 128, L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\%04d", k);
                    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DriverDesc", RRF_RT_REG_SZ, NULL, t, &len) || wcscmp(t, d.Description) != 0) continue;
                    len = sizeof t;
                    if (!RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DriverVersion", RRF_RT_REG_SZ, NULL, t, &len)) utf8(t, o->driver, sizeof o->driver);
                    len = sizeof t;
                    if (!RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DriverDate", RRF_RT_REG_SZ, NULL, t, &len)) utf8(t, o->date, sizeof o->date);
                    break;
                }
            }
        }
        (void)IDXGIAdapter1_Release(a);
    }
    (void)IDXGIFactory1_Release(f);
    return n;
}

// ---- Disks ----

typedef struct Drive { HANDLE h; DISK_PERFORMANCE was; bool have; } Drive;
static Drive g_drives[MAN_DISKS];
static uint32_t drives(ManDisk *d) {
    uint32_t n = 0;
    for (int i = 0; i < MAN_DISKS; i++) if (g_drives[i].h) { (void)CloseHandle(g_drives[i].h); g_drives[i].h = NULL; g_drives[i].have = false; }
    for (int i = 0; i < 32 && n < MAN_DISKS; i++) {
        wchar_t path[40];
        DWORD got;
        (void)swprintf_s(path, 40, L"\\\\.\\PhysicalDrive%d", i);
        HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        ManDisk *o = &d[n];
        memset(o, 0, sizeof *o);
        o->ix = (uint32_t)i;
        DISK_GEOMETRY_EX geo = { 0 };
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geo, sizeof geo, &got, NULL)) o->size = (uint64_t)geo.DiskSize.QuadPart;
        STORAGE_PROPERTY_QUERY ask = { .PropertyId = StorageDeviceProperty };
        union { STORAGE_DEVICE_DESCRIPTOR d; uint8_t b[1024]; } u = { 0 };
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &ask, sizeof ask, &u, sizeof u, &got, NULL)) {
            if (u.d.ProductIdOffset && u.d.ProductIdOffset < 960) { (void)strncpy_s(o->name, sizeof o->name, (const char *)u.b + u.d.ProductIdOffset, _TRUNCATE); trim(o->name); }
            o->kind = u.d.BusType == BusTypeNvme ? 3 : u.d.BusType == BusTypeUsb ? 4 : 0;
        }
        ask.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek = { 0 };
        if (!o->kind && DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &ask, sizeof ask, &seek, sizeof seek, &got, NULL)) o->kind = seek.IncursSeekPenalty ? 1 : 2;
        g_drives[n++].h = h;
    }
    wchar_t home[MAX_PATH] = L"C:";
    (void)GetWindowsDirectoryW(home, MAX_PATH);
    for (wchar_t c = L'A'; c <= L'Z'; c++) {
        wchar_t path[8] = { L'\\', L'\\', L'.', L'\\', c, L':', 0 }, root[4] = { c, L':', L'\\', 0 }, page[20] = { c, L':', L'\\', L'p', L'a', L'g', L'e', L'f', L'i', L'l', L'e', L'.', L's', L'y', L's', 0 };
        STORAGE_DEVICE_NUMBER num;
        DWORD got;
        if (!(GetLogicalDrives() >> (c - L'A') & 1) || GetDriveTypeW(root) == DRIVE_REMOTE) continue;
        HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &num, sizeof num, &got, NULL) && num.DeviceType == FILE_DEVICE_DISK) for (uint32_t i = 0; i < n; i++) if (d[i].ix == num.DeviceNumber) {
            size_t len = strlen(d[i].letters);
            if (len + 4 < sizeof d[i].letters) (void)sprintf_s(d[i].letters + len, sizeof d[i].letters - len, len ? " %c:" : "%c:", (char)c);
            if (home[0] == c) d[i].system = 1;
            WIN32_FIND_DATAW fd;
            HANDLE f = FindFirstFileW(page, &fd);
            if (f != INVALID_HANDLE_VALUE) { d[i].pagefile = 1; (void)FindClose(f); }
        }
        (void)CloseHandle(h);
    }
    return n;
}
static void drives_now(ManPerf *p, ManDisk *d, double s) {
    p->busy = 0;
    for (uint32_t i = 0; i < p->disks; i++) {
        DISK_PERFORMANCE now;
        DWORD got;
        Drive *k = &g_drives[i];
        if (!DeviceIoControl(k->h, IOCTL_DISK_PERFORMANCE, NULL, 0, &now, sizeof now, &got, NULL)) { d[i].read = d[i].write = 0; d[i].busy = d[i].wait = 0; continue; }
        if (k->have && s > 0) {
            double span = (double)(now.QueryTime.QuadPart - k->was.QueryTime.QuadPart), idle = (double)(now.IdleTime.QuadPart - k->was.IdleTime.QuadPart);
            uint32_t times = now.ReadCount - k->was.ReadCount + (now.WriteCount - k->was.WriteCount);
            double took = (double)(now.ReadTime.QuadPart - k->was.ReadTime.QuadPart + now.WriteTime.QuadPart - k->was.WriteTime.QuadPart);
            double busy = span > 0 ? 100.0 * (1.0 - idle / span) : 0;
            d[i].busy = (float)(busy < 0 ? 0 : busy > 100 ? 100 : busy);
            d[i].read = (uint64_t)((double)(now.BytesRead.QuadPart - k->was.BytesRead.QuadPart) / s);
            d[i].write = (uint64_t)((double)(now.BytesWritten.QuadPart - k->was.BytesWritten.QuadPart) / s);
            d[i].wait = times ? (float)(took / times / 10000.0) : 0;
            if (d[i].busy > p->busy) p->busy = d[i].busy;
        }
        k->was = now;
        k->have = true;
    }
}

// ---- Network ----

static struct { uint64_t luid, in, out; } g_nets[MAN_NETS];
static uint32_t nets(ManNet *n) {
    ULONG size = 32768;
    uint32_t count = 0;
    IP_ADAPTER_ADDRESSES *all = malloc(size);
    if (all && GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, all, &size) == ERROR_BUFFER_OVERFLOW) { free(all); all = malloc(size); if (all && GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, all, &size)) { free(all); all = NULL; } }
    for (const IP_ADAPTER_ADDRESSES *a = all; a && count < MAN_NETS; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL) continue;
        ManNet *o = &n[count++];
        memset(o, 0, sizeof *o);
        o->luid = a->Luid.Value;
        o->wifi = a->IfType == IF_TYPE_IEEE80211;
        utf8(a->FriendlyName, o->name, sizeof o->name);
        utf8(a->Description, o->what, sizeof o->what);
        if (a->DnsSuffix) utf8(a->DnsSuffix, o->dns, sizeof o->dns);
        for (const IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
            wchar_t t[64];
            if (u->Address.lpSockaddr->sa_family == AF_INET && !o->ip4[0]) { const uint8_t *b = (const uint8_t *)&((const SOCKADDR_IN *)(const void *)u->Address.lpSockaddr)->sin_addr; (void)sprintf_s(o->ip4, sizeof o->ip4, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]); }
            if (u->Address.lpSockaddr->sa_family == AF_INET6 && !o->ip6[0]) { DWORD len = 64; if (!WSAAddressToStringW(u->Address.lpSockaddr, (DWORD)u->Address.iSockaddrLength, NULL, t, &len)) { wchar_t *pc = wcschr(t, L'%'); if (pc) *pc = 0; utf8(t, o->ip6, sizeof o->ip6); } }
        }
    }
    free(all);
    return count;
}
static void nets_now(ManPerf *p, ManNet *n, double s) {
    for (uint32_t i = 0; i < p->nets; i++) {
        MIB_IF_ROW2 r = { .InterfaceLuid.Value = n[i].luid };
        if (GetIfEntry2(&r)) { n[i].down = n[i].up = 0; continue; }
        uint32_t k = 0;
        while (k < MAN_NETS && g_nets[k].luid != n[i].luid && g_nets[k].luid) k++;
        n[i].speed = r.ReceiveLinkSpeed == (ULONG64)-1 ? 0 : r.ReceiveLinkSpeed;
        if (k == MAN_NETS) { memset(g_nets, 0, sizeof g_nets); k = 0; }
        if (g_nets[k].luid == n[i].luid && s > 0 && r.InOctets >= g_nets[k].in && r.OutOctets >= g_nets[k].out) { n[i].down = (uint64_t)((double)(r.InOctets - g_nets[k].in) / s); n[i].up = (uint64_t)((double)(r.OutOctets - g_nets[k].out) / s); }
        n[i].spare = r.InterfaceAndOperStatusFlags.HardwareInterface;
        g_nets[k].luid = n[i].luid; g_nets[k].in = r.InOctets; g_nets[k].out = r.OutOctets;
    }
}

// ---- All of it ----

typedef struct Core { LARGE_INTEGER idle, kernel, user, dpc, interrupt; ULONG count; } Core;
void man_perf_sample(ManPerf *p, ManDisk *d, ManNet *n, ManGpu *g, double s) {
    typedef LONG (NTAPI *Ask)(ULONG, void *, ULONG, ULONG *);
    static Ask ask;
    static Core was[128], now[128];
    static uint64_t idle0, all0;
    static uint32_t turn;
    if (!ask) {
        WSADATA w;
        ask = (Ask)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
        (void)WSAStartup(MAKEWORD(2, 2), &w);
        processor_parts(p);
        memory_parts(p);
        if (PdhOpenQueryW(NULL, 0, &g_query) == ERROR_SUCCESS) {
            (void)PdhAddEnglishCounterW(g_query, L"\\Processor Information(_Total)\\% Processor Performance", 0, &g_speed);
            (void)PdhAddEnglishCounterW(g_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &g_engine);
            (void)PdhAddEnglishCounterW(g_query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &g_own);
            (void)PdhAddEnglishCounterW(g_query, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &g_shared);
        }
        p->gpus = cards(g);
    }
    // What is plugged in is looked at now and then.
    if (turn % 15 == 0) { p->disks = drives(d); p->nets = nets(n); }
    turn++;
    FILETIME a, b, c;
    if (GetSystemTimes(&a, &b, &c)) {
        uint64_t idle = (uint64_t)a.dwHighDateTime << 32 | a.dwLowDateTime, all = ((uint64_t)b.dwHighDateTime << 32 | b.dwLowDateTime) + ((uint64_t)c.dwHighDateTime << 32 | c.dwLowDateTime);
        if (all > all0 && all0) p->cpu = (float)(100.0 * (1.0 - (double)(idle - idle0) / (double)(all - all0)));
        idle0 = idle; all0 = all;
    }
    ULONG got = 0;
    if (ask && ask(8, now, sizeof now, &got) >= 0) { // SystemProcessorPerformanceInformation
        for (uint32_t i = 0; i < 128 && i < got / sizeof(Core); i++) {
            double all = (double)(now[i].kernel.QuadPart + now[i].user.QuadPart - was[i].kernel.QuadPart - was[i].user.QuadPart), idle = (double)(now[i].idle.QuadPart - was[i].idle.QuadPart);
            if (s > 0) p->core[i] = all > 0 ? (float)(100.0 * (1.0 - idle / all)) : 0;
            if (p->core[i] < 0) p->core[i] = 0;
        }
        memcpy(was, now, sizeof was);
    }
    PERFORMANCE_INFORMATION m = { .cb = sizeof m };
    if (GetPerformanceInfo(&m, sizeof m)) {
        uint64_t page = m.PageSize;
        p->mem_all = m.PhysicalTotal * page; p->mem_free = m.PhysicalAvailable * page; p->mem_use = p->mem_all - p->mem_free;
        p->commit = m.CommitTotal * page; p->commit_max = m.CommitLimit * page; p->cached = m.SystemCache * page; p->paged = m.KernelPaged * page; p->nonpaged = m.KernelNonpaged * page;
    }
    p->up = GetTickCount64() / 1000;
    if (g_query && PdhCollectQueryData(g_query) == ERROR_SUCCESS) {
        PDH_FMT_COUNTERVALUE v;
        if (PdhGetFormattedCounterValue(g_speed, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, NULL, &v) == ERROR_SUCCESS) p->ghz = p->base * (float)v.doubleValue / 100.0f;
        graphics(p, g);
    }
    drives_now(p, d, s);
    nets_now(p, n, s);
}

// ---- Who uses the network ----

static struct { uint32_t pid; uint64_t bytes; } g_traffic[4096];
static SRWLOCK g_traffic_mu = SRWLOCK_INIT;
static TRACEHANDLE g_session;
static const wchar_t k_session[] = L"Aorta network";
static void WINAPI packet(EVENT_RECORD *e) {      // Microsoft-Windows-Kernel-Network: sent and received, over TCP and UDP
    USHORT id = e->EventHeader.EventDescriptor.Id;
    uint32_t v[2];
    if (id != 10 && id != 11 && id != 26 && id != 27 && id != 42 && id != 43 && id != 58 && id != 59) return;
    if (e->UserDataLength < sizeof v) return;
    memcpy(v, e->UserData, sizeof v);             // Whose it is, and how much
    AcquireSRWLockExclusive(&g_traffic_mu);
    for (uint32_t i = 0, at = v[0] / 4; i < 64; i++, at++) {
        at %= ARRAYSIZE(g_traffic);
        if (g_traffic[at].pid == v[0] || g_traffic[at].bytes == 0) { g_traffic[at].pid = v[0]; g_traffic[at].bytes += v[1]; break; }
    }
    ReleaseSRWLockExclusive(&g_traffic_mu);
}
uint64_t man_net_of(uint32_t pid) {
    uint64_t n = 0;
    AcquireSRWLockShared(&g_traffic_mu);
    for (uint32_t i = 0, at = pid / 4; i < 64; i++, at++) { at %= ARRAYSIZE(g_traffic); if (g_traffic[at].bytes == 0) break; if (g_traffic[at].pid == pid) { n = g_traffic[at].bytes; break; } }
    ReleaseSRWLockShared(&g_traffic_mu);
    return n;
}
static DWORD WINAPI listen_in(void *h) { TRACEHANDLE t = (TRACEHANDLE)(uintptr_t)h; (void)ProcessTrace(&t, 1, NULL, NULL); return 0; }
static EVENT_TRACE_PROPERTIES *session(void) {
    size_t n = sizeof(EVENT_TRACE_PROPERTIES) + sizeof k_session;
    EVENT_TRACE_PROPERTIES *p = calloc(1, n);
    if (!p) return NULL;
    p->Wnode.BufferSize = (ULONG)n; p->Wnode.Flags = WNODE_FLAG_TRACED_GUID; p->Wnode.ClientContext = 1;
    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE; p->LoggerNameOffset = sizeof *p;
    return p;
}
static void stop(void) { EVENT_TRACE_PROPERTIES *p = session(); if (p) (void)ControlTraceW(g_session, k_session, p, EVENT_TRACE_CONTROL_STOP); free(p); }
bool man_net_start(void) {
    static const GUID k_net = { 0x7dd42a49, 0x5329, 0x4832, { 0x8d, 0xfd, 0x43, 0xd9, 0x79, 0x15, 0x3a, 0x88 } };
    EVENT_TRACE_PROPERTIES *p = session();
    if (!p) return false;
    (void)ControlTraceW(0, k_session, p, EVENT_TRACE_CONTROL_STOP); // One left behind by a copy that was ended
    free(p);
    p = session();
    ULONG e = p ? StartTraceW(&g_session, k_session, p) : 1;
    free(p);
    if (e) return false;
    e = EnableTraceEx2(g_session, &k_net, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0, 0, 0, NULL);
    EVENT_TRACE_LOGFILEW f = { .LoggerName = (wchar_t *)k_session, .ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD, .EventRecordCallback = packet };
    TRACEHANDLE h = e ? INVALID_PROCESSTRACE_HANDLE : OpenTraceW(&f);
    HANDLE t = h != INVALID_PROCESSTRACE_HANDLE ? CreateThread(NULL, 0, listen_in, (void *)(uintptr_t)h, 0, NULL) : NULL;
    if (!t) { stop(); return false; }
    (void)CloseHandle(t);
    (void)atexit(stop);
    return true;
}
