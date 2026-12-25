#include "prof.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32) && !defined(__CYGWIN__)
#define _strdup strdup
#endif

#if defined(_WIN32) || defined(__CYGWIN__)
#include <windows.h>
#endif

/* ---------------- 时间 ---------------- */

static double prof_qpc_ms(void) {
#if defined(_WIN32) || defined(__CYGWIN__)
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    return 0.0;
#endif
}

static double g_prof_start_ms = 0.0;
static double g_prof_last_dump_ms = 0.0;

/* ---------------- 自旋锁（VM 多线程） ---------------- */

static volatile long g_prof_lock = 0;

static void prof_lock(void) {
#if defined(_WIN32) || defined(__CYGWIN__)
    while (InterlockedExchange((volatile LONG *)&g_prof_lock, 1) != 0) { Sleep(0); }
#else
    while (g_prof_lock) { }
    g_prof_lock = 1;
#endif
}

static void prof_unlock(void) {
#if defined(_WIN32) || defined(__CYGWIN__)
    InterlockedExchange((volatile LONG *)&g_prof_lock, 0);
#else
    g_prof_lock = 0;
#endif
}

static char *prof_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* ---------------- 具名计数器 ---------------- */

#define PROF_MAX_SLOTS 96

typedef struct {
    const char *name;
    double ms;
    long count;
} ProfSlot;

static ProfSlot g_slots[PROF_MAX_SLOTS];
static int g_slot_count = 0;

/* ---------------- 热点方法直方图 ---------------- */

#define PROF_HIST_BUCKETS 8192

typedef struct {
    char *key;      /* "owner.method" */
    long samples;
} ProfHist;

static ProfHist g_hist[PROF_HIST_BUCKETS];
static long g_hist_total = 0;

/* 原生方法表：key -> (累计 ms, 调用次数) */
typedef struct {
    char *key;
    double ms;
    long calls;
} ProfNative;

static ProfNative g_native[PROF_HIST_BUCKETS];
static double g_native_total_ms = 0.0;

static unsigned prof_hash(const char *s) {
    unsigned h = 2166136261u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

int prof_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("CSG_PROF");
        cached = (env && env[0] && strcmp(env, "0") != 0) ? 1 : 0;
        if (cached) {
            g_prof_start_ms = prof_qpc_ms();
            g_prof_last_dump_ms = g_prof_start_ms;
            atexit(prof_dump);
        }
    }
    return cached;
}

double prof_now_ms(void) {
    return prof_qpc_ms();
}

