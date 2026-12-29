#include "prof.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32) && !defined(__CYGWIN__)
#define _strdup strdup
#endif

#if defined(_WIN32) || defined(__CYGWIN__)
#include <windows.h>
#include <tlhelp32.h>
#endif

static int prof_env_on(const char *name)
{
    const char *v = getenv(name);
    return v && v[0] && strcmp(v, "0") != 0;
}

/* ---------------- 时间 ---------------- */

static double prof_qpc_ms(void)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    return 0.0;
#endif
}

static double g_prof_start_ms = 0.0;
static double g_prof_last_dump_ms = 0.0;
static int g_prof_active = 0;
static int g_prof_counter_on = 0;
static int g_prof_pc_on = 0;

/* ---------------- 自旋锁（VM 多线程） ---------------- */

static volatile long g_prof_lock = 0;

static void prof_lock(void)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    while (InterlockedExchange((volatile LONG *)&g_prof_lock, 1) != 0)
    {
        Sleep(0);
    }
#else
    while (g_prof_lock)
    {
    }
    g_prof_lock = 1;
#endif
}

static void prof_unlock(void)
{
#if defined(_WIN32) || defined(__CYGWIN__)
    InterlockedExchange((volatile LONG *)&g_prof_lock, 0);
#else
    g_prof_lock = 0;
#endif
}

