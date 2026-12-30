#include "classpath.h"
#include "prof.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32) && !defined(__CYGWIN__)
#include <windows.h>
#define CP_PATH_SEP '\\'
#else
#if defined(__CYGWIN__)
#include <windows.h>
#endif
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>
#define CP_PATH_SEP '/'
#endif

typedef struct {
    char *name;              /* 类条目为二进制类名；资源条目为逻辑路径（含扩展名） */
    uint32_t local_off;      /* 相对所属归档（外层或内嵌 jar）本地头偏移 */
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint16_t method;
    uint32_t nested_base;    /* 0 = 直接位于外层文件；非 0 = 内嵌 jar 在外层文件中的数据起点 */
} CpZipEntry;

typedef struct {
    char *path;
    int is_archive;
    int is_boot;             /* 检测到 BOOT-INF/ 布局的 Spring Boot 可执行 jar；-1=延迟待定 */
    int loaded;
    int dir_listed;          /* 目录 root 已递归建立文件索引（仅非 archive） */
    int dir_ok;              /* 目录 root 成功遍历完毕（即使 entry_count==0 也可确定不存在） */
    long zip_base;          /* 顶层 ZIP 中央目录推导出的本地头基准；-1=未知 */
    CpZipEntry *entries;     /* 类索引（name 不含 .class） */
    int entry_count;
    int entry_cap;
    CpZipEntry *resources;   /* Boot 逻辑资源索引（含 BOOT-INF/classes 与嵌套 jar 条目） */
    int resource_count;
    int resource_cap;
    const uint8_t *map_base; /* 只读整包映射；生命周期随 CpRoot */
    size_t map_size;
#if defined(_WIN32) && !defined(__CYGWIN__)
    HANDLE map_file;
    HANDLE map_section;
#endif
} CpRoot;

typedef struct {
    const char *name;        /* 指向 roots[root_idx].entries[entry_idx].name */
    int root_idx;
    int entry_idx;
} CpClassIdxSlot;

typedef struct {
    char *classpath;
    CpRoot *roots;
    int root_count;
    CpClassIdxSlot *class_hash;
    int class_hash_cap;
    int class_hash_built;
    int has_unindexed_root;
} CpCache;

#define CP_CACHE_SLOTS 4
static CpCache g_cp_slots[CP_CACHE_SLOTS];
static unsigned g_cp_stamp[CP_CACHE_SLOTS];
static int g_cp_active = -1;
static CpCache *g_cp = NULL;
static unsigned g_cp_tick = 0;

static char *cp_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t *cp_read_all(const char *path, size_t *out_len) {
    if (!path) return NULL;
#if defined(_WIN32) || defined(__CYGWIN__)
    if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':') {
        HANDLE hf = CreateFileA(path, GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (hf == INVALID_HANDLE_VALUE) return NULL;
        LARGE_INTEGER fsz;
        if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < 0 || fsz.QuadPart > 0x7fffffffLL) {
            CloseHandle(hf);
            return NULL;
        }
        size_t n = (size_t)fsz.QuadPart;
        uint8_t *p = malloc(n + 1);
        if (!p) { CloseHandle(hf); return NULL; }
        DWORD got = 0;
        BOOL ok = (n == 0) ? TRUE : ReadFile(hf, p, (DWORD)n, &got, NULL);
        CloseHandle(hf);
        if (!ok || (size_t)got != n) { free(p); return NULL; }
        p[n] = 0;
        if (out_len) *out_len = n;
        return p;
    }
#endif
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *p = malloc((size_t)n + 1);
    if (!p) { fclose(f); return NULL; }
    size_t got = fread(p, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { free(p); return NULL; }
    p[n] = 0;
    if (out_len) *out_len = (size_t)n;
    return p;
}

static void cp_root_add_archive(CpCache *c, const char *path);

/* 若目录是 JDK 的 jmods 目录（含 java.base.jmod），展开其中的 *.jmod。 */
static int is_jmod_dir(const char *dir) {
    char probe[1024];
    struct stat st;
    int n = snprintf(probe, sizeof(probe), "%s%cjava.base.jmod", dir, CP_PATH_SEP);
    if (n <= 0 || (size_t)n >= sizeof(probe)) return 0;
    return stat(probe, &st) == 0;
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static void add_jmod_dir(CpCache *c, const char *dir) {
    char **names = NULL;
    int count = 0, cap = 0;
#if defined(_WIN32) && !defined(__CYGWIN__)
    char pat[1024];
    snprintf(pat, sizeof(pat), "%s\\*.jmod", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (count >= cap) {
            int nc = cap ? cap * 2 : 32;
            char **tmp = realloc(names, (size_t)nc * sizeof(char *));
            if (!tmp) break;
            names = tmp;
            cap = nc;
        }
        names[count++] = cp_strdup(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        if (n < 5 || strcmp(de->d_name + n - 5, ".jmod") != 0) continue;
        if (count >= cap) {
            int nc = cap ? cap * 2 : 32;
            char **tmp = realloc(names, (size_t)nc * sizeof(char *));
            if (!tmp) break;
            names = tmp;
            cap = nc;
        }
        names[count++] = cp_strdup(de->d_name);
    }
    closedir(d);
#endif
    if (!names) return;
    qsort(names, (size_t)count, sizeof(char *), cmp_str_ptr);
    for (int i = 0; i < count; i++) {
        char full[1024];
        int n = snprintf(full, sizeof(full), "%s%c%s", dir, CP_PATH_SEP, names[i]);
        if (n > 0 && (size_t)n < sizeof(full)) cp_root_add_archive(c, full);
        free(names[i]);
    }
    free(names);
}

/* 轻量探测归档中央目录是否包含 BOOT-INF/ 条目，避免为普通 jar 预读全部内容。 */
static int cp_is_boot_archive_path(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long fsz = ftell(f);
    if (fsz < 22) { fclose(f); return 0; }
    size_t tailn = (size_t)fsz < 65557u ? (size_t)fsz : 65557u;
    uint8_t *tail = malloc(tailn);
    if (!tail) { fclose(f); return 0; }
    if (fseek(f, fsz - (long)tailn, SEEK_SET) != 0 ||
        fread(tail, 1, tailn, f) != tailn) { free(tail); fclose(f); return 0; }
    size_t eocd = (size_t)-1;
    for (size_t i = tailn - 21u; i > 0; i--) {
        size_t pos = i - 1;
        if (le32(tail + pos) == 0x06054b50u) {
            uint16_t comment = le16(tail + pos + 20);
            if (pos + 22u + comment == tailn) { eocd = pos; break; }
        }
    }
    if (eocd == (size_t)-1) { free(tail); fclose(f); return 0; }
    uint32_t cd_size = le32(tail + eocd + 12);
    size_t eocd_abs = (size_t)(fsz - (long)tailn) + eocd;
    if ((size_t)cd_size > eocd_abs) { free(tail); fclose(f); return 0; }
    size_t cd_actual = eocd_abs - (size_t)cd_size;
    free(tail);
    uint8_t *cd = malloc(cd_size ? cd_size : 1);
    if (!cd) { fclose(f); return 0; }
    if (fseek(f, (long)cd_actual, SEEK_SET) != 0 ||
        fread(cd, 1, cd_size, f) != cd_size) { free(cd); fclose(f); return 0; }
    fclose(f);
    int found = 0;
    size_t p = 0;
    while (p + 46u <= cd_size && le32(cd + p) == 0x02014b50u) {
        uint16_t fnlen = le16(cd + p + 28);
        uint16_t exlen = le16(cd + p + 30);
        uint16_t cmtlen = le16(cd + p + 32);
        if (p + 46u + fnlen > cd_size) break;
        const char *nm = (const char *)(cd + p + 46);
        if (fnlen >= 9 && memcmp(nm, "BOOT-INF/", 9) == 0) { found = 1; break; }
        p += 46u + fnlen + exlen + cmtlen;
    }
    free(cd);
    return found;
}

static void cp_root_add_archive(CpCache *c, const char *path) {
    (void)cp_is_boot_archive_path;
    CpRoot *tmp = realloc(c->roots, (size_t)(c->root_count + 1) * sizeof(*tmp));
    if (!tmp) return;
    c->roots = tmp;
    CpRoot *r = &c->roots[c->root_count++];
    memset(r, 0, sizeof(*r));
    r->path = cp_strdup(path);
    r->is_archive = 1;
    r->zip_base = -1;
    r->is_boot = -1;
}

static int is_cp_sep(const char *entry, const char *p) {
    if (*p == ';') return 1;
    if (*p != ':') return 0;
    if (p == entry + 1 &&
        ((entry[0] >= 'A' && entry[0] <= 'Z') ||
         (entry[0] >= 'a' && entry[0] <= 'z')))
        return 0;
    return 1;
}

static void cp_add_jar_glob(CpCache *c, const char *wildcard) {
    size_t n = strlen(wildcard);
    if (n < 2 || wildcard[n - 1] != '*') return;
    if (wildcard[n - 2] != '/' && wildcard[n - 2] != '\\') return;

    char dir[1024];
    size_t dn = n - 2;
    if (dn >= sizeof(dir)) return;
    memcpy(dir, wildcard, dn);
    dir[dn] = 0;

#if defined(_WIN32) && !defined(__CYGWIN__)
    char pat[1024];
    if (snprintf(pat, sizeof(pat), "%s\\*.jar", dir) >= (int)sizeof(pat)) return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        char full[1024];
        if (snprintf(full, sizeof(full), "%s\\%s", dir, fd.cFileName) <
            (int)sizeof(full))
            cp_root_add_archive(c, full);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t l = strlen(de->d_name);
        if (l < 4 || strcmp(de->d_name + l - 4, ".jar") != 0) continue;
        char full[1024];
        if (snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) <
            (int)sizeof(full))
            cp_root_add_archive(c, full);
    }
    closedir(d);
#endif
}

static void cp_root_add_path(CpCache *c, const char *path) {
    size_t plen = strlen(path);
    if (plen > 0 && path[plen - 1] == '*' &&
        (plen == 1 || path[plen - 2] == '/' || path[plen - 2] == '\\')) {
        cp_add_jar_glob(c, path);
        return;
    }
    struct stat st;
    if (stat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        if (is_jmod_dir(path)) {
            add_jmod_dir(c, path);
            return;
        }
        CpRoot *tmp = realloc(c->roots, (size_t)(c->root_count + 1) * sizeof(*tmp));
        if (!tmp) return;
        c->roots = tmp;
        CpRoot *r = &c->roots[c->root_count++];
        memset(r, 0, sizeof(*r));
        r->path = cp_strdup(path);
        r->is_archive = 0;
        return;
    }
    cp_root_add_archive(c, path);
}

static void cp_cache_free_one(CpCache *c) {
    if (!c) return;
    if (c->roots) {
        for (int i = 0; i < c->root_count; i++) {
            CpRoot *r = &c->roots[i];
            free(r->path);
            if (r->entries) {
                for (int k = 0; k < r->entry_count; k++) free(r->entries[k].name);
                free(r->entries);
            }
            if (r->resources) {
                for (int k = 0; k < r->resource_count; k++) free(r->resources[k].name);
                free(r->resources);
            }
            if (r->map_base) {
#if defined(_WIN32) && !defined(__CYGWIN__)
                UnmapViewOfFile(r->map_base);
#else
                munmap((void *)r->map_base, r->map_size);
#endif
            }
#if defined(_WIN32) && !defined(__CYGWIN__)
            if (r->map_section) CloseHandle(r->map_section);
            if (r->map_file && r->map_file != INVALID_HANDLE_VALUE) CloseHandle(r->map_file);
#endif
        }
        free(c->roots);
    }
    free(c->class_hash);
    free(c->classpath);
    memset(c, 0, sizeof(*c));
}

static void cp_cache_clear_locked(void) {
    for (int i = 0; i < CP_CACHE_SLOTS; i++) {
        cp_cache_free_one(&g_cp_slots[i]);
        g_cp_stamp[i] = 0;
    }
    g_cp_active = -1;
    g_cp_tick = 0;
    g_cp = NULL;
}

void cp_cache_clear(void) {
    cp_cache_clear_locked();
}

/* 多槽缓存：名称解析会在平台根与用户 classpath（含数百 jar）之间交替查询，
   单槽缓存会每次失效并反复重读全部归档。按 classpath 字符串保留最近使用项。 */
