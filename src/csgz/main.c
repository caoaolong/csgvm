#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(_WIN32) && !defined(__CYGWIN__)
#include <windows.h>
#define PATH_SEP '\\'
#else
#include <dirent.h>
#include <unistd.h>
#define PATH_SEP '/'
#endif

typedef struct StrList {
    char **items;
    int count;
    int cap;
    int (*push)(struct StrList *self, const char *s);
    void (*clear)(struct StrList *self);
} StrList;

typedef struct EntryMeta {
    char *name;
    uint16_t method;
    uint32_t crc;
    uint32_t csize;
    uint32_t usize;
    uint32_t offset;
} EntryMeta;

typedef struct ZipWriter {
    FILE *fp;
    EntryMeta *entries;
    int count;
    int cap;
    uint16_t dtime;
    uint16_t ddate;
    int failed;
    int (*add_stored_file)(struct ZipWriter *self, const char *name,
                           const char *src_path);
    int (*add_stored_bytes)(struct ZipWriter *self, const char *name,
                            const void *data, size_t len);
    int (*add_raw_entry)(struct ZipWriter *self, const char *name,
                         uint16_t method, uint32_t crc, uint32_t csize,
                         uint32_t usize, const void *raw, size_t raw_len);
    int (*write_central_dir)(struct ZipWriter *self);
    void (*destroy)(struct ZipWriter *self);
} ZipWriter;

typedef struct RawEntry {
    char *name;
    uint16_t method;
    uint32_t crc;
    uint32_t csize;
    uint32_t usize;
    unsigned char *data;
} RawEntry;

typedef struct LoaderEntries {
    RawEntry *items;
    int count;
    int cap;
    int has_launcher_boot3;
    int has_launcher_boot4;
} LoaderEntries;

typedef struct PackOptions {
    const char *output;
    const char *main_class;
    const char *start_class;
    const char *loader;
    const char *boot_version;
    StrList classes;
    StrList libs;
    StrList lib_entry_names;
} PackOptions;

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "csgz: out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)xmalloc(n);
    memcpy(p, s, n);
    return p;
}


static char *fmt_alloc(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return xstrdup("");
    }
    char *buf = (char *)xmalloc((size_t)n + 1);
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return buf;
}

static int strlist_push(StrList *self, const char *s) {
    if (self->count == self->cap) {
        int ncap = self->cap ? self->cap * 2 : 8;
        char **ni = (char **)realloc(self->items, (size_t)ncap * sizeof(char *));
        if (!ni) return -1;
        self->items = ni;
        self->cap = ncap;
    }
    self->items[self->count++] = xstrdup(s);
    return 0;
}

static void strlist_clear(StrList *self) {
    for (int i = 0; i < self->count; i++) free(self->items[i]);
    free(self->items);
    memset(self, 0, sizeof(*self));
    self->push = strlist_push;
    self->clear = strlist_clear;
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static int path_is_dir(const char *path) {
#if defined(_WIN32) && !defined(__CYGWIN__)
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (st.st_mode & S_IFDIR) != 0;
#endif
}

static int path_is_file(const char *path) {
#if defined(_WIN32) && !defined(__CYGWIN__)
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (st.st_mode & S_IFREG) != 0;
#endif
}

static int path_file_size(const char *path, uint64_t *size_out) {
#if defined(_WIN32) && !defined(__CYGWIN__)
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d)) return -1;
    ULARGE_INTEGER u;
    u.LowPart = d.nFileSizeLow;
    u.HighPart = d.nFileSizeHigh;
    *size_out = u.QuadPart;
    return 0;
#else
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    *size_out = (uint64_t)st.st_size;
    return 0;
#endif
}

static char *join_path(const char *a, const char *b) {
    size_t la = strlen(a);
    int slash = la > 0 && (a[la - 1] == '/' || a[la - 1] == '\\');
    return fmt_alloc("%s%s%s", a, slash ? "" : (PATH_SEP == '\\' ? "\\" : "/"),
                     b);
}

static int ends_with_ci(const char *s, const char *suffix) {
    size_t ls = strlen(s);
    size_t lf = strlen(suffix);
    if (lf > ls) return 0;
    for (size_t i = 0; i < lf; i++) {
        char a = s[ls - lf + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static const char *base_name(const char *path) {
    const char *p = path;
    const char *b = path;
    while (*p) {
        if (*p == '/' || *p == '\\') b = p + 1;
        p++;
    }
    return b;
}

static int list_dir(const char *path, StrList *names) {
#if defined(_WIN32) && !defined(__CYGWIN__)
    char *pat = join_path(path, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        if (names->push(names, fd.cFileName) != 0) {
            FindClose(h);
            return -1;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (names->push(names, de->d_name) != 0) {
            closedir(d);
            return -1;
        }
    }
    closedir(d);
#endif
    if (names->count > 1)
        qsort(names->items, (size_t)names->count, sizeof(char *), cmp_str_ptr);
    return 0;
}

/* ---------------------------- ZIP writer ---------------------------- */

static uint32_t crc32_update(uint32_t crc, const unsigned char *p, size_t n) {
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1)));
    }
    return crc;
}