static char *prof_strdup(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

/* ---------------- 具名计数器 ---------------- */

#define PROF_MAX_SLOTS 96

typedef struct
{
    const char *name;
    double ms;
    long count;
} ProfSlot;

static ProfSlot g_slots[PROF_MAX_SLOTS];
static int g_slot_count = 0;

/* ---------------- 热点方法直方图 ---------------- */

#define PROF_HIST_BUCKETS 8192

typedef struct
{
    char *key; /* "owner.method" */
    long samples;
} ProfHist;

static ProfHist g_hist[PROF_HIST_BUCKETS];
static long g_hist_total = 0;

/* 原生方法表：key -> (累计 ms, 调用次数) */
typedef struct
{
    char *key;
    double ms;
    long calls;
} ProfNative;

static ProfNative g_native[PROF_HIST_BUCKETS];
static double g_native_total_ms = 0.0;

static unsigned prof_hash(const char *s)
{
    unsigned h = 2166136261u;
    while (*s)
    {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

/* ---------------- 原生 PC 采样（CSG_PROF_PC=1） ----------------
   后台 Win32 线程每 ~1ms 挂起首个调用 prof_enabled 的线程（解释主线程），读取 RIP
   记入直方图；独立快照线程定期把直方图写入 CSG_PROF_PC_OUT（默认 build/tmp/pcprof.txt）。
   采样线程不调用任何 CRT/Cygwin 函数，只读写静态表。
   为防止剖析器自身污染：PC-only 模式下关闭全部 prof_add/prof_lock 计数钩子，
   且只有主模块可执行节（IMAGE_SCN_MEM_EXECUTE）内的地址才计入 caller/incl。 */
#if defined(_WIN32) || defined(__CYGWIN__)
#define PROF_PC_BUCKETS 262144
#define PROF_PC_DEPTH_MAX 48
#define PROF_PC_RANGES_MAX 32
typedef struct
{
    unsigned long long lo;
    unsigned long long hi;
} ProfPcRange;
typedef struct
{
    unsigned long long pc;
    long samples;
} ProfPc;
static ProfPc g_pc[PROF_PC_BUCKETS];            /* 叶子 PC */
static ProfPc g_pc_exe[PROF_PC_BUCKETS];        /* 叶子在 DLL 时，回溯到的首个 exe 内调用点 */
static ProfPc g_pc_incl[PROF_PC_BUCKETS];       /* 包含式：每个样本栈上的 exe 内返回地址（同样本去重） */
static ProfPc g_pc_scan[3][PROF_PC_BUCKETS];    /* 可选原始栈扫描到的前 3 个 exe 可执行地址 */
static ProfPc g_pc_caller_nt[PROF_PC_BUCKETS];  /* 叶子在 ntdll 时回溯到的首个 exe 调用点 */
static ProfPc g_pc_caller_cyg[PROF_PC_BUCKETS]; /* 叶子在 cygwin1 时回溯到的首个 exe 调用点 */
static unsigned long long g_pc_stack_hi = 0;
#define PROF_PC_RAW 400
static unsigned long long g_pc_raw[PROF_PC_RAW][PROF_PC_DEPTH_MAX];
static int g_pc_raw_depth[PROF_PC_RAW];
static int g_pc_raw_n = 0;
static volatile long g_pc_total = 0;
static volatile LONG g_pc_stop = 0;
static volatile LONG g_pc_pause_req = 0;
static volatile LONG g_pc_paused = 0;
static volatile LONG g_pc_write_lock = 0;
static HANDLE g_pc_target = NULL;
static unsigned long long g_pc_base = 0;
static unsigned long long g_pc_end = 0;
static ProfPcRange g_pc_ranges[PROF_PC_RANGES_MAX];
static int g_pc_range_count = 0;
static int g_pc_scan_stack = 0;
static int g_pc_snap_ms = 0;

#define PROF_PC_MODULES_MAX 256
typedef struct
{
    unsigned long long lo, hi;
    char name[64];
} ProfPcModule;
static ProfPcModule g_pc_mods[PROF_PC_MODULES_MAX];
static int g_pc_mod_count = 0;

static int prof_pc_in_exe(unsigned long long pc)
{
    for (int i = 0; i < g_pc_range_count; i++)
        if (pc >= g_pc_ranges[i].lo && pc < g_pc_ranges[i].hi)
            return 1;
    return 0;
}

/* 仅在已加载 PE 模块（exe/DLL）地址内才使用 .pdata 展开；JIT 代码没有 unwind 信息，
   继续按叶子帧猜测会读出垃圾返回地址甚至越界，直接停在叶子 PC。 */
static int prof_pc_in_module(unsigned long long pc)
{
    for (int i = 0; i < g_pc_mod_count; i++)
        if (pc >= g_pc_mods[i].lo && pc < g_pc_mods[i].hi)
            return 1;
    return 0;
}

static const char *prof_pc_mod_name(unsigned long long pc)
{
    for (int i = 0; i < g_pc_mod_count; i++)
        if (pc >= g_pc_mods[i].lo && pc < g_pc_mods[i].hi)
            return g_pc_mods[i].name;
    return NULL;
}

static void prof_pc_collect_modules(void)
{
    g_pc_mod_count = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                           GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE)
        return;
    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    if (Module32First(snap, &me))
    {
        do
        {
            if (g_pc_mod_count >= PROF_PC_MODULES_MAX)
                break;
            ProfPcModule *m = &g_pc_mods[g_pc_mod_count++];
            m->lo = (unsigned long long)(size_t)me.modBaseAddr;
            m->hi = m->lo + (unsigned long long)me.modBaseSize;
            size_t n = strlen(me.szModule);
            if (n >= sizeof(m->name))
                n = sizeof(m->name) - 1;
            memcpy(m->name, me.szModule, n);
            m->name[n] = 0;
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
}

static void prof_pc_hit(ProfPc *tab, unsigned long long pc)
{
    unsigned h = (unsigned)((pc >> 2) * 2654435761u) & (PROF_PC_BUCKETS - 1);
    for (int probe = 0; probe < 128; probe++)
    {
        ProfPc *b = &tab[(h + (unsigned)probe) & (PROF_PC_BUCKETS - 1)];
        if (b->pc == pc)
        {
            b->samples++;
            return;
        }
        if (b->pc == 0)
        {
            b->pc = pc;
            b->samples = 1;
            return;
        }
    }
}

#define PROF_PC_DEPTH 48

static DWORD WINAPI prof_pc_thread(LPVOID arg)
{
    (void)arg;
    static CONTEXT ctx;
    unsigned long long stk[PROF_PC_DEPTH];
    for (;;)
    {
        Sleep(1);
        /* 退出阶段目标线程会持有加载器锁，此时挂起再展开栈会与 RtlLookupFunctionEntry 互锁 */
        if (g_pc_stop)
            return 0;
        if (g_pc_pause_req)
        {
            InterlockedExchange(&g_pc_paused, 1);
            while (g_pc_pause_req && !g_pc_stop)
                Sleep(1);
            InterlockedExchange(&g_pc_paused, 0);
            continue;
        }
        if (SuspendThread(g_pc_target) == (DWORD)-1)
            continue;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_FULL;
        BOOL ok = GetThreadContext(g_pc_target, &ctx);
        int depth = 0;
        unsigned long long rsp0 = ok ? (unsigned long long)ctx.Rsp : 0;
        unsigned long long scan[3] = {0, 0, 0};
        if (ok)
        {
            /* 目标线程挂起期间沿 .pdata 展开调用栈（gcc/MSVC 模块都有 x64 unwind 信息） */
            for (; depth < PROF_PC_DEPTH; depth++)
            {
                unsigned long long pc = (unsigned long long)ctx.Rip;
                if (!pc)
                    break;
                stk[depth] = pc;
                if (!prof_pc_in_module(pc))
                {
                    depth++;
                    break;
                } /* JIT 代码：停止展开 */
                DWORD64 img = 0;
                PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &img, NULL);
                if (!fe)
                {
                    if (!ctx.Rsp)
                        break;
                    ctx.Rip = *(DWORD64 *)(size_t)ctx.Rsp;
                    ctx.Rsp += 8;
                }
                else
                {
                    PVOID hd = NULL;
                    DWORD64 est = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, ctx.Rip, fe, &ctx, &hd, &est, NULL);
                }
            }
            int leaf_exe0 = depth > 0 && prof_pc_in_exe(stk[0]);
            if (g_pc_scan_stack && !leaf_exe0 && rsp0 && g_pc_stack_hi > rsp0)
            {
                unsigned long long hi = g_pc_stack_hi;
                if (hi - rsp0 > 64 * 1024)
                    hi = rsp0 + 64 * 1024;
                int ns = 0;
                for (unsigned long long p = rsp0 & ~7ULL; p + 8 <= hi && ns < 3; p += 8)
                {
                    unsigned long long v = *(volatile unsigned long long *)(size_t)p;
                    if (prof_pc_in_exe(v))
                        scan[ns++] = v;
                }
            }
        }
        ResumeThread(g_pc_target);
        if (!ok || depth == 0)
            continue;
        prof_pc_hit(g_pc, stk[0]);
        int leaf_in_exe = prof_pc_in_exe(stk[0]);
        for (int i = 0; i < 3; i++)
            if (scan[i])
                prof_pc_hit(g_pc_scan[i], scan[i]);
        if (!leaf_in_exe && (g_pc_total % 97) == 0 && g_pc_raw_n < PROF_PC_RAW)
        {
            memcpy(g_pc_raw[g_pc_raw_n], stk, (size_t)depth * sizeof(stk[0]));
            g_pc_raw_depth[g_pc_raw_n] = depth;
            g_pc_raw_n++;
        }
        int exe_seen = 0;
        const char *leaf_mod = prof_pc_mod_name(stk[0]);
        int leaf_is_nt = leaf_mod && strstr(leaf_mod, "ntdll") != NULL;
        int leaf_is_cyg = leaf_mod && strstr(leaf_mod, "cygwin1") != NULL;
        for (int i = 0; i < depth; i++)
        {
            unsigned long long pc = stk[i];
            if (!prof_pc_in_exe(pc))
                continue;
            if (!leaf_in_exe && !exe_seen)
            {
                prof_pc_hit(g_pc_exe, pc);
                if (leaf_is_nt)
                    prof_pc_hit(g_pc_caller_nt, pc);
                if (leaf_is_cyg)
                    prof_pc_hit(g_pc_caller_cyg, pc);
            }
            exe_seen = 1;
            int dup = 0;
            for (int j = 0; j < i; j++)
                if (stk[j] == pc)
                {
                    dup = 1;
                    break;
                }
            if (!dup)
                prof_pc_hit(g_pc_incl, pc);
        }
        g_pc_total++;
    }
    return 0;
}

static void prof_pc_start(void)
{
    if (!g_prof_pc_on)
        return;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                         &g_pc_target, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0))
        return;
    prof_pc_collect_modules();
    g_pc_base = (unsigned long long)(size_t)GetModuleHandleA(NULL);
    {
        const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)(size_t)g_pc_base;
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const char *)dos + dos->e_lfanew);
        g_pc_end = g_pc_base + nt->OptionalHeader.SizeOfImage;
        const IMAGE_SECTION_HEADER *sec =
            (const IMAGE_SECTION_HEADER *)((const char *)nt + sizeof(IMAGE_NT_HEADERS));
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections &&
                             g_pc_range_count < PROF_PC_RANGES_MAX;
             i++)
        {
            if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE))
                continue;
            unsigned long long lo = g_pc_base + sec[i].VirtualAddress;
            unsigned long long sz = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
            if (sz == 0)
                continue;
            g_pc_ranges[g_pc_range_count].lo = lo;
            g_pc_ranges[g_pc_range_count].hi = lo + sz;
            g_pc_range_count++;
        }
    }
    if (g_pc_range_count == 0)
    {
        g_pc_ranges[0].lo = g_pc_base;
        g_pc_ranges[0].hi = g_pc_end;
        g_pc_range_count = 1;
    }
    g_pc_scan_stack = prof_env_on("CSG_PROF_PC_SCAN");
    const char *sm = getenv("CSG_PROF_PC_SNAP_MS");
    g_pc_snap_ms = (sm && sm[0]) ? atoi(sm) : 10000;
    g_pc_stack_hi = (unsigned long long)(size_t)((NT_TIB *)NtCurrentTeb())->StackBase;
    HANDLE th = CreateThread(NULL, 0, prof_pc_thread, NULL, 0, NULL);
    if (th)
    {
        SetThreadPriority(th, THREAD_PRIORITY_TIME_CRITICAL);
        CloseHandle(th);
    }
}