static void cp_prepare(const char *classpath) {
    const char *cp = (classpath && classpath[0]) ? classpath : ".";
    int _pprof = prof_enabled();
    double _pt0 = _pprof ? prof_now_ms() : 0.0;
    if (g_cp_active >= 0 && g_cp_slots[g_cp_active].classpath &&
        strcmp(g_cp_slots[g_cp_active].classpath, cp) == 0) {
        g_cp_stamp[g_cp_active] = ++g_cp_tick;
        g_cp = &g_cp_slots[g_cp_active];
        if (_pprof) {
            static int s_fast = -2;
            if (s_fast == -2) s_fast = prof_slot("cp_prepare[fast-hit]");
            prof_add(s_fast, prof_now_ms() - _pt0, 1);
        }
        return;
    }
    for (int i = 0; i < CP_CACHE_SLOTS; i++) {
        if (g_cp_slots[i].classpath &&
            strcmp(g_cp_slots[i].classpath, cp) == 0) {
            g_cp_active = i;
            g_cp_stamp[i] = ++g_cp_tick;
            g_cp = &g_cp_slots[i];
            if (_pprof) {
                static int s_slot = -2;
                if (s_slot == -2) s_slot = prof_slot("cp_prepare[slot-hit]");
                prof_add(s_slot, prof_now_ms() - _pt0, 1);
            }
            return;
        }
    }
    int slot = -1;
    unsigned oldest = (unsigned)-1;
    for (int i = 0; i < CP_CACHE_SLOTS; i++) {
        if (!g_cp_slots[i].classpath) {
            slot = i;
            break;
        }
        if (g_cp_stamp[i] < oldest) {
            oldest = g_cp_stamp[i];
            slot = i;
        }
    }
    if (slot < 0) slot = 0;
    cp_cache_free_one(&g_cp_slots[slot]);
    g_cp_active = slot;
    g_cp_stamp[slot] = ++g_cp_tick;
    g_cp = &g_cp_slots[slot];
    g_cp->classpath = cp_strdup(cp);
    const char *p = cp;
    while (*p) {
        while (*p == ';' || *p == ':') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_cp_sep(start, p)) p++;
        size_t n = (size_t)(p - start);
        while (n > 0 && (start[n - 1] == '/' || start[n - 1] == '\\')) n--;
        if (n == 0) continue;
        char buf[1024];
        if (n >= sizeof(buf)) continue;
        memcpy(buf, start, n);
        buf[n] = 0;
        cp_root_add_path(g_cp, buf);
    }
    if (_pprof) {
        static int s_rebuild = -2;
        static long s_rebuilds = 0;
        if (s_rebuild == -2) s_rebuild = prof_slot("cp_prepare[REBUILD-roots]");
        s_rebuilds++;
        prof_add(s_rebuild, prof_now_ms() - _pt0, 1);
        fprintf(stderr, "[prof] cp_prepare rebuild #%ld cp=%.180s\n",
                s_rebuilds, cp);
    }
}

static int cmp_zip_entry(const void *a, const void *b) {
    const CpZipEntry *ea = a;
    const CpZipEntry *eb = b;
    return strcmp(ea->name, eb->name);
}

static int cmp_resource_entry(const void *a, const void *b) {
    const CpZipEntry *ea = a;
    const CpZipEntry *eb = b;
    int c = strcmp(ea->name, eb->name);
    if (c != 0) return c;
    /* 同名资源优先外层（BOOT-INF/classes），再按内嵌 jar 偏移顺序。 */
    if (ea->nested_base != eb->nested_base)
        return ea->nested_base < eb->nested_base ? -1 : 1;
    if (ea->local_off != eb->local_off)
        return ea->local_off < eb->local_off ? -1 : 1;
    return 0;
}

static void cp_add_class_entry(CpRoot *r, const char *name, size_t nlen,
                               uint32_t local_off, uint32_t comp, uint32_t uncomp,
                               uint16_t method, uint32_t nested_base) {
    if (nlen == 0) return;
    if (r->entry_count >= r->entry_cap) {
        int nc = r->entry_cap ? r->entry_cap * 2 : 256;
        CpZipEntry *tmp = realloc(r->entries, (size_t)nc * sizeof(*tmp));
        if (!tmp) return;
        r->entries = tmp;
        r->entry_cap = nc;
    }
    CpZipEntry *e = &r->entries[r->entry_count];
    memset(e, 0, sizeof(*e));
    e->name = malloc(nlen + 1);
    if (!e->name) return;
    memcpy(e->name, name, nlen);
    e->name[nlen] = 0;
    e->local_off = local_off;
    e->comp_size = comp;
    e->uncomp_size = uncomp;
    e->method = method;
    e->nested_base = nested_base;
    r->entry_count++;
}

static void cp_add_resource_entry(CpRoot *r, const char *name, size_t nlen,
                                  uint32_t local_off, uint32_t comp, uint32_t uncomp,
                                  uint16_t method, uint32_t nested_base) {
    if (nlen == 0) return;
    if (r->resource_count >= r->resource_cap) {
        int nc = r->resource_cap ? r->resource_cap * 2 : 256;
        CpZipEntry *tmp = realloc(r->resources, (size_t)nc * sizeof(*tmp));
        if (!tmp) return;
        r->resources = tmp;
        r->resource_cap = nc;
    }
    CpZipEntry *e = &r->resources[r->resource_count];
    memset(e, 0, sizeof(*e));
    e->name = malloc(nlen + 1);
    if (!e->name) return;
    memcpy(e->name, name, nlen);
    e->name[nlen] = 0;
    e->local_off = local_off;
    e->comp_size = comp;
    e->uncomp_size = uncomp;
    e->method = method;
    e->nested_base = nested_base;
    r->resource_count++;
}

static int cp_ends_with(const char *s, size_t n, const char *suf) {
    size_t m = strlen(suf);
    return n >= m && memcmp(s + n - m, suf, m) == 0;
}

/* 解析 BOOT-INF/lib/*.jar 的内嵌 jar 中央目录（要求外层条目为 STORED）。 */
static void cp_index_nested_jar(CpRoot *r, const uint8_t *buf, size_t len,
                                uint32_t outer_off) {
    if (len < 22) return;
    size_t scan_min = len > 65535u + 22u ? len - 65535u - 22u : 0;
    size_t eocd = (size_t)-1;
    for (size_t i = len - 21u; i > scan_min; i--) {
        size_t pos = i - 1;
        if (le32(buf + pos) == 0x06054b50u) {
            uint16_t comment = le16(buf + pos + 20);
            if (pos + 22u + comment == len) { eocd = pos; break; }
        }
    }
    if (eocd == (size_t)-1) return;
    uint32_t total = le16(buf + eocd + 10);
    uint32_t cd_size = le32(buf + eocd + 12);
    uint32_t cd_off = le32(buf + eocd + 16);
    if (total == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) return;
    if ((size_t)cd_size > eocd) return;
    size_t cd_actual = eocd - (size_t)cd_size;
    size_t p = cd_actual;
    for (uint32_t i = 0; i < total; i++) {
        if (p + 46u > len || le32(buf + p) != 0x02014b50u) break;
        uint16_t flags = le16(buf + p + 8);
        uint16_t method = le16(buf + p + 10);
        uint32_t comp = le32(buf + p + 20);
        uint32_t uncomp = le32(buf + p + 24);
        uint16_t fnlen = le16(buf + p + 28);
        uint16_t exlen = le16(buf + p + 30);
        uint16_t cmtlen = le16(buf + p + 32);
        uint32_t local_off = le32(buf + p + 42);
        if (p + 46u + fnlen > len) break;
        const char *nm = (const char *)(buf + p + 46);
        size_t nlen = fnlen;
        if ((flags & 1u) == 0 && (method == 0 || method == 8) &&
            nlen > 0 && nm[nlen - 1] != '/') {
            cp_add_resource_entry(r, nm, nlen, local_off, comp, uncomp, method, outer_off);
            if (cp_ends_with(nm, nlen, ".class")) {
                cp_add_class_entry(r, nm, nlen - 6, local_off, comp, uncomp, method, outer_off);
            }
        }
        p += 46u + fnlen + exlen + cmtlen;
    }
}

static const uint8_t *cp_root_map(CpRoot *r, size_t *out_size);

/* 读取归档中央目录并建立类索引。普通 jar/jmod 只索引 top-level class；
   Spring Boot fat jar 额外索引 BOOT-INF/classes 与 BOOT-INF/lib/*.jar 嵌套条目。 */
static int cp_load_archive(CpRoot *r) {
    if (r->loaded == 1) return 0;
    if (r->loaded == 2) return -1;
    r->loaded = 2;
    if (r->is_boot < 0) r->is_boot = 0;
    double _pt0 = PROF_T0();
    size_t len = 0;
    uint8_t *owned_data = NULL;
    const uint8_t *data = cp_root_map(r, &len);
    if (!data) {
        owned_data = cp_read_all(r->path, &len);
        data = owned_data;
    }
    if (!data) return -1;
    if (len < 22) { free(owned_data); return -1; }
    size_t scan_min = len > 65535u + 22u ? len - 65535u - 22u : 0;
    size_t eocd = (size_t)-1;
    for (size_t i = len - 22u + 1; i > scan_min; i--) {
        size_t pos = i - 1;
        if (le32(data + pos) == 0x06054b50u) {
            uint16_t comment = le16(data + pos + 20);
            if (pos + 22u + comment == len) { eocd = pos; break; }
        }
    }
    if (eocd == (size_t)-1) { free(owned_data); return -1; }
    uint32_t total = le16(data + eocd + 10);
    uint32_t cd_size = le32(data + eocd + 12);
    uint32_t cd_off = le32(data + eocd + 16);
    if (total == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) {
        free(owned_data);
        return -1; /* 不处理 zip64（当前依赖规模用不到） */
    }
    if ((size_t)cd_size > eocd) { free(owned_data); return -1; }
    size_t cd_actual = eocd - (size_t)cd_size;
    size_t base = cd_actual >= (size_t)cd_off ? cd_actual - (size_t)cd_off : 0;
    r->zip_base = (long)base;
    size_t p = cd_actual;
    int saw_boot = 0;
    for (uint32_t i = 0; i < total; i++) {
        if (p + 46u > len || le32(data + p) != 0x02014b50u) break;
        uint16_t flags = le16(data + p + 8);
        uint16_t method = le16(data + p + 10);
        uint32_t comp = le32(data + p + 20);
        uint32_t uncomp = le32(data + p + 24);
        uint16_t fnlen = le16(data + p + 28);
        uint16_t exlen = le16(data + p + 30);
        uint16_t cmtlen = le16(data + p + 32);
        uint32_t local_off = le32(data + p + 42);
        if (p + 46u + fnlen > len) break;
        const char *nm = (const char *)(data + p + 46);
        size_t nlen = fnlen;
        if (nlen >= 9 && memcmp(nm, "BOOT-INF/", 9) == 0) saw_boot = 1;
        if ((flags & 1u) == 0 && (method == 0 || method == 8) &&
            nlen > 17 && memcmp(nm, "BOOT-INF/classes/", 17) == 0) {
            const char *rel = nm + 17;
            size_t rlen = nlen - 17;
            if (rlen > 0 && rel[rlen - 1] != '/') {
                cp_add_resource_entry(r, rel, rlen, local_off, comp, uncomp, method, 0);
                if (cp_ends_with(rel, rlen, ".class")) {
                    cp_add_class_entry(r, rel, rlen - 6, local_off, comp, uncomp, method, 0);
                }
            }
        } else if ((flags & 1u) == 0 && method == 0 &&
                   nlen > 13 && memcmp(nm, "BOOT-INF/lib/", 13) == 0 &&
                   cp_ends_with(nm, nlen, ".jar")) {
            size_t lhpos = base + (size_t)local_off;
            if (lhpos + 30u <= len && le32(data + lhpos) == 0x04034b50u) {
                uint16_t lfn = le16(data + lhpos + 26);
                uint16_t lex = le16(data + lhpos + 28);
                size_t data_off = lhpos + 30u + lfn + lex;
                if (data_off + (size_t)uncomp <= len) {
                    cp_index_nested_jar(r, data + data_off, (size_t)uncomp, (uint32_t)data_off);
                }
            }
        } else {
            const char *cls = nm;
            size_t clen = nlen;
            if (clen > 8 && strncmp(cls, "classes/", 8) == 0) {
                cls += 8;
                clen -= 8;
            }
            if (cp_ends_with(cls, clen, ".class")) {
                cp_add_class_entry(r, cls, clen - 6, local_off, comp, uncomp, method, 0);
            }
            /* 普通 jar 的资源（spring.factories、services、XML、属性等）也建立索引，
               否则每次 getResource 都会重新读取并线性扫描整个中央目录。
               目录条目以 '/' 结尾，不是可读取资源，跳过。 */
            if (nlen > 0 && nm[nlen - 1] != '/') {
                cp_add_resource_entry(r, nm, nlen, local_off, comp, uncomp, method, 0);
            }
        }
        p += 46u + fnlen + exlen + cmtlen;
    }
    r->is_boot = saw_boot;
    r->loaded = 1;
    if (r->entry_count > 1) {
        qsort(r->entries, (size_t)r->entry_count, sizeof(CpZipEntry), cmp_zip_entry);
    }
    if (r->resource_count > 1) {
        qsort(r->resources, (size_t)r->resource_count, sizeof(CpZipEntry), cmp_resource_entry);
    }
    /* mmap 数据随 CpRoot 保留给后续 entry 提取；普通读入缓冲在这里释放。 */
    free(owned_data);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_load_archive(index whole jar)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
        fprintf(stderr, "[prof] cp_load_archive %.1f ms entries=%d resources=%d %s\n",
                prof_now_ms() - _pt0, r->entry_count, r->resource_count, r->path);
    }
    return 0;
}