static uint32_t crc32_bytes(const void *data, size_t len) {
    return crc32_update(0xFFFFFFFFu, (const unsigned char *)data, len) ^
           0xFFFFFFFFu;
}

static int put_u16(FILE *f, uint16_t v) {
    unsigned char b[2];
    b[0] = (unsigned char)(v & 0xFF);
    b[1] = (unsigned char)((v >> 8) & 0xFF);
    return fwrite(b, 1, 2, f) == 2 ? 0 : -1;
}

static int put_u32(FILE *f, uint32_t v) {
    unsigned char b[4];
    b[0] = (unsigned char)(v & 0xFF);
    b[1] = (unsigned char)((v >> 8) & 0xFF);
    b[2] = (unsigned char)((v >> 16) & 0xFF);
    b[3] = (unsigned char)((v >> 24) & 0xFF);
    return fwrite(b, 1, 4, f) == 4 ? 0 : -1;
}

static int zw_name_exists(const ZipWriter *self, const char *name) {
    for (int i = 0; i < self->count; i++)
        if (strcmp(self->entries[i].name, name) == 0) return 1;
    return 0;
}

static int zw_reserve_entry(ZipWriter *self, const char *name) {
    if (zw_name_exists(self, name)) {
        fprintf(stderr, "csgz: duplicate entry: %s\n", name);
        self->failed = 1;
        return -1;
    }
    if (self->count == self->cap) {
        int ncap = self->cap ? self->cap * 2 : 64;
        EntryMeta *ne =
            (EntryMeta *)realloc(self->entries, (size_t)ncap * sizeof(EntryMeta));
        if (!ne) {
            fprintf(stderr, "csgz: out of memory\n");
            self->failed = 1;
            return -1;
        }
        self->entries = ne;
        self->cap = ncap;
    }
    return 0;
}

static int zw_write_local_header(ZipWriter *self, const char *name,
                                 uint16_t method, uint32_t crc, uint32_t csize,
                                 uint32_t usize) {
    uint32_t offset = (uint32_t)ftell(self->fp);
    uint16_t nlen = (uint16_t)strlen(name);
    if (put_u32(self->fp, 0x04034b50u) != 0 ||
        put_u16(self->fp, 20) != 0 || put_u16(self->fp, 0x0800) != 0 ||
        put_u16(self->fp, method) != 0 || put_u16(self->fp, self->dtime) != 0 ||
        put_u16(self->fp, self->ddate) != 0 || put_u32(self->fp, crc) != 0 ||
        put_u32(self->fp, csize) != 0 || put_u32(self->fp, usize) != 0 ||
        put_u16(self->fp, nlen) != 0 || put_u16(self->fp, 0) != 0 ||
        fwrite(name, 1, nlen, self->fp) != nlen) {
        self->failed = 1;
        return -1;
    }
    EntryMeta *e = &self->entries[self->count++];
    e->name = xstrdup(name);
    e->method = method;
    e->crc = crc;
    e->csize = csize;
    e->usize = usize;
    e->offset = offset;
    return 0;
}

static int zw_add_stored_bytes(ZipWriter *self, const char *name,
                               const void *data, size_t len) {
    if (len > UINT32_MAX || strlen(name) > 0xFFFF) {
        fprintf(stderr, "csgz: entry too large: %s\n", name);
        self->failed = 1;
        return -1;
    }
    if (zw_reserve_entry(self, name) != 0) return -1;
    uint32_t crc = crc32_bytes(data, len);
    if (zw_write_local_header(self, name, 0, crc, (uint32_t)len,
                              (uint32_t)len) != 0)
        return -1;
    if (len && fwrite(data, 1, len, self->fp) != len) {
        self->failed = 1;
        return -1;
    }
    return 0;
}