static int prof_cmp_pc(const void *a, const void *b)
{
    const ProfPc *x = a, *y = b;
    if (x->samples > y->samples)
        return -1;
    if (x->samples < y->samples)
        return 1;
    return 0;
}

static void prof_pc_write_tab(FILE *fp, const char *tag, const ProfPc *tab, int limit)
{
    static ProfPc snap[PROF_PC_BUCKETS];
    int m = 0;
    for (int i = 0; i < PROF_PC_BUCKETS; i++)
        if (tab[i].pc)
            snap[m++] = tab[i];
    qsort(snap, (size_t)m, sizeof(ProfPc), prof_cmp_pc);
    int show = m < limit ? m : limit;
    for (int i = 0; i < show; i++)
        fprintf(fp, "%s 0x%llx %ld\n", tag, snap[i].pc, snap[i].samples);
}

static void prof_pc_write_snapshot(const char *tag)
{
    if (!g_pc_target || g_pc_total == 0)
        return;
    if (InterlockedExchange(&g_pc_write_lock, 1) != 0)
        return;
    int was_running = !g_pc_stop;
    if (was_running)
    {
        InterlockedExchange(&g_pc_pause_req, 1);
        for (int i = 0; i < 5000 && !g_pc_paused && !g_pc_stop; i++)
            Sleep(1);
    }
    const char *out = getenv("CSG_PROF_PC_OUT");
    if (!out || !out[0])
        out = "build/tmp/pcprof.txt";
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", out);
    FILE *fp = fopen(tmp, "w");
    if (fp)
    {
        fprintf(fp, "# base=0x%llx end=0x%llx total=%ld snap_ms=%.1f tag=%s\n",
                g_pc_base, g_pc_end, (long)g_pc_total,
                prof_qpc_ms() - g_prof_start_ms, tag ? tag : "");
        for (int i = 0; i < g_pc_mod_count; i++)
            fprintf(fp, "#mod 0x%llx 0x%llx %s\n", g_pc_mods[i].lo, g_pc_mods[i].hi,
                    g_pc_mods[i].name);
        prof_pc_write_tab(fp, "leaf", g_pc, 40000);
        prof_pc_write_tab(fp, "caller", g_pc_exe, 12000);
        prof_pc_write_tab(fp, "ntcaller", g_pc_caller_nt, 4000);
        prof_pc_write_tab(fp, "cygcaller", g_pc_caller_cyg, 4000);
        prof_pc_write_tab(fp, "incl", g_pc_incl, 20000);
        prof_pc_write_tab(fp, "scan1", g_pc_scan[0], 2000);
        prof_pc_write_tab(fp, "scan2", g_pc_scan[1], 2000);
        prof_pc_write_tab(fp, "scan3", g_pc_scan[2], 2000);
        for (int i = 0; i < g_pc_raw_n; i++)
        {
            fprintf(fp, "#raw");
            for (int j = 0; j < g_pc_raw_depth[i]; j++)
                fprintf(fp, " 0x%llx", g_pc_raw[i][j]);
            fprintf(fp, "\n");
        }
        fclose(fp);
        MoveFileExA(tmp, out, MOVEFILE_REPLACE_EXISTING);
    }
    if (was_running)
        InterlockedExchange(&g_pc_pause_req, 0);
    InterlockedExchange(&g_pc_write_lock, 0);
}

