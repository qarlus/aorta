// What the bar's C side offers its Blood side. Everything here may be called from the UI thread.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <stdint.h>
#include <stdbool.h>

// A test has its files in a folder of its own, and leaves the user's things alone.
static inline bool bar_testing(void) { return GetEnvironmentVariableW(L"AORTA_DATA", NULL, 0) != 0; }
// The clock as Windows counts it, in tenths of a microsecond, and as the web does, in seconds since 1970.
static inline uint64_t bar_now(void) { FILETIME t; GetSystemTimeAsFileTime(&t); return (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime; }
static inline int64_t bar_now_s(void) { return (int64_t)(bar_now() / 10000000) - 11644473600; }

// Same layout as `aorta.Status`.
typedef struct BarStatus {
    float    volume;                              // 0 to 1
    uint32_t has_sound, muted, fixed;                // fixed: only the device itself can change its volume
    uint32_t online, wireless, bars;              // bars: 0 to 4
    uint32_t has_media, playing, can_prev, can_next;
    uint32_t cover_rev;                           // 0: no cover
    uint32_t tray_rev;
    uint32_t apps_rev;                            // Programs playing sound, only while someone asked for them
    uint32_t can_seek;
} BarStatus;

typedef struct BarApp { uint32_t id, active; float volume; uint32_t muted, side; char name[64]; } BarApp;
// Same layout as `aorta.Out`: something sound can come out of. form: what Windows takes it for, 3 and 5 are worn on the head, 9 is a screen.
typedef struct BarOut { uint32_t id, used, form; char maker[128], part[128]; } BarOut;
bool bar_out_look(void *enumerator);
bool bar_out_use(void *enumerator, uint32_t id);
typedef struct BarIcon { uint32_t id, rev, w, h, tail; } BarIcon;   // tail: it is Tailscale's

void bar_changed(void);                           // Wake the UI thread: something above is new.
void bar_tray_start(void);
void bar_tidy(void);
void bar_front_start(void);
uint32_t bar_tray_rev(void);

// Same layout as `aorta.TaskInfo`: an app with a button in the bar.
typedef struct BarTask { uint32_t id, side, windows, pinned, active, asks; char name[96]; } BarTask;
void bar_apps_start(void);
bool bar_data_path(const wchar_t *file, wchar_t out[MAX_PATH + 40], bool make);
void bar_write(const wchar_t *path, const void *text, size_t len);
void bar_open(const wchar_t *what, bool link);
void bar_link(const uint8_t *text, size_t len);   // The same for the user's browser or another program; in a test it is only written down.
void bar_write_down(const char *what);            // A line in the log about ends that weren't meant to be
void bar_ended_start(void);
bool bar_only_name(wchar_t out[64]);              // "Local\\Aorta-" and a number that belongs to the data folder
void bar_command_line(void);
void bar_orders_start(void);
size_t aorta_order_alone(const uint8_t *words, size_t words_n, uint8_t *out, size_t cap);
size_t aorta_mcp_words(const uint8_t *line, size_t line_n, uint8_t *out, size_t cap);
size_t aorta_mcp_answer(const uint8_t *line, size_t line_n, uint32_t code, const uint8_t *said, size_t said_n, uint8_t *out, size_t cap);
void bar_name_of(const wchar_t *id, char *out, int cap);
uint8_t *bar_icon_of(const wchar_t *id, uint32_t *side);

bool bar_noted(const char *how, const uint8_t *what, size_t len);

// Same layout as `aorta.Toast`: what is in a notification, from its XML. See toast.blood.
typedef struct BarToast {
    uint32_t flags, open, count, how[3];
    char title[128], body[256], hint[64], labels[3][40], field[128], send[1024], launch[1024], args[3][1024], picture[520];
    uint32_t round;
} BarToast;
enum { T_CALL = 1, T_STAYS = 2, T_REPLY = 4 };
enum { A_APP = 1, A_LINK };
void aorta_toast(const uint8_t *xml, size_t len, BarToast *out);
// Same layout as `aorta.NoteInfo`: a notification. minutes: how long ago it came. flags: T_CALL and so on.
typedef struct BarNote { uint32_t id, side, minutes, flags, count; char app[64], title[128], body[256], hint[64], labels[3][40]; } BarNote;
void bar_notes_start(void);
bool bar_notes_there(void);                       // Windows lets us read them
bool bar_ear(const wchar_t *app, GUID *out);      // Who hears about its notifications, and telling them: ears_win.c
bool bar_ear_tell(const GUID *class, const wchar_t *app, const wchar_t *args, const wchar_t *field, const wchar_t *text);
void bar_hush(bool want);                         // Windows' own pop-ups, see hush_win.c
void bar_hush_back(void);
bool bar_hush_noted(void);
bool bar_hushed(void);
void bar_voice_start(void);
void bar_voice_prefs(void);
void bar_voice_app(const wchar_t *path, wchar_t out[80]); // The id of the Discord at `path`, or nothing
// Same layout as `aorta.Call` and `aorta.Told`, see discord.blood.
typedef struct BarPerson { uint32_t quiet, talks; char id[24], name[48], face[48]; } BarPerson;
typedef struct BarCall { uint32_t step, known, inside, mute, deaf, n, more; char channel[24], me[24], name[72], place[72], code[128]; BarPerson people[24]; } BarCall;
typedef struct BarTold { char channel[24], title[128], body[256], who[24], face[48]; } BarTold;
size_t aorta_discord_say(uint32_t what, const uint8_t *t, size_t t_n, uint8_t *out, size_t cap);
size_t aorta_discord_heard(const uint8_t *text, size_t text_n, BarCall *c, BarTold *told, uint8_t *out, size_t cap);
size_t aorta_discord_form(uint32_t first, const uint8_t *id, size_t id_n, const uint8_t *secret, size_t secret_n, const uint8_t *what, size_t what_n, uint8_t *out, size_t cap);
uint32_t aorta_discord_token(const uint8_t *text, size_t text_n, int64_t now, int64_t *until, uint8_t *token, size_t token_n, uint8_t *again, size_t again_n);
void bar_discord_start(void);
void bar_discord_news(void);                      // Something of what is shown of Discord is new
void bar_faces_from(const char *site);            // Where the pictures come from, in a test
void bar_circle(uint8_t *px, uint32_t side);      // Cuts a circle out of a square
uint8_t *bar_square(const uint8_t *file, size_t len, uint32_t side); // The middle of a picture file as RGBA, to be freed; COM has to be there
uint32_t bar_discord_inside(uint64_t *since, wchar_t app[80]); // 0 Discord doesn't say, 1 not in voice, 2 in voice, since when at least; with 1, when they left, or 0
void bar_discord_where(void);
int bar_web(const char *method, const char *url, const char *head, const char *body, char **answer, size_t *len); // The number of the answer, 0 for none; the answer is to be freed
void bar_desk_start(void);
void bar_starts_look(void);
uint32_t bar_bottom(void);

// The settings, see settings.blood. Same order as the P_ constants in settings.blood.
enum { P_BOTTOM, P_REPLACE, P_ROOM, P_HIDE, P_WIN, P_KEYS, P_MIDDLE, P_MUSIC, P_TRAY, P_CONTROLS, P_BELL, P_ICONS, P_H12, P_SECONDS, P_DATE, P_SUNDAY, P_ACCENT, P_SHADE, P_FOCUS, P_CLIPS, P_PEEK, P_CENTER, P_FAR, P_HOME, P_SIZE, P_NEWS, P_DRIVES, P_UPDATES, P_AI, P_CODEX, P_CLAUDE, P_AGY, P_VIBE, P_GROK, P_GO, P_T3, P_AI_EACH, P_WEATHER, P_UNITS, P_RECENT, P_VOICE, P_ALWAYS, P_TALK, P_SWITCH, P_TASKS, P_SHOT, P_F11, P_THEME, P_POPUPS, P_VAULT, P_BITWARDEN, P_PROTON, P_VAULT_LOCK, P_VAULT_HOW, P_SECRETS, P_MENUS, P_GIT, P_START_W, P_START_H, P_TOLD, P_RAN, P_N };
uint32_t bar_pref(uint32_t i);
int bar_room(void);                               // Points from the edge that belong to the bar.
void bar_desk_prefs(void);                        // Settings have changed: put the bar and the taskbar where they say.

// What `bar_key` hands over. Same numbers as in on.blood.
enum { KEY_START = 1, KEY_CONTROLS, KEY_NOTES, KEY_TRAY, KEY_CLIPS, KEY_TASKS, KEY_APP = 10, KEY_NEW = 20 };
void bar_keys(bool on);

// The colours, see look_win.c, 0xRRGGBB.
bool bar_is_light(void);
uint32_t bar_accent(void);
uint32_t bar_base(void);                          // What the panels are made of

// Screenshots, see shots_win.c: which, for `bar_shot`, and what to do with one, for `bar_shot_do`. Same numbers as in shots.blood.
enum { SHOT_SCREEN = 1, SHOT_AREA, SHOT_WINDOW, SHOT_SOON };
enum { SHOT_COPY, SHOT_OPEN, SHOT_EDIT, SHOT_FOLDER, SHOT_DELETE, SHOT_FORGET, SHOT_SAVE };
// Same layout as `aorta.ShotInfo`. big_w, big_h: of its picture for the bar, `dots` pixels to a point.
typedef struct BarShot { uint32_t id, w, h, big_w, big_h, saved, minutes; float dots; } BarShot;
void bar_shots_start(void);
bool bar_shots_ready(void);
void bar_shot(uint32_t what);
// Something from the clipboard for the card, or for the pointer to have when `ui` is the thread of the bar. files: with a zero
// after each and one at the end, or NULL and then the picture itself. `bar_look` frees it all.
typedef struct BarLook { uint32_t clip; DWORD ui; FILETIME at; wchar_t *files; uint8_t *png; size_t len; } BarLook;
#define BAR_SHOT_FORMAT L"Aorta screenshot"      // On the clipboard beside one of ours: where its file is
void bar_look(BarLook *l);
bool bar_drag_begin(void);
void bar_clip_give(const uint8_t *png, size_t len, const wchar_t *path); // In a test, instead of the clipboard

// Alt+Tab. While it is open every key goes to `bar_switch_press`, and how it was pressed.
enum { PRESS_SHIFT = 1, PRESS_CAPS = 2, PRESS_AGAIN = 4 };
void bar_switch_prefs(bool on);
bool bar_switch_ready(void);
bool bar_switching(void);
void bar_switch_start(bool back);
void bar_switch_press(DWORD vk, DWORD scan, uint32_t how);
void bar_switch_letgo(void);
bool bar_has_button(HWND h);                      // Whether a window belongs in the bar, and so in Alt+Tab
// What the windows we paint by hand share (draw_win.c)
typedef struct BarSheet { HDC dc; HBITMAP bitmap; HGDIOBJ old; uint32_t *px; int w, h; } BarSheet;
typedef struct BarInk { uint32_t ground, card, on, over, strong, plain, faint, rim; } BarInk; // 0xRRGGBB, or 0xAARRGGBB for a box
bool bar_sheet(BarSheet *s, int w, int h);        // Of that size; what was on it stays if it has it already.
void bar_sheet_off(BarSheet *s);
void bar_sheet_to(const BarSheet *s, HDC to);
void bar_sheet_paint(const BarSheet *s, HWND h);  // In answer to WM_PAINT
BarInk bar_ink(void);
void bar_ground(BarSheet *s, int x, int y);      // All of it: glass if the panels are, for a window at that place on the screen
void bar_cross(BarSheet *s, HFONT signs, RECT r, int radius, bool hot, uint32_t ink);
void bar_box(BarSheet *s, RECT r, int radius, uint32_t c);
void bar_ring(BarSheet *s, RECT r, int radius, int line, uint32_t c);
void bar_draw_icon(BarSheet *s, const uint8_t *from, uint32_t side, int x, int y, int to);
HFONT bar_font(int high, int weight, bool signs);
void bar_words(BarSheet *s, HFONT f, const wchar_t *t, RECT r, uint32_t c, UINT how);
void bar_edge(HWND h, bool fresh);
void bar_title(const char *title, const char *app, wchar_t *out, int cap);
bool bar_picture(HWND me, HWND of, HANDLE *pic, RECT r);
// The right-click menus of the desktop and File Explorer (menus_win.c), and what one looks like (menu_win.c). From MENU_OURS on
// the numbers aren't those of programs.
enum { MENU_OURS = 0x7000, MENU_VIEW = 0x7100, MENU_SORT = 0x7120, MENU_REFRESH = 0x7140, MENU_PASTE };
void bar_menus(bool on);
void bar_menus_hue(void);
void bar_menus_run(const wchar_t *line);
void bar_hue_tell(uint32_t light, uint32_t accent, uint32_t base);
uint32_t bar_menu_pick(HMENU menu, void *cm, POINT at, volatile LONG *last, LONG turn); // cm: the IContextMenu it is of, if any
bool bar_menu_open(void);
void bar_menu_close(void);
bool bar_menu_over(POINT p);
bool bar_menu_key(UINT vk, bool down);
uint8_t *bar_window_icon(HWND h, uint32_t *side, char name[96]); // The icon of its app, to be freed, and the name
uint8_t *bar_window_big_icon(HWND h, uint32_t want, uint32_t *side); // From a thread with COM
void aorta_switch_grid(uint64_t n, float wide, float high, float *out, size_t four);
uint64_t aorta_switch_walk(uint64_t n, uint64_t cols, uint64_t at, uint32_t way);
uint64_t aorta_switch_top(uint64_t rows, uint64_t room, uint64_t at, uint64_t top);
void aorta_window_part(float w, float h, float wide, float high, float *out, size_t four);
uint64_t aorta_switch_title(const uint8_t *title, size_t title_n, const uint8_t *app, size_t app_n, uint8_t *out, size_t cap);
uint32_t aorta_window_meant(const uint8_t *typed, size_t typed_n, const uint8_t *title, size_t title_n, const uint8_t *app, size_t app_n);

// The bar out of sight: `bar_slide` says how far, 0 to 1. A panel, or a program that fills the screen, decides too.
float bar_slide(void);
int bar_lift(void);                               // Pixels of Windows taskbar between the bar and the edge
void bar_come(void);
bool bar_panel_open(void);
bool bar_under(void);

// Same layout as `aorta.ClipInfo`: something that was copied. kind: 1 text, 2 files, 3 a picture.
typedef struct BarClip { uint32_t id, kind, pinned, side, minutes; char text[176]; } BarClip;
void bar_clips_start(void);
void bar_clips_prefs(void);

// The pictures of an app's windows below its button.
HWND bar_window(void);
void bar_hold(bool on);                          // While on, an open panel stays although something of Windows is in front
HWND bar_task_window(uint32_t id, uint64_t i, uint32_t *count);
void bar_show_window(HWND h);
bool bar_peeking(void);

// Same layout as `aorta.NetInfo`: the radios (0 there is none, 1 off, 2 on), and whether Windows hides the networks.
typedef struct BarNet { uint32_t wifi, blue, scanning, blocked, up, rev; } BarNet;   // up: on some network while they are hidden
// Same layout as `aorta.NearInfo`: a Wi-Fi network. lock: 0 open, 1 a password, 2 more than that. state: 1 busy, 2 failed.
typedef struct BarNear { uint32_t id, bars, lock, known, connected, state; char name[36]; } BarNear;
// Same layout as `aorta.BlueInfo`: a paired Bluetooth device. battery: 101 for unknown. sound: Windows can connect it.
typedef struct BarBlue { uint32_t id, kind, connected, battery, sound, state; char name[96]; } BarBlue;
// Same layout as `aorta.FarInfo`. tail: 0 there is no Tailscale, 1 off, 2 no answer, 3 signed out, 4 on. busy: it is being
// switched. there: servers online. rents: boxd is on this PC. boxd: 0 not asked yet, 1 missing, 2 signed out, 3 no answer, 4 it told.
typedef struct BarFar { uint32_t tail, busy, there, rents, boxd, rev; } BarFar;
// Same layout as `aorta.FarRow`: another computer. online: 0 no, 1 yes, 2 nobody knows. ago: minutes since it was, or 0.
// kind: 1 Windows, 2 Mac, 3 Linux, 4 a phone; of a boxd machine 0 running, 1 standby, 2 asleep, 3 stopped, 4 something else.
typedef struct BarFarRow { uint32_t id, online, ago, slow, kind, ready, site; char name[72], more[72], user[40]; } BarFarRow;
void bar_far_news(void);
uint32_t bar_far_servers(char (*out)[72], uint32_t cap); // Addresses in the Tailscale network where T3 Code's port is open. Takes a moment.
void bar_copy(const uint8_t *text, size_t len);
void bar_copy_secret(const uint8_t *text, size_t len); // Goes from the clipboard after half a minute, and into no history
void bar_secret_gone(void);
void bar_secret_end(void);
// Password managers, see vault_win.c. Same layout as `aorta.VaultInfo` and `aorta.Kept`.
typedef struct BarVault { uint32_t state[3], there, busy, say, rev, saved; } BarVault;
typedef struct BarKept { uint32_t id, site, code, again, kind; char name[96], user[96], key[200], of[96]; } BarKept;
// A project of Secrets Manager, a folder of Bitwarden or a vault of Proton Pass. Same layout as `aorta.Shelf`.
typedef struct BarShelf { uint32_t site; char key[96], name[96]; } BarShelf;
// Its window, see safe_win.c.
#define SAFE_APP L"Aorta.Passwords"
HWND bar_safe_window(void);
uint8_t *bar_safe_icon(uint32_t side);            // Straight RGBA, to be freed
void bar_safe_ask(void);
void bar_vault_gone(void);
size_t aorta_vault_logins(uint32_t k, const uint8_t *text, size_t text_n, const uint8_t *share, size_t share_n, BarKept *rows, size_t rows_n);
size_t aorta_vault_shelves(uint32_t k, const uint8_t *text, size_t text_n, BarShelf *rows, size_t rows_n);
size_t aorta_vault_part(uint32_t kind, uint32_t what, const uint8_t *text, size_t text_n, uint8_t *out, size_t cap);
size_t aorta_vault_server(const uint8_t *text, size_t text_n, uint8_t *out, size_t cap);
size_t aorta_vault_shares(const uint8_t *text, size_t text_n, uint8_t *out, size_t cap);
uint32_t aorta_vault_state(uint32_t k, int32_t code, const uint8_t *said, size_t said_n, const uint8_t *ill, size_t ill_n);
size_t aorta_vault_words(uint32_t k, uint32_t what, const uint8_t *key, size_t key_n, uint8_t *out, size_t cap);
size_t aorta_vault_fix_line(uint32_t k, uint32_t state, const uint8_t *exe, size_t exe_n, const uint8_t *bell, size_t bell_n, uint8_t *out, size_t cap);
// Files on other drives, see drives_win.c.
void bar_files_again(void);
size_t bar_drives_find(const char *words, char *out, size_t cap);
// A newer copy of the bar takes over from an older one, see update_win.c.
bool bar_update_after(void);                      // We are the newer one, and the older one is still there.
bool bar_update_leaving(void);                    // We are the older one, and the newer one is ready.
void bar_update_left(void);                       // The edge of the screen and the keys are free.
void bar_update_line(const wchar_t *line);
void bar_desk_begin(void);
bool bar_fetch(const wchar_t *url, bool (*take)(void *, const uint8_t *, DWORD), void *who); // Hands over what is there piece by piece. Takes a moment.
// Same layout as `aorta.UpdateInfo`. done: percent.
typedef struct BarUpdate { uint32_t state, done, rev; char version[20]; } BarUpdate;
// A headset that keeps its volume to itself, see dial_win.c.
void bar_dial_use(const GUID *box);
bool bar_dial_volume(float *out);
bool bar_dial_set(float v);
bool bar_dial_step(int by);
void bar_dial_look(void);
void bar_sound_news(void);
void bar_set_mute(uint32_t on);
enum { BLUE_OTHER, BLUE_HEADPHONES, BLUE_SPEAKER, BLUE_KEYBOARD, BLUE_MOUSE, BLUE_PHONE, BLUE_PC };

// ---- What the Blood side offers here. Any thread may call these. A text is its first byte and its length. ----

// Same layout as `aorta.Way` and `aorta.Looked`, see servers.blood.
typedef struct Way { BarFarRow row; char target[320], key[160], url[160]; uint32_t port; } Way;
typedef struct Looked { uint32_t tail, there, devices, servers; char me[160], ill[160]; } Looked;
size_t aorta_look(const uint8_t *status, size_t status_n, const uint8_t *config, size_t config_n, const uint8_t *book, size_t book_n, const uint8_t *history, size_t history_n, int64_t now, Way *rows, size_t rows_n, Looked *out, uint8_t *add, size_t add_n);
size_t aorta_book_place(const uint8_t *book, size_t book_n, const uint8_t *name, size_t name_n, uint8_t *out, size_t cap);
size_t aorta_machines(const uint8_t *text, size_t text_n, const uint8_t *why, size_t why_n, uint32_t *state, Way *rows, size_t rows_n, uint8_t *say, size_t say_n);
size_t aorta_ssh_line(const uint8_t *ssh, size_t ssh_n, const uint8_t *target, size_t target_n, const uint8_t *key, size_t key_n, uint32_t port, const uint8_t *sock, size_t sock_n, uint32_t unlock, uint8_t *out, size_t cap);
size_t aorta_boxd_line(const uint8_t *exe, size_t exe_n, const uint8_t *target, size_t target_n, uint8_t *out, size_t cap);
// Same layout as `aorta.Vitals`, see vitals.blood: how a server is doing. mem, disk in KB, up in seconds, down and sent in bytes a second.
typedef struct BarVitals {
    uint32_t id, state, cores, seen;
    float cpu, load, down, sent;
    uint64_t mem, mem_all, disk, disk_all, up, total, idle, rx, tx, at;
    float past[60];
    char system[80], top[80];
} BarVitals;
uint32_t aorta_vitals(const uint8_t *block, size_t block_n, BarVitals *v);
size_t aorta_vitals_ask(uint8_t *out, size_t cap);
uint32_t aorta_vitals_why(const uint8_t *said, size_t said_n, int32_t code);
size_t aorta_vitals_line(const uint8_t *ssh, size_t ssh_n, const uint8_t *target, size_t target_n, const uint8_t *key, size_t key_n, uint32_t port, uint8_t *out, size_t cap);
// Same layout as `aorta.Release`, see update.blood.
typedef struct Release { uint64_t size; uint32_t newer; uint8_t sum[32]; char version[20]; } Release;
uint32_t aorta_release(const uint8_t *text, size_t text_n, const uint8_t *mine, size_t mine_n, Release *out);
size_t aorta_drives(const uint8_t *list, size_t list_n, const uint8_t *query, size_t query_n, uint8_t *out, size_t cap);
int32_t aorta_dial_heard(const uint8_t *said, size_t said_n);
size_t aorta_dial_say(int32_t to, uint8_t *out, size_t cap);
int32_t aorta_dial_at(float volume);
float aorta_dial_volume(int32_t at);
size_t aorta_smooth_pins(const uint8_t *toml, size_t toml_n, uint8_t *out, size_t cap);
// Same layout as `aorta.Limit` and `aorta.Usage`, see ai.blood: what is left of the plan of an AI tool.
typedef struct BarLimit { int64_t resets; float used; uint32_t mins; uint16_t at[8]; char name[24]; } BarLimit;
typedef struct BarUsage { int64_t asked, until; uint32_t state, n, tokens; uint16_t until_at[8]; char plan[24], token[24]; BarLimit limits[6]; } BarUsage;
size_t aorta_ai_fix_line(uint32_t k, uint32_t state, const uint8_t *exe, size_t exe_n, const uint8_t *bell, size_t bell_n, uint8_t *out, size_t cap);
size_t aorta_ai_first(uint32_t k, uint8_t *out, size_t cap);
size_t aorta_ai_heard(uint32_t k, const uint8_t *text, size_t text_n, const uint8_t *dir, size_t dir_n, BarUsage *u, uint8_t *out, size_t cap);
uint32_t aorta_ai_ended(uint32_t k, const uint8_t *text, size_t text_n, int32_t code, BarUsage *u);
uint32_t aorta_ai_tokens(const uint8_t *text, size_t text_n, int64_t now, BarUsage *u);
size_t aorta_ai_key(const uint8_t *text, size_t text_n, uint8_t *out, size_t cap);
// Same layout as `aorta.Agent` and `aorta.Site`, see agents.blood: a thread of T3 Code, and a computer that has some.
typedef struct BarAgent { int64_t since; uint32_t site, phase, fresh, helpers, maker, depth; char id[96], title[120], project[48], model[40], group[48], folder[48]; } BarAgent;
typedef struct BarSite { uint32_t state, n; char id[64], name[48]; } BarSite;
size_t aorta_t3_ask(uint8_t *out, size_t cap);
// Same layout as `aorta.TaskSource` and `aorta.Result`, see tasks.blood: whose to-do list it is, and a thread whose work is over.
typedef struct BarTasks { char env[64], id[96], title[120]; } BarTasks;
typedef struct BarResult { int64_t ended; char id[96], title[120]; } BarResult;
size_t aorta_t3_results(const uint8_t *text, size_t text_n, int64_t now, BarResult *rows, size_t rows_n);
size_t aorta_t3_tasks(const uint8_t *text, size_t text_n, uint8_t *out, size_t cap);
size_t aorta_t3_thread_path(const uint8_t *id, size_t id_n, uint8_t *out, size_t cap);
size_t aorta_t3_threads(const uint8_t *text, size_t text_n, int64_t now, uint32_t site, BarAgent *rows, size_t rows_n);
size_t aorta_t3_link(const uint8_t *env, size_t env_n, const uint8_t *id, size_t id_n, uint8_t *out, size_t cap);
uint32_t aorta_t3_pairing(const uint8_t *link, size_t link_n, uint8_t *address, size_t address_n, uint8_t *code, size_t code_n);
uint32_t aorta_t3_about(const uint8_t *text, size_t text_n, uint8_t *id, size_t id_n, uint8_t *name, size_t name_n);
size_t aorta_t3_proof(const uint8_t *method, size_t method_n, const uint8_t *url, size_t url_n, const uint8_t *pair, size_t pair_n, const uint8_t *once, size_t once_n, int64_t now, const uint8_t *sum, size_t sum_n, uint8_t *out, size_t cap);
size_t aorta_t3_letters(const uint8_t *b, size_t n, uint8_t *out, size_t cap);
size_t aorta_t3_form(uint32_t first, const uint8_t *token, size_t token_n, uint8_t *out, size_t cap);
size_t aorta_t3_token(const uint8_t *text, size_t text_n, int64_t now, int64_t *until, uint8_t *out, size_t cap);
// Same layout as `aorta.GitCommit`, `aorta.GitPull` and `aorta.Git`, see git.blood: what GitHub knows of the user.
typedef struct BarCommit { int64_t at; char text[160], repo[104], oid[48]; } BarCommit;
typedef struct BarPull { uint32_t asked, word, number, spare; char text[160], repo[104]; } BarPull;
typedef struct BarGit { int64_t asked, day, from; uint32_t state, whole, n, pulls, open, waiting, days[126], own[126]; char id[64]; BarCommit commit[6]; BarPull pull[3]; } BarGit;
size_t aorta_git_say(uint32_t step, const BarGit *g, const uint8_t *next, size_t next_n, uint8_t *out, size_t cap);
size_t aorta_git_heard(uint32_t step, const uint8_t *text, size_t text_n, int64_t now, int64_t ahead, BarGit *g, uint8_t *out, size_t cap);
uint32_t aorta_git_why(const uint8_t *said, size_t said_n, int32_t code);
size_t aorta_git_fix(const uint8_t *exe, size_t exe_n, const uint8_t *bell, size_t bell_n, uint8_t *out, size_t cap);
void bar_terminal(const wchar_t *name, const wchar_t *script); // A script of PowerShell without a double quote, in a window. Takes a moment.
int bar_ask_program(wchar_t *line, const wchar_t *extra, uint32_t ms, char **out, char **err); // A program without a window, with one more NAME=value. Its exit code, or -1. What it says is to be freed, and may be NULL.
wchar_t *bar_env_with(const wchar_t *extra);      // Our environment and one more NAME=value, to be freed.
bool bar_spawn(LPTHREAD_START_ROUTINE f, void *arg, uint32_t stack_kb);  // A thread nobody waits for. False: there is none.
void bar_drop(void *p);                           // Releases a COM object, if there is one.
int bar_waited(void *op, uint32_t ms, bool cancel);  // How something Windows does in its own time stands, once done or after `ms`: an AsyncStatus.
// All of a file and a zero after it, to be freed. NULL: there is none, it can't be read, or it is not smaller than `most`.
void *bar_whole(const wchar_t *path, uint32_t most, DWORD *n);
bool bar_old_name(const wchar_t *exe, wchar_t *out, size_t room, bool *left); // A free name for a program that runs and has to make way, in update_win.c
void bar_utf8(const wchar_t *t, char *out, int cap);  // As much of it as fits, never half a character.
uint8_t *bar_png(void *factory, void *from, const GUID *format, size_t *len);  // An IWICBitmapSource as a file, to be freed. format: NULL, any.
// How much of a pixel is inside a round corner, 0 to 16, counted at 4 x 4 places. dx, dy: how far into the corner it is.
static inline uint32_t bar_corner(int dx, int dy, int radius) {
    uint32_t in = 0;
    if (dx <= 0 || dy <= 0) return 16;
    for (int k = 0; k < 16; k++) { int u = dx * 8 - 7 + k % 4 * 2, v = dy * 8 - 7 + k / 4 * 2; in += u * u + v * v <= radius * radius * 64; }
    return in;
}
