#include "loader.h"
#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define PATH_SEP '\\'
#else
#define PATH_SEP '/'
#endif

struct ClassLoader {
    char **roots;
    int root_count;
    LoadedClass *classes;
    int class_count;
    int class_cap;
};

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

int cl_is_bootstrap_name(const char *binary_name) {
    if (!binary_name) return 0;
    return strncmp(binary_name, "java/", 5) == 0;
}

/* 判断 p 处是否为 classpath 条目分隔符。
 * ';' 恒为分隔符；':' 通常也是，但 "D:" 这类盘符后的冒号不是。
 * 不能只靠 _WIN32 分支：Cygwin gcc 不定义 _WIN32，会把 "D:/csgvm" 拆成 "D" 与
 * "/csgvm"；按盘符识别则与平台无关，同时保留 POSIX 用 ':' 分隔多目录的能力。 */
static int is_cp_sep(const char *entry, const char *p) {
    if (*p == ';') return 1;
    if (*p != ':') return 0;
    if (p == entry + 1 &&
        ((entry[0] >= 'A' && entry[0] <= 'Z') ||
         (entry[0] >= 'a' && entry[0] <= 'z')))
        return 0;
    return 1;
}

/* 静默读文件（探测 classpath 时不 perror） */
static uint8_t *read_file_quiet(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *p = malloc((size_t)n + 1);
    if (!p) { fclose(f); return NULL; }
    if (fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        fclose(f);
        return NULL;
    }
    p[n] = 0;
    fclose(f);
    if (out_len) *out_len = (size_t)n;
    return p;
}

static void free_roots(ClassLoader *cl) {
    if (!cl || !cl->roots) return;
    for (int i = 0; i < cl->root_count; i++) free(cl->roots[i]);
    free(cl->roots);
    cl->roots = NULL;
    cl->root_count = 0;
}

ClassLoader *cl_create(const char *classpath) {
    ClassLoader *cl = calloc(1, sizeof(*cl));
    if (!cl) return NULL;
    const char *cp = (classpath && classpath[0]) ? classpath : ".";
    int cap = 4;
    cl->roots = calloc((size_t)cap, sizeof(char *));
    if (!cl->roots) {
        free(cl);
        return NULL;
    }
    const char *p = cp;
    /* 按输入约定拆分 classpath，得到加载类的根目录列表 */
    while (*p) {
        while (*p == ';' || *p == ':') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_cp_sep(start, p)) p++;
        size_t n = (size_t)(p - start);
        while (n > 0 && (start[n - 1] == '/' || start[n - 1] == '\\')) n--;
        if (n == 0) continue;
        if (cl->root_count >= cap) {
            cap *= 2;
            char **tmp = realloc(cl->roots, (size_t)cap * sizeof(char *));
            if (!tmp) {
                cl_free(cl);
                return NULL;
            }
            cl->roots = tmp;
        }
        char *root = malloc(n + 1);
        if (!root) {
            cl_free(cl);
            return NULL;
        }
        memcpy(root, start, n);
        root[n] = 0;
        cl->roots[cl->root_count++] = root;
    }
    if (cl->root_count == 0) {
        cl->roots[0] = dup_str(".");
        if (!cl->roots[0]) {
            cl_free(cl);
            return NULL;
        }
        cl->root_count = 1;
    }
    return cl;
}

void cl_free(ClassLoader *cl) {
    if (!cl) return;
    for (int i = 0; i < cl->class_count; i++) {
        free(cl->classes[i].name);
        cf_free(&cl->classes[i].cf);
        free(cl->classes[i].bytes);
        free(cl->classes[i].statics);
        free(cl->classes[i].call_sites); /* 调用点数据都指向常量池，只需释放数组 */
    }
    free(cl->classes);
    free_roots(cl);
    free(cl);
}

LoadedClass *cl_find(ClassLoader *cl, const char *binary_name) {
    if (!cl || !binary_name) return NULL;
    for (int i = 0; i < cl->class_count; i++) {
        if (strcmp(cl->classes[i].name, binary_name) == 0) return &cl->classes[i];
    }
    return NULL;
}