static int zw_add_raw_entry(ZipWriter *self, const char *name,
                            uint16_t method, uint32_t crc, uint32_t csize,
                            uint32_t usize, const void *raw, size_t raw_len) {
    if (raw_len != csize || strlen(name) > 0xFFFF) {
        fprintf(stderr, "csgz: invalid raw entry: %s\n", name);
        self->failed = 1;
        return -1;
    }
    if (method != 0 && method != 8) {
        fprintf(stderr, "csgz: unsupported compression method %u for %s\n",
                (unsigned)method, name);
        self->failed = 1;
        return -1;
    }
    if (method == 0 && csize != usize) {
        fprintf(stderr, "csgz: invalid stored entry sizes: %s\n", name);
        self->failed = 1;
        return -1;
    }
    if (zw_reserve_entry(self, name) != 0) return -1;
    if (zw_write_local_header(self, name, method, crc, csize, usize) != 0)
        return -1;
    if (raw_len && fwrite(raw, 1, raw_len, self->fp) != raw_len) {
        self->failed = 1;
        return -1;
    }
    return 0;
}

static int zw_add_stored_file(ZipWriter *self, const char *name,
                              const char *src_path) {
    uint64_t sz64 = 0;
    if (path_file_size(src_path, &sz64) != 0) {
        fprintf(stderr, "csgz: cannot stat: %s\n", src_path);
        self->failed = 1;
        return -1;
    }
    if (sz64 > UINT32_MAX || strlen(name) > 0xFFFF) {
        fprintf(stderr, "csgz: entry too large: %s\n", name);
        self->failed = 1;
        return -1;
    }
    FILE *in = fopen(src_path, "rb");
    if (!in) {
        fprintf(stderr, "csgz: cannot open: %s\n", src_path);
        self->failed = 1;
        return -1;
    }
    unsigned char buf[65536];
    uint32_t crc = 0xFFFFFFFFu;
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), in)) > 0)
        crc = crc32_update(crc, buf, got);
    crc ^= 0xFFFFFFFFu;
    if (ferror(in) || fseek(in, 0, SEEK_SET) != 0) {
        fclose(in);
        self->failed = 1;
        return -1;
    }
    if (zw_reserve_entry(self, name) != 0) {
        fclose(in);
        return -1;
    }
    uint32_t sz = (uint32_t)sz64;
    if (zw_write_local_header(self, name, 0, crc, sz, sz) != 0) {
        fclose(in);
        return -1;
    }
    uint64_t written = 0;
    while ((got = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, got, self->fp) != got) {
            fclose(in);
            self->failed = 1;
            return -1;
        }
        written += got;
    }
    fclose(in);
    if (written != sz64) {
        fprintf(stderr, "csgz: read/write length mismatch: %s\n", src_path);
        self->failed = 1;
        return -1;
    }
    return 0;
}

static int zw_write_central_dir(ZipWriter *self) {
    long cd_start = ftell(self->fp);
    for (int i = 0; i < self->count; i++) {
        EntryMeta *e = &self->entries[i];
        uint16_t nlen = (uint16_t)strlen(e->name);
        if (put_u32(self->fp, 0x02014b50u) != 0 ||
            put_u16(self->fp, 20) != 0 || put_u16(self->fp, 20) != 0 ||
            put_u16(self->fp, 0x0800) != 0 || put_u16(self->fp, e->method) != 0 ||
            put_u16(self->fp, self->dtime) != 0 ||
            put_u16(self->fp, self->ddate) != 0 ||
            put_u32(self->fp, e->crc) != 0 ||
            put_u32(self->fp, e->csize) != 0 ||
            put_u32(self->fp, e->usize) != 0 || put_u16(self->fp, nlen) != 0 ||
            put_u16(self->fp, 0) != 0 || put_u16(self->fp, 0) != 0 ||
            put_u16(self->fp, 0) != 0 || put_u16(self->fp, 0) != 0 ||
            put_u32(self->fp, 0) != 0 || put_u32(self->fp, e->offset) != 0 ||
            fwrite(e->name, 1, nlen, self->fp) != nlen) {
            self->failed = 1;
            return -1;
        }
    }
    long cd_end = ftell(self->fp);
    if (cd_start < 0 || cd_end < cd_start ||
        (uint64_t)(cd_end - cd_start) > UINT32_MAX) {
        self->failed = 1;
        return -1;
    }
    uint32_t cd_size = (uint32_t)(cd_end - cd_start);
    uint32_t cd_offset = (uint32_t)cd_start;
    if (put_u32(self->fp, 0x06054b50u) != 0 || put_u16(self->fp, 0) != 0 ||
        put_u16(self->fp, 0) != 0 || put_u16(self->fp, (uint16_t)self->count) != 0 ||
        put_u16(self->fp, (uint16_t)self->count) != 0 ||
        put_u32(self->fp, cd_size) != 0 || put_u32(self->fp, cd_offset) != 0 ||
        put_u16(self->fp, 0) != 0) {
        self->failed = 1;
        return -1;
    }
    return fflush(self->fp) == 0 ? 0 : -1;
}

