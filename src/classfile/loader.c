#include "loader.h"
#include "classpath.h"
#include "csg.h"
#include "prof.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

#if defined(_WIN32) || defined(__CYGWIN__)
#include <windows.h>
#endif
#if defined(_WIN32) && !defined(__CYGWIN__)
#include <direct.h>
#else
#include <unistd.h>
#include <dirent.h>
#endif

#ifdef _WIN32
#define PATH_SEP '\\'
#else
#define PATH_SEP '/'
#endif

struct ClassLoader
{
    char **roots;
    int root_count;
    char *classpath; /* 原始类路径串，用于目录扫描未命中时回退读取 jar/zip/jmod */
    LoadedClass **classes;
    int class_count;
    int class_cap;
    ClassLoader *parent; /* App → Bootstrap；Bootstrap 为 NULL */
    int is_bootstrap;
    /* 类名 → LoadedClass 开放寻址哈希，替代 cl_find 的 O(n) 线性扫描。
       key 直接指向 LoadedClass.name，生命周期与 classes 一致。 */
    struct ClNameEntry *name_hash;
    int name_hash_cap;
    /* 负向查找缓存（已确认不存在的类名），避免 @ConditionalOnClass 等重复触发跨库探测。 */
    char **miss_hash;
    int miss_count;
    int miss_cap;
};

#define CL_MISS_TOMB ((char *)(uintptr_t)1)

typedef struct ClNameEntry
{
    const char *key;
    LoadedClass *lc;
} ClNameEntry;

