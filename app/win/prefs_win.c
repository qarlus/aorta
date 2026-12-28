// The bar's settings: `name = number` lines in settings.txt, so they can be read and changed without the bar.
#include "bar_win.h"
#include <stdio.h>

// In the order of BAR_PREFS in bar_win.h.
static const struct { const char *name; uint32_t at_first, most; } k_prefs[P_N] = {
    [P_BOTTOM] = { "bar_at_bottom", 0, 1 }, [P_REPLACE] = { "hide_windows_taskbar", 1, 1 }, [P_ROOM] = { "keep_windows_clear", 1, 1 },
    [P_HIDE] = { "hide_bar", 0, 2 }, [P_WIN] = { "windows_key", 1, 1 }, [P_KEYS] = { "shortcuts", 1, 1 },
    [P_MIDDLE] = { "middle_click_closes", 0, 1 }, [P_MUSIC] = { "show_music", 1, 1 }, [P_TRAY] = { "show_tray", 1, 1 },
    [P_CONTROLS] = { "show_controls", 1, 1 }, [P_BELL] = { "show_bell", 1, 1 }, [P_ICONS] = { "tray_icons", 3, 8 },
    [P_H12] = { "clock_12_hours", 0, 1 }, [P_SECONDS] = { "clock_seconds", 0, 1 }, [P_DATE] = { "show_date", 1, 1 },
    [P_SUNDAY] = { "week_starts_sunday", 0, 1 }, [P_ACCENT] = { "accent", 0, 5 }, [P_SHADE] = { "background", 0, 3 },
    [P_FOCUS] = { "focus_minutes", 25, 180 }, [P_CLIPS] = { "clipboard_history", 1, 1 }, [P_PEEK] = { "window_previews", 1, 1 },
    [P_CENTER] = { "clock_in_the_middle", 1, 1 }, [P_FAR] = { "show_servers", 1, 1 },
};
static volatile LONG g_prefs[P_N];
static SRWLOCK g_file = SRWLOCK_INIT;

static void load(void) {
    wchar_t path[MAX_PATH + 40];
    static char t[8192];
    DWORD n = 0;
    for (int i = 0; i < P_N; i++) g_prefs[i] = (LONG)k_prefs[i].at_first;
    if (!bar_data_path(L"settings.txt", path, false)) return;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    if (!ReadFile(f, t, sizeof t - 1, &n, NULL)) n = 0;
    (void)CloseHandle(f);
    t[n] = 0;
    char *rest = NULL;
    for (char *l = strtok_s(t, "\r\n", &rest); l; l = strtok_s(NULL, "\r\n", &rest)) {
        char name[40];
        unsigned v;
        if (sscanf_s(l, " %39[a-z_0-9] = %u", name, (unsigned)sizeof name, &v) != 2) continue;
        for (int i = 0; i < P_N; i++) if (strcmp(name, k_prefs[i].name) == 0 && v <= k_prefs[i].most) g_prefs[i] = (LONG)v;
    }
    if (g_prefs[P_FOCUS] < 1) g_prefs[P_FOCUS] = (LONG)k_prefs[P_FOCUS].at_first;
}
static BOOL CALLBACK once(INIT_ONCE *o, void *a, void **b) { (void)o; (void)a; (void)b; load(); return TRUE; }
static void ready(void) {
    static INIT_ONCE o = INIT_ONCE_STATIC_INIT;
    (void)InitOnceExecuteOnce(&o, once, NULL, NULL);
}

uint32_t bar_pref(uint32_t i) { ready(); return i < P_N ? (uint32_t)g_prefs[i] : 0; }
void bar_set_pref(uint32_t i, uint32_t v) {
    wchar_t path[MAX_PATH + 40];
    char t[1024];
    int n = 0;
    ready();
    if (i >= P_N || v > k_prefs[i].most || (uint32_t)InterlockedExchange(&g_prefs[i], (LONG)v) == v) return;
    AcquireSRWLockExclusive(&g_file);
    for (int k = 0; k < P_N; k++) n += sprintf_s(t + n, sizeof t - (size_t)n, "%s = %ld\r\n", k_prefs[k].name, g_prefs[k]);
    if (bar_data_path(L"settings.txt", path, true)) bar_write(path, t, (size_t)n);
    ReleaseSRWLockExclusive(&g_file);
    bar_desk_prefs();
    if (i == P_CLIPS) bar_clips_prefs();
    if (i == P_FAR) bar_far_news();
    bar_changed();
}
uint32_t bar_bottom(void) { return bar_pref(P_BOTTOM); }