static int cp_root_is_boot(CpRoot *r) {
    if (!r || !r->is_archive) return 0;
    if (r->is_boot < 0) (void)cp_load_archive(r);
    return r->is_boot > 0;
}

static const CpZipEntry *cp_find_entry(const CpRoot *r, const char *binary) {
    int lo = 0, hi = r->entry_count - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int c = strcmp(r->entries[mid].name, binary);
        if (c == 0) return &r->entries[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

/* ---------- raw DEFLATE 解压（RFC 1951，puff 风格 + 9-bit 快表） ---------- */
typedef struct {
    const uint8_t *in;
    size_t len;
    size_t pos;
    uint64_t bitbuf;
    int bitcnt;
    int err;
} InflateBits;

#define INF_FAST_BITS 9
#define INF_FAST_MASK ((1u << INF_FAST_BITS) - 1u)

typedef struct {
    short count[16];
    short symbol[288];
    uint16_t fast[1 << INF_FAST_BITS]; /* (len << 9) | (sym + 1)，0 表示走慢路径 */
} InflateHuff;

static inline void inf_refill(InflateBits *b) {
    if (b->bitcnt <= 32 && b->pos + 4 <= b->len) {
        b->bitbuf |= (uint64_t)le32(b->in + b->pos) << b->bitcnt;
        b->pos += 4;
        b->bitcnt += 32;
        return;
    }
    while (b->bitcnt <= 48 && b->pos < b->len) {
        b->bitbuf |= (uint64_t)b->in[b->pos++] << b->bitcnt;
        b->bitcnt += 8;
    }
}

static inline int inf_bits(InflateBits *b, int need, uint32_t *out) {
    if (need == 0) { *out = 0; return 0; }
    if (b->bitcnt < need) {
        inf_refill(b);
        if (b->bitcnt < need) { b->err = 1; return -1; }
    }
    uint64_t v = b->bitbuf;
    b->bitbuf = v >> need;
    b->bitcnt -= need;
    *out = (uint32_t)(v & ((need == 32) ? 0xFFFFFFFFULL : ((1ULL << need) - 1ULL)));
    return 0;
}

static int inf_huff_build(InflateHuff *h, const short *lengths, int n) {
    short offs[16];
    int next_code[16];
    memset(h->fast, 0, sizeof(h->fast));
    for (int len = 0; len <= 15; len++) h->count[len] = 0;
    for (int sym = 0; sym < n; sym++) h->count[lengths[sym]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return -1;
    }
    int code = 0;
    next_code[0] = 0;
    next_code[1] = 0;
    for (int len = 2; len <= 15; len++) {
        code = (code + h->count[len - 1]) << 1;
        next_code[len] = code;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (int sym = 0; sym < n; sym++) {
        int len = lengths[sym];
        if (len != 0) {
            h->symbol[offs[len]++] = (short)sym;
            int c = next_code[len]++;
            if (len <= INF_FAST_BITS) {
                unsigned rev = 0;
                for (int b = 0; b < len; b++) rev = (rev << 1) | ((unsigned)(c >> b) & 1u);
                uint16_t entry = (uint16_t)((len << 9) | (sym + 1));
                unsigned step = 1u << len;
                for (unsigned k = rev; k < (1u << INF_FAST_BITS); k += step) {
                    h->fast[k] = entry;
                }
            }
        }
    }
    return left;
}

static inline int inf_decode(InflateBits *b, const InflateHuff *h) {
    if (b->bitcnt < 15) inf_refill(b);
    if (b->bitcnt >= INF_FAST_BITS) {
        uint16_t fe = h->fast[b->bitbuf & INF_FAST_MASK];
        if (fe != 0) {
            int nb = fe >> 9;
            b->bitbuf >>= nb;
            b->bitcnt -= nb;
            return (int)(fe & 0x1FFu) - 1;
        }
    } else if (b->bitcnt > 0) {
        uint16_t fe = h->fast[b->bitbuf & ((1u << b->bitcnt) - 1u)];
        if (fe != 0 && (fe >> 9) <= b->bitcnt) {
            int nb = fe >> 9;
            b->bitbuf >>= nb;
            b->bitcnt -= nb;
            return (int)(fe & 0x1FFu) - 1;
        }
    }
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        uint32_t bit;
        if (inf_bits(b, 1, &bit) != 0) return -1;
        code |= (int)bit;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    b->err = 1;
    return -1;
}

static int inf_stored(InflateBits *b, uint8_t *out, size_t cap, size_t *out_pos) {
    /* 退回整字节预读的输入位置 */
    size_t back_bytes = (size_t)(b->bitcnt / 8);
    if (back_bytes <= b->pos) b->pos -= back_bytes;
    b->bitbuf = 0;
    b->bitcnt = 0;
    if (b->pos + 4 > b->len) return -1;
    uint16_t n = le16(b->in + b->pos);
    uint16_t nn = le16(b->in + b->pos + 2);
    b->pos += 4;
    if ((uint16_t)~nn != n) return -1;
    if (b->pos + n > b->len || *out_pos + n > cap) return -1;
    memcpy(out + *out_pos, b->in + b->pos, n);
    b->pos += n;
    *out_pos += n;
    return 0;
}

static const int kLenBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const int kLenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const int kDistBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
    12289, 16385, 24577
};
static const int kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

static int inf_codes(InflateBits *b, const InflateHuff *lencode,
                     const InflateHuff *distcode, uint8_t *out, size_t cap,
                     size_t *out_pos) {
    for (;;) {
        int sym = inf_decode(b, lencode);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (*out_pos >= cap) return -1;
            out[(*out_pos)++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            uint32_t extra = 0;
            if (inf_bits(b, kLenExtra[sym], &extra) != 0) return -1;
            size_t len = (size_t)(kLenBase[sym] + (int)extra);
            int dsym = inf_decode(b, distcode);
            if (dsym < 0 || dsym >= 30) return -1;
            uint32_t dextra = 0;
            if (inf_bits(b, kDistExtra[dsym], &dextra) != 0) return -1;
            size_t dist = (size_t)(kDistBase[dsym] + (int)dextra);
            if (dist == 0 || dist > *out_pos) return -1;
            if (*out_pos + len > cap) return -1;
            if (dist == 1) {
                memset(out + *out_pos, out[*out_pos - 1], len);
                *out_pos += len;
            } else if (dist >= len) {
                memcpy(out + *out_pos, out + *out_pos - dist, len);
                *out_pos += len;
            } else {
                for (size_t i = 0; i < len; i++) {
                    out[*out_pos] = out[*out_pos - dist];
                    (*out_pos)++;
                }
            }
        }
    }
}

static int inflate_raw(const uint8_t *src, size_t slen, uint8_t *dst,
                       size_t cap, size_t *out_len) {
    InflateBits b;
    b.in = src;
    b.len = slen;
    b.pos = 0;
    b.bitbuf = 0;
    b.bitcnt = 0;
    b.err = 0;
    size_t out_pos = 0;
    int last = 0;
    while (!last) {
        uint32_t v = 0;
        if (inf_bits(&b, 1, &v) != 0) return -1;
        last = (int)v;
        if (inf_bits(&b, 2, &v) != 0) return -1;
        if (v == 0) {
            if (inf_stored(&b, dst, cap, &out_pos) != 0) return -1;
        } else if (v == 1 || v == 2) {
            InflateHuff lencode, distcode;
            if (v == 1) {
                short lengths[288];
                int i = 0;
                for (; i < 144; i++) lengths[i] = 8;
                for (; i < 256; i++) lengths[i] = 9;
                for (; i < 280; i++) lengths[i] = 7;
                for (; i < 288; i++) lengths[i] = 8;
                inf_huff_build(&lencode, lengths, 288);
                for (i = 0; i < 30; i++) lengths[i] = 5;
                inf_huff_build(&distcode, lengths, 30);
            } else {
                static const short order[19] = {
                    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
                };
                uint32_t x = 0;
                if (inf_bits(&b, 5, &x) != 0) return -1;
                int nlen = (int)x + 257;
                if (inf_bits(&b, 5, &x) != 0) return -1;
                int ndist = (int)x + 1;
                if (inf_bits(&b, 4, &x) != 0) return -1;
                int ncode = (int)x + 4;
                if (nlen > 286 || ndist > 30) return -1;
                short lengths[320];
                memset(lengths, 0, sizeof(lengths));
                for (int i = 0; i < ncode; i++) {
                    if (inf_bits(&b, 3, &x) != 0) return -1;
                    lengths[order[i]] = (short)x;
                }
                InflateHuff clen_huff;
                if (inf_huff_build(&clen_huff, lengths, 19) != 0) return -1;
                int idx = 0;
                while (idx < nlen + ndist) {
                    int sym = inf_decode(&b, &clen_huff);
                    if (sym < 0) return -1;
                    if (sym < 16) {
                        lengths[idx++] = (short)sym;
                    } else {
                        short val = 0;
                        int rep = 0;
                        if (sym == 16) {
                            if (idx == 0) return -1;
                            val = lengths[idx - 1];
                            if (inf_bits(&b, 2, &x) != 0) return -1;
                            rep = (int)x + 3;
                        } else if (sym == 17) {
                            if (inf_bits(&b, 3, &x) != 0) return -1;
                            rep = (int)x + 3;
                        } else {
                            if (inf_bits(&b, 7, &x) != 0) return -1;
                            rep = (int)x + 11;
                        }
                        if (idx + rep > nlen + ndist) return -1;
                        while (rep--) lengths[idx++] = val;
                    }
                }
                if (lengths[256] == 0) return -1;
                if (inf_huff_build(&lencode, lengths, nlen) != 0) return -1;
                if (inf_huff_build(&distcode, lengths + nlen, ndist) != 0) return -1;
            }
            if (inf_codes(&b, &lencode, &distcode, dst, cap, &out_pos) != 0) return -1;
        } else {
            return -1;
        }
    }
    if (out_len) *out_len = out_pos;
    return 0;
}

static int cp_extract_entry_impl(const char *archive_path, const CpZipEntry *e,
                                 uint8_t **out, size_t *out_len,
                                 long known_base);

static int cp_decode_entry_payload(const CpZipEntry *e, const uint8_t *src,
                                   uint8_t *buf) {
    if (!e || !src || !buf) return -1;
    if (e->method == 0) {
        if (e->comp_size != e->uncomp_size) return -1;
        memcpy(buf, src, e->uncomp_size);
        return 0;
    }

    size_t actual = 0;
    int rc = inflate_raw(src, e->comp_size, buf, e->uncomp_size, &actual);
    if (rc != 0 || actual != e->uncomp_size) return -1;
    return 0;
}

static const uint8_t *cp_root_map_locked(CpRoot *r, size_t *out_size) {
    if (out_size) *out_size = 0;
    if (!r || !r->is_archive) return NULL;
    if (r->map_base) {
        if (out_size) *out_size = r->map_size;
        return r->map_base;
    }

#if defined(_WIN32) && !defined(__CYGWIN__)
    HANDLE fh = CreateFileA(r->path, GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                            NULL);
    if (fh == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(fh, &fsz) || fsz.QuadPart <= 0 ||
        fsz.QuadPart > (LONGLONG)SIZE_MAX) {
        CloseHandle(fh);
        return NULL;
    }

    HANDLE section = CreateFileMappingA(fh, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!section) {
        CloseHandle(fh);
        return NULL;
    }

    void *view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        CloseHandle(section);
        CloseHandle(fh);
        return NULL;
    }

    r->map_file = fh;
    r->map_section = section;
    r->map_base = (const uint8_t *)view;
    r->map_size = (size_t)fsz.QuadPart;
#else
    int fd = open(r->path, O_RDONLY);
    if (fd < 0) return NULL;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > SIZE_MAX) {
        close(fd);
        return NULL;
    }

    void *view = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd); /* 映射已持有文件引用，关闭 fd 不影响 view。 */
    if (view == MAP_FAILED) return NULL;

    r->map_base = (const uint8_t *)view;
    r->map_size = (size_t)st.st_size;