static DWORD WINAPI prof_pc_snap_thread(LPVOID arg)
{
    (void)arg;
    int ms = g_pc_snap_ms;
    if (ms <= 0)
        return 0;
    for (;;)
    {
        int rem = ms;
        while (rem > 0)
        {
            int sl = rem > 100 ? 100 : rem;
            Sleep((DWORD)sl);
            rem -= sl;
            if (g_pc_stop)
                return 0;
        }
        prof_pc_write_snapshot("periodic");
    }
}

static void prof_pc_start_snapshot_thread(void)
{
    if (g_pc_snap_ms <= 0)
        return;
    HANDLE th = CreateThread(NULL, 0, prof_pc_snap_thread, NULL, 0, NULL);
    if (th)
        CloseHandle(th);
}

static void prof_pc_stop_and_write(void)
{
    InterlockedExchange(&g_pc_stop, 1);
    Sleep(20);
    prof_pc_write_snapshot("exit");
}
#else
static void prof_pc_start(void) {}
static void prof_pc_start_snapshot_thread(void) {}
static void prof_pc_write_snapshot(const char *tag) { (void)tag; }
static void prof_pc_stop_and_write(void) {}
#endif

static void prof_atexit_fn();
static void prof_print_locked(int top_methods);

static void prof_init_once()
{
    static int inited = 0;
    if (inited)
        return;
    inited = 1;
    int pc = prof_env_on("CSG_PROF_PC");
    int cnt = prof_env_on("CSG_PROF");
    if (!pc && !cnt)
        return;
    g_prof_active = 1;
    g_prof_pc_on = pc;
    /* PC-only 模式默认关闭计数器钩子，避免 prof_lock/Sleep(0) 污染 PC 样本；
       如确实两者都要，可显式设置 CSG_PROF_COUNTERS=1。 */
    g_prof_counter_on = cnt && (!pc || prof_env_on("CSG_PROF_COUNTERS"));
    g_prof_start_ms = prof_qpc_ms();
    g_prof_last_dump_ms = g_prof_start_ms;
    atexit(prof_atexit_fn);
    if (pc)
    {
        prof_pc_start();
        prof_pc_start_snapshot_thread();
    }
}

