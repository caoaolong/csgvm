#include "classpath.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32) && !defined(__CYGWIN__)
#include <windows.h>
#define CP_PATH_SEP '\\'
#else
#include <dirent.h>
#define CP_PATH_SEP '/'
#endif

typedef struct {
    char *name;              /* 二进制类名，无 .class 后缀 */
    uint32_t local_off;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint16_t method;
} CpZipEntry;

typedef struct {
    char *path;
    int is_archive;
    int loaded;
    CpZipEntry *entries;
    int entry_count;
} CpRoot;

typedef struct {
    char *classpath;
    CpRoot *roots;
    int root_count;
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

static void cp_root_add_archive(CpCache *c, const char *path) {
    CpRoot *tmp = realloc(c->roots, (size_t)(c->root_count + 1) * sizeof(*tmp));
    if (!tmp) return;
    c->roots = tmp;
    CpRoot *r = &c->roots[c->root_count++];
    memset(r, 0, sizeof(*r));
    r->path = cp_strdup(path);
    r->is_archive = 1;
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
        }
        free(c->roots);
    }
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
    if (g_cp_active >= 0 && g_cp_slots[g_cp_active].classpath &&
        strcmp(g_cp_slots[g_cp_active].classpath, cp) == 0) {
        g_cp_stamp[g_cp_active] = ++g_cp_tick;
        g_cp = &g_cp_slots[g_cp_active];
        return;
    }
    for (int i = 0; i < CP_CACHE_SLOTS; i++) {
        if (g_cp_slots[i].classpath &&
            strcmp(g_cp_slots[i].classpath, cp) == 0) {
            g_cp_active = i;
            g_cp_stamp[i] = ++g_cp_tick;
            g_cp = &g_cp_slots[i];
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
        while (*p && is_cp_sep(cp, p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_cp_sep(cp, p)) p++;
        size_t n = (size_t)(p - start);
        while (n > 0 && (start[n - 1] == '/' || start[n - 1] == '\\')) n--;
        if (n == 0) continue;
        char buf[1024];
        if (n >= sizeof(buf)) continue;
        memcpy(buf, start, n);
        buf[n] = 0;
        cp_root_add_path(g_cp, buf);
    }
}

static int cmp_zip_entry(const void *a, const void *b) {
    const CpZipEntry *ea = a;
    const CpZipEntry *eb = b;
    return strcmp(ea->name, eb->name);
}

/* 读取归档中央目录，只索引 *.class 条目。JMOD 的 zip 数据前有 4 字节头，
   通过 EOCD / 中央目录实际位置计算 base 偏移兼容普通 jar 与 jmod。 */
static int cp_load_archive(CpRoot *r) {
    if (r->loaded) return 0;
    r->loaded = 1;
    size_t len = 0;
    uint8_t *data = cp_read_all(r->path, &len);
    if (!data) return -1;
    if (len < 22) { free(data); return -1; }
    size_t scan_min = len > 65535u + 22u ? len - 65535u - 22u : 0;
    size_t eocd = (size_t)-1;
    for (size_t i = len - 22u + 1; i > scan_min; i--) {
        size_t pos = i - 1;
        if (le32(data + pos) == 0x06054b50u) {
            uint16_t comment = le16(data + pos + 20);
            if (pos + 22u + comment == len) { eocd = pos; break; }
        }
    }
    if (eocd == (size_t)-1) { free(data); return -1; }
    uint32_t total = le16(data + eocd + 10);
    uint32_t cd_size = le32(data + eocd + 12);
    uint32_t cd_off = le32(data + eocd + 16);
    if (total == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) {
        free(data);
        return -1; /* 不处理 zip64（当前依赖规模用不到） */
    }
    if ((size_t)cd_size > eocd) { free(data); return -1; }
    size_t cd_actual = eocd - (size_t)cd_size;
    size_t p = cd_actual;
    int cap = 0;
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
        const char *cls = nm;
        size_t clen = nlen;
        if (clen > 8 && strncmp(cls, "classes/", 8) == 0) {
            cls += 8;
            clen -= 8;
        }
        if (clen > 6 && strncmp(cls + clen - 6, ".class", 6) == 0 &&
            (flags & 1u) == 0 && (method == 0 || method == 8)) {
            if (r->entry_count >= cap) {
                int nc = cap ? cap * 2 : 256;
                CpZipEntry *tmp = realloc(r->entries, (size_t)nc * sizeof(*tmp));
                if (!tmp) break;
                r->entries = tmp;
                cap = nc;
            }
            CpZipEntry *e = &r->entries[r->entry_count];
            e->name = malloc(clen - 6 + 1);
            if (e->name) {
                memcpy(e->name, cls, clen - 6);
                e->name[clen - 6] = 0;
                e->local_off = local_off;
                e->comp_size = comp;
                e->uncomp_size = uncomp;
                e->method = method;
                r->entry_count++;
            }
        }
        p += 46u + fnlen + exlen + cmtlen;
    }
    if (r->entry_count > 1) {
        qsort(r->entries, (size_t)r->entry_count, sizeof(CpZipEntry), cmp_zip_entry);
    }
    /* 提取阶段重新从 EOCD 计算 base（jmod 为 4），这里只需释放索引读取缓冲。 */
    free(data);
    return 0;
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

/* ---------- raw DEFLATE 解压（RFC 1951，puff 风格） ---------- */
typedef struct {
    const uint8_t *in;
    size_t len;
    size_t pos;
    uint32_t bitbuf;
    int bitcnt;
    int err;
} InflateBits;

typedef struct {
    short count[16];
    short symbol[288];
} InflateHuff;

static int inf_bits(InflateBits *b, int need, uint32_t *out) {
    uint32_t v = b->bitbuf;
    while (b->bitcnt < need) {
        if (b->pos >= b->len) { b->err = 1; return -1; }
        v |= (uint32_t)b->in[b->pos++] << b->bitcnt;
        b->bitcnt += 8;
    }
    b->bitbuf = need >= 32 ? 0 : (v >> need);
    b->bitcnt -= need;
    *out = need == 0 ? 0 : (v & ((need == 32) ? 0xFFFFFFFFu : ((1u << need) - 1u)));
    return 0;
}

static int inf_huff_build(InflateHuff *h, const short *lengths, int n) {
    short offs[16];
    for (int len = 0; len <= 15; len++) h->count[len] = 0;
    for (int sym = 0; sym < n; sym++) h->count[lengths[sym]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return -1;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (int sym = 0; sym < n; sym++) {
        if (lengths[sym] != 0) h->symbol[offs[lengths[sym]]++] = (short)sym;
    }
    return left;
}

static int inf_decode(InflateBits *b, const InflateHuff *h) {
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
            for (size_t i = 0; i < len; i++) {
                out[*out_pos] = out[*out_pos - dist];
                (*out_pos)++;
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

static int cp_extract_entry(const char *archive_path, const CpZipEntry *e,
                            uint8_t **out, size_t *out_len) {
    FILE *f = fopen(archive_path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long fsz = ftell(f);
    if (fsz < 22) { fclose(f); return -1; }
    /* 找 EOCD 并计算前置头 base 偏移（jmod 为 4） */
    size_t tailn = (size_t)fsz < 65557u ? (size_t)fsz : 65557u;
    uint8_t *tail = malloc(tailn);
    if (!tail) { fclose(f); return -1; }
    if (fseek(f, fsz - (long)tailn, SEEK_SET) != 0 ||
        fread(tail, 1, tailn, f) != tailn) {
        free(tail);
        fclose(f);
        return -1;
    }
    size_t base = 0;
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
    size_t lho = base + (size_t)e->local_off;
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
    uint8_t *buf = malloc(e->uncomp_size ? e->uncomp_size : 1);
    if (!buf) { free(comp); return -1; }
    if (e->method == 0) {
        if (e->comp_size != e->uncomp_size) { free(comp); free(buf); return -1; }
        memcpy(buf, comp, e->uncomp_size);
        free(comp);
    } else {
        size_t actual = 0;
        int rc = inflate_raw(comp, e->comp_size, buf, e->uncomp_size, &actual);
        free(comp);
        if (rc != 0 || actual != e->uncomp_size) { free(buf); return -1; }
    }
    *out = buf;
    if (out_len) *out_len = e->uncomp_size;
    return 0;
}

int cp_has_class(const char *classpath, const char *binary_name) {
    if (!binary_name || !binary_name[0]) return 0;
    cp_prepare(classpath);
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) {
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

int cp_read_class(const char *classpath, const char *binary_name,
                  uint8_t **out, size_t *out_len) {
    if (!binary_name || !binary_name[0] || !out) return -1;
    cp_prepare(classpath);
    for (int i = 0; i < g_cp->root_count; i++) {
        CpRoot *r = &g_cp->roots[i];
        if (!r->is_archive) {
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
        } else {
            if (cp_load_archive(r) != 0) continue;
            const CpZipEntry *e = cp_find_entry(r, binary_name);
            if (e && cp_extract_entry(r->path, e, out, out_len) == 0) return 0;
        }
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