static void zw_destroy(ZipWriter *self) {
    if (!self) return;
    if (self->fp) fclose(self->fp);
    for (int i = 0; i < self->count; i++) free(self->entries[i].name);
    free(self->entries);
    free(self);
}

static ZipWriter *zw_create(const char *path) {
    ZipWriter *w = (ZipWriter *)calloc(1, sizeof(ZipWriter));
    if (!w) return NULL;
    w->fp = fopen(path, "wb");
    if (!w->fp) {
        free(w);
        return NULL;
    }
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm) {
        w->dtime = (uint16_t)((tm->tm_hour << 11) | (tm->tm_min << 5) |
                              (tm->tm_sec / 2));
        int year = tm->tm_year + 1900;
        if (year < 1980) year = 1980;
        w->ddate =
            (uint16_t)(((year - 1980) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday);
    }
    w->add_stored_file = zw_add_stored_file;
    w->add_stored_bytes = zw_add_stored_bytes;
    w->add_raw_entry = zw_add_raw_entry;
    w->write_central_dir = zw_write_central_dir;
    w->destroy = zw_destroy;
    return w;
}

/* ---------------------------- directory add ---------------------------- */

static int pack_add_dir_tree(ZipWriter *zw, const char *dir_path,
                             const char *rel_path, const char *entry_prefix) {
    StrList names;
    memset(&names, 0, sizeof(names));
    names.push = strlist_push;
    names.clear = strlist_clear;
    if (list_dir(dir_path, &names) != 0) {
        fprintf(stderr, "csgz: cannot read directory: %s\n", dir_path);
        return -1;
    }
    int rc = 0;
    if (rel_path && rel_path[0]) {
        char *dentry = fmt_alloc("%s%s/", entry_prefix, rel_path);
        if (!zw_name_exists(zw, dentry) &&
            zw->add_stored_bytes(zw, dentry, "", 0) != 0)
            rc = -1;
        free(dentry);
    }
    for (int i = 0; i < names.count && rc == 0; i++) {
        const char *nm = names.items[i];
        char *full = join_path(dir_path, nm);
        char *rel = (rel_path && rel_path[0])
                        ? fmt_alloc("%s/%s", rel_path, nm)
                        : xstrdup(nm);
        if (path_is_dir(full)) {
            rc = pack_add_dir_tree(zw, full, rel, entry_prefix);
        } else if (path_is_file(full)) {
            char *entry = fmt_alloc("%s%s", entry_prefix, rel);
            rc = zw->add_stored_file(zw, entry, full);
            free(entry);
        }
        free(rel);
        free(full);
    }
    names.clear(&names);
    return rc;
}

/* ---------------------------- loader jar/dir ---------------------------- */

static uint16_t get_u16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static const char *kLoaderPrefix = "org/springframework/boot/loader/";
static const char *kLoaderService = "META-INF/services/java.nio.file.spi.FileSystemProvider";
static const char *kLauncherBoot3 = "org/springframework/boot/loader/JarLauncher.class";
static const char *kLauncherBoot4 =
    "org/springframework/boot/loader/launch/JarLauncher.class";

static void loader_append(LoaderEntries *le, RawEntry re) {
    if (le->count == le->cap) {
        int ncap = le->cap ? le->cap * 2 : 128;
        RawEntry *ni =
            (RawEntry *)realloc(le->items, (size_t)ncap * sizeof(RawEntry));
        if (!ni) {
            fprintf(stderr, "csgz: out of memory\n");
            exit(1);
        }
        le->items = ni;
        le->cap = ncap;
    }
    le->items[le->count++] = re;
    if (strcmp(re.name, kLauncherBoot3) == 0) le->has_launcher_boot3 = 1;
    if (strcmp(re.name, kLauncherBoot4) == 0) le->has_launcher_boot4 = 1;
}