int prof_slot(const char *name) {
    if (!name) return -1;
    if (!prof_enabled()) return -1;
    for (int i = 0; i < g_slot_count; i++) {
        if (g_slots[i].name && strcmp(g_slots[i].name, name) == 0) return i;
    }
    prof_lock();
    for (int i = 0; i < g_slot_count; i++) {
        if (g_slots[i].name && strcmp(g_slots[i].name, name) == 0) {
            prof_unlock();
            return i;
        }
    }
    if (g_slot_count >= PROF_MAX_SLOTS) {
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

void prof_add(int slot, double ms, long count) {
    if (slot < 0 || slot >= g_slot_count) return;
    prof_lock();
    g_slots[slot].ms += ms;
    g_slots[slot].count += count;
    prof_unlock();
}

void prof_sample_method(const char *owner, const char *method) {
    if (!prof_enabled()) return;
    char key[512];
    snprintf(key, sizeof(key), "%s.%s",
             owner && owner[0] ? owner : "?",
             method && method[0] ? method : "?");
    unsigned h = prof_hash(key) % PROF_HIST_BUCKETS;
    prof_lock();
    for (int probe = 0; probe < 64; probe++) {
        ProfHist *b = &g_hist[(h + (unsigned)probe) % PROF_HIST_BUCKETS];
        if (!b->key) {
            b->key = prof_strdup(key);
            b->samples = 1;
            g_hist_total++;
            prof_unlock();
            return;
        }
        if (strcmp(b->key, key) == 0) {
            b->samples++;
            g_hist_total++;
            prof_unlock();
            return;
        }
    }
    prof_unlock();
}

void prof_sample_native(const char *owner, const char *method, double ms) {
    if (!prof_enabled()) return;
    char key[512];
    snprintf(key, sizeof(key), "%s.%s",
             owner && owner[0] ? owner : "?",
             method && method[0] ? method : "?");
    unsigned h = prof_hash(key) % PROF_HIST_BUCKETS;
    prof_lock();
    for (int probe = 0; probe < 64; probe++) {
        ProfNative *b = &g_native[(h + (unsigned)probe) % PROF_HIST_BUCKETS];
        if (!b->key) {
            b->key = prof_strdup(key);
            b->ms = ms;
            b->calls = 1;
            g_native_total_ms += ms;
            break;
        }
        if (strcmp(b->key, key) == 0) {
            b->ms += ms;
            b->calls++;
            g_native_total_ms += ms;
            break;
        }
    }
    prof_unlock();
}

static int prof_cmp_native(const void *a, const void *b) {
    const ProfNative *x = a, *y = b;
    if (x->ms > y->ms) return -1;
    if (x->ms < y->ms) return 1;
    return 0;
}

static int prof_cmp_slot(const void *a, const void *b) {
    const ProfSlot *x = a, *y = b;
    if (x->ms > y->ms) return -1;
    if (x->ms < y->ms) return 1;
    return 0;
}

static int prof_cmp_hist(const void *a, const void *b) {
    const ProfHist *x = a, *y = b;
    if (x->samples > y->samples) return -1;
    if (x->samples < y->samples) return 1;
    return 0;
}

static void prof_print_locked(int top_methods) {
    double now = prof_qpc_ms();
    double wall = now - g_prof_start_ms;
    fprintf(stderr, "\n[prof] ==== snapshot wall=%.1fs ====\n", wall / 1000.0);

    ProfSlot tmp[PROF_MAX_SLOTS];
    int n = 0;
    for (int i = 0; i < g_slot_count; i++) {
        if (g_slots[i].name && (g_slots[i].count != 0 || g_slots[i].ms > 0.0))
            tmp[n++] = g_slots[i];
    }
    qsort(tmp, (size_t)n, sizeof(ProfSlot), prof_cmp_slot);
    fprintf(stderr, "[prof] counters (by ms):\n");
    for (int i = 0; i < n; i++) {
        fprintf(stderr, "[prof]   %-34s %10.1f ms  %12ld calls\n",
                tmp[i].name, tmp[i].ms, tmp[i].count);
    }

    if (g_hist_total > 0 && top_methods > 0) {
        ProfHist hs[PROF_HIST_BUCKETS];
        int m = 0;
        for (int i = 0; i < PROF_HIST_BUCKETS; i++) {
            if (g_hist[i].key) hs[m++] = g_hist[i];
        }
        qsort(hs, (size_t)m, sizeof(ProfHist), prof_cmp_hist);
        int show = m < top_methods ? m : top_methods;
        fprintf(stderr, "[prof] hot methods by bytecode samples (1/2048 ops, samples=%ld, top %d):\n",
                g_hist_total, show);
        for (int i = 0; i < show; i++) {
            fprintf(stderr, "[prof]   %6.2f%%  %-8ld %s\n",
                    100.0 * (double)hs[i].samples / (double)g_hist_total,
                    hs[i].samples, hs[i].key);
        }
    }

    if (g_native_total_ms > 0.0 && top_methods > 0) {
        static ProfNative ns[PROF_HIST_BUCKETS];
        int m = 0;
        for (int i = 0; i < PROF_HIST_BUCKETS; i++) {
            if (g_native[i].key) ns[m++] = g_native[i];
        }
        qsort(ns, (size_t)m, sizeof(ProfNative), prof_cmp_native);
        int show = m < top_methods ? m : top_methods;
        fprintf(stderr, "[prof] native methods by time (total=%.1f ms, top %d; 含阻塞等待):\n",
                g_native_total_ms, show);
        for (int i = 0; i < show; i++) {
            fprintf(stderr, "[prof]   %10.1f ms  %10ld calls  %s\n",
                    ns[i].ms, ns[i].calls, ns[i].key);
        }
    }
    fflush(stderr);
}

void prof_mark(const char *tag) {
    if (!prof_enabled()) return;
    double now = prof_qpc_ms();
    fprintf(stderr, "[prof] mark t=%.1fs  %s\n",
            (now - g_prof_start_ms) / 1000.0, tag ? tag : "");
    fflush(stderr);
    prof_lock();
    prof_print_locked(15);
    g_prof_last_dump_ms = now;
    prof_unlock();
}

void prof_dump(void) {
    if (!prof_enabled()) return;
    prof_lock();
    prof_print_locked(25);
    prof_unlock();
}
