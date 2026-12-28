#include "csit.h"

#if defined(_WIN32) || defined(__CYGWIN__)
#include <windows.h>
#else
#include <sys/mman.h>
#include <time.h>
#endif

#if defined(_WIN32) || defined(__CYGWIN__)
#define CSIT_XCHG_LONG(p, v) InterlockedExchange((volatile LONG *)(p), (LONG)(v))
#else
static inline long csit_xchg_long(volatile long *p, long v) {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
#define CSIT_XCHG_LONG(p, v) csit_xchg_long((p), (v))
#endif

/* ===== 可执行代码缓存（按 4MB 分块扩容，上限 256MB） ===== */
#define CSIT_CHUNK_SIZE (4u * 1024u * 1024u)
#define CSIT_MAX_CHUNKS 64

typedef struct {
    uint8_t *base;
    size_t cap;
    volatile size_t used;
} CsitExecChunk;

static CsitExecChunk g_chunks[CSIT_MAX_CHUNKS];
static volatile int g_chunk_count = 0;

double csit_now_ms(void) {
#if defined(_WIN32) || defined(__CYGWIN__)
    static LARGE_INTEGER freq;
    static int init = 0;
    if (__builtin_expect(init == 0, 0)) {
        if (!QueryPerformanceFrequency(&freq)) { init = -1; return 0.0; }
        init = 1;
    }
    if (init < 0) return 0.0;
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0.0;
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

/* 运行期统计 */
static unsigned long g_stat_compiled = 0;
static unsigned long g_stat_skipped  = 0;
static unsigned long g_stat_bc_bytes = 0;
static unsigned long g_stat_nt_bytes = 0;
int g_csit_stats_on = 0;
unsigned long g_csit_stat_enters = 0;
unsigned long g_csit_stat_deopts = 0;
static int csit_stats_env_on(void);
#define CSIT_DEOPT_BUCKETS 512
unsigned long g_csit_deopt_reason[CSIT_DEOPT_BUCKETS];
int CSIT_MS_ABI csit_rt_note_deopt(Frame *f, uint32_t reason) {
    if (__builtin_expect(g_csit_stats_on == 0, 1)) return 0;
    uint32_t key = reason ? (uint32_t)(256u + reason)
                          : (uint32_t)((f && f->method && f->method->code && f->pc < f->method->code_len)
                                   ? f->method->code[f->pc] : 255u);
    if (key < CSIT_DEOPT_BUCKETS) g_csit_deopt_reason[key]++;
    return 0;
}
static void csit_deopt_reason_dump(void) {
    if (!csit_stats_env_on()) return;
    unsigned long total = 0;
    for (int i = 0; i < CSIT_DEOPT_BUCKETS; i++) total += g_csit_deopt_reason[i];
    if (!total) return;
    FILE *fp = stderr;
    const char *out = getenv("CSG_CSIT_STATS_OUT");
    if (out && out[0]) { fp = fopen(out, "a"); if (!fp) fp = stderr; }
    for (int rank = 0; rank < 12; rank++) {
        int best = -1;
        for (int i = 0; i < CSIT_DEOPT_BUCKETS; i++) {
            if (!g_csit_deopt_reason[i]) continue;
            if (best < 0 || g_csit_deopt_reason[i] > g_csit_deopt_reason[best]) best = i;
        }
        if (best < 0) break;
        unsigned long n = g_csit_deopt_reason[best];
        g_csit_deopt_reason[best] = 0;
        fprintf(fp, "[csit-deopt] n=%lu (%.1f%%) %s=%u\n", n, 100.0 * (double)n / (double)total,
                best >= 256 ? "guard" : "opcode", best >= 256 ? (unsigned)(best - 256) : (unsigned)best);
    }
    /* 输出后清零，避免周期统计重复累计（保留给下一次窗口） */
    for (int i = 0; i < CSIT_DEOPT_BUCKETS; i++) g_csit_deopt_reason[i] = 0;
    if (fp != stderr) fclose(fp); else fflush(fp);
}
unsigned long g_csit_stat_stub_virt = 0;   /* 走 stub 的 invokevirtual 次数 */
unsigned long g_csit_stat_stub_stat = 0;   /* 走 stub 的 invokestatic 次数 */
unsigned long g_csit_stat_stub_iface = 0;  /* 走 stub 的 invokeinterface 次数 */
unsigned long g_csit_stat_cret_void = 0;   /* 走 C 辅助函数的 return 次数 */
unsigned long g_csit_stat_cret_val = 0;
static unsigned long g_stat_compile_attempts = 0;
static double g_stat_compile_ms = 0.0;
static double g_stat_compile_max_ms = 0.0;
static double g_stat_start_ms = 0.0;
static volatile long g_stats_dumped = 0;

/* 可选：统计 compiled 代码经 stub 进入的调用点分布（CSG_CSIT_CALLSTATS=1 时启用）。
   用于定位 csit_rt_invoke* 的最大来源，正常关闭时仅一次分支预测失败判断。 */
#define CSIT_CALLSTAT_CAP 65536
typedef struct { CpMethodRes *key; unsigned long long n; } CsitCallStat;
static CsitCallStat *g_callstat_tab = NULL;
static volatile long g_callstat_lock = 0;
static int g_callstat_on = -1;

static void callstat_inc(CpMethodRes *mr) {
    if (!mr) return;
    if (g_callstat_on < 0) {
        const char *e = getenv("CSG_CSIT_CALLSTATS");
        g_callstat_on = (e && e[0] && strcmp(e, "0") != 0) ? 1 : 0;
        if (g_callstat_on) {
            g_callstat_tab = (CsitCallStat *)calloc(CSIT_CALLSTAT_CAP, sizeof(CsitCallStat));
            if (!g_callstat_tab) g_callstat_on = 0;
        }
    }
    if (!g_callstat_on || !g_callstat_tab) return;
    uintptr_t v = (uintptr_t)mr;
    uint32_t pos = (uint32_t)((v >> 4) * 2654435761u) & (CSIT_CALLSTAT_CAP - 1);
    for (int probe = 0; probe < 64; probe++) {
        if (g_callstat_tab[pos].key == mr) { g_callstat_tab[pos].n++; return; }
        if (!g_callstat_tab[pos].key) {
            /* 单线程写入热点桶即可（近似统计，允许并发丢少量计数） */
            g_callstat_tab[pos].key = mr;
            g_callstat_tab[pos].n++;
            return;
        }
        pos = (pos + 1) & (CSIT_CALLSTAT_CAP - 1);
    }
}

static void callstat_dump(void) {
    if (!g_callstat_tab) return;
    static const int TOP = 36;
    int *idx = (int *)malloc((size_t)CSIT_CALLSTAT_CAP * sizeof(int));
    unsigned long long *cnt = (unsigned long long *)malloc((size_t)CSIT_CALLSTAT_CAP * sizeof(unsigned long long));
    if (!idx || !cnt) { free(idx); free(cnt); return; }
    int n = 0;
    for (int i = 0; i < CSIT_CALLSTAT_CAP; i++) {
        if (g_callstat_tab[i].key && g_callstat_tab[i].n) {
            idx[n] = i;
            cnt[n] = g_callstat_tab[i].n;
            n++;
        }
    }
    for (int i = 0; i < n; i++) { /* 小顶堆思路简化：部分选择排序取 top */
        if (i >= TOP) break;
        int best = i;
        for (int j = i + 1; j < n; j++) if (cnt[j] > cnt[best]) best = j;
        if (best != i) {
            int ti = idx[i]; idx[i] = idx[best]; idx[best] = ti;
            unsigned long long tc = cnt[i]; cnt[i] = cnt[best]; cnt[best] = tc;
        }
    }
    int show = n < TOP ? n : TOP;
    for (int i = 0; i < show; i++) {
        CsitCallStat *e = &g_callstat_tab[idx[i]];
        CpMethodRes *mr = e->key;
        const MethodInfo *tm = mr->m ? mr->m : mr->ic_m;
        fprintf(stderr, "[callstat] n=%llu %s.%s%s ft=%u st=%u kind=%u argc=%d triv=%d cstate=%d p0=%u p1=%u sv=%u recv=%s\n",
                e->n,
                mr->owner ? mr->owner : "?", mr->name ? mr->name : "?", mr->desc ? mr->desc : "?",
                (unsigned)mr->fast_tag, (unsigned)mr->state, (unsigned)mr->kind, mr->argc,
                tm ? (int)tm->trivial_kind : -9,
                ((mr->ic_m && mr->ic_m->csit_state == 1) || (mr->m && mr->m->csit_state == 1)) ? 1 : 0,
                (unsigned)mr->pad0, (unsigned)mr->pad1, (unsigned)mr->sv_tag,
                mr->ic_recv && mr->ic_recv->name ? mr->ic_recv->name : (mr->decl && mr->decl->name ? mr->decl->name : "-"));
    }
    free(idx);
    free(cnt);
}

static int csit_stats_env_on(void) {
    const char *e = getenv("CSG_CSIT_STATS");
    return (e && e[0] && strcmp(e, "0") != 0) ? 1 : 0;
}

#if defined(_WIN32) || defined(__CYGWIN__)
static volatile LONG g_stats_io_lock = 0;
static volatile LONG g_stats_reporter_stop = 0;

static void csit_stats_write_line(const char *tag) {
    if (!csit_stats_env_on()) return;
    double now = csit_now_ms();
    double wall = (g_stat_start_ms > 0.0 && now >= g_stat_start_ms) ? (now - g_stat_start_ms) : 0.0;
    double avg = g_stat_compile_attempts
                     ? (g_stat_compile_ms / (double)g_stat_compile_attempts)
                     : 0.0;
    char line[768];
    int n = snprintf(line, sizeof(line),
                     "[csit] compiled=%lu skipped=%lu bc_kb=%.1f native_kb=%.1f "
                     "enters=%lu deopts=%lu sv=%lu ss=%lu si=%lu rv=%lu rr=%lu inl=%lu attempts=%lu compile_ms=%.2f "
                     "avg_compile_ms=%.3f max_compile_ms=%.2f wall_ms=%.1f tag=%s\n",
                     g_stat_compiled, g_stat_skipped,
                     (double)g_stat_bc_bytes / 1024.0,
                     (double)g_stat_nt_bytes / 1024.0,
                     g_csit_stat_enters, g_csit_stat_deopts, g_csit_stat_stub_virt, g_csit_stat_stub_stat, g_csit_stat_stub_iface, g_csit_stat_cret_void, g_csit_stat_cret_val,
                     csit_stat_inline_sites(),
                     g_stat_compile_attempts, g_stat_compile_ms, avg,
                     g_stat_compile_max_ms, wall, tag ? tag : "");
    if (n <= 0) return;
    if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;
    while (InterlockedExchange(&g_stats_io_lock, 1) != 0) Sleep(0);
    const char *out = getenv("CSG_CSIT_STATS_OUT");
    if (out && out[0]) {
        FILE *fp = fopen(out, "a");
        if (fp) {
            fwrite(line, 1, (size_t)n, fp);
            fflush(fp);
            fclose(fp);
        }
    } else {
        fwrite(line, 1, (size_t)n, stderr);
        fflush(stderr);
    }
    InterlockedExchange(&g_stats_io_lock, 0);
    callstat_dump();
    csit_deopt_reason_dump();
}

static DWORD WINAPI csit_stats_reporter_thread(LPVOID arg) {
    int ms = (int)(intptr_t)arg;
    if (ms < 200) ms = 200;
    for (;;) {
        int rem = ms;
        while (rem > 0) {
            int sl = rem > 100 ? 100 : rem;
            Sleep((DWORD)sl);
            rem -= sl;
            if (g_stats_reporter_stop) return 0;
        }
        csit_stats_write_line("periodic");
    }
}

static void csit_stats_maybe_start_reporter(void) {
    static int started = 0;
    if (started || !csit_stats_env_on()) return;
    const char *m = getenv("CSG_CSIT_STATS_MS");
    if (!m || !m[0]) return;
    int ms = atoi(m);
    if (ms <= 0) return;
    started = 1;
    InterlockedExchange(&g_stats_reporter_stop, 0);
    HANDLE th = CreateThread(NULL, 0, csit_stats_reporter_thread,
                             (LPVOID)(intptr_t)ms, 0, NULL);
    if (th) CloseHandle(th);
}
#else
static void csit_stats_write_line(const char *tag) {
    if (!csit_stats_env_on()) return;
    double now = csit_now_ms();
    double wall = (g_stat_start_ms > 0.0 && now >= g_stat_start_ms) ? (now - g_stat_start_ms) : 0.0;
    double avg = g_stat_compile_attempts
                     ? (g_stat_compile_ms / (double)g_stat_compile_attempts)
                     : 0.0;
    FILE *fp = stderr;
    fprintf(fp,
            "[csit] compiled=%lu skipped=%lu bc_kb=%.1f native_kb=%.1f "
            "enters=%lu deopts=%lu sv=%lu ss=%lu si=%lu rv=%lu rr=%lu inl=%lu attempts=%lu compile_ms=%.2f "
            "avg_compile_ms=%.3f max_compile_ms=%.2f wall_ms=%.1f tag=%s\n",
            g_stat_compiled, g_stat_skipped,
            (double)g_stat_bc_bytes / 1024.0,
            (double)g_stat_nt_bytes / 1024.0,
            g_csit_stat_enters, g_csit_stat_deopts, g_csit_stat_stub_virt, g_csit_stat_stub_stat, g_csit_stat_stub_iface, g_csit_stat_cret_void, g_csit_stat_cret_val,
            csit_stat_inline_sites(),
            g_stat_compile_attempts, g_stat_compile_ms, avg,
            g_stat_compile_max_ms, wall, tag ? tag : "");
    fflush(fp);
    callstat_dump();
    csit_deopt_reason_dump();
}
static void csit_stats_maybe_start_reporter(void) {}
#endif

/* 每线程 C 硬件栈上的 CSIT 直调嵌套深度，避免深层 Java 递归耗尽原生栈。
   深度保存在持锁线程的 CsgvThreadState，热路径不再触发 emutls 调用。 */
#define CSIT_MAX_NATIVE_DEPTH 12

int csit_enabled(void) {
#if CSIT_ARCH_X64
    static int s_en = -1;
    if (__builtin_expect(s_en < 0, 0)) {
        const char *e = getenv("CSG_CSIT");
        s_en = (e && strcmp(e, "0") == 0) ? 0 : 1;
    }
    return s_en;
#else
    return 0;
#endif
}

uint32_t csit_threshold(void) {
    static uint32_t s_th = 0;
    if (__builtin_expect(s_th == 0, 0)) {
        const char *e = getenv("CSG_CSIT_THRESHOLD");
        int v = e ? atoi(e) : 64;
        if (v < 1) v = 1;
        s_th = (uint32_t)v;
    }
    return s_th;
}

void *csit_alloc_exec(size_t size) {
    if (size == 0) return NULL;
    size_t aligned = (size + 15u) & ~(size_t)15u;
    if (aligned > CSIT_CHUNK_SIZE) return NULL;

    for (int i = 0; i < g_chunk_count; i++) {
        if (g_chunks[i].used + aligned <= g_chunks[i].cap) {
            void *p = g_chunks[i].base + g_chunks[i].used;
            g_chunks[i].used += aligned;
            return p;
        }
    }
    if (g_chunk_count >= CSIT_MAX_CHUNKS) return NULL;

#if defined(_WIN32) || defined(__CYGWIN__)
    uint8_t *mem = (uint8_t *)VirtualAlloc(NULL, CSIT_CHUNK_SIZE,
                                           MEM_COMMIT | MEM_RESERVE,
                                           PAGE_EXECUTE_READWRITE);
    if (!mem) return NULL;
#else
    uint8_t *mem = (uint8_t *)mmap(NULL, CSIT_CHUNK_SIZE,
                                   PROT_READ | PROT_WRITE | PROT_EXEC,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == (uint8_t *)-1) return NULL;
#endif
    int idx = g_chunk_count;
    g_chunks[idx].base = mem;
    g_chunks[idx].cap = CSIT_CHUNK_SIZE;
    g_chunks[idx].used = aligned;
    g_chunk_count = idx + 1;
    return mem;
}

int csit_pc_in_cache(unsigned long long rip) {
    int n = g_chunk_count;
    for (int i = 0; i < n; i++) {
        unsigned long long lo = (unsigned long long)(uintptr_t)g_chunks[i].base;
        unsigned long long hi = lo + (unsigned long long)g_chunks[i].used;
        if (rip >= lo && rip < hi) return 1;
    }
    return 0;
}

void csit_reset_run(void) {
    for (int i = 0; i < g_chunk_count; i++) {
        g_chunks[i].used = 0;
    }
    g_stat_compiled = 0;
    g_stat_skipped  = 0;
    g_stat_bc_bytes = 0;
    g_stat_nt_bytes = 0;
    g_csit_stats_on = csit_stats_env_on();
    g_csit_stat_enters   = 0;
    g_csit_stat_deopts   = 0;
    g_stat_compile_attempts = 0;
    g_stat_compile_ms = 0.0;
    g_stat_compile_max_ms = 0.0;
    g_stat_start_ms = csit_now_ms();
    CSIT_XCHG_LONG(&g_stats_dumped, 0);
    csit_stats_maybe_start_reporter();
}

void csit_stat_compiled(uint32_t bc_bytes, uint32_t native_bytes) {
    g_stat_compiled++;
    g_stat_bc_bytes += bc_bytes;
    g_stat_nt_bytes += native_bytes;
}

void csit_stat_skipped(void) { g_stat_skipped++; }

void csit_stat_compile_attempt(double ms) {
    g_stat_compile_attempts++;
    if (ms > 0.0) {
        g_stat_compile_ms += ms;
        if (ms > g_stat_compile_max_ms) g_stat_compile_max_ms = ms;
    }
}


void csit_dump_stats_if_enabled(void) {
    if (!csit_stats_env_on()) return;
    if (CSIT_XCHG_LONG(&g_stats_dumped, 1) != 0) return;
#if defined(_WIN32) || defined(__CYGWIN__)
    InterlockedExchange(&g_stats_reporter_stop, 1);
#endif
    csit_stats_write_line("exit");
}

/* 当前线程是否处于需要协作式抢占的后台 Java 线程 */
static inline int csit_cur_preempt_on(Vm *vm) {
#if defined(_WIN32) || defined(__CYGWIN__)
    CsgvThreadState *ts = vm ? vm->active_ts : NULL;
    return (ts && ts->vm == vm && !ts->is_main) ? 1 : 0;
#else
    (void)vm;
    return 0;
#endif
}

/* 当快路径压入子帧后，若嵌套层数安全且子方法具备（或刚达到阈值可编译）CSIT 代码，
 * 直接在当前 C 栈内驱动子帧原生执行，子方法正常 return 后调用者无需退帧即可原地继续。 */
static CSG_FORCE_INLINE int csit_drive_pushed_frame(Vm *vm, int caller_fc, uint32_t expect_pc,
                                   unsigned long seq0, int cl0) {
    int *depth = vm_csit_depth_ptr(vm);
    if (*depth >= CSIT_MAX_NATIVE_DEPTH) return CSIT_RET_CONT;
    int preempt = csit_cur_preempt_on(vm);
    if (preempt && vm->stopping) return CSIT_RET_CONT;

    Frame *top = &vm->frames[vm->frame_count - 1];
    MethodInfo *tm = (MethodInfo *)top->method;
    if (!tm) return CSIT_RET_CONT;
    if (tm->csit_state == 0) {
        if (++tm->csit_hits >= csit_threshold() && top->owner && &top->owner->cf == top->clazz) {
            csit_compile_method(vm, top->owner, tm);
        }
    }
    if (tm->csit_state != 1 || !tm->csit_meta) return CSIT_RET_CONT;
    const CsitMethod *csm = (const CsitMethod *)tm->csit_meta;
    Frame *cur = top;
    const MethodInfo *cm = tm;

    (*depth)++;
    for (;;) {
        if (preempt && vm->stopping) {
            (*depth)--;
            return CSIT_RET_CONT;
        }
        uint32_t cur_pc = cur->pc;
        const void *resume_rip = NULL;
        if (cur_pc != 0) {
            if (cur_pc >= csm->bc_len) {
                (*depth)--;
                csit_stat_deopt();
                return CSIT_RET_CONT;
            }
            uint32_t off = csm->entry_off[cur_pc];
            if (off == 0) {
                (*depth)--;
                csit_stat_deopt();
                return CSIT_RET_CONT;
            }
            resume_rip = (const void *)(csm->code_base + off);
        }
        csit_stat_enter();
        int r = csm->fn(vm, cur, resume_rip, preempt);
        if (r == CSIT_RET_ERR) {
            (*depth)--;
            return CSIT_RET_ERR;
        }
        if (r == CSIT_RET_DEOPT) {
            /* 子帧遇到单条需解释指令：交还外层 exec_loop 解释一步后再重入 */
            csit_stat_deopt();
            (*depth)--;
            return CSIT_RET_CONT;
        }
        if (r == CSIT_RET_DONE) {
            (*depth)--;
            return CSIT_RET_DONE;
        }
        if (vm->frame_count <= caller_fc) break;
        /* 若子帧在向后跳转回边因后台抢占预算用尽返回 CONT（仍在同一子帧），交还外层让步 */
        if (preempt && &vm->frames[vm->frame_count - 1] == cur) {
            (*depth)--;
            return CSIT_RET_CONT;
        }
        cur = &vm->frames[vm->frame_count - 1];
        cm = cur->method;
        if (!cm || cm->csit_state != 1 || !cm->csit_meta) {
            (*depth)--;
            return CSIT_RET_CONT;
        }
        csm = (const CsitMethod *)cm->csit_meta;
    }
    (*depth)--;

    if (vm->frame_count != caller_fc || vm->pending_clinit_exc != cl0)
        return CSIT_RET_CONT;
    if (vm_exc_dispatch_seq(vm) != seq0 && vm_last_exc_handler_idx(vm) < caller_fc)
        return CSIT_RET_CONT;
    if (vm->frames[caller_fc - 1].pc != expect_pc)
        return CSIT_RET_CONT;
    return CSIT_STAY;
}

/* 检验慢路径/内建调用结束后是否仍在原帧正常落回 next_pc */
static inline int csit_finish_sync_call(Vm *vm, Frame *f, int fc0, uint32_t next_pc,
                                        unsigned long seq0, int cl0, int rc) {
    if (rc != 0) return CSIT_RET_ERR;
    if (vm->frame_count != fc0 || vm_exc_dispatch_seq(vm) != seq0 || vm->pending_clinit_exc != cl0) {
        if (vm->frame_count == fc0 + 1 && vm_exc_dispatch_seq(vm) == seq0 &&
            vm->pending_clinit_exc == cl0 && f->pc == next_pc) {
            return csit_drive_pushed_frame(vm, fc0, next_pc, seq0, cl0);
        }
        return CSIT_RET_CONT;
    }
    return (f->pc == next_pc) ? CSIT_STAY : CSIT_RET_CONT;
}

int CSIT_MS_ABI csit_rt_invokevirtual(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx) {
    g_csit_stat_stub_virt++;
    if (__builtin_expect(g_callstat_on != 0, 0)) callstat_inc(mres);

    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t idx = (uint16_t)(at_idx & 0xFFFFu);
    uint32_t next_pc = at + 3u;
    int fc0;
    unsigned long seq0;
    int cl0;

    vm->cur_at = at;
    f->pc = at + 1u;

    if (mres) {
        if (mres->fast_tag != 0 && f->sp >= mres->argc + 1) {
            if (mres->fast_tag == 1) {
                fc0 = vm->frame_count;
                seq0 = vm_exc_dispatch_seq(vm);
                cl0 = vm->pending_clinit_exc;
                unsigned long es = seq0;
                int sbi = string_virtual_builtin(vm, f, mres->owner, mres->name,
                                                 mres->desc, mres->argc, at, mres->sv_tag);
                if (sbi < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                if (sbi > 0) {
                    if (vm_exc_dispatch_seq(vm) != es)
                        return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
                    f->pc = next_pc;
                    if (vm->frame_count == fc0 && vm->pending_clinit_exc == cl0) return CSIT_STAY;
                    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
                }
                if (mres->pad0) {
                    int vfr = virt_fast_builtin(vm, f, mres);
                    if (vfr < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                    if (vfr > 0) { f->pc = next_pc; return CSIT_STAY; }
                }
            } else if (mres->fast_tag == 7) {
                int vfr = virt_fast_builtin(vm, f, mres);
                if (vfr < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                if (vfr > 0) { f->pc = next_pc; return CSIT_STAY; }
            } else if (mres->fast_tag == 3) {
                f->pc = next_pc;
                fc0 = vm->frame_count;
                seq0 = vm_exc_dispatch_seq(vm);
                cl0 = vm->pending_clinit_exc;
                int ur = unsafe_invoke_fast(vm, f, mres, at);
                if (ur != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
            } else if (mres->fast_tag == 4) {
                if (base64_encode_block_fast(vm, f) > 0) {
                    f->pc = next_pc;
                    return CSIT_STAY;
                }
            } else if (mres->fast_tag == 5) {
                Value vrv = f->stack[f->sp - 1 - mres->argc];
                Obj *vro = (vrv.kind == VAL_REF) ? heap_get(vm, vrv.data) : NULL;
                if (vro && vro->kind == OBJ_VAR_HANDLE) {
                    f->pc = next_pc;
                    fc0 = vm->frame_count;
                    seq0 = vm_exc_dispatch_seq(vm);
                    cl0 = vm->pending_clinit_exc;
                    if (var_handle_invoke(vm, f, mres->name, mres->desc, mres->argc) != 0) {
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
                }
            } else if (mres->fast_tag == 6) {
                Value frv = f->stack[f->sp - 1 - mres->argc];
                Obj *fro = (frv.kind == VAL_REF) ? heap_get(vm, frv.data) : NULL;
                if (fro && fro->kind == OBJ_VAR_HANDLE) {
                    f->pc = next_pc;
                    fc0 = vm->frame_count;
                    seq0 = vm_exc_dispatch_seq(vm);
                    cl0 = vm->pending_clinit_exc;
                    if (field_updater_invoke(vm, f, mres->name, mres->desc, mres->argc) != 0) {
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
                }
            }
        }
        if (mres->state == 1 && mres->kind == 0 &&
            mres->ic_recv && f->sp >= mres->argc + 1) {
            int ac = mres->argc;
            Value rv = f->stack[f->sp - 1 - ac];
            LoadedClass *td = NULL;
            const MethodInfo *tm = NULL;
            Obj *ri = (rv.kind == VAL_REF) ? heap_get(vm, rv.data) : NULL;
            if (ri && ri->kind == OBJ_STRING && !ri->is_fake &&
                mres->ic_recv && mres->ic_recv->is_string_class &&
                string_materialize_real(vm, rv.data) == 0)
                ri = heap_get(vm, rv.data);
            if (ri && ri->kind == OBJ_INSTANCE && !ri->is_fake && ri->inst_class &&
                cp_pic_lookup(mres, ri->inst_class, &td, &tm) &&
                !ri->inst_class->is_inet_class) {
                if (!mres->ic_entry) mres->ic_entry = cp_csit_entry(tm);
                if (tm->access_flags & ACC_NATIVE) {
                    f->pc = next_pc;
                    fc0 = vm->frame_count;
                    seq0 = vm_exc_dispatch_seq(vm);
                    cl0 = vm->pending_clinit_exc;
                    int nr = native_invoke(vm, f, td, tm, ac, 1, at);
                    if (nr != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
                }
                if (!(tm->access_flags & ACC_ABSTRACT) && tm->code) {
                    int triv = vm_try_trivial_call(f, tm, td, ri, ac, 1);
                    if (triv < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                    if (triv > 0) { f->pc = next_pc; return CSIT_STAY; }
                    if (vm->frame_count >= FRAME_CAP) {
                        fprintf(stderr, "csgv: call stack overflow\n");
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    Frame *nf = &vm->frames[vm->frame_count];
                    f->pc = next_pc;
                    if (frame_begin_call(vm, nf, tm, td, f, ac, 1, at) != 0) {
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    if ((tm->access_flags & ACC_SYNCHRONIZED) &&
                        frame_enter_sync(vm, nf) != 0) {
                        frame_release(nf);
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    fc0 = vm->frame_count;
                    seq0 = vm_exc_dispatch_seq(vm);
                    cl0 = vm->pending_clinit_exc;
                    vm->frame_count++;
                    return csit_drive_pushed_frame(vm, fc0, next_pc, seq0, cl0);
                }
            }
        }
    }
    fc0 = vm->frame_count;
    seq0 = vm_exc_dispatch_seq(vm);
    cl0 = vm->pending_clinit_exc;
    int sr = vm_invokevirtual_slow(vm, f, idx, mres, at);
    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, sr);
}

int CSIT_MS_ABI csit_rt_invokespecial(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx) {
    if (__builtin_expect(g_callstat_on != 0, 0)) callstat_inc(mres);
    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t idx = (uint16_t)(at_idx & 0xFFFFu);
    uint32_t next_pc = at + 3u;
    int fc0;
    unsigned long seq0;
    int cl0;

    vm->cur_at = at;
    f->pc = at + 1u;

    if (mres && mres->fast_tag == 4 && base64_encode_block_fast(vm, f) > 0) {
        f->pc = next_pc;
        return CSIT_STAY;
    }
    if (mres && mres->state == 1 && mres->kind == 1 &&
        mres->m && mres->lc && mres->decl &&
        mres->lc->init_state == CL_INIT_DONE &&
        mres->decl->init_state == CL_INIT_DONE &&
        f->sp >= mres->argc + 1) {
        int ac = mres->argc;
        Value sv = f->stack[f->sp - 1 - ac];
        if (sv.kind == VAL_REF) {
            const MethodInfo *tm = mres->m;
            if (tm->access_flags & ACC_NATIVE) {
                f->pc = next_pc;
                fc0 = vm->frame_count;
                seq0 = vm_exc_dispatch_seq(vm);
                cl0 = vm->pending_clinit_exc;
                int nr = native_invoke(vm, f, mres->decl, tm, ac, 1, at);
                if (nr != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
            }
            if (tm->code) {
                Obj *sri = heap_get(vm, sv.data);
                int triv = vm_try_trivial_call(f, tm, mres->decl,
                                               (sri && sri->kind == OBJ_INSTANCE) ? sri : NULL,
                                               ac, 1);
                if (triv < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                if (triv > 0) { f->pc = next_pc; return CSIT_STAY; }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    exec_fail_dbg(vm, __LINE__);
                    return CSIT_RET_ERR;
                }
                Frame *nf = &vm->frames[vm->frame_count];
                f->pc = next_pc;
                if (frame_begin_call(vm, nf, tm, mres->decl, f, ac, 1, at) != 0) {
                    exec_fail_dbg(vm, __LINE__);
                    return CSIT_RET_ERR;
                }
                if ((tm->access_flags & ACC_SYNCHRONIZED) &&
                    frame_enter_sync(vm, nf) != 0) {
                    frame_release(nf);
                    exec_fail_dbg(vm, __LINE__);
                    return CSIT_RET_ERR;
                }
                fc0 = vm->frame_count;
                seq0 = vm_exc_dispatch_seq(vm);
                cl0 = vm->pending_clinit_exc;
                vm->frame_count++;
                return csit_drive_pushed_frame(vm, fc0, next_pc, seq0, cl0);
            }
        }
    }
    fc0 = vm->frame_count;
    seq0 = vm_exc_dispatch_seq(vm);
    cl0 = vm->pending_clinit_exc;
    int sr = vm_invokespecial_slow(vm, f, idx, mres, at);
    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, sr);
}

int CSIT_MS_ABI csit_rt_invokestatic(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx) {
    g_csit_stat_stub_stat++;
    if (__builtin_expect(g_callstat_on != 0, 0)) callstat_inc(mres);
    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t idx = (uint16_t)(at_idx & 0xFFFFu);
    uint32_t next_pc = at + 3u;
    int fc0;
    unsigned long seq0;
    int cl0;

    vm->cur_at = at;
    f->pc = at + 1u;

    if (mres) {
        if (mres->state == 1 && mres->kind == 2 && mres->is_static &&
            !(mres->decl && mres->decl->is_inet_class) &&
            mres->m && mres->lc && mres->decl &&
            mres->lc->init_state == CL_INIT_DONE &&
            mres->decl->init_state == CL_INIT_DONE &&
            f->sp >= mres->argc) {
            int ac = mres->argc;
            const MethodInfo *tm = mres->m;
            if (tm->access_flags & ACC_NATIVE) {
                f->pc = next_pc;
                fc0 = vm->frame_count;
                seq0 = vm_exc_dispatch_seq(vm);
                cl0 = vm->pending_clinit_exc;
                int nr = native_invoke(vm, f, mres->decl, tm, ac, 0, at);
                if (nr != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
            }
            if (tm->code) {
                int triv = vm_try_trivial_call(f, tm, mres->decl, NULL, ac, 0);
                if (triv < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                if (triv > 0) { f->pc = next_pc; return CSIT_STAY; }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    exec_fail_dbg(vm, __LINE__);
                    return CSIT_RET_ERR;
                }
                Frame *nf = &vm->frames[vm->frame_count];
                f->pc = next_pc;
                if (frame_begin_call(vm, nf, tm, mres->decl, f, ac, 0, at) != 0) {
                    exec_fail_dbg(vm, __LINE__);
                    return CSIT_RET_ERR;
                }
                if ((tm->access_flags & ACC_SYNCHRONIZED) &&
                    frame_enter_sync(vm, nf) != 0) {
                    frame_release(nf);
                    exec_fail_dbg(vm, __LINE__);
                    return CSIT_RET_ERR;
                }
                fc0 = vm->frame_count;
                seq0 = vm_exc_dispatch_seq(vm);
                cl0 = vm->pending_clinit_exc;
                vm->frame_count++;
                return csit_drive_pushed_frame(vm, fc0, next_pc, seq0, cl0);
            }
        } else if (mres->fast_tag == 8 && f->sp >= mres->argc) {
            f->pc = next_pc;
            fc0 = vm->frame_count;
            seq0 = vm_exc_dispatch_seq(vm);
            cl0 = vm->pending_clinit_exc;
            if (static_fast_builtin(vm, f, mres, at) != 0) {
                exec_fail_dbg(vm, __LINE__);
                return CSIT_RET_ERR;
            }
            return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
        } else if (mres->fast_tag == 2 && mres->lc &&
                   mres->lc->init_state == CL_INIT_DONE && f->sp >= mres->argc) {
            fc0 = vm->frame_count;
            seq0 = vm_exc_dispatch_seq(vm);
            cl0 = vm->pending_clinit_exc;
            unsigned long es = seq0;
            int sbi = string_static_builtin(vm, f, mres->owner, mres->name,
                                            mres->desc, mres->argc, &mres->sv_tag);
            if (sbi < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
            if (sbi > 0) {
                if (vm_exc_dispatch_seq(vm) == es) f->pc = next_pc;
                return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
            }
        }
    }
    fc0 = vm->frame_count;
    seq0 = vm_exc_dispatch_seq(vm);
    cl0 = vm->pending_clinit_exc;
    int sr = vm_invokestatic_slow(vm, f, idx, mres, at);
    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, sr);
}

int CSIT_MS_ABI csit_rt_invokeinterface(Vm *vm, Frame *f, CpMethodRes *mres, uint64_t at_idx) {
    g_csit_stat_stub_iface++;
    if (__builtin_expect(g_callstat_on != 0, 0)) callstat_inc(mres);
    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t idx = (uint16_t)(at_idx & 0xFFFFu);
    uint32_t next_pc = at + 5u;
    int fc0;
    unsigned long seq0;
    int cl0;

    vm->cur_at = at;
    f->pc = at + 1u;

    if (mres && mres->state == 1 && mres->kind == 3 &&
        mres->ic_recv && f->sp >= mres->argc + 1) {
        int ac = mres->argc;
        Value rv = f->stack[f->sp - 1 - ac];
        if (rv.kind == VAL_REF) {
            Obj *ri = heap_get(vm, rv.data);
            LoadedClass *td = NULL;
            const MethodInfo *tm = NULL;
            if (ri && ri->kind == OBJ_STRING && !ri->is_fake &&
                mres->ic_recv && mres->ic_recv->is_string_class &&
                string_materialize_real(vm, rv.data) == 0)
                ri = heap_get(vm, rv.data);
            if (ri && ri->kind == OBJ_INSTANCE && !ri->is_fake && ri->inst_class &&
                cp_pic_lookup(mres, ri->inst_class, &td, &tm)) {
                if (!mres->ic_entry) mres->ic_entry = cp_csit_entry(tm);
                if (tm->access_flags & ACC_NATIVE) {
                    f->pc = next_pc;
                    fc0 = vm->frame_count;
                    seq0 = vm_exc_dispatch_seq(vm);
                    cl0 = vm->pending_clinit_exc;
                    int nr = native_invoke(vm, f, td, tm, ac, 1, at);
                    if (nr != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, 0);
                }
                if (!(tm->access_flags & ACC_ABSTRACT) && tm->code) {
                    int triv = vm_try_trivial_call(f, tm, td, ri, ac, 1);
                    if (triv < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
                    if (triv > 0) { f->pc = next_pc; return CSIT_STAY; }
                    if (vm->frame_count >= FRAME_CAP) {
                        fprintf(stderr, "csgv: call stack overflow\n");
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    Frame *nf = &vm->frames[vm->frame_count];
                    f->pc = next_pc;
                    if (frame_begin_call(vm, nf, tm, td, f, ac, 1, at) != 0) {
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    if ((tm->access_flags & ACC_SYNCHRONIZED) &&
                        frame_enter_sync(vm, nf) != 0) {
                        frame_release(nf);
                        exec_fail_dbg(vm, __LINE__);
                        return CSIT_RET_ERR;
                    }
                    fc0 = vm->frame_count;
                    seq0 = vm_exc_dispatch_seq(vm);
                    cl0 = vm->pending_clinit_exc;
                    vm->frame_count++;
                    return csit_drive_pushed_frame(vm, fc0, next_pc, seq0, cl0);
                }
            }
        }
    }
    fc0 = vm->frame_count;
    seq0 = vm_exc_dispatch_seq(vm);
    cl0 = vm->pending_clinit_exc;
    int sr = vm_invokeinterface_slow(vm, f, idx, mres, at);
    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, sr);
}

int CSIT_MS_ABI csit_rt_invokedynamic(Vm *vm, Frame *f, uint64_t at_idx) {
    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t idx = (uint16_t)(at_idx & 0xFFFFu);
    uint32_t next_pc = at + 5u;
    int fc0 = vm->frame_count;
    unsigned long seq0 = vm_exc_dispatch_seq(vm);
    int cl0 = vm->pending_clinit_exc;

    vm->cur_at = at;
    if (at + 5u > f->code_len || !f->clazz) {
        exec_fail_dbg(vm, __LINE__);
        return CSIT_RET_ERR;
    }
    if (f->code[at + 3u] != 0 || f->code[at + 4u] != 0) {
        fprintf(stderr, "csgv: invokedynamic: nonzero reserved bytes\n");
        exec_fail_dbg(vm, __LINE__);
        return CSIT_RET_ERR;
    }
    f->pc = next_pc;
    struct CsgCallSite *cs = NULL;
    if (indy_link(vm, f->owner, idx, &cs) != 0) {
        exec_fail_dbg(vm, __LINE__);
        return CSIT_RET_ERR;
    }
    int ir = indy_invoke(vm, f, cs);
    return csit_finish_sync_call(vm, f, fc0, next_pc, seq0, cl0, ir);
}

void CSIT_MS_ABI csit_dbg_slow(Vm *vm, uint64_t tag, uint64_t sp, CpMethodRes *mr) {
    static unsigned long n = 0;
    n++;
    if (!getenv("CSG_CSIT_DBG2")) return;
    if (!(n <= 4 || (n % 5000000ul) == 0)) return;
    int fc = vm->frame_count;
    int lcap = (vm->frame_depth && fc >= 0) ? vm->frame_depth[fc].locals_cap : -1;
    int scap = (vm->frame_depth && fc >= 0) ? vm->frame_depth[fc].stack_cap : -1;
    fprintf(stderr, "[dbg-slow tag=%llu fc=%d sp=%llu state=%d kind=%d tag=%d argc=%d | "
                    "mdl=%d msl=%d mstate=%d mmeta=%p lcap=%d scap=%d]\n",
            (unsigned long long)tag, fc, (unsigned long long)sp,
            mr ? mr->state : -1, mr ? mr->kind : -1, mr ? mr->fast_tag : -1, mr ? mr->argc : -1,
            mr && mr->m ? (int)mr->m->max_locals : -1,
            mr && mr->m ? (int)mr->m->max_stack : -1,
            mr && mr->m ? (int)mr->m->csit_state : -1,
            mr && mr->m ? mr->m->csit_meta : NULL, lcap, scap);
}

void CSIT_MS_ABI csit_dbg_ret(Vm *vm, Frame *f, uint64_t tag) {
    static int n = 0;
    if (!getenv("CSG_CSIT_DBG") || n > 400) return;
    n++;
    const Frame *caller = (vm->frame_count > 1) ? &vm->frames[vm->frame_count - 2] : NULL;
    const char *mn = (f->method && f->clazz) ? cf_utf8((const ClassFile *)f->clazz,
                                                       f->method->name_index)
                                             : "?";
    fprintf(stderr, "[dbg-ret tag=%llu fc=%d callee=%s code_len=%u sp=%d | caller_pc=%u caller_sp=%d caller_len=%u]\n",
            (unsigned long long)tag, vm->frame_count, mn ? mn : "?", f->code_len, f->sp,
            caller ? caller->pc : 0u, caller ? caller->sp : 0,
            caller ? caller->code_len : 0u);
}

int CSIT_MS_ABI csit_rt_return_void(Vm *vm, Frame *f) {
    g_csit_stat_cret_void++;
    if (__builtin_expect(vm->frame_count > 1, 1)) {
        frame_pop(vm, f);
        return CSIT_RET_CONT;
    }
    frame_leave_sync(vm, f);
    return CSIT_RET_DONE;
}

int CSIT_MS_ABI csit_rt_return_val(Vm *vm, Frame *f, uint32_t op) {
    g_csit_stat_cret_val++;
    if (__builtin_expect(f->sp < 1, 0)) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    Value value = f->stack[--f->sp];
    if (__builtin_expect(vm->frame_count > 1, 1)) {
        frame_pop(vm, f);
        Frame *caller = &vm->frames[vm->frame_count - 1];
        if (__builtin_expect(caller->sp >= caller->stack_cap, 0)) {
            exec_fail_dbg(vm, __LINE__);
            return CSIT_RET_ERR;
        }
        caller->stack[caller->sp++] = value;
        return CSIT_RET_CONT;
    }
    frame_leave_sync(vm, f);
    if (op == 0xb0u) printf("Result: <reference>\n");
    else if (value.kind == VAL_INT) printf("Result: %d\n", value.data);
    else if (value.kind == VAL_FLOAT) {
        printf("Result: ");
        print_float(value.fdata);
    } else printf("Result: <reference>\n");
    return CSIT_RET_DONE;
}

int CSIT_MS_ABI csit_rt_return_long(Vm *vm, Frame *f) {
    int64_t lv;
    if (pop_long(f, &lv) != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    if (vm->frame_count == 1) {
        frame_leave_sync(vm, f);
        printf("Result: %" PRId64 "\n", lv);
        return CSIT_RET_DONE;
    }
    frame_pop(vm, f);
    Frame *caller = &vm->frames[vm->frame_count - 1];
    if (push_long(caller, lv) != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    return CSIT_RET_CONT;
}

int CSIT_MS_ABI csit_rt_return_double(Vm *vm, Frame *f) {
    double dv;
    if (pop_double(f, &dv) != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    if (vm->frame_count == 1) {
        frame_leave_sync(vm, f);
        printf("Result: ");
        print_double(dv);
        return CSIT_RET_DONE;
    }
    frame_pop(vm, f);
    Frame *caller = &vm->frames[vm->frame_count - 1];
    if (push_double(caller, dv) != 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    return CSIT_RET_CONT;
}

int CSIT_MS_ABI csit_rt_new(Vm *vm, Frame *f, CpClassRes *cr, uint64_t at_idx) {
    uint32_t at = (uint32_t)(at_idx >> 16);
    (void)at_idx;
    vm->cur_at = at;

    if (cr && cr->lc && cr->lc->init_state == CL_INIT_DONE) {
        if (f->sp >= f->stack_cap) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
        LoadedClass *lc = cr->lc;
        int h = heap_alloc(vm, OBJ_INSTANCE);
        if (h < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
        (*heap_at(vm, h)).inst_class = lc;
        if (init_instance_slots(vm, heap_at(vm, h), lc) != 0) {
            exec_fail_dbg(vm, __LINE__);
            return CSIT_RET_ERR;
        }
        f->pc = at + 3u;
        f->stack[f->sp++] = v_ref(h);
        return CSIT_STAY;
    }
    f->pc = at;
    csit_stat_deopt();
    return CSIT_RET_DEOPT;
}

int CSIT_MS_ABI csit_rt_newarray(Vm *vm, Frame *f, uint32_t atype, uint32_t at) {
    vm->cur_at = at;
    if (f->sp < 1) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    int32_t len;
    if (value_as_int(&f->stack[f->sp - 1], &len) || len < 0) {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }
    ObjKind kind = OBJ_FREE;
    if (atype == 10u) kind = OBJ_INT_ARRAY;
    else if (atype == 11u) kind = OBJ_LONG_ARRAY;
    else if (atype == 6u) kind = OBJ_FLOAT_ARRAY;
    else if (atype == 7u) kind = OBJ_DOUBLE_ARRAY;
    else if (atype == 8u || atype == 4u) kind = OBJ_BYTE_ARRAY;
    else if (atype == 5u) kind = OBJ_CHAR_ARRAY;
    else if (atype == 9u) kind = OBJ_SHORT_ARRAY;
    else {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }

    int h = heap_alloc(vm, kind);
    if (h < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    Obj *ao = heap_at(vm, h);
    ao->length = len;
    ao->text_owned |= OBJ_FLAG_DATA_ARENA;
    size_t cnt = (size_t)(len > 0 ? len : 1);
    void *buf = NULL;
    if (kind == OBJ_LONG_ARRAY) buf = ao->longs = vm_arena_calloc(vm, cnt * sizeof(int64_t));
    else if (kind == OBJ_FLOAT_ARRAY) buf = ao->floats = vm_arena_calloc(vm, cnt * sizeof(float));
    else if (kind == OBJ_DOUBLE_ARRAY) buf = ao->doubles = vm_arena_calloc(vm, cnt * sizeof(double));
    else buf = ao->ints = vm_arena_calloc(vm, cnt * sizeof(int32_t));
    if (!buf) {
        fprintf(stderr, "csgv: out of memory\n");
        exec_fail_dbg(vm, __LINE__);
        return CSIT_RET_ERR;
    }
    f->pc = at + 2u;
    f->stack[f->sp - 1] = v_ref(h);
    return CSIT_STAY;
}

int CSIT_MS_ABI csit_rt_anewarray(Vm *vm, Frame *f, uint64_t at_idx) {
    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t cls = (uint16_t)(at_idx & 0xFFFFu);
    vm->cur_at = at;
    if (f->sp < 1 || !f->clazz) {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }
    const char *cls_name = NULL;
    if (cls > 0 && cls < f->clazz->cp_count && f->clazz->cp[cls].tag == 7)
        cls_name = cf_utf8(f->clazz, f->clazz->cp[cls].u.class_ref.name_index);
    int32_t len = 0;
    if (!cls_name || !cls_name[0] || value_as_int(&f->stack[f->sp - 1], &len) || len < 0) {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }

    int is_string = cls_name[0] == 'j' && strcmp(cls_name, "java/lang/String") == 0;
    int h = heap_alloc(vm, is_string ? OBJ_STRING_ARRAY : OBJ_REF_ARRAY);
    if (h < 0) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    Obj *ao = heap_at(vm, h);
    ao->length = len;
    if (!is_string) {
        ao->elem_kind = cls_name[0] == '[' ? OBJ_REF_ARRAY : OBJ_INSTANCE;
        ao->elem_cls = vm_arena_dup_str(vm, cls_name);
        if (!ao->elem_cls) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
        ao->text_owned |= OBJ_FLAG_ELEM_ARENA;
    }
    int32_t *refs = (int32_t *)vm_arena_alloc(vm, (size_t)(len > 0 ? len : 1) * sizeof(int32_t));
    if (!refs) { exec_fail_dbg(vm, __LINE__); return CSIT_RET_ERR; }
    ao->text_owned |= OBJ_FLAG_DATA_ARENA;
    for (int32_t i = 0; i < len; i++) refs[i] = -1;
    ao->refs = refs;
    f->pc = at + 3u;
    f->stack[f->sp - 1] = v_ref(h);
    return CSIT_STAY;
}

int CSIT_MS_ABI csit_rt_checkcast(Vm *vm, Frame *f, CpClassRes *cr, uint64_t at_idx) {
    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t idx = (uint16_t)(at_idx & 0xFFFFu);
    vm->cur_at = at;
    if (f->sp < 1 || !f->clazz) {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }
    Value *top = &f->stack[f->sp - 1];
    if (top->kind == VAL_NULL) {
        f->pc = at + 3u;
        return CSIT_STAY;
    }
    LoadedClass *tcl = cr ? cr->lc : NULL;
    const char *target = tcl ? tcl->name : cp_class_utf8(f->clazz, idx);
    if (!target) {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }
    if (!tcl && target[0] != '[' && !(cr && cr->lc_miss)) {
        tcl = cl_load(vm->loader, target);
        if (tcl) { if (cr) cr->lc = tcl; }
        else if (cr) cr->lc_miss = 1;
    }
    if (value_instanceof_ic(vm, top, target, tcl, cr)) {
        f->pc = at + 3u;
        return CSIT_STAY;
    }
    f->pc = at;
    csit_stat_deopt();
    return CSIT_RET_DEOPT;
}

int CSIT_MS_ABI csit_rt_instanceof(Vm *vm, Frame *f, CpClassRes *cr, uint64_t at_idx) {
    uint32_t at = (uint32_t)(at_idx >> 16);
    uint16_t idx = (uint16_t)(at_idx & 0xFFFFu);
    vm->cur_at = at;
    if (f->sp < 1 || !f->clazz) {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }
    LoadedClass *tcl = cr ? cr->lc : NULL;
    const char *target = tcl ? tcl->name : cp_class_utf8(f->clazz, idx);
    if (!target) {
        f->pc = at;
        csit_stat_deopt();
        return CSIT_RET_DEOPT;
    }
    Value val = f->stack[--f->sp];
    if (val.kind != VAL_NULL && !tcl && target[0] != '[' && !(cr && cr->lc_miss)) {
        tcl = cl_load(vm->loader, target);
        if (tcl) { if (cr) cr->lc = tcl; }
        else if (cr) cr->lc_miss = 1;
    }
    int yes = value_instanceof_ic(vm, &val, target, tcl, cr);
    f->stack[f->sp++] = v_int(yes ? 1 : 0);
    f->pc = at + 3u;
    return CSIT_STAY;
}

/* aastore：引用数组存储的完整语义（含类型检查与 NPE/AIOOBE/ArrayStoreException 投递）。
 * 合法快路径原地完成返回 STAY；异常已投递返回 CONT；其他形态回退解释器单步。 */
int CSIT_MS_ABI csit_rt_aastore(Vm *vm, Frame *f, uint32_t at) {
    int old_sp = f->sp;
    if (old_sp < 3) {
        f->pc = at;
        return CSIT_RET_DEOPT;
    }
    Value val = f->stack[old_sp - 1];
    Value iv  = f->stack[old_sp - 2];
    Value av  = f->stack[old_sp - 3];
    if (iv.kind != VAL_INT) { f->pc = at; return CSIT_RET_DEOPT; }
    if (av.kind != VAL_REF && av.kind != VAL_NULL) { f->pc = at; return CSIT_RET_DEOPT; }
    int32_t index = iv.data;
    vm->cur_at = at;

    Obj *o = NULL;
    if (av.kind == VAL_NULL || !(o = heap_get(vm, av.data)) || !o->refs ||
        !obj_is_ref_array(o->kind)) {
        /* 交给解释器：NPE / 非法引用 / 非数组类型错误信息保持一致 */
        f->pc = at;
        return CSIT_RET_DEOPT;
    }
    /* 与解释器一致：三槽先弹出，再进行下标/元素类型检查（可能抛异常） */
    f->sp = old_sp - 3;
    f->pc = at + 1u;
    if (index < 0 || index >= o->length) {
        if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), at) != 0) {
            exec_fail_dbg(vm, __LINE__);
            return CSIT_RET_ERR;
        }
        return CSIT_RET_CONT;
    }
    if (val.kind == VAL_NULL) {
        o->refs[index] = -1;
        return CSIT_STAY;
    }
    Obj *so = heap_get(vm, val.data);
    if (!so) {
        f->sp = old_sp;
        f->pc = at;
        return CSIT_RET_DEOPT;
    }
    int bad = 0;
    if (o->kind == OBJ_STRING_ARRAY) {
        if (!string_is_object(so)) bad = 1;
    } else if (o->elem_cls) {
        char want[256];
        if (o->elem_cls[0] == '[')
            snprintf(want, sizeof(want), "%s", o->elem_cls);
        else if (o->elem_kind == OBJ_REF_ARRAY)
            snprintf(want, sizeof(want), "[L%s;", o->elem_cls);
        else
            snprintf(want, sizeof(want), "%s", o->elem_cls);
        if (!value_instanceof(vm, &val, want)) bad = 1;
    } else if (so->kind != o->elem_kind) {
        bad = 1;
    }
    if (bad) {
        if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0) {
            exec_fail_dbg(vm, __LINE__);
            return CSIT_RET_ERR;
        }
        return CSIT_RET_CONT;
    }
    o->refs[index] = val.data;
    return CSIT_STAY;
}

const void *CSIT_MS_ABI csit_rt_tableswitch(Frame *f, const CsitMethod *cm, uint32_t at) {
    if (f->sp < 1) return NULL;
    int32_t key;
    if (value_as_int(&f->stack[f->sp - 1], &key)) return NULL;
    uint32_t pad = (4u - ((at + 1u) % 4u)) % 4u;
    if (at + 1u + pad + 12u > f->code_len) return NULL;
    const uint8_t *base = f->code + at + 1u + pad;
    int32_t jump = (int32_t)vm_u4(base);
    int32_t low = (int32_t)vm_u4(base + 4);
    int32_t high = (int32_t)vm_u4(base + 8);
    if (key >= low && key <= high) {
        const uint8_t *tab = base + 12;
        jump = (int32_t)vm_u4(tab + (size_t)(key - low) * 4u);
    }
    int32_t target = (int32_t)at + jump;
    if (target < 0 || (uint32_t)target >= cm->bc_len) return NULL;
    uint32_t off = cm->entry_off[(uint32_t)target];
    if (off == 0) return NULL;
    f->sp--;
    f->pc = (uint32_t)target;
    return (const void *)(cm->code_base + off);
}

const void *CSIT_MS_ABI csit_rt_lookupswitch(Frame *f, const CsitMethod *cm, uint32_t at) {
    if (f->sp < 1) return NULL;
    int32_t key;
    if (value_as_int(&f->stack[f->sp - 1], &key)) return NULL;
    uint32_t pad = (4u - ((at + 1u) % 4u)) % 4u;
    if (at + 1u + pad + 8u > f->code_len) return NULL;
    const uint8_t *base = f->code + at + 1u + pad;
    int32_t def = (int32_t)vm_u4(base);
    int32_t npairs = (int32_t)vm_u4(base + 4);
    if (npairs < 0) return NULL;
    const uint8_t *pairs = base + 8;
    int32_t jump = def;
    int32_t lo = 0, hi = npairs - 1;
    while (lo <= hi) {
        int32_t mid = lo + (hi - lo) / 2;
        int32_t match = (int32_t)vm_u4(pairs + (size_t)mid * 8u);
        if (match == key) {
            jump = (int32_t)vm_u4(pairs + (size_t)mid * 8u + 4u);
            break;
        }
        if (match < key) lo = mid + 1;
        else hi = mid - 1;
    }
    int32_t target = (int32_t)at + jump;
    if (target < 0 || (uint32_t)target >= cm->bc_len) return NULL;
    uint32_t off = cm->entry_off[(uint32_t)target];
    if (off == 0) return NULL;
    f->sp--;
    f->pc = (uint32_t)target;
    return (const void *)(cm->code_base + off);
}