int cl_find_class_file(const char *classpath, const char *binary_name,
                       char *path_buf, size_t path_cap) {
    if (!binary_name || !path_buf || path_cap == 0) return -1;
    ClassLoader *tmp = cl_create(classpath);
    if (!tmp) return -1;
    int found = -1;
    for (int i = 0; i < tmp->root_count; i++) {
        /* root + sep + name with / -> PATH_SEP + .class */
        size_t need = strlen(tmp->roots[i]) + 1 + strlen(binary_name) + 6 + 1;
        if (need > path_cap) continue;
        snprintf(path_buf, path_cap, "%s%c", tmp->roots[i], PATH_SEP);
        size_t at = strlen(path_buf);
        for (const char *q = binary_name; *q; q++) {
            path_buf[at++] = (*q == '/') ? PATH_SEP : *q;
        }
        memcpy(path_buf + at, ".class", 7);
        size_t len = 0;
        uint8_t *data = read_file_quiet(path_buf, &len);
        if (data) {
            free(data);
            found = 0;
            break;
        }
    }
    cl_free(tmp);
    return found;
}

/* 对读入的类进行定义解析和缓存登记 */
static LoadedClass *define_class(ClassLoader *cl, uint8_t *data, size_t len,
                                 const char *path_for_err) {
    if (cl->class_count >= cl->class_cap) {
        int cap = cl->class_cap ? cl->class_cap * 2 : 8;
        LoadedClass *tmp = realloc(cl->classes, (size_t)cap * sizeof(*tmp));
        if (!tmp) {
            free(data);
            fprintf(stderr, "loader: out of memory\n");
            return NULL;
        }
        cl->classes = tmp;
        cl->class_cap = cap;
    }
    LoadedClass *lc = &cl->classes[cl->class_count];
    memset(lc, 0, sizeof(*lc));
    lc->bytes = data;
    if (cf_read(data, len, &lc->cf) != 0) {
        fprintf(stderr, "loader: invalid class file: %s\n",
                path_for_err ? path_for_err : "<unknown>");
        free(data);
        return NULL;
    }
    const char *real = cf_class_name(&lc->cf);
    if (!real || !real[0]) {
        fprintf(stderr, "loader: missing this_class in %s\n",
                path_for_err ? path_for_err : "<unknown>");
        cf_free(&lc->cf);
        free(data);
        return NULL;
    }
    /* 已按真实类名缓存则复用而丢弃本次读入 */
    LoadedClass *hit = cl_find(cl, real);
    if (hit) {
        cf_free(&lc->cf);
        free(data);
        return hit;
    }
    lc->name = dup_str(real);
    if (!lc->name) {
        cf_free(&lc->cf);
        free(data);
        fprintf(stderr, "loader: out of memory\n");
        return NULL;
    }
    cl->class_count++;
    return lc;
}

/* 入口是路径时直接打开该文件读入 */
LoadedClass *cl_load_file(ClassLoader *cl, const char *path) {
    if (!cl || !path || !path[0]) return NULL;
    size_t len = 0;
    uint8_t *data = read_file_quiet(path, &len);
    if (!data) {
        fprintf(stderr, "loader: cannot read class file: %s\n", path);
        return NULL;
    }
    return define_class(cl, data, len, path);
}

/* 入口是纯类名时扫描classpath再读入 */
LoadedClass *cl_load(ClassLoader *cl, const char *binary_name) {
    if (!cl || !binary_name || !binary_name[0]) return NULL;
    if (cl_is_bootstrap_name(binary_name)) {
        fprintf(stderr, "loader: bootstrap class '%s' is not loaded from disk\n",
                binary_name);
        return NULL;
    }
    LoadedClass *hit = cl_find(cl, binary_name);
    if (hit) return hit;

    char path[1024];
    for (int i = 0; i < cl->root_count; i++) {
        size_t need = strlen(cl->roots[i]) + 1 + strlen(binary_name) + 6 + 1;
        if (need > sizeof(path)) continue;
        snprintf(path, sizeof(path), "%s%c", cl->roots[i], PATH_SEP);
        size_t at = strlen(path);
        for (const char *q = binary_name; *q; q++) {
            path[at++] = (*q == '/') ? PATH_SEP : *q;
        }
        memcpy(path + at, ".class", 7);
        size_t len = 0;
        uint8_t *data = read_file_quiet(path, &len);
        if (!data) continue;
        return define_class(cl, data, len, path);
    }

    fprintf(stderr, "loader: class not found: %s\n", binary_name);
    return NULL;
}