int prof_enabled()
{
    prof_init_once();
    return g_prof_counter_on;
}

static void prof_atexit_fn()
{
    if (!g_prof_active)
        return;
    if (g_prof_pc_on)
        prof_pc_stop_and_write();
    if (g_prof_counter_on)
    {
        prof_lock();
        prof_print_locked(25);
        prof_unlock();
    }
}

double prof_now_ms()
{
    return prof_qpc_ms();
}

int prof_slot(const char *name)
{
    if (!name)
        return -1;
    if (!prof_enabled())
        return -1;
    for (int i = 0; i < g_slot_count; i++)
    {
        if (g_slots[i].name && strcmp(g_slots[i].name, name) == 0)
            return i;
    }
    prof_lock();
    for (int i = 0; i < g_slot_count; i++)
    {
        if (g_slots[i].name && strcmp(g_slots[i].name, name) == 0)
        {
            prof_unlock();
            return i;
        }
    }
    if (g_slot_count >= PROF_MAX_SLOTS)
    {
        prof_unlock();
        return -1;
    }
    int slot = g_slot_count++;
    g_slots[slot].name = name;
    g_slots[slot].ms = 0.0;
    g_slots[slot].count = 0;
    prof_unlock();
    return slot;
}

void prof_add(int slot, double ms, long count)
{
    if (!g_prof_counter_on)
        return;
    if (slot < 0 || slot >= g_slot_count)
        return;
    prof_lock();
    g_slots[slot].ms += ms;
    g_slots[slot].count += count;
    prof_unlock();
}

