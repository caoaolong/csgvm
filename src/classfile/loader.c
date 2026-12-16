#include "loader.h"
#include "csg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#define PATH_SEP '\\'
#else
#define PATH_SEP '/'
#endif

struct ClassLoader {
    char **roots;
    int root_count;
    LoadedClass **classes;
    int class_count;
    int class_cap;
    ClassLoader *parent; /* App → Bootstrap；Bootstrap 为 NULL */
    int is_bootstrap;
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

int cl_is_bootstrap_whitelist(const char *binary_name) {
    if (!binary_name) return 0;
    return strcmp(binary_name, "java/lang/Object") == 0;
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

static int parse_roots(ClassLoader *cl, const char *classpath) {
    const char *cp = (classpath && classpath[0]) ? classpath : ".";
    int cap = 4;
    cl->roots = calloc((size_t)cap, sizeof(char *));
    if (!cl->roots) return -1;
    const char *p = cp;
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
            if (!tmp) return -1;
            cl->roots = tmp;
        }
        char *root = malloc(n + 1);
        if (!root) return -1;
        memcpy(root, start, n);
        root[n] = 0;
        cl->roots[cl->root_count++] = root;
    }
    if (cl->root_count == 0) {
        cl->roots[0] = dup_str(".");
        if (!cl->roots[0]) return -1;
        cl->root_count = 1;
    }
    return 0;
}

/* 最小 java/lang/Object：public class，无字段，public <init>()V { return } */
static uint8_t *build_java_lang_object_bytes(size_t *out_len) {
    /* 手工常量池（1-based）：
       1 Utf8 "java/lang/Object"
       2 Class #1
       3 Utf8 "<init>"
       4 Utf8 "()V"
       5 Utf8 "Code"
       6 Utf8 "Object"   （SourceFile 可省略；此处不写属性以外的）
     */
    static const uint8_t k[] = {
        0xca, 0xfe, 0xba, 0xbe,
        0x00, 0x00, 0x00, 0x34,             /* major 52 */
        0x00, 0x07,                         /* cp_count = 6+1 */
        /* #1 Utf8 java/lang/Object */
        0x01, 0x00, 0x10,
        'j','a','v','a','/','l','a','n','g','/','O','b','j','e','c','t',
        /* #2 Class #1 */
        0x07, 0x00, 0x01,
        /* #3 Utf8 <init> */
        0x01, 0x00, 0x06, '<','i','n','i','t','>',
        /* #4 Utf8 ()V */
        0x01, 0x00, 0x03, '(',')','V',
        /* #5 Utf8 Code */
        0x01, 0x00, 0x04, 'C','o','d','e',
        /* #6 Utf8 Object（备用，未引用也可） */
        0x01, 0x00, 0x06, 'O','b','j','e','c','t',
        0x00, 0x01,                         /* ACC_PUBLIC */
        0x00, 0x02,                         /* this_class = #2 */
        0x00, 0x00,                         /* super_class = 0 */
        0x00, 0x00,                         /* interfaces_count */
        0x00, 0x00,                         /* fields_count */
        0x00, 0x01,                         /* methods_count = 1 */
        /* method <init> */
        0x00, 0x01,                         /* ACC_PUBLIC */
        0x00, 0x03,                         /* name <init> */
        0x00, 0x04,                         /* desc ()V */
        0x00, 0x01,                         /* attributes_count = 1 */
        /* Code attribute */
        0x00, 0x05,                         /* name Code */
        0x00, 0x00, 0x00, 0x0d,             /* attr length 13 */
        0x00, 0x01,                         /* max_stack */
        0x00, 0x01,                         /* max_locals */
        0x00, 0x00, 0x00, 0x01,             /* code_length */
        0xb1,                               /* return */
        0x00, 0x00,                         /* exception_table_length */
        0x00, 0x00,                         /* code attributes_count */
        0x00, 0x00                          /* class attributes_count */
    };
    size_t n = sizeof(k);
    uint8_t *p = malloc(n);
    if (!p) return NULL;
    memcpy(p, k, n);
    if (out_len) *out_len = n;
    return p;
}