static int loader_read_jar(const char *jar_path, LoaderEntries *le) {
    FILE *f = fopen(jar_path, "rb");
    if (!f) {
        fprintf(stderr, "csgz: cannot open loader jar: %s\n", jar_path);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long fsize = ftell(f);
    if (fsize < 22) {
        fprintf(stderr, "csgz: invalid zip/jar: %s\n", jar_path);
        fclose(f);
        return -1;
    }
    size_t tail_len = (size_t)fsize < 65557 ? (size_t)fsize : 65557;
    unsigned char *tail = (unsigned char *)xmalloc(tail_len);
    if (fseek(f, fsize - (long)tail_len, SEEK_SET) != 0 ||
        fread(tail, 1, tail_len, f) != tail_len) {
        free(tail);
        fclose(f);
        return -1;
    }
    long eocd = -1;
    for (long i = (long)tail_len - 22; i >= 0; i--) {
        if (get_u32(tail + i) == 0x06054b50u) {
            uint16_t comment_len = get_u16(tail + i + 20);
            if ((size_t)i + 22 + comment_len == tail_len) {
                eocd = i;
                break;
            }
        }
    }
    if (eocd < 0) {
        fprintf(stderr, "csgz: cannot find zip end record: %s\n", jar_path);
        free(tail);
        fclose(f);
        return -1;
    }
    uint16_t total = get_u16(tail + eocd + 10);
    uint32_t cd_size = get_u32(tail + eocd + 12);
    uint32_t cd_off = get_u32(tail + eocd + 16);
    free(tail);
    if ((long)cd_off + (long)cd_size > fsize) {
        fprintf(stderr, "csgz: invalid zip central directory: %s\n", jar_path);
        fclose(f);
        return -1;
    }
    if (fseek(f, (long)cd_off, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    for (uint16_t idx = 0; idx < total; idx++) {
        unsigned char hdr[46];
        if (fread(hdr, 1, 46, f) != 46 || get_u32(hdr) != 0x02014b50u) {
            fprintf(stderr, "csgz: bad central directory entry: %s\n", jar_path);
            fclose(f);
            return -1;
        }
        uint16_t method = get_u16(hdr + 10);
        uint32_t crc = get_u32(hdr + 16);
        uint32_t csize = get_u32(hdr + 20);
        uint32_t usize = get_u32(hdr + 24);
        uint16_t nlen = get_u16(hdr + 28);
        uint16_t xlen = get_u16(hdr + 30);
        uint16_t clen = get_u16(hdr + 32);
        uint32_t local_off = get_u32(hdr + 42);
        char *name = (char *)xmalloc((size_t)nlen + 1);
        if (fread(name, 1, nlen, f) != nlen) {
            free(name);
            fclose(f);
            return -1;
        }
        name[nlen] = 0;
        if (xlen && fseek(f, xlen, SEEK_CUR) != 0) {
            free(name);
            fclose(f);
            return -1;
        }
        if (clen && fseek(f, clen, SEEK_CUR) != 0) {
            free(name);
            fclose(f);
            return -1;
        }
        size_t plen = strlen(kLoaderPrefix);
        int take = (strncmp(name, kLoaderPrefix, plen) == 0 &&
                    name[nlen - 1] != '/') ||
                   strcmp(name, kLoaderService) == 0;
        if (!take) {
            free(name);
            continue;
        }
        if (method != 0 && method != 8) {
            fprintf(stderr, "csgz: unsupported loader entry compression: %s\n",
                    name);
            free(name);
            fclose(f);
            return -1;
        }
        long cur = ftell(f);
        if (fseek(f, (long)local_off, SEEK_SET) != 0) {
            free(name);
            fclose(f);
            return -1;
        }
        unsigned char lhdr[30];
        if (fread(lhdr, 1, 30, f) != 30 || get_u32(lhdr) != 0x04034b50u) {
            fprintf(stderr, "csgz: bad local header in loader jar: %s\n", name);
            free(name);
            fclose(f);
            return -1;
        }
        uint16_t lnlen = get_u16(lhdr + 26);
        uint16_t lxlen = get_u16(lhdr + 28);
        long data_off = (long)local_off + 30 + lnlen + lxlen;
        if (fseek(f, data_off, SEEK_SET) != 0) {
            free(name);
            fclose(f);
            return -1;
        }
        unsigned char *raw = (unsigned char *)xmalloc(csize ? csize : 1);
        if (csize && fread(raw, 1, csize, f) != csize) {
            fprintf(stderr, "csgz: cannot read loader entry: %s\n", name);
            free(raw);
            free(name);
            fclose(f);
            return -1;
        }
        RawEntry re;
        re.name = name;
        re.method = method;
        re.crc = crc;
        re.csize = csize;
        re.usize = usize;
        re.data = raw;
        loader_append(le, re);
        if (fseek(f, cur, SEEK_SET) != 0) {
            fprintf(stderr, "csgz: seek failed in loader jar\n");
            fclose(f);
            return -1;
        }
    }
    fclose(f);
    return 0;
}

static int loader_read_dir(const char *dir, const char *rel, LoaderEntries *le) {
    StrList names;
    memset(&names, 0, sizeof(names));
    names.push = strlist_push;
    names.clear = strlist_clear;
    if (list_dir(dir, &names) != 0) {
        fprintf(stderr, "csgz: cannot read loader directory: %s\n", dir);
        return -1;
    }
    int rc = 0;
    for (int i = 0; i < names.count && rc == 0; i++) {
        const char *nm = names.items[i];
        char *full = join_path(dir, nm);
        char *r = (rel && rel[0]) ? fmt_alloc("%s/%s", rel, nm) : xstrdup(nm);
        if (path_is_dir(full)) {
            rc = loader_read_dir(full, r, le);
        } else if (path_is_file(full)) {
            if (strcmp(r, "META-INF/MANIFEST.MF") != 0) {
                uint64_t sz64 = 0;
                if (path_file_size(full, &sz64) != 0 || sz64 > UINT32_MAX) {
                    fprintf(stderr, "csgz: loader file too large: %s\n", full);
                    rc = -1;
                } else {
                    FILE *fp = fopen(full, "rb");
                    if (!fp) {
                        rc = -1;
                    } else {
                        unsigned char *raw =
                            (unsigned char *)xmalloc((size_t)sz64 ? (size_t)sz64
                                                                 : 1);
                        if (sz64 && fread(raw, 1, (size_t)sz64, fp) != (size_t)sz64) {
                            fprintf(stderr, "csgz: cannot read loader file: %s\n",
                                    full);
                            free(raw);
                            rc = -1;
                        } else {
                            RawEntry re;
                            re.name = xstrdup(r);
                            re.method = 0;
                            re.crc = crc32_bytes(raw, (size_t)sz64);
                            re.csize = (uint32_t)sz64;
                            re.usize = (uint32_t)sz64;
                            re.data = raw;
                            loader_append(le, re);
                        }
                        fclose(fp);
                    }
                }
            }
        }
        free(r);
        free(full);
    }
    names.clear(&names);
    return rc;
}

/* ---------------------------- CLI / packaging ---------------------------- */

static void usage(FILE *out, const char *prog) {
    fprintf(out,
            "usage: %s -o <out.jar> --classes <dir> [options]\n"
            "\n"
            "Pack class/resource directories and dependency jars into a fat jar.\n"
            "\n"
            "Options:\n"
            "  -o, --output <jar>        output jar path (required)\n"
            "  --classes <dir>           add class/resource directory (repeatable)\n"
            "  -C <dir>                  alias for --classes <dir>\n"
            "  --lib <jar|dir>           add dependency jar; directory adds *.jar\n"
            "                            (repeatable)\n"
            "  --start-class <class>     create Spring Boot fat jar with Start-Class\n"
            "  --main <class>            manifest Main-Class (defaults to Spring Boot\n"
            "                            JarLauncher when --start-class is used)\n"
            "  --loader <jar|dir>        Spring Boot loader classes source; jar may be\n"
            "                            an existing executable Boot jar (copies\n"
            "                            org/springframework/boot/loader/**)\n"
            "  --boot-version <ver>      optional Spring-Boot-Version manifest value\n"
            "  -h, --help                show this help\n"
            "\n"
            "Without --start-class, classes are packed at jar root for a plain\n"
            "executable/resource jar. With --start-class, the layout is:\n"
            "  META-INF/MANIFEST.MF, org/springframework/boot/loader/**,\n"
            "  BOOT-INF/classes/**, BOOT-INF/lib/*.jar, BOOT-INF/classpath.idx\n",
            prog);
}

static int parse_args(int argc, char **argv, PackOptions *opt) {
    memset(opt, 0, sizeof(*opt));
    opt->classes.push = strlist_push;
    opt->classes.clear = strlist_clear;
    opt->libs.push = strlist_push;
    opt->libs.clear = strlist_clear;
    opt->lib_entry_names.push = strlist_push;
    opt->lib_entry_names.clear = strlist_clear;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout, argv[0]);
            exit(0);
        } else if (strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "csgz: missing value for %s\n", a);
                return -1;
            }
            opt->output = argv[i];
        } else if (strcmp(a, "--classes") == 0 || strcmp(a, "-C") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "csgz: missing value for %s\n", a);
                return -1;
            }
            opt->classes.push(&opt->classes, argv[i]);
        } else if (strcmp(a, "--lib") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "csgz: missing value for %s\n", a);
                return -1;
            }
            opt->libs.push(&opt->libs, argv[i]);
        } else if (strcmp(a, "--main") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "csgz: missing value for --main\n");
                return -1;
            }
            opt->main_class = argv[i];
        } else if (strcmp(a, "--start-class") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "csgz: missing value for --start-class\n");
                return -1;
            }
            opt->start_class = argv[i];
        } else if (strcmp(a, "--loader") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "csgz: missing value for --loader\n");
                return -1;
            }
            opt->loader = argv[i];
        } else if (strcmp(a, "--boot-version") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "csgz: missing value for --boot-version\n");
                return -1;
            }
            opt->boot_version = argv[i];
        } else {
            fprintf(stderr, "csgz: unknown option: %s\n", a);
            return -1;
        }
    }
    if (!opt->output) {
        fprintf(stderr, "csgz: -o/--output is required\n");
        return -1;
    }
    if (opt->classes.count == 0) {
        fprintf(stderr, "csgz: at least one --classes directory is required\n");
        return -1;
    }
    if (!opt->start_class && opt->libs.count > 0) {
        fprintf(stderr,
                "csgz: --lib requires --start-class (Spring Boot fat jar mode)\n");
        return -1;
    }
    if (opt->start_class && !opt->loader) {
        fprintf(stderr, "csgz: --start-class requires --loader <jar|dir>\n");
        return -1;
    }
    return 0;
}

