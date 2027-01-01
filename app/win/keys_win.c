// The keys the bar answers instead of Windows. The hook has a thread to itself: whatever the rest of the bar does,
// typing stays immediate. It looks at which key it is and forgets it; nothing is kept or written down.
// The rules, and what Windows does when it sees only half of a shortcut, come from Smooth (GPL-3.0): crates/platform/src/keys.rs.
#include "bar_win.h"

#define OURS ((ULONG_PTR)0x414f5254)
static volatile LONG g_key;
static bool g_dial;                               // The volume keys are ours only for a headset Windows can't turn.
static bool g_clips;                              // Win+V is ours only while there is a history to show.
static HANDLE g_thread;
static DWORD g_id;

// win: held. used: Windows saw another key with it. kept: we took one, so Windows thinks Win was pressed alone.
// with: Ctrl, Alt or Shift was held too, so letting go doesn't mean Start.
static struct { bool win, seen, used, kept, with, by_hand, alt, shift, picking; DWORD at, alt_at; bool down[256], eaten[256]; } g;

typedef struct { bool swallow, mask; LONG key; int turn; uint32_t go, shot; } Verdict; // go: for Alt+Tab, as below; shot: SHOT_SCREEN and so on

enum { GO_START = 1, GO_BACK, GO_KEY, GO_LETGO };
static bool g_switch;                             // Alt+Tab is ours. Only looked up when it is pressed.