static LoadedClass *define_class(ClassLoader *cl, uint8_t *data, size_t len,
                                 const char *path_for_err);

static LoadedClass *loader_new_class(ClassLoader *cl) {
    if (!cl) return NULL;
    if (cl->class_count >= cl->class_cap) {
        int cap = cl->class_cap ? cl->class_cap * 2 : 8;
        LoadedClass **tmp = realloc(cl->classes, (size_t)cap * sizeof(*tmp));
        if (!tmp) return NULL;
        cl->classes = tmp;
        cl->class_cap = cap;
    }
    LoadedClass *lc = calloc(1, sizeof(*lc));
    if (!lc) return NULL;
    cl->classes[cl->class_count++] = lc;
    return lc;
}

/* 把一个 VM 合成的 ClassFile 登记成 LoadedClass（无磁盘字节）。 */
LoadedClass *cl_define_synthetic(ClassLoader *cl, ClassFile *cf, const char *name) {
    if (!cl || !cf || !name) {
        if (cf) cf_free(cf);
        return NULL;
    }
    LoadedClass *hit = cl_find(cl, name);
    if (hit) {
        cf_free(cf);
        return hit;
    }
    LoadedClass *lc = loader_new_class(cl);
    if (!lc) {
        fprintf(stderr, "loader: out of memory\n");
        cf_free(cf);
        return NULL;
    }
    lc->name = dup_str(name);
    if (!lc->name) {
        cl->class_count--;
        free(lc);
        cf_free(cf);
        fprintf(stderr, "loader: out of memory\n");
        return NULL;
    }
    lc->cf = *cf;
    cf->cp = NULL;
    cf->cp_count = 0;
    lc->bytes = NULL;
    return lc;
}

static LoadedClass *ensure_synthetic_object(ClassLoader *boot) {
    if (!boot) return NULL;
    LoadedClass *hit = cl_find(boot, "java/lang/Object");
    if (hit) return hit;
    size_t len = 0;
    uint8_t *data = build_java_lang_object_bytes(&len);
    if (!data) {
        fprintf(stderr, "loader: out of memory defining java/lang/Object\n");
        return NULL;
    }
    return define_class(boot, data, len, "<synthetic java/lang/Object>");
}

static ClassLoader *cl_alloc_empty(void) {
    ClassLoader *cl = calloc(1, sizeof(*cl));
    return cl;
}

static ClassLoader *cl_create_bootstrap(const char *bootstrap_path) {
    ClassLoader *boot = cl_alloc_empty();
    if (!boot) return NULL;
    boot->is_bootstrap = 1;
    boot->parent = NULL;
    const char *path = bootstrap_path;
    char envbuf[1024];
    if (!path || !path[0]) {
        const char *env = getenv("CSG_BOOTSTRAP");
        if (env && env[0]) {
            path = env;
        } else {
            snprintf(envbuf, sizeof(envbuf), "build%crt%cbootstrap", PATH_SEP, PATH_SEP);
            path = envbuf;
        }
    }
    if (parse_roots(boot, path) != 0) {
        cl_free(boot);
        return NULL;
    }
    /* 预定义白名单 Object（磁盘桩可选；无文件时用合成字节码） */
    if (!ensure_synthetic_object(boot)) {
        cl_free(boot);
        return NULL;
    }
    return boot;
}

ClassLoader *cl_create_with_bootstrap(const char *classpath, const char *bootstrap_path) {
    ClassLoader *boot = cl_create_bootstrap(bootstrap_path);
    if (!boot) return NULL;
    ClassLoader *app = cl_alloc_empty();
    if (!app) {
        cl_free(boot);
        return NULL;
    }
    app->is_bootstrap = 0;
    app->parent = boot;
    if (parse_roots(app, classpath) != 0) {
        cl_free(app);
        return NULL;
    }
    return app;
}