#endif

    if (out_size) *out_size = r->map_size;
    return r->map_base;
}

#if defined(_WIN32) && !defined(__CYGWIN__)
static INIT_ONCE g_cp_map_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_cp_map_cs;
static BOOL CALLBACK cp_map_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_cp_map_cs);
    return TRUE;
}
static void cp_map_lock(void) {
    InitOnceExecuteOnce(&g_cp_map_once, cp_map_init_cb, NULL, NULL);
    EnterCriticalSection(&g_cp_map_cs);
}
static void cp_map_unlock(void) { LeaveCriticalSection(&g_cp_map_cs); }
#else
static pthread_mutex_t g_cp_map_mu = PTHREAD_MUTEX_INITIALIZER;
static void cp_map_lock(void) { pthread_mutex_lock(&g_cp_map_mu); }
static void cp_map_unlock(void) { pthread_mutex_unlock(&g_cp_map_mu); }
#endif

/* 缓存命中时归档在首次取类/资源时才 mmap；Java 线程可能并发触发，需串行化映射。 */
static const uint8_t *cp_root_map(CpRoot *r, size_t *out_size) {
    if (out_size) *out_size = 0;
    if (!r || !r->is_archive) return NULL;
    if (r->map_base) {
        if (out_size) *out_size = r->map_size;
        return r->map_base;
    }
    cp_map_lock();
    const uint8_t *res;
    if (r->map_base) {
        res = r->map_base;
        if (out_size) *out_size = r->map_size;
    } else {
        res = cp_root_map_locked(r, out_size);
    }
    cp_map_unlock();
    return res;
}

static int cp_extract_from_memory(const uint8_t *file, size_t file_size,
                                  const CpZipEntry *e, long known_base,
                                  uint8_t **out, size_t *out_len) {
    if (!file || file_size < 30 || !e || !out) return -1;

    size_t base = 0;
    if (e->nested_base) {
        /* 嵌套 jar 的 local_off 相对于嵌套 jar 自身起始位置。 */
    } else {
        if (known_base < 0) return -1;
        base = (size_t)known_base;
    }

    size_t local_header_off = e->nested_base
        ? (size_t)e->nested_base + (size_t)e->local_off
        : base + (size_t)e->local_off;
    if (local_header_off > file_size - 30u) return -1;

    const uint8_t *lh = file + local_header_off;
    if (le32(lh) != 0x04034b50u) return -1;

    uint16_t fnlen = le16(lh + 26);
    uint16_t exlen = le16(lh + 28);
    size_t data_off = local_header_off + 30u + (size_t)fnlen + (size_t)exlen;
    if (data_off > file_size || e->comp_size > file_size - data_off) return -1;

    uint8_t *buf = malloc((size_t)e->uncomp_size + 1u);
    if (!buf) return -1;

    if (cp_decode_entry_payload(e, file + data_off, buf) != 0) {
        free(buf);
        return -1;
    }

    buf[e->uncomp_size] = 0;
    *out = buf;
    if (out_len) *out_len = e->uncomp_size;
    return 0;
}

static int cp_extract_with_base(const char *archive_path, const CpZipEntry *e,
                                uint8_t **out, size_t *out_len, long known_base) {
    double _pt0 = PROF_T0();
    int _rc = cp_extract_entry_impl(archive_path, e, out, out_len, known_base);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_extract_entry(open+seek+inflate)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _rc;
}

static int cp_extract_entry(const char *archive_path, const CpZipEntry *e,
                            uint8_t **out, size_t *out_len) {
    return cp_extract_with_base(archive_path, e, out, out_len, -1);
}

static int cp_extract_root(CpRoot *r, const CpZipEntry *e,
                           uint8_t **out, size_t *out_len) {
    double _pt0 = PROF_T0();
    int rc = -1;

    size_t map_size = 0;
    const uint8_t *map = cp_root_map(r, &map_size);
    if (map) {
        rc = cp_extract_from_memory(map, map_size, e, r->zip_base, out, out_len);
    }

    if (rc != 0) {
        rc = cp_extract_entry_impl(r->path, e, out, out_len, r->zip_base);
    }

    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_extract_entry(open+seek+inflate)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return rc;
}

static int cp_extract_entry_impl(const char *archive_path, const CpZipEntry *e,
                                 uint8_t **out, size_t *out_len,
                                 long known_base) {
    FILE *f = fopen(archive_path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long fsz = ftell(f);
    if (fsz < 22) { fclose(f); return -1; }

    size_t base = 0;
    if (e->nested_base) {
        /* 嵌套 jar 的 local_off 相对于嵌套 jar 自身起始位置。 */
    } else if (known_base >= 0) {
        base = (size_t)known_base;
    } else {
        /* 找 EOCD 并计算前置头 base 偏移（jmod 为 4）。
           已建立中央目录索引的 CpRoot 会缓存该值，避免每个 class 重读尾部。 */
        size_t tailn = (size_t)fsz < 65557u ? (size_t)fsz : 65557u;
        uint8_t *tail = malloc(tailn);
        if (!tail) { fclose(f); return -1; }
        if (fseek(f, fsz - (long)tailn, SEEK_SET) != 0 ||
            fread(tail, 1, tailn, f) != tailn) {
            free(tail);
            fclose(f);
            return -1;
        }
        int got_base = 0;
        for (size_t i = tailn - 21u; i > 0; i--) {
            size_t pos = i - 1;
            if (le32(tail + pos) == 0x06054b50u) {
                uint16_t comment = le16(tail + pos + 20);
                if (pos + 22u + comment == tailn) {
                    uint32_t cd_size = le32(tail + pos + 12);
                    uint32_t cd_off = le32(tail + pos + 16);
                    size_t eocd_abs = (size_t)(fsz - (long)tailn) + pos;
                    if (eocd_abs >= (size_t)cd_size) {
                        size_t cd_actual = eocd_abs - (size_t)cd_size;
                        base = cd_actual >= (size_t)cd_off ? cd_actual - (size_t)cd_off : 0;
                        got_base = 1;
                    }
                    break;
                }
            }
        }
        free(tail);
        if (!got_base) { fclose(f); return -1; }
    }
    size_t lho = e->nested_base ? (size_t)e->nested_base + (size_t)e->local_off
                                : base + (size_t)e->local_off;
    if (fseek(f, (long)lho, SEEK_SET) != 0) { fclose(f); return -1; }
    uint8_t lh[30];
    if (fread(lh, 1, 30, f) != 30 || le32(lh) != 0x04034b50u) {
        fclose(f);
        return -1;
    }
    uint16_t fnlen = le16(lh + 26);
    uint16_t exlen = le16(lh + 28);
    if (fseek(f, (long)(lho + 30u + fnlen + exlen), SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    uint8_t *comp = malloc(e->comp_size ? e->comp_size : 1);
    if (!comp) { fclose(f); return -1; }
    if (fread(comp, 1, e->comp_size, f) != e->comp_size) {
        free(comp);
        fclose(f);
        return -1;
    }
    fclose(f);
    uint8_t *buf = malloc((size_t)e->uncomp_size + 1);
    if (!buf) { free(comp); return -1; }
    int decode_rc = cp_decode_entry_payload(e, comp, buf);
    free(comp);
    if (decode_rc != 0) { free(buf); return -1; }
    buf[e->uncomp_size] = 0;
    *out = buf;
    if (out_len) *out_len = e->uncomp_size;
    return 0;
}

static int cp_has_class_impl(const char *classpath, const char *binary_name);

/* ===== 展开目录 root 的一次性文件索引 =====
   pig 运行 classpath 含数十个编译/资源目录；类与资源查询若逐个 fopen 探测，
   单次未命中在 Windows/Cygwin 上可能接近毫秒级，累计构成启动主要开销。
   首次访问目录时递归列出全部常规文件，之后用二分索引判定存在性，命中再读字节。 */
static void cp_dir_record_file(CpRoot *r, const char *child, size_t prefix_len) {
    const char *rel = child + prefix_len;
    while (*rel == '/' || *rel == '\\') rel++;
    size_t rlen = strlen(rel);
    if (rlen == 0 || rlen >= 1536) return;
    char norm[1536];
    for (size_t i = 0; i <= rlen; i++) {
        char ch = rel[i];
        norm[i] = (ch == '\\') ? '/' : ch;
    }
    cp_add_resource_entry(r, norm, rlen, 0, 0, 0, 0, 0);
    if (rlen > 6 && cp_ends_with(norm, rlen, ".class")) {
        cp_add_class_entry(r, norm, rlen - 6, 0, 0, 0, 0, 0);
    }
}

#if defined(_WIN32) || defined(__CYGWIN__)
static int cp_dir_walk_win32(CpRoot *r, const char *abs_dir, size_t prefix_len) {
    char pat[1536];
    int pn = snprintf(pat, sizeof(pat), "%s\\*", abs_dir);
    if (pn <= 0 || (size_t)pn >= sizeof(pat)) return -1;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileExA(pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) return -1;
    }
    do {
        const char *fn = fd.cFileName;
        if (fn[0] == '.' && (fn[1] == 0 || (fn[1] == '.' && fn[2] == 0))) continue;
        char child[1536];
        int n = snprintf(child, sizeof(child), "%s\\%s", abs_dir, fn);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            (void)cp_dir_walk_win32(r, child, prefix_len);
        } else {
            cp_dir_record_file(r, child, prefix_len);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 0;
}
#endif

static int cp_dir_walk(CpRoot *r, const char *abs_dir, size_t prefix_len) {
#if defined(_WIN32) || defined(__CYGWIN__)
    if (abs_dir[0] != '/') {
        if (cp_dir_walk_win32(r, abs_dir, prefix_len) == 0) return 0;
    }
#endif
#if defined(_WIN32) && !defined(__CYGWIN__)
    /* 原生 Win32 没有 <dirent.h>，目录扫描已完全由 FindFirstFileEx 路径承担 */
    return -1;
#else
    DIR *d = opendir(abs_dir);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *fn = de->d_name;
        if (fn[0] == '.' && (fn[1] == 0 || (fn[1] == '.' && fn[2] == 0))) continue;
        char child[1536];
        int n = snprintf(child, sizeof(child), "%s%c%s", abs_dir, CP_PATH_SEP, fn);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            (void)cp_dir_walk(r, child, prefix_len);
        } else if (S_ISREG(st.st_mode)) {
            cp_dir_record_file(r, child, prefix_len);
        }
    }
    closedir(d);
    return 0;
#endif
}

static void cp_dir_ensure_index(CpRoot *r) {
    if (!r || r->is_archive || r->dir_listed) return;
    r->dir_listed = 1; /* 目录不可读也不反复扫描；成员判定回退到文件 IO */
    double _t0 = 0.0;
    static int s_init = 0, s_on = 0;
    if (!s_init) {
        s_init = 1;
        const char *e = getenv("CSG_CP_SLOW");
        s_on = (e && e[0] && strcmp(e, "0") != 0);
    }
    if (s_on) _t0 = prof_now_ms();
    if (cp_dir_walk(r, r->path, strlen(r->path)) == 0) r->dir_ok = 1;
    if (r->entry_count > 1)
        qsort(r->entries, (size_t)r->entry_count, sizeof(CpZipEntry), cmp_zip_entry);
    if (r->resource_count > 1)
        qsort(r->resources, (size_t)r->resource_count, sizeof(CpZipEntry), cmp_resource_entry);
    if (s_on) {
        double _dt = prof_now_ms() - _t0;
        if (_dt > 50.0)
            fprintf(stderr, "[cpslow] dir-index %.1fms files=%d classes=%d %s\n",
                    _dt, r->resource_count, r->entry_count, r->path);
    }
}

/* 1=索引确认存在；0=索引确认不存在；-1=无法判定（未建索引/空目录），调用方回退文件 IO */
static int cp_dir_class_known(CpRoot *r, const char *binary) {
    if (!r || r->is_archive || !binary) return -1;
    cp_dir_ensure_index(r);
    if (!r->dir_ok && r->entry_count == 0) return -1;
    if (r->entry_count == 0) return 0;
    return cp_find_entry(r, binary) != NULL ? 1 : 0;
}

static int cp_dir_resource_known(CpRoot *r, const char *res) {
    if (!r || r->is_archive || !res) return -1;
    cp_dir_ensure_index(r);
    if (!r->dir_ok && r->resource_count == 0) return -1;
    if (r->resource_count == 0) return 0;
    int lo = 0, hi = r->resource_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (strcmp(r->resources[mid].name, res) < 0) lo = mid + 1;
        else hi = mid;
    }
    return (lo < r->resource_count && strcmp(r->resources[lo].name, res) == 0) ? 1 : 0;
}