void prof_sample_method(const char *owner, const char *method)
{
    if (!prof_enabled())
        return;
    char key[512];
    snprintf(key, sizeof(key), "%s.%s",
             owner && owner[0] ? owner : "?",
             method && method[0] ? method : "?");
    unsigned h = prof_hash(key) % PROF_HIST_BUCKETS;
    prof_lock();
    for (int probe = 0; probe < 64; probe++)
    {
        ProfHist *b = &g_hist[(h + (unsigned)probe) % PROF_HIST_BUCKETS];
        if (!b->key)
        {
            b->key = prof_strdup(key);
            b->samples = 1;
            g_hist_total++;
            prof_unlock();
            return;
        }
        if (strcmp(b->key, key) == 0)
        {
            b->samples++;
            g_hist_total++;
            prof_unlock();
            return;
        }
    }
    prof_unlock();
}

void prof_sample_native(const char *owner, const char *method, double ms)
{
    if (!prof_enabled())
        return;
    char key[512];
    snprintf(key, sizeof(key), "%s.%s",
             owner && owner[0] ? owner : "?",
             method && method[0] ? method : "?");
    unsigned h = prof_hash(key) % PROF_HIST_BUCKETS;
    prof_lock();
    for (int probe = 0; probe < 64; probe++)
    {
        ProfNative *b = &g_native[(h + (unsigned)probe) % PROF_HIST_BUCKETS];
        if (!b->key)
        {
            b->key = prof_strdup(key);
            b->ms = ms;
            b->calls = 1;
            g_native_total_ms += ms;
            break;
        }
        if (strcmp(b->key, key) == 0)
        {
            b->ms += ms;
            b->calls++;
            g_native_total_ms += ms;
            break;
        }
    }
    prof_unlock();
}

static int prof_cmp_native(const void *a, const void *b)
{
    const ProfNative *x = a, *y = b;
    if (x->ms > y->ms)
        return -1;
    if (x->ms < y->ms)
        return 1;
    return 0;
}