static int collect_lib_files(const PackOptions *opt, StrList *out) {
    for (int i = 0; i < opt->libs.count; i++) {
        const char *p = opt->libs.items[i];
        if (path_is_dir(p)) {
            StrList names;
            memset(&names, 0, sizeof(names));
            names.push = strlist_push;
            names.clear = strlist_clear;
            if (list_dir(p, &names) != 0) {
                fprintf(stderr, "csgz: cannot read lib directory: %s\n", p);
                return -1;
            }
            for (int k = 0; k < names.count; k++) {
                if (!ends_with_ci(names.items[k], ".jar")) continue;
                char *full = join_path(p, names.items[k]);
                if (path_is_file(full)) out->push(out, full);
                free(full);
            }
            names.clear(&names);
        } else if (path_is_file(p)) {
            out->push(out, p);
        } else {
            fprintf(stderr, "csgz: lib not found: %s\n", p);
            return -1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    PackOptions opt;
    if (parse_args(argc, argv, &opt) != 0) {
        usage(stderr, argv[0]);
        return 1;
    }
    int boot = opt.start_class != NULL;
    LoaderEntries loader;
    memset(&loader, 0, sizeof(loader));
    if (boot) {
        if (path_is_dir(opt.loader)) {
            if (loader_read_dir(opt.loader, "", &loader) != 0) return 1;
        } else if (path_is_file(opt.loader)) {
            if (loader_read_jar(opt.loader, &loader) != 0) return 1;
        } else {
            fprintf(stderr, "csgz: loader not found: %s\n", opt.loader);
            return 1;
        }
        if (loader.count == 0) {
            fprintf(stderr,
                    "csgz: no org/springframework/boot/loader classes found in %s\n",
                    opt.loader);
            return 1;
        }
    }
    const char *main_class = opt.main_class;
    if (boot && !main_class) {
        if (loader.has_launcher_boot4)
            main_class = "org.springframework.boot.loader.launch.JarLauncher";
        else if (loader.has_launcher_boot3)
            main_class = "org.springframework.boot.loader.JarLauncher";
        else {
            fprintf(stderr,
                    "csgz: cannot detect JarLauncher in loader; specify --main\n");
            return 1;
        }
    }
    StrList lib_files;
    memset(&lib_files, 0, sizeof(lib_files));
    lib_files.push = strlist_push;
    lib_files.clear = strlist_clear;
    if (boot && collect_lib_files(&opt, &lib_files) != 0) return 1;

    ZipWriter *zw = zw_create(opt.output);
    if (!zw) {
        fprintf(stderr, "csgz: cannot create output: %s\n", opt.output);
        return 1;
    }

    /* Manifest */
    StrList mf;
    memset(&mf, 0, sizeof(mf));
    mf.push = strlist_push;
    mf.clear = strlist_clear;
    char *line = NULL;
    line = xstrdup("Manifest-Version: 1.0\r\n");
    size_t total = strlen(line);
    char *mbuf = (char *)xmalloc(total + 1);
    memcpy(mbuf, line, total + 1);
    free(line);
    if (main_class) {
        char *l = fmt_alloc("Main-Class: %s\r\n", main_class);
        size_t n = strlen(l);
        mbuf = (char *)realloc(mbuf, total + n + 1);
        memcpy(mbuf + total, l, n + 1);
        total += n;
        free(l);
    }
    if (boot) {
        char *l = fmt_alloc("Start-Class: %s\r\n", opt.start_class);
        size_t n = strlen(l);
        mbuf = (char *)realloc(mbuf, total + n + 1);
        memcpy(mbuf + total, l, n + 1);
        total += n;
        free(l);
        if (opt.boot_version) {
            l = fmt_alloc("Spring-Boot-Version: %s\r\n", opt.boot_version);
            n = strlen(l);
            mbuf = (char *)realloc(mbuf, total + n + 1);
            memcpy(mbuf + total, l, n + 1);
            total += n;
            free(l);
        }
        const char *boot_lines =
            "Spring-Boot-Classes: BOOT-INF/classes/\r\n"
            "Spring-Boot-Lib: BOOT-INF/lib/\r\n"
            "Spring-Boot-Classpath-Index: BOOT-INF/classpath.idx\r\n";
        size_t bn = strlen(boot_lines);
        mbuf = (char *)realloc(mbuf, total + bn + 1);
        memcpy(mbuf + total, boot_lines, bn + 1);
        total += bn;
    }
    {
        const char *tail = "\r\n";
        size_t n = strlen(tail);
        mbuf = (char *)realloc(mbuf, total + n + 1);
        memcpy(mbuf + total, tail, n + 1);
        total += n;
    }
    if (zw->add_stored_bytes(zw, "META-INF/MANIFEST.MF", mbuf, total) != 0) {
        free(mbuf);
        zw->destroy(zw);
        return 1;
    }
    free(mbuf);

    if (boot) {
        for (int i = 0; i < loader.count; i++) {
            RawEntry *re = &loader.items[i];
            if (zw->add_raw_entry(zw, re->name, re->method, re->crc, re->csize,
                                  re->usize, re->data, re->csize) != 0) {
                zw->destroy(zw);
                return 1;
            }
        }
        if (!zw_name_exists(zw, "BOOT-INF/") &&
            zw->add_stored_bytes(zw, "BOOT-INF/", "", 0) != 0) {
            zw->destroy(zw);
            return 1;
        }
        if (!zw_name_exists(zw, "BOOT-INF/lib/") &&
            zw->add_stored_bytes(zw, "BOOT-INF/lib/", "", 0) != 0) {
            zw->destroy(zw);
            return 1;
        }
        if (lib_files.count > 0) {
            for (int i = 0; i < lib_files.count; i++) {
                const char *bn = base_name(lib_files.items[i]);
                char *entry = fmt_alloc("BOOT-INF/lib/%s", bn);
                if (zw->add_stored_file(zw, entry, lib_files.items[i]) != 0) {
                    free(entry);
                    zw->destroy(zw);
                    return 1;
                }
                opt.lib_entry_names.push(&opt.lib_entry_names, entry);
                free(entry);
            }
        }
        {
            char *idx = xstrdup("");
            size_t idx_len = 0;
            for (int i = 0; i < opt.lib_entry_names.count; i++) {
                char *l = fmt_alloc("- \"%s\"\n", opt.lib_entry_names.items[i]);
                size_t n = strlen(l);
                idx = (char *)realloc(idx, idx_len + n + 1);
                memcpy(idx + idx_len, l, n + 1);
                idx_len += n;
                free(l);
            }
            if (zw->add_stored_bytes(zw, "BOOT-INF/classpath.idx", idx,
                                     idx_len) != 0) {
                free(idx);
                zw->destroy(zw);
                return 1;
            }
            free(idx);
        }
    }

    const char *entry_prefix = boot ? "BOOT-INF/classes/" : "";
    if (boot && !zw_name_exists(zw, "BOOT-INF/classes/") &&
        zw->add_stored_bytes(zw, "BOOT-INF/classes/", "", 0) != 0) {
        zw->destroy(zw);
        return 1;
    }
    for (int i = 0; i < opt.classes.count; i++) {
        const char *dir = opt.classes.items[i];
        if (!path_is_dir(dir)) {
            fprintf(stderr, "csgz: classes directory not found: %s\n", dir);
            zw->destroy(zw);
            return 1;
        }
        if (pack_add_dir_tree(zw, dir, "", entry_prefix) != 0) {
            zw->destroy(zw);
            return 1;
        }
    }

    if (zw->write_central_dir(zw) != 0 || zw->failed) {
        fprintf(stderr, "csgz: failed to write output: %s\n", opt.output);
        zw->destroy(zw);
        return 1;
    }
    zw->destroy(zw);
    for (int i = 0; i < loader.count; i++) {
        free(loader.items[i].name);
        free(loader.items[i].data);
    }
    free(loader.items);
    opt.classes.clear(&opt.classes);
    opt.libs.clear(&opt.libs);
    opt.lib_entry_names.clear(&opt.lib_entry_names);
    lib_files.clear(&lib_files);
    mf.clear(&mf);
    return 0;
}