static uint32_t cp_str_hash(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

/* ---------- 归档索引持久化缓存（阶段 1：避免每次启动重新打开/解析 398 个 jar/jmod） ----------
   普通 jar/jmod 的中央目录索引（类与资源条目、zip_base、is_boot）在首次构建后写入
   TEMP 下的紧凑二进制缓存；下次相同 classpath 启动只做 stat 校验 + 一次顺序读，
   不再逐个打开 398 个归档。classpath 字符串、归档顺序、文件大小/mtime 任一变化都会使缓存失效。
   CSG_CP_CACHE=0 关闭；CSG_CP_CACHE_DIR 可指定缓存目录（默认 TEMP/TMP/TMPDIR）。 */
#define CP_CACHE_MAGIC "CSGCPIX3"
#define CP_CACHE_VERSION 3u
#define CP_CACHE_FNV_INIT 14695981039346656037ULL
#define CP_CACHE_FNV_PRIME 1099511628211ULL

static unsigned long cp_getpid(void) {
#if defined(_WIN32) && !defined(__CYGWIN__)
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

static int cp_cache_enabled(void) {
    const char *e = getenv("CSG_CP_CACHE");
    return !(e && e[0] && strcmp(e, "0") == 0);
}

static uint64_t cp_fnv64_init(void) { return CP_CACHE_FNV_INIT; }
static void cp_fnv64_update(uint64_t *h, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) {
        *h ^= (uint64_t)p[i];
        *h *= CP_CACHE_FNV_PRIME;
    }
}

static int cp_cache_path(const char *classpath, char *out, size_t out_cap) {
    if (!cp_cache_enabled()) return 0;
    const char *dir = getenv("CSG_CP_CACHE_DIR");
    if (!dir || !dir[0]) dir = getenv("TEMP");
    if (!dir || !dir[0]) dir = getenv("TMP");
    if (!dir || !dir[0]) dir = getenv("TMPDIR");
    if (!dir || !dir[0]) dir = ".";
    uint64_t h = cp_fnv64_init();
    cp_fnv64_update(&h, classpath, strlen(classpath));
    int n = snprintf(out, out_cap, "%s%ccsgv-cp-v3-%016llx.idx", dir, CP_PATH_SEP,
                     (unsigned long long)h);
    return n > 0 && (size_t)n < out_cap;
}

static int cp_file_sig(const char *path, int64_t *size, int64_t *mtime,
                       int64_t *ctime, uint64_t *ino) {
    struct stat st;
    if (!path || stat(path, &st) != 0) return -1;
    *size = (int64_t)st.st_size;
    *mtime = (int64_t)st.st_mtime;
    *ctime = (int64_t)st.st_ctime;
    *ino = (uint64_t)st.st_ino;
    return 0;
}

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    uint64_t h;
    int err;
} CpCacheWriter;

static void cp_cw_reserve(CpCacheWriter *w, size_t extra) {
    if (w->err || extra == 0) return;
    if (extra > SIZE_MAX - w->len) { w->err = 1; return; }
    size_t need = w->len + extra;
    if (need <= w->cap) return;
    size_t ncap = w->cap ? w->cap : 65536u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) { ncap = need; break; }
        ncap *= 2u;
    }
    uint8_t *np = (uint8_t *)realloc(w->buf, ncap);
    if (!np) { w->err = 1; return; }
    w->buf = np;
    w->cap = ncap;
}

static void cp_cw_raw(CpCacheWriter *w, const void *p, size_t n) {
    if (w->err || n == 0) return;
    cp_cw_reserve(w, n);
    if (w->err) return;
    memcpy(w->buf + w->len, p, n);
    cp_fnv64_update(&w->h, p, n);
    w->len += n;
}
static void cp_cw_u16(CpCacheWriter *w, uint16_t v) {
    uint8_t b[2] = { (uint8_t)(v & 0xffu), (uint8_t)(v >> 8) };
    cp_cw_raw(w, b, 2);
}
static void cp_cw_u32(CpCacheWriter *w, uint32_t v) {
    uint8_t b[4];
    for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> (8 * i));
    cp_cw_raw(w, b, 4);
}
static void cp_cw_u64(CpCacheWriter *w, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i));
    cp_cw_raw(w, b, 8);
}

static void cp_cw_str(CpCacheWriter *w, const char *s) {
    uint32_t n = s ? (uint32_t)strlen(s) : 0;
    cp_cw_u32(w, n);
    if (n) cp_cw_raw(w, s, n);
}

static void cp_cw_entries(CpCacheWriter *w, const CpZipEntry *arr, int count) {
    cp_cw_u32(w, (uint32_t)count);
    const char *prev = "";
    size_t prev_len = 0;
    for (int i = 0; i < count && !w->err; i++) {
        cp_cw_u32(w, arr[i].local_off);
        cp_cw_u32(w, arr[i].comp_size);
        cp_cw_u32(w, arr[i].uncomp_size);
        cp_cw_u32(w, arr[i].nested_base);
        cp_cw_u16(w, arr[i].method);
        const char *nm = arr[i].name ? arr[i].name : "";
        size_t nlen = strlen(nm);
        if (nlen > 65535u) { w->err = 1; break; }
        size_t shared = 0;
        while (shared < prev_len && shared < nlen && prev[shared] == nm[shared]) shared++;
        size_t suffix = nlen - shared;
        if (shared > 65535u) shared = 0; /* zip 名一般远小于 64KB；异常时退化为全量 */
        if (suffix > 65535u) { shared = 0; suffix = nlen; }
        cp_cw_u16(w, (uint16_t)shared);
        cp_cw_u16(w, (uint16_t)suffix);
        if (suffix) cp_cw_raw(w, nm + shared, suffix);
        prev = nm;
        prev_len = nlen;
    }
}

typedef struct {
    CpZipEntry *entries;
    int entry_count;
    CpZipEntry *resources;
    int resource_count;
} CpCacheRootData;

static void cp_cache_root_data_free(CpCacheRootData *d) {
    if (!d) return;
    if (d->entries) {
        for (int i = 0; i < d->entry_count; i++) free(d->entries[i].name);
        free(d->entries);
    }
    if (d->resources) {
        for (int i = 0; i < d->resource_count; i++) free(d->resources[i].name);
        free(d->resources);
    }
    memset(d, 0, sizeof(*d));
}

static void cp_cache_write(CpCache *c, const char *classpath) {
    if (!c || !c->roots || !classpath || !cp_cache_enabled()) return;
    int archives = 0;
    for (int i = 0; i < c->root_count; i++) {
        if (!c->roots[i].is_archive) continue;
        if (c->roots[i].loaded != 1) return; /* 有归档未成功索引时不缓存 */
        archives++;
    }
    if (archives <= 0) return;
    char path[1200];
    if (!cp_cache_path(classpath, path, sizeof(path))) return;
    char tmp[1300];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp.%lu", path, cp_getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return;
    CpCacheWriter w = { NULL, 0, 0, cp_fnv64_init(), 0 };
    cp_cw_raw(&w, CP_CACHE_MAGIC, 8);
    cp_cw_u32(&w, CP_CACHE_VERSION);
    cp_cw_str(&w, classpath);
    cp_cw_u32(&w, (uint32_t)archives);
    for (int i = 0; i < c->root_count && !w.err; i++) {
        CpRoot *r = &c->roots[i];
        if (!r->is_archive) continue;
        int64_t sz = 0, mt = 0, ct = 0;
        uint64_t ino = 0;
        if (cp_file_sig(r->path, &sz, &mt, &ct, &ino) != 0) { w.err = 1; break; }
        cp_cw_str(&w, r->path);
        cp_cw_u32(&w, (uint32_t)(r->is_boot > 0 ? 1 : 0));
        cp_cw_u64(&w, r->zip_base >= 0 ? (uint64_t)r->zip_base : 0);
        cp_cw_u64(&w, (uint64_t)sz);
        cp_cw_u64(&w, (uint64_t)mt);
        cp_cw_u64(&w, (uint64_t)ct);
        cp_cw_u64(&w, ino);
        cp_cw_entries(&w, r->entries, r->entry_count);
        cp_cw_entries(&w, r->resources, r->resource_count);
    }
    if (!w.err) {
        uint8_t footer[8];
        for (int i = 0; i < 8; i++) footer[i] = (uint8_t)(w.h >> (8 * i));
        cp_cw_reserve(&w, 8);
        if (!w.err) {
            memcpy(w.buf + w.len, footer, 8);
            w.len += 8;
        }
    }
    if (!w.err) {
        FILE *f = fopen(tmp, "wb");
        if (!f) {
            w.err = 1;
        } else {
            if (fwrite(w.buf, 1, w.len, f) != w.len) w.err = 1;
            if (fclose(f) != 0) w.err = 1;
        }
    }
    free(w.buf);
    if (w.err) { remove(tmp); return; }
#if defined(_WIN32) && !defined(__CYGWIN__)
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) remove(tmp);
#else
    if (rename(tmp, path) != 0) remove(tmp);
#endif
}

typedef struct {
    const uint8_t *p;
    size_t len;
    size_t pos;
    int err;
} CpCacheReader;

static const uint8_t *cp_cr_take(CpCacheReader *r, size_t n) {
    if (r->err || n > r->len - r->pos) { r->err = 1; return NULL; }
    const uint8_t *at = r->p + r->pos;
    r->pos += n;
    return at;
}
static uint16_t cp_cr_u16(CpCacheReader *r) {
    const uint8_t *b = cp_cr_take(r, 2);
    return b ? (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8)) : 0;
}
static uint32_t cp_cr_u32(CpCacheReader *r) {
    const uint8_t *b = cp_cr_take(r, 4);
    return b ? ((uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24)) : 0;
}
static uint64_t cp_cr_u64(CpCacheReader *r) {
    const uint8_t *b = cp_cr_take(r, 8);
    if (!b) return 0;
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | (uint64_t)b[i];
    return v;
}
static char *cp_cr_str(CpCacheReader *r, uint32_t *out_len) {
    uint32_t n = cp_cr_u32(r);
    if (out_len) *out_len = n;
    if (r->err || n > (1u << 20)) { r->err = 1; return NULL; }
    const uint8_t *b = cp_cr_take(r, (size_t)n);
    if (!b) return NULL;
    char *s = malloc((size_t)n + 1);
    if (!s) { r->err = 1; return NULL; }
    if (n) memcpy(s, b, (size_t)n);
    s[n] = 0;
    return s;
}

static int cp_cr_entries(CpCacheReader *r, CpZipEntry **out_arr, int *out_count) {
    *out_arr = NULL;
    *out_count = 0;
    uint32_t n = cp_cr_u32(r);
    if (r->err || n > 4000000u) { r->err = 1; return -1; }
    if (n == 0) return 0;
    CpZipEntry *arr = calloc((size_t)n, sizeof(*arr));
    if (!arr) { r->err = 1; return -1; }
    char *prev = NULL;
    size_t prev_len = 0, prev_cap = 0;
    for (uint32_t i = 0; i < n; i++) {
        arr[i].local_off = cp_cr_u32(r);
        arr[i].comp_size = cp_cr_u32(r);
        arr[i].uncomp_size = cp_cr_u32(r);
        arr[i].nested_base = cp_cr_u32(r);
        arr[i].method = cp_cr_u16(r);
        uint32_t shared = cp_cr_u16(r);
        uint32_t suffix = cp_cr_u16(r);
        if (r->err || shared > prev_len) { r->err = 1; break; }
        const uint8_t *sb = cp_cr_take(r, (size_t)suffix);
        if (!sb) break;
        size_t nlen = (size_t)shared + (size_t)suffix;
        if (nlen + 1u > prev_cap) {
            size_t ncap = nlen + 1u + 64u;
            char *np = (char *)realloc(prev, ncap);
            if (!np) { r->err = 1; break; }
            prev = np;
            prev_cap = ncap;
        }
        if (suffix) memcpy(prev + shared, sb, (size_t)suffix);
        prev[nlen] = 0;
        prev_len = nlen;
        char *nm = malloc(nlen + 1u);
        if (!nm) { r->err = 1; break; }
        memcpy(nm, prev, nlen + 1u);
        arr[i].name = nm;
    }
    free(prev);
    if (r->err) {
        for (uint32_t k = 0; k < n; k++) free(arr[k].name);
        free(arr);
        return -1;
    }
    *out_arr = arr;
    *out_count = (int)n;
    return 0;
}

