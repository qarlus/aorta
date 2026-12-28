// Starting with Windows, and whose account this is.
// What stands under the registry's Run key waits for Explorer, then for its turn: Windows starts one program after the other,
// and the last of twenty comes most of a minute late. A task for the user's own logon runs at once, and needs no administrator.
// It runs even before Explorer has a taskbar, so `--logon` waits for that, see desk_win.c.
#define SECURITY_WIN32
#include "bar_win.h"
#include <taskschd.h>
#include <security.h>
#include <sddl.h>
#include <stdio.h>

#ifndef TASK                                      // Tests have a task and a value of their own.
#define TASK L"Aorta"
#define RUN_VALUE L"Aorta"
#endif

static const wchar_t k_run[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t k_allowed[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
static volatile LONG g_starts;
static SRWLOCK g_one = SRWLOCK_INIT;              // One change at a time

static bool me(wchar_t exe[MAX_PATH]) { DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH); return n && n < MAX_PATH; }

// ---- The old way, still there for when there is no Task Scheduler ----

static bool run_there(const wchar_t *exe) {
    wchar_t now[MAX_PATH + 20] = L"", want[MAX_PATH + 20];
    DWORD n = sizeof now;
    BYTE ok[16] = { 0 };
    if (RegGetValueW(HKEY_CURRENT_USER, k_run, RUN_VALUE, RRF_RT_REG_SZ, NULL, now, &n) || swprintf_s(want, MAX_PATH + 20, L"\"%s\"", exe) <= 0 || _wcsicmp(now, want)) return false;
    n = sizeof ok;                                // An odd number: switched off in the Task Manager.
    return RegGetValueW(HKEY_CURRENT_USER, k_allowed, RUN_VALUE, RRF_RT_REG_BINARY, NULL, ok, &n) != 0 || !(ok[0] & 1);
}
static void run_drop(void) {
    (void)RegDeleteKeyValueW(HKEY_CURRENT_USER, k_run, RUN_VALUE);
    (void)RegDeleteKeyValueW(HKEY_CURRENT_USER, k_allowed, RUN_VALUE);
}
static void run_put(const wchar_t *exe) {
    wchar_t want[MAX_PATH + 20];
    if (swprintf_s(want, MAX_PATH + 20, L"\"%s\"", exe) > 0) (void)RegSetKeyValueW(HKEY_CURRENT_USER, k_run, RUN_VALUE, REG_SZ, want, (DWORD)((wcslen(want) + 1) * sizeof *want));
}

// ---- The task ----

static bool in_xml(const wchar_t *from, wchar_t *out, size_t cap) {
    size_t n = 0;
    for (; *from; from++) {
        wchar_t one[2] = { *from, 0 };
        const wchar_t *put = *from == L'&' ? L"&amp;" : *from == L'<' ? L"&lt;" : *from == L'>' ? L"&gt;" : one;
        size_t len = wcslen(put);
        if (n + len >= cap) return false;
        wmemcpy(out + n, put, len);
        n += len;
    }
    out[n] = 0;
    return true;
}
static bool my_sid(wchar_t out[192]) {
    BYTE b[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD n;
    wchar_t *s = NULL;
    HANDLE t;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    bool ok = GetTokenInformation(t, TokenUser, b, sizeof b, &n) && ConvertSidToStringSidW(((TOKEN_USER *)b)->User.Sid, &s) && wcscpy_s(out, 192, s) == 0;
    if (s) (void)LocalFree(s);
    (void)CloseHandle(t);
    return ok;
}
// Priority 4 is an ordinary program's; without it a task gets less of the processor and the disk than the rest.
static const wchar_t k_xml[] =
    L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
    L"<RegistrationInfo><Description>Starts the bar when you sign in.</Description></RegistrationInfo>"
    L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>%s</UserId></LogonTrigger></Triggers>"
    L"<Principals><Principal id=\"me\"><UserId>%s</UserId><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>"
    L"<Settings><MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries><StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
    L"<IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>"
    L"<ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>4</Priority></Settings>"
    L"<Actions Context=\"me\"><Exec><Command>%s</Command><Arguments>--logon</Arguments></Exec></Actions></Task>";

typedef enum { ASK, PUT, DROP } What;
// ASK: is there a task that starts this very program, and is it switched on?
static bool task(What what, const wchar_t *exe) {
    ITaskService *s = NULL;
    ITaskFolder *f = NULL;
    IRegisteredTask *t = NULL;
    VARIANT none = { .vt = VT_EMPTY };
    bool ok = false;
    BSTR name = SysAllocString(TASK), root = SysAllocString(L"\\"), xml = NULL;
    if (FAILED(CoCreateInstance(&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskService, (void **)&s))) goto done;
    if (FAILED(ITaskService_Connect(s, none, none, none, none)) || FAILED(ITaskService_GetFolder(s, root, &f))) goto done;
    if (what == DROP) ok = SUCCEEDED(ITaskFolder_DeleteTask(f, name, 0));
    else if (what == PUT) {
        wchar_t path[MAX_PATH * 5], sid[192], all[ARRAYSIZE(k_xml) + MAX_PATH * 5 + 400];
        if (!in_xml(exe, path, ARRAYSIZE(path)) || !my_sid(sid) || swprintf_s(all, ARRAYSIZE(all), k_xml, sid, sid, path) <= 0) goto done;
        xml = SysAllocString(all);
        ok = SUCCEEDED(ITaskFolder_RegisterTask(f, name, xml, TASK_CREATE_OR_UPDATE, none, none, TASK_LOGON_INTERACTIVE_TOKEN, none, &t));
    } else if (SUCCEEDED(ITaskFolder_GetTask(f, name, &t))) {
        VARIANT_BOOL on = VARIANT_FALSE;
        wchar_t path[MAX_PATH * 5], want[MAX_PATH * 5 + 20];
        ok = SUCCEEDED(IRegisteredTask_get_Enabled(t, &on)) && on && SUCCEEDED(IRegisteredTask_get_Xml(t, &xml)) && in_xml(exe, path, ARRAYSIZE(path))
            && swprintf_s(want, ARRAYSIZE(want), L"<Command>%s</Command>", path) > 0 && wcsstr(xml, want) != NULL;
    }
done:
    if (t) (void)IRegisteredTask_Release(t);
    if (f) (void)ITaskFolder_Release(f);
    if (s) (void)ITaskService_Release(s);
    SysFreeString(name);
    SysFreeString(root);
    SysFreeString(xml);
    return ok;
}

// `arg`: 0 looks how it is, and moves an entry of an older Aorta over. 1 switches it off, 2 on.
static DWORD WINAPI work(void *arg) {
    size_t what = (size_t)arg;
    wchar_t exe[MAX_PATH];
    if (!me(exe) || FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) return 1;
    AcquireSRWLockExclusive(&g_one);
    if (what == 0) what = run_there(exe) ? 2 : task(ASK, exe) ? 3 : 0;
    if (what == 1) { (void)task(DROP, exe); run_drop(); }
    if (what == 2) { if (task(PUT, exe)) run_drop(); else run_put(exe); }
    (void)InterlockedExchange(&g_starts, what >= 2);
    ReleaseSRWLockExclusive(&g_one);
    CoUninitialize();
    return 0;
}
static void on_its_own(size_t what) {
    HANDLE t = CreateThread(NULL, 256 * 1024, work, (void *)what, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (t) (void)CloseHandle(t);
}
void bar_starts_look(void) { on_its_own(0); }
uint32_t bar_starts(void) { return g_starts != 0; }
void bar_set_starts(uint32_t on) { on_its_own(on ? 2 : 1); }

// ---- The account ----

// The name Windows shows for the user, or the one they sign in with.
size_t bar_who(uint8_t *out, size_t cap) {
    wchar_t w[256] = L"";
    ULONG n = ARRAYSIZE(w);
    if (!GetUserNameExW(NameDisplay, w, &n) || !w[0]) {
        DWORD len = GetEnvironmentVariableW(L"USERNAME", w, ARRAYSIZE(w));
        if (len == 0 || len >= ARRAYSIZE(w)) return 0;
    }
    int got = WideCharToMultiByte(CP_UTF8, 0, w, -1, (char *)out, (int)cap, NULL, NULL);
    return got > 0 ? (size_t)got - 1 : 0;
}