static unsigned cl_name_hash(const char *s)
{
    unsigned h = 2166136261u;
    while (*s)
    {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

static void cl_hash_rebuild(ClassLoader *cl, int new_cap)
{
    ClNameEntry *nh = calloc((size_t)new_cap, sizeof(ClNameEntry));
    if (!nh)
        return; /* 分配失败则保留旧表，cl_find 回退线性扫描 */
    for (int i = 0; i < cl->class_count; i++)
    {
        LoadedClass *lc = cl->classes[i];
        if (!lc || !lc->name)
            continue;
        unsigned pos = cl_name_hash(lc->name) & (unsigned)(new_cap - 1);
        while (nh[pos].key)
            pos = (pos + 1) & (unsigned)(new_cap - 1);
        nh[pos].key = lc->name;
        nh[pos].lc = lc;
    }
    free(cl->name_hash);
    cl->name_hash = nh;
    cl->name_hash_cap = new_cap;
}

static void cl_hash_insert(ClassLoader *cl, LoadedClass *lc)
{
    if (!cl || !lc || !lc->name)
        return;
    if (cl->name_hash_cap == 0 ||
        (long)(cl->class_count + 1) * 10 >= (long)cl->name_hash_cap * 7)
    {
        int nc = cl->name_hash_cap ? cl->name_hash_cap * 2 : 64;
        if (nc < 64)
            nc = 64;
        cl_hash_rebuild(cl, nc);
    }
    if (!cl->name_hash)
        return;
    unsigned mask = (unsigned)(cl->name_hash_cap - 1);
    unsigned pos = cl_name_hash(lc->name) & mask;
    while (cl->name_hash[pos].key)
    {
        if (cl->name_hash[pos].lc == lc ||
            strcmp(cl->name_hash[pos].key, lc->name) == 0)
        {
            cl->name_hash[pos].lc = lc;
            return;
        }
        pos = (pos + 1) & mask;
    }
    cl->name_hash[pos].key = lc->name;
    cl->name_hash[pos].lc = lc;
}

/* 哈希查找；表缺失/未命中时由调用方回退线性扫描（并惰性补建）。 */
uint16_t csg_well_known_id(const char *name)
{
    if (!name || !name[0])
        return WK_NONE;
    /* 预存长度，先比长度与第 6 个字符再内联逐字节比较，避免每次 strlen(tab[i]) /
       memcmp 进入 Cygwin libc。 */
#define CSG_WK_ENTRY(lit, idv)                     \
    {                                              \
        lit, idv, (unsigned char)(sizeof(lit) - 1) \
    }
    static const struct
    {
        const char *name;
        uint16_t id;
        unsigned char len;
    } tab[] = {
        CSG_WK_ENTRY("java/lang/Object", WK_JAVA_LANG_OBJECT),
        CSG_WK_ENTRY("java/lang/Class", WK_JAVA_LANG_CLASS),
        CSG_WK_ENTRY("java/lang/String", WK_JAVA_LANG_STRING),
        CSG_WK_ENTRY("java/lang/Comparable", WK_JAVA_LANG_COMPARABLE),
        CSG_WK_ENTRY("java/lang/Iterable", WK_JAVA_LANG_ITERABLE),
        CSG_WK_ENTRY("java/lang/Cloneable", WK_JAVA_LANG_CLONEABLE),
        CSG_WK_ENTRY("java/lang/AutoCloseable", WK_JAVA_LANG_AUTOCLOSEABLE),
        CSG_WK_ENTRY("java/io/Serializable", WK_JAVA_IO_SERIALIZABLE),
        CSG_WK_ENTRY("java/io/Closeable", WK_JAVA_IO_CLOSEABLE),
        CSG_WK_ENTRY("java/util/Map", WK_JAVA_UTIL_MAP),
        CSG_WK_ENTRY("java/util/Set", WK_JAVA_UTIL_SET),
        CSG_WK_ENTRY("java/util/Collection", WK_JAVA_UTIL_COLLECTION),
        CSG_WK_ENTRY("java/util/Iterator", WK_JAVA_UTIL_ITERATOR),
        CSG_WK_ENTRY("java/util/Enumeration", WK_JAVA_UTIL_ENUMERATION),
        CSG_WK_ENTRY("java/util/Properties", WK_JAVA_UTIL_PROPERTIES),
        CSG_WK_ENTRY("java/util/Hashtable", WK_JAVA_UTIL_HASHTABLE),
        CSG_WK_ENTRY("java/util/Dictionary", WK_JAVA_UTIL_DICTIONARY),
        CSG_WK_ENTRY("java/util/ServiceLoader", WK_JAVA_UTIL_SERVICELOADER),
        CSG_WK_ENTRY("java/lang/annotation/Annotation", WK_JAVA_LANG_ANNOTATION_ANNOTATION),
        CSG_WK_ENTRY("java/lang/reflect/Type", WK_JAVA_LANG_REFLECT_TYPE),
        CSG_WK_ENTRY("java/lang/reflect/ParameterizedType", WK_JAVA_LANG_REFLECT_PARAMETERIZEDTYPE),
        CSG_WK_ENTRY("java/lang/reflect/GenericArrayType", WK_JAVA_LANG_REFLECT_GENERICARRAYTYPE),
        CSG_WK_ENTRY("java/lang/reflect/WildcardType", WK_JAVA_LANG_REFLECT_WILDCARDTYPE),
        CSG_WK_ENTRY("java/lang/reflect/TypeVariable", WK_JAVA_LANG_REFLECT_TYPEVARIABLE),
        CSG_WK_ENTRY("java/lang/reflect/AnnotatedElement", WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT),
        CSG_WK_ENTRY("java/lang/reflect/AnnotatedType", WK_JAVA_LANG_REFLECT_ANNOTATEDTYPE),
        CSG_WK_ENTRY("java/lang/reflect/GenericDeclaration", WK_JAVA_LANG_REFLECT_GENERICDECLARATION),
        CSG_WK_ENTRY("java/lang/reflect/Member", WK_JAVA_LANG_REFLECT_MEMBER),
        CSG_WK_ENTRY("java/lang/reflect/Method", WK_JAVA_LANG_REFLECT_METHOD),
        CSG_WK_ENTRY("java/lang/reflect/Executable", WK_JAVA_LANG_REFLECT_EXECUTABLE),
        CSG_WK_ENTRY("java/lang/reflect/AccessibleObject", WK_JAVA_LANG_REFLECT_ACCESSIBLEOBJECT),
        CSG_WK_ENTRY("java/lang/reflect/Constructor", WK_JAVA_LANG_REFLECT_CONSTRUCTOR),
        CSG_WK_ENTRY("java/lang/reflect/Field", WK_JAVA_LANG_REFLECT_FIELD),
        CSG_WK_ENTRY("java/lang/reflect/Parameter", WK_JAVA_LANG_REFLECT_PARAMETER),
        CSG_WK_ENTRY("java/lang/invoke/MethodType", WK_JAVA_LANG_INVOKE_METHODTYPE),
        CSG_WK_ENTRY("java/lang/invoke/MethodHandle", WK_JAVA_LANG_INVOKE_METHODHANDLE),
        CSG_WK_ENTRY("java/lang/invoke/MethodHandles$Lookup", WK_JAVA_LANG_INVOKE_METHODHANDLES_LOOKUP),
        CSG_WK_ENTRY("java/lang/invoke/VarHandle", WK_JAVA_LANG_INVOKE_VARHANDLE),
        CSG_WK_ENTRY("java/nio/file/Path", WK_JAVA_NIO_FILE_PATH),
        CSG_WK_ENTRY("java/nio/file/Watchable", WK_JAVA_NIO_FILE_WATCHABLE),
        CSG_WK_ENTRY("java/nio/file/DirectoryStream", WK_JAVA_NIO_FILE_DIRECTORYSTREAM),
        CSG_WK_ENTRY("sun/nio/fs/WindowsPath", WK_SUN_NIO_FS_WINDOWSPATH),
    };
#undef CSG_WK_ENTRY
    switch (name[0])
    {
    case 'j':
        break;
    case 's':
        if (csg_streq(name, "sun/nio/fs/WindowsPath"))
            return WK_SUN_NIO_FS_WINDOWSPATH;
        return WK_NONE;
    default:
        return WK_NONE;
    }
    size_t n = 0;
    while (name[n])
        n++;
    if (n < 6)
        return WK_NONE;
    char c5 = name[5];
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
    {
        if (tab[i].len != n || tab[i].name[5] != c5)
            continue;
        if (csg_streq(tab[i].name, name))
            return tab[i].id;
    }
    return WK_NONE;
}

static LoadedClass *cl_hash_get(const ClassLoader *cl, const char *name)
{
    if (!cl->name_hash || cl->name_hash_cap == 0)
        return NULL;
    unsigned mask = (unsigned)(cl->name_hash_cap - 1);
    unsigned pos = cl_name_hash(name) & mask;
    for (int probe = 0; probe < cl->name_hash_cap; probe++)
    {
        const ClNameEntry *e = &cl->name_hash[pos];
        if (!e->key)
            return NULL;
        if (e->key == name || csg_streq(e->key, name))
            return e->lc;
        pos = (pos + 1) & mask;
    }
    return NULL;
}

static char *dup_str(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static int cl_miss_has(const ClassLoader *cl, const char *name)
{
    if (!cl || !cl->miss_hash || cl->miss_cap <= 0 || !name)
        return 0;
    unsigned mask = (unsigned)(cl->miss_cap - 1);
    unsigned pos = cl_name_hash(name) & mask;
    for (int probe = 0; probe < cl->miss_cap; probe++)
    {
        char *k = cl->miss_hash[pos];
        if (!k)
            return 0;
        if (k != CL_MISS_TOMB && strcmp(k, name) == 0)
            return 1;
        pos = (pos + 1u) & mask;
    }
    return 0;
}

static void cl_miss_remove(ClassLoader *cl, const char *name)
{
    if (!cl || !cl->miss_hash || cl->miss_cap <= 0 || !name)
        return;
    unsigned mask = (unsigned)(cl->miss_cap - 1);
    unsigned pos = cl_name_hash(name) & mask;
    for (int probe = 0; probe < cl->miss_cap; probe++)
    {
        char *k = cl->miss_hash[pos];
        if (!k)
            return;
        if (k != CL_MISS_TOMB && strcmp(k, name) == 0)
        {
            free(k);
            cl->miss_hash[pos] = CL_MISS_TOMB;
            return;
        }
        pos = (pos + 1u) & mask;
    }
}

static void cl_miss_add(ClassLoader *cl, const char *name)
{
    if (!cl || !name || !name[0])
        return;
    if (cl_miss_has(cl, name))
        return;
    if (cl->miss_cap == 0 || (long)(cl->miss_count + 1) * 10 >= (long)cl->miss_cap * 6)
    {
        int ncap = cl->miss_cap ? cl->miss_cap * 2 : 256;
        char **nt = calloc((size_t)ncap, sizeof(char *));
        if (!nt)
            return;
        int ncnt = 0;
        unsigned nmask = (unsigned)(ncap - 1);
        for (int i = 0; i < cl->miss_cap; i++)
        {
            char *k = cl->miss_hash[i];
            if (!k || k == CL_MISS_TOMB)
                continue;
            unsigned p = cl_name_hash(k) & nmask;
            while (nt[p])
                p = (p + 1u) & nmask;
            nt[p] = k;
            ncnt++;
        }
        free(cl->miss_hash);
        cl->miss_hash = nt;
        cl->miss_cap = ncap;
        cl->miss_count = ncnt;
    }
    char *cp = dup_str(name);
    if (!cp)
        return;
    unsigned mask = (unsigned)(cl->miss_cap - 1);
    unsigned pos = cl_name_hash(name) & mask;
    int tomb = -1;
    while (cl->miss_hash[pos])
    {
        if (cl->miss_hash[pos] == CL_MISS_TOMB)
        {
            if (tomb < 0)
                tomb = (int)pos;
        }
        else if (strcmp(cl->miss_hash[pos], name) == 0)
        {
            free(cp);
            return;
        }
        pos = (pos + 1u) & mask;
    }
    if (tomb >= 0)
    {
        cl->miss_hash[tomb] = cp;
    }
    else
    {
        cl->miss_hash[pos] = cp;
        cl->miss_count++;
    }
}

int cl_is_bootstrap_name(const char *binary_name)
{
    if (!binary_name)
        return 0;
    unsigned char c0 = (unsigned char)binary_name[0];
    if (c0 == 'j')
    {
        if (binary_name[1] == 'a' && binary_name[2] == 'v' && binary_name[3] == 'a')
        {
            if (binary_name[4] == '/')
                return 1;
            if (binary_name[4] == 'x' && binary_name[5] == '/')
                return 1;
            return 0;
        }
        if (binary_name[1] == 'd' && binary_name[2] == 'k' && binary_name[3] == '/')
            return 1;
        return 0;
    }
    if (c0 == 'c')
    {
        return binary_name[1] == 'o' && binary_name[2] == 'm' && binary_name[3] == '/' &&
               binary_name[4] == 's' && binary_name[5] == 'u' && binary_name[6] == 'n' &&
               binary_name[7] == '/';
    }
    if (c0 == 'o')
    {
        if (binary_name[1] != 'r' || binary_name[2] != 'g' || binary_name[3] != '/')
            return 0;
        unsigned char c4 = (unsigned char)binary_name[4];
        if (c4 == 'w')
            return strncmp(binary_name + 5, "3c/dom/", 7) == 0;
        if (c4 == 'x')
            return strncmp(binary_name + 5, "ml/sax/", 7) == 0;
        if (c4 == 'i')
            return strncmp(binary_name + 5, "etf/jgss/", 9) == 0;
        return 0;
    }
    if (c0 == 's')
    {
        return binary_name[1] == 'u' && binary_name[2] == 'n' && binary_name[3] == '/';
    }
    return 0;
}

int cl_is_bootstrap_whitelist(const char *binary_name)
{
    if (!binary_name)
        return 0;
    return strcmp(binary_name, "java/lang/Object") == 0;
}

/* 判断 p 处是否为 classpath 条目分隔符。
 * ';' 恒为分隔符；':' 通常也是，但 "D:" 这类盘符后的冒号不是。
 * 不能只靠 _WIN32 分支：Cygwin gcc 不定义 _WIN32，会把 "D:/csgvm" 拆成 "D" 与
 * "/csgvm"；按盘符识别则与平台无关，同时保留 POSIX 用 ':' 分隔多目录的能力。 */
static int is_cp_sep(const char *entry, const char *p)
{
    if (*p == ';')
        return 1;
    if (*p != ':')
        return 0;
    if (p == entry + 1 &&
        ((entry[0] >= 'A' && entry[0] <= 'Z') ||
         (entry[0] >= 'a' && entry[0] <= 'z')))
        return 0;
    return 1;
}

/* 静默读文件（探测 classpath 时不 perror） */
static uint8_t *read_file_quiet(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if (n < 0)
    {
        fclose(f);
        return NULL;
    }
    rewind(f);
    uint8_t *p = malloc((size_t)n + 1);
    if (!p)
    {
        fclose(f);
        return NULL;
    }
    if (fread(p, 1, (size_t)n, f) != (size_t)n)
    {
        free(p);
        fclose(f);
        return NULL;
    }
    p[n] = 0;
    fclose(f);
    if (out_len)
        *out_len = (size_t)n;
    return p;
}

static void free_roots(ClassLoader *cl)
{
    if (!cl || !cl->roots)
        return;
    for (int i = 0; i < cl->root_count; i++)
        free(cl->roots[i]);
    free(cl->roots);
    cl->roots = NULL;
    cl->root_count = 0;
}

static int parse_roots(ClassLoader *cl, const char *classpath)
{
    const char *cp = (classpath && classpath[0]) ? classpath : ".";
    int cap = 4;
    cl->roots = calloc((size_t)cap, sizeof(char *));
    if (!cl->roots)
        return -1;
    const char *p = cp;
    while (*p)
    {
        while (*p == ';' || *p == ':')
            p++;
        if (!*p)
            break;
        const char *start = p;
        while (*p && !is_cp_sep(start, p))
            p++;
        size_t n = (size_t)(p - start);
        while (n > 0 && (start[n - 1] == '/' || start[n - 1] == '\\'))
            n--;
        if (n == 0)
            continue;
        if (cl->root_count >= cap)
        {
            cap *= 2;
            char **tmp = realloc(cl->roots, (size_t)cap * sizeof(char *));
            if (!tmp)
                return -1;
            cl->roots = tmp;
        }
        char *root = malloc(n + 1);
        if (!root)
            return -1;
        memcpy(root, start, n);
        root[n] = 0;
        cl->roots[cl->root_count++] = root;
    }
    if (cl->root_count == 0)
    {
        cl->roots[0] = dup_str(".");
        if (!cl->roots[0])
            return -1;
        cl->root_count = 1;
    }
    return 0;
}

/* 最小 java/lang/Object：public class，无字段，public <init>()V { return } */
static uint8_t *build_java_lang_object_bytes(size_t *out_len)
{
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
        0x00, 0x00, 0x00, 0x34, /* major 52 */
        0x00, 0x07,             /* cp_count = 6+1 */
        /* #1 Utf8 java/lang/Object */
        0x01, 0x00, 0x10,
        'j', 'a', 'v', 'a', '/', 'l', 'a', 'n', 'g', '/', 'O', 'b', 'j', 'e', 'c', 't',
        /* #2 Class #1 */
        0x07, 0x00, 0x01,
        /* #3 Utf8 <init> */
        0x01, 0x00, 0x06, '<', 'i', 'n', 'i', 't', '>',
        /* #4 Utf8 ()V */
        0x01, 0x00, 0x03, '(', ')', 'V',
        /* #5 Utf8 Code */
        0x01, 0x00, 0x04, 'C', 'o', 'd', 'e',
        /* #6 Utf8 Object（备用，未引用也可） */
        0x01, 0x00, 0x06, 'O', 'b', 'j', 'e', 'c', 't',
        0x00, 0x01, /* ACC_PUBLIC */
        0x00, 0x02, /* this_class = #2 */
        0x00, 0x00, /* super_class = 0 */
        0x00, 0x00, /* interfaces_count */
        0x00, 0x00, /* fields_count */
        0x00, 0x01, /* methods_count = 1 */
        /* method <init> */
        0x00, 0x01, /* ACC_PUBLIC */
        0x00, 0x03, /* name <init> */
        0x00, 0x04, /* desc ()V */
        0x00, 0x01, /* attributes_count = 1 */
        /* Code attribute */
        0x00, 0x05,             /* name Code */
        0x00, 0x00, 0x00, 0x0d, /* attr length 13 */
        0x00, 0x01,             /* max_stack */
        0x00, 0x01,             /* max_locals */
        0x00, 0x00, 0x00, 0x01, /* code_length */
        0xb1,                   /* return */
        0x00, 0x00,             /* exception_table_length */
        0x00, 0x00,             /* code attributes_count */
        0x00, 0x00              /* class attributes_count */
    };
    size_t n = sizeof(k);
    uint8_t *p = malloc(n);
    if (!p)
        return NULL;
    memcpy(p, k, n);
    if (out_len)
        *out_len = n;
    return p;
}

static LoadedClass *define_class(ClassLoader *cl, uint8_t *data, size_t len,
                                 const char *path_for_err);

static LoadedClass *loader_new_class(ClassLoader *cl)
{
    if (!cl)
        return NULL;
    if (cl->class_count >= cl->class_cap)
    {
        int cap = cl->class_cap ? cl->class_cap * 2 : 8;
        LoadedClass **tmp = realloc(cl->classes, (size_t)cap * sizeof(*tmp));
        if (!tmp)
            return NULL;
        cl->classes = tmp;
        cl->class_cap = cap;
    }
    LoadedClass *lc = calloc(1, sizeof(*lc));
    if (!lc)
        return NULL;
    lc->classloader_handle = -1;
    cl->classes[cl->class_count++] = lc;
    return lc;
}

/* 把一个 VM 合成的 ClassFile 登记成 LoadedClass（无磁盘字节）。 */
LoadedClass *cl_define_synthetic(ClassLoader *cl, ClassFile *cf, const char *name)
{
    if (!cl || !cf || !name)
    {
        if (cf)
            cf_free(cf);
        return NULL;
    }
    LoadedClass *hit = cl_find(cl, name);
    if (hit)
    {
        cf_free(cf);
        return hit;
    }
    LoadedClass *lc = loader_new_class(cl);
    if (!lc)
    {
        fprintf(stderr, "loader: out of memory\n");
        cf_free(cf);
        return NULL;
    }
    lc->name = dup_str(name);
    if (!lc->name)
    {
        cl->class_count--;
        free(lc);
        cf_free(cf);
        fprintf(stderr, "loader: out of memory\n");
        return NULL;
    }
    lc->is_string_class = (strcmp(lc->name, "java/lang/String") == 0);
    lc->is_inet_class = (strncmp(lc->name, "java/net/Inet", 13) == 0);
    lc->is_object_class = (lc->name[0] == 'j' && strcmp(lc->name, "java/lang/Object") == 0);
    lc->wk = csg_well_known_id(lc->name);
    lc->cf = *cf;
    cf->cp = NULL;
    cf->cp_count = 0;
    cf->meth_idx = NULL;
    cf->field_idx = NULL;
    lc->bytes = NULL;
    lc->bytes_len = 0;
    cl_miss_remove(cl, lc->name);
    cl_hash_insert(cl, lc);
    return lc;
}

static LoadedClass *ensure_synthetic_object(ClassLoader *boot)
{
    if (!boot)
        return NULL;
    LoadedClass *hit = cl_find(boot, "java/lang/Object");
    if (hit)
        return hit;
    size_t len = 0;
    uint8_t *data = build_java_lang_object_bytes(&len);
    if (!data)
    {
        fprintf(stderr, "loader: out of memory defining java/lang/Object\n");
        return NULL;
    }
    return define_class(boot, data, len, "<synthetic java/lang/Object>");
}

static LoadedClass *load_from_own_roots(ClassLoader *cl, const char *binary_name, int report_missing);
static LoadedClass *cl_load_bootstrap(ClassLoader *boot, const char *binary_name);

static ClassLoader *cl_alloc_empty(void)
{
    ClassLoader *cl = calloc(1, sizeof(*cl));
    return cl;
}

/* ===== J3: JDK17 平台类库自动发现 =====
   发现顺序：显式参数 > CSG_BOOTSTRAP > CSG_RUNTIME(rt/jdk17) > CSG_JDK17
             > JAVA_HOME > 项目默认 build/deps/jdk17-full > 教学 rt。
   JDK17 模式可来自已展开模块目录、jmods 目录，或从 JDK 的 lib/modules 用 jimage 自动解包。 */
static char *g_boot_path = NULL;
static char *g_boot_source = NULL;
static char *g_boot_mode = NULL;
static char *g_boot_auto_path = NULL;

static int boot_path_is_dir(const char *p)
{
    if (!p || !p[0])
        return 0;
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int boot_path_is_file(const char *p)
{
    if (!p || !p[0])
        return 0;
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int boot_join(char *out, size_t cap, const char *a, const char *b)
{
    int n = snprintf(out, cap, "%s%c%s", a, PATH_SEP, b);
    return n > 0 && (size_t)n < cap;
}

static int boot_is_expanded_jdk(const char *root)
{
    char p[2048];
    if (!root || !root[0])
        return 0;
    if (!boot_join(p, sizeof(p), root, "java.base"))
        return 0;
    char q[2048];
    if (!boot_join(q, sizeof(q), p, "java"))
        return 0;
    if (!boot_join(p, sizeof(p), q, "lang"))
        return 0;
    if (!boot_join(q, sizeof(q), p, "Object.class"))
        return 0;
    return boot_path_is_file(q);
}

static int boot_is_jmods_dir(const char *dir)
{
    char p[2048];
    if (!dir || !dir[0])
        return 0;
    return boot_join(p, sizeof(p), dir, "java.base.jmod") && boot_path_is_file(p);
}

static char *boot_list_expanded_dirs(const char *root)
{
    size_t cap = 16384;
    char *out = malloc(cap);
    if (!out)
        return NULL;
    out[0] = 0;
    size_t used = 0;
    int count = 0;
#if defined(_WIN32) && !defined(__CYGWIN__)
    char pat[2048];
    if (!boot_join(pat, sizeof(pat), root, "*"))
    {
        free(out);
        return NULL;
    }
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
    {
        free(out);
        return NULL;
    }
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        char full[2048];
        if (!boot_join(full, sizeof(full), root, fd.cFileName))
            continue;
        int n = snprintf(out + used, cap - used, "%s%s", count ? ";" : "", full);
        if (n <= 0 || used + (size_t)n >= cap)
            break;
        used += (size_t)n;
        count++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(root);
    if (!d)
    {
        free(out);
        return NULL;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL)
    {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char full[2048];
        if (!boot_join(full, sizeof(full), root, de->d_name))
            continue;
        if (!boot_path_is_dir(full))
            continue;
        int n = snprintf(out + used, cap - used, "%s%s", count ? ";" : "", full);
        if (n <= 0 || used + (size_t)n >= cap)
            break;
        used += (size_t)n;
        count++;
    }
    closedir(d);
#endif
    if (count == 0)
    {
        free(out);
        return NULL;
    }
    return out;
}

static void boot_get_exe_dir(char *out, size_t cap)
{
    out[0] = 0;
    char exe[2048];
    exe[0] = 0;
#if defined(_WIN32) || defined(__CYGWIN__)
    DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
    if (n == 0 || n >= sizeof(exe))
    {
        exe[0] = 0;
    }
#else
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0)
        exe[n] = 0;
    else
        exe[0] = 0;
#endif
    if (!exe[0])
        return;
    char *s1 = strrchr(exe, '/');
    char *s2 = strrchr(exe, '\\');
    char *sep = NULL;
    if (s1 && s2)
        sep = s1 > s2 ? s1 : s2;
    else
        sep = s1 ? s1 : s2;
    if (!sep)
    {
        snprintf(out, cap, ".");
        return;
    }
    size_t len = (size_t)(sep - exe);
    if (len == 0)
        len = 1;
    if (len >= cap)
        len = cap - 1;
    memcpy(out, exe, len);
    out[len] = 0;
}

static void boot_default_cache_dir(char *out, size_t cap)
{
    const char *env = getenv("CSG_JDK17_CACHE");
    if (env && env[0])
    {
        snprintf(out, cap, "%s", env);
        return;
    }
    if (boot_path_is_dir("build"))
    {
        snprintf(out, cap, "build%cdeps%cjdk17-full", PATH_SEP, PATH_SEP);
        return;
    }
    char exedir[1536];
    boot_get_exe_dir(exedir, sizeof(exedir));
    if (exedir[0])
    {
        snprintf(out, cap, "%s%cdeps%cjdk17-full", exedir, PATH_SEP, PATH_SEP);
        return;
    }
    snprintf(out, cap, "build%cdeps%cjdk17-full", PATH_SEP, PATH_SEP);
}

static void boot_default_rt_dir(char *out, size_t cap)
{
    if (boot_path_is_dir("build/rt/bootstrap"))
    {
        snprintf(out, cap, "build/rt/bootstrap");
        return;
    }
    char exedir[1536];
    boot_get_exe_dir(exedir, sizeof(exedir));
    if (exedir[0])
    {
        snprintf(out, cap, "%s%crt%cbootstrap", exedir, PATH_SEP, PATH_SEP);
        if (boot_path_is_dir(out))
            return;
    }
    snprintf(out, cap, "build/rt/bootstrap");
}

static void boot_mkdir_one(const char *p)
{
#if defined(_WIN32) && !defined(__CYGWIN__)
    _mkdir(p);
#else
    mkdir(p, 0777);
#endif
}

static void boot_mkdir_p(const char *path)
{
    char tmp[2048];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++)
    {
        if (*p == '/' || *p == '\\')
        {
            char c = *p;
            *p = 0;
            boot_mkdir_one(tmp);
            *p = c;
        }
    }
    boot_mkdir_one(tmp);
}

static int boot_extract_jimage(const char *jdk_home, const char *cache)
{
    const char *no = getenv("CSG_JDK17_EXTRACT");
    if (no && strcmp(no, "0") == 0)
        return 0;
    char jimage[2048], modules[2048];
    if (!boot_join(jimage, sizeof(jimage), jdk_home, "bin"))
        return 0;
    char tmp[2048];
    snprintf(tmp, sizeof(tmp), "%s%cjimage.exe", jimage, PATH_SEP);
    if (!boot_path_is_file(tmp))
    {
        snprintf(tmp, sizeof(tmp), "%s%cjimage", jimage, PATH_SEP);
        if (!boot_path_is_file(tmp))
            return 0;
    }
    if (!boot_join(modules, sizeof(modules), jdk_home, "lib"))
        return 0;
    char modfile[2048];
    if (!boot_join(modfile, sizeof(modfile), modules, "modules"))
        return 0;
    if (!boot_path_is_file(modfile))
        return 0;
    boot_mkdir_p(cache);
    char cmd[6144];
    snprintf(cmd, sizeof(cmd), "\"%s\" extract --dir \"%s\" \"%s\"", tmp, cache, modfile);
    if (getenv("CSG_DEBUG_BOOTSTRAP"))
        fprintf(stderr, "[bootstrap] extract: %s\n", cmd);
    int rc = system(cmd);
    return rc == 0 && boot_is_expanded_jdk(cache);
}

/* 解析一个候选值：已展开模块根目录、jmods 目录、JDK home，或直接 classpath 列表。 */
static char *boot_resolve_jdk_value(const char *value, const char *cache, int allow_extract)
{
    if (!value || !value[0])
        return NULL;
    char jmods[2048];
    if (boot_path_is_dir(value) && boot_is_jmods_dir(value))
    {
        return dup_str(value);
    }
    if (boot_is_expanded_jdk(value))
    {
        return boot_list_expanded_dirs(value);
    }
    if (boot_path_is_dir(value))
    {
        const char *custom_cache = getenv("CSG_JDK17_CACHE");
        int force_cache = (custom_cache && custom_cache[0]);
        /* 未显式要求解包到指定缓存目录时，优先直接 mmap 读取 JDK 自带的 jmods，
           避免在 Windows/Cygwin 上扫描展开目录中的数万个独立 .class 小文件。 */
        if (!force_cache && boot_join(jmods, sizeof(jmods), value, "jmods") && boot_is_jmods_dir(jmods))
        {
            return dup_str(jmods);
        }
        if (allow_extract && boot_is_expanded_jdk(cache))
        {
            char *list = boot_list_expanded_dirs(cache);
            if (list)
                return list;
        }
        if (allow_extract && boot_extract_jimage(value, cache))
        {
            char *list = boot_list_expanded_dirs(cache);
            if (list)
                return list;
        }
        if (boot_join(jmods, sizeof(jmods), value, "jmods") && boot_is_jmods_dir(jmods))
        {
            return dup_str(jmods);
        }
    }
    /* 显式分号/冒号路径列表（非盘符冒号）。 */
    int has_sep = strchr(value, ';') != NULL;
    if (!has_sep)
    {
        const char *c = strchr(value, ':');
        if (c && !(c == value + 1 && ((value[0] >= 'A' && value[0] <= 'Z') ||
                                      (value[0] >= 'a' && value[0] <= 'z'))))
            has_sep = 1;
    }
    if (has_sep)
        return dup_str(value);
    return NULL;
}

static void boot_set_info(const char *path, const char *source, const char *mode)
{
    free(g_boot_path);
    free(g_boot_source);
    free(g_boot_mode);
    g_boot_path = dup_str(path ? path : "");
    g_boot_source = dup_str(source ? source : "unknown");
    g_boot_mode = dup_str(mode ? mode : "unknown");
    if (source && (strcmp(source, "CSG_BOOTSTRAP") == 0 || strcmp(source, "explicit argument") == 0) &&
        getenv("CSG_DEBUG_BOOTSTRAP"))
    {
        fprintf(stderr, "csgv: bootstrap override source=%s mode=%s\n", g_boot_source, g_boot_mode);
    }
    if (getenv("CSG_DEBUG_BOOTSTRAP"))
    {
        fprintf(stderr, "[bootstrap] mode=%s source=%s path=%s\n",
                g_boot_mode, g_boot_source, g_boot_path);
    }
}

static char *boot_discover(const char *explicit_path, const char **out_source, const char **out_mode)
{
    const char *runtime = getenv("CSG_RUNTIME");
    char cache[2048];
    boot_default_cache_dir(cache, sizeof(cache));

    if (explicit_path && explicit_path[0])
    {
        *out_source = "explicit argument";
        *out_mode = "jdk17";
        return dup_str(explicit_path);
    }
    const char *env_boot = getenv("CSG_BOOTSTRAP");
    if (env_boot && env_boot[0])
    {
        *out_source = "CSG_BOOTSTRAP";
        *out_mode = "override";
        return dup_str(env_boot);
    }
    if (runtime && strcmp(runtime, "rt") == 0)
    {
        char rt[2048];
        boot_default_rt_dir(rt, sizeof(rt));
        *out_source = "CSG_RUNTIME=rt";
        *out_mode = "rt";
        return dup_str(rt);
    }
    int force_jdk = runtime && strcmp(runtime, "jdk17") == 0;

    const char *env_jdk = getenv("CSG_JDK17");
    if (env_jdk && env_jdk[0])
    {
        char *resolved = boot_resolve_jdk_value(env_jdk, cache, 1);
        if (resolved)
        {
            *out_source = "CSG_JDK17";
            *out_mode = "jdk17";
            return resolved;
        }
    }
    const char *java_home = getenv("JAVA_HOME");
    if (java_home && java_home[0])
    {
        char *resolved = boot_resolve_jdk_value(java_home, cache, 1);
        if (resolved)
        {
            *out_source = "JAVA_HOME";
            *out_mode = "jdk17";
            return resolved;
        }
    }
    if (boot_is_expanded_jdk(cache))
    {
        char *list = boot_list_expanded_dirs(cache);
        if (list)
        {
            *out_source = "default build/deps/jdk17-full";
            *out_mode = "jdk17";
            return list;
        }
    }
    if (force_jdk)
    {
        fprintf(stderr, "csgv: CSG_RUNTIME=jdk17 but no JDK17 platform libraries found "
                        "(checked CSG_JDK17, JAVA_HOME, build\\deps\\jdk17-full)\\n");
        *out_source = "CSG_RUNTIME=jdk17";
        *out_mode = "jdk17-missing";
        return NULL;
    }
    char rt[2048];
    boot_default_rt_dir(rt, sizeof(rt));
    *out_source = "teaching rt fallback";
    *out_mode = "rt";
    return dup_str(rt);
}

int cl_bootstrap_ensure()
{
    if (g_boot_path)
        return 1;
    const char *source = NULL, *mode = NULL;
    char *resolved = boot_discover(NULL, &source, &mode);
    boot_set_info(resolved ? resolved : "(not found)", source, mode);
    if (!resolved)
        return 0;
    g_boot_auto_path = resolved;
    return 1;
}

const char *cl_bootstrap_path() { return g_boot_path ? g_boot_path : ""; }
const char *cl_bootstrap_source() { return g_boot_source ? g_boot_source : "unknown"; }
const char *cl_bootstrap_mode() { return g_boot_mode ? g_boot_mode : "unknown"; }
int cl_bootstrap_is_jdk17() { return g_boot_mode && strcmp(g_boot_mode, "jdk17") == 0; }

void cl_bootstrap_print_summary()
{
    const char *p = g_boot_path ? g_boot_path : "(unset)";
    size_t n = strlen(p);
    char shown[640];
    const char *semi = strchr(p, ';');
    if (semi)
    {
        int cnt = 1;
        for (const char *q = p; *q; q++)
            if (*q == ';')
                cnt++;
        size_t first = (size_t)(semi - p);
        char prefix[420];
        if (first >= sizeof(prefix))
            first = sizeof(prefix) - 1;
        memcpy(prefix, p, first);
        prefix[first] = 0;
        snprintf(shown, sizeof(shown), "%s;... (%d entries)", prefix, cnt);
    }
    else if (n >= sizeof(shown))
    {
        memcpy(shown, p, sizeof(shown) - 4);
        memcpy(shown + sizeof(shown) - 4, "...", 4);
    }
    else
    {
        memcpy(shown, p, n + 1);
    }
    fprintf(stderr, "csgv: bootstrap mode=%s source=%s path=%s\n",
            g_boot_mode ? g_boot_mode : "unknown",
            g_boot_source ? g_boot_source : "unknown",
            shown);
}

static ClassLoader *cl_create_bootstrap(const char *bootstrap_path)
{
    ClassLoader *boot = cl_alloc_empty();
    if (!boot)
        return NULL;
    boot->is_bootstrap = 1;
    boot->parent = NULL;
    char *resolved = NULL;
    if (bootstrap_path && bootstrap_path[0])
    {
        const char *source = NULL, *mode = NULL;
        resolved = boot_discover(bootstrap_path, &source, &mode);
        boot_set_info(resolved ? resolved : "(not found)", source, mode);
    }
    else if (g_boot_auto_path)
    {
        resolved = dup_str(g_boot_auto_path);
    }
    else
    {
        cl_bootstrap_ensure();
        if (g_boot_auto_path)
            resolved = dup_str(g_boot_auto_path);
    }
    if (!resolved)
    {
        cl_free(boot);
        return NULL;
    }
    const char *path = resolved;
    boot->classpath = dup_str(path);
    if (!boot->classpath || parse_roots(boot, path) != 0)
    {
        free(resolved);
        cl_free(boot);
        return NULL;
    }
    free(resolved);
    /* Object 优先使用 bootstrap 根上的真实类文件（JDK17 类库模式）；
       没有磁盘类时再退回教学合成 Object。 */
    LoadedClass *obj = load_from_own_roots(boot, "java/lang/Object", 0);
    if (!obj && !ensure_synthetic_object(boot))
    {
        cl_free(boot);
        return NULL;
    }
    return boot;
}

ClassLoader *cl_create_with_bootstrap(const char *classpath, const char *bootstrap_path)
{
    ClassLoader *boot = cl_create_bootstrap(bootstrap_path);
    if (!boot)
        return NULL;
    ClassLoader *app = cl_alloc_empty();
    if (!app)
    {
        cl_free(boot);
        return NULL;
    }
    app->is_bootstrap = 0;
    app->parent = boot;
    app->classpath = dup_str((classpath && classpath[0]) ? classpath : ".");
    if (!app->classpath)
    {
        cl_free(boot);
        free(app);
        return NULL;
    }
    if (parse_roots(app, classpath) != 0)
    {
        cl_free(app);
        return NULL;
    }
    /* 平台类库目录（如 jdk17 视图）也要能被 Bootstrap 用于解析 JDK 类层级，
       否则 common superclass 等分析会把 java/security 等类误当成未知类。 */
    for (int i = 0; i < app->root_count; i++)
    {
        char **tmp = realloc(boot->roots,
                             (size_t)(boot->root_count + 1) * sizeof(char *));
        if (!tmp)
        {
            cl_free(app);
            return NULL;
        }
        boot->roots = tmp;
        boot->roots[boot->root_count] = dup_str(app->roots[i]);
        if (!boot->roots[boot->root_count])
        {
            cl_free(app);
            return NULL;
        }
        boot->root_count++;
    }
    return app;
}

ClassLoader *cl_create(const char *classpath)
{
    return cl_create_with_bootstrap(classpath, NULL);
}

void cp_method_res_dispose(void *raw, int cap)
{
    CpMethodRes *arr = (CpMethodRes *)raw;
    if (!arr)
        return;
    for (int i = 0; i < cap; i++)
    {
        if (arr[i].pic)
            free(arr[i].pic);
    }
    free(arr);
}

void cl_free(ClassLoader *cl)
{
    if (!cl)
        return;
    ClassLoader *parent = cl->parent;
    for (int i = 0; i < cl->class_count; i++)
    {
        LoadedClass *lc = cl->classes[i];
        if (!lc)
            continue;
        free(lc->name);
        cf_free(&lc->cf);
        free(lc->bytes);
        free(lc->statics);
        free(lc->call_sites); /* 调用点数据都指向常量池，只需释放数组 */
        free(lc->cp_field_res);
        cp_method_res_dispose(lc->cp_method_res, lc->cp_res_cap);
        free(lc->cp_class_res);
        free(lc->iface_cache);
        free(lc->refl_cache);
        free(lc->inst_slot_proto);
        free(lc->inst_slot_kinds);
        free(lc->inst_field_slot);
        free(lc->static_field_slot);
        free(lc->dispatch);
        free(lc->method_index);
        free(lc);
    }
    free(cl->classes);
    free(cl->name_hash);
    if (cl->miss_hash)
    {
        for (int i = 0; i < cl->miss_cap; i++)
        {
            if (cl->miss_hash[i] && cl->miss_hash[i] != CL_MISS_TOMB)
                free(cl->miss_hash[i]);
        }
        free(cl->miss_hash);
    }
    free(cl->classpath);
    free_roots(cl);
    free(cl);
    /* App 释放时连带释放 Bootstrap */
    if (parent)
        cl_free(parent);
}

long g_cl_find_calls = 0;
long g_cl_find_iters = 0;
LoadedClass *cl_find(ClassLoader *cl, const char *binary_name)
{
    if (!cl || !binary_name)
        return NULL;
    double _pt0 = PROF_T0();
    g_cl_find_calls++;
    g_cl_find_iters += cl->class_count;

    /* 正常路径的哈希表包含所有已命名类；开放寻址遇到空槽即可确定不存在，
       不再为每次可选依赖缺失扫描整个 ClassLoader。 */
    if (cl->name_hash_cap > 0)
    {
        LoadedClass *hit = cl_hash_get(cl, binary_name);
        if (_pt0 > 0.0)
        {
            static int s_slot = -2;
            if (s_slot == -2)
                s_slot = prof_slot("cl_find(hash)");
            prof_add(s_slot, prof_now_ms() - _pt0, 1);
            if (!hit)
            {
                static int s_miss = -2;
                if (s_miss == -2)
                    s_miss = prof_slot("cl_find_miss");
                prof_add(s_miss, 0.0, 1);
            }
        }
        return hit;
    }

    if (_pt0 > 0.0)
    {
        static int s_iter = -2;
        if (s_iter == -2)
            s_iter = prof_slot("cl_find_iters(x1000 strcmp)");
        prof_add(s_iter, 0.0, (long)(cl->class_count / 1000));
    }

    /* 仅在哈希表尚未建立（或内存分配失败）时线性扫描，并惰性补建。 */
    LoadedClass *hit = NULL;
    for (int i = 0; i < cl->class_count; i++)
    {
        if (cl->classes[i] && cl->classes[i]->name &&
            strcmp(cl->classes[i]->name, binary_name) == 0)
        {
            hit = cl->classes[i];
            cl_hash_insert(cl, hit);
            break;
        }
    }
    if (_pt0 > 0.0)
    {
        static int s_slot = -2;
        if (s_slot == -2)
            s_slot = prof_slot("cl_find(linear-scan)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
        if (!hit)
        {
            static int s_miss = -2;
            if (s_miss == -2)
                s_miss = prof_slot("cl_find_miss");
            prof_add(s_miss, 0.0, 1);
        }
    }
    return hit;
}

LoadedClass *cl_find_any(ClassLoader *cl, const char *binary_name)
{
    for (ClassLoader *c = cl; c; c = c->parent)
    {
        LoadedClass *hit = cl_find(c, binary_name);
        if (hit)
            return hit;
    }
    return NULL;
}

int cl_find_class_file(const char *classpath, const char *binary_name,
                       char *path_buf, size_t path_cap)
{
    if (!binary_name || !path_buf || path_cap == 0)
        return -1;
    /* 仅扫给定 classpath 字符串，不建 Bootstrap（探测用） */
    ClassLoader *tmp = cl_alloc_empty();
    if (!tmp)
        return -1;
    if (parse_roots(tmp, classpath) != 0)
    {
        cl_free(tmp);
        return -1;
    }
    int found = -1;
    for (int i = 0; i < tmp->root_count; i++)
    {
        size_t need = strlen(tmp->roots[i]) + 1 + strlen(binary_name) + 6 + 1;
        if (need > path_cap)
            continue;
        snprintf(path_buf, path_cap, "%s%c", tmp->roots[i], PATH_SEP);
        size_t at = strlen(path_buf);
        for (const char *q = binary_name; *q; q++)
        {
            path_buf[at++] = (*q == '/') ? PATH_SEP : *q;
        }
        memcpy(path_buf + at, ".class", 7);
        size_t len = 0;
        uint8_t *data = read_file_quiet(path_buf, &len);
        if (data)
        {
            free(data);
            found = 0;
            break;
        }
    }
    /* tmp 无 parent，直接释放自身 */
    for (int i = 0; i < tmp->class_count; i++)
    {
        LoadedClass *lc = tmp->classes[i];
        if (!lc)
            continue;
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
                        char *path_buf, size_t path_cap)
{
    if (!binary_name || !path_buf || path_cap == 0)
        return -1;
    ClassLoader *tmp = cl_alloc_empty();
    if (!tmp)
        return -1;
    int found = -1;
    if (parse_roots(tmp, classpath) == 0)
    {
        for (int i = 0; i < tmp->root_count && found != 0; i++)
        {
            size_t need = strlen(tmp->roots[i]) + 1 + strlen(binary_name) + 1;
            if (need > path_cap)
                continue;
            snprintf(path_buf, path_cap, "%s%c", tmp->roots[i], PATH_SEP);
            size_t at = strlen(path_buf);
            for (const char *q = binary_name; *q; q++)
            {
                path_buf[at++] = (*q == '/') ? PATH_SEP : *q;
            }
            path_buf[at] = 0;
            struct stat st;
            if (stat(path_buf, &st) == 0 && S_ISDIR(st.st_mode))
                found = 0;
        }
    }
    cl_free(tmp);
    return found;
}

/* 对读入的类进行定义解析和缓存登记 */
static LoadedClass *define_class(ClassLoader *cl, uint8_t *data, size_t len,
                                 const char *path_for_err)
{
    double _pt0 = PROF_T0();
    LoadedClass *lc = loader_new_class(cl);
    if (!lc)
    {
        free(data);
        fprintf(stderr, "loader: out of memory\n");
        return NULL;
    }
    lc->bytes = data;
    lc->bytes_len = len;
    if (cf_read(data, len, &lc->cf) != 0)
    {
        fprintf(stderr, "loader: invalid class file: %s\n",
                path_for_err ? path_for_err : "<unknown>");
        cl->class_count--;
        free(data);
        free(lc);
        return NULL;
    }
    const char *real = cf_class_name(&lc->cf);
    if (!real || !real[0])
    {
        fprintf(stderr, "loader: missing this_class in %s\n",
                path_for_err ? path_for_err : "<unknown>");
        cf_free(&lc->cf);
        cl->class_count--;
        free(data);
        free(lc);
        return NULL;
    }
    /* App 不得定义引导类（即使用户 cl_load_file 指过去） */
    if (!cl->is_bootstrap && cl_is_bootstrap_name(real))
    {
        ClassLoader *boot = cl->parent;
        while (boot && boot->parent)
            boot = boot->parent;
        int allow_ext_javax = (strncmp(real, "javax/", 6) == 0 &&
                               (!boot || cl_load_bootstrap(boot, real) == NULL));
        if (!allow_ext_javax)
        {
            fprintf(stderr, "loader: bootstrap class '%s' must be defined by Bootstrap\n",
                    real);
            cf_free(&lc->cf);
            cl->class_count--;
            free(data);
            free(lc);
            return NULL;
        }
    }
    /* 已按真实类名缓存则复用而丢弃本次读入 */
    LoadedClass *hit = cl_find(cl, real);
    if (hit)
    {
        cf_free(&lc->cf);
        cl->class_count--;
        free(data);
        free(lc);
        return hit;
    }
    lc->name = dup_str(real);
    if (!lc->name)
    {
        cf_free(&lc->cf);
        cl->class_count--;
        free(data);
        free(lc);
        fprintf(stderr, "loader: out of memory\n");
        return NULL;
    }
    lc->is_string_class = (strcmp(lc->name, "java/lang/String") == 0);
    lc->is_inet_class = (strncmp(lc->name, "java/net/Inet", 13) == 0);
    lc->is_object_class = (lc->name[0] == 'j' && strcmp(lc->name, "java/lang/Object") == 0);
    lc->wk = csg_well_known_id(lc->name);
    if (_pt0 > 0.0)
    {
        static int s_slot = -2;
        if (s_slot == -2)
            s_slot = prof_slot("define_class(cf_read parse)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    cl_miss_remove(cl, lc->name);
    cl_hash_insert(cl, lc);
    return lc;
}

static int loader_classload_debug(void)
{
    static int cached = -1;
    if (cached < 0)
    {
        const char *env = getenv("CSG_DEBUG_CLASSLOAD");
        cached = (env && strcmp(env, "1") == 0) ? 1 : 0;
    }
    return cached;
}

static LoadedClass *load_from_own_roots(ClassLoader *cl, const char *binary_name,
                                        int report_missing)
{
    LoadedClass *hit = cl_find(cl, binary_name);
    if (hit)
        return hit;

    /* 应用类路径优先走归档索引（目录+j jar 统一缓存），避免逐个 root 做失败 stat/open。 */
    if (cl->classpath && cl->classpath[0])
    {
        uint8_t *cpdata = NULL;
        size_t cplen = 0;
        if (cp_read_class(cl->classpath, binary_name, &cpdata, &cplen) == 0 && cpdata)
            return define_class(cl, cpdata, cplen, binary_name);
        if (report_missing && loader_classload_debug())
        {
            fprintf(stderr, "loader: class not found: %s\n", binary_name);
        }
        return NULL;
    }

    char path[1024];
    for (int i = 0; i < cl->root_count; i++)
    {
        size_t need = strlen(cl->roots[i]) + 1 + strlen(binary_name) + 6 + 1;
        if (need > sizeof(path))
            continue;
        snprintf(path, sizeof(path), "%s%c", cl->roots[i], PATH_SEP);
        size_t at = strlen(path);
        for (const char *q = binary_name; *q; q++)
        {
            path[at++] = (*q == '/') ? PATH_SEP : *q;
        }
        memcpy(path + at, ".class", 7);
        size_t len = 0;
        uint8_t *data = read_file_quiet(path, &len);
        if (!data)
            continue;
        return define_class(cl, data, len, path);
    }
    /* 类路径里的 jar/zip/jmod 归档：供编译器生成 StackMapTable 时解析外部依赖类。 */
    if (cl->classpath && cl->classpath[0])
    {
        uint8_t *data = NULL;
        size_t len = 0;
        if (cp_read_class(cl->classpath, binary_name, &data, &len) == 0 && data)
            return define_class(cl, data, len, binary_name);
    }
    if (report_missing && loader_classload_debug())
    {
        fprintf(stderr, "loader: class not found: %s\n", binary_name);
    }
    return NULL;
}

static LoadedClass *cl_load_bootstrap(ClassLoader *boot, const char *binary_name)
{
    if (!boot || !binary_name)
        return NULL;
    LoadedClass *hit = cl_find(boot, binary_name);
    if (hit)
        return hit;
    if (cl_miss_has(boot, binary_name))
        return NULL;

    /* 引导类以磁盘为准：rt/java/lang 由 csgc 编译到 build/rt/bootstrap/java/lang。
       java/lang/Object 没有源文件，由 VM 合成。 */
    hit = load_from_own_roots(boot, binary_name, 0);
    if (hit)
        return hit;
    if (strcmp(binary_name, "java/lang/Object") == 0)
        return ensure_synthetic_object(boot);
    cl_miss_add(boot, binary_name);
    if (loader_classload_debug())
        fprintf(stderr, "loader: bootstrap class not found: %s\n", binary_name);
    return NULL;
}

/* 入口是路径时直接打开该文件读入 */
LoadedClass *cl_load_file(ClassLoader *cl, const char *path)
{
    if (!cl || !path || !path[0])
        return NULL;
    size_t len = 0;
    uint8_t *data = read_file_quiet(path, &len);
    if (!data)
    {
        fprintf(stderr, "loader: cannot read class file: %s\n", path);
        return NULL;
    }
    return define_class(cl, data, len, path);
}

/* 入口是纯类名时：双亲委派 */
static int cl_is_primitive_or_array_descriptor(const char *name)
{
    if (!name || !name[0])
        return 0;
    if (name[0] == '[')
        return 1;
    return csg_prim_class_name(name);
}

LoadedClass *cl_load(ClassLoader *cl, const char *binary_name)
{
    if (!cl || !binary_name || !binary_name[0])
        return NULL;
    /* 原始类型和数组没有独立 .class；保持历史 NULL 结果，但避免遍历 classpath。
       数组组件类仍可通过去掉 '[' / 解析 descriptor 后单独加载。 */
    if (cl_is_primitive_or_array_descriptor(binary_name))
        return NULL;
    double _pt0 = PROF_T0();
    LoadedClass *res = NULL;

    /* 引导类名 → 只走 Bootstrap */
    if (cl_is_bootstrap_name(binary_name))
    {
        ClassLoader *boot = cl;
        while (boot->parent)
            boot = boot->parent;
        if (!boot->is_bootstrap)
        {
            fprintf(stderr, "loader: internal error: no Bootstrap loader\n");
            return NULL;
        }
        res = cl_load_bootstrap(boot, binary_name);
        if (!res && !cl->is_bootstrap)
        {
            /* 运行期通过 ClassDefiner / Unsafe 定义在应用加载器中的 jdk.internal.reflect.Generated* 等动态类 */
            res = cl_find(cl, binary_name);
            /* JDK 9+ 移出平台模块的 javax.* 扩展包（如 javax.annotation / javax.validation / javax.servlet）位于应用 jar */
            if (!res && strncmp(binary_name, "javax/", 6) == 0 && !cl_miss_has(cl, binary_name))
            {
                res = load_from_own_roots(cl, binary_name, 0);
                if (!res)
                    cl_miss_add(cl, binary_name);
            }
        }
        if (_pt0 > 0.0)
        {
            static int s_boot = -2;
            if (s_boot == -2)
                s_boot = prof_slot("cl_load[bootstrap]");
            prof_add(s_boot, prof_now_ms() - _pt0, 1);
        }
        return res;
    }

    if (cl->is_bootstrap)
    {
        /* 作为 parent 被询问非 java 名：静默未命中 */
        if (cl_miss_has(cl, binary_name))
            return NULL;
        res = load_from_own_roots(cl, binary_name, 0);
        if (!res)
            cl_miss_add(cl, binary_name);
        if (_pt0 > 0.0)
        {
            static int s_pb = -2;
            if (s_pb == -2)
                s_pb = prof_slot("cl_load[parent-asked]");
            prof_add(s_pb, prof_now_ms() - _pt0, 1);
        }
        return res;
    }

    LoadedClass *hit = cl_find(cl, binary_name);
    if (hit)
    {
        if (_pt0 > 0.0)
        {
            static int s_hit = -2;
            if (s_hit == -2)
                s_hit = prof_slot("cl_load[cached-hit]");
            prof_add(s_hit, prof_now_ms() - _pt0, 1);
        }
        return hit;
    }
    if (cl_miss_has(cl, binary_name))
        return NULL;

    /* 引导类已在上面分流；应用类不再让 Bootstrap 扫描自己的 root 表。 */
    if (cl->parent && !cl->parent->is_bootstrap)
    {
        LoadedClass *from_parent = cl_load(cl->parent, binary_name);
        if (from_parent)
        {
            if (_pt0 > 0.0)
            {
                static int s_par = -2;
                if (s_par == -2)
                    s_par = prof_slot("cl_load[from-parent]");
                prof_add(s_par, prof_now_ms() - _pt0, 1);
            }
            return from_parent;
        }
    }

    res = load_from_own_roots(cl, binary_name, 1);
    if (!res)
        cl_miss_add(cl, binary_name);
    if (_pt0 > 0.0)
    {
        static int s_app = -2;
        if (s_app == -2)
            s_app = prof_slot("cl_load[app-miss+read]");
        prof_add(s_app, prof_now_ms() - _pt0, 1);
        if (!res)
        {
            static int s_nf = -2;
            if (s_nf == -2)
                s_nf = prof_slot("cl_load[not-found]");
            prof_add(s_nf, 0.0, 1);
        }
    }
    return res;
}

/* ---------- MANIFEST.MF 解析（可执行 jar 入口） ---------- */

static int mf_char_eq_ci(char a, char b)
{
    if (a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
    return a == b;
}

static int mf_key_eq(const char *k, size_t n, const char *lit)
{
    size_t m = strlen(lit);
    if (n != m)
        return 0;
    for (size_t i = 0; i < m; i++)
    {
        if (!mf_char_eq_ci(k[i], lit[i]))
            return 0;
    }
    return 1;
}

static void mf_set(char **dst, const char *v, size_t n)
{
    char *p = malloc(n + 1);
    if (!p)
        return;
    memcpy(p, v, n);
    p[n] = 0;
    free(*dst);
    *dst = p;
}

static void mf_handle_line(const char *line, size_t n, ClManifest *out)
{
    if (!line || n == 0 || !out)
        return;
    size_t colon = (size_t)-1;
    for (size_t i = 0; i < n; i++)
    {
        if (line[i] == ':')
        {
            colon = i;
            break;
        }
    }
    if (colon == (size_t)-1)
        return;
    const char *key = line;
    size_t klen = colon;
    while (klen > 0 && (key[klen - 1] == ' ' || key[klen - 1] == '\t'))
        klen--;
    size_t vs = colon + 1;
    while (vs < n && (line[vs] == ' ' || line[vs] == '\t'))
        vs++;
    size_t ve = n;
    while (ve > vs && (line[ve - 1] == ' ' || line[ve - 1] == '\t'))
        ve--;
    if (mf_key_eq(key, klen, "Main-Class"))
        mf_set(&out->main_class, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Start-Class"))
        mf_set(&out->start_class, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Spring-Boot-Classes"))
        mf_set(&out->spring_boot_classes, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Spring-Boot-Lib"))
        mf_set(&out->spring_boot_lib, line + vs, ve - vs);
    else if (mf_key_eq(key, klen, "Spring-Boot-Version"))
        mf_set(&out->spring_boot_version, line + vs, ve - vs);
}

void cl_manifest_free(ClManifest *m)
{
    if (!m)
        return;
    free(m->main_class);
    free(m->start_class);
    free(m->spring_boot_classes);
    free(m->spring_boot_lib);
    free(m->spring_boot_version);
    memset(m, 0, sizeof(*m));
}

int cl_manifest_read(const char *jar_path, ClManifest *out)
{
    if (!jar_path || !jar_path[0] || !out)
        return -1;
    memset(out, 0, sizeof(*out));
    uint8_t *data = NULL;
    size_t len = 0;
    if (cp_read_resource(jar_path, "META-INF/MANIFEST.MF", &data, &len) != 0 || !data)
        return -1;

    size_t i = 0;
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        i = 3;

    char *cur = NULL;
    size_t cur_len = 0, cur_cap = 0;
    while (i < len)
    {
        size_t start = i;
        while (i < len && data[i] != '\n' && data[i] != '\r')
            i++;
        size_t end = i;
        if (i < len)
        {
            if (data[i] == '\r' && i + 1 < len && data[i + 1] == '\n')
                i += 2;
            else
                i++;
        }
        if (start == end)
        {
            /* 主段结束：处理完当前逻辑行后停止，忽略后续 individual sections。 */
            if (cur)
            {
                mf_handle_line(cur, cur_len, out);
                free(cur);
                cur = NULL;
                cur_len = cur_cap = 0;
            }
            break;
        }
        if (data[start] == ' ' && cur)
        {
            size_t add = end - start - 1;
            if (cur_len + add + 1 > cur_cap)
            {
                size_t nc = cur_cap ? cur_cap * 2 : 64;
                while (nc < cur_len + add + 1)
                    nc *= 2;
                char *tmp = realloc(cur, nc);
                if (!tmp)
                {
                    free(cur);
                    cur = NULL;
                    break;
                }
                cur = tmp;
                cur_cap = nc;
            }
            memcpy(cur + cur_len, data + start + 1, add);
            cur_len += add;
            cur[cur_len] = 0;
        }
        else
        {
            if (cur)
            {
                mf_handle_line(cur, cur_len, out);
                free(cur);
                cur = NULL;
                cur_len = cur_cap = 0;
            }
            size_t n = end - start;
            cur = malloc(n + 1);
            if (!cur)
                break;
            memcpy(cur, data + start, n);
            cur[n] = 0;
            cur_len = n;
            cur_cap = n + 1;
        }
    }
    if (cur)
    {
        mf_handle_line(cur, cur_len, out);
        free(cur);
    }
    free(data);
    return 0;
}