static bool g_tasks;                              // Ctrl+Shift+Esc is ours.
static uint32_t g_shot;                           // Print Screen is ours: 1 for the whole screen, 2 to pick an area; with Ctrl the other one.
static bool g_f11;                                // Ctrl+F11 picks an area, too.
static bool ctrl(void) { return g.down[VK_LCONTROL] || g.down[VK_RCONTROL]; }
static bool held(int vk) { return GetAsyncKeyState(vk) < 0; }
static bool modifier(DWORD vk) { return (vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU; }

// Some releases never arrive: after Win+L they go to the lock screen, and a program running as administrator keeps its
// keys to itself. Without this the letters typed next would be taken for shortcuts.
static void agree(DWORD vk, DWORD now) {
    if (modifier(vk)) return;                     // These change with this very event.
    if (g.win && vk != VK_LWIN && vk != VK_RWIN) {
        if (held(VK_LWIN) || held(VK_RWIN)) g.seen = true;
        else if (g.seen || g.used || now - g.at >= 2000) {
            g.used = true;
            g.win = g.seen = g.down[VK_LWIN] = g.down[VK_RWIN] = false;
        }
    }
    // Just after it went down, Windows itself may not know of it yet.
    g.alt = g.alt && (held(VK_MENU) || now - g.alt_at < 200);
    g.shift = g.shift && held(VK_SHIFT);
    if (!held(VK_CONTROL)) g.down[VK_LCONTROL] = g.down[VK_RCONTROL] = false;
}
static Verdict decide(DWORD vk, bool down, bool was, bool win, bool more, DWORD now) {
    Verdict no = { 0 };
    if (vk == VK_LWIN || vk == VK_RWIN) {
        if (down) {
            if (!was && !g.win) {
                g.win = true;
                g.seen = g.used = g.kept = false;
                g.with = g.alt || g.shift || ctrl();
                g.at = now;
            }
        } else if (!g.down[VK_LWIN] && !g.down[VK_RWIN]) {
            bool active = g.win;
            g.win = g.seen = false;
            if (active && !g.used && (win || g.kept)) return (Verdict){ .mask = true, .key = win && !g.kept && !g.with ? KEY_START : 0 };
        }
        return no;
    }
    if (vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU) {
        if (down && !g.alt) g.alt_at = now;
        g.alt = down;
        g.used |= g.win;
        return (Verdict){ .go = !down && g.picking ? GO_LETGO : 0 }; // Windows hears of it as well.
    }
    if (vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_SHIFT) { g.shift = down; g.with |= g.win && down; return no; }
    if (vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_CONTROL) { g.used |= g.win && down; return no; }
    // While the windows are on screen the keys are about them, but for those of the sound and the music.
    if (g.picking && !(vk >= VK_VOLUME_MUTE && vk <= VK_MEDIA_PLAY_PAUSE)) return (Verdict){ .swallow = true, .go = down ? GO_KEY : 0 };
    // The mask is for the program in front: Alt pressed and let go alone would open its menu.
    if (vk == VK_TAB && down && !was && g_switch && g.alt && !g.win && !ctrl()) return (Verdict){ .swallow = true, .mask = true, .go = g.shift ? GO_BACK : GO_START };
    if (g_dial && !g.win && (vk == VK_VOLUME_UP || vk == VK_VOLUME_DOWN)) return (Verdict){ .swallow = true, .turn = !down ? 0 : vk == VK_VOLUME_UP ? 1 : -1 };
    // Ctrl+Esc is the other way to Start; Ctrl+Shift+Esc is the task manager, below.
    if (win && vk == VK_ESCAPE && !g.win && !g.alt && !g.shift && ctrl()) return (Verdict){ .swallow = true, .key = down && !was ? KEY_START : 0 };
    if (g_tasks && vk == VK_ESCAPE && !g.win && !g.alt && g.shift && ctrl()) return (Verdict){ .swallow = true, .mask = down && !was, .key = down && !was ? KEY_TASKS : 0 };
    if (g_shot && !g.win) {
        uint32_t shot = 0;
        if (vk == VK_SNAPSHOT && !g.shift) shot = g.alt ? SHOT_WINDOW : (g_shot == 2) != ctrl() ? SHOT_AREA : SHOT_SCREEN;
        else if (vk == VK_F11 && g_f11 && ctrl() && !g.alt && !g.shift) shot = SHOT_AREA;
        // Without another key in between, letting go of Alt would open the menu of the window in front.
        if (shot) return (Verdict){ .swallow = true, .mask = down && !was && g.alt, .shot = down && !was ? shot : 0 };
    }
    if (!g.win) return no;
    if (g_shot && vk == 'S' && g.shift && !g.alt && !ctrl()) {
        g.kept = true;
        return (Verdict){ .swallow = true, .mask = down && !was, .shot = down && !was ? SHOT_AREA : 0 };
    }
    if (more && !g.alt && !ctrl()) {
        LONG k = 0;
        if (vk >= '1' && vk <= '9') k = (g.shift ? KEY_NEW : KEY_APP) + (LONG)(vk - '1');
        else if (g.shift) k = 0;
        else if (vk == 'A') k = KEY_CONTROLS;
        else if (vk == 'N') k = KEY_NOTES;
        else if (vk == 'B') k = KEY_TRAY;
        else if (vk == 'V' && g_clips) k = KEY_CLIPS;
        else if (vk == 'S' || vk == 'Q') k = KEY_START;
        if (k) {
            g.kept = true;
            // Masked at once: under load the release of Win may get to Windows without us.
            return (Verdict){ .swallow = true, .mask = down && !was, .key = down && !was ? k : 0 };
        }
    }
    if (down) g.used = true;
    return no;
}
// A release has to go where the press went. If Windows saw one and not the other, the key would stay down for every program.
static Verdict step(DWORD vk, bool down, bool injected, bool win, bool more, DWORD now) {
    if (vk == VK_LWIN || vk == VK_RWIN) {
        // Who holds Win back for a moment sends it again while the finger is still on it.
        if (injected && ((g.win && g.by_hand) || (!down && !g.down[vk]))) return (Verdict){ 0 };
        if (down && !g.win) g.by_hand = !injected;
    }
    bool was = g.down[vk];
    g.down[vk] = down;
    Verdict v = decide(vk, down, was, win, more, now);
    if (!down) { v.swallow = g.eaten[vk]; g.eaten[vk] = false; }
    else if (!v.swallow) g.eaten[vk] = false;
    else if (!was) g.eaten[vk] = true;
    return v;
}

#ifndef KEYS_TEST
// A key without a meaning in between, so that letting go of Win doesn't count as pressing it alone.
static void mask(void) {
    INPUT i[2] = { { .type = INPUT_KEYBOARD, .ki = { .wVk = 0xE8, .dwExtraInfo = OURS } }, { .type = INPUT_KEYBOARD, .ki = { .wVk = 0xE8, .dwFlags = KEYEVENTF_KEYUP, .dwExtraInfo = OURS } } };
    (void)SendInput(2, i, sizeof *i);
}
static LRESULT CALLBACK hook(int code, WPARAM w, LPARAM l) {
    const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)l;
    if (code == HC_ACTION && k->dwExtraInfo != OURS && k->vkCode < 256) {
        agree(k->vkCode, k->time);
        g_clips = bar_pref(P_CLIPS) != 0;
        g_tasks = bar_pref(P_TASKS) != 0;
        g_shot = bar_shots_ready() ? bar_pref(P_SHOT) : 0;
        g_f11 = bar_pref(P_F11) != 0;
        float loud;
        g_dial = bar_dial_volume(&loud);
        g.picking = bar_switching();
        g_switch = k->vkCode == VK_TAB && g.alt && !g.picking && bar_switch_ready();
        bool again = g.down[k->vkCode];
        Verdict v = step(k->vkCode, w == WM_KEYDOWN || w == WM_SYSKEYDOWN, (k->flags & LLKHF_INJECTED) != 0, bar_pref(P_WIN) != 0, bar_pref(P_KEYS) != 0, k->time);
        if (v.mask) mask();
        if (v.go == GO_START || v.go == GO_BACK) bar_switch_start(v.go == GO_BACK);
        else if (v.go == GO_KEY) bar_switch_press(k->vkCode, k->scanCode, (g.shift ? PRESS_SHIFT : 0) | (GetKeyState(VK_CAPITAL) & 1 ? PRESS_CAPS : 0) | (again ? PRESS_AGAIN : 0));
        else if (v.go == GO_LETGO) bar_switch_letgo();
        if (v.shot) bar_shot(v.shot);
        if (v.key) { (void)InterlockedExchange(&g_key, v.key); bar_changed(); }
        if (v.turn && bar_dial_step(v.turn)) { bar_sound_news(); if (v.turn > 0) bar_set_mute(0); }
        if (v.swallow) return 1;
    }
    return CallNextHookEx(NULL, code, w, l);
}
static DWORD WINAPI run(void *arg) {
    MSG m;
    (void)PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE); // So that it can be told to stop
    (void)SetEvent((HANDLE)arg);
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    memset(&g, 0, sizeof g);
    HHOOK h = SetWindowsHookExW(WH_KEYBOARD_LL, hook, GetModuleHandleW(NULL), 0);
    while (GetMessageW(&m, NULL, 0, 0) > 0) (void)DispatchMessageW(&m);
    if (h) (void)UnhookWindowsHookEx(h);
    return 0;
}
// Always from the same thread.
void bar_keys(bool on) {
    if (on == (g_thread != NULL)) return;
    if (!on) {
        (void)PostThreadMessageW(g_id, WM_QUIT, 0, 0);
        (void)WaitForSingleObject(g_thread, 1000);
        (void)CloseHandle(g_thread);
        g_thread = NULL;
        return;
    }
    HANDLE up = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!up) return;
    g_thread = CreateThread(NULL, 64 * 1024, run, up, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_id);
    if (g_thread) (void)WaitForSingleObject(up, 2000);
    (void)CloseHandle(up);
}
uint32_t bar_key(void) { return g_key ? (uint32_t)InterlockedExchange(&g_key, 0) : 0; }
#endif