static int cp_cache_load(CpCache *c, const char *classpath) {
    if (!c || !c->roots || !classpath || !cp_cache_enabled()) return 0;
    char path[1200];
    if (!cp_cache_path(classpath, path, sizeof(path))) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long fsz = ftell(f);
    if (fsz < 8 + 4 + 4 + 4 + 8 || fsz > 256L * 1024L * 1024L) { fclose(f); return 0; }
    rewind(f);
    uint8_t *buf = malloc((size_t)fsz);
    if (!buf) { fclose(f); return 0; }
    size_t got = fread(buf, 1, (size_t)fsz, f);
    fclose(f);
    if (got != (size_t)fsz) { free(buf); return 0; }
    size_t payload_len = (size_t)fsz - 8u;
    uint64_t want = 0;
    for (int i = 7; i >= 0; i--) want = (want << 8) | (uint64_t)buf[payload_len + (size_t)i];
    uint64_t h = cp_fnv64_init();
    cp_fnv64_update(&h, buf, payload_len);
    if (h != want) { free(buf); return 0; }

    CpCacheReader r = { buf, payload_len, 0, 0 };
    const uint8_t *magic = cp_cr_take(&r, 8);
    if (!magic || memcmp(magic, CP_CACHE_MAGIC, 8) != 0) { free(buf); return 0; }
    uint32_t ver = cp_cr_u32(&r);
    if (ver != CP_CACHE_VERSION) { free(buf); return 0; }
    uint32_t cp_len = 0;
    char *cp_saved = cp_cr_str(&r, &cp_len);
    if (r.err || !cp_saved || strcmp(cp_saved, classpath) != 0) {
        free(cp_saved);
        free(buf);
        return 0;
    }
    free(cp_saved);
    uint32_t archives = cp_cr_u32(&r);

    int cur_archives = 0;
    for (int i = 0; i < c->root_count; i++)
        if (c->roots[i].is_archive) cur_archives++;
    if (archives != (uint32_t)cur_archives || archives == 0) { free(buf); return 0; }

    int *root_idx = (int *)malloc((size_t)archives * sizeof(int));
    CpCacheRootData *data = (CpCacheRootData *)calloc((size_t)archives, sizeof(*data));
    uint32_t *boots = (uint32_t *)calloc((size_t)archives, sizeof(uint32_t));
    uint64_t *zbs = (uint64_t *)calloc((size_t)archives, sizeof(uint64_t));
    if (!root_idx || !data || !boots || !zbs) {
        free(root_idx); free(data); free(boots); free(zbs); free(buf);
        return 0;
    }
    int ai = 0;
    for (int i = 0; i < c->root_count; i++)
        if (c->roots[i].is_archive) root_idx[ai++] = i;

    int ok = 1;
    for (uint32_t i = 0; i < archives && ok; i++) {
        CpRoot *root = &c->roots[root_idx[i]];
        uint32_t plen = 0;
        char *p_saved = cp_cr_str(&r, &plen);
        if (r.err || !p_saved || strcmp(p_saved, root->path) != 0) {
            free(p_saved);
            ok = 0;
            break;
        }
        free(p_saved);
        boots[i] = cp_cr_u32(&r);
        zbs[i] = cp_cr_u64(&r);
        uint64_t sz_saved = cp_cr_u64(&r);
        uint64_t mt_saved = cp_cr_u64(&r);
        uint64_t ct_saved = cp_cr_u64(&r);
        uint64_t ino_saved = cp_cr_u64(&r);
        int64_t sz_now = 0, mt_now = 0, ct_now = 0;
        uint64_t ino_now = 0;
        if (r.err || boots[i] > 1 ||
            cp_file_sig(root->path, &sz_now, &mt_now, &ct_now, &ino_now) != 0 ||
            (uint64_t)sz_now != sz_saved || (uint64_t)mt_now != mt_saved ||
            (uint64_t)ct_now != ct_saved || ino_now != ino_saved) {
            ok = 0;
            break;
        }
        if (cp_cr_entries(&r, &data[i].entries, &data[i].entry_count) != 0 ||
            cp_cr_entries(&r, &data[i].resources, &data[i].resource_count) != 0) {
            ok = 0;
            break;
        }
    }
    if (!ok || r.err || r.pos != r.len) {
        ok = 0;
    } else {
        for (uint32_t i = 0; i < archives; i++) {
            CpRoot *root = &c->roots[root_idx[i]];
            root->is_boot = (int)boots[i];
            root->zip_base = (long)zbs[i];
            root->entries = data[i].entries;
            root->entry_count = data[i].entry_count;
            root->entry_cap = data[i].entry_count;
            root->resources = data[i].resources;
            root->resource_count = data[i].resource_count;
            root->resource_cap = data[i].resource_count;
            root->loaded = 1;
            memset(&data[i], 0, sizeof(data[i]));
        }
    }
    if (!ok) {
        for (uint32_t i = 0; i < archives; i++) cp_cache_root_data_free(&data[i]);
    }
    free(root_idx);
    free(data);
    free(boots);
    free(zbs);
    free(buf);
    return ok;
}

static void cp_ensure_class_index(CpCache *c) {
    if (!c || c->class_hash_built) return;
    c->class_hash_built = 1;
    c->has_unindexed_root = 0;
    const char *slow_env = getenv("CSG_CP_SLOW");
    int slow = (slow_env && slow_env[0] && strcmp(slow_env, "0") != 0);
    double _t_start = slow ? prof_now_ms() : 0.0;
    double _t_cache0 = slow ? prof_now_ms() : 0.0;
    int cache_loaded = cp_cache_load(c, c->classpath);
    double _t_cache1 = slow ? prof_now_ms() : 0.0;
    int all_archives_loaded = 1;
    size_t total = 0;
    for (int i = 0; i < c->root_count; i++) {
        CpRoot *r = &c->roots[i];
        if (!r->is_archive) {
            cp_dir_ensure_index(r);
            if (!r->dir_ok) c->has_unindexed_root = 1;
        } else {
            if (r->loaded != 1 && cp_load_archive(r) != 0)
                c->has_unindexed_root = 1;
            if (r->loaded != 1) {
                c->has_unindexed_root = 1;
                all_archives_loaded = 0;
            }
        }
        total += (size_t)r->entry_count;
    }
    double _t_roots = slow ? prof_now_ms() : 0.0;
    if (!cache_loaded && all_archives_loaded && c->root_count > 0)
        cp_cache_write(c, c->classpath);
    double _t_write = slow ? prof_now_ms() : 0.0;
    int cap = 256;
    while ((size_t)cap < total * 2u + 64u) cap *= 2;
    CpClassIdxSlot *tab = calloc((size_t)cap, sizeof(CpClassIdxSlot));
    if (!tab) {
        c->has_unindexed_root = 1;
        return;
    }
    uint32_t mask = (uint32_t)(cap - 1);
    for (int ri = 0; ri < c->root_count; ri++) {
        CpRoot *r = &c->roots[ri];
        for (int ei = 0; ei < r->entry_count; ei++) {
            const char *nm = r->entries[ei].name;
            if (!nm) continue;
            uint32_t pos = cp_str_hash(nm) & mask;
            int dup = 0;
            while (tab[pos].name) {
                if (strcmp(tab[pos].name, nm) == 0) { dup = 1; break; }
                pos = (pos + 1u) & mask;
            }
            if (!dup) {
                tab[pos].name = nm;
                tab[pos].root_idx = ri;
                tab[pos].entry_idx = ei;
            }
        }
    }
    c->class_hash = tab;
    c->class_hash_cap = cap;
    if (slow) {
        double _t_end = prof_now_ms();
        fprintf(stderr,
                "[cpslow] class-index total=%.1fms cache_%s=%.1fms roots=%.1fms write=%.1fms hash=%.1fms roots=%d entries=%zu cap=%d\n",
                _t_end - _t_start, cache_loaded ? "hit" : "miss",
                _t_cache1 - _t_cache0, _t_roots - _t_cache1,
                _t_write - _t_roots, _t_end - _t_write, c->root_count, total, cap);
    }
}

static const CpClassIdxSlot *cp_global_find_class(const CpCache *c, const char *binary) {
    if (!c || !c->class_hash || c->class_hash_cap <= 0 || !binary) return NULL;
    uint32_t mask = (uint32_t)(c->class_hash_cap - 1);
    uint32_t pos = cp_str_hash(binary) & mask;
    for (;;) {
        const CpClassIdxSlot *s = &c->class_hash[pos];
        if (!s->name) return NULL;
        if (strcmp(s->name, binary) == 0) return s;
        pos = (pos + 1u) & mask;
    }
}


int cp_has_class(const char *classpath, const char *binary_name) {
    if (!binary_name || !binary_name[0]) return 0;
    double _pt0 = PROF_T0();
    int _rc = cp_has_class_impl(classpath, binary_name);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_has_class");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _rc;
}

static int cp_has_class_impl(const char *classpath, const char *binary_name) {
    cp_prepare(classpath);
    cp_ensure_class_index(g_cp);
    const CpClassIdxSlot *hit = cp_global_find_class(g_cp, binary_name);
    if (hit) return 1;
    if (!g_cp->has_unindexed_root) return 0;
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) {
            int known = cp_dir_class_known(r, binary_name);
            if (known == 1) return 1;
            if (known == 0) continue;
            char path[1024];
            int n = snprintf(path, sizeof(path), "%s%c%s.class", r->path,
                             CP_PATH_SEP, binary_name);
            if (n > 0 && (size_t)n < sizeof(path)) {
                struct stat st;
                if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) return 1;
            }
        } else {
            if (cp_load_archive(r) != 0) continue;
            if (cp_find_entry(r, binary_name)) return 1;
        }
    }
    return 0;
}


/* ---------- 资源读取与 jar 资源枚举（运行时 CSR/R3 需要） ---------- */
static uint8_t *cp_read_file_region(FILE *f, long off, size_t len) {
    if (fseek(f, off, SEEK_SET) != 0) return NULL;
    uint8_t *buf = malloc(len ? len : 1);
    if (!buf) return NULL;
    if (len && fread(buf, 1, len, f) != len) { free(buf); return NULL; }
    return buf;
}

static int cp_archive_lookup_impl(const char *path, const char *want, CpZipEntry *e);

static int cp_archive_lookup(const char *path, const char *want, CpZipEntry *e) {
    double _pt0 = PROF_T0();
    int _rc = cp_archive_lookup_impl(path, want, e);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_archive_lookup(scan central dir)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _rc;
}