ClassLoader *cl_create(const char *classpath) {
    return cl_create_with_bootstrap(classpath, NULL);
}

void cl_free(ClassLoader *cl) {
    if (!cl) return;
    ClassLoader *parent = cl->parent;
    for (int i = 0; i < cl->class_count; i++) {
        LoadedClass *lc = cl->classes[i];
        if (!lc) continue;
        free(lc->name);
        cf_free(&lc->cf);
        free(lc->bytes);
        free(lc->statics);
        free(lc->call_sites); /* 调用点数据都指向常量池，只需释放数组 */
        free(lc);
    }
    free(cl->classes);
    free_roots(cl);
    free(cl);
    /* App 释放时连带释放 Bootstrap */
    if (parent) cl_free(parent);
}

LoadedClass *cl_find(ClassLoader *cl, const char *binary_name) {
    if (!cl || !binary_name) return NULL;
    for (int i = 0; i < cl->class_count; i++) {
        if (cl->classes[i] && cl->classes[i]->name &&
            strcmp(cl->classes[i]->name, binary_name) == 0) {
            return cl->classes[i];
        }
    }
    return NULL;
}

LoadedClass *cl_find_any(ClassLoader *cl, const char *binary_name) {
    for (ClassLoader *c = cl; c; c = c->parent) {
        LoadedClass *hit = cl_find(c, binary_name);
        if (hit) return hit;
    }
    return NULL;
}