static int prof_cmp_slot(const void *a, const void *b)
{
    const ProfSlot *x = a, *y = b;
    if (x->ms > y->ms)
        return -1;
    if (x->ms < y->ms)
        return 1;
    return 0;
}

static int prof_cmp_hist(const void *a, const void *b)
{
    const ProfHist *x = a, *y = b;
    if (x->samples > y->samples)
        return -1;
    if (x->samples < y->samples)
        return 1;
    return 0;
}

static void prof_print_locked(int top_methods)
{
    double now = prof_qpc_ms();
    double wall = now - g_prof_start_ms;
    fprintf(stderr, "\n[prof] ==== snapshot wall=%.1fs ====\n", wall / 1000.0);

    ProfSlot tmp[PROF_MAX_SLOTS];
    int n = 0;
    for (int i = 0; i < g_slot_count; i++)
    {
        if (g_slots[i].name && (g_slots[i].count != 0 || g_slots[i].ms > 0.0))
            tmp[n++] = g_slots[i];
    }
    qsort(tmp, (size_t)n, sizeof(ProfSlot), prof_cmp_slot);
    fprintf(stderr, "[prof] counters (by ms):\n");
    for (int i = 0; i < n; i++)
    {
        fprintf(stderr, "[prof]   %-34s %10.1f ms  %12ld calls\n",
                tmp[i].name, tmp[i].ms, tmp[i].count);
    }

    if (g_hist_total > 0 && top_methods > 0)
    {
        ProfHist hs[PROF_HIST_BUCKETS];
        int m = 0;
        for (int i = 0; i < PROF_HIST_BUCKETS; i++)
        {
            if (g_hist[i].key)
                hs[m++] = g_hist[i];
        }
        qsort(hs, (size_t)m, sizeof(ProfHist), prof_cmp_hist);
        int show = m < top_methods ? m : top_methods;
        fprintf(stderr, "[prof] hot methods by bytecode samples (1/2048 ops, samples=%ld, top %d):\n",
                g_hist_total, show);
        for (int i = 0; i < show; i++)
        {
            fprintf(stderr, "[prof]   %6.2f%%  %-8ld %s\n",
                    100.0 * (double)hs[i].samples / (double)g_hist_total,
                    hs[i].samples, hs[i].key);
        }
    }

    if (g_native_total_ms > 0.0 && top_methods > 0)
    {
        static ProfNative ns[PROF_HIST_BUCKETS];
        int m = 0;
        for (int i = 0; i < PROF_HIST_BUCKETS; i++)
        {
            if (g_native[i].key)
                ns[m++] = g_native[i];
        }
        qsort(ns, (size_t)m, sizeof(ProfNative), prof_cmp_native);
        int show = m < top_methods ? m : top_methods;
        fprintf(stderr, "[prof] native methods by time (total=%.1f ms, top %d; 含阻塞等待):\n",
                g_native_total_ms, show);
        for (int i = 0; i < show; i++)
        {
            fprintf(stderr, "[prof]   %10.1f ms  %10ld calls  %s\n",
                    ns[i].ms, ns[i].calls, ns[i].key);
        }
    }
    fflush(stderr);
}

void prof_mark(const char *tag)
{
    if (!prof_enabled())
        return;
    double now = prof_qpc_ms();
    fprintf(stderr, "[prof] mark t=%.1fs  %s\n",
            (now - g_prof_start_ms) / 1000.0, tag ? tag : "");
    fflush(stderr);
    prof_lock();
    prof_print_locked(15);
    g_prof_last_dump_ms = now;
    prof_unlock();
}

void prof_dump()
{
    if (!g_prof_active)
        return;
    /* PC 采样由独立快照线程写盘，这里只做一次带暂停的一致性快照，不再停止采样器。 */
    if (g_prof_pc_on)
        prof_pc_write_snapshot("dump");
    if (!g_prof_counter_on)
        return;
    prof_lock();
    prof_print_locked(25);
    prof_unlock();
}