/* 在单个归档的中央目录中查找精确条目名；成功返回 0 并填充 e。 */
static int cp_archive_lookup_impl(const char *path, const char *want, CpZipEntry *e) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long fsz = ftell(f);
    if (fsz < 22) { fclose(f); return -1; }
    size_t tailn = (size_t)fsz < 65557u ? (size_t)fsz : 65557u;
    uint8_t *tail = cp_read_file_region(f, fsz - (long)tailn, tailn);
    if (!tail) { fclose(f); return -1; }
    size_t eocd = (size_t)-1;
    for (size_t i = tailn - 21u; i > 0; i--) {
        size_t pos = i - 1;
        if (le32(tail + pos) == 0x06054b50u) {
            uint16_t comment = le16(tail + pos + 20);
            if (pos + 22u + comment == tailn) { eocd = pos; break; }
        }
    }
    if (eocd == (size_t)-1) { free(tail); fclose(f); return -1; }
    uint32_t cd_size = le32(tail + eocd + 12);
    uint32_t cd_off = le32(tail + eocd + 16);
    size_t eocd_abs = (size_t)(fsz - (long)tailn) + eocd;
    if ((size_t)cd_size > eocd_abs) { free(tail); fclose(f); return -1; }
    size_t cd_actual = eocd_abs - (size_t)cd_size;
    size_t base = cd_actual >= (size_t)cd_off ? cd_actual - (size_t)cd_off : 0;
    free(tail);
    uint8_t *cd = cp_read_file_region(f, (long)cd_actual, cd_size);
    if (!cd) { fclose(f); return -1; }
    int found = -1;
    size_t p = 0;
    while (p + 46u <= cd_size && le32(cd + p) == 0x02014b50u) {
        uint16_t flags = le16(cd + p + 8);
        uint16_t method = le16(cd + p + 10);
        uint32_t comp = le32(cd + p + 20);
        uint32_t uncomp = le32(cd + p + 24);
        uint16_t fnlen = le16(cd + p + 28);
        uint16_t exlen = le16(cd + p + 30);
        uint16_t cmtlen = le16(cd + p + 32);
        uint32_t local_off = le32(cd + p + 42);
        if (p + 46u + fnlen > cd_size) break;
        if ((flags & 1u) == 0 && (method == 0 || method == 8) && fnlen == strlen(want) &&
            memcmp(cd + p + 46, want, fnlen) == 0) {
            memset(e, 0, sizeof(*e));
            e->local_off = local_off; /* cp_extract_entry 会按归档重新计算 base */
            e->nested_base = 0;
            e->comp_size = comp; e->uncomp_size = uncomp; e->method = method;
            found = 0;
            break;
        }
        p += 46u + fnlen + exlen + cmtlen;
    }
    free(cd);
    fclose(f);
    return found;
}

static const CpZipEntry *cp_find_resource_first(const CpRoot *r, const char *name) {
    if (!r || !r->resources || r->resource_count <= 0) return NULL;
    int lo = 0, hi = r->resource_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (strcmp(r->resources[mid].name, name) < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo < r->resource_count && strcmp(r->resources[lo].name, name) == 0)
        return &r->resources[lo];
    return NULL;
}

static int cp_read_resource_impl(const char *classpath, const char *name,
                                 uint8_t **out, size_t *out_len);

int cp_read_resource(const char *classpath, const char *name,
                     uint8_t **out, size_t *out_len) {
    double _pt0 = PROF_T0();
    int _rc = cp_read_resource_impl(classpath, name, out, out_len);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_read_resource");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _rc;
}

static int cp_read_resource_impl(const char *classpath, const char *name,
                                 uint8_t **out, size_t *out_len) {
    if (!name || !name[0] || !out) return -1;
    const char *nm = name;
    while (*nm == '/') nm++;
    cp_prepare(classpath);
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) {
            if (cp_dir_resource_known(r, nm) == 0) continue;
            char path[1536];
            int n = snprintf(path, sizeof(path), "%s%c%s", r->path, CP_PATH_SEP, nm);
            if (n <= 0 || (size_t)n >= sizeof(path)) continue;
            size_t len = 0; uint8_t *data = cp_read_all(path, &len);
            if (data) { *out = data; if (out_len) *out_len = len; return 0; }
        } else if (cp_root_is_boot(r)) {
            /* 先尝试外层精确条目（如 META-INF/MANIFEST.MF），避免无谓索引全部嵌套 jar。 */
            CpZipEntry e;
            if (cp_archive_lookup(r->path, nm, &e) == 0 &&
                cp_extract_entry(r->path, &e, out, out_len) == 0) return 0;
            if (cp_load_archive(r) == 0) {
                const CpZipEntry *re = cp_find_resource_first(r, nm);
                if (re && cp_extract_root(r, re, out, out_len) == 0) return 0;
            }
        } else {
            /* 普通归档：优先用启动期建立的资源二分索引；索引完整且未命中时
               直接判定不存在，避免对每个 jar 重读整个中央目录。 */
            int indexed = (cp_load_archive(r) == 0);
            const CpZipEntry *re = indexed ? cp_find_resource_first(r, nm) : NULL;
            if (re) {
                if (cp_extract_root(r, re, out, out_len) == 0) return 0;
            } else if (indexed) {
                continue;
            }
            CpZipEntry e;
            if (cp_archive_lookup(r->path, nm, &e) == 0 &&
                cp_extract_entry(r->path, &e, out, out_len) == 0) return 0;
        }
    }
    return -1;
}

static int cp_append_resource_result(uint8_t ***outs, size_t **lens, int *count, int *cap,
                                     uint8_t *buf, size_t blen) {
    if (*count >= *cap) {
        int nc = *cap ? *cap * 2 : 4;
        uint8_t **nto = realloc(*outs, (size_t)nc * sizeof(uint8_t *));
        if (!nto) return -1;
        *outs = nto;
        size_t *ntl = realloc(*lens, (size_t)nc * sizeof(size_t));
        if (!ntl) return -1;
        *lens = ntl;
        *cap = nc;
    }
    (*outs)[*count] = buf;
    (*lens)[*count] = blen;
    (*count)++;
    return 0;
}

static int cp_read_resources_impl(const char *classpath, const char *name,
                                  uint8_t ***outs, size_t **lens, int *out_count);

int cp_read_resources(const char *classpath, const char *name,
                      uint8_t ***outs, size_t **lens, int *out_count) {
    double _pt0 = PROF_T0();
    int _rc = cp_read_resources_impl(classpath, name, outs, lens, out_count);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_read_resources");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _rc;
}

static int cp_read_resources_impl(const char *classpath, const char *name,
                                  uint8_t ***outs, size_t **lens, int *out_count) {
    if (!name || !name[0] || !outs || !lens || !out_count) return -1;
    *outs = NULL;
    *lens = NULL;
    *out_count = 0;
    const char *nm = name;
    while (*nm == '/') nm++;
    cp_prepare(classpath);
    int cap = 0, count = 0;
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) {
            if (cp_dir_resource_known(r, nm) == 0) continue;
            char path[1536];
            int n = snprintf(path, sizeof(path), "%s%c%s", r->path, CP_PATH_SEP, nm);
            if (n <= 0 || (size_t)n >= sizeof(path)) continue;
            size_t len = 0; uint8_t *data = cp_read_all(path, &len);
            if (data && cp_append_resource_result(outs, lens, &count, &cap, data, len) != 0) {
                free(data); break;
            }
        } else if (cp_root_is_boot(r)) {
            if (cp_load_archive(r) != 0) continue;
            int lo = 0, hi = r->resource_count;
            while (lo < hi) {
                int mid = lo + (hi - lo) / 2;
                if (strcmp(r->resources[mid].name, nm) < 0) lo = mid + 1;
                else hi = mid;
            }
            for (int k = lo; k < r->resource_count &&
                              strcmp(r->resources[k].name, nm) == 0; k++) {
                uint8_t *buf = NULL; size_t blen = 0;
                if (cp_extract_root(r, &r->resources[k], &buf, &blen) != 0) continue;
                if (cp_append_resource_result(outs, lens, &count, &cap, buf, blen) != 0) {
                    free(buf);
                    continue;
                }
            }
        } else if (cp_load_archive(r) == 0) {
            int lo = 0, hi = r->resource_count;
            while (lo < hi) {
                int mid = lo + (hi - lo) / 2;
                if (strcmp(r->resources[mid].name, nm) < 0) lo = mid + 1;
                else hi = mid;
            }
            for (int k = lo; k < r->resource_count &&
                              strcmp(r->resources[k].name, nm) == 0; k++) {
                uint8_t *buf = NULL; size_t blen = 0;
                if (cp_extract_root(r, &r->resources[k], &buf, &blen) != 0) continue;
                if (cp_append_resource_result(outs, lens, &count, &cap, buf, blen) != 0) {
                    free(buf);
                    continue;
                }
            }
        } else {
            CpZipEntry e;
            if (cp_archive_lookup(r->path, nm, &e) == 0) {
                uint8_t *buf = NULL; size_t blen = 0;
                if (cp_extract_entry(r->path, &e, &buf, &blen) == 0) {
                    if (cp_append_resource_result(outs, lens, &count, &cap, buf, blen) != 0)
                        free(buf);
                }
            }
        }
    }
    *out_count = count;
    return 0;
}

int cp_find_resource_roots(const char *classpath, const char *name,
                           int **out_roots, int *out_count) {
    if (!out_roots || !out_count) return -1;
    *out_roots = NULL;
    *out_count = 0;
    if (!name || !name[0]) return -1;
    const char *nm = name;
    while (*nm == '/') nm++;
    if (!*nm) return -1;
    cp_prepare(classpath);
    int cap = 0, count = 0;
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        int exists = 0;
        if (!r->is_archive) {
            int known = cp_dir_resource_known(r, nm);
            if (known == 1) exists = 1;
            else if (known < 0) {
                char path[1536];
                int n = snprintf(path, sizeof(path), "%s%c%s", r->path, CP_PATH_SEP, nm);
                if (n > 0 && (size_t)n < sizeof(path)) {
                    FILE *f = fopen(path, "rb");
                    if (f) { exists = 1; fclose(f); }
                }
            }
        } else if (cp_root_is_boot(r)) {
            if (cp_load_archive(r) == 0) {
                CpZipEntry e;
                if (cp_archive_lookup(r->path, nm, &e) == 0 ||
                    cp_find_resource_first(r, nm) != NULL)
                    exists = 1;
            }
        } else if (cp_load_archive(r) == 0) {
            if (cp_find_resource_first(r, nm) != NULL) exists = 1;
        } else {
            CpZipEntry e;
            if (cp_archive_lookup(r->path, nm, &e) == 0) exists = 1;
        }
        if (exists) {
            if (count >= cap) {
                int nc = cap ? cap * 2 : 4;
                int *nt = realloc(*out_roots, (size_t)nc * sizeof(int));
                if (!nt) break;
                *out_roots = nt;
                cap = nc;
            }
            (*out_roots)[count++] = i;
        }
    }
    *out_count = count;
    return 0;
}

int cp_find_resource_hits(const char *classpath, const char *name,
                          int **out_roots, int **out_occurrences, int *out_count) {
    if (!out_roots || !out_occurrences || !out_count) return -1;
    *out_roots = NULL;
    *out_occurrences = NULL;
    *out_count = 0;
    if (!name || !name[0]) return -1;
    const char *nm = name;
    while (*nm == '/') nm++;
    if (!*nm) return -1;
    cp_prepare(classpath);
    int cap = 0, count = 0;
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) {
            int known = cp_dir_resource_known(r, nm);
            int exists = 0;
            if (known == 1) exists = 1;
            else if (known < 0) {
                char path[1536];
                int n = snprintf(path, sizeof(path), "%s%c%s", r->path, CP_PATH_SEP, nm);
                if (n > 0 && (size_t)n < sizeof(path)) {
                    FILE *f = fopen(path, "rb");
                    if (f) { exists = 1; fclose(f); }
                }
            }
            if (exists) {
                if (count >= cap) {
                    int nc = cap ? cap * 2 : 8;
                    int *nt = realloc(*out_roots, (size_t)nc * sizeof(int));
                    int *no = realloc(*out_occurrences, (size_t)nc * sizeof(int));
                    if (!nt || !no) { if (nt) *out_roots = nt; if (no) *out_occurrences = no; break; }
                    *out_roots = nt; *out_occurrences = no; cap = nc;
                }
                (*out_roots)[count] = i;
                (*out_occurrences)[count] = 0;
                count++;
            }
            continue;
        }
        if (cp_load_archive(r) == 0) {
            const CpZipEntry *res = r->resources;
            int lo = 0, hi = r->resource_count;
            while (lo < hi) {
                int mid = lo + (hi - lo) / 2;
                if (strcmp(res[mid].name, nm) < 0) lo = mid + 1;
                else hi = mid;
            }
            int occ = 0;
            for (int k = lo; k < r->resource_count && strcmp(res[k].name, nm) == 0; k++) {
                if (count >= cap) {
                    int nc = cap ? cap * 2 : 8;
                    int *nt = realloc(*out_roots, (size_t)nc * sizeof(int));
                    int *no = realloc(*out_occurrences, (size_t)nc * sizeof(int));
                    if (!nt || !no) { if (nt) *out_roots = nt; if (no) *out_occurrences = no; return -1; }
                    *out_roots = nt; *out_occurrences = no; cap = nc;
                }
                (*out_roots)[count] = i;
                (*out_occurrences)[count] = occ++;
                count++;
            }
        } else {
            CpZipEntry e;
            if (cp_archive_lookup(r->path, nm, &e) == 0) {
                if (count >= cap) {
                    int nc = cap ? cap * 2 : 8;
                    int *nt = realloc(*out_roots, (size_t)nc * sizeof(int));
                    int *no = realloc(*out_occurrences, (size_t)nc * sizeof(int));
                    if (!nt || !no) { if (nt) *out_roots = nt; if (no) *out_occurrences = no; break; }
                    *out_roots = nt; *out_occurrences = no; cap = nc;
                }
                (*out_roots)[count] = i;
                (*out_occurrences)[count] = 0;
                count++;
            }
        }
    }
    *out_count = count;
    return 0;
}