int cl_find_class_file(const char *classpath, const char *binary_name,
                       char *path_buf, size_t path_cap) {
    if (!binary_name || !path_buf || path_cap == 0) return -1;
    /* 仅扫给定 classpath 字符串，不建 Bootstrap（探测用） */
    ClassLoader *tmp = cl_alloc_empty();
    if (!tmp) return -1;
    if (parse_roots(tmp, classpath) != 0) {
        cl_free(tmp);
        return -1;
    }
    int found = -1;
    for (int i = 0; i < tmp->root_count; i++) {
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
    /* tmp 无 parent，直接释放自身 */
    for (int i = 0; i < tmp->class_count; i++) {
        LoadedClass *lc = tmp->classes[i];
        if (!lc) continue;
        free(lc->name);
        cf_free(&lc->cf);
        free(lc->bytes);
        free(lc->statics);
        free(lc->call_sites);
        free(lc);
    }
    free(tmp->classes);
    free_roots(tmp);
    free(tmp);
    return found;
}

/* 在 classpath 上查找包目录（import a.b.* 的包存在性检查）。 */
int cl_find_package_dir(const char *classpath, const char *binary_name,
                        char *path_buf, size_t path_cap) {
    if (!binary_name || !path_buf || path_cap == 0) return -1;
    ClassLoader *tmp = cl_alloc_empty();
    if (!tmp) return -1;
    int found = -1;
    if (parse_roots(tmp, classpath) == 0) {
        for (int i = 0; i < tmp->root_count && found != 0; i++) {
            size_t need = strlen(tmp->roots[i]) + 1 + strlen(binary_name) + 1;
            if (need > path_cap) continue;
            snprintf(path_buf, path_cap, "%s%c", tmp->roots[i], PATH_SEP);
            size_t at = strlen(path_buf);
            for (const char *q = binary_name; *q; q++) {
                path_buf[at++] = (*q == '/') ? PATH_SEP : *q;
            }
            path_buf[at] = 0;
            struct stat st;
            if (stat(path_buf, &st) == 0 && S_ISDIR(st.st_mode)) found = 0;
        }
    }
    cl_free(tmp);
    return found;
}

/* 对读入的类进行定义解析和缓存登记 */
static LoadedClass *define_class(ClassLoader *cl, uint8_t *data, size_t len,
                                 const char *path_for_err) {
    LoadedClass *lc = loader_new_class(cl);
    if (!lc) {
        free(data);
        fprintf(stderr, "loader: out of memory\n");
        return NULL;
    }
    lc->bytes = data;
    if (cf_read(data, len, &lc->cf) != 0) {
        fprintf(stderr, "loader: invalid class file: %s\n",
                path_for_err ? path_for_err : "<unknown>");
        cl->class_count--;
        free(data);
        free(lc);
        return NULL;
    }
    const char *real = cf_class_name(&lc->cf);
    if (!real || !real[0]) {
        fprintf(stderr, "loader: missing this_class in %s\n",
                path_for_err ? path_for_err : "<unknown>");
        cf_free(&lc->cf);
        cl->class_count--;
        free(data);
        free(lc);
        return NULL;
    }
    /* App 不得定义引导类（即使用户 cl_load_file 指过去） */
    if (!cl->is_bootstrap && cl_is_bootstrap_name(real)) {
        fprintf(stderr, "loader: bootstrap class '%s' must be defined by Bootstrap\n",
                real);
        cf_free(&lc->cf);
        cl->class_count--;
        free(data);
        free(lc);
        return NULL;
    }
    /* 已按真实类名缓存则复用而丢弃本次读入 */
    LoadedClass *hit = cl_find(cl, real);
    if (hit) {
        cf_free(&lc->cf);
        cl->class_count--;
        free(data);
        free(lc);
        return hit;
    }
    lc->name = dup_str(real);
    if (!lc->name) {
        cf_free(&lc->cf);
        cl->class_count--;
        free(data);
        free(lc);
        fprintf(stderr, "loader: out of memory\n");
        return NULL;
    }
    return lc;
}

static LoadedClass *load_from_own_roots(ClassLoader *cl, const char *binary_name,
                                        int report_missing) {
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
    if (report_missing) {
        fprintf(stderr, "loader: class not found: %s\n", binary_name);
    }
    return NULL;
}

static LoadedClass *cl_load_bootstrap(ClassLoader *boot, const char *binary_name) {
    if (!boot || !binary_name) return NULL;
    LoadedClass *hit = cl_find(boot, binary_name);
    if (hit) return hit;

    /* 引导类以磁盘为准：rt/java/lang 由 csgc 编译到 build/rt/bootstrap/java/lang。
       java/lang/Object 没有源文件，由 VM 合成。 */
    hit = load_from_own_roots(boot, binary_name, 0);
    if (hit) return hit;
    if (strcmp(binary_name, "java/lang/Object") == 0)
        return ensure_synthetic_object(boot);
    fprintf(stderr, "loader: bootstrap class not found: %s\n", binary_name);
    return NULL;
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

/* 入口是纯类名时：双亲委派 */
LoadedClass *cl_load(ClassLoader *cl, const char *binary_name) {
    if (!cl || !binary_name || !binary_name[0]) return NULL;

    /* 引导类名 → 只走 Bootstrap */
    if (cl_is_bootstrap_name(binary_name)) {
        ClassLoader *boot = cl;
        while (boot->parent) boot = boot->parent;
        if (!boot->is_bootstrap) {
            fprintf(stderr, "loader: internal error: no Bootstrap loader\n");
            return NULL;
        }
        return cl_load_bootstrap(boot, binary_name);
    }

    if (cl->is_bootstrap) {
        /* 作为 parent 被询问非 java 名：静默未命中 */
        return load_from_own_roots(cl, binary_name, 0);
    }

    LoadedClass *hit = cl_find(cl, binary_name);
    if (hit) return hit;

    /* 先问 parent（Bootstrap 对用户类会静默失败） */
    if (cl->parent) {
        LoadedClass *from_parent = cl_load(cl->parent, binary_name);
        if (from_parent) return from_parent;
    }

    return load_from_own_roots(cl, binary_name, 1);
}
