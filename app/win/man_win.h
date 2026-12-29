// The task manager, `Aorta.exe --tasks`: a program of its own, there only while its window is. One thread measures, see man_win.c.
#pragma once
#include "bar_win.h"

enum { M_SUSPENDED = 1, M_SAVING = 2, M_HUNG = 4, M_WINDOW = 8, M_WINDOWS = 16, M_ADMIN = 32 };
// Same layout as `aorta.ManProc`: a process. file: its program among `g_files`, from 1. disk, net: bytes a second.
typedef struct ManProc {
    uint64_t born, mem, time, disk, net, window;
    uint32_t pid, parent, file, flags, threads, handles, session, arch, prio;
    float cpu, gpu;
    char exe[64], what[96], title[96], user[40];
} ManProc;
// Same layout as `aorta.ManService`. state: as Windows has it, 1 stopped, 4 running. start: 2 by itself, 3 when asked, 4 never.
typedef struct ManService { uint32_t pid, state, start, more; char name[80], shown[128], group[40]; } ManService;
// Same layout as `aorta.ManStart`: what starts with Windows. from: 0 and 1 the registry of the user and of all, 2 its 32-bit part, 3 and 4 their folders, 5 the Store.
typedef struct ManStart { uint32_t id, on, from, file; char name[96], maker[64], path[260]; } ManStart;
// Same layout as `aorta.ManSession`.
typedef struct ManSession { uint32_t id, state; char name[48], station[32]; } ManSession;
// Same layout as `aorta.ManPerf` and the rest, see man.blood. Sizes in bytes, of the caches in KB.
typedef struct ManPerf {
    uint64_t up, mem_all, mem_use, mem_free, commit, commit_max, cached, paged, nonpaged, installed;
    float cpu, ghz, base, busy;                   // busy: of the disk that has most to do
    uint32_t cores, logical, sockets, virt, procs, threads, handles, l1, l2, l3, mem_speed, slots, slots_used, disks, nets, gpus;
    float core[128];
    char name[80], form[16];
} ManPerf;
typedef struct ManDisk { uint64_t read, write, size; float busy, wait; uint32_t ix, kind, system, pagefile; char name[80], letters[32]; } ManDisk;
typedef struct ManNet { uint64_t down, up, speed, luid; uint32_t wifi, spare; char name[64], what[96], ip4[24], ip6[48], dns[64]; } ManNet;
typedef struct ManGpu { uint64_t used, all, shared, shared_all, luid; float busy, eng[4], temp; char name[96], driver[32], date[16]; } ManGpu; // eng: 3D, copy, decode, encode

// Same layout as `aorta.ManPort`: who listens. reach: 1 if other computers can connect. And `aorta.ManHolder`: how 0 has it open, 1 works in that folder, 2 runs from it.
typedef struct ManPort { uint32_t pid, port, udp, reach; } ManPort;
typedef struct ManHolder { uint32_t pid, how; } ManHolder;

enum { MAN_DISKS = 16, MAN_NETS = 12, MAN_GPUS = 4, MAN_PIDS = 2048 };
typedef struct ManGpuUse { uint32_t pid; float use; } ManGpuUse;
void man_perf_sample(ManPerf *p, ManDisk *d, ManNet *n, ManGpu *g, double seconds); // From the measuring thread only
uint32_t man_gpu_uses(ManGpuUse *out, uint32_t cap);
int man_file(const wchar_t *path);                // Its place among the programs; the measuring thread only
const char *man_file_what(int at);
const char *man_file_maker(int at);
void man_say(uint32_t code, const wchar_t *text); // Tells the user how something went
uint64_t bar_man_procs(ManProc *out, size_t cap);
bool man_path(uint32_t file, wchar_t out[MAX_PATH]);
void man_drops(HWND h);                           // Files dropped on the window are looked up.
void man_services(void);
void man_starts(void);
void man_sessions(void);
bool man_net_start(void);                         // Traffic of each process: only an administrator is told
uint64_t man_net_of(uint32_t pid);
uint8_t *bar_program_icon(const wchar_t *path, uint32_t side); // To be freed; from a thread with COM
void bar_here(void);                              // The thread that calls is the one `bar_changed` wakes.
bool man_testing(void);