int cp_read_resource_by_hit(const char *classpath, int root_index, int occurrence,
                            const char *name, uint8_t **out, size_t *out_len) {
    if (!name || !out || occurrence < 0) return -1;
    const char *nm = name;
    while (*nm == '/') nm++;
    if (!*nm) return -1;
    cp_prepare(classpath);
    if (root_index < 0 || root_index >= g_cp->root_count) return -1;
    CpRoot *r = &g_cp->roots[root_index];
    if (!r->is_archive) {
        if (occurrence != 0) return -1;
        if (cp_dir_resource_known(r, nm) == 0) return -1;
        char path[1536];
        int n = snprintf(path, sizeof(path), "%s%c%s", r->path, CP_PATH_SEP, nm);
        if (n <= 0 || (size_t)n >= sizeof(path)) return -1;
        size_t len = 0;
        uint8_t *data = cp_read_all(path, &len);
        if (!data) return -1;
        *out = data;
        if (out_len) *out_len = len;
        return 0;
    }
    if (cp_load_archive(r) == 0) {
        int lo = 0, hi = r->resource_count;
        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;
            if (strcmp(r->resources[mid].name, nm) < 0) lo = mid + 1;
            else hi = mid;
        }
        int k = lo + occurrence;
        if (k >= r->resource_count || strcmp(r->resources[k].name, nm) != 0) return -1;
        return cp_extract_root(r, &r->resources[k], out, out_len);
    }
    if (occurrence == 0) {
        CpZipEntry e;
        if (cp_archive_lookup(r->path, nm, &e) == 0 &&
            cp_extract_entry(r->path, &e, out, out_len) == 0) return 0;
    }
    return -1;
}

int cp_read_resource_by_root(const char *classpath, int root_index, const char *name,
                             uint8_t **out, size_t *out_len) {
    if (!name || !out) return -1;
    const char *nm = name;
    while (*nm == '/') nm++;
    if (!*nm) return -1;
    cp_prepare(classpath);
    if (root_index < 0 || root_index >= g_cp->root_count) return -1;
    CpRoot *r = &g_cp->roots[root_index];
    if (!r->is_archive) {
        if (cp_dir_resource_known(r, nm) == 0) return -1;
        char path[1536];
        int n = snprintf(path, sizeof(path), "%s%c%s", r->path, CP_PATH_SEP, nm);
        if (n <= 0 || (size_t)n >= sizeof(path)) return -1;
        size_t len = 0;
        uint8_t *data = cp_read_all(path, &len);
        if (!data) return -1;
        *out = data;
        if (out_len) *out_len = len;
        return 0;
    }
    if (cp_root_is_boot(r)) {
        CpZipEntry e;
        if (cp_archive_lookup(r->path, nm, &e) == 0 &&
            cp_extract_entry(r->path, &e, out, out_len) == 0) return 0;
        if (cp_load_archive(r) == 0) {
            const CpZipEntry *re = cp_find_resource_first(r, nm);
            if (re && cp_extract_root(r, re, out, out_len) == 0) return 0;
        }
        return -1;
    }
    if (cp_load_archive(r) == 0) {
        const CpZipEntry *re = cp_find_resource_first(r, nm);
        if (re && cp_extract_root(r, re, out, out_len) == 0) return 0;
        if (re == NULL) return -1; /* 索引完整：该归档确实无此条目 */
    }
    CpZipEntry e;
    if (cp_archive_lookup(r->path, nm, &e) == 0 &&
        cp_extract_entry(r->path, &e, out, out_len) == 0) return 0;
    return -1;
}

static int cp_list_archive_resources_impl(const char *classpath, const char *prefix,
                                          const char *suffix, char ***out, int *out_count);

int cp_list_archive_resources(const char *classpath, const char *prefix,
                              const char *suffix, char ***out, int *out_count) {
    double _pt0 = PROF_T0();
    int _rc = cp_list_archive_resources_impl(classpath, prefix, suffix, out, out_count);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("cp_list_archive_resources");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _rc;
}

static int cp_list_archive_resources_impl(const char *classpath, const char *prefix,
                                          const char *suffix, char ***out, int *out_count) {
    if (!out || !out_count) return -1;
    size_t plen = prefix ? strlen(prefix) : 0;
    size_t slen = suffix ? strlen(suffix) : 0;
    cp_prepare(classpath);
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) continue;
        if (cp_load_archive(r) != 0) continue;
        int lo = 0, hi = r->resource_count;
        if (plen > 0) {
            while (lo < hi) {
                int mid = lo + (hi - lo) / 2;
                if (strcmp(r->resources[mid].name, prefix) < 0) lo = mid + 1;
                else hi = mid;
            }
        }
        for (int k = lo; k < r->resource_count; k++) {
            const char *nm = r->resources[k].name;
            if (plen > 0 && strncmp(nm, prefix, plen) != 0) {
                if (strcmp(nm, prefix) >= 0 && strncmp(nm, prefix, plen) != 0) break;
                continue;
            }
            size_t nlen = strlen(nm);
            if (slen > 0 && (nlen < slen || memcmp(nm + nlen - slen, suffix, slen) != 0))
                continue;
            char *copy = malloc(nlen + 1);
            if (!copy) continue;
            memcpy(copy, nm, nlen + 1);
            char **tmp = realloc(*out, (size_t)(*out_count + 1) * sizeof(char *));
            if (tmp) { *out = tmp; (*out)[*out_count] = copy; (*out_count)++; }
            else free(copy);
        }
    }
    return 0;
}

int cp_list_boot_app_classes(const char *classpath, char ***out, int *out_count) {
    if (!out || !out_count) return -1;
    *out = NULL;
    *out_count = 0;
    cp_prepare(classpath);
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive || !cp_root_is_boot(r)) continue;
        if (cp_load_archive(r) != 0) continue;
        for (int k = 0; k < r->resource_count; k++) {
            CpZipEntry *re = &r->resources[k];
            if (re->nested_base != 0) continue; /* 只取 BOOT-INF/classes 应用类 */
            size_t nlen = strlen(re->name);
            if (!cp_ends_with(re->name, nlen, ".class")) continue;
            if (nlen < 6) continue;
            size_t blen = nlen - 6;
            char *bin = malloc(blen + 1);
            if (!bin) continue;
            memcpy(bin, re->name, blen); bin[blen] = 0;
            char **tmp = realloc(*out, (size_t)(*out_count + 1) * sizeof(char *));
            if (tmp) { *out = tmp; (*out)[*out_count] = bin; (*out_count)++; }
            else free(bin);
        }
    }
    return 0;
}

int cp_read_class(const char *classpath, const char *binary_name,
                  uint8_t **out, size_t *out_len) {
    if (!binary_name || !binary_name[0] || !out) return -1;
    double _pt0 = PROF_T0();
    static int s_slow_init = 0;
    static int s_slow_on = 0;
    if (!s_slow_init) {
        s_slow_init = 1;
        const char *e = getenv("CSG_CP_SLOW");
        s_slow_on = (e && e[0] && strcmp(e, "0") != 0);
    }
    cp_prepare(classpath);
    cp_ensure_class_index(g_cp);
    const CpClassIdxSlot *ghit = cp_global_find_class(g_cp, binary_name);
    if (ghit) {
        CpRoot *r = &g_cp->roots[ghit->root_idx];
        if (!r->is_archive) {
            char path[1024];
            int n = snprintf(path, sizeof(path), "%s%c%s.class", r->path,
                             CP_PATH_SEP, binary_name);
            if (n > 0 && (size_t)n < sizeof(path)) {
                size_t len = 0;
                uint8_t *data = cp_read_all(path, &len);
                if (data) {
                    *out = data;
                    if (out_len) *out_len = len;
                    if (_pt0 > 0.0) {
                        static int s_hit = -2;
                        if (s_hit == -2) s_hit = prof_slot("cp_read_class[hit]");
                        prof_add(s_hit, prof_now_ms() - _pt0, 1);
                    }
                    return 0;
                }
            }
        } else {
            const CpZipEntry *e = &r->entries[ghit->entry_idx];
            if (cp_extract_root(r, e, out, out_len) == 0) {
                if (_pt0 > 0.0) {
                    static int s_hit = -2;
                    if (s_hit == -2) s_hit = prof_slot("cp_read_class[hit]");
                    prof_add(s_hit, prof_now_ms() - _pt0, 1);
                }
                return 0;
            }
        }
    } else if (!g_cp->has_unindexed_root) {
        if (_pt0 > 0.0) {
            double _el = prof_now_ms() - _pt0;
            static int s_miss = -2;
            if (s_miss == -2) s_miss = prof_slot("cp_read_class[miss]");
            prof_add(s_miss, _el, 1);
        }
        return -1;
    }
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        double _r0 = s_slow_on ? prof_now_ms() : 0.0;
        if (!r->is_archive) {
            if (cp_dir_class_known(r, binary_name) == 0) {
                if (s_slow_on) {
                    double _dt = prof_now_ms() - _r0;
                    if (_dt > 50.0)
                        fprintf(stderr, "[cpslow] dir-known %.1fms root=%d %s class=%s\n",
                                _dt, i, r->path, binary_name);
                }
                continue;
            }
            char path[1024];
            int n = snprintf(path, sizeof(path), "%s%c%s.class", r->path,
                             CP_PATH_SEP, binary_name);
            if (n <= 0 || (size_t)n >= sizeof(path)) continue;
            size_t len = 0;
            uint8_t *data = cp_read_all(path, &len);
            if (data) {
                *out = data;
                if (out_len) *out_len = len;
                return 0;
            }
            if (s_slow_on) {
                double _dt = prof_now_ms() - _r0;
                if (_dt > 50.0)
                    fprintf(stderr, "[cpslow] dir-io %.1fms root=%d %s class=%s\n",
                            _dt, i, r->path, binary_name);
            }
        } else {
            if (cp_load_archive(r) != 0) continue;
            const CpZipEntry *e = cp_find_entry(r, binary_name);
            if (e && cp_extract_root(r, e, out, out_len) == 0) {
                if (_pt0 > 0.0) {
                    static int s_hit = -2;
                    if (s_hit == -2) s_hit = prof_slot("cp_read_class[hit]");
                    prof_add(s_hit, prof_now_ms() - _pt0, 1);
                }
                return 0;
            }
            if (s_slow_on) {
                double _dt = prof_now_ms() - _r0;
                if (_dt > 50.0)
                    fprintf(stderr, "[cpslow] jar-scan %.1fms root=%d %s class=%s\n",
                            _dt, i, r->path, binary_name);
            }
        }
    }
    if (_pt0 > 0.0) {
        double _el = prof_now_ms() - _pt0;
        static int s_miss = -2;
        if (s_miss == -2) s_miss = prof_slot("cp_read_class[miss]");
        prof_add(s_miss, _el, 1);
        if (s_slow_on && _el > 200.0)
            fprintf(stderr, "[cpslow] MISS total %.1fms roots=%d class=%s\n",
                    _el, g_cp->root_count, binary_name);
    }
    return -1;
}

int cp_has_package(const char *classpath, const char *binary_name) {
    if (!binary_name || !binary_name[0]) return 0;
    cp_prepare(classpath);
    char prefix[1024];
    int pn = snprintf(prefix, sizeof(prefix), "%s/", binary_name);
    if (pn <= 0 || (size_t)pn >= sizeof(prefix)) return 0;
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) {
            char path[1024];
            int n = snprintf(path, sizeof(path), "%s%c%s", r->path,
                             CP_PATH_SEP, binary_name);
            if (n <= 0 || (size_t)n >= sizeof(path)) continue;
            struct stat st;
            if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 1;
        } else {
            if (cp_load_archive(r) != 0) continue;
            /* entries 按名字排序：lower_bound 找第一个 >= prefix */
            int lo = 0, hi = r->entry_count;
            while (lo < hi) {
                int mid = lo + (hi - lo) / 2;
                if (strcmp(r->entries[mid].name, prefix) < 0) lo = mid + 1;
                else hi = mid;
            }
            if (lo < r->entry_count &&
                strncmp(r->entries[lo].name, prefix, (size_t)pn) == 0)
                return 1;
        }
    }
    return 0;
}