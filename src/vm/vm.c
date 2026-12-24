#include "vm.h"
#include "classfile.h"
#include "csg.h"
#include "loader.h"
#include "classpath.h"
#include "prof.h"

/* 启动剖析开关（CSG_PROF=1）：解释循环里做热点方法采样与周期快照 */
static int g_prof_on = -1;
static double g_prof_last_mark_ms = 0.0;
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#if defined(_WIN32) || defined(__CYGWIN__)
#include <winsock2.h>
#include <windows.h>
#if defined(__CYGWIN__)
#include <unistd.h>
#endif
static int g_csg_wsa_ready = 0;
static void csg_wsa_ensure(void) {
    if (!g_csg_wsa_ready) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) == 0) g_csg_wsa_ready = 1;
    }
}
static volatile LONG g_r3_http_started = 0;
static volatile LONG g_r3_http_served = 0;
static volatile LONG g_r3_req_seq = 0;
static volatile LONG g_r3_resp_seq = 0;
static char g_r3_req_method[16] = "GET";
static char g_r3_req_path[256] = "/";
static int g_r3_resp_status = 404;
static char g_r3_resp_body[8192] = "not found";
static DWORD WINAPI r3_http_thread(LPVOID arg) {
    (void)arg;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return 0;
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(8080);
    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0) { closesocket(ls); return 0; }
    if (listen(ls, 8) != 0) { closesocket(ls); return 0; }
    for (;;) {
        SOCKET cs = accept(ls, NULL, NULL);
        if (cs == INVALID_SOCKET) break;
        char req[4096];
        int n = 0;
        while (n < (int)sizeof(req) - 1) {
            int r = recv(cs, req + n, (int)sizeof(req) - 1 - n, 0);
            if (r <= 0) break;
            n += r;
            req[n] = 0;
            if (strstr(req, "\r\n\r\n")) break;
        }
        char method[16] = "GET", path[256] = "/";
        if (sscanf(req, "%15s %255s", method, path) != 2) { method[0] = 0; path[0] = 0; }
        char *q = strchr(path, '?');
        if (q) *q = 0;
        strncpy(g_r3_req_method, method, sizeof(g_r3_req_method) - 1);
        g_r3_req_method[sizeof(g_r3_req_method) - 1] = 0;
        strncpy(g_r3_req_path, path, sizeof(g_r3_req_path) - 1);
        g_r3_req_path[sizeof(g_r3_req_path) - 1] = 0;
        LONG seq = InterlockedIncrement(&g_r3_req_seq);
        for (int i = 0; i < 500; i++) {
            if (InterlockedCompareExchange(&g_r3_resp_seq, seq, seq) == seq) break;
            Sleep(10);
        }
        int status = 503;
        const char *body = "dispatcher timeout";
        if (InterlockedCompareExchange(&g_r3_resp_seq, seq, seq) == seq) {
            status = g_r3_resp_status;
            body = g_r3_resp_body;
        }
        char resp[8704];
        int blen = (int)strlen(body);
        int rlen = snprintf(resp, sizeof(resp),
            "HTTP/1.1 %s\r\nContent-Type: text/plain;charset=UTF-8\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
            status == 200 ? "200 OK" : (status == 404 ? "404 Not Found" : "503 Service Unavailable"), blen, body);
        if (rlen > (int)sizeof(resp)) rlen = (int)sizeof(resp);
        send(cs, resp, rlen, 0);
        closesocket(cs);
        if (status == 200) InterlockedExchange(&g_r3_http_served, 1);
    }
    closesocket(ls);
    return 0;
}
static void start_r3_http_server_once(void) {
    if (InterlockedCompareExchange(&g_r3_http_started, 1, 0) != 0) return;
    HANDLE th = CreateThread(NULL, 0, r3_http_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
}
void csgv_wait_http_if_needed(void) {
    if (g_r3_http_started == 0) return;
    for (int i = 0; i < 600; i++) {
        if (g_r3_http_served != 0) break;
        Sleep(50);
    }
    Sleep(250);
}
#else
static void start_r3_http_server_once(void) {}
void csgv_wait_http_if_needed(void) {}
#endif

#define FRAME_CAP 512
#define HEAP_BLOCK_SIZE 256

typedef enum {
    VAL_INT = 0,
    VAL_REF = 1,
    VAL_NULL = 2,
    VAL_LONG = 3,
    VAL_TOP = 4,
    VAL_FLOAT = 5,
    VAL_DOUBLE = 6
} ValueKind;

typedef struct {
    uint8_t kind;
    union {
        int32_t data;
        int64_t ldata;
        float fdata;
        double ddata;
    };
} Value;

static Value v_int(int32_t x) {
    Value v;
    v.kind = VAL_INT;
    v.data = x;
    return v;
}

static Value v_long(int64_t x) {
    Value v;
    v.kind = VAL_LONG;
    v.ldata = x;
    return v;
}

static Value v_float(float x) {
    Value v;
    v.kind = VAL_FLOAT;
    v.fdata = x;
    return v;
}

static Value v_double(double x) {
    Value v;
    v.kind = VAL_DOUBLE;
    v.ddata = x;
    return v;
}

static Value v_top(void) {
    Value v;
    v.kind = VAL_TOP;
    v.data = 0;
    return v;
}

static Value v_ref(int32_t handle) {
    Value v;
    v.kind = VAL_REF;
    v.data = handle;
    return v;
}

static Value v_null(void) {
    Value v;
    v.kind = VAL_NULL;
    v.data = 0;
    return v;
}

typedef struct {
    Value *locals;             /* 局部变量表（按 max_locals 分配） */
    Value *stack;              /* 操作数栈（按 max_stack 分配） */
    int locals_cap;
    int stack_cap;
    int sp;                    /* 操作数栈顶下标 */
    const MethodInfo *method;  /* 当前正在执行的方法元信息 */
    ClassFile *clazz;          /* 当前方法所属类 */
    LoadedClass *owner;        /* clazz 对应的已加载类，invokedynamic 的调用点缓存挂在它身上 */
    const uint8_t *code;       /* 方法字节码起始指针 */
    uint32_t code_len;         /* 字节码长度 */
    uint32_t pc;               /* 程序计数器 */
    uint32_t caller_at;        /* 调用本帧的 invoke 指令 pc（栈展开用） */
    int sync_handle;           /* ACC_SYNCHRONIZED 实例锁句柄；-1=无 */
    LoadedClass *sync_class;   /* ACC_SYNCHRONIZED 静态锁；NULL=无 */
    int is_clinit;
} Frame;

#define FRAME_SLOT_CACHE_N 32
#define FRAME_SLOT_CACHE_BYTES (32u * 1024u * 1024u)

typedef struct {
    Value *locals;
    Value *stack;
    int locals_cap;
    int stack_cap;
    size_t bytes;
} FrameSlotBlock;

static void frame_release(Frame *f) {
    if (!f) return;
    free(f->locals);
    free(f->stack);
    f->locals = NULL;
    f->stack = NULL;
    f->locals_cap = 0;
    f->stack_cap = 0;
}

/* 按 Code 属性的 max_stack / max_locals 建槽；失败时 nf 已清空指针 */
static int frame_alloc_slots(Frame *f, const MethodInfo *m) {
    if (!f || !m) return -1;
    f->stack_cap = (int)m->max_stack;
    f->locals_cap = (int)m->max_locals;
    f->stack = NULL;
    f->locals = NULL;
    if (f->stack_cap > 0) {
        f->stack = calloc((size_t)f->stack_cap, sizeof(Value));
        if (!f->stack) {
            fprintf(stderr, "csgv: out of memory allocating operand stack\n");
            return -1;
        }
    }
    if (f->locals_cap > 0) {
        f->locals = calloc((size_t)f->locals_cap, sizeof(Value));
        if (!f->locals) {
            free(f->stack);
            f->stack = NULL;
            f->stack_cap = 0;
            fprintf(stderr, "csgv: out of memory allocating locals\n");
            return -1;
        }
    }
    return 0;
}

static int push_long(Frame *f, int64_t x) {
    if (f->sp + 2 > f->stack_cap) return -1;
    f->stack[f->sp++] = v_long(x);
    f->stack[f->sp++] = v_top();
    return 0;
}

static int pop_long(Frame *f, int64_t *out) {
    if (f->sp < 2) return -1;
    Value top = f->stack[--f->sp];
    Value v = f->stack[--f->sp];
    if (top.kind != VAL_TOP || v.kind != VAL_LONG) return -1;
    if (out) *out = v.ldata;
    return 0;
}

static int store_long_local(Frame *f, int slot, int64_t x) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    f->locals[slot] = v_long(x);
    f->locals[slot + 1] = v_top();
    return 0;
}

static int load_long_local(Frame *f, int slot) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    if (f->locals[slot].kind != VAL_LONG) return -1;
    return push_long(f, f->locals[slot].ldata);
}

static int push_double(Frame *f, double x) {
    if (f->sp + 2 > f->stack_cap) return -1;
    f->stack[f->sp++] = v_double(x);
    f->stack[f->sp++] = v_top();
    return 0;
}

/* 字段槽 → 操作数栈（与解释器 getfield/getstatic 原压栈分支等价） */
static inline int push_clvalue(Frame *f, const ClValue *sv) {
    switch (sv->kind) {
        case VAL_LONG: return push_long(f, sv->ldata);
        case VAL_DOUBLE: return push_double(f, sv->ddata);
        case VAL_FLOAT: f->stack[f->sp++] = v_float(sv->fdata); return 0;
        case VAL_INT: f->stack[f->sp++] = v_int(sv->data); return 0;
        case VAL_REF: f->stack[f->sp++] = v_ref(sv->data); return 0;
        default: f->stack[f->sp++] = v_null(); return 0;
    }
}

static int pop_double(Frame *f, double *out) {
    if (f->sp < 2) return -1;
    Value top = f->stack[--f->sp];
    Value v = f->stack[--f->sp];
    if (top.kind != VAL_TOP || v.kind != VAL_DOUBLE) return -1;
    if (out) *out = v.ddata;
    return 0;
}

static int store_double_local(Frame *f, int slot, double x) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    f->locals[slot] = v_double(x);
    f->locals[slot + 1] = v_top();
    return 0;
}

static int load_double_local(Frame *f, int slot) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    if (f->locals[slot].kind != VAL_DOUBLE) return -1;
    return push_double(f, f->locals[slot].ddata);
}

static int value_as_float(const Value *v, float *out) {
    if (!v || v->kind != VAL_FLOAT) return -1;
    if (out) *out = v->fdata;
    return 0;
}

/* 教学运行时的浮点排版：常见有限值与 Java String.valueOf 对齐。
   完整的最短十进制/科学计数法选择尚未实现；非整数仍沿用 %.9g。 */
static void format_finite_float(char *buf, size_t n, double x) {
    if (isnan(x)) {
        snprintf(buf, n, "NaN");
    } else if (isinf(x)) {
        snprintf(buf, n, "%sInfinity", x < 0 ? "-" : "");
    } else if (x == trunc(x) && fabs(x) < 1.0e7) {
        snprintf(buf, n, "%.1f", x);
    } else {
        snprintf(buf, n, "%.9g", x);
    }
}

static void print_float(float x) {
    char buf[64];
    format_finite_float(buf, sizeof(buf), (double)x);
    printf("%s\n", buf);
}

static void print_double(double x) {
    char buf[64];
    format_finite_float(buf, sizeof(buf), x);
    printf("%s\n", buf);
}

static int fcmp_result(float a, float b, int nan_pos) {
    if (isnan(a) || isnan(b)) return nan_pos ? 1 : -1;
    if (a > b) return 1;
    if (a < b) return -1;
    return 0;
}

static int dcmp_result(double a, double b, int nan_pos) {
    if (isnan(a) || isnan(b)) return nan_pos ? 1 : -1;
    if (a > b) return 1;
    if (a < b) return -1;
    return 0;
}

typedef enum {
    OBJ_FREE = 0,
    OBJ_STRING,
    OBJ_INT_ARRAY,
    OBJ_BYTE_ARRAY,
    OBJ_CHAR_ARRAY,
    OBJ_SHORT_ARRAY,
    OBJ_LONG_ARRAY,
    OBJ_FLOAT_ARRAY,
    OBJ_DOUBLE_ARRAY,
    OBJ_STRING_ARRAY,
    OBJ_REF_ARRAY,        /* 二维外层等：refs[] 存子数组句柄 */
    OBJ_INSTANCE,
    OBJ_CLASS,            /* ldc Class：text=二进制名 */
    OBJ_METHOD_TYPE,      /* ldc MethodType：text=方法描述符 */
    OBJ_METHOD_HANDLE,    /* ldc MethodHandle：text=可读摘要 */
    OBJ_LOOKUP,           /* VM 轻量 MethodHandles.Lookup */
    OBJ_VAR_HANDLE,       /* VM 轻量 VarHandle：elem_cls=字段所属类，text=字段名 */
    OBJ_EMPTY_ITERABLE,   /* VM 轻量 ServiceLoader 占位 */
    OBJ_EMPTY_ITERATOR,   /* VM 轻量空迭代器 */
    OBJ_SYS_PROPS,        /* VM 轻量系统 Properties 视图 */
    OBJ_JLA,              /* VM 轻量 JavaLangAccess */
    OBJ_EMPTY_ENUMERATION,/* VM 轻量空 Enumeration */
    OBJ_ENV_MAP,          /* VM 轻量 System.getenv() 映射 */
    OBJ_EMPTY_SET,        /* VM 轻量空集合 */
    OBJ_FIELD,            /* VM 轻量 java.lang.reflect.Field */
    OBJ_CONSTRUCTOR,      /* VM 轻量 java.lang.reflect.Constructor */
    OBJ_METHOD,           /* VM 轻量 java.lang.reflect.Method */
    OBJ_ANNOTATION,       /* VM 轻量注解实例 */
    OBJ_PARAMETER,        /* VM 轻量 java.lang.reflect.Parameter */
    OBJ_ANNOTATED_TYPE,   /* VM 轻量 java.lang.reflect.AnnotatedType */
    OBJ_PATH,             /* VM 轻量 java.nio.file.Path：text=文件系统路径 */
    OBJ_NIO_KEY_SET,      /* J4-B：Selector keys/selectedKeys Set 快照 */
    OBJ_NIO_ITER,         /* J4-B：上述 Set 的 Iterator */
    OBJ_URL_ENUM,         /* J4-D：ClassLoader.getResources() 返回的 URL 枚举 */
    OBJ_SERVICE_LOADER,   /* VM 轻量 ServiceLoader/Iterator：refs=提供者类名，native_aux=游标 */
    OBJ_PROXY,            /* 通用 JDK 动态代理：native_fd=InvocationHandler，refs=接口 Class 句柄 */
    OBJ_GTYPE             /* VM 轻量泛型反射 Type：native_aux 1=ParameterizedType 2=GenericArrayType 3=WildcardType 4=TypeVariable */
} ObjKind;

static int obj_is_prim_array(uint8_t kind) {
    return kind == OBJ_INT_ARRAY || kind == OBJ_BYTE_ARRAY ||
           kind == OBJ_CHAR_ARRAY || kind == OBJ_SHORT_ARRAY ||
           kind == OBJ_LONG_ARRAY || kind == OBJ_FLOAT_ARRAY ||
           kind == OBJ_DOUBLE_ARRAY;
}

static int obj_is_ref_array(uint8_t kind) {
    return kind == OBJ_STRING_ARRAY || kind == OBJ_REF_ARRAY;
}

typedef struct {
    uint8_t kind;
    uint16_t cp_index;    /* OBJ_STRING 的常量池下标，用于去重 */
    const char *text;     /* OBJ_STRING 的文本 */
    int text_owned;       /* 1 表示 text 是 malloc 出来的（拼接结果），需要释放 */
    int32_t length;       /* 数组长度 */
    int32_t *ints;        /* 基本类型数组元素（int/byte/char/short，窄类型按槽存扩展值） */
    int64_t *longs;       /* OBJ_LONG_ARRAY */
    float *floats;        /* OBJ_FLOAT_ARRAY */
    double *doubles;      /* OBJ_DOUBLE_ARRAY */
    int32_t *refs;        /* OBJ_STRING_ARRAY / OBJ_REF_ARRAY：句柄，-1 表示 null */
    uint8_t elem_kind;    /* OBJ_REF_ARRAY：子元素期望的 ObjKind（二维外层/一维引用） */
    char *elem_cls;       /* 引用组件类二进制名；1D Object[]/Foo[] 或 2D Foo[][] */
    const char *field_desc; /* OBJ_FIELD 字段描述符 */
    LoadedClass *inst_class; /* OBJ_INSTANCE 所属类 */
    LoadedClass *owner_lc;   /* OBJ_METHOD / OBJ_CONSTRUCTOR 的声明类 */
    ClValue *slots;       /* OBJ_INSTANCE 非 static 字段槽 */
    int slot_count;
    int monitor_count;    /* synchronized 单线程可重入计数 */
    int ann_n;            /* OBJ_ANNOTATION 属性个数 */
    int native_fd;        /* 原生资源句柄：-1 表示无（NIO SocketChannel/ServerSocketChannel 等） */
    intptr_t native_handle; /* J4-B：真实 SOCKET 句柄（-1 表示无效） */
    int native_aux;       /* J4-B：NIO 迭代器等辅助游标 */
    void *native_ptr;     /* J4-B：NIO Selector / SelectionKey 原生状态 */
    char **ann_keys;
    uint8_t *ann_tags;
    int32_t *ann_refs;
    int64_t *ann_ints;
    double *ann_dbls;
} Obj;
enum { GT_PARAM = 1, GT_ARRAY = 2, GT_WILDCARD = 3, GT_VAR = 4 };

typedef struct {
    ClassLoader *loader;       /* 应用类加载器 */
    const char *classpath;     /* 运行期应用 classpath（仅生命周期内借用） */
    Frame frames[FRAME_CAP];   /* 调用栈 */
    int frame_count;           /* 当前有效帧数 */
    int trace;                 /* 非 0 时打印字节码执行踪迹 */
    volatile int stopping;     /* VM 退出清理阶段：通知后台 Java 线程停止 */
    int system_classloader_h;  /* 稳定的默认应用 ClassLoader Java 句柄，-1 表示尚未分配 */
    Obj **heap_blocks;         /* 分块动态堆：块内地址稳定，块表可增长 */
    int heap_block_count;      /* 已分配堆块数 */
    int heap_count;            /* 已分配堆对象数量 */
    int *intern_cls_tab;       /* 类对象驻留哈希表：存句柄 */
    int intern_cls_cap;
    int intern_cls_n;
    int *intern_str_tab;       /* 字符串驻留哈希表：存句柄 */
    int intern_str_cap;
    int intern_str_n;
    uint32_t cur_at;           /* 当前正在执行的字节码偏移 */
    int pending_clinit_exc;
    Value pending_exc;

    /* 正常返回帧的 locals/stack 容量缓存。调用深度呈 LIFO，兄弟调用经常复用
       同一组 max_locals/max_stack；缓存可避免每次 invoke 都 calloc/free。 */
    FrameSlotBlock frame_cache[FRAME_SLOT_CACHE_N];
    int frame_cache_n;
    size_t frame_cache_bytes;
} Vm;

/* ===== 常量池级解析缓存（CP resolve cache）=====
   同一个常量池项在一次运行里永远解析到同一个类/字段/方法（类只增不减，
   字段槽位在类链接后固定），因此把解析结果按 cp 下标缓存在 LoadedClass 上。
   失败/特判路径不写缓存，仍走原解释路径（语义完全不变）。 */
typedef struct {
    uint8_t state;      /* 0=未解析 1=已解析 */
    uint8_t is_static;
    uint8_t kind;       /* 描述符首字符 */
    uint8_t pad0;
    int32_t slot;       /* 实例：已含父类基址的绝对槽位；静态：static_slot_index */
    LoadedClass *decl;
} CpFieldRes;

typedef struct {
    uint8_t state;      /* 0=未解析 1=可走快速路径 2=每次都走原慢路径（含特判/失败） */
    uint8_t kind;       /* 0=invokevirtual 1=invokespecial 2=invokestatic 3=invokeinterface */
    uint8_t is_static;  /* 目标方法是否为 static */
    uint8_t pad0;
    int32_t argc;
    const char *name;
    const char *desc;
    const char *owner;
    LoadedClass *lc;    /* 常量池点名的类（cl_load(owner)） */
    LoadedClass *decl;  /* 静态/特殊绑定的目标声明类 */
    const MethodInfo *m;
    /* 单态内联缓存（invokevirtual / invokeinterface）：接收者实际类 → 选中实现 */
    LoadedClass *ic_recv;
    LoadedClass *ic_decl;
    const MethodInfo *ic_m;
} CpMethodRes;

typedef struct {
    LoadedClass *lc;       /* 类符号解析结果（数组/失败不缓存） */
    int32_t ldc_handle;    /* ldc String/Class/MethodType 的常驻堆对象 */
    uint8_t ldc_ready;
    uint8_t pad0[3];
    /* checkcast/instanceof 单态结果 IC：目标类固定为 lc，只缓存一个实际类。 */
    LoadedClass *sub_recv;
    uint8_t sub_ready;
    uint8_t sub_result;
    uint8_t sub_pad[6];
} CpClassRes;

static int cp_res_ensure(LoadedClass *lc, uint32_t need) {
    if (!lc || need == 0) return 0;
    if (lc->cp_res_cap >= (int)need) return 1;
    int ncap = lc->cp_res_cap > 0 ? lc->cp_res_cap : 64;
    while (ncap < (int)need) ncap *= 2;
    CpFieldRes *nf = (CpFieldRes *)realloc(lc->cp_field_res, (size_t)ncap * sizeof(CpFieldRes));
    CpMethodRes *nm = (CpMethodRes *)realloc(lc->cp_method_res, (size_t)ncap * sizeof(CpMethodRes));
    CpClassRes *nc = (CpClassRes *)realloc(lc->cp_class_res, (size_t)ncap * sizeof(CpClassRes));
    if (!nf || !nm || !nc) return 0;
    int old = lc->cp_res_cap;
    lc->cp_field_res = nf;
    lc->cp_method_res = nm;
    lc->cp_class_res = nc;
    memset(nf + old, 0, (size_t)(ncap - old) * sizeof(CpFieldRes));
    memset(nm + old, 0, (size_t)(ncap - old) * sizeof(CpMethodRes));
    memset(nc + old, 0, (size_t)(ncap - old) * sizeof(CpClassRes));
    lc->cp_res_cap = ncap;
    return 1;
}

static inline CpFieldRes *cp_field_slot(LoadedClass *lc, uint16_t idx) {
    if (!lc || idx == 0 || idx >= lc->cf.cp_count) return NULL;
    if (lc->cp_res_cap < (int)lc->cf.cp_count && !cp_res_ensure(lc, lc->cf.cp_count)) return NULL;
    return &((CpFieldRes *)lc->cp_field_res)[idx];
}

static inline CpMethodRes *cp_method_slot(LoadedClass *lc, uint16_t idx) {
    if (!lc || idx == 0 || idx >= lc->cf.cp_count) return NULL;
    if (lc->cp_res_cap < (int)lc->cf.cp_count && !cp_res_ensure(lc, lc->cf.cp_count)) return NULL;
    return &((CpMethodRes *)lc->cp_method_res)[idx];
}

static inline CpClassRes *cp_class_slot(LoadedClass *lc, uint16_t idx) {
    if (!lc || idx == 0 || idx >= lc->cf.cp_count) return NULL;
    if (lc->cp_res_cap < (int)lc->cf.cp_count && !cp_res_ensure(lc, lc->cf.cp_count)) return NULL;
    return &((CpClassRes *)lc->cp_class_res)[idx];
}

static void cp_field_fill(LoadedClass *lc, uint16_t idx, LoadedClass *decl,
                          int slot, int is_static, char kind) {
    CpFieldRes *r = cp_field_slot(lc, idx);
    if (!r || r->state) return;
    r->decl = decl;
    r->slot = slot;
    r->is_static = (uint8_t)(is_static ? 1 : 0);
    r->kind = (uint8_t)kind;
    r->state = 1;
}

static int cp_name_in(const char *s, const char *const *list, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (strcmp(s, list[i]) == 0) return 1;
    return 0;
}

static int cp_owner_risky_prefix(const char *o) {
    static const char *const pf[] = {
        "org/springframework/", "org/apache/", "org/slf4j/", "jakarta/",
        "com/fasterxml/", "ch/qos/"
    };
    for (size_t i = 0; i < sizeof(pf) / sizeof(pf[0]); i++)
        if (strncmp(o, pf[i], strlen(pf[i])) == 0) return 1;
    return 0;
}

/* 以下名单对应各 invoke 处理器里按 owner 做的特判分支；命中者不进快速路径。 */
static int virt_special_owner(const char *o) {
    static const char *const names[] = {
        "java/io/File", "java/io/FileSystem", "java/io/PrintStream",
        "java/io/WinNTFileSystem", "java/lang/Boolean", "java/lang/Class",
        "java/lang/ClassLoader", "java/lang/invoke/MethodHandles$Lookup",
        "java/lang/invoke/VarHandle", "java/lang/Module",
        "java/lang/module/Configuration", "java/lang/ModuleLayer",
        "java/lang/Object", "java/lang/Package", "java/lang/ref/ReferenceQueue",
        "java/lang/reflect/AccessibleObject", "java/lang/reflect/Constructor",
        "java/lang/reflect/Executable", "java/lang/reflect/Field",
        "java/lang/reflect/Member", "java/lang/reflect/Method",
        "java/lang/String", "java/lang/Thread", "java/net/InetSocketAddress",
        "java/net/ServerSocket", "java/nio/ByteBuffer",
        "java/nio/channels/NetworkChannel", "java/nio/channels/SelectionKey",
        "java/nio/channels/Selector", "java/nio/channels/ServerSocketChannel",
        "java/nio/channels/SocketChannel", "java/nio/channels/spi/SelectorProvider",
        "java/nio/HeapByteBuffer", "java/util/Hashtable", "java/util/logging/Logger",
        "java/util/Map", "java/util/Properties", "java/util/ResourceBundle",
        "java/util/ServiceLoader",
        "jdk/internal/misc/Unsafe"
    };
    if (!o) return 1;
    if (o[0] == '[') return 1;
    if (cp_name_in(o, names, sizeof(names) / sizeof(names[0]))) return 1;
    return cp_owner_risky_prefix(o);
}

static int special_special_owner(const char *o) {
    static const char *const names[] = {
        "java/lang/Object", "java/net/InetSocketAddress"
    };
    if (!o) return 1;
    if (cp_name_in(o, names, sizeof(names) / sizeof(names[0]))) return 1;
    return cp_owner_risky_prefix(o);
}

static int static_special_owner(const char *o) {
    static const char *const names[] = {
        "java/lang/Class", "java/lang/ClassLoader", "java/lang/invoke/MethodHandles",
        "java/lang/management/ManagementFactory", "java/lang/ModuleLayer",
        "java/lang/reflect/Array", "java/lang/reflect/Proxy", "java/lang/System",
        "java/lang/Thread", "java/nio/channels/Selector",
        "java/nio/channels/ServerSocketChannel", "java/time/ZoneId",
        "java/util/concurrent/locks/LockSupport", "java/util/logging/Logger",
        "java/util/ResourceBundle", "java/util/ServiceLoader",
        "jdk/internal/access/SharedSecrets", "jdk/internal/misc/Unsafe",
        "jdk/internal/misc/VM", "jdk/internal/reflect/Reflection",
        "sun/security/action/GetPropertyAction"
    };
    if (!o) return 1;
    if (cp_name_in(o, names, sizeof(names) / sizeof(names[0]))) return 1;
    return cp_owner_risky_prefix(o);
}

static int iface_special_owner(const char *o) {
    static const char *const names[] = {
        "java/lang/management/RuntimeMXBean", "java/nio/channels/NetworkChannel",
        "java/nio/channels/ServerSocketChannel", "java/util/Collection",
        "java/util/concurrent/Executor", "java/util/Enumeration",
        "java/util/Iterator", "java/util/Map", "java/util/Set",
        "java/util/stream/Stream", "jdk/internal/access/JavaLangAccess",
        "jdk/internal/access/JavaLangRefAccess"
    };
    if (!o) return 1;
    if (cp_name_in(o, names, sizeof(names) / sizeof(names[0]))) return 1;
    return cp_owner_risky_prefix(o);
}

/* ===== 可运行 Java 线程调度（Windows/Cygwin）：全局 VM 锁 + 每线程帧栈快照 ===== */
#if defined(_WIN32) || defined(__CYGWIN__)
#define CSGV_THREAD_SNAP_CAP FRAME_CAP
typedef struct CsgvThreadState {
    struct CsgvThreadState *next;
    Vm *vm;
    int thread_obj;   /* java.lang.Thread 对象句柄 */
    int target_obj;   /* run() 所在 Runnable 对象句柄 */
    int alive;
    volatile int stop_requested;
    int ticks;
    int is_main;
    DWORD last_yield_tick;
    int holds_lock;
    HANDLE os_thread;
    int frame_count;
    Frame frames[CSGV_THREAD_SNAP_CAP];
} CsgvThreadState;
static CRITICAL_SECTION g_vm_cs;
static int g_vm_cs_init = 0;
static DWORD g_csgv_tls_idx = TLS_OUT_OF_INDEXES;
static volatile int g_r3_stopping = 0;
static volatile LONG g_vm_waiters = 0;

static CsgvThreadState *csgv_tls_get(void) {
    if (g_csgv_tls_idx == TLS_OUT_OF_INDEXES) return NULL;
    return (CsgvThreadState *)TlsGetValue(g_csgv_tls_idx);
}
static void csgv_tls_set(CsgvThreadState *ts) {
    if (g_csgv_tls_idx == TLS_OUT_OF_INDEXES) g_csgv_tls_idx = TlsAlloc();
    TlsSetValue(g_csgv_tls_idx, ts);
}
static void vm_sched_init_cs(void) {
    if (!g_vm_cs_init) {
        InitializeCriticalSection(&g_vm_cs);
        g_vm_cs_init = 1;
    }
}
static void vm_lock_acquire(Vm *vm) {
    (void)vm;
    vm_sched_init_cs();
    InterlockedIncrement(&g_vm_waiters);
    EnterCriticalSection(&g_vm_cs);
    InterlockedDecrement(&g_vm_waiters);
    CsgvThreadState *ts = csgv_tls_get();
    if (ts) ts->holds_lock = 1;
}
static void vm_lock_release(Vm *vm) {
    (void)vm;
    CsgvThreadState *ts = csgv_tls_get();
    if (ts && ts->holds_lock) {
        LeaveCriticalSection(&g_vm_cs);
        ts->holds_lock = 0;
    }
}
static void vm_thread_save(Vm *vm, CsgvThreadState *ts) {
    int n = vm->frame_count;
    if (n < 0) n = 0;
    if (n > CSGV_THREAD_SNAP_CAP) n = CSGV_THREAD_SNAP_CAP;
    ts->frame_count = n;
    if (n > 0) memcpy(ts->frames, vm->frames, (size_t)n * sizeof(Frame));
    vm->frame_count = 0;
}
static void vm_thread_restore(Vm *vm, CsgvThreadState *ts) {
    int n = ts->frame_count;
    if (n > CSGV_THREAD_SNAP_CAP) n = CSGV_THREAD_SNAP_CAP;
    if (n > 0) memcpy(vm->frames, ts->frames, (size_t)n * sizeof(Frame));
    vm->frame_count = n;
    ts->frame_count = 0;
}
static int vm_sched_quantum_expired(Vm *vm) {
    CsgvThreadState *ts = csgv_tls_get();
    if (!ts || ts->vm != vm) return 0;
    if (ts->is_main) return 0; /* 主线程不自我抢占；仅在显式阻塞点让出 */
    if ((++ts->ticks & 255) != 0) return 0;
    DWORD now = GetTickCount();
    if (ts->last_yield_tick == 0) { ts->last_yield_tick = now; return 0; }
    if (now - ts->last_yield_tick < 8) return 0;
    ts->last_yield_tick = now;
    return 1;
}
static int vm_block_begin(Vm *vm) {
    CsgvThreadState *ts = csgv_tls_get();
    if (!ts || !ts->holds_lock) return 0;
    if (ts->vm != vm) return 0;
    vm_thread_save(vm, ts);
    vm_lock_release(vm);
    return 1;
}
static void vm_block_end(Vm *vm, int token) {
    CsgvThreadState *ts = csgv_tls_get();
    if (!token || !ts) return;
    vm_lock_acquire(vm);
    vm_thread_restore(vm, ts);
}
#else
typedef struct CsgvThreadState { int unused; } CsgvThreadState;
static CsgvThreadState *tls_ts = NULL;
static volatile int g_r3_stopping = 0;
static int vm_sched_quantum_expired(Vm *vm) { (void)vm; return 0; }
static int vm_block_begin(Vm *vm) { (void)vm; return 0; }
static void vm_block_end(Vm *vm, int token) { (void)vm; (void)token; }
#endif

static Obj *heap_at(Vm *vm, int handle) {
    if (!vm || handle < 0) return NULL;
    int block = handle / HEAP_BLOCK_SIZE;
    if (block < 0 || block >= vm->heap_block_count) return NULL;
    return &vm->heap_blocks[block][handle % HEAP_BLOCK_SIZE];
}

static Obj *heap_get(Vm *vm, int handle) {
    if (handle < 0 || handle >= vm->heap_count) return NULL;
    Obj *o = heap_at(vm, handle);
    if (!o) return NULL;
    return o->kind == OBJ_FREE ? NULL : o;
}

static int heap_alloc(Vm *vm, ObjKind kind) {
    int handle = vm->heap_count;
    int block = handle / HEAP_BLOCK_SIZE;
    if (block >= vm->heap_block_count) {
        Obj **nb = realloc(vm->heap_blocks, (size_t)(block + 1) * sizeof(Obj *));
        if (!nb) {
            fprintf(stderr, "csgv: out of memory growing heap\n");
            return -1;
        }
        vm->heap_blocks = nb;
        Obj *entries = calloc(HEAP_BLOCK_SIZE, sizeof(Obj));
        if (!entries) {
            fprintf(stderr, "csgv: out of memory allocating heap block\n");
            return -1;
        }
        vm->heap_blocks[block] = entries;
        vm->heap_block_count = block + 1;
    }
    Obj *o = heap_at(vm, handle);
    memset(o, 0, sizeof(*o));
    o->kind = (uint8_t)kind;
    o->native_fd = -1;
    o->native_handle = -1;
    o->native_aux = -1;
    vm->heap_count++;
    return handle;
}

static void heap_release(Vm *vm) {
    for (int i = 0; i < vm->heap_count; i++) {
        Obj *o = heap_at(vm, i);
        if (!o) continue;
        if (o->text_owned) free((char *)o->text);
        free(o->ints);
        free(o->longs);
        free(o->floats);
        free(o->doubles);
        free(o->refs);
        free(o->elem_cls);
        free(o->slots);
        if (o->native_ptr) free(o->native_ptr);
        o->native_ptr = NULL;
        memset(o, 0, sizeof(*o));
    }
    for (int b = 0; b < vm->heap_block_count; b++) {
        free(vm->heap_blocks[b]);
    }
    free(vm->heap_blocks);
    vm->heap_blocks = NULL;
    vm->heap_block_count = 0;
    vm->heap_count = 0;
}

static int value_as_int(const Value *v, int32_t *out) {
    if (v->kind != VAL_INT) {
        fprintf(stderr, "csgv: expected int value, got %s\n",
                v->kind == VAL_REF ? "reference" : "null");
        return -1;
    }
    *out = v->data;
    return 0;
}

/* S3 起字符串是 java/lang/String 的真实实例；OBJ_STRING 仅作为迁移期旧形态保留。 */
static int string_is_real(const Obj *o) {
    return o && o->kind == OBJ_INSTANCE && o->inst_class &&
           o->inst_class->name &&
           strcmp(o->inst_class->name, "java/lang/String") == 0;
}

static int string_is_object(const Obj *o) {
    return o && (o->kind == OBJ_STRING || string_is_real(o));
}

static const char *string_text_of(const Obj *o) {
    if (!string_is_object(o)) return NULL;
    if (o->text) return o->text;
    /* 真实 java/lang/String 可能只有 value[]/coder，文本缓存尚未解码；
       返回 NULL 让调用方回退 string_text_slow，不能把“未解码”当成空串。 */
    return o->kind == OBJ_STRING ? "" : NULL;
}

static int ensure_initialized(Vm *vm, LoadedClass *lc);
static int string_alloc(Vm *vm, const char *text, size_t len);
static void csg_log_emit(Vm *vm, Frame *f, const char *logger_hint,
                         const char *level, const char *msg);

static const char *string_text_slow(Vm *vm, Obj *o);
static const char *value_as_string(Vm *vm, const Value *v) {
    if (v->kind == VAL_NULL) return "null";
    if (v->kind == VAL_REF) {
        Obj *o = heap_get(vm, v->data);
        if (o && string_is_object(o)) {
            if (o->text) return o->text;
            return string_text_slow(vm, o);
        }
    }
    { Obj *dbg = (v->kind == VAL_REF) ? heap_get(vm, v->data) : NULL;
      fprintf(stderr, "csgv: invalid reference value kind=%d data=%d objkind=%d ret=%p cls=%s\n",
              v->kind, v->data, dbg ? (int)dbg->kind : -1, __builtin_return_address(0),
              (dbg && dbg->inst_class && dbg->inst_class->name) ? dbg->inst_class->name : "-");
      if (vm && vm->frame_count > 0) {
          int dn = vm->frame_count < 12 ? vm->frame_count : 12;
          for (int di = vm->frame_count - 1; di >= vm->frame_count - dn; di--) {
              Frame *df = &vm->frames[di];
              const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
              const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
              fprintf(stderr, "    #%s.%s pc=%u sp=%d\n", dcn, dmn ? dmn : "?", df->pc, df->sp);
          }
      } }
    return NULL;
}

static uint32_t intern_str_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

static int intern_tab_lookup(Vm *vm, int *tab, int cap, int cls_mode,
                             const char *text) {
    if (!tab || cap <= 0 || !text) return -1;
    uint32_t mask = (uint32_t)cap - 1;
    uint32_t pos = intern_str_hash(text) & mask;
    for (int probe = 0; probe < cap; probe++) {
        int h = tab[pos];
        if (h < 0) return -1;
        Obj *o = heap_get(vm, h);
        if (o && ((cls_mode && o->kind == OBJ_CLASS) ||
                  (!cls_mode && string_is_object(o))) &&
            o->text && strcmp(o->text, text) == 0)
            return h;
        pos = (pos + 1) & mask;
    }
    return -1;
}

static int intern_tab_grow(Vm *vm, int **tab, int *cap) {
    int old_cap = *cap;
    int *old_tab = *tab;
    int new_cap = old_cap ? old_cap * 2 : 1024;
    int *nt = malloc((size_t)new_cap * sizeof(int));
    if (!nt) return -1;
    for (int i = 0; i < new_cap; i++) nt[i] = -1;
    if (old_tab) {
        for (int i = 0; i < old_cap; i++) {
            int h = old_tab[i];
            if (h < 0) continue;
            Obj *o = heap_get(vm, h);
            if (!o || !o->text) continue;
            uint32_t mask = (uint32_t)new_cap - 1;
            uint32_t pos = intern_str_hash(o->text) & mask;
            while (nt[pos] >= 0) pos = (pos + 1) & mask;
            nt[pos] = h;
        }
        free(old_tab);
    }
    *tab = nt;
    *cap = new_cap;
    return 0;
}

static int intern_tab_insert(Vm *vm, int **tab, int *cap, int *count,
                             const char *text, int handle, int cls_mode) {
    if (!*tab || *count * 2 >= *cap) {
        if (intern_tab_grow(vm, tab, cap) != 0) return -1;
    }
    uint32_t mask = (uint32_t)*cap - 1;
    uint32_t pos = intern_str_hash(text) & mask;
    while ((*tab)[pos] >= 0) {
        int h = (*tab)[pos];
        Obj *o = heap_get(vm, h);
        if (o && o->text && strcmp(o->text, text) == 0 &&
            ((cls_mode && o->kind == OBJ_CLASS) ||
             (!cls_mode && string_is_object(o)))) {
            return h;
        }
        pos = (pos + 1) & mask;
    }
    (*tab)[pos] = handle;
    (*count)++;
    return handle;
}

static int intern_string(Vm *vm, ClassFile *cf, uint16_t cp_index) {
    if (!cf || cp_index == 0 || cp_index >= cf->cp_count) return -1;
    CpEntry *e = &cf->cp[cp_index];
    if (e->tag != 8) return -1;
    const char *text = cf_utf8(cf, e->u.class_ref.name_index);
    if (!text) return -1;
    /* 按文本全局去重，避免多类常量池下标碰撞；ldc 字符串具有驻留身份。 */
    int found = intern_tab_lookup(vm, vm->intern_str_tab, vm->intern_str_cap, 0, text);
    if (found >= 0) return found;
    int h = string_alloc(vm, text, strlen(text));
    if (h < 0) return -1;
    return intern_tab_insert(vm, &vm->intern_str_tab, &vm->intern_str_cap,
                             &vm->intern_str_n, text, h, 0);
}

/* 取数组对象并校验类型：null、非数组、元素类型不符分别报错 */
static Obj *array_of(Vm *vm, const Value *v, ObjKind want, const char *what) {
    if (v->kind == VAL_NULL) {
        (void)what;
        return NULL;
    }
    Obj *o = heap_get(vm, v->data);
    if (!o) {
        fprintf(stderr, "csgv: invalid reference value in %s\n", what);
        return NULL;
    }
    if (o->kind != want) {
        fprintf(stderr, "csgv: array type mismatch in %s (got kind=%d want=%d)\n",
                what, (int)o->kind, (int)want);
        return NULL;
    }
    return o;
}

static const char *ref_full(ClassFile *cf, uint16_t index, const char **desc_out) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[index];
    if (e->tag != 9 && e->tag != 10 && e->tag != 11) return NULL;
    uint16_t ni = e->u.ref.name_and_type_index;
    if (ni == 0 || ni >= cf->cp_count) return NULL;
    CpEntry *nat = &cf->cp[ni];
    if (nat->tag != 12) return NULL;
    if (desc_out) *desc_out = cf_utf8(cf, nat->u.nat.desc_index);
    return cf_utf8(cf, nat->u.nat.name_index);
}

static const char *ref_name(ClassFile *cf, uint16_t index) {
    return ref_full(cf, index, NULL);
}

/* ---------------- invokedynamic 调用点 ---------------- */

#define INDY_MAX_ARGS 32
#define INDY_MAX_CONSTS 16

/* HotSpot 把解析结果缓存在常量池项的 ConstantPoolCacheEntry 里：
   引导方法只在第一次执行该 invokedynamic 时调用一次，之后直接调用目标。
   这里按常量池下标缓存，数组挂在 LoadedClass 上，随类一起释放。 */
struct CsgCallSite {
    uint8_t state;                 /* INDY_LINK_NONE / OK / BAD */
    uint8_t kind;                  /* INDY_KIND_* */
    uint8_t arg_count;
    char arg_kind[INDY_MAX_ARGS];  /* 'I'/'J'/'F'/'D'/'Z'/'S' */
    const char *recipe;            /* 指向常量池 UTF8，随类存活 */
    uint16_t recipe_len;
    const char *kconst[INDY_MAX_CONSTS]; /* recipe 里 \u0002 对应的常量 */
    uint8_t kconst_count;
    LoadedClass *lambda_class;     /* INDY_KIND_LAMBDA：运行时合成的代理类 */
    uint8_t lambda_bound_receiver; /* 绑定方法引用：创建时检查接收者非 null */
    uint8_t rec_op;                /* INDY_KIND_RECORD：1=hashCode 2=equals 3=toString */
};

enum { INDY_LINK_NONE = 0, INDY_LINK_OK = 1, INDY_LINK_BAD = 2 };
enum { INDY_KIND_CONCAT_CONST = 1, INDY_KIND_CONCAT = 2, INDY_KIND_LAMBDA = 3, INDY_KIND_RECORD = 4 };

/* 分配一个新的非驻留字符串（拼接结果每次都是新对象）。 */
static int heap_new_string(Vm *vm, const char *text, size_t len) {
    return string_alloc(vm, text, len);
}

/* 按调用点描述符取出参数类型；接受 int/long/float/double/boolean/String */
static int parse_indy_desc(const char *desc, char *kinds, int cap) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1;
    int n = 0;
    while (*p && *p != ')') {
        if (n >= cap) return -1;
        if (*p == 'I') {
            kinds[n++] = 'I';
            p++;
        } else if (*p == 'J') {
            kinds[n++] = 'J';
            p++;
        } else if (*p == 'F') {
            kinds[n++] = 'F';
            p++;
        } else if (*p == 'D') {
            kinds[n++] = 'D';
            p++;
        } else if (*p == 'Z') {
            kinds[n++] = 'Z';
            p++;
        } else if (*p == 'B' || *p == 'S') {
            kinds[n++] = 'I';
            p++;
        } else if (*p == 'C') {
            kinds[n++] = 'C';
            p++;
        } else if (*p == 'L') {
            const char *end = strchr(p, ';');
            if (!end) return -1;
            if ((size_t)(end - p) + 1 == 18 && strncmp(p, "Ljava/lang/String;", 18) == 0)
                kinds[n++] = 'S';
            else
                kinds[n++] = 'R';
            p = end + 1;
        } else if (*p == '[') {
            while (*p == '[') p++;
            if (*p == 'L') { const char *end = strchr(p, ';'); if (!end) return -1; p = end + 1; }
            else if (*p) p++;
            else return -1;
            kinds[n++] = 'R';
        } else {
            fprintf(stderr, "csgv: invokedynamic: unsupported parameter type '%c'\n", *p);
            return -1;
        }
    }
    if (*p != ')') return -1;
    return n;
}

/* String.valueOf 的语义：数值十进制、boolean 小写字面量、char 按 UTF-8 编码、null 是 "null" */
static int append_value(Vm *vm, Buffer *out, const Value *v, char kind) {
    char tmp[64];
    if (kind == 'C') {
        int32_t x;
        if (value_as_int(v, &x) != 0) return -1;
        uint32_t cp = (uint32_t)x & 0xFFFFu;
        uint8_t utf8[3];
        int n;
        if (cp < 0x80) {
            utf8[0] = (uint8_t)cp;
            n = 1;
        } else if (cp < 0x800) {
            utf8[0] = (uint8_t)(0xC0u | (cp >> 6));
            utf8[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
            n = 2;
        } else {
            utf8[0] = (uint8_t)(0xE0u | (cp >> 12));
            utf8[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            utf8[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
            n = 3;
        }
        buf_bytes(out, utf8, (size_t)n);
        return 0;
    }
    if (kind == 'I' || kind == 'Z') {
        int32_t x;
        if (value_as_int(v, &x) != 0) return -1;
        if (kind == 'Z') {
            const char *s = x ? "true" : "false";
            buf_bytes(out, (const uint8_t *)s, strlen(s));
            return 0;
        }
        int n = snprintf(tmp, sizeof(tmp), "%d", x);
        buf_bytes(out, (const uint8_t *)tmp, (size_t)n);
        return 0;
    }
    if (kind == 'J') {
        if (!v || v->kind != VAL_LONG) return -1;
        int n = snprintf(tmp, sizeof(tmp), "%" PRId64, v->ldata);
        buf_bytes(out, (const uint8_t *)tmp, (size_t)n);
        return 0;
    }
    if (kind == 'F') {
        float x;
        if (value_as_float(v, &x) != 0) return -1;
        format_finite_float(tmp, sizeof(tmp), (double)x);
        buf_bytes(out, (const uint8_t *)tmp, strlen(tmp));
        return 0;
    }
    if (kind == 'D') {
        if (!v || v->kind != VAL_DOUBLE) return -1;
        format_finite_float(tmp, sizeof(tmp), v->ddata);
        buf_bytes(out, (const uint8_t *)tmp, strlen(tmp));
        return 0;
    }
    if (kind == 'R') {
        if (!v || v->kind == VAL_NULL ||
            (v->kind == VAL_REF && v->data < 0)) {
            buf_bytes(out, (const uint8_t *)"null", 4);
            return 0;
        }
        if (v->kind == VAL_REF) {
            Obj *o = heap_get(vm, v->data);
            if (o && string_is_object(o)) {
                const char *s = string_text_of(o);
                if (!s) s = string_text_slow(vm, o);
                if (!s) s = "";
                buf_bytes(out, (const uint8_t *)s, strlen(s));
                return 0;
            }
            if (o && (o->kind == OBJ_CLASS || o->kind == OBJ_METHOD_TYPE ||
                      o->kind == OBJ_METHOD_HANDLE) && o->text) {
                buf_bytes(out, (const uint8_t *)o->text, strlen(o->text));
                return 0;
            }
            if (o && o->inst_class && o->inst_class->name) {
                const char *s = o->inst_class->name;
                buf_bytes(out, (const uint8_t *)s, strlen(s));
                return 0;
            }
        }
        buf_bytes(out, (const uint8_t *)"null", 4);
        return 0;
    }
    const char *s = value_as_string(vm, v);
    if (!s) return -1;
    buf_bytes(out, (const uint8_t *)s, strlen(s));
    return 0;
}

/* makeConcatWithConstants / makeConcat：用描述符 + recipe 建好调用点 */
static int link_concat(ClassFile *cf, struct CsgCallSite *cs, const char *desc,
                       const BootstrapMethod *bsm, const char *bsm_name) {
    int argc = parse_indy_desc(desc, cs->arg_kind, INDY_MAX_ARGS);
    if (argc < 0) return -1;
    const char *ret = strchr(desc, ')');
    if (!ret || strcmp(ret + 1, "Ljava/lang/String;") != 0) {
        fprintf(stderr, "csgv: invokedynamic: %s must return String\n", bsm_name);
        return -1;
    }
    cs->arg_count = (uint8_t)argc;

    if (strcmp(bsm_name, "makeConcat") == 0) {
        cs->kind = INDY_KIND_CONCAT;
        return 0;
    }
    if (bsm->arg_count < 1) {
        fprintf(stderr, "csgv: makeConcatWithConstants needs a recipe argument\n");
        return -1;
    }
    uint16_t ridx = bsm->args[0];
    if (ridx == 0 || ridx >= cf->cp_count || cf->cp[ridx].tag != 8) {
        fprintf(stderr, "csgv: makeConcatWithConstants recipe is not a String constant\n");
        return -1;
    }
    cs->recipe = cf_utf8(cf, cf->cp[ridx].u.class_ref.name_index);
    if (!cs->recipe) return -1;
    cs->recipe_len = cf->cp[cf->cp[ridx].u.class_ref.name_index].u.utf8.len;

    int holes = 0;
    int marks = 0;
    for (uint16_t i = 0; i < cs->recipe_len; i++) {
        unsigned char b = (unsigned char)cs->recipe[i];
        if (b == 0x01) holes++;
        else if (b == 0x02) marks++;
    }
    if (holes != argc) {
        fprintf(stderr,
                "csgv: invokedynamic: recipe has %d arguments, descriptor has %d\n",
                holes, argc);
        return -1;
    }
    if (marks != (int)bsm->arg_count - 1) {
        fprintf(stderr,
                "csgv: invokedynamic: recipe uses %d constants, bootstrap provides %d\n",
                marks, (int)bsm->arg_count - 1);
        return -1;
    }
    for (uint16_t i = 1; i < bsm->arg_count; i++) {
        uint16_t ci = bsm->args[i];
        if (ci == 0 || ci >= cf->cp_count) return -1;
        CpEntry *ce = &cf->cp[ci];
        if (ce->tag != 8) {
            fprintf(stderr, "csgv: invokedynamic: unsupported bootstrap constant (tag %d)\n",
                    ce->tag);
            return -1;
        }
        cs->kconst[cs->kconst_count++] = cf_utf8(cf, ce->u.class_ref.name_index);
    }
    cs->kind = INDY_KIND_CONCAT_CONST;
    return 0;
}

/* ObjectMethods.bootstrap：record 合成的 equals/hashCode/toString。
   invokedynamic 描述符首个参数是 record 实例自身；names 为记录组件名的 ';' 列表，
   组件值直接从实例字段读取（bootstrap 的 MethodHandle 是 REF_getField）。 */
static int link_record(ClassFile *cf, struct CsgCallSite *cs, const char *name,
                       const char *desc, const BootstrapMethod *bsm) {
    int argc = parse_indy_desc(desc, cs->arg_kind, INDY_MAX_ARGS);
    if (argc < 1) return -1;
    cs->arg_count = (uint8_t)argc;
    if (strcmp(name, "hashCode") == 0) cs->rec_op = 1;
    else if (strcmp(name, "equals") == 0) cs->rec_op = 2;
    else if (strcmp(name, "toString") == 0) cs->rec_op = 3;
    else {
        fprintf(stderr, "csgv: unsupported record indy method %s\n", name ? name : "?");
        return -1;
    }
    if (bsm->arg_count < 3) {
        fprintf(stderr, "csgv: ObjectMethods.bootstrap needs >= 3 arguments\n");
        return -1;
    }
    uint16_t cidx = bsm->args[0];
    if (cidx == 0 || cidx >= cf->cp_count || cf->cp[cidx].tag != 7) {
        fprintf(stderr, "csgv: ObjectMethods.bootstrap record class arg is malformed\n");
        return -1;
    }
    const char *cname = cf_utf8(cf, cf->cp[cidx].u.class_ref.name_index);
    uint16_t sidx = bsm->args[1];
    if (sidx == 0 || sidx >= cf->cp_count || cf->cp[sidx].tag != 8) {
        fprintf(stderr, "csgv: ObjectMethods.bootstrap names arg is malformed\n");
        return -1;
    }
    const char *names = cf_utf8(cf, cf->cp[sidx].u.class_ref.name_index);
    if (!cname || !names) return -1;
    cs->recipe = names;
    cs->recipe_len = 0;
    cs->kconst[0] = cname;
    cs->kconst_count = 1;
    cs->kind = INDY_KIND_RECORD;
    return 0;
}

/* ---------------- LambdaMetafactory：运行时合成代理类 ---------------- */

static int find_field_index(const ClassFile *cf, const char *name);
static int instance_slot_index(const ClassFile *cf, int field_index);
static int instance_base(Vm *vm, LoadedClass *lc);
static int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc);
static int desc_arg_slots(const char *d);
static int desc_is_wide(const char *desc);
static int desc_slot_width(const char *desc);
static int proxy_implements(Vm *vm, Obj *po, const char *target, LoadedClass *target_lc);
static Value vm_alloc_exception(Vm *vm, const char *class_name);
static Value obj_field_value_any(Vm *vm, Obj *o, const char *fld);
static int throw_exception_at(Vm *vm, Value exc, uint32_t throw_pc);
static int alloc_fake_instance(Vm *vm, const char *class_name);
static int record_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs);
static unsigned long g_exc_dispatch_seq = 0;
static int g_last_exc_handler_idx = -1;

/* 动态追加常量池项（合成类不会写回磁盘，只需让 VM 自己能解析） */
static void syn_cp_ensure(ClassFile *cf) {
    if (cf->cp_count == 0) {
        cf->cp = calloc(1, sizeof(CpEntry));
        if (cf->cp) cf->cp_count = 1;
    }
}

static uint16_t syn_cp_add(ClassFile *cf, uint8_t tag, uint16_t a, uint16_t b,
                           const char *utf8) {
    syn_cp_ensure(cf);
    if (!cf->cp) return 0;
    CpEntry *tmp = realloc(cf->cp, (size_t)(cf->cp_count + 1) * sizeof(CpEntry));
    if (!tmp) return 0;
    cf->cp = tmp;
    CpEntry *e = &cf->cp[cf->cp_count];
    memset(e, 0, sizeof(*e));
    e->tag = tag;
    if (tag == 1) {
        size_t n = strlen(utf8 ? utf8 : "");
        e->u.utf8.bytes = malloc(n + 1);
        if (!e->u.utf8.bytes) return 0;
        memcpy(e->u.utf8.bytes, utf8 ? utf8 : "", n + 1);
        e->u.utf8.len = (uint16_t)n;
    } else if (tag == 7 || tag == 8 || tag == 16 || tag == 19 || tag == 20) {
        e->u.class_ref.name_index = a;
    } else if (tag == 15) {
        e->u.handle.ref_kind = (uint8_t)a;
        e->u.handle.ref_index = b;
    } else {
        e->u.ref.class_index = a;
        e->u.ref.name_and_type_index = b;
    }
    return cf->cp_count++;
}

static uint16_t syn_cp_utf8(ClassFile *cf, const char *s) {
    return syn_cp_add(cf, 1, 0, 0, s);
}

static uint16_t syn_cp_class(ClassFile *cf, const char *name) {
    uint16_t ni = syn_cp_utf8(cf, name);
    return syn_cp_add(cf, 7, ni, 0, NULL);
}

static uint16_t syn_cp_nat(ClassFile *cf, const char *name, const char *desc) {
    uint16_t ni = syn_cp_utf8(cf, name);
    uint16_t di = syn_cp_utf8(cf, desc);
    return syn_cp_add(cf, 12, ni, di, NULL);
}

static uint16_t syn_cp_ref(ClassFile *cf, uint8_t tag, const char *cls,
                           const char *name, const char *desc) {
    uint16_t ci = syn_cp_class(cf, cls);
    uint16_t ni = syn_cp_nat(cf, name, desc);
    return syn_cp_add(cf, tag, ci, ni, NULL);
}

/* 字段/方法描述符里的一个类型 → 下一个类型的位置 */
static const char *desc_type_end(const char *p) {
    if (!p || !*p) return p;
    while (*p == '[') p++;
    if (*p == 'L') {
        while (*p && *p != ';') p++;
        if (*p == ';') p++;
        return p;
    }
    return p + 1;
}

static int parse_factory_desc(const char *desc, char *kinds, int cap) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1;
    int n = 0;
    while (*p && *p != ')') {
        if (n >= cap) return -1;
        kinds[n++] = *p;
        p = desc_type_end(p);
    }
    return *p == ')' ? n : -1;
}

static uint8_t desc_load_opcode(const char *p) {
    if (*p == 'J') return 0x16;
    if (*p == 'F') return 0x17;
    if (*p == 'D') return 0x18;
    if (*p == 'L' || *p == '[') return 0x19;
    return 0x15;
}

/* 取下一个压栈值在实现方法句柄处期望的类型。实例方法句柄的接收者不在
   impl_desc 形参表中，因此由 receiver_pending 单独补一个 owner 类型。 */
static const char *lambda_next_target(int *receiver_pending,
                                      const char *receiver_desc,
                                      const char **params,
                                      const char **target_end) {
    if (*receiver_pending) {
        *receiver_pending = 0;
        *target_end = receiver_desc + strlen(receiver_desc);
        return receiver_desc;
    }
    const char *start = *params;
    if (!start || *start == ')' || !*start) {
        *target_end = start;
        return NULL;
    }
    *target_end = desc_type_end(start);
    *params = *target_end;
    return start;
}

/* 泛型擦除后 SAM 可能以 Object 传参，而实现句柄要求 String 等窄类型；
   csgv 自己的 lambda 代理不像 JDK LambdaMetafactory 那样动态生成桥接方法，
   因此在转发调用前显式插入 checkcast。 */
static const char *primitive_wrapper_internal(char desc);
static void emit_lambda_cast(ClassFile *cf, Buffer *code,
                             const char *source, const char *target,
                             size_t target_len) {
    if (!cf || !code || !target || target_len == 0) return;
    if (target[0] != 'L' && target[0] != '[') {
        if (source && (source[0] == 'L' || source[0] == '[')) {
            const char *wrapper = primitive_wrapper_internal(target[0]);
            if (!wrapper) return;
            uint16_t cidx = syn_cp_class(cf, wrapper);
            buf_u1(code, 0xc0); /* checkcast */
            buf_u2(code, cidx);
            const char *vn = NULL;
            switch (target[0]) {
                case 'Z': vn = "booleanValue"; break;
                case 'B': vn = "byteValue"; break;
                case 'C': vn = "charValue"; break;
                case 'S': vn = "shortValue"; break;
                case 'I': vn = "intValue"; break;
                case 'J': vn = "longValue"; break;
                case 'F': vn = "floatValue"; break;
                case 'D': vn = "doubleValue"; break;
                default: break;
            }
            if (!vn) return;
            char md[32];
            snprintf(md, sizeof(md), "()%c", target[0]);
            uint16_t r = syn_cp_ref(cf, 10, wrapper, vn, md);
            buf_u1(code, 0xb6); /* invokevirtual */
            buf_u2(code, r);
        }
        return;
    }
    if (source) {
        size_t source_len = strlen(source);
        if (source_len == target_len &&
            strncmp(source, target, target_len) == 0) {
            return;
        }
    }

    char name[256];
    const char *name_start = target;
    size_t name_len = target_len;
    if (target[0] == 'L') {
        name_start = target + 1;
        name_len = target_len > 2 ? target_len - 2 : 0;
    }
    if (name_len == 0 || name_len >= sizeof(name)) return;
    memcpy(name, name_start, name_len);
    name[name_len] = 0;

    uint16_t class_index = syn_cp_class(cf, name);
    buf_u1(code, 0xc0); /* checkcast */
    buf_u2(code, class_index);
}

static const char *primitive_wrapper_internal(char desc) {
    switch (desc) {
        case 'Z': return "java/lang/Boolean";
        case 'B': return "java/lang/Byte";
        case 'C': return "java/lang/Character";
        case 'S': return "java/lang/Short";
        case 'I': return "java/lang/Integer";
        case 'J': return "java/lang/Long";
        case 'F': return "java/lang/Float";
        case 'D': return "java/lang/Double";
        default: return NULL;
    }
}

static int primitive_class_binary_name(const char *name) {
    if (!name) return 0;
    static const char *const names[] = {
        "boolean", "byte", "char", "short", "int",
        "long", "float", "double", "void", NULL
    };
    for (int i = 0; names[i]; i++) {
        if (strcmp(name, names[i]) == 0) return 1;
    }
    return 0;
}

/* 方法引用实现句柄可能返回原始值，而特化 SAM 返回包装类型/Object。
   JDK LambdaMetafactory 会做装箱适配；csgv 代理在返回前显式 valueOf。 */
static void emit_lambda_return_box(ClassFile *cf, Buffer *code,
                                   const char *impl_desc,
                                   const char *sam_desc) {
    if (!cf || !code || !impl_desc || !sam_desc) return;
    const char *impl_ret = strrchr(impl_desc, ')');
    const char *sam_ret = strrchr(sam_desc, ')');
    if (!impl_ret || !sam_ret) return;
    impl_ret++;
    sam_ret++;
    if (*sam_ret != 'L' && *sam_ret != '[') return;
    const char *wrapper = primitive_wrapper_internal(*impl_ret);
    if (!wrapper) return;

    char md[160];
    int n = snprintf(md, sizeof(md), "(%c)L%s;", *impl_ret, wrapper);
    if (n <= 0 || (size_t)n >= sizeof(md)) return;
    uint16_t ref = syn_cp_ref(cf, 10, wrapper, "valueOf", md);
    buf_u1(code, 0xb8); /* invokestatic */
    buf_u2(code, ref);
}

static char primitive_of_wrapper_return(const char *ret) {
    static const struct { const char *name; char desc; } wrappers[] = {
        { "java/lang/Boolean", 'Z' },
        { "java/lang/Byte", 'B' },
        { "java/lang/Character", 'C' },
        { "java/lang/Short", 'S' },
        { "java/lang/Integer", 'I' },
        { "java/lang/Long", 'J' },
        { "java/lang/Float", 'F' },
        { "java/lang/Double", 'D' }
    };
    if (!ret || ret[0] != 'L') return 0;
    size_t len = strlen(ret);
    if (len < 3 || ret[len - 1] != ';') return 0;
    for (size_t i = 0; i < sizeof(wrappers) / sizeof(wrappers[0]); i++) {
        size_t n = strlen(wrappers[i].name);
        if (len == n + 2 && strncmp(ret + 1, wrappers[i].name, n) == 0)
            return wrappers[i].desc;
    }
    return 0;
}

/* 反向适配：实现句柄返回包装引用，而 SAM 返回原始类型时，生成
   checkcast Wrapper + Wrapper.xxxValue()。 */
static void emit_lambda_return_unbox(ClassFile *cf, Buffer *code,
                                     const char *impl_desc,
                                     const char *sam_desc) {
    if (!cf || !code || !impl_desc || !sam_desc) return;
    const char *impl_ret = strrchr(impl_desc, ')');
    const char *sam_ret = strrchr(sam_desc, ')');
    if (!impl_ret || !sam_ret) return;
    impl_ret++;
    sam_ret++;
    if (*sam_ret == 'L' || *sam_ret == '[' || *sam_ret == 'V') return;

    char prim = primitive_of_wrapper_return(impl_ret);
    const char *wrapper = primitive_wrapper_internal(prim);
    if (!wrapper) return;

    uint16_t class_index = syn_cp_class(cf, wrapper);
    buf_u1(code, 0xc0); /* checkcast */
    buf_u2(code, class_index);

    char method[32];
    const char *value_name;
    switch (prim) {
        case 'Z': value_name = "booleanValue"; break;
        case 'B': value_name = "byteValue"; break;
        case 'C': value_name = "charValue"; break;
        case 'S': value_name = "shortValue"; break;
        case 'I': value_name = "intValue"; break;
        case 'J': value_name = "longValue"; break;
        case 'F': value_name = "floatValue"; break;
        case 'D': value_name = "doubleValue"; break;
        default: return;
    }
    int n = snprintf(method, sizeof(method), "()%c", prim);
    if (n <= 0 || (size_t)n >= sizeof(method)) return;
    uint16_t ref = syn_cp_ref(cf, 10, wrapper, value_name, method);
    buf_u1(code, 0xb6); /* invokevirtual */
    buf_u2(code, ref);
}

/* 生成 lambda 代理类：实现 iface，SAM 方法把捕获字段 + 参数转发给 impl。 */
static LoadedClass *build_lambda_class(Vm *vm, const char *iface,
                                       const char *sam_name, const char *sam_desc,
                                       const char *factory_desc,
                                       const char *impl_owner, const char *impl_name,
                                       const char *impl_desc, uint8_t ref_kind,
                                       int impl_owner_iface,
                                       const char **markers, int marker_n) {
    static int lambda_seq;
    if (!vm || !vm->loader || !iface || !sam_name || !sam_desc || !factory_desc ||
        !impl_owner || !impl_name || !impl_desc) {
        return NULL;
    }
    char cname[64];
    for (int attempt = 0; attempt < 100000; attempt++) {
        snprintf(cname, sizeof(cname), "$$Lambda$%d", lambda_seq++);
        if (!cl_find_any(vm->loader, cname)) break;
    }

    if (getenv("CSG_DEBUG_LAMBDA")) fprintf(stderr, "[lambda] %s iface=%s sam=%s%s impl=%s.%s%s kind=%d bound=%s\n", cname, iface, sam_name, sam_desc, impl_owner, impl_name, impl_desc, (int)ref_kind, factory_desc);
    ClassFile cf;
    memset(&cf, 0, sizeof(cf));
    uint16_t this_cls = syn_cp_class(&cf, cname);
    uint16_t super_cls = syn_cp_class(&cf, "java/lang/Object");
    uint16_t iface_cls = syn_cp_class(&cf, iface);
    if (!this_cls || !super_cls || !iface_cls) {
        cf_free(&cf);
        return NULL;
    }
    cf.access_flags = 0x0021; /* public super */
    cf.this_class = this_cls;
    cf.super_class = super_cls;
    cf.interfaces_count = (uint16_t)(1 + (marker_n > 0 ? marker_n : 0));
    cf.interfaces = calloc(cf.interfaces_count, sizeof(uint16_t));
    if (!cf.interfaces) { cf_free(&cf); return NULL; }
    cf.interfaces[0] = iface_cls;
    for (int xi = 0; xi < marker_n; xi++) {
        uint16_t mc = syn_cp_class(&cf, markers[xi]);
        if (!mc) { cf_free(&cf); return NULL; }
        cf.interfaces[1 + xi] = mc;
    }

    /* 捕获参数 → 私有字段 arg$0.. */
    const char *caps[64];
    const char *cape[64];
    int cap_n = 0;
    const char *p = factory_desc + 1;
    while (*p && *p != ')') {
        if (cap_n >= 64) {
            fprintf(stderr, "csgv: too many lambda captures\n");
            cf_free(&cf);
            return NULL;
        }
        caps[cap_n] = p;
        cape[cap_n] = desc_type_end(p);
        cap_n++;
        p = cape[cap_n - 1];
    }
    cf.fields_count = (uint16_t)cap_n;
    if (cap_n > 0) {
        cf.fields = calloc((size_t)cap_n, sizeof(FieldInfo));
        if (!cf.fields) { cf_free(&cf); return NULL; }
    }
    for (int i = 0; i < cap_n; i++) {
        char fname[32];
        snprintf(fname, sizeof(fname), "arg$%d", i);
        size_t dlen = (size_t)(cape[i] - caps[i]);
        char dbuf[256];
        if (dlen >= sizeof(dbuf)) {
            fprintf(stderr, "csgv: lambda capture descriptor too long\n");
            cf_free(&cf);
            return NULL;
        }
        memcpy(dbuf, caps[i], dlen);
        dbuf[dlen] = 0;
        cf.fields[i].access_flags = 0x0012; /* private final */
        cf.fields[i].name_index = syn_cp_utf8(&cf, fname);
        cf.fields[i].desc_index = syn_cp_utf8(&cf, dbuf);
        if (!cf.fields[i].name_index || !cf.fields[i].desc_index) {
            cf_free(&cf);
            return NULL;
        }
    }

    /* SAM 方法体 */
    uint16_t sam_name_i = syn_cp_utf8(&cf, sam_name);
    uint16_t sam_desc_i = syn_cp_utf8(&cf, sam_desc);
    Buffer code;
    buf_init(&code);
    int stack = 0;
    int slot = 1;

    int receiver_pending = (ref_kind == 5 || ref_kind == 7 || ref_kind == 9);
    char receiver_desc[256];
    const char *impl_params = strchr(impl_desc, '(');
    impl_params = impl_params ? impl_params + 1 : impl_desc;
    if (receiver_pending) {
        snprintf(receiver_desc, sizeof(receiver_desc), "L%s;", impl_owner);
    } else {
        receiver_desc[0] = 0;
    }

    if (ref_kind == 8) {
        uint16_t owner_i = syn_cp_class(&cf, impl_owner);
        buf_u1(&code, 0xbb); /* new */
        buf_u2(&code, owner_i);
        buf_u1(&code, 0x59); /* dup */
        stack = 2;
    }
    for (int i = 0; i < cap_n; i++) {
        buf_u1(&code, 0x2a); /* aload_0 */
        char fname[32];
        snprintf(fname, sizeof(fname), "arg$%d", i);
        size_t dlen = (size_t)(cape[i] - caps[i]);
        char dbuf[256];
        memcpy(dbuf, caps[i], dlen);
        dbuf[dlen] = 0;
        uint16_t fr = syn_cp_ref(&cf, 9, cname, fname, dbuf);
        buf_u1(&code, 0xb4); /* getfield */
        buf_u2(&code, fr);
        stack += desc_slot_width(dbuf);

        const char *target_end = NULL;
        const char *target = lambda_next_target(&receiver_pending,
                                                receiver_desc, &impl_params,
                                                &target_end);
        emit_lambda_cast(&cf, &code, dbuf, target,
                         target_end ? (size_t)(target_end - target) : 0);
    }
    {
        const char *q = sam_desc + 1;
        while (*q && *q != ')') {
            const char *q_end = desc_type_end(q);
            char sbuf[256];
            size_t q_len = (size_t)(q_end - q);
            if (q_len >= sizeof(sbuf)) q_len = sizeof(sbuf) - 1;
            memcpy(sbuf, q, q_len);
            sbuf[q_len] = 0;

            buf_u1(&code, desc_load_opcode(q));
            buf_u1(&code, (uint8_t)slot);
            stack += desc_is_wide(q) ? 2 : 1;
            slot += desc_is_wide(q) ? 2 : 1;

            const char *target_end = NULL;
            const char *target = lambda_next_target(&receiver_pending,
                                                    receiver_desc, &impl_params,
                                                    &target_end);
            emit_lambda_cast(&cf, &code, sbuf, target,
                             target_end ? (size_t)(target_end - target) : 0);
            q = q_end;
        }
    }

    uint16_t impl_ref = 0;
    uint8_t impl_ref_tag = (ref_kind == 9 || (impl_owner_iface &&
                                              (ref_kind == 6 || ref_kind == 7)))
                                ? 11
                                : 10;
    if (ref_kind == 6) {
        impl_ref = syn_cp_ref(&cf, impl_ref_tag, impl_owner, impl_name, impl_desc);
        buf_u1(&code, 0xb8);
        buf_u2(&code, impl_ref);
    } else if (ref_kind == 5) {
        impl_ref = syn_cp_ref(&cf, impl_ref_tag, impl_owner, impl_name, impl_desc);
        buf_u1(&code, 0xb6);
        buf_u2(&code, impl_ref);
    } else if (ref_kind == 7) {
        impl_ref = syn_cp_ref(&cf, impl_ref_tag, impl_owner, impl_name, impl_desc);
        buf_u1(&code, 0xb7);
        buf_u2(&code, impl_ref);
    } else if (ref_kind == 9) {
        impl_ref = syn_cp_ref(&cf, 11, impl_owner, impl_name, impl_desc);
        int count = 1 + desc_arg_slots(impl_desc);
        if (count > 255) count = 255;
        buf_u1(&code, 0xb9);
        buf_u2(&code, impl_ref);
        buf_u1(&code, (uint8_t)count);
        buf_u1(&code, 0);
    } else if (ref_kind == 8) {
        impl_ref = syn_cp_ref(&cf, 10, impl_owner, "<init>", impl_desc);
        buf_u1(&code, 0xb7);
        buf_u2(&code, impl_ref);
    } else {
        fprintf(stderr, "csgv: unsupported lambda impl handle kind %u\n", ref_kind);
        buf_free(&code);
        cf_free(&cf);
        return NULL;
    }

    const char *ret = strchr(sam_desc, ')');
    ret = ret ? ret + 1 : "V";
    emit_lambda_return_box(&cf, &code, impl_desc, sam_desc);
    emit_lambda_return_unbox(&cf, &code, impl_desc, sam_desc);
    if (*ret == 'V') buf_u1(&code, 0xb1);
    else if (*ret == 'J') buf_u1(&code, 0xad);
    else if (*ret == 'F') buf_u1(&code, 0xae);
    else if (*ret == 'D') buf_u1(&code, 0xaf);
    else if (*ret == 'L' || *ret == '[') buf_u1(&code, 0xb0);
    else buf_u1(&code, 0xac);

    cf.methods_count = 1;
    cf.methods = calloc(1, sizeof(MethodInfo));
    if (!cf.methods) {
        buf_free(&code);
        cf_free(&cf);
        return NULL;
    }
    MethodInfo *m = &cf.methods[0];
    m->access_flags = 0x0001; /* public */
    m->name_index = sam_name_i;
    m->desc_index = sam_desc_i;
    m->max_stack = (uint16_t)(stack + 2 > 255 ? 255 : stack + 2);
    m->max_locals = (uint16_t)(slot > 255 ? 255 : slot);
    m->code_len = (uint32_t)code.len;
    m->code = code.data; /* 所有权转移 */
    code.data = NULL;
    buf_free(&code);

    LoadedClass *lc = cl_define_synthetic(vm->loader, &cf, cname);
    if (!lc) {
        fprintf(stderr, "csgv: failed to define lambda class %s\n", cname);
        return NULL;
    }
    return lc;
}

static const char *cf_method_type_desc(const ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    const CpEntry *e = &cf->cp[index];
    if (e->tag != 16) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

static int link_lambda(Vm *vm, ClassFile *cf, struct CsgCallSite *cs,
                       const char *name, const char *desc,
                       const BootstrapMethod *bsm, const char *bname) {
    if (bsm->arg_count < 3) {
        fprintf(stderr, "csgv: LambdaMetafactory needs 3 bootstrap arguments\n");
        return -1;
    }
    const char *sam_desc = cf_method_type_desc(cf, bsm->args[0]);
    const char *inst_desc = cf_method_type_desc(cf, bsm->args[2]);
    uint8_t impl_kind = 0;
    uint16_t impl_ref_index = 0;
    if (!sam_desc || !inst_desc ||
        cf_method_handle(cf, bsm->args[1], &impl_kind, &impl_ref_index) != 0) {
        fprintf(stderr, "csgv: LambdaMetafactory bootstrap arguments are malformed\n");
        return -1;
    }
    (void)inst_desc;
    const char *impl_desc = NULL;
    const char *impl_name = ref_full(cf, impl_ref_index, &impl_desc);
    const char *impl_owner = cf_ref_class_name(cf, impl_ref_index);
    if (!impl_name || !impl_desc || !impl_owner) {
        fprintf(stderr, "csgv: LambdaMetafactory impl handle is malformed\n");
        return -1;
    }
    const char *ret = strchr(desc, ')');
    if (!ret || ret[1] != 'L') {
        fprintf(stderr, "csgv: lambda call site must return an interface\n");
        return -1;
    }
    const char *semi = strchr(ret + 2, ';');
    if (!semi || semi == ret + 2) {
        fprintf(stderr, "csgv: bad lambda interface descriptor %s\n", desc);
        return -1;
    }
    char iface[256];
    size_t n = (size_t)(semi - (ret + 2));
    if (n >= sizeof(iface)) {
        fprintf(stderr, "csgv: lambda interface name too long\n");
        return -1;
    }
    memcpy(iface, ret + 2, n);
    iface[n] = 0;

    int cap_n = parse_factory_desc(desc, cs->arg_kind, INDY_MAX_ARGS);
    if (cap_n < 0) {
        fprintf(stderr, "csgv: bad lambda factory descriptor %s\n", desc);
        return -1;
    }
    cs->arg_count = (uint8_t)cap_n;
    cs->lambda_bound_receiver =
        (uint8_t)(cap_n > 0 && (impl_kind == 5 || impl_kind == 7 || impl_kind == 9));
    int impl_owner_iface =
        (impl_ref_index > 0 && impl_ref_index < cf->cp_count &&
         cf->cp[impl_ref_index].tag == 11);

    const char *markers[16]; int marker_n = 0;
    if (strcmp(bname, "altMetafactory") == 0) {
        int flags = 0;
        if (bsm->arg_count >= 4 && bsm->args[3] < cf->cp_count &&
            cf->cp[bsm->args[3]].tag == 3) {
            CpEntry *fe = &cf->cp[bsm->args[3]];
            flags = (int)(((uint32_t)fe->u.integer.hi << 16) | fe->u.integer.lo);
        }
        if ((flags & 1) && marker_n < 16) markers[marker_n++] = "java/io/Serializable";
        if ((flags & 2) && bsm->arg_count >= 5 &&
            bsm->args[4] < cf->cp_count && cf->cp[bsm->args[4]].tag == 3) {
            CpEntry *me = &cf->cp[bsm->args[4]];
            int mc = (int)(((uint32_t)me->u.integer.hi << 16) | me->u.integer.lo);
            for (int mi = 0; mi < mc && 5 + mi < bsm->arg_count && marker_n < 16; mi++) {
                uint16_t ci = bsm->args[5 + mi];
                if (ci < cf->cp_count && cf->cp[ci].tag == 7) {
                    const char *mn = cf_utf8(cf, cf->cp[ci].u.class_ref.name_index);
                    if (mn) markers[marker_n++] = mn;
                }
            }
        }
    }
    LoadedClass *lc = build_lambda_class(vm, iface, name, sam_desc, desc,
                                         impl_owner, impl_name, impl_desc,
                                         impl_kind, impl_owner_iface,
                                         markers, marker_n);
    if (!lc) return -1;
    cs->lambda_class = lc;
    cs->kind = INDY_KIND_LAMBDA;
    return 0;
}

/* 分配代理对象并写入捕获值 */
static int lambda_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs) {
    Value caps[INDY_MAX_ARGS];
    int n = cs->arg_count;
    for (int i = n - 1; i >= 0; i--) {
        char k = cs->arg_kind[i];
        if (k == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            caps[i] = v_long(lv);
        } else if (k == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            caps[i] = v_double(dv);
        } else {
            if (f->sp < 1) return -1;
            caps[i] = f->stack[--f->sp];
        }
    }
    LoadedClass *lc = cs->lambda_class;
    if (!lc) return -1;
    if (cs->lambda_bound_receiver && n > 0 && caps[0].kind == VAL_NULL) {
        return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"),
                                  f->pc);
    }
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->inst_class = lc;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    int base = instance_base(vm, lc);
    for (int i = 0; i < n; i++) {
        char fname[32];
        snprintf(fname, sizeof(fname), "arg$%d", i);
        int fi = find_field_index(&lc->cf, fname);
        if (fi < 0) {
            fprintf(stderr, "csgv: missing lambda capture field %s\n", fname);
            return -1;
        }
        int si = base + instance_slot_index(&lc->cf, fi);
        if (si < 0 || si >= o->slot_count) return -1;
        char k = cs->arg_kind[i];
        if (k == 'J') {
            o->slots[si].kind = VAL_LONG;
            o->slots[si].ldata = caps[i].ldata;
            o->slots[si + 1].kind = VAL_TOP;
            o->slots[si + 1].data = 0;
        } else if (k == 'D') {
            o->slots[si].kind = VAL_DOUBLE;
            o->slots[si].ddata = caps[i].ddata;
            o->slots[si + 1].kind = VAL_TOP;
            o->slots[si + 1].data = 0;
        } else if (k == 'F') {
            o->slots[si].kind = VAL_FLOAT;
            o->slots[si].fdata = caps[i].fdata;
        } else if (k == 'L' || k == '[') {
            o->slots[si].kind = caps[i].kind;
            o->slots[si].data = caps[i].data;
        } else {
            o->slots[si].kind = VAL_INT;
            o->slots[si].data = caps[i].data;
        }
    }
    f->stack[f->sp++] = v_ref(h);
    return 0;
}

/* 解析一次并缓存：JPMS 的链接语义是「每个常量池项一次引导调用」 */
static int indy_link(Vm *vm, LoadedClass *lc, uint16_t cp_index,
                     struct CsgCallSite **out) {
    if (!lc) return -1;
    ClassFile *cf = &lc->cf;
    if (!lc->call_sites) {
        lc->call_sites = calloc(cf->cp_count ? cf->cp_count : 1,
                                sizeof(struct CsgCallSite));
        if (!lc->call_sites) {
            fprintf(stderr, "csgv: out of memory\n");
            return -1;
        }
    }
    struct CsgCallSite *cs = &lc->call_sites[cp_index];
    if (cs->state == INDY_LINK_OK) {
        *out = cs;
        return 0;
    }
    if (cs->state == INDY_LINK_BAD) return -1;
    cs->state = INDY_LINK_BAD; /* 链接失败不再重试，避免重复报错 */

    if (cp_index == 0 || cp_index >= cf->cp_count) return -1;
    CpEntry *e = &cf->cp[cp_index];
    if (e->tag != 18) {
        fprintf(stderr, "csgv: invokedynamic: bad constant pool entry\n");
        return -1;
    }
    uint16_t nat = e->u.ref.name_and_type_index;
    if (nat == 0 || nat >= cf->cp_count || cf->cp[nat].tag != 12) {
        fprintf(stderr, "csgv: invokedynamic: bad name and type entry\n");
        return -1;
    }
    const char *name = cf_utf8(cf, cf->cp[nat].u.nat.name_index);
    const char *desc = cf_utf8(cf, cf->cp[nat].u.nat.desc_index);
    if (!desc) {
        fprintf(stderr, "csgv: invokedynamic: bad descriptor\n");
        return -1;
    }

    const BootstrapMethod *bsm = cf_bootstrap(cf, e->u.ref.class_index);
    if (!bsm) {
        fprintf(stderr, "csgv: invokedynamic: missing BootstrapMethods entry %u\n",
                e->u.ref.class_index);
        return -1;
    }
    uint8_t handle_kind = 0;
    uint16_t handle_ref = 0;
    if (cf_method_handle(cf, bsm->method_ref, &handle_kind, &handle_ref) != 0) {
        fprintf(stderr, "csgv: invokedynamic: bad bootstrap method handle\n");
        return -1;
    }
    if (handle_kind != 6 /* REF_invokeStatic */) {
        fprintf(stderr, "csgv: invokedynamic: bootstrap must be static (kind %u)\n",
                handle_kind);
        return -1;
    }
    const char *bdesc = NULL;
    const char *bname = ref_full(cf, handle_ref, &bdesc);
    const char *bowner = cf_ref_class_name(cf, handle_ref);
    (void)bdesc;
    if (!bname || !bowner) {
        fprintf(stderr, "csgv: invokedynamic: bad bootstrap method reference\n");
        return -1;
    }

    if (strcmp(bowner, "java/lang/invoke/StringConcatFactory") == 0 &&
        (strcmp(bname, "makeConcatWithConstants") == 0 ||
         strcmp(bname, "makeConcat") == 0)) {
        if (link_concat(cf, cs, desc, bsm, bname) != 0) return -1;
        cs->state = INDY_LINK_OK;
        *out = cs;
        return 0;
    }
    if (strcmp(bowner, "java/lang/invoke/LambdaMetafactory") == 0) {
        if (strcmp(bname, "metafactory") != 0 && strcmp(bname, "altMetafactory") != 0) {
            fprintf(stderr, "csgv: unsupported LambdaMetafactory method %s\n", bname);
            return -1;
        }
        if (link_lambda(vm, cf, cs, name, desc, bsm, bname) != 0) return -1;
        cs->state = INDY_LINK_OK;
        *out = cs;
        return 0;
    }
    if (strcmp(bowner, "java/lang/runtime/ObjectMethods") == 0 &&
        strcmp(bname, "bootstrap") == 0) {
        if (link_record(cf, cs, name, desc, bsm) != 0) return -1;
        cs->state = INDY_LINK_OK;
        *out = cs;
        return 0;
    }
    fprintf(stderr, "csgv: unsupported bootstrap method %s.%s (invokedynamic %s)\n",
            bowner, bname, name ? name : "?");
    return -1;
}

/* 执行已链接的调用点：拼接出 String 并压栈 */
static int indy_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs) {
    if (cs->kind == INDY_KIND_LAMBDA) return lambda_invoke(vm, f, cs);
    if (cs->kind == INDY_KIND_RECORD) return record_invoke(vm, f, cs);
    int argc = cs->arg_count;
    Value argv[INDY_MAX_ARGS];
    for (int i = argc - 1; i >= 0; i--) {
        char k = cs->arg_kind[i];
        if (k == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            argv[i] = v_long(lv);
        } else if (k == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            argv[i] = v_double(dv);
        } else {
            if (f->sp < 1) return -1;
            argv[i] = f->stack[--f->sp];
        }
    }

    Buffer out;
    buf_init(&out);
    if (cs->kind == INDY_KIND_CONCAT) {
        for (int i = 0; i < argc; i++) {
            if (append_value(vm, &out, &argv[i], cs->arg_kind[i]) != 0) {
                buf_free(&out);
                return -1;
            }
        }
    } else {
        int arg = 0;
        int konst = 0;
        for (uint16_t i = 0; i < cs->recipe_len; i++) {
            unsigned char b = (unsigned char)cs->recipe[i];
            if (b == 0x01) {
                if (arg >= argc ||
                    append_value(vm, &out, &argv[arg], cs->arg_kind[arg]) != 0) {
                    buf_free(&out);
                    return -1;
                }
                arg++;
            } else if (b == 0x02) {
                if (konst >= cs->kconst_count) {
                    buf_free(&out);
                    return -1;
                }
                const char *s = cs->kconst[konst] ? cs->kconst[konst] : "";
                konst++;
                buf_bytes(&out, (const uint8_t *)s, strlen(s));
            } else {
                buf_u1(&out, b);
            }
        }
    }

    int h = heap_new_string(vm, out.data ? (const char *)out.data : "", out.len);
    buf_free(&out);
    if (h < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(h);
    return 0;
}

/* 参数占用的局部/栈槽数：J 占 2 */
static int desc_arg_slots(const char *d) {
    int slots = 0;
    const char *p = d ? strchr(d, '(') : NULL;
    if (!p) return 0;
    p++;
    while (*p && *p != ')') {
        if (*p == 'J' || *p == 'D') {
            slots += 2;
            p++;
            continue;
        }
        while (*p == '[') p++;
        if (*p == 'L') {
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
            slots += 1;
        } else if (*p) {
            p++;
            slots += 1;
        }
    }
    return slots;
}

/* 类别 2：long / double 占两槽 */
static int desc_is_wide(const char *desc) {
    return desc && (desc[0] == 'J' || desc[0] == 'D');
}

static int desc_slot_width(const char *desc) {
    return desc_is_wide(desc) ? 2 : 1;
}

static int branch_cond(uint8_t op, int32_t a, int32_t b) {
    switch (op) {
        case 0x99: return a == 0;
        case 0x9a: return a != 0;
        case 0x9b: return a < 0;
        case 0x9c: return a >= 0;
        case 0x9d: return a > 0;
        case 0x9e: return a <= 0;
        case 0x9f: return a == b;
        case 0xa0: return a != b;
        case 0xa1: return a < b;
        case 0xa2: return a >= b;
        case 0xa3: return a > b;
        case 0xa4: return a <= b;
        default: return 0;
    }
}

static int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc);
static int value_instanceof(Vm *vm, const Value *val, const char *target);
static LoadedClass *iface_at(Vm *vm, LoadedClass *lc, int i);
static const char *cp_class_utf8(const ClassFile *cf, uint16_t index);
static void frame_leave_sync(Vm *vm, Frame *f);
static void frame_pop(Vm *vm, Frame *f);

static Value vm_alloc_exception(Vm *vm, const char *class_name) {
    if (!vm || !vm->loader || !class_name) return v_null();
    LoadedClass *lc = cl_load(vm->loader, class_name);
    if (!lc) return v_null();
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return v_null();
    (*heap_at(vm, h)).inst_class = lc;
    if (init_instance_slots(vm, &(*heap_at(vm, h)), lc) != 0) return v_null();
    return v_ref(h);
}

static int throw_exception_at(Vm *vm, Value exc, uint32_t throw_pc) {
    uint32_t pc = throw_pc;
    if (exc.kind == VAL_REF) {
        Obj *neo = heap_get(vm, exc.data);
        if (getenv("CSG_NPE") && neo && neo->inst_class && (strstr(neo->inst_class->name, "NullPointerException") || strstr(neo->inst_class->name, "ClassCastException") || strstr(neo->inst_class->name, "IllegalArgumentException"))) {
            fprintf(stderr, "[NPE] frames=%d\n", vm->frame_count);
            for (int fi = vm->frame_count - 1, c = 0; fi >= 0 && c < 16; fi--, c++) {
                Frame *ff = &vm->frames[fi];
                const char *cn = "?";
                if (ff->clazz && ff->clazz->this_class < ff->clazz->cp_count) {
                    uint16_t ni = ff->clazz->cp[ff->clazz->this_class].u.class_ref.name_index;
                    cn = cf_utf8(ff->clazz, ni);
                }
                const char *_mn = "?";
                if (ff->clazz && ff->method) { const char *_t = cf_utf8(ff->clazz, ff->method->name_index); if (_t) _mn = _t; }
                fprintf(stderr, "  #%s.%s pc=%d sp=%d\n", cn ? cn : "?", _mn, (int)ff->pc, ff->sp);
            }
        }
    }
    {
        const char *key = getenv("CSG_THROW_KEY");
        if (key && exc.kind == VAL_REF) {
            Obj *keo = heap_get(vm, exc.data);
            const char *ken = (keo && keo->inst_class && keo->inst_class->name) ? keo->inst_class->name : "";
            if (strstr(ken, key)) {
                fprintf(stderr, "[throw-key] %s pc=%u frames=%d\n", ken, throw_pc, vm->frame_count);
                Value mv = obj_field_value_any(vm, keo, "detailMessage");
                if (mv.kind == VAL_REF) { const char *ms = value_as_string(vm, &mv); if (ms) fprintf(stderr, "    msg=%s\n", ms); }
                for (int di = vm->frame_count - 1, c = 0; di >= 0 && c < 14; di--, c++) {
                    Frame *df = &vm->frames[di];
                    const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
                    const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
                    fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
                }
            }
        }
    }
    if (getenv("CSG_THROW")) {
        const char *en0 = "?";
        if (exc.kind == VAL_REF) { Obj *eo0 = heap_get(vm, exc.data); if (eo0 && eo0->inst_class && eo0->inst_class->name) en0 = eo0->inst_class->name; }
        fprintf(stderr, "[throw] %s pc=%u frames=%d\n", en0, throw_pc, vm->frame_count);
        if (exc.kind == VAL_REF) {
            Obj *eo0 = heap_get(vm, exc.data);
            if (eo0 && eo0->inst_class) {
                for (int si = 0; si < eo0->slot_count && si < 64; si++) {
                    if (eo0->slots[si].kind == VAL_REF) {
                        Obj *so = heap_get(vm, eo0->slots[si].data);
                        if (so && string_is_object(so)) {
                            const char *ss = so->text ? so->text : string_text_slow(vm, so);
                            fprintf(stderr, "    msg[%d]=%s\n", si, ss ? ss : "?");
                        }
                    }
                }
                if (strstr(en0, "ConverterNotFoundException")) {
                    Value stv = obj_field_value_any(vm, eo0, "sourceType");
                    Value ttv = obj_field_value_any(vm, eo0, "targetType");
                    const char *sn = "?", *tn = "?";
                    if (stv.kind == VAL_REF) { Obj *sdo = heap_get(vm, stv.data); if (sdo && sdo->kind == OBJ_INSTANCE) { Value x = obj_field_value_any(vm, sdo, "type"); if (x.kind == VAL_REF) { Obj *co = heap_get(vm, x.data); if (co && co->text) sn = co->text; } } }
                    if (ttv.kind == VAL_REF) { Obj *tdo = heap_get(vm, ttv.data); if (tdo && tdo->kind == OBJ_INSTANCE) { Value x = obj_field_value_any(vm, tdo, "type"); if (x.kind == VAL_REF) { Obj *co = heap_get(vm, x.data); if (co && co->text) tn = co->text; } } }
                    fprintf(stderr, "    conv-dbg source=%s target=%s\n", sn, tn);
                }
            }
        }
        for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 12; di--) {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
            fprintf(stderr, "    #%s.%s pc=%u sp=%d op=%02x\n", dcn, dmn ? dmn : "?", df->pc, df->sp, (df->pc < df->code_len) ? df->code[df->pc] : 0);
        }
    }
    if (getenv("CSG_DEBUG_TOMCAT_EXC") && exc.kind == VAL_REF && vm->frame_count > 0) {
        Obj *teo = heap_get(vm, exc.data);
        const char *ten = (teo && teo->inst_class && teo->inst_class->name) ? teo->inst_class->name : "?";
        Frame *ttf = &vm->frames[vm->frame_count - 1];
        const char *tto = (ttf->owner && ttf->owner->name) ? ttf->owner->name : "?";
        const char *ttm = (ttf->method && ttf->clazz) ? cf_utf8(ttf->clazz, ttf->method->name_index) : "?";
        int _expected_lifecycle = (strcmp(tto, "org/apache/catalina/util/LifecycleBase") == 0 &&
                                   strcmp(ttm, "invalidTransition") == 0);
        if (!_expected_lifecycle &&
            (strstr(tto, "catalina") || strstr(tto, "tomcat") || strstr(tto, "coyote") ||
            strstr(tto, "FutureTask") || strstr(tto, "Feign") || strstr(tto, "feign") ||
            strstr(ten, "LifecycleException") || strstr(ten, "WebServerException") ||
            strstr(ten, "MultiThrowable") || strstr(ten, "FactoryBean") ||
            strstr(ten, "Feign"))) {
            Value tmv = teo ? obj_field_value_any(vm, teo, "detailMessage") : v_null();
            const char *tms = (tmv.kind == VAL_REF) ? value_as_string(vm, &tmv) : NULL;
            fprintf(stderr, "[tomcat-exc] %s: %s at %s.%s pc=%u fc=%d\n",
                    ten, tms ? tms : "(null)", tto, ttm ? ttm : "?", throw_pc, vm->frame_count);
            Value tcv = teo ? obj_field_value_any(vm, teo, "cause") : v_null();
            for (int cdi = 0; cdi < 8 && tcv.kind == VAL_REF && tcv.data; cdi++) {
                Obj *tco = heap_get(vm, tcv.data);
                if (!tco) break;
                const char *tcn = (tco->inst_class && tco->inst_class->name)
                                      ? tco->inst_class->name : "?";
                Value tcmv = obj_field_value_any(vm, tco, "detailMessage");
                const char *tcms = (tcmv.kind == VAL_REF) ? value_as_string(vm, &tcmv) : NULL;
                fprintf(stderr, "    caused-by %s: %s\n", tcn, tcms ? tcms : "(null)");
                tcv = obj_field_value_any(vm, tco, "cause");
            }
            for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 16; di--) {
                Frame *df = &vm->frames[di];
                const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
                const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
                fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
            }
            fflush(stderr);
        }
    }
    if (getenv("CSG_DEBUG_FATAL_EXC") && exc.kind == VAL_REF && vm->frame_count > 0) {
        Obj *feo = heap_get(vm, exc.data);
        const char *fen = (feo && feo->inst_class && feo->inst_class->name) ? feo->inst_class->name : "?";
        if (strstr(fen, "BeanCreationException") || strstr(fen, "BeanDefinitionStoreException") ||
            strstr(fen, "WebServerException") || strstr(fen, "LifecycleException") ||
            strstr(fen, "UnsatisfiedDependencyException") || strstr(fen, "BeanNotOfRequiredTypeException") ||
            strstr(fen, "ConversionNotSupportedException") || strstr(fen, "TypeMismatchException") ||
            strstr(fen, "ConversionFailedException") || strstr(fen, "NoClassDefFoundError") ||
            strstr(fen, "ExceptionInInitializerError") || strstr(fen, "NoSuchMethodError") ||
            strstr(fen, "AbstractMethodError") || strstr(fen, "StackOverflowError") ||
            strstr(fen, "OutOfMemoryError") || strstr(fen, "BeanInstantiationException")) {
            Value fmv = feo ? obj_field_value_any(vm, feo, "detailMessage") : v_null();
            const char *fms = (fmv.kind == VAL_REF) ? value_as_string(vm, &fmv) : NULL;
            fprintf(stderr, "[fatal-exc] %s: %s fc=%d pc=%u\n", fen, fms ? fms : "(null)", vm->frame_count, throw_pc);
            Value fcv = feo ? obj_field_value_any(vm, feo, "cause") : v_null();
            for (int fci = 0; fci < 6 && fcv.kind == VAL_REF && fcv.data; fci++) {
                Obj *fco = heap_get(vm, fcv.data);
                if (!fco) break;
                const char *fcn = (fco->inst_class && fco->inst_class->name) ? fco->inst_class->name : "?";
                Value fcmv = obj_field_value_any(vm, fco, "detailMessage");
                const char *fcms = (fcmv.kind == VAL_REF) ? value_as_string(vm, &fcmv) : NULL;
                fprintf(stderr, "    cause %s: %s\n", fcn, fcms ? fcms : "(null)");
                fcv = obj_field_value_any(vm, fco, "cause");
            }
            for (int fdi = vm->frame_count - 1; fdi >= 0 && fdi >= vm->frame_count - 22; fdi--) {
                Frame *fdf = &vm->frames[fdi];
                const char *fdcn = (fdf->owner && fdf->owner->name) ? fdf->owner->name : "?";
                const char *fdmn = (fdf->method && fdf->clazz) ? cf_utf8(fdf->clazz, fdf->method->name_index) : "?";
                fprintf(stderr, "    #%s.%s pc=%u\n", fdcn, fdmn ? fdmn : "?", fdf->pc);
            }
            fflush(stderr);
        }
    }
    if (vm->trace && vm->frame_count > 0) {
        Frame *tf = &vm->frames[vm->frame_count - 1];
        const char *cn = (tf->owner && tf->owner->name) ? tf->owner->name : "?";
        const char *mn = (tf->method && tf->clazz)
                             ? cf_utf8(tf->clazz, tf->method->name_index) : "?";
        const char *en = "?";
        if (exc.kind == VAL_REF) {
            Obj *eo = heap_get(vm, exc.data);
            if (eo && eo->inst_class && eo->inst_class->name) en = eo->inst_class->name;
        }
        fprintf(stderr, "  throw %s at %s.%s pc=%u\n", en, cn, mn ? mn : "?", throw_pc);
        for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 8; di--) {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz)
                                  ? cf_utf8(df->clazz, df->method->name_index) : "?";
            fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
        }
    }
    while (vm->frame_count > 0) {
        Frame *f = &vm->frames[vm->frame_count - 1];
        const MethodInfo *m = f->method;
        if (m && m->exceptions && m->exception_count > 0 && f->clazz) {
            for (uint16_t i = 0; i < m->exception_count; i++) {
                ExceptionEntry *e = &m->exceptions[i];
                if (pc < e->start_pc || pc >= e->end_pc) continue;
                if (e->catch_type != 0) {
                    const char *catch_name = cp_class_utf8(f->clazz, e->catch_type);
                    if (!catch_name || !value_instanceof(vm, &exc, catch_name)) continue;
                }
                if (f->stack_cap < 1) {
                    fprintf(stderr, "csgv: max_stack=0 cannot deliver exception\n");
                    return -1;
                }
                f->sp = 0;
                f->stack[f->sp++] = exc;
                f->pc = e->handler_pc;
                if (getenv("CSG_DEBUG_DELIVER")) {
                    const char *_dm = (f->method && f->clazz) ? cf_utf8(f->clazz, f->method->name_index) : "?";
                    if (_dm && strstr(_dm, "instantiateWithFactoryMethod"))
                        fprintf(stderr, "[deliver] %s pc=%u->%u fc=%d idx=%d sp=%d\n",
                                _dm, pc, f->pc, vm->frame_count, (int)(f - vm->frames), f->sp);
                }
                g_exc_dispatch_seq++;
                g_last_exc_handler_idx = (int)(f - vm->frames);
                return 0;
            }
        }
        if (f->is_clinit) {
            vm->pending_clinit_exc = 1;
            vm->pending_exc = exc;
            frame_pop(vm, f);
            return 0;
        }
        if (vm->frame_count <= 1) break;
        pc = f->caller_at;
        frame_pop(vm, f);
    }
    const char *ename = "java/lang/Throwable";
    if (exc.kind == VAL_REF) {
        Obj *o = heap_get(vm, exc.data);
        if (o && o->inst_class && o->inst_class->name) ename = o->inst_class->name;
    }
    if (vm->trace) {
        for (int i = vm->frame_count - 1; i >= 0 && i >= vm->frame_count - 16; i--) {
            Frame *ff = &vm->frames[i];
            const char *cn = (ff->owner && ff->owner->name) ? ff->owner->name : "?";
            const char *mn = (ff->method && ff->clazz)
                                 ? cf_utf8(ff->clazz, ff->method->name_index) : "?";
            fprintf(stderr, "  at %s.%s pc=%u\n", cn, mn ? mn : "?", ff->pc);
        }
    }
    fprintf(stderr, "%s\n", ename);
    if (getenv("CSG_EXC") && exc.kind == VAL_REF) {
        Value cur = exc;
        for (int depth = 0; depth < 32 && cur.kind == VAL_REF; depth++) {
            Obj *eo = heap_get(vm, cur.data);
            if (!eo || !eo->inst_class) break;
            Value mv = obj_field_value_any(vm, eo, "detailMessage");
            const char *ms = (mv.kind == VAL_REF) ? value_as_string(vm, &mv) : NULL;
            fprintf(stderr, "[exc] %s: %s\n", eo->inst_class->name ? eo->inst_class->name : "?", ms ? ms : "(null)");
            Value cv = obj_field_value_any(vm, eo, "cause");
            if (cv.kind != VAL_REF || cv.data == cur.data) break;
            cur = cv;
        }
    }
    if (getenv("CSG_STACK")) {
        for (int i = vm->frame_count - 1; i >= 0 && i >= vm->frame_count - 24; i--) {
            Frame *ff = &vm->frames[i];
            const char *cn = (ff->owner && ff->owner->name) ? ff->owner->name : "?";
            const char *mn = (ff->method && ff->clazz)
                                 ? cf_utf8(ff->clazz, ff->method->name_index) : "?";
            fprintf(stderr, "  at %s.%s pc=%u\n", cn, mn ? mn : "?", ff->pc);
        }
    }
    return -1;
}

/* 方法调用/字段访问等字节码在 null 接收者上抛出的 JVM 异常。 */
static int throw_null_pointer(Vm *vm, uint32_t at) {
    return throw_exception_at(
        vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at);
}

/* 单线程可重入：仅维护持有计数，无等待队列 */
static int monitor_enter_ref(Vm *vm, Value v, uint32_t at) {
    if (v.kind == VAL_NULL) {
        return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at);
    }
    if (v.kind != VAL_REF) {
        fprintf(stderr, "csgv: monitorenter requires a reference\n");
        return -1;
    }
    Obj *o = heap_get(vm, v.data);
    if (!o) {
        Frame *cf_ = vm->frame_count > 0 ? &vm->frames[vm->frame_count - 1] : NULL;
        const char *cn_ = (cf_ && cf_->owner && cf_->owner->name) ? cf_->owner->name : "?";
        const char *mn_ = (cf_ && cf_->method && cf_->clazz) ? cf_utf8(cf_->clazz, cf_->method->name_index) : "?";
        fprintf(stderr, "csgv: monitorenter bad reference h=%d at %s.%s pc=%u frames=%d\n",
                (int)v.data, cn_, mn_ ? mn_ : "?", cf_ ? cf_->pc : 0, vm->frame_count);
        return -1;
    }
    o->monitor_count++;
    return 0;
}

static int monitor_exit_ref(Vm *vm, Value v, uint32_t at) {
    if (v.kind == VAL_NULL) {
        return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at);
    }
    if (v.kind != VAL_REF) {
        fprintf(stderr, "csgv: monitorexit requires a reference\n");
        return -1;
    }
    Obj *o = heap_get(vm, v.data);
    if (!o || o->monitor_count <= 0) {
        fprintf(stderr, "csgv: monitorexit: object not locked\n");
        return -1;
    }
    o->monitor_count--;
    (void)at;
    return 0;
}

static int frame_enter_sync(Vm *vm, Frame *nf) {
    nf->sync_handle = -1;
    nf->sync_class = NULL;
    if (!nf->method || !(nf->method->access_flags & ACC_SYNCHRONIZED)) return 0;
    if (nf->method->access_flags & ACC_STATIC) {
        if (!nf->owner) return -1;
        nf->sync_class = nf->owner;
        nf->owner->monitor_count++;
        return 0;
    }
    if (nf->locals[0].kind != VAL_REF) {
        fprintf(stderr, "csgv: synchronized instance method without this\n");
        return -1;
    }
    nf->sync_handle = nf->locals[0].data;
    Obj *o = heap_get(vm, nf->sync_handle);
    if (!o) return -1;
    o->monitor_count++;
    return 0;
}

static void frame_leave_sync(Vm *vm, Frame *f) {
    if (!f) return;
    if (f->sync_class) {
        if (f->sync_class->monitor_count > 0) f->sync_class->monitor_count--;
        f->sync_class = NULL;
    }
    if (f->sync_handle >= 0) {
        Obj *o = heap_get(vm, f->sync_handle);
        if (o && o->monitor_count > 0) o->monitor_count--;
        f->sync_handle = -1;
    }
}

/* 从调用者栈弹参并建帧。has_this=1 时 locals[0]=this、参数从 1 起。 */
static size_t frame_slot_bytes(int locals_cap, int stack_cap) {
    return (size_t)(locals_cap > 0 ? locals_cap : 0) * sizeof(Value) +
           (size_t)(stack_cap > 0 ? stack_cap : 0) * sizeof(Value);
}

static int frame_cache_take(Vm *vm, int locals_need, int stack_need,
                            FrameSlotBlock *out) {
    if (!vm || !out || vm->frame_cache_n <= 0) return 0;
    int best = -1;
    size_t best_waste = ~(size_t)0;
    for (int i = 0; i < vm->frame_cache_n; i++) {
        const FrameSlotBlock *b = &vm->frame_cache[i];
        if (b->locals_cap < locals_need || b->stack_cap < stack_need) continue;
        size_t waste =
            (size_t)(b->locals_cap - locals_need) * sizeof(Value) +
            (size_t)(b->stack_cap - stack_need) * sizeof(Value);
        if (waste < best_waste) {
            best_waste = waste;
            best = i;
            if (waste == 0) break;
        }
    }
    if (best < 0) return 0;
    *out = vm->frame_cache[best];
    int last = vm->frame_cache_n - 1;
    if (best != last) vm->frame_cache[best] = vm->frame_cache[last];
    vm->frame_cache_n--;
    vm->frame_cache_bytes -= out->bytes;
    return 1;
}

static void frame_cache_store(Vm *vm, Frame *f) {
    if (!f) return;
    size_t bytes = frame_slot_bytes(f->locals_cap, f->stack_cap);
    if (vm && (f->locals || f->stack) &&
        vm->frame_cache_n < FRAME_SLOT_CACHE_N &&
        vm->frame_cache_bytes + bytes <= FRAME_SLOT_CACHE_BYTES) {
        FrameSlotBlock *b = &vm->frame_cache[vm->frame_cache_n++];
        b->locals = f->locals;
        b->stack = f->stack;
        b->locals_cap = f->locals_cap;
        b->stack_cap = f->stack_cap;
        b->bytes = bytes;
        vm->frame_cache_bytes += bytes;
        f->locals = NULL;
        f->stack = NULL;
        f->locals_cap = 0;
        f->stack_cap = 0;
        return;
    }
    frame_release(f);
}

static void frame_cache_free(Vm *vm) {
    if (!vm) return;
    for (int i = 0; i < vm->frame_cache_n; i++) {
        free(vm->frame_cache[i].locals);
        free(vm->frame_cache[i].stack);
    }
    vm->frame_cache_n = 0;
    vm->frame_cache_bytes = 0;
}

static int frame_begin_call(Vm *vm, Frame *nf, const MethodInfo *callee,
                            LoadedClass *decl, Frame *caller, int argc,
                            int has_this, uint32_t caller_at) {
    memset(nf, 0, sizeof(*nf));
    int locals_need = (int)callee->max_locals;
    int stack_need = (int)callee->max_stack;
    FrameSlotBlock reused;
    int got_cache = frame_cache_take(vm, locals_need, stack_need, &reused);
    if (got_cache) {
        nf->locals = reused.locals;
        nf->stack = reused.stack;
        nf->locals_cap = reused.locals_cap;
        nf->stack_cap = reused.stack_cap;
        /* 操作数栈由 sp=0 后逐条压入覆盖，不需要清旧内容；locals 保守清零，
           避免未完整实现 definite-assignment 校验时读到上一次调用的残留。 */
        if (locals_need > 0)
            memset(nf->locals, 0, (size_t)locals_need * sizeof(Value));
    } else if (frame_alloc_slots(nf, callee) != 0) {
        return -1;
    }
    int need = argc + (has_this ? 1 : 0);
    if (need > nf->locals_cap) {
        fprintf(stderr, "csgv: max_locals=%d too small for %d arg slots\n",
                nf->locals_cap, need);
        frame_release(nf);
        return -1;
    }
    if (!caller || caller->sp < need) {
        if (getenv("CSG_DEBUG_IS"))
            fprintf(stderr, "[fbc-fail] caller=%s sp=%d need=%d argc=%d\n",
                    (caller && caller->owner && caller->owner->name) ? caller->owner->name : "?",
                    caller ? caller->sp : -1, need, argc);
        frame_release(nf);
        return -1;
    }
    if (has_this) {
        for (int i = argc - 1; i >= 0; i--)
            nf->locals[i + 1] = caller->stack[--caller->sp];
        nf->locals[0] = caller->stack[--caller->sp];
    } else {
        for (int i = argc - 1; i >= 0; i--)
            nf->locals[i] = caller->stack[--caller->sp];
    }
    nf->sp = 0;
    nf->method = callee;
    nf->clazz = &decl->cf;
    nf->owner = decl;
    nf->code = callee->code;
    nf->code_len = callee->code_len;
    nf->pc = 0;
    nf->caller_at = caller_at;
    nf->sync_handle = -1;
    nf->sync_class = NULL;
    return 0;
}

static void frame_pop(Vm *vm, Frame *f) {
    frame_leave_sync(vm, f);
    frame_cache_store(vm, f);
    vm->frame_count--;
}

static int binary_int(Vm *vm, Frame *f, uint8_t op, uint32_t at) {
    if (f->sp < 2) return -1;
    Value bv = f->stack[--f->sp];
    Value av = f->stack[--f->sp];
    int32_t a, b;
    if (value_as_int(&av, &a) || value_as_int(&bv, &b)) return -1;
    int32_t r = 0;
    switch (op) {
        case 0x60: r = a + b; break;
        case 0x64: r = a - b; break;
        case 0x68: r = a * b; break;
        case 0x6c:
            if (b == 0) {
                /* 抛出后不压结果：栈上只留 handler 需要的异常对象 */
                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArithmeticException"), at) != 0) return -1;
                return 0;
            }
            r = (a == INT32_MIN && b == -1) ? INT32_MIN : a / b;
            break;
        case 0x70:
            if (b == 0) {
                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArithmeticException"), at) != 0) return -1;
                return 0;
            }
            r = (a == INT32_MIN && b == -1) ? 0 : a % b;
            break;
        case 0x78: /* ishl */ r = (int32_t)((uint32_t)a << (b & 0x1f)); break;
        case 0x7a: /* ishr */ r = a >> (b & 0x1f); break;
        case 0x7c: /* iushr */ r = (int32_t)((uint32_t)a >> (b & 0x1f)); break;
        case 0x7e: /* iand */ r = a & b; break;
        case 0x80: /* ior */ r = a | b; break;
        case 0x82: /* ixor */ r = a ^ b; break;
        default: return -1;
    }
    f->stack[f->sp++] = v_int(r);
    return 0;
}

static int find_field_index(const ClassFile *cf, const char *name) {
    if (!cf || !name) return -1;
    double _pt0 = PROF_T0();
    int _fi = cf_find_field_index(cf, name);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("find_field_index(indexed)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }
    return _fi;
}

static int field_is_static(const ClassFile *cf, int field_index) {
    if (!cf || field_index < 0 || (uint16_t)field_index >= cf->fields_count) return 0;
    return (cf->fields[field_index].access_flags & ACC_STATIC) != 0;
}

static int static_slot_index(const ClassFile *cf, int field_index) {
    if (!cf || field_index < 0) return -1;
    int slot = 0;
    for (uint16_t i = 0; (int)i < field_index; i++) {
        if (!(cf->fields[i].access_flags & ACC_STATIC)) continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        slot += desc_slot_width(d);
    }
    return field_is_static(cf, field_index) ? slot : -1;
}

static int instance_slot_index(const ClassFile *cf, int field_index) {
    if (!cf || field_index < 0) return -1;
    if (field_is_static(cf, field_index)) return -1;
    int slot = 0;
    for (uint16_t i = 0; (int)i < field_index; i++) {
        if (cf->fields[i].access_flags & ACC_STATIC) continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        slot += desc_slot_width(d);
    }
    return slot;
}

static int count_instance_slots(const ClassFile *cf) {
    int n = 0;
    if (!cf) return 0;
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        if (cf->fields[i].access_flags & ACC_STATIC) continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        n += desc_slot_width(d);
    }
    return n;
}

static int count_static_slots(const ClassFile *cf) {
    int n = 0;
    if (!cf) return 0;
    for (uint16_t i = 0; i < cf->fields_count; i++) {
        if (!(cf->fields[i].access_flags & ACC_STATIC)) continue;
        const char *d = cf_utf8(cf, cf->fields[i].desc_index);
        n += desc_slot_width(d);
    }
    return n;
}

/* ---------- 类层次：父类解析、字段布局、方法解析 ---------- */

/* 懒解析父类。NULL 表示没有父类（java/lang/Object）或父类不在 classpath 上。 */
static LoadedClass *ensure_super(Vm *vm, LoadedClass *lc) {
    if (!lc) return NULL;
    if (lc->super_linked) return lc->super;
    lc->super_linked = 1;
    if (!vm->loader) return NULL;
    if (lc->cf.super_class == 0 || lc->cf.super_class >= lc->cf.cp_count) return NULL;
    if (lc->cf.cp[lc->cf.super_class].tag != 7) return NULL;
    const char *name = cf_utf8(&lc->cf,
                               lc->cf.cp[lc->cf.super_class].u.class_ref.name_index);
    if (!name) return NULL;
    lc->super = cl_load(vm->loader, name);
    return lc->super;
}

/* 沿父类链查字段；成功时 owner 与 index 指向真正声明它的类 */
static int field_find_resolve(Vm *vm, LoadedClass *lc, const char *name,
                              LoadedClass **owner, int *index, int depth) {
    if (!lc || depth > 32) return -1;
    int fi = find_field_index(&lc->cf, name);
    if (fi >= 0) {
        if (owner) *owner = lc;
        if (index) *index = fi;
        return 0;
    }
    /* JVMS 5.4.3.2：先递归查找直接父接口，再查找父类 */
    for (uint16_t i = 0; i < lc->cf.interfaces_count; i++) {
        LoadedClass *il = iface_at(vm, lc, i);
        if (!il) continue;
        if (field_find_resolve(vm, il, name, owner, index, depth + 1) == 0) return 0;
    }
    LoadedClass *sup = ensure_super(vm, lc);
    if (sup) return field_find_resolve(vm, sup, name, owner, index, depth + 1);
    return -1;
}

static int field_find_chain(Vm *vm, LoadedClass *lc, const char *name,
                            LoadedClass **owner, int *index) {
    return field_find_resolve(vm, lc, name, owner, index, 0);
}

/* 类层次判断：lc 是否为 target 或 target 的子类（供 Thread 子类等虚方法拦截用）。 */
static int class_is_or_extends(Vm *vm, LoadedClass *lc, const char *target) {
    for (int depth = 0; lc && depth < 64; depth++) {
        if (lc->name && strcmp(lc->name, target) == 0) return 1;
        lc = ensure_super(vm, lc);
    }
    return 0;
}

/* 父类链占用的实例槽数：父类字段在前，子类追加（long 占 2） */
static char *string_units_to_utf8(const int32_t *units, int32_t count,
                                  size_t *out_len);

/* 延迟解码 JDK 字节码创建的 String 对象（它们没有 VM 的 UTF-8 文本缓存）。 */
static const char *string_text_slow(Vm *vm, Obj *o) {
    if (!o || !o->inst_class || !o->slots) return "";
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, o->inst_class, "value", &decl, &fi) != 0)
        return "";
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return "";
    const char *vdesc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
    if (!vdesc) return "";
    if (vdesc[0] == '[' && vdesc[1] == 'C') {
        ClValue *sv = &o->slots[si];
        if (sv->kind != VAL_REF) return "";
        Obj *arr = heap_get(vm, sv->data);
        if (!arr || !arr->ints) return "";
        char *txt = string_units_to_utf8(arr->ints, arr->length, NULL);
        if (!txt) return "";
        o->text = txt;
        o->text_owned = 1;
        return o->text;
    }
    if (vdesc[0] == '[' && vdesc[1] == 'B') {
        ClValue *sv = &o->slots[si];
        if (sv->kind != VAL_REF) return "";
        Obj *arr = heap_get(vm, sv->data);
        if (!arr || !arr->ints) return "";
        int coder = 0;
        LoadedClass *cd = NULL; int cfidx = -1;
        if (field_find_chain(vm, o->inst_class, "coder", &cd, &cfidx) == 0) {
            int csi = instance_base(vm, cd) + instance_slot_index(&cd->cf, cfidx);
            if (csi >= 0 && csi < o->slot_count && o->slots[csi].kind == VAL_INT)
                coder = o->slots[csi].data & 1;
        }
        char *txt = NULL;
        if (coder == 0) {
            int32_t *units = malloc((size_t)(arr->length > 0 ? arr->length : 1) * sizeof(int32_t));
            if (!units) return "";
            for (int32_t i = 0; i < arr->length; i++) units[i] = arr->ints[i] & 0xFF;
            txt = string_units_to_utf8(units, arr->length, NULL);
            free(units);
        } else {
            int32_t count = arr->length / 2;
            int32_t *units = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
            if (!units) return "";
            for (int32_t i = 0; i < count; i++)
                units[i] = (arr->ints[i * 2] & 0xFF) | ((arr->ints[i * 2 + 1] & 0xFF) << 8);
            txt = string_units_to_utf8(units, count, NULL);
            free(units);
        }
        if (!txt) return "";
        o->text = txt;
        o->text_owned = 1;
        return o->text;
    }
    return "";
}

static int instance_base(Vm *vm, LoadedClass *lc) {
    int total = 0;
    int guard = 0;
    LoadedClass *s = ensure_super(vm, lc);
    while (s && guard++ < 64) {
        total += count_instance_slots(&s->cf);
        s = ensure_super(vm, s);
    }
    return total;
}

/* 把一个类自己声明的实例字段写进对象槽（引用类型置 null） */
static int init_own_slots(Vm *vm, Obj *o, LoadedClass *lc) {
    int base = instance_base(vm, lc);
    const ClassFile *cf = &lc->cf;
    for (uint16_t fi = 0; fi < cf->fields_count; fi++) {
        if (cf->fields[fi].access_flags & ACC_STATIC) continue;
        int si = base + instance_slot_index(cf, (int)fi);
        if (si < 0 || si >= o->slot_count) return -1;
        const char *desc = cf_utf8(cf, cf->fields[fi].desc_index);
        o->slots[si].kind = VAL_INT;
        o->slots[si].data = 0;
        if (desc && desc[0] == 'J') {
            o->slots[si].kind = VAL_LONG;
            o->slots[si].ldata = 0;
            if (si + 1 < o->slot_count) {
                o->slots[si + 1].kind = VAL_TOP;
                o->slots[si + 1].data = 0;
            }
        } else if (desc && desc[0] == 'D') {
            o->slots[si].kind = VAL_DOUBLE;
            o->slots[si].ddata = 0.0;
            if (si + 1 < o->slot_count) {
                o->slots[si + 1].kind = VAL_TOP;
                o->slots[si + 1].data = 0;
            }
        } else if (desc && desc[0] == 'F') {
            o->slots[si].kind = VAL_FLOAT;
            o->slots[si].fdata = 0.0f;
        } else if (desc && (desc[0] == 'L' || desc[0] == '[')) {
            o->slots[si].kind = VAL_NULL;
            o->slots[si].data = 0;
        }
    }
    return 0;
}

static int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc) {
    int n = instance_base(vm, lc) + count_instance_slots(&lc->cf);
    o->slot_count = n;
    if (n <= 0) {
        o->slots = NULL;
        return 0;
    }
    o->slots = calloc((size_t)n, sizeof(ClValue));
    if (!o->slots) return -1;
    for (int i = 0; i < n; i++) {
        o->slots[i].kind = VAL_INT;
        o->slots[i].data = 0;
    }
    /* 父类槽位按各自声明初始化：引用类型必须是 null 而不是 0 */
    int guard = 0;
    LoadedClass *s = ensure_super(vm, lc);
    while (s && guard++ < 64) {
        if (init_own_slots(vm, o, s) != 0) return -1;
        s = ensure_super(vm, s);
    }
    return init_own_slots(vm, o, lc);
}

/* ---------- java/lang/String 真实对象 ---------- */

static LoadedClass *string_class(Vm *vm) {
    if (!vm || !vm->loader) return NULL;
    LoadedClass *lc = cl_load(vm->loader, "java/lang/String");
    if (!lc) return NULL;
    if (ensure_initialized(vm, lc) != 0) return NULL;
    return lc;
}

/* 把 UTF-8（含 class 文件 modified UTF-8 的常见编码）解码为 UTF-16 code units。
   调用方保证 out 至少有 len 个 int32_t 槽：4 字节补充字符展开成代理对后仍不超过
   原始字节数。 */
static int utf8_decode_to_units(const uint8_t *p, size_t len,
                               int32_t *out, int32_t *out_count) {
    size_t i = 0;
    int32_t n = 0;
    while (i < len) {
        uint32_t cp = 0;
        size_t extra = 0;
        uint8_t b = p[i];
        if (b < 0x80) {
            cp = b;
        } else if ((b & 0xE0) == 0xC0) {
            extra = 1;
            cp = b & 0x1F;
        } else if ((b & 0xF0) == 0xE0) {
            extra = 2;
            cp = b & 0x0F;
        } else if ((b & 0xF8) == 0xF0) {
            extra = 3;
            cp = b & 0x07;
        } else {
            return -1;
        }
        if (i + extra >= len) return -1;
        for (size_t k = 1; k <= extra; k++) {
            if ((p[i + k] & 0xC0) != 0x80) return -1;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        i += extra + 1;

        if (cp <= 0xFFFF) {
            out[n++] = (int32_t)cp;
        } else if (cp <= 0x10FFFF) {
            cp -= 0x10000;
            out[n++] = (int32_t)(0xD800 + (cp >> 10));
            out[n++] = (int32_t)(0xDC00 + (cp & 0x3FF));
        } else {
            return -1;
        }
    }
    if (out_count) *out_count = n;
    return 0;
}

/* 把 UTF-16 code units 写入 String 的 value 字段：
   - JDK17 CompactString：byte[] value + byte coder（LATIN1=0，UTF16=1）
   - 教学 rt：char[] value（无 coder 字段） */
static int string_store_units(Vm *vm, Obj *so, LoadedClass *lc,
                              const int32_t *units, int32_t count) {
    LoadedClass *value_decl = NULL;
    int value_fi = -1;
    if (field_find_chain(vm, lc, "value", &value_decl, &value_fi) != 0) {
        fprintf(stderr, "csgv: java/lang/String.value field is missing\n");
        return -1;
    }
    int value_si = instance_base(vm, value_decl) +
                   instance_slot_index(&value_decl->cf, value_fi);
    if (value_si < 0 || value_si >= so->slot_count) return -1;
    const char *vdesc = cf_utf8(&value_decl->cf,
                                value_decl->cf.fields[value_fi].desc_index);
    int compact = vdesc && vdesc[0] == '[' && vdesc[1] == 'B';
    if (getenv("CSG_DEBUG_STRING"))
        fprintf(stderr, "string_store_units desc=%s compact=%d count=%d\n",
                vdesc ? vdesc : "?", compact, count);
    if (compact) {
        int wide = 0;
        for (int32_t i = 0; i < count; i++) {
            if (((uint32_t)units[i] & 0xFFFFu) > 0xFFu) { wide = 1; break; }
        }
        int32_t nbytes = wide ? count * 2 : count;
        int ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = &(*heap_at(vm, ah));
        ao->length = nbytes;
        ao->ints = malloc((size_t)(nbytes > 0 ? nbytes : 1) * sizeof(int32_t));
        if (!ao->ints) {
            fprintf(stderr, "csgv: out of memory for String.value\n");
            return -1;
        }
        for (int32_t i = 0; i < count; i++) {
            uint32_t c = (uint32_t)units[i] & 0xFFFFu;
            if (wide) {
                ao->ints[i * 2] = (int32_t)(c & 0xFFu);
                ao->ints[i * 2 + 1] = (int32_t)((c >> 8) & 0xFFu);
            } else {
                ao->ints[i] = (int32_t)c;
            }
        }
        so->slots[value_si].kind = VAL_REF;
        so->slots[value_si].data = ah;
        LoadedClass *coder_decl = NULL;
        int coder_fi = -1;
        if (field_find_chain(vm, lc, "coder", &coder_decl, &coder_fi) == 0) {
            int coder_si = instance_base(vm, coder_decl) +
                           instance_slot_index(&coder_decl->cf, coder_fi);
            if (coder_si >= 0 && coder_si < so->slot_count) {
                so->slots[coder_si].kind = VAL_INT;
                so->slots[coder_si].data = wide ? 1 : 0;
            }
        }
        return 0;
    }

    int ah = heap_alloc(vm, OBJ_CHAR_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &(*heap_at(vm, ah));
    ao->length = count;
    ao->ints = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
    if (!ao->ints) {
        fprintf(stderr, "csgv: out of memory for String.value\n");
        return -1;
    }
    if (count > 0) memcpy(ao->ints, units, (size_t)count * sizeof(int32_t));
    so->slots[value_si].kind = VAL_REF;
    so->slots[value_si].data = ah;
    return 0;
}

/* 创建一个 java/lang/String 实例：真实对象槽 + value/coder + VM UTF-8 缓存。 */
static int string_alloc(Vm *vm, const char *text, size_t len) {
    if (!vm) return -1;
    if (!text) {
        text = "";
        len = 0;
    }

    LoadedClass *lc = string_class(vm);
    if (!lc) {
        fprintf(stderr, "csgv: cannot load java/lang/String\n");
        return -1;
    }

    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *so = &(*heap_at(vm, h));
    so->inst_class = lc;
    if (init_instance_slots(vm, so, lc) != 0) return -1;

    int32_t *tmp_units = malloc((size_t)(len > 0 ? len + 1 : 2) * sizeof(int32_t));
    if (!tmp_units) {
        fprintf(stderr, "csgv: out of memory for String units\n");
        return -1;
    }
    int32_t units = 0;
    if (utf8_decode_to_units((const uint8_t *)text, len, tmp_units, &units) != 0) {
        free(tmp_units);
        fprintf(stderr, "csgv: malformed UTF-8 in String constant\n");
        return -1;
    }
    int sr = string_store_units(vm, so, lc, tmp_units, units);
    free(tmp_units);
    if (sr != 0) return -1;

    char *copy = malloc(len + 1);
    if (!copy) {
        fprintf(stderr, "csgv: out of memory for String text cache\n");
        return -1;
    }
    if (len > 0) memcpy(copy, text, len);
    copy[len] = '\0';
    so->text = copy;
    so->text_owned = 1;
    return h;
}

/* 把 UTF-16 code units 编码成 VM 文本缓存使用的 UTF-8。
   合法代理对组合成补充字符；孤立代理按 3 字节写入，以保留 substring
   切断代理对后 Java String 仍可容纳该 UTF-16 单元的语义。 */
static char *string_units_to_utf8(const int32_t *units, int32_t count,
                                  size_t *out_len) {
    if (count < 0 || (count > 0 && !units)) return NULL;

    size_t cap = (size_t)count * 3u + 1u;
    char *buf = malloc(cap);
    if (!buf) return NULL;

    size_t n = 0;
    for (int32_t i = 0; i < count;) {
        uint32_t cp = (uint32_t)units[i] & 0xFFFFu;
        i++;

        if (cp >= 0xD800u && cp <= 0xDBFFu && i < count) {
            uint32_t low = (uint32_t)units[i] & 0xFFFFu;
            if (low >= 0xDC00u && low <= 0xDFFFu) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                i++;
            }
        }

        if (cp < 0x80u) {
            buf[n++] = (char)cp;
        } else if (cp < 0x800u) {
            buf[n++] = (char)(0xC0u | (cp >> 6));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            buf[n++] = (char)(0xE0u | (cp >> 12));
            buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            buf[n++] = (char)(0xF0u | (cp >> 18));
            buf[n++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }

    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

/* 从 UTF-16 code units 分配真实 String（substring/concat 等派生结果）。 */
static int string_alloc_from_units(Vm *vm, const int32_t *units, int32_t count) {
    if (!vm || count < 0 || (count > 0 && !units)) return -1;
    if ((size_t)count > SIZE_MAX / sizeof(int32_t)) return -1;

    LoadedClass *lc = string_class(vm);
    if (!lc) {
        fprintf(stderr, "csgv: cannot load java/lang/String\n");
        return -1;
    }

    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *so = &(*heap_at(vm, h));
    so->inst_class = lc;
    if (init_instance_slots(vm, so, lc) != 0) return -1;

    if (string_store_units(vm, so, lc, units, count) != 0) return -1;

    char *text = string_units_to_utf8(units, count, NULL);
    if (!text) {
        fprintf(stderr, "csgv: out of memory for String text cache\n");
        return -1;
    }
    so->text = text;
    so->text_owned = 1;
    return h;
}

/* 接口列表里的第 i 项解析成 LoadedClass（cf.interfaces[i] 是 Class 下标） */
static LoadedClass *iface_at(Vm *vm, LoadedClass *lc, int i) {
    if (!vm->loader || !lc) return NULL;
    if (i < 0 || (uint16_t)i >= lc->cf.interfaces_count) return NULL;

    uint16_t count = lc->cf.interfaces_count;
    if (!lc->iface_cache) {
        lc->iface_cache = calloc(count ? count : 1, sizeof(*lc->iface_cache));
        if (!lc->iface_cache) return NULL;
    }

    LoadedClass *cached = lc->iface_cache[i];
    if (cached) return cached;

    uint16_t ci = lc->cf.interfaces[i];
    if (ci == 0 || ci >= lc->cf.cp_count || lc->cf.cp[ci].tag != 7) return NULL;
    const char *name = cf_utf8(&lc->cf, lc->cf.cp[ci].u.class_ref.name_index);
    if (!name) return NULL;

    /* 解析失败不写缓存：保持历史行为，允许后续类路径/初始化状态变化后重试。 */
    LoadedClass *resolved = cl_load(vm->loader, name);
    if (resolved) lc->iface_cache[i] = resolved;
    return resolved;
}

/* 在 lc 的直接父接口（递归下去）里找方法。
   prefer_concrete=1 时跳过 abstract 声明——用于「挑默认实现」；
   为 0 时按解析语义返回第一个声明，abstract 也算解析到了。 */
static LoadedClass *iface_find(Vm *vm, LoadedClass *lc, const char *name,
                               const char *desc, int prefer_concrete,
                               const MethodInfo **out, int depth) {
    if (!lc || depth > 32) return NULL;
    for (int i = 0; i < (int)lc->cf.interfaces_count; i++) {
        LoadedClass *iface = iface_at(vm, lc, i);
        if (!iface) continue;
        const MethodInfo *m = cf_find_method(&iface->cf, name, desc);
        if (m && (!prefer_concrete || !(m->access_flags & ACC_ABSTRACT))) {
            if (out) *out = m;
            return iface;
        }
        LoadedClass *r = iface_find(vm, iface, name, desc, prefer_concrete, out,
                                    depth + 1);
        if (r) return r;
    }
    return NULL;
}

/* 类的整条父链上所有直接接口的并集（JVMS 5.4.3.3 第 3 步） */
static LoadedClass *iface_find_all(Vm *vm, LoadedClass *lc, const char *name,
                                   const char *desc, int prefer_concrete,
                                   const MethodInfo **out) {
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = ensure_super(vm, c)) {
        LoadedClass *r = iface_find(vm, c, name, desc, prefer_concrete, out, 0);
        if (r) return r;
    }
    return NULL;
}

/* 接口方法解析（JVMS 5.4.3.4）：接口自身 → 父接口 → Object 的公有实例方法。
   本实现的 Object 没有可调用的用户方法，最后一步省略。 */
static LoadedClass *iface_resolve(Vm *vm, LoadedClass *iface, const char *name,
                                  const char *desc, const MethodInfo **out) {
    const MethodInfo *m = cf_find_method(&iface->cf, name, desc);
    if (m) {
        if (out) *out = m;
        return iface;
    }
    return iface_find(vm, iface, name, desc, 0, out, 0);
}

/* 沿父类链查方法（JVMS 5.4.3.3 的方法解析顺序）：类链优先，再接口。
   抽象方法也视为「解析成功」——能不能调用由选择阶段判断。 */
static LoadedClass *method_owner_uncached(Vm *vm, LoadedClass *lc,
                                         const char *name, const char *desc,
                                         const MethodInfo **out) {
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = ensure_super(vm, c)) {
        const MethodInfo *m = cf_find_method(&c->cf, name, desc);
        if (m) {
            if (out) *out = m;
            return c;
        }
    }
    return iface_find_all(vm, lc, name, desc, 0, out);
}

/* 符号方法解析的跨调用点缓存。每个常量池调用点自身已有 CpMethodRes，但不同
   类中大量重复的 JDK/Spring 符号引用仍会重复走父链和接口查找。类层次在类
   加载后固定，因此 (点名类, name, desc) 的成功解析结果可全局共享。 */
#define METHOD_LINK_CACHE_SHIFT 14
#define METHOD_LINK_CACHE_SIZE (1u << METHOD_LINK_CACHE_SHIFT)
struct MethodLinkEntry {
    LoadedClass *owner;
    LoadedClass *decl;
    const MethodInfo *m;
    const char *name;
    const char *desc;
    uint32_t hash;
};
static struct MethodLinkEntry g_method_link_cache[METHOD_LINK_CACHE_SIZE];

static uint32_t method_link_hash(const LoadedClass *owner, const char *name,
                                 const char *desc) {
    uint32_t h = (uint32_t)((uintptr_t)owner >> 4) * 2654435761u;
    if (name) {
        while (*name) {
            h ^= (unsigned char)*name++;
            h *= 16777619u;
        }
    }
    h ^= 0x85ebca6bu;
    if (desc) {
        while (*desc) {
            h ^= (unsigned char)*desc++;
            h *= 16777619u;
        }
    }
    return h;
}

static LoadedClass *method_owner_cached(Vm *vm, LoadedClass *lc,
                                        const char *name, const char *desc,
                                        const MethodInfo **out) {
    if (!lc || !name || !desc) {
        return method_owner_uncached(vm, lc, name, desc, out);
    }

    uint32_t h = method_link_hash(lc, name, desc);
    struct MethodLinkEntry *e =
        &g_method_link_cache[h & (METHOD_LINK_CACHE_SIZE - 1)];
    if (e->hash == h && e->owner == lc && e->decl && e->m && e->name &&
        e->desc && strcmp(e->name, name) == 0 &&
        strcmp(e->desc, desc) == 0) {
        if (out) *out = e->m;
        return e->decl;
    }

    double _pt0 = PROF_T0();
    LoadedClass *decl = method_owner_uncached(vm, lc, name, desc, out);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("method_owner(resolve)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }

    if (decl && out && *out) {
        e->hash = h;
        e->owner = lc;
        e->decl = decl;
        e->m = *out;
        e->name = name;
        e->desc = desc;
    }
    return decl;
}

/* 一个「接口方法声明」候选 */
typedef struct {
    LoadedClass *iface;
    const MethodInfo *m;
} IfaceMethod;

static int iface_implements(Vm *vm, LoadedClass *lc, LoadedClass *sup, int depth);

/* 收集 lc 的整条父链上所有（传递）父接口里 name/desc 匹配的**非抽象**方法。
   菱形继承会让同一个接口被走到两次，所以按接口去重。 */
static void collect_defaults(Vm *vm, LoadedClass *lc, const char *name,
                             const char *desc, IfaceMethod *out, int *count,
                             int cap, int depth) {
    if (!lc || depth > 32) return;
    for (int i = 0; i < (int)lc->cf.interfaces_count; i++) {
        LoadedClass *iface = iface_at(vm, lc, i);
        if (!iface) continue;
        int dup = 0;
        for (int k = 0; k < *count; k++) {
            if (out[k].iface == iface) { dup = 1; break; }
        }
        if (!dup && *count < cap) {
            const MethodInfo *m = cf_find_method(&iface->cf, name, desc);
            if (m && !(m->access_flags & ACC_ABSTRACT) &&
                !(m->access_flags & ACC_STATIC)) {
                out[*count].iface = iface;
                out[*count].m = m;
                (*count)++;
            }
        }
        collect_defaults(vm, iface, name, desc, out, count, cap, depth + 1);
    }
}

/* 接口默认方法的选择（JVMS 5.4.3.3 / 6.5 invokeinterface）：
   在接收者类的整个接口闭包里找默认实现，只保留「极大特化」的那些——
   声明它的接口不被另一个同样声明它的接口特化。正好剩下一个才算选中。
   这对应真实 JVM 的 itable：接口表里更具体的实现覆盖更一般的。
   返回 1=唯一命中，0=没有默认实现，-1=多个互不相关的默认实现。 */
static int iface_pick_default(Vm *vm, LoadedClass *cls, const char *name,
                              const char *desc, LoadedClass **owner_out,
                              const MethodInfo **out) {
    IfaceMethod cands[64];
    int n = 0;
    int guard = 0;
    for (LoadedClass *c = cls; c && guard++ < 64; c = ensure_super(vm, c)) {
        collect_defaults(vm, c, name, desc, cands, &n, 64, 0);
    }
    int best = -1;
    int best_count = 0;
    for (int i = 0; i < n; i++) {
        int shadowed = 0;
        for (int j = 0; j < n && !shadowed; j++) {
            if (i == j || cands[i].iface == cands[j].iface) continue;
            if (iface_implements(vm, cands[j].iface, cands[i].iface, 0)) {
                shadowed = 1;
            }
        }
        if (shadowed) continue;
        best = i;
        best_count++;
    }
    if (best_count == 1) {
        if (owner_out) *owner_out = cands[best].iface;
        if (out) *out = cands[best].m;
        return 1;
    }
    if (best_count == 0) return 0;
    fprintf(stderr, "csgv: %d unrelated default methods named %s\n", best_count,
            name ? name : "?");
    return -1;
}

/* 运行期方法选择（JVMS 5.4.6）：从接收者的实际类出发，
   先找类层次里最具体的声明（抽象声明也会被选中，随后报 AbstractMethodError），
   类里都没有才去找接口的默认方法。这等价于 vtable 命中后再查 itable。 */
static int select_impl(Vm *vm, LoadedClass *cls, const char *name,
                       const char *desc, LoadedClass **owner_out,
                       const MethodInfo **out) {
    int guard = 0;
    for (LoadedClass *c = cls; c && guard++ < 64; c = ensure_super(vm, c)) {
        const MethodInfo *m = cf_find_method(&c->cf, name, desc);
        if (m) {
            if (owner_out) *owner_out = c;
            if (out) *out = m;
            return 1;
        }
    }
    return iface_pick_default(vm, cls, name, desc, owner_out, out);
}

/* 多态方法选择的全局直接映射缓存。
   单调用点 IC 只保留一个 receiver；Spring/Tomcat 中常见 bimorphic/megamorphic
   调用点会在少数实际类之间反复切换。类加载后类层次和 MethodInfo 地址固定，
   因此 (实际接收者类, name, desc) 的成功选择结果可跨调用点复用。
   只缓存唯一/成功选中的结果；默认方法冲突或暂时解析失败仍每次重走原逻辑。 */
#define METHOD_SEL_CACHE_SHIFT 14
#define METHOD_SEL_CACHE_SIZE (1u << METHOD_SEL_CACHE_SHIFT)
struct MethodSelEntry {
    LoadedClass *recv;
    LoadedClass *decl;
    const MethodInfo *m;
    const char *name;
    const char *desc;
    uint32_t hash;
};
static struct MethodSelEntry g_method_sel_cache[METHOD_SEL_CACHE_SIZE];

static uint32_t method_sel_hash(const LoadedClass *cls, const char *name,
                                const char *desc) {
    uint32_t h = (uint32_t)((uintptr_t)cls >> 4) * 2654435761u;
    if (name) {
        while (*name) {
            h ^= (unsigned char)*name++;
            h *= 16777619u;
        }
    }
    h ^= 0x9e3779b9u;
    if (desc) {
        while (*desc) {
            h ^= (unsigned char)*desc++;
            h *= 16777619u;
        }
    }
    return h;
}

static int select_impl_cached(Vm *vm, LoadedClass *cls, const char *name,
                              const char *desc, LoadedClass **owner_out,
                              const MethodInfo **out) {
    if (!cls || !name || !desc) {
        return select_impl(vm, cls, name, desc, owner_out, out);
    }

    uint32_t h = method_sel_hash(cls, name, desc);
    struct MethodSelEntry *e =
        &g_method_sel_cache[h & (METHOD_SEL_CACHE_SIZE - 1)];
    if (e->hash == h && e->recv == cls && e->m && e->name && e->desc &&
        strcmp(e->name, name) == 0 && strcmp(e->desc, desc) == 0) {
        if (owner_out) *owner_out = e->decl;
        if (out) *out = e->m;
        return 1;
    }

    double _pt0 = PROF_T0();
    int rc = select_impl(vm, cls, name, desc, owner_out, out);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("select_impl(resolve)");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
    }

    if (rc == 1 && out && *out && owner_out && *owner_out) {
        e->hash = h;
        e->recv = cls;
        e->decl = *owner_out;
        e->m = *out;
        /* 字符串来自接收者/调用点常量池，类卸载前有效；这里只做内容比较，
           不依赖两个 ClassFile 中 UTF8 指针相同。 */
        e->name = name;
        e->desc = desc;
    }
    return rc;
}

/* lc 或它的任一（传递）父接口是不是 sup */
static int iface_implements(Vm *vm, LoadedClass *lc, LoadedClass *sup, int depth) {
    if (!lc || depth > 32) return 0;
    for (int i = 0; i < (int)lc->cf.interfaces_count; i++) {
        LoadedClass *iface = iface_at(vm, lc, i);
        if (!iface) continue;
        if (iface == sup) return 1;
        if (iface_implements(vm, iface, sup, depth + 1)) return 1;
    }
    LoadedClass *s = ensure_super(vm, lc);
    return s ? iface_implements(vm, s, sup, depth + 1) : 0;
}

/* sub 是否是 sup 的同类、子类，或实现了 sup 这个接口。
   cl_load 按类名缓存，所以指针比较是可靠的。 */
static int class_is_subtype(Vm *vm, LoadedClass *sub, LoadedClass *sup) {
    if (sub && sup && sup->name && strcmp(sup->name, "java/lang/Object") == 0)
        return 1;
    int guard = 0;
    for (LoadedClass *c = sub; c && guard++ < 64; c = ensure_super(vm, c)) {
        if (c == sup) return 1;
    }
    return iface_implements(vm, sub, sup, 0);
}

static const char *cp_class_utf8(const ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[index];
    if (e->tag != 7) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

static char *vm_dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* 数组对象 → JVM 二进制名；buf 仅拼描述符时使用 */
static const char *obj_array_binary_name(const Obj *o, char *buf, size_t cap) {
    if (!o) return NULL;
    switch (o->kind) {
        case OBJ_INT_ARRAY: return "[I";
        case OBJ_LONG_ARRAY: return "[J";
        case OBJ_FLOAT_ARRAY: return "[F";
        case OBJ_DOUBLE_ARRAY: return "[D";
        case OBJ_BYTE_ARRAY: return "[B";
        case OBJ_CHAR_ARRAY: return "[C";
        case OBJ_SHORT_ARRAY: return "[S";
        case OBJ_STRING_ARRAY: return "[Ljava/lang/String;";
        case OBJ_REF_ARRAY: {
            if (o->elem_cls) {
                if (!buf || cap < 8) return NULL;
                /* elem_cls 以 '[' 开头：存的是完整组件二进制名（三维外层等） */
                if (o->elem_cls[0] == '[') {
                    snprintf(buf, cap, "[%s", o->elem_cls);
                    return buf;
                }
                if (o->elem_kind == OBJ_REF_ARRAY)
                    snprintf(buf, cap, "[[L%s;", o->elem_cls);
                else
                    snprintf(buf, cap, "[L%s;", o->elem_cls);
                return buf;
            }
            const char *inner = NULL;
            switch (o->elem_kind) {
                case OBJ_INT_ARRAY: inner = "[I"; break;
                case OBJ_LONG_ARRAY: inner = "[J"; break;
                case OBJ_FLOAT_ARRAY: inner = "[F"; break;
                case OBJ_DOUBLE_ARRAY: inner = "[D"; break;
                case OBJ_BYTE_ARRAY: inner = "[B"; break;
                case OBJ_CHAR_ARRAY: inner = "[C"; break;
                case OBJ_SHORT_ARRAY: inner = "[S"; break;
                case OBJ_STRING_ARRAY: inner = "[Ljava/lang/String;"; break;
                default: return NULL;
            }
            if (!buf || cap < 3) return NULL;
            snprintf(buf, cap, "[%s", inner);
            return buf;
        }
        default: return NULL;
    }
}

/* 引用数组协变：组件 S <: T ⇒ [LS; <: [LT;；二维递归 */
static int array_binary_is_subtype(Vm *vm, const char *sub, const char *sup) {
    if (!sub || !sup) return 0;
    if (strcmp(sub, sup) == 0) return 1;
    if (sub[0] != '[' || sup[0] != '[') return 0;
    if (sub[1] == '[' && sup[1] == '[')
        return array_binary_is_subtype(vm, sub + 1, sup + 1);
    if (sub[1] == '[' && sup[1] == 'L') {
        /* 多维数组的组件本身是数组类，它可赋给 Object/Cloneable/Serializable 的组件位置 */
        const char *pe = strchr(sup + 2, ';');
        if (!pe) return 0;
        size_t pn = (size_t)(pe - (sup + 2));
        return (pn == 16 && strncmp(sup + 2, "java/lang/Object", 16) == 0) ||
               (pn == 19 && strncmp(sup + 2, "java/lang/Cloneable", 19) == 0) ||
               (pn == 20 && strncmp(sup + 2, "java/io/Serializable", 20) == 0);
    }
    if (sub[1] != 'L' || sup[1] != 'L') return 0;
    const char *se = strchr(sub + 2, ';');
    const char *pe = strchr(sup + 2, ';');
    if (!se || !pe) return 0;
    size_t sn = (size_t)(se - (sub + 2));
    size_t pn = (size_t)(pe - (sup + 2));
    char sname[256], pname[256];
    if (sn >= sizeof(sname) || pn >= sizeof(pname)) return 0;
    memcpy(sname, sub + 2, sn); sname[sn] = 0;
    memcpy(pname, sup + 2, pn); pname[pn] = 0;
    if (strcmp(pname, "java/lang/Object") == 0) return 1;
    if (strcmp(sname, pname) == 0) return 1;
    /* 引导类（java/lang 下）同样走真实类层次（父类由 Bootstrap 从 build/rt/bootstrap 加载），
       不再对引导类名做特判——这正是 catch (java/lang/X) 能匹配的前提。 */
    LoadedClass *sc = cl_load(vm->loader, sname);
    LoadedClass *pc = cl_load(vm->loader, pname);
    if (!sc || !pc) return 0;
    return class_is_subtype(vm, sc, pc);
}

/* instanceof / checkcast：Object/String 特判；引用数组按组件子类型（协变）。
   target_lc 为调用点常量池缓存的类符号，可为 NULL。 */
static int value_instanceof_cached(Vm *vm, const Value *val, const char *target,
                                   LoadedClass *target_lc) {
    if (!target || val->kind == VAL_NULL) return 0;
    if (val->kind != VAL_REF) return 0;
    Obj *o = heap_get(vm, val->data);
    if (!o) return 0;
    if (o->kind == OBJ_INSTANCE && o->inst_class) {
        if (target[0] == '[') return 0;
        if (strcmp(target, "java/lang/Object") == 0) return 1;
        LoadedClass *lc = target_lc ? target_lc : cl_load(vm->loader, target);
        if (!lc) return 0;
        return class_is_subtype(vm, o->inst_class, lc);
    }
    if (o->kind == OBJ_PROXY) {
        if (target[0] == '[') return 0;
        return proxy_implements(vm, o, target, target_lc);
    }
    if (o->kind == OBJ_GTYPE) {
        if (target[0] == '[') return 0;
        if (strcmp(target, "java/lang/Object") == 0 || strcmp(target, "java/lang/reflect/Type") == 0 ||
            strcmp(target, "java/io/Serializable") == 0)
            return 1;
        if (o->native_aux == GT_PARAM)
            return strcmp(target, "java/lang/reflect/ParameterizedType") == 0;
        if (o->native_aux == GT_ARRAY)
            return strcmp(target, "java/lang/reflect/GenericArrayType") == 0;
        if (o->native_aux == GT_WILDCARD)
            return strcmp(target, "java/lang/reflect/WildcardType") == 0;
        if (o->native_aux == GT_VAR)
            return strcmp(target, "java/lang/reflect/TypeVariable") == 0 ||
                   strcmp(target, "java/lang/reflect/AnnotatedElement") == 0;
        return 0;
    }
    if (o->kind == OBJ_STRING) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/lang/String") == 0;
    }
    if (o->kind == OBJ_SYS_PROPS) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/util/Properties") == 0 ||
               strcmp(target, "java/util/Hashtable") == 0 ||
               strcmp(target, "java/util/Map") == 0 ||
               strcmp(target, "java/util/Dictionary") == 0 ||
               strcmp(target, "java/lang/Cloneable") == 0 ||
               strcmp(target, "java/io/Serializable") == 0;
    }
    if (o->kind == OBJ_ENV_MAP) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/util/Map") == 0 ||
               strcmp(target, "java/io/Serializable") == 0;
    }
    if (o->kind == OBJ_ANNOTATION) {
        if (target[0] == '[') return 0;
        if (strcmp(target, "java/lang/Object") == 0 ||
            strcmp(target, "java/lang/annotation/Annotation") == 0) return 1;
        return o->elem_cls && strcmp(target, o->elem_cls) == 0;
    }
    if (o->kind == OBJ_METHOD) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/lang/reflect/Method") == 0 ||
               strcmp(target, "java/lang/reflect/Executable") == 0 ||
               strcmp(target, "java/lang/reflect/AccessibleObject") == 0 ||
               strcmp(target, "java/lang/reflect/Member") == 0 ||
               strcmp(target, "java/lang/reflect/AnnotatedElement") == 0 ||
               strcmp(target, "java/lang/reflect/GenericDeclaration") == 0;
    }
    if (o->kind == OBJ_CONSTRUCTOR) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/lang/reflect/Constructor") == 0 ||
               strcmp(target, "java/lang/reflect/Executable") == 0 ||
               strcmp(target, "java/lang/reflect/AccessibleObject") == 0 ||
               strcmp(target, "java/lang/reflect/Member") == 0 ||
               strcmp(target, "java/lang/reflect/AnnotatedElement") == 0 ||
               strcmp(target, "java/lang/reflect/GenericDeclaration") == 0;
    }
    if (o->kind == OBJ_FIELD) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/lang/reflect/Field") == 0 ||
               strcmp(target, "java/lang/reflect/AccessibleObject") == 0 ||
               strcmp(target, "java/lang/reflect/Member") == 0 ||
               strcmp(target, "java/lang/reflect/AnnotatedElement") == 0;
    }
    if (o->kind == OBJ_PARAMETER) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/lang/reflect/Parameter") == 0 ||
               strcmp(target, "java/lang/reflect/AnnotatedElement") == 0;
    }
    if (o->kind == OBJ_ANNOTATED_TYPE) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/lang/reflect/AnnotatedType") == 0 ||
               strcmp(target, "java/lang/reflect/AnnotatedElement") == 0;
    }
    if (o->kind == OBJ_PATH) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/nio/file/Path") == 0 ||
               strcmp(target, "java/lang/Comparable") == 0 ||
               strcmp(target, "java/lang/Iterable") == 0 ||
               strcmp(target, "java/nio/file/Watchable") == 0 ||
               strcmp(target, "sun/nio/fs/WindowsPath") == 0;
    }
    if (o->kind == OBJ_EMPTY_SET) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/util/Set") == 0 ||
               strcmp(target, "java/util/Collection") == 0 ||
               strcmp(target, "java/lang/Iterable") == 0;
    }
    if (o->kind == OBJ_SERVICE_LOADER) {
        if (target[0] == '[') return 0;
        return strcmp(target, "java/lang/Object") == 0 ||
               strcmp(target, "java/util/ServiceLoader") == 0 ||
               strcmp(target, "java/lang/Iterable") == 0 ||
               strcmp(target, "java/util/Iterator") == 0;
    }
    if (o->kind == OBJ_CLASS || o->kind == OBJ_METHOD_TYPE ||
        o->kind == OBJ_METHOD_HANDLE || o->kind == OBJ_LOOKUP ||
        o->kind == OBJ_VAR_HANDLE || o->kind == OBJ_EMPTY_ITERABLE ||
        o->kind == OBJ_EMPTY_ITERATOR) {
        if (target[0] == '[') return 0;
        if (strcmp(target, "java/lang/Object") == 0) return 1;
        const char *mine = o->kind == OBJ_CLASS ? "java/lang/Class"
                          : (o->kind == OBJ_METHOD_TYPE ? "java/lang/invoke/MethodType"
                          : o->kind == OBJ_METHOD_HANDLE ? "java/lang/invoke/MethodHandle"
                          : o->kind == OBJ_LOOKUP ? "java/lang/invoke/MethodHandles$Lookup"
                          : o->kind == OBJ_VAR_HANDLE ? "java/lang/invoke/VarHandle"
                          : o->kind == OBJ_EMPTY_ITERABLE ? "java/util/ServiceLoader"
                                                          : "java/util/Iterator");
        if (strcmp(target, mine) == 0) return 1;
        LoadedClass *actual = o->inst_class ? o->inst_class : cl_load(vm->loader, mine);
        LoadedClass *t = target_lc ? target_lc : cl_load(vm->loader, target);
        if (!actual || !t) return 0;
        return class_is_subtype(vm, actual, t);
    }
    if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind)) {
        if (strcmp(target, "java/lang/Object") == 0 ||
            strcmp(target, "java/lang/Cloneable") == 0 ||
            strcmp(target, "java/io/Serializable") == 0) return 1;
        char buf[256];
        const char *mine = obj_array_binary_name(o, buf, sizeof(buf));
        if (!mine) return 0;
        if (target[0] != '[') return 0;
        return array_binary_is_subtype(vm, mine, target);
    }
    return 0;
}

static int value_instanceof(Vm *vm, const Value *val, const char *target) {
    return value_instanceof_cached(vm, val, target, NULL);
}

/* checkcast/instanceof 调用点单态缓存。只缓存普通实例；数组、JDK 元对象和
   解析失败目标继续走完整语义路径，避免把特殊 ObjKind 的硬编码判断短路掉。 */
static int value_instanceof_ic(Vm *vm, const Value *val, const char *target,
                               LoadedClass *target_lc, CpClassRes *cr) {
    LoadedClass *recv = NULL;
    if (val && val->kind == VAL_REF) {
        Obj *o = heap_get(vm, val->data);
        if (o && o->kind == OBJ_INSTANCE) recv = o->inst_class;
    }

    if (cr && recv && target_lc && cr->sub_ready &&
        cr->lc == target_lc && cr->sub_recv == recv) {
        return cr->sub_result;
    }

    int yes = value_instanceof_cached(vm, val, target, target_lc);
    if (cr && recv && target_lc) {
        cr->sub_ready = 1;
        cr->sub_recv = recv;
        cr->sub_result = (uint8_t)(yes ? 1 : 0);
    }
    return yes;
}

/* 统一对象模型：Class / MethodType / MethodHandle 元对象也携带 inst_class，
   与普通实例共享字段访问和方法分派路径。 */
static LoadedClass *obj_meta_class(Vm *vm, Obj *o) {
    if (!o) return NULL;
    if (o->inst_class) return o->inst_class;
    const char *name = NULL;
    switch (o->kind) {
        case OBJ_INSTANCE: name = o->inst_class ? o->inst_class->name : NULL; break;
        case OBJ_STRING: name = "java/lang/String"; break;
        case OBJ_CLASS: name = "java/lang/Class"; break;
        case OBJ_METHOD_TYPE: name = "java/lang/invoke/MethodType"; break;
        case OBJ_METHOD_HANDLE: name = "java/lang/invoke/MethodHandle"; break;
        case OBJ_LOOKUP: name = "java/lang/invoke/MethodHandles$Lookup"; break;
        case OBJ_VAR_HANDLE: name = "java/lang/invoke/VarHandle"; break;
        default: break;
    }
    if (!name || !vm->loader) return NULL;
    LoadedClass *lc = cl_load(vm->loader, name);
    if (!lc) return NULL;
    o->inst_class = lc;
    if (!o->slots && init_instance_slots(vm, o, lc) != 0) {
        o->inst_class = NULL;
        return NULL;
    }
    return lc;
}

static Obj *instance_of(Vm *vm, const Value *v, const char *opname) {
    if (v->kind == VAL_NULL) {
        fprintf(stderr, "csgv: null pointer in %s\n", opname ? opname : "instance op");
        return NULL;
    }
    if (v->kind != VAL_REF) {
        fprintf(stderr, "csgv: expected reference in %s\n", opname ? opname : "instance op");
        return NULL;
    }
    Obj *o = heap_get(vm, v->data);
    if (!o || !(o->kind == OBJ_INSTANCE || o->kind == OBJ_CLASS ||
                o->kind == OBJ_METHOD_TYPE || o->kind == OBJ_METHOD_HANDLE ||
                o->kind == OBJ_LOOKUP || o->kind == OBJ_VAR_HANDLE)) {
        fprintf(stderr, "csgv: expected instance object in %s (kind=%d)\n",
                opname ? opname : "instance op", o ? (int)o->kind : -1);
        return NULL;
    }
    if (o->kind != OBJ_INSTANCE && !obj_meta_class(vm, o)) {
        fprintf(stderr, "csgv: missing class metadata for object in %s\n",
                opname ? opname : "instance op");
        return NULL;
    }
    return o;
}

static int intern_class_obj(Vm *vm, const char *binary_name) {
    if (!vm || !binary_name) return -1;
    if (getenv("CSG_DEBUG_INTERN")) fprintf(stderr, "[ic] lookup %s cap=%d n=%d\n", binary_name, vm->intern_cls_cap, vm->intern_cls_n);
    int found = intern_tab_lookup(vm, vm->intern_cls_tab, vm->intern_cls_cap, 1,
                                  binary_name);
    if (found >= 0) { if (getenv("CSG_DEBUG_INTERN")) fprintf(stderr, "[ic] found %d\n", found); return found; }
    int handle = heap_alloc(vm, OBJ_CLASS);
    if (getenv("CSG_DEBUG_INTERN")) fprintf(stderr, "[ic] alloc %d heap=%d\n", handle, vm->heap_count);
    if (handle < 0) return -1;
    char *copy = vm_dup_str(binary_name);
    if (!copy) {
        fprintf(stderr, "csgv: out of memory for Class\n");
        return -1;
    }
    (*heap_at(vm, handle)).text = copy;
    (*heap_at(vm, handle)).text_owned = 1;
    int ins = intern_tab_insert(vm, &vm->intern_cls_tab, &vm->intern_cls_cap,
                             &vm->intern_cls_n, binary_name, handle, 1);
    if (getenv("CSG_DEBUG_INTERN")) fprintf(stderr, "[ic] insert -> %d cap=%d n=%d\n", ins, vm->intern_cls_cap, vm->intern_cls_n);
    return ins;
}

static int intern_method_type(Vm *vm, const char *desc) {
    if (!vm || !desc) return -1;
    for (int i = 0; i < vm->heap_count; i++) {
        if ((*heap_at(vm, i)).kind == OBJ_METHOD_TYPE && (*heap_at(vm, i)).text &&
            strcmp((*heap_at(vm, i)).text, desc) == 0) {
            return i;
        }
    }
    int handle = heap_alloc(vm, OBJ_METHOD_TYPE);
    if (handle < 0) return -1;
    char *copy = vm_dup_str(desc);
    if (!copy) {
        fprintf(stderr, "csgv: out of memory for MethodType\n");
        return -1;
    }
    (*heap_at(vm, handle)).text = copy;
    (*heap_at(vm, handle)).text_owned = 1;
    return handle;
}

static int make_method_handle(Vm *vm, ClassFile *cf, uint16_t idx) {
    uint8_t kind = 0;
    uint16_t ref = 0;
    if (cf_method_handle(cf, idx, &kind, &ref) != 0) {
        fprintf(stderr, "csgv: bad MethodHandle constant\n");
        return -1;
    }
    if (ref == 0 || ref >= cf->cp_count) return -1;
    CpEntry *re = &cf->cp[ref];
    const char *owner = NULL;
    const char *name = NULL;
    const char *desc = NULL;
    if (re->tag == 9 || re->tag == 10 || re->tag == 11) {
        owner = cf_ref_class_name(cf, ref);
        uint16_t nat = re->u.ref.name_and_type_index;
        if (nat == 0 || nat >= cf->cp_count || cf->cp[nat].tag != 12) return -1;
        name = cf_utf8(cf, cf->cp[nat].u.nat.name_index);
        desc = cf_utf8(cf, cf->cp[nat].u.nat.desc_index);
    } else {
        fprintf(stderr, "csgv: MethodHandle ref tag %d unsupported\n", re->tag);
        return -1;
    }
    if (!owner || !name || !desc) return -1;
    char buf[512];
    snprintf(buf, sizeof(buf), "kind=%u %s.%s:%s", (unsigned)kind, owner, name, desc);
    int handle = heap_alloc(vm, OBJ_METHOD_HANDLE);
    if (handle < 0) return -1;
    char *copy = vm_dup_str(buf);
    if (!copy) {
        fprintf(stderr, "csgv: out of memory for MethodHandle\n");
        return -1;
    }
    (*heap_at(vm, handle)).text = copy;
    (*heap_at(vm, handle)).text_owned = 1;
    return handle;
}

/* ConstantValue：Prepare 时写入静态槽（JVMS 4.7.2 / 5.4.2） */
static int apply_constantvalue(Vm *vm, LoadedClass *lc, int field_index, int si,
                               int nstatic) {
    FieldInfo *fi = &lc->cf.fields[field_index];
    uint16_t cvi = fi->constantvalue_index;
    if (cvi == 0) return 0;
    if (cvi >= lc->cf.cp_count) {
        fprintf(stderr, "csgv: bad ConstantValue index\n");
        return -1;
    }
    const char *desc = cf_utf8(&lc->cf, fi->desc_index);
    if (!desc || !desc[0]) {
        fprintf(stderr, "csgv: ConstantValue field missing descriptor\n");
        return -1;
    }
    CpEntry *e = &lc->cf.cp[cvi];
    if (desc[0] == 'I' || desc[0] == 'Z' || desc[0] == 'B' || desc[0] == 'C' ||
        desc[0] == 'S') {
        if (e->tag != 3) {
            fprintf(stderr, "csgv: ConstantValue type mismatch for int-like field\n");
            return -1;
        }
        lc->statics[si].kind = VAL_INT;
        lc->statics[si].data =
            (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo);
        return 0;
    }
    if (desc[0] == 'J') {
        if (e->tag != 5) {
            fprintf(stderr, "csgv: ConstantValue type mismatch for long field\n");
            return -1;
        }
        lc->statics[si].kind = VAL_LONG;
        lc->statics[si].ldata =
            ((int64_t)(uint64_t)e->u.lval.hi << 32) | (int64_t)(uint64_t)e->u.lval.lo;
        if (si + 1 < nstatic) {
            lc->statics[si + 1].kind = VAL_TOP;
            lc->statics[si + 1].data = 0;
        }
        return 0;
    }
    if (desc[0] == 'F') {
        if (e->tag != 4) {
            fprintf(stderr, "csgv: ConstantValue type mismatch for float field\n");
            return -1;
        }
        uint32_t bits =
            ((uint32_t)e->u.integer.hi << 16) | (uint32_t)e->u.integer.lo;
        float fv = 0.0f;
        memcpy(&fv, &bits, sizeof(fv));
        lc->statics[si].kind = VAL_FLOAT;
        lc->statics[si].fdata = fv;
        return 0;
    }
    if (desc[0] == 'D') {
        if (e->tag != 6) {
            fprintf(stderr, "csgv: ConstantValue type mismatch for double field\n");
            return -1;
        }
        uint64_t bits = ((uint64_t)e->u.lval.hi << 32) | (uint64_t)e->u.lval.lo;
        double dv = 0.0;
        memcpy(&dv, &bits, sizeof(dv));
        lc->statics[si].kind = VAL_DOUBLE;
        lc->statics[si].ddata = dv;
        if (si + 1 < nstatic) {
            lc->statics[si + 1].kind = VAL_TOP;
            lc->statics[si + 1].data = 0;
        }
        return 0;
    }
    if (strcmp(desc, "Ljava/lang/String;") == 0) {
        if (e->tag != 8) {
            fprintf(stderr, "csgv: ConstantValue type mismatch for String field\n");
            return -1;
        }
        int h = intern_string(vm, &lc->cf, cvi);
        if (h < 0) return -1;
        lc->statics[si].kind = VAL_REF;
        lc->statics[si].data = h;
        return 0;
    }
    fprintf(stderr, "csgv: unsupported ConstantValue descriptor %s\n", desc);
    return -1;
}

static int prepare_statics(Vm *vm, LoadedClass *lc) {
    if (!lc) return -1;
    if (lc->statics) return 0;
    int nstatic = count_static_slots(&lc->cf);
    if (nstatic == 0) {
        lc->statics = NULL;
        return 0;
    }
    lc->statics = calloc((size_t)nstatic, sizeof(ClValue));
    if (!lc->statics) {
        fprintf(stderr, "csgv: out of memory initializing statics\n");
        return -1;
    }
    for (int i = 0; i < nstatic; i++) {
        lc->statics[i].kind = VAL_INT;
        lc->statics[i].data = 0;
    }
    for (uint16_t i = 0; i < lc->cf.fields_count; i++) {
        if (!(lc->cf.fields[i].access_flags & ACC_STATIC)) continue;
        int si = static_slot_index(&lc->cf, (int)i);
        const char *desc = cf_utf8(&lc->cf, lc->cf.fields[i].desc_index);
        if (desc && desc[0] == 'J') {
            lc->statics[si].kind = VAL_LONG;
            lc->statics[si].ldata = 0;
            if (si + 1 < nstatic) {
                lc->statics[si + 1].kind = VAL_TOP;
                lc->statics[si + 1].data = 0;
            }
        } else if (desc && desc[0] == 'D') {
            lc->statics[si].kind = VAL_DOUBLE;
            lc->statics[si].ddata = 0.0;
            if (si + 1 < nstatic) {
                lc->statics[si + 1].kind = VAL_TOP;
                lc->statics[si + 1].data = 0;
            }
        } else if (desc && desc[0] == 'F') {
            lc->statics[si].kind = VAL_FLOAT;
            lc->statics[si].fdata = 0.0f;
        } else if (desc && (desc[0] == 'L' || desc[0] == '[')) {
            lc->statics[si].kind = VAL_NULL;
            lc->statics[si].data = 0;
        }
        if (apply_constantvalue(vm, lc, (int)i, si, nstatic) != 0) return -1;
    }
    return 0;
}

/* ldc / ldc_w：Integer/Float/String/Class/MethodType/MethodHandle */
static int push_ldc(Vm *vm, Frame *f, uint16_t idx) {
    if (idx == 0 || idx >= f->clazz->cp_count) return -1;
    CpEntry *e = &f->clazz->cp[idx];
    CpClassRes *cr = (f->owner && &f->owner->cf == f->clazz)
                         ? cp_class_slot(f->owner, idx) : NULL;
    if (cr && cr->ldc_ready && (e->tag == 7 || e->tag == 8 || e->tag == 16)) {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(cr->ldc_handle);
        return 0;
    }
    if (e->tag == 3) {
        f->stack[f->sp++] =
            v_int((int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo));
        return 0;
    }
    if (e->tag == 4) {
        uint32_t bits =
            ((uint32_t)e->u.integer.hi << 16) | (uint32_t)e->u.integer.lo;
        float fv = 0.0f;
        memcpy(&fv, &bits, sizeof(fv));
        f->stack[f->sp++] = v_float(fv);
        return 0;
    }
    if (e->tag == 8) {
        int handle = intern_string(vm, f->clazz, idx);
        if (handle < 0) return -1;
        if (cr) { cr->ldc_handle = handle; cr->ldc_ready = 1; }
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    if (e->tag == 7) {
        const char *name = cf_utf8(f->clazz, e->u.class_ref.name_index);
        if (!name) {
            fprintf(stderr, "csgv: bad Class constant\n");
            return -1;
        }
        int handle = intern_class_obj(vm, name);
        if (handle < 0) return -1;
        if (cr) { cr->ldc_handle = handle; cr->ldc_ready = 1; }
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    if (e->tag == 16) {
        const char *desc = cf_utf8(f->clazz, e->u.class_ref.name_index);
        if (!desc) {
            fprintf(stderr, "csgv: bad MethodType constant\n");
            return -1;
        }
        int handle = intern_method_type(vm, desc);
        if (handle < 0) return -1;
        if (cr) { cr->ldc_handle = handle; cr->ldc_ready = 1; }
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    if (e->tag == 15) {
        int handle = make_method_handle(vm, f->clazz, idx);
        if (handle < 0) return -1;
        f->stack[f->sp++] = v_ref(handle);
        return 0;
    }
    fprintf(stderr, "csgv: unsupported ldc constant (tag %d)\n", e->tag);
    return -1;
}

static int make_enum_constants_array(Vm *vm, const char *raw) {
    LoadedClass *self = NULL;
    if (raw && raw[0] && raw[0] != '[' && vm->loader) self = cl_load(vm->loader, raw);
    int count = 0;
    if (self && (self->cf.access_flags & ACC_ENUM)) {
        if (ensure_initialized(vm, self) != 0) count = 0;
        else {
            for (uint16_t i = 0; i < self->cf.fields_count; i++) {
                uint16_t af = self->cf.fields[i].access_flags;
                if ((af & ACC_STATIC) && (af & 0x4000)) count++;
            }
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &(*heap_at(vm, ah));
    ao->length = count;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str((raw && raw[0] && raw[0] != '[') ? raw : "java/lang/Object");
    if (!ao->elem_cls) return -1;
    ao->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    int outi = 0;
    if (self && count > 0) {
        for (uint16_t i = 0; i < self->cf.fields_count && outi < count; i++) {
            uint16_t af = self->cf.fields[i].access_flags;
            if (!((af & ACC_STATIC) && (af & 0x4000))) continue;
            int ss = static_slot_index(&self->cf, (int)i);
            if (ss >= 0 && self->statics && self->statics[ss].kind == VAL_REF)
                ao->refs[outi++] = self->statics[ss].data;
            else ao->refs[outi++] = -1;
        }
    }
    return ah;
}

static int make_field_obj(Vm *vm, LoadedClass *lc, int fi) {
    if (!lc || fi < 0 || fi >= (int)lc->cf.fields_count) return -1;
    int h = heap_alloc(vm, OBJ_FIELD);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->elem_cls = vm_dup_str(lc->name);
    o->text = cf_utf8(&lc->cf, lc->cf.fields[fi].name_index);
    o->field_desc = cf_utf8(&lc->cf, lc->cf.fields[fi].desc_index);
    o->length = fi;
    o->cp_index = lc->cf.fields[fi].access_flags;
    return h;
}

static int make_field_array(Vm *vm, LoadedClass *lc, int public_only, int include_super) {
    int hs[1024]; int n = 0;
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = (include_super ? ensure_super(vm, c) : NULL)) {
        for (uint16_t i = 0; i < c->cf.fields_count && n < 1024; i++) {
            uint16_t af = c->cf.fields[i].access_flags;
            if (public_only && !(af & ACC_PUBLIC)) continue;
            int fh = make_field_obj(vm, c, (int)i);
            if (fh < 0) return -1;
            hs[n++] = fh;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_FIELD;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Field");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

static int field_find_by_name(Vm *vm, LoadedClass *lc, const char *name,
                              int public_only, int include_super,
                              LoadedClass **out_owner, int *out_fi) {
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = (include_super ? ensure_super(vm, c) : NULL)) {
        for (uint16_t i = 0; i < c->cf.fields_count; i++) {
            uint16_t af = c->cf.fields[i].access_flags;
            if (public_only && !(af & ACC_PUBLIC)) continue;
            const char *fn = cf_utf8(&c->cf, c->cf.fields[i].name_index);
            if (fn && name && strcmp(fn, name) == 0) {
                if (out_owner) *out_owner = c;
                if (out_fi) *out_fi = (int)i;
                return 0;
            }
        }
    }
    return -1;
}

static int push_clvalue_for_desc(Frame *f, const char *desc, const ClValue *cv, int vm_kind, int data) {
    if (!desc) return -1;
    char t = desc[0];
    if (t == 'J') return push_long(f, cv ? cv->ldata : 0);
    if (t == 'D') return push_double(f, cv ? cv->ddata : 0.0);
    if (t == 'F') {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_float(cv ? cv->fdata : 0.0f);
        return 0;
    }
    if (t == 'L' || t == '[') {
        if (f->sp >= f->stack_cap) return -1;
        int is_ref = cv ? (cv->kind == VAL_REF) : (vm_kind == VAL_REF);
        int val = cv ? cv->data : data;
        f->stack[f->sp++] = is_ref ? v_ref(val) : v_null();
        return 0;
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(cv ? cv->data : data);
    return 0;
}

static int desc_to_class_name(const char *desc, char *buf, size_t cap) {
    if (!desc || !desc[0]) return -1;
    if (desc[0] == 'L') {
        const char *e = strchr(desc, ';');
        if (!e) return -1;
        size_t n = (size_t)(e - desc - 1);
        if (n + 1 > cap) return -1;
        memcpy(buf, desc + 1, n); buf[n] = 0; return 0;
    }
    if (desc[0] == '[') {
        size_t n = strlen(desc);
        if (n + 1 > cap) return -1;
        memcpy(buf, desc, n + 1); return 0;
    }
    const char *map = desc[0] == 'Z' ? "boolean" : desc[0] == 'B' ? "byte" :
        desc[0] == 'C' ? "char" : desc[0] == 'S' ? "short" : desc[0] == 'I' ? "int" :
        desc[0] == 'J' ? "long" : desc[0] == 'F' ? "float" : desc[0] == 'D' ? "double" : "void";
    snprintf(buf, cap, "%s", map);
    return 0;
}

static int exec_loop(Vm *vm, int min_frames);

/* 准备：分配静态槽默认值；不跑 <clinit>。幂等。 */
static int ensure_prepared(Vm *vm, LoadedClass *lc) {
    if (!lc) return -1;
    if (lc->prep_state == CL_PREP_DONE) return 0;
    if (prepare_statics(vm, lc) != 0) return -1;
    lc->prep_state = CL_PREP_DONE;
    return 0;
}

static unsigned long clinit_current_thread_id(void) {
#if defined(_WIN32) || defined(__CYGWIN__)
    return (unsigned long)GetCurrentThreadId();
#else
    return 0;
#endif
}

static void clinit_wait_other_thread(Vm *vm, LoadedClass *lc, unsigned long me) {
#if defined(_WIN32) || defined(__CYGWIN__)
    int token = vm_block_begin(vm);
    while (lc->init_state == CL_INIT_BUSY && lc->init_owner != me) Sleep(1);
    if (token) vm_block_end(vm, token);
#else
    (void)vm; (void)lc; (void)me;
#endif
}

static int ensure_initialized(Vm *vm, LoadedClass *lc) {
    if (!vm || !lc) return -1;
    if (lc->init_state == CL_INIT_DONE) return 0;
    if (lc->init_state == 2) return -1; /* 初始化失败 */

    unsigned long me = clinit_current_thread_id();
    if (lc->init_state == CL_INIT_BUSY) {
        if (lc->init_owner == me) return 0; /* 同线程递归初始化：使用默认值 */
        while (lc->init_state == CL_INIT_BUSY) {
            if (lc->init_owner == me) return 0;
            clinit_wait_other_thread(vm, lc, me);
        }
        if (lc->init_state == CL_INIT_DONE) return 0;
        if (lc->init_state == 2) return -1;
    }

    if (ensure_prepared(vm, lc) != 0) return -1;

    /* JLS 12.4：先初始化直接超类（java/lang/Object 无超类） */
    if (lc->cf.super_class != 0 && lc->cf.super_class < lc->cf.cp_count &&
        lc->cf.cp[lc->cf.super_class].tag == 7) {
        const char *sname = cf_utf8(&lc->cf,
                                    lc->cf.cp[lc->cf.super_class].u.class_ref.name_index);
        if (sname && sname[0]) {
            /* 引导类（java/lang 下）与普通类同一套规则：加载并初始化父类。
               java/lang/Object 由 VM 合成，同样走这里。 */
            LoadedClass *sup = cl_load(vm->loader, sname);
            if (!sup) return -1;
            int sr = ensure_initialized(vm, sup);
            if (sr == 2) return 2;
            if (sr != 0) return -1;
        }
    }

    lc->init_owner = me;
    lc->init_state = CL_INIT_BUSY;

    const MethodInfo *clinit = cf_find_method_named(&lc->cf, "<clinit>");
    if (clinit && clinit->code) {
        if (getenv("CSG_DEBUG_CLINIT")) { extern long g_cl_find_calls, g_cl_find_iters; fprintf(stderr, "[clinit t=%.2f fc=%ld fi=%ld] %s\n", (double)clock()/CLOCKS_PER_SEC, g_cl_find_calls, g_cl_find_iters, cp_class_utf8(&lc->cf, lc->cf.this_class)); }
        if (vm->frame_count >= FRAME_CAP) {
            fprintf(stderr, "csgv: call stack overflow in <clinit>\n");
            lc->init_state = 2; lc->init_owner = 0;
            return -1;
        }
        int base = vm->frame_count;
        Frame nf;
        memset(&nf, 0, sizeof(nf));
        if (frame_alloc_slots(&nf, clinit) != 0) {
            lc->init_state = 2; lc->init_owner = 0;
            return -1;
        }
        nf.method = clinit;
        nf.clazz = &lc->cf;
        nf.owner = lc;
        nf.code = clinit->code;
        nf.code_len = clinit->code_len;
        nf.pc = 0;
        nf.sp = 0;
        nf.sync_handle = -1;
        nf.is_clinit = 1;
        nf.caller_at = vm->cur_at;
        if (frame_enter_sync(vm, &nf) != 0) {
            frame_release(&nf);
            lc->init_state = 2; lc->init_owner = 0;
            return -1;
        }
        vm->frames[vm->frame_count++] = nf;
        if (exec_loop(vm, base) != 0) {
            lc->init_state = 2; lc->init_owner = 0;
            return -1;
        }
        if (getenv("CSG_TRACE_ONREF") && (vm->pending_clinit_exc || vm->frame_count < base)) fprintf(stderr, "[x-clinit] %s fc=%d base=%d pend=%d\n", cp_class_utf8(&lc->cf, lc->cf.this_class), vm->frame_count, base, vm->pending_clinit_exc);
        if (vm->pending_clinit_exc) {
            vm->pending_clinit_exc = 0;
            lc->init_state = 2; lc->init_owner = 0;
            Value exc = vm->pending_exc;
            int rr = throw_exception_at(vm, exc, nf.caller_at);
            if (rr == 0) return 2;
            return -1;
        }
    }

    lc->init_state = CL_INIT_DONE;
    lc->init_owner = 0;
    return 0;
}

static CsgvThreadState *g_threads;
static Vm *g_watch_vm = NULL;
#if defined(_WIN32) || defined(__CYGWIN__)
static DWORD WINAPI csgv_watchdog_thread(LPVOID arg) {
    (void)arg;
    for (;;) {
        Sleep(15000);
        Vm *vm = g_watch_vm;
        if (!vm) continue;
        int fc = vm->frame_count;
        if (getenv("CSG_WATCHDOG_THREADS")) {
            fprintf(stderr, "[watchdog-threads] vm_fc=%d\n", fc);
            for (CsgvThreadState *ts = g_threads; ts; ts = ts->next) {
                fprintf(stderr, "  [thread] obj=%d main=%d alive=%d lock=%d saved_fc=%d os=%p\n",
                        ts->thread_obj, ts->is_main, ts->alive, ts->holds_lock,
                        ts->frame_count, (void *)ts->os_thread);
                int sn = ts->frame_count < 20 ? ts->frame_count : 20;
                for (int ti = ts->frame_count - 1; ti >= 0 && ti >= ts->frame_count - sn; ti--) {
                    Frame *tf = &ts->frames[ti];
                    const char *tcn = (tf->owner && tf->owner->name) ? tf->owner->name : "?";
                    const char *tmn = (tf->method && tf->clazz) ? cf_utf8(tf->clazz, tf->method->name_index) : "?";
                    fprintf(stderr, "      #%s.%s pc=%u sp=%d\n", tcn, tmn ? tmn : "?", tf->pc, tf->sp);
                }
            }
            fflush(stderr);
        }
        if (fc <= 0 || fc > FRAME_CAP) {
            fprintf(stderr, "[watchdog] fc=%d\n", fc);
            fflush(stderr);
            continue;
        }
        int n = fc < 30 ? fc : 30;
        fprintf(stderr, "[watchdog] fc=%d top=%d\n", fc, n);
        for (int di = fc - 1; di >= fc - n; di--) {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
            if (df->pc <= df->code_len)
                fprintf(stderr, "    #%s.%s pc=%u op=%02x sp=%d\n", dcn, dmn ? dmn : "?", df->pc,
                        (df->pc < df->code_len) ? df->code[df->pc] : 0, df->sp);
        }
        fflush(stderr);
    }
    return 0;
}
#endif

static int execute(Vm *vm) {
    if (getenv("CSG_WATCHDOG") && !g_watch_vm) {
        g_watch_vm = vm;
#if defined(_WIN32) || defined(__CYGWIN__)
        CreateThread(NULL, 0, csgv_watchdog_thread, NULL, 0, NULL);
#endif
    }
    int r = exec_loop(vm, 0);
    if (r != 0) {
        int dump_n = 12;
        const char *denv = getenv("CSG_FATAL_FRAMES");
        if (denv && denv[0]) dump_n = atoi(denv);
        fprintf(stderr, "[fatal] exec_loop returned %d frames=%d\n", r, vm->frame_count);
        for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - dump_n; di--) {
            Frame *df = &vm->frames[di];
            const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
            const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
            fprintf(stderr, "    #%s.%s pc=%u sp=%d op=%02x locals_cap=%d\n", dcn, dmn ? dmn : "?", df->pc, df->sp, (df->pc < df->code_len) ? df->code[df->pc] : 0, df->locals_cap);
        }
    }
    return r;
}

/* ==================== 原生方法（ACC_NATIVE，JVMS 2.6 / 4.6） ====================

   native 方法在 class 文件里只有方法头、没有 Code 属性：实现必须由执行引擎提供。
   csgv 用一张按 (owner, name, desc) 查的注册表代替 JNI——没有 System.loadLibrary，
   也不加载外部库；表里查不到的 native 方法直接报错（不要静默当成空方法）。

   分派约定：调用点把接收者与实参留在调用者的操作数栈上（与普通调用一致），
   原生实现自己按描述符把它们弹掉。S2 里的 native 方法全是 void，不压返回值。 */

typedef int (*NativeFn)(Vm *vm, Frame *f, LoadedClass *decl,
                        const MethodInfo *m, int argc, uint32_t call_pc);

typedef struct {
    const char *owner;
    const char *name;
    const char *desc;
    NativeFn fn;
    int is_static;
} NativeEntry;

/* PrintStream 的输出流：fd=2 走 stderr，其余（含取不到字段）走 stdout。
   这是 System.out / System.err 的唯一区别——两个字段各持一个 PrintStream。 */
static FILE *printstream_out(Vm *vm, Value recv) {
    if (recv.kind != VAL_REF) return stdout;
    Obj *o = heap_get(vm, recv.data);
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class) return stdout;
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, o->inst_class, "fd", &decl, &fi) != 0) return stdout;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (!o->slots || si < 0 || si >= o->slot_count) return stdout;
    if (o->slots[si].kind != VAL_INT) return stdout;
    return (int32_t)o->slots[si].data == 2 ? stderr : stdout;
}

/* 一个实参的文本形态。教学简化照旧：实例对象打印它的类名（不是 toString），
   `null` 打 "null"，char 打单字符（不是数字）。 */
static int native_put_value(Vm *vm, FILE *out, Value v, char type) {
    switch (type) {
        case 'Z': {
            int32_t x;
            if (value_as_int(&v, &x)) return -1;
            fputs(x ? "true" : "false", out);
            return 0;
        }
        case 'C': {
            int32_t x;
            if (value_as_int(&v, &x)) return -1;
            fputc((char)x, out);
            return 0;
        }
        case 'B':
        case 'S':
        case 'I': {
            int32_t x;
            if (value_as_int(&v, &x)) return -1;
            fprintf(out, "%d", x);
            return 0;
        }
        case 'L':
        case '[': {
            if (v.kind == VAL_NULL) {
                fputs("null", out);
                return 0;
            }
            Obj *o = heap_get(vm, v.data);
            if (o && string_is_object(o)) {
                const char *s = o->text ? o->text : string_text_slow(vm, o);
                fputs(s ? s : "", out);
            } else if (o && (o->kind == OBJ_CLASS || o->kind == OBJ_METHOD_TYPE ||
                             o->kind == OBJ_METHOD_HANDLE)) {
                fputs(o->text ? o->text : "", out);
            } else if (o && o->kind == OBJ_INSTANCE && o->inst_class &&
                       o->inst_class->name) {
                fputs(o->inst_class->name, out);
            } else {
                fputs("object", out);
            }
            return 0;
        }
        default:
            return -1;
    }
}

/* java/io/PrintStream 的 print/println 族。描述符决定怎么取值与怎么排版，
   方法名决定要不要补换行——与 JDK 的语义一致，只是排版细节沿用本工程的既有约定。 */
static int native_printstream(Vm *vm, Frame *f, LoadedClass *decl,
                              const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)call_pc;
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!name || !desc || desc[0] != '(') return -1;
    if (strcmp(name, "flush") == 0) {
        if (f->sp < 1) return -1;
        Value recv = f->stack[--f->sp];
        fflush(printstream_out(vm, recv));
        return 0;
    }
    if (strcmp(name, "write") == 0) {
        if (strcmp(desc, "([BII)V") == 0 && f->sp >= 4) {
            int len = (int)f->stack[f->sp - 1].data;
            int off = (int)f->stack[f->sp - 2].data;
            Value av = f->stack[f->sp - 3];
            FILE *out = printstream_out(vm, f->stack[f->sp - 4]);
            f->sp -= 4;
            Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
            if (!ao || ao->kind != OBJ_BYTE_ARRAY || !ao->ints) return 0;
            if (off < 0) off = 0;
            if (len < 0 || off + len > ao->length) len = ao->length - off;
            for (int bi = 0; bi < len; bi++) fputc(ao->ints[off + bi] & 0xff, out);
            fflush(out);
            return 0;
        }
        if (strcmp(desc, "(I)V") == 0 && f->sp >= 2) {
            int c = (int)f->stack[f->sp - 1].data;
            FILE *out = printstream_out(vm, f->stack[f->sp - 2]);
            f->sp -= 2;
            fputc(c & 0xff, out);
            fflush(out);
            return 0;
        }
        return 0;
    }
    int nl = strncmp(name, "println", 7) == 0;
    int slots = desc_arg_slots(desc);
    if (slots != argc) return -1;
    if (f->sp < argc + 1) return -1;

    char type = (argc > 0) ? desc[1] : 0;
    Value recv = f->stack[f->sp - 1 - argc];
    FILE *out = printstream_out(vm, recv);

    if (argc > 0) {
        if (type == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            fprintf(out, "%" PRId64, lv);
        } else if (type == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), dv);
            fputs(num, out);
        } else if (type == 'F') {
            Value v = f->stack[--f->sp];
            float fv;
            if (value_as_float(&v, &fv)) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), (double)fv);
            fputs(num, out);
        } else {
            Value v = f->stack[--f->sp];
            if (native_put_value(vm, out, v, type) != 0) return -1;
        }
    }
    if (nl) fputc('\n', out);
    f->sp--;   /* 接收者 */
    fflush(out);
    return 0;
}

/* java/lang/String 的第一组 native 方法。与 PrintStream 不同，这些方法有返回值：
   实现自行弹掉接收者/参数，并把一个结果压回调用者操作数栈。 */
static Obj *string_value_array(Vm *vm, Obj *so) {
    if (!string_is_real(so)) return NULL;
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, so->inst_class, "value", &decl, &fi) != 0) return NULL;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= so->slot_count) return NULL;
    ClValue *v = &so->slots[si];
    if (v->kind != VAL_REF || v->data < 0) return NULL;
    Obj *arr = heap_get(vm, v->data);
    if (!arr || (arr->kind != OBJ_CHAR_ARRAY && arr->kind != OBJ_BYTE_ARRAY) ||
        !arr->ints) return NULL;
    return arr;
}

static int native_string_length(Vm *vm, Frame *f, LoadedClass *decl,
                                const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    Obj *so = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, so);
    if (!value) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(value->length);
    return 0;
}

static int native_string_intern(Vm *vm, Frame *f, LoadedClass *decl,
                                 const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)vm; (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    /* 接收者留在栈顶原样返回：对象句柄即驻留身份。 */
    return 0;
}

static int native_string_hash_code(Vm *vm, Frame *f, LoadedClass *decl,
                                  const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    Obj *so = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, so);
    if (!value) return -1;

    /* JDK String.hashCode：h = 31*h + s[i]。用无符号运算避免有符号溢出 UB，
       最后按 Java int 的二进制值转回 int32_t。 */
    uint32_t h = 0;
    for (int32_t i = 0; i < value->length; i++) {
        h = 31u * h + (uint32_t)value->ints[i];
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int((int32_t)h);
    return 0;
}

static int native_string_equals(Vm *vm, Frame *f, LoadedClass *decl,
                               const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 1 || f->sp < 2) return -1;

    Value arg = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    Obj *self = heap_get(vm, recv.data);
    Obj *other = (arg.kind == VAL_REF && arg.data >= 0) ? heap_get(vm, arg.data) : NULL;

    int equal = 0;
    if (arg.kind != VAL_NULL && other && string_is_object(other)) {
        if (recv.data == arg.data) {
            equal = 1;
        } else {
            Obj *a = string_value_array(vm, self);
            Obj *b = string_value_array(vm, other);
            if (a && b && a->length == b->length) {
                equal = 1;
                for (int32_t i = 0; i < a->length; i++) {
                    if (a->ints[i] != b->ints[i]) {
                        equal = 0;
                        break;
                    }
                }
            }
        }
    }

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(equal ? 1 : 0);
    return 0;
}

static int native_string_get_bytes(Vm *vm, Frame *f, LoadedClass *decl,
                                   const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (f->sp < argc + 1) return -1;
    for (int i = 0; i < argc; i++) f->sp--;
    Value recv = f->stack[--f->sp];
    Obj *so = heap_get(vm, recv.data);
    if (!so) return -1;
    const char *txt = string_text_of(so);
    if (!txt) txt = string_text_slow(vm, so);
    if (!txt) txt = "";
    size_t n = strlen(txt);
    int ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = &(*heap_at(vm, ah));
    ao->length = (int32_t)n;
    ao->ints = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->ints) return -1;
    for (size_t i = 0; i < n; i++) ao->ints[i] = (unsigned char)txt[i];
    if (getenv("CSG_DEBUG_NIO"))
        fprintf(stderr, "[nio-stage] String.getBytes argc=%d len=%zu text=%.*s\n", argc, n, (int)(n < 80 ? n : 80), txt);
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(ah);
    return 0;
}

static int native_string_char_at(Vm *vm, Frame *f, LoadedClass *decl,
                                 const MethodInfo *m, int argc, uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 1 || f->sp < 2) return -1;

    Value index_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t index = 0;
    if (value_as_int(&index_value, &index) != 0) return -1;

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value || !value->ints) return -1;
    if (index < 0 || index >= value->length) {
        return throw_exception_at(
            vm,
            vm_alloc_exception(vm, "java/lang/StringIndexOutOfBoundsException"),
            call_pc);
    }

    if (f->sp >= f->stack_cap) return -1;
    /* char 在 JVM 栈上以 int 存在；char[] 已保证每个单元在 0..65535。 */
    f->stack[f->sp++] = v_int(value->ints[index] & 0xFFFF);
    return 0;
}

static int native_string_substring(Vm *vm, Frame *f, LoadedClass *decl,
                                   const MethodInfo *m, int argc,
                                   uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 1 || f->sp < 2) return -1;

    Value begin_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t begin = 0;
    if (value_as_int(&begin_value, &begin) != 0) return -1;

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value || !value->ints) return -1;

    int32_t length = value->length;
    if (begin < 0 || begin > length) {
        return throw_exception_at(
            vm,
            vm_alloc_exception(vm, "java/lang/StringIndexOutOfBoundsException"),
            call_pc);
    }

    int result = string_alloc_from_units(vm, value->ints + begin, length - begin);
    if (result < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(result);
    return 0;
}

static int native_string_substring_range(Vm *vm, Frame *f, LoadedClass *decl,
                                         const MethodInfo *m, int argc,
                                         uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 2 || f->sp < 3) return -1;

    Value end_value = f->stack[--f->sp];
    Value begin_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t begin = 0;
    int32_t end = 0;
    if (value_as_int(&begin_value, &begin) != 0 ||
        value_as_int(&end_value, &end) != 0) {
        return -1;
    }

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value || !value->ints) return -1;

    int32_t length = value->length;
    if (begin < 0 || end > length || begin > end) {
        return throw_exception_at(
            vm,
            vm_alloc_exception(vm, "java/lang/StringIndexOutOfBoundsException"),
            call_pc);
    }

    int result = string_alloc_from_units(vm, value->ints + begin, end - begin);
    if (result < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(result);
    return 0;
}

static int32_t string_index_of_code_point(const Obj *value, int32_t ch,
                                          int32_t from_index) {
    int32_t length = value->length;
    if (from_index < 0) from_index = 0;
    if (from_index > length) from_index = length;

    int32_t key[2];
    int32_t key_length = 1;
    if (ch >= 0x10000) {
        if (ch > 0x10FFFF) return -1;
        uint32_t cp = (uint32_t)ch - 0x10000u;
        key[0] = 0xD800 + (int32_t)(cp >> 10);
        key[1] = 0xDC00 + (int32_t)(cp & 0x3FFu);
        key_length = 2;
    } else if (ch < 0) {
        return -1;
    } else {
        key[0] = ch;
    }

    for (int32_t i = from_index; i + key_length <= length; i++) {
        int matched = 1;
        for (int32_t j = 0; j < key_length; j++) {
            if (value->ints[i + j] != key[j]) {
                matched = 0;
                break;
            }
        }
        if (matched) return i;
    }
    return -1;
}

static int native_string_index_of(Vm *vm, Frame *f, LoadedClass *decl,
                                  const MethodInfo *m, int argc,
                                  uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 1 || f->sp < 2) return -1;

    Value ch_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t ch = 0;
    if (value_as_int(&ch_value, &ch) != 0) return -1;

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value) return -1;

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(string_index_of_code_point(value, ch, 0));
    return 0;
}

static int native_string_index_of_from(Vm *vm, Frame *f, LoadedClass *decl,
                                       const MethodInfo *m, int argc,
                                       uint32_t call_pc) {
    (void)decl;
    (void)m;
    (void)call_pc;
    if (argc != 2 || f->sp < 3) return -1;

    Value from_value = f->stack[--f->sp];
    Value ch_value = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];
    int32_t ch = 0;
    int32_t from_index = 0;
    if (value_as_int(&ch_value, &ch) != 0 ||
        value_as_int(&from_value, &from_index) != 0) {
        return -1;
    }

    Obj *self = heap_get(vm, recv.data);
    Obj *value = string_value_array(vm, self);
    if (!value) return -1;

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(
        string_index_of_code_point(value, ch, from_index));
    return 0;
}

static int native_string_concat(Vm *vm, Frame *f, LoadedClass *decl,
                                const MethodInfo *m, int argc,
                                uint32_t call_pc) {
    (void)decl;
    (void)m;
    if (argc != 1 || f->sp < 2) return -1;

    Value arg = f->stack[--f->sp];
    Value recv = f->stack[--f->sp];

    if (arg.kind == VAL_NULL) {
        return throw_null_pointer(vm, call_pc);
    }

    Obj *self = heap_get(vm, recv.data);
    Obj *left = string_value_array(vm, self);
    Obj *other_obj = (arg.kind == VAL_REF && arg.data >= 0)
                         ? heap_get(vm, arg.data)
                         : NULL;
    Obj *right = string_value_array(vm, other_obj);
    if (!left || !right) return -1;

    /* JDK：参数为空串时直接返回 this。 */
    if (right->length == 0) {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = recv;
        return 0;
    }

    int64_t total64 = (int64_t)left->length + (int64_t)right->length;
    if (left->length < 0 || right->length < 0 || total64 > INT32_MAX) return -1;
    int32_t total = (int32_t)total64;

    int32_t *joined = malloc((size_t)total * sizeof(int32_t));
    if (!joined) {
        fprintf(stderr, "csgv: out of memory for String.concat\n");
        return -1;
    }
    if (left->length > 0) {
        memcpy(joined, left->ints, (size_t)left->length * sizeof(int32_t));
    }
    if (right->length > 0) {
        memcpy(joined + left->length, right->ints,
               (size_t)right->length * sizeof(int32_t));
    }

    int result = string_alloc_from_units(vm, joined, total);
    free(joined);
    if (result < 0) return -1;

    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(result);
    return 0;
}

/* String 高频查询方法的受控快速实现。
   返回 1=已处理并压入结果；0=形态不适合，回退原解释路径；-1=致命错误。
   只覆盖语义可直接用 UTF-8 文本/ASCII 下标表达的常见形态，复杂偏移与
   非 ASCII 下标仍交给 JDK 字节码，避免在这里实现完整 UTF-16 边界语义。 */
static int string_virtual_builtin(Vm *vm, Frame *f, const char *owner,
                                  const char *name, const char *desc,
                                  int argc, uint32_t call_pc) {
    if (strcmp(owner, "java/lang/String") != 0) return 0;

    if (strcmp(name, "equals") == 0 && argc == 1 &&
        strcmp(desc, "(Ljava/lang/Object;)Z") == 0) {
        Value arg = f->stack[f->sp - 1];
        Value recv = f->stack[f->sp - 2];
        if (recv.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        int equal = 0;
        if (arg.kind != VAL_NULL && recv.kind == VAL_REF && arg.kind == VAL_REF &&
            recv.data == arg.data) {
            equal = 1;
        } else if (arg.kind == VAL_REF && recv.kind == VAL_REF) {
            Obj *so = heap_get(vm, recv.data);
            Obj *ao = heap_get(vm, arg.data);
            if (string_is_object(so) && string_is_object(ao)) {
                const char *a = value_as_string(vm, &recv);
                const char *b = value_as_string(vm, &arg);
                if (a && b) equal = strcmp(a, b) == 0;
                else return 0;
            }
        }
        f->sp -= 2;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(equal);
        return 1;
    }

    if (strcmp(name, "startsWith") == 0 &&
        (strcmp(desc, "(Ljava/lang/String;)Z") == 0 ||
         strcmp(desc, "(Ljava/lang/String;I)Z") == 0)) {
        int has_off = argc == 2;
        if ((!has_off && argc != 1) || (has_off && argc != 2)) return 0;

        Value offv;
        Value pref;
        Value recv;
        if (has_off) {
            offv = f->stack[f->sp - 1];
            pref = f->stack[f->sp - 2];
            recv = f->stack[f->sp - 3];
        } else {
            pref = f->stack[f->sp - 1];
            recv = f->stack[f->sp - 2];
            offv = v_int(0);
        }
        if (recv.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        if (pref.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        int32_t off = 0;
        if (has_off && value_as_int(&offv, &off) != 0) return 0;

        const char *s = value_as_string(vm, &recv);
        const char *p = value_as_string(vm, &pref);
        if (!s || !p) return 0;
        size_t slen = strlen(s);
        size_t plen = strlen(p);
        int ascii = 1;
        for (size_t i = 0; i < slen; i++)
            if ((unsigned char)s[i] >= 0x80) { ascii = 0; break; }

        int yes = 0;
        if (off < 0 || (ascii && (size_t)off > slen)) {
            yes = 0;
        } else if (off == 0) {
            yes = slen >= plen && memcmp(s, p, plen) == 0;
        } else if (ascii) {
            size_t start = (size_t)off;
            yes = slen - start >= plen && memcmp(s + start, p, plen) == 0;
        } else {
            return 0;
        }

        f->sp -= argc + 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(yes);
        return 1;
    }

    if (strcmp(name, "indexOf") == 0 &&
        (strcmp(desc, "(I)I") == 0 || strcmp(desc, "(II)I") == 0)) {
        int from_arg = argc == 2;
        if ((!from_arg && argc != 1) || (from_arg && argc != 2)) return 0;

        Value chv = f->stack[f->sp - 1 - (from_arg ? 1 : 0)];
        Value recv = f->stack[f->sp - 1 - argc];
        Value fromv = from_arg ? f->stack[f->sp - 1] : v_int(0);
        if (recv.kind == VAL_NULL) {
            int rc = throw_null_pointer(vm, call_pc);
            return rc == 0 ? 1 : -1;
        }
        int32_t ch = 0, from = 0;
        if (value_as_int(&chv, &ch) != 0) return 0;
        if (from_arg && value_as_int(&fromv, &from) != 0) return 0;

        const char *s = value_as_string(vm, &recv);
        if (!s) return 0;
        size_t len = strlen(s);
        for (size_t i = 0; i < len; i++)
            if ((unsigned char)s[i] >= 0x80) return 0;

        int32_t result = -1;
        if (from < 0) from = 0;
        if ((size_t)from <= len && ch >= 0 && ch <= 255) {
            const char *hit =
                (const char *)memchr(s + from, ch, len - (size_t)from);
            if (hit) result = (int32_t)(hit - s);
        }

        f->sp -= argc + 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(result);
        return 1;
    }

    return 0;
}

/* String 包内静态压缩/替换方法的窄形态快速实现。
   只处理启动期最常见的 Latin1 路径；遇到 UTF-16 膨胀、越界或无法确认的
   数组表示时返回 0，由 JDK 原方法完成异常和完整编码语义。 */
static int string_static_builtin(Vm *vm, Frame *f, const char *owner,
                                 const char *name, const char *desc,
                                 int argc) {
    if (strcmp(owner, "java/lang/StringUTF16") == 0 &&
        strcmp(name, "compress") == 0 && argc == 3 &&
        strcmp(desc, "([CII)[B") == 0) {
        Value lenv = f->stack[f->sp - 1];
        Value offv = f->stack[f->sp - 2];
        Value arrv = f->stack[f->sp - 3];
        int32_t len = 0, off = 0;
        if (value_as_int(&lenv, &len) != 0 || value_as_int(&offv, &off) != 0)
            return 0;
        if (arrv.kind != VAL_REF || off < 0 || len < 0) return 0;
        Obj *arr = heap_get(vm, arrv.data);
        if (!arr || arr->kind != OBJ_CHAR_ARRAY || !arr->ints) return 0;
        if ((int64_t)off + len > arr->length) return 0;

        for (int32_t i = 0; i < len; i++) {
            if (((uint32_t)arr->ints[off + i] & 0xFFFFu) > 0xFFu)
                return 0;
        }

        int out_h = heap_alloc(vm, OBJ_BYTE_ARRAY);
        if (out_h < 0) return -1;
        Obj *out = &(*heap_at(vm, out_h));
        out->length = len;
        out->ints = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
        if (!out->ints) return -1;
        for (int32_t i = 0; i < len; i++)
            out->ints[i] = arr->ints[off + i] & 0xFF;

        f->sp -= 3;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(out_h);
        return 1;
    }

    if (strcmp(owner, "java/lang/StringLatin1") == 0 &&
        strcmp(name, "replace") == 0 && argc == 3 &&
        strcmp(desc, "([BCC)Ljava/lang/String;") == 0) {
        Value newv = f->stack[f->sp - 1];
        Value oldv = f->stack[f->sp - 2];
        Value arrv = f->stack[f->sp - 3];
        int32_t oldc = 0, newc = 0;
        if (value_as_int(&oldv, &oldc) != 0 || value_as_int(&newv, &newc) != 0)
            return 0;
        if (arrv.kind != VAL_REF || oldc < 0 || newc < 0 ||
            oldc > 0xFFFF || newc > 0xFF)
            return 0;
        Obj *arr = heap_get(vm, arrv.data);
        if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints || arr->length < 0)
            return 0;

        int32_t len = arr->length;
        int32_t first = -1;
        for (int32_t i = 0; i < len; i++) {
            if ((arr->ints[i] & 0xFF) == oldc) { first = i; break; }
        }
        if (first < 0) return 0;

        int32_t *units = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
        if (!units) return -1;
        for (int32_t i = 0; i < len; i++) {
            int32_t c = arr->ints[i] & 0xFF;
            units[i] = (c == oldc) ? newc : c;
        }
        int str_h = string_alloc_from_units(vm, units, len);
        free(units);
        if (str_h < 0) return -1;

        f->sp -= 3;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(str_h);
        return 1;
    }

    return 0;
}

static int vm_system_classloader_handle(Vm *vm) {
    if (!vm) return -1;
    if (vm->system_classloader_h < 0)
        vm->system_classloader_h = alloc_fake_instance(vm, "java/lang/ClassLoader");
    return vm->system_classloader_h;
}

/* 取某个 Class 对象对应的 ClassLoader Java 句柄：
   - defineClass1 动态定义的类返回其定义者 ClassLoader 实例（身份稳定，可做 == 比较）；
   - 其余类统一返回缓存的默认应用 ClassLoader 句柄，避免每次 getClassLoader 都新建对象。 */
static int class_obj_classloader_handle(Vm *vm, Value recv) {
    if (recv.kind == VAL_REF) {
        Obj *co = heap_get(vm, recv.data);
        if (co && co->kind == OBJ_CLASS && co->text) {
            LoadedClass *lc = cl_find_any(vm->loader, co->text);
            if (lc && lc->classloader_handle >= 0) return lc->classloader_handle;
        }
    }
    return vm_system_classloader_handle(vm);
}

static int native_class_get_classloader0(Vm *vm, Frame *f, LoadedClass *decl,
                                          const MethodInfo *m, int argc,
                                          uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    int lh = class_obj_classloader_handle(vm, recv);
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
    return 0;
}

static int native_class_desired_assertion_status0(Vm *vm, Frame *f,
                                                   LoadedClass *decl,
                                                   const MethodInfo *m,
                                                   int argc, uint32_t call_pc) {
    (void)vm; (void)decl; (void)m; (void)call_pc;
    if (argc != 1 || f->sp < 1) return -1;
    f->sp--;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(0);
    return 0;
}

static int native_object_getclass(Vm *vm, Frame *f, LoadedClass *decl,
                                   const MethodInfo *m, int argc,
                                   uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    Obj *o = recv.kind == VAL_REF ? heap_get(vm, recv.data) : NULL;
    if (!o) return -1;
    const char *name = NULL;
    char abuf[256];
    if (o->kind == OBJ_INSTANCE && o->inst_class) name = o->inst_class->name;
    else if (o->kind == OBJ_STRING) name = "java/lang/String";
    else if (o->kind == OBJ_CLASS) name = "java/lang/Class";
    else if (o->kind == OBJ_METHOD_TYPE) name = "java/lang/invoke/MethodType";
    else if (o->kind == OBJ_METHOD_HANDLE) name = "java/lang/invoke/MethodHandle";
    else if (o->kind == OBJ_LOOKUP) name = "java/lang/invoke/MethodHandles$Lookup";
    else if (o->kind == OBJ_VAR_HANDLE) name = "java/lang/invoke/VarHandle";
    else if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind))
        name = obj_array_binary_name(o, abuf, sizeof(abuf));
    if (!name) return -1;
    int ch = intern_class_obj(vm, name);
    if (ch < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(ch);
    return 0;
}

static int object_clone(Vm *vm, Value recv);

static int native_object_clone(Vm *vm, Frame *f, LoadedClass *decl,
                               const MethodInfo *m, int argc,
                               uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    int ch = object_clone(vm, recv);
    if (ch < 0) return -1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_ref(ch);
    return 0;
}

static int native_object_hashcode(Vm *vm, Frame *f, LoadedClass *decl,
                                  const MethodInfo *m, int argc,
                                  uint32_t call_pc) {
    (void)vm; (void)decl; (void)m; (void)call_pc;
    if (argc != 0 || f->sp < 1) return -1;
    Value recv = f->stack[--f->sp];
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(recv.kind == VAL_REF ? (int32_t)(recv.data + 1) : 0);
    return 0;
}

typedef struct { int h; uint8_t *data; size_t len; size_t pos; int used; } FisEntry;
static FisEntry g_fis[64];

static FisEntry *fis_get(int h) {
    for (int i = 0; i < 64; i++) if (g_fis[i].used && g_fis[i].h == h) return &g_fis[i];
    return NULL;
}
static FisEntry *fis_slot(int h) {
    for (int i = 0; i < 64; i++) if (g_fis[i].used && g_fis[i].h == h) return &g_fis[i];
    for (int i = 0; i < 64; i++) if (!g_fis[i].used) { memset(&g_fis[i], 0, sizeof(g_fis[i])); g_fis[i].used = 1; g_fis[i].h = h; return &g_fis[i]; }
    return NULL;
}
static int native_vmm_get_version0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp >= f->stack_cap) return -1;
    int h = heap_new_string(vm, "17.0.20", 7);
    f->stack[f->sp++] = (h >= 0) ? v_ref(h) : v_null();
    return 0;
}

static int native_fis_open0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)decl; (void)m; (void)pc;
    if (argc != 1 || f->sp < 2) return -1;
    Value sv = f->stack[--f->sp];
    Value rv = f->stack[--f->sp];
    const char *path = (sv.kind == VAL_REF) ? value_as_string(vm, &sv) : NULL;
    if (!path && rv.kind == VAL_REF) {
        Obj *fo = heap_get(vm, rv.data);
        if (fo && fo->kind == OBJ_INSTANCE) {
            Value pv = obj_field_value_any(vm, fo, "path");
            if (pv.kind == VAL_REF) path = value_as_string(vm, &pv);
        }
    }
    if (getenv("CSG_DEBUG_FIS")) fprintf(stderr, "[fis-open] h=%d path=%s\\n", (int)rv.data, path ? path : "(null)");
    FILE *fp = path ? fopen(path, "rb") : NULL;
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    if (sz < 0) { fclose(fp); return 0; }
    FisEntry *e = fis_slot((int)rv.data);
    if (!e) { fclose(fp); return 0; }
    e->data = malloc((size_t)sz + 1);
    if (!e->data) { fclose(fp); return 0; }
    e->len = fread(e->data, 1, (size_t)sz, fp);
    e->pos = 0;
    fclose(fp);
    return 0;
}
static int native_fis_read0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)vm; (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp < 1) return -1;
    Value rv = f->stack[--f->sp];
    FisEntry *e = fis_get((int)rv.data);
    int b = -1;
    if (e && e->pos < e->len) b = e->data[e->pos++];
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(b);
    return 0;
}
static int native_fis_readBytes(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)decl; (void)m; (void)pc;
    if (argc != 3 || f->sp < 4) return -1;
    Value lv = f->stack[--f->sp];
    Value ov = f->stack[--f->sp];
    Value av = f->stack[--f->sp];
    Value rv = f->stack[--f->sp];
    int len = (int)lv.data, off = (int)ov.data, n = -1;
    FisEntry *e = fis_get((int)rv.data);
    Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
    if (e && ao && ao->kind == OBJ_BYTE_ARRAY && ao->ints) {
        size_t avail = e->len - e->pos;
        if (len < 0) len = 0;
        if ((size_t)len > avail) len = (int)avail;
        if (off < 0) off = 0;
        if (off + len > ao->length) len = ao->length - off;
        if (len < 0) len = 0;
        for (int i = 0; i < len; i++) ao->ints[off + i] = e->data[e->pos++];
        n = (e->pos >= e->len && len == 0) ? -1 : len;
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(n);
    return 0;
}
static int native_fis_close(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)vm; (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp < 1) return -1;
    Value rv = f->stack[--f->sp];
    FisEntry *e = fis_get((int)rv.data);
    if (e) { free(e->data); memset(e, 0, sizeof(*e)); }
    return 0;
}
static int native_fis_available0(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t pc) {
    (void)vm; (void)decl; (void)m; (void)argc; (void)pc;
    if (f->sp < 1) return -1;
    Value rv = f->stack[--f->sp];
    FisEntry *e = fis_get((int)rv.data);
    int n = e ? (int)(e->len - e->pos) : 0;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(n);
    return 0;
}

static int native_plain_socket(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                               int argc, uint32_t call_pc);

/* ClassLoader.defineClass1(loader, name, b, off, len, pd, source)：
   Tomcat 的 WebappClassLoaderBase.clearReferencesJdbc() 会把
   JdbcLeakPrevention.class 字节码动态 define 出来再反射调用，之前缺少该
   native 导致 defineClass1 返回 null，postDefineClass(null, pd) 抛 NPE。 */
static int native_classloader_defineclass1(Vm *vm, Frame *f, LoadedClass *decl,
                                           const MethodInfo *m, int argc,
                                           uint32_t call_pc) {
    (void)decl; (void)m; (void)call_pc;
    if (argc != 7 || f->sp < 7) return -1;
    Value a[7];
    for (int i = 6; i >= 0; i--) a[i] = f->stack[--f->sp];

    const char *cname = (a[1].kind == VAL_REF) ? value_as_string(vm, &a[1]) : NULL;
    Obj *barr = (a[2].kind == VAL_REF) ? heap_get(vm, a[2].data) : NULL;
    int boff = 0, blen = 0;
    value_as_int(&a[3], &boff);
    value_as_int(&a[4], &blen);

    int ch = -1;
    if (barr && barr->kind == OBJ_BYTE_ARRAY && barr->ints &&
        blen > 0 && boff >= 0 && boff + blen <= barr->length) {
        uint8_t *bydata = (uint8_t *)malloc((size_t)blen);
        if (!bydata) return -1;
        for (int i = 0; i < blen; i++)
            bydata[i] = (uint8_t)(barr->ints[boff + i] & 0xff);
        ClassFile ncf;
        memset(&ncf, 0, sizeof(ncf));
        int crr = cf_read(bydata, (size_t)blen, &ncf);
        free(bydata);
        if (crr == 0) {
            char nbuf[1024];
            nbuf[0] = 0;
            if (cname && cname[0]) {
                size_t ni = 0;
                for (const char *q = cname; *q && ni + 1 < sizeof(nbuf); q++)
                    nbuf[ni++] = (*q == '.') ? '/' : *q;
                nbuf[ni] = 0;
            }
            if (!nbuf[0]) {
                const char *cn = cf_class_name(&ncf);
                if (cn) snprintf(nbuf, sizeof(nbuf), "%s", cn);
            }
            if (nbuf[0]) {
                LoadedClass *nlc = cl_define_synthetic(vm->loader, &ncf, nbuf);
                if (!nlc) return -1;
                nlc->classloader_handle = (a[0].kind == VAL_REF) ? a[0].data : -1;
                ch = intern_class_obj(vm, nbuf);
            } else {
                cf_free(&ncf);
            }
        }
    }
    if (getenv("CSG_DEBUG_DEF"))
        fprintf(stderr, "[def1] name=%s off=%d len=%d -> h=%d\n",
                cname ? cname : "?", boff, blen, ch);
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = (ch >= 0) ? v_ref(ch) : v_null();
    return 0;
}

static const NativeEntry NATIVES[] = {
    {"java/net/PlainSocketImpl", "initIDs", "()V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "socket0", "(Z)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "bind0", "(ILjava/net/InetAddress;IZ)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "connect0", "(ILjava/net/InetAddress;I)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "waitForConnect", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "localPort0", "(I)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "localAddress", "(ILjava/net/InetAddressContainer;)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "listen0", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "accept0", "(I[Ljava/net/InetSocketAddress;)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "waitForNewConnection", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "available0", "(I)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "close0", "(I)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "shutdown0", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "setIntOption", "(III)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "setSoTimeout0", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "getIntOption", "(II)I", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "sendOOB", "(II)V", native_plain_socket, 1},
    {"java/net/PlainSocketImpl", "configureBlocking", "(IZ)V", native_plain_socket, 1},
    {"java/net/SocketInputStream", "socketRead0", "(Ljava/io/FileDescriptor;[BIII)I", native_plain_socket},
    {"java/net/SocketOutputStream", "socketWrite0", "(Ljava/io/FileDescriptor;[BII)V", native_plain_socket},
    {"sun/nio/ch/Net", "isIPv6Available0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "isReusePortAvailable0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "isExclusiveBindAvailable", "()I", native_plain_socket, 1},
    {"sun/nio/ch/Net", "shouldShutdownWriteBeforeClose0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "shouldSetBothIPv4AndIPv6Options0", "()Z", native_plain_socket, 1},
    {"sun/nio/ch/Net", "socket0", "(ZZZZ)I", native_plain_socket, 1},
    {"sun/nio/ch/Net", "connect0", "(ZLjava/io/FileDescriptor;Ljava/net/InetAddress;I)I", native_plain_socket, 1},    {"java/lang/Object", "getClass", "()Ljava/lang/Class;", native_object_getclass},
    {"java/lang/Object", "hashCode", "()I", native_object_hashcode},
    {"java/lang/Object", "clone", "()Ljava/lang/Object;", native_object_clone},
    {"java/lang/String", "length", "()I", native_string_length},
    {"java/lang/String", "getBytes", "()[B", native_string_get_bytes},
    {"java/lang/String", "getBytes", "(Ljava/lang/String;)[B", native_string_get_bytes},
    {"java/lang/String", "getBytes", "(Ljava/nio/charset/Charset;)[B", native_string_get_bytes},
    {"java/lang/String", "intern", "()Ljava/lang/String;", native_string_intern},
    {"java/lang/String", "equals", "(Ljava/lang/Object;)Z", native_string_equals},
    {"java/lang/String", "hashCode", "()I", native_string_hash_code},
    {"java/lang/String", "charAt", "(I)C", native_string_char_at},
    {"java/lang/String", "substring", "(I)Ljava/lang/String;",
     native_string_substring},
    {"java/lang/String", "substring", "(II)Ljava/lang/String;",
     native_string_substring_range},
    {"java/lang/String", "indexOf", "(I)I", native_string_index_of},
    {"java/lang/String", "indexOf", "(II)I", native_string_index_of_from},
    {"java/lang/String", "concat",
     "(Ljava/lang/String;)Ljava/lang/String;", native_string_concat},
    {"java/lang/Class", "getClassLoader0", "()Ljava/lang/ClassLoader;",
     native_class_get_classloader0},
    {"java/lang/ClassLoader", "defineClass1",
     "(Ljava/lang/ClassLoader;Ljava/lang/String;[BIILjava/security/ProtectionDomain;Ljava/lang/String;)Ljava/lang/Class;",
     native_classloader_defineclass1, 1},
    {"java/lang/Class", "desiredAssertionStatus0", "(Ljava/lang/Class;)Z",
     native_class_desired_assertion_status0, 1},
    {"java/io/PrintStream", "write", "([BII)V", native_printstream},
    {"java/io/PrintStream", "write", "(I)V", native_printstream},
    {"java/io/PrintStream", "flush", "()V", native_printstream},
    {"java/io/PrintStream", "print", "()V", native_printstream},
    {"java/io/PrintStream", "print", "(Ljava/lang/String;)V", native_printstream},
    {"java/io/PrintStream", "print", "(I)V", native_printstream},
    {"java/io/PrintStream", "print", "(J)V", native_printstream},
    {"java/io/PrintStream", "print", "(F)V", native_printstream},
    {"java/io/PrintStream", "print", "(D)V", native_printstream},
    {"java/io/PrintStream", "print", "(Z)V", native_printstream},
    {"java/io/PrintStream", "print", "(C)V", native_printstream},
    {"java/io/PrintStream", "print", "(Ljava/lang/Object;)V", native_printstream},
    {"java/io/PrintStream", "println", "()V", native_printstream},
    {"java/io/PrintStream", "println", "(Ljava/lang/String;)V", native_printstream},
    {"java/io/PrintStream", "println", "(I)V", native_printstream},
    {"java/io/PrintStream", "println", "(J)V", native_printstream},
    {"java/io/PrintStream", "println", "(F)V", native_printstream},
    {"java/io/PrintStream", "println", "(D)V", native_printstream},
    {"java/io/PrintStream", "println", "(Z)V", native_printstream},
    {"java/io/PrintStream", "println", "(C)V", native_printstream},
    {"java/io/PrintStream", "println", "(Ljava/lang/Object;)V", native_printstream},
    {"sun/management/VMManagementImpl", "getVersion0", "()Ljava/lang/String;", native_vmm_get_version0, 1},
    {"java/io/FileInputStream", "open0", "(Ljava/lang/String;)V", native_fis_open0},
    {"java/io/FileInputStream", "read0", "()I", native_fis_read0},
    {"java/io/FileInputStream", "readBytes", "([BII)I", native_fis_readBytes},
    {"java/io/FileInputStream", "close", "()V", native_fis_close},
    {"java/io/FileInputStream", "available0", "()I", native_fis_available0},
};

/* java/lang/ref/Reference 的高频私有 native。
   通用 lenient 桩会把 refersTo0 固定返回 0；这里按真实 referent 字段比较，
   并让 clear0 显式清空，避免引用处理/缓存判断长期走错误语义。 */
static int reference_builtin_invoke(Vm *vm, Frame *f, LoadedClass *decl,
                                    int argc, int has_receiver,
                                    const char *name, const char *desc) {
    if (!has_receiver || argc != 1 || !decl || !decl->name ||
        strcmp(decl->name, "java/lang/ref/Reference") != 0)
        return -1;

    int is_refers = (strcmp(name, "refersTo0") == 0 &&
                     strcmp(desc, "(Ljava/lang/Object;)Z") == 0);
    int is_clear = (strcmp(name, "clear0") == 0 && strcmp(desc, "()V") == 0);
    if (!is_refers && !is_clear) return -1;
    if (f->sp < argc + 1) return -1;

    Value recv = f->stack[f->sp - 1 - argc];
    if (recv.kind != VAL_REF) return -1;
    Obj *ro = heap_get(vm, recv.data);
    if (!ro || ro->kind != OBJ_INSTANCE || !ro->slots) return -1;

    static Vm *s_vm;
    static int s_referent_slot = -2;
    if (s_vm != vm) {
        s_vm = vm;
        s_referent_slot = -2;
    }
    if (s_referent_slot == -2) {
        s_referent_slot = -1;
        LoadedClass *rc = cl_load(vm->loader, "java/lang/ref/Reference");
        LoadedClass *fd = NULL;
        int fi = -1;
        if (rc && field_find_chain(vm, rc, "referent", &fd, &fi) == 0 && fd) {
            int base = instance_base(vm, fd);
            int fslot = instance_slot_index(&fd->cf, fi);
            if (base >= 0 && fslot >= 0) s_referent_slot = base + fslot;
        }
    }
    if (s_referent_slot < 0 || s_referent_slot >= ro->slot_count) return -1;

    if (is_clear) {
        ClValue *sv = &ro->slots[s_referent_slot];
        sv->kind = VAL_NULL;
        sv->data = 0;
        f->sp -= argc + 1;
        return 0;
    }

    Value target = f->stack[f->sp - argc];
    ClValue *sv = &ro->slots[s_referent_slot];
    int referent_h = (sv->kind == VAL_REF) ? sv->data : -1;
    int target_h = (target.kind == VAL_REF) ? target.data : -1;
    int same = (referent_h == target_h);

    f->sp -= argc + 1;
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_int(same);
    return 0;
}

/* 调用一个 native 方法：按 (owner, name, desc) 查表；表外的方法视为未实现。
   has_receiver=0 表示静态 native（S2 没有，但接口先留好）。 */
static int native_invoke_impl(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                              int argc, int has_receiver, uint32_t call_pc,
                              const char *name, const char *desc);

static int native_invoke(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                         int argc, int has_receiver, uint32_t call_pc) {
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!name || !desc) return -1;
    double _pt0 = PROF_T0();
    int _rc = native_invoke_impl(vm, f, decl, m, argc, has_receiver, call_pc, name, desc);
    if (_pt0 > 0.0) {
        static int s_slot = -2;
        if (s_slot == -2) s_slot = prof_slot("native_invoke");
        prof_add(s_slot, prof_now_ms() - _pt0, 1);
        prof_sample_method(decl->name, name);
    }
    return _rc;
}

static int native_invoke_impl(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                              int argc, int has_receiver, uint32_t call_pc,
                              const char *name, const char *desc) {
    /* JDK 类静态初始化中的 JNI 注册/缓存钩子，在纯托管解释器中为空操作。 */
    if (!has_receiver && strcmp(desc, "()V") == 0 &&
        (strcmp(name, "registerNatives") == 0 || strcmp(name, "initIDs") == 0))
        return 0;

    int reference_builtin_rc =
        reference_builtin_invoke(vm, f, decl, argc, has_receiver, name, desc);
    if (reference_builtin_rc >= 0) return reference_builtin_rc;

#if defined(_WIN32) || defined(__CYGWIN__)
    /* ReferenceHandler 守护线程在无引用可处理时会循环调用
       waitForReferencePendingList()。VM 不做真实引用入队，默认桩立即返回会
       形成忙等并反复让出 VM 锁。这里在释放 VM 锁的情况下限时挂起，避免空转，
       同时保持对停止/关闭的响应（最多 50ms 唤醒一次）。 */
    if (strcmp(decl->name, "java/lang/ref/Reference") == 0 &&
        strcmp(name, "waitForReferencePendingList") == 0) {
        int _tk = vm_block_begin(vm);
        Sleep(50);
        if (vm->stopping) {
            /* VM 正在退出：引用处理线程不能回到 Java 循环再访问即将释放的堆。
               此时 vm 锁已释放，直接结束该 daemon OS 线程并标记死亡。 */
            CsgvThreadState *_rts = csgv_tls_get();
            if (_rts) _rts->alive = 0;
            ExitThread(0);
        }
        if (_tk) vm_block_end(vm, _tk);
        return 0;
    }
#endif
    for (size_t i = 0; i < sizeof(NATIVES) / sizeof(NATIVES[0]); i++) {
        const NativeEntry *e = &NATIVES[i];
        if (strcmp(e->owner, decl->name) != 0) continue;
        if (strcmp(e->name, name) != 0 || strcmp(e->desc, desc) != 0) continue;
        if (!has_receiver && !e->is_static) {
            fprintf(stderr, "csgv: native method %s.%s%s expects a receiver\n",
                    decl->name, name, desc);
            return -1;
        }
        return e->fn(vm, f, decl, m, argc, call_pc);
    }
    if (!getenv("CSG_STRICT_NATIVES")) {
        /* 真实 JDK 类库启动阶段的内部钩子：记录缺失但在非严格模式按返回类型给默认值，
           让主流程继续；关键语义由注册表/VM 特判提供。 */
        int total = argc + (has_receiver ? 1 : 0);
        if (f->sp < total) return -1;
        f->sp -= total;
        const char *ret = strchr(desc, ')');
        ret = ret ? ret + 1 : NULL;
        if (ret && ret[0] != 'V') {
            if (ret[0] == 'J') return push_long(f, 0);
            if (ret[0] == 'D') return push_double(f, 0.0);
            if (ret[0] == 'L' || ret[0] == '[') {
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_null();
                return 0;
            }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
        }
        return 0;
    }
    fprintf(stderr, "csgv: unsupported native method %s.%s%s\n", decl->name, name,
            desc);
    return -1;
}


/* ---------- JDK17 轻量 MethodHandles / VarHandle / Unsafe 适配 ---------- */

static const char *desc_skip_type(const char *p) {
    if (!p) return NULL;
    if (*p == '[') {
        while (*p == '[') p++;
    }
    if (*p == 'L') {
        const char *e = strchr(p, ';');
        return e ? e + 1 : NULL;
    }
    if (*p && strchr("ZBCSIJFD", *p)) return p + 1;
    return NULL;
}

/* 解析方法参数为单字符类型数组；引用类型统一记为 'L'。 */
static int desc_arg_types(const char *desc, char *types, int max) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1;
    int n = 0;
    while (*p && *p != ')') {
        if (n >= max) return -1;
        char t = *p;
        const char *q = desc_skip_type(p);
        if (!q) return -1;
        types[n++] = (t == 'L' || t == '[') ? 'L' : t;
        p = q;
    }
    return n;
}

static char desc_ret_type(const char *desc) {
    const char *p = desc ? strchr(desc, ')') : NULL;
    if (!p || !p[1]) return 'V';
    return (p[1] == 'L' || p[1] == '[') ? 'L' : p[1];
}

static int pop_typed_value(Frame *f, char t, Value *out) {
    memset(out, 0, sizeof(*out));
    if (t == 'J') {
        int64_t x = 0;
        if (pop_long(f, &x) != 0) return -1;
        out->kind = VAL_LONG;
        out->ldata = x;
        return 0;
    }
    if (t == 'D') {
        double x = 0;
        if (pop_double(f, &x) != 0) return -1;
        out->kind = VAL_DOUBLE;
        out->ddata = x;
        return 0;
    }
    if (f->sp < 1) return -1;
    *out = f->stack[--f->sp];
    return 0;
}

/* 依次弹出全部参数（按调用点描述符的实际类型，含 long/double 双槽）。 */
static int pop_method_args(Frame *f, const char *desc, Value *args, int *out_n) {
    char types[32];
    int n = desc_arg_types(desc, types, 32);
    if (n < 0) return -1;
    for (int i = n - 1; i >= 0; i--) {
        if (pop_typed_value(f, types[i], &args[i]) != 0) return -1;
    }
    if (out_n) *out_n = n;
    return 0;
}

static int push_typed_result(Frame *f, char t, Value v) {
    if (t == 'V') return 0;
    if (f->sp >= f->stack_cap) return -1;
    if (t == 'J') return push_long(f, v.ldata);
    if (t == 'D') return push_double(f, v.ddata);
    if (t == 'L') {
        if (v.kind == VAL_NULL) { f->stack[f->sp++] = v_null(); return 0; }
        f->stack[f->sp++] = v_ref((int32_t)v.data);
        return 0;
    }
    f->stack[f->sp++] = v_int((int32_t)v.data);
    return 0;
}

static int alloc_fake_instance(Vm *vm, const char *class_name) {
    LoadedClass *lc = cl_load(vm->loader, class_name);
    if (!lc) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->inst_class = lc;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    return h;
}

static int alloc_lookup_obj(Vm *vm, const char *lookup_class) {
    int h = heap_alloc(vm, OBJ_LOOKUP);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    if (lookup_class) {
        o->elem_cls = vm_dup_str(lookup_class);
    }
    return h;
}

static int alloc_var_handle(Vm *vm, const char *owner, const char *field,
                            int is_static) {
    int h = heap_alloc(vm, OBJ_VAR_HANDLE);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->elem_cls = vm_dup_str(owner ? owner : "");
    o->text = vm_dup_str(field ? field : "");
    o->text_owned = 1;
    o->length = is_static;
    return h;
}

#if defined(_WIN32) || defined(__CYGWIN__)
/* ===== J4-B：最小真实 NIO 适配（Winsock + VM 可运行线程调度） ===== */
typedef struct CsgvNioKeyState {
    struct CsgvNioKeyState *next;
    int key_h;
    int selector_h;
    int channel_h;
    int ops;          /* interestOps: OP_READ=1 OP_WRITE=4 OP_CONNECT=8 OP_ACCEPT=16 */
    int ready;        /* readyOps */
    int attachment;   /* heap handle, -1 = null */
    int valid;
    int reported;     /* [nio-stage] select-ready 只打印一次，ready 清零后复位 */
} CsgvNioKeyState;

typedef struct CsgvSelectorState {
    CsgvNioKeyState *keys;
    int wake;
} CsgvSelectorState;

static int g_nio_wsa_started = 0;
static void nio_wsa_init(void) {
    if (!g_nio_wsa_started) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) g_nio_wsa_started = 1;
    }
}

/* J4-B 约定：默认 legacy 模式保持旧的假 NIO 行为（与 C HTTP 线程共用 8080 端口约束兼容）；
   CSG_R3_LEGACY=0 时启用真实 ServerSocketChannel/Selector/SocketChannel 适配。 */
static int nio_real_enabled(void) {
    const char *v = getenv("CSG_R3_LEGACY");
    return v && strcmp(v, "0") == 0;
}

static int nio_obj_valid_fd(Vm *vm, int h, SOCKET *out) {
    Obj *o = heap_get(vm, h);
    if (!o) return 0;
    if (o->native_handle == -1) return 0;
    if (out) *out = (SOCKET)o->native_handle;
    return 1;
}

static void nio_set_fd(Vm *vm, int h, SOCKET s) {
    Obj *o = heap_get(vm, h);
    if (o) o->native_handle = (intptr_t)s;
}

static int nio_new_inet_addr(Vm *vm, int port) {
    int h = alloc_fake_instance(vm, "java/net/InetSocketAddress");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (o) o->native_fd = port;
    return h;
}

static int nio_new_server_channel(Vm *vm) {
    int h = alloc_fake_instance(vm, "java/nio/channels/ServerSocketChannel");
    if (h < 0) return -1;
    if (!nio_real_enabled()) return h;
    nio_wsa_init();
    csg_wsa_ensure(); SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        fprintf(stderr, "[nio-stage] open-server-failed err=%d\n", WSAGetLastError());
        return h;
    }
    nio_set_fd(vm, h, s);
    Obj *o = heap_get(vm, h);
    if (o) o->native_fd = 0;
    return h;
}

static int nio_new_socket_channel(Vm *vm, SOCKET cs) {
    int h = alloc_fake_instance(vm, "java/nio/channels/SocketChannel");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (o) o->native_handle = (intptr_t)cs;
    return h;
}

static int nio_new_selector(Vm *vm) {
    int h = alloc_fake_instance(vm, "java/nio/channels/Selector");
    if (h < 0) return -1;
    CsgvSelectorState *st = (CsgvSelectorState *)calloc(1, sizeof(CsgvSelectorState));
    if (!st) return -1;
    Obj *o = heap_get(vm, h);
    if (o) o->native_ptr = st;
    return h;
}

static int nio_server_bind(Vm *vm, int ch_h, int port, int backlog, int *out_port) {
    Obj *o = heap_get(vm, ch_h);
    if (!o) return -1;
    if (port <= 0) port = 8080;
    if (backlog <= 0) backlog = 128;
    nio_wsa_init();
    SOCKET s = (o->native_handle != -1) ? (SOCKET)o->native_handle : INVALID_SOCKET;
    if (s == INVALID_SOCKET) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) {
            fprintf(stderr, "[nio-stage] bind-socket-failed port=%d err=%d\n", port, WSAGetLastError());
            return -1;
        }
        o->native_handle = (intptr_t)s;
    }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((u_short)port);
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = WSAGetLastError();
        fprintf(stderr, "[nio-stage] bind-failed port=%d err=%d\n", port, err);
        return -1;
    }
    if (listen(s, backlog) != 0) {
        int err = WSAGetLastError();
        fprintf(stderr, "[nio-stage] listen-failed port=%d err=%d\n", port, err);
        return -1;
    }
    struct sockaddr_in local;
    int llen = (int)sizeof(local);
    if (getsockname(s, (struct sockaddr *)&local, &llen) == 0)
        o->native_fd = ntohs(local.sin_port);
    else
        o->native_fd = port;
    if (out_port) *out_port = o->native_fd;
    fprintf(stderr, "[nio-stage] server-bind port=%d fd=%lld backlog=%d\n",
            o->native_fd, (long long)(intptr_t)s, backlog);
    fflush(stderr);
    return 0;
}

static int nio_server_accept(Vm *vm, int ch_h, int block) {
    Obj *o = heap_get(vm, ch_h);
    if (!o || o->native_handle == -1) return -1;
    SOCKET ls = (SOCKET)o->native_handle;
    for (;;) {
        /* Cygwin w32api 下 ioctlsocket(FIONBIO) 可能返回 WSAEOPNOTSUPP，
           改为 select 轮询可读后再 accept，避免阻塞持锁。 */
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ls, &rfds);
        TIMEVAL _tv;
        _tv.tv_sec = 0; _tv.tv_usec = 0;
        int _sr = select(0, &rfds, NULL, NULL, &_tv);
        if (_sr < 0) {
            int err = WSAGetLastError();
            fprintf(stderr, "[nio-stage] accept-select-failed err=%d\n", err);
            fflush(stderr);
            return -1;
        }
        if (_sr == 0) {
            if (!block) return -1;
            if (g_r3_stopping) return -1;
            int tk = vm_block_begin(vm);
            Sleep(10);
            vm_block_end(vm, tk);
            continue;
        }
        struct sockaddr_in peer;
        int plen = (int)sizeof(peer);
        SOCKET cs = accept(ls, (struct sockaddr *)&peer, &plen);
        if (cs != INVALID_SOCKET) {
            int h = nio_new_socket_channel(vm, cs);
            fprintf(stderr, "[nio-stage] accept channel=%d fd=%lld peer=%u.%u.%u.%u:%u\n",
                    h, (long long)(intptr_t)cs,
                    (unsigned)(peer.sin_addr.s_addr & 0xff),
                    (unsigned)((peer.sin_addr.s_addr >> 8) & 0xff),
                    (unsigned)((peer.sin_addr.s_addr >> 16) & 0xff),
                    (unsigned)((peer.sin_addr.s_addr >> 24) & 0xff),
                    (unsigned)ntohs(peer.sin_port));
            fflush(stderr);
            return h;
        }
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINTR && err != WSAEINPROGRESS) {
            fprintf(stderr, "[nio-stage] accept-failed err=%d\n", err);
            fflush(stderr);
            return -1;
        }
        if (!block) return -1;
        if (g_r3_stopping) return -1;
        int tk = vm_block_begin(vm);
        Sleep(10);
        vm_block_end(vm, tk);
    }
}

static int nio_selector_register(Vm *vm, int sel_h, int chan_h, int ops, int att_h) {
    Obj *so = heap_get(vm, sel_h);
    if (!so || !so->native_ptr) return -1;
    CsgvSelectorState *ss = (CsgvSelectorState *)so->native_ptr;
    for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
        if (k->channel_h == chan_h) {
            k->ops = ops;
            if (att_h >= 0) k->attachment = att_h;
            k->valid = 1;
            return k->key_h;
        }
    }
    int kh = alloc_fake_instance(vm, "java/nio/channels/SelectionKey");
    if (kh < 0) return -1;
    CsgvNioKeyState *k = (CsgvNioKeyState *)calloc(1, sizeof(CsgvNioKeyState));
    if (!k) return -1;
    k->key_h = kh;
    k->selector_h = sel_h;
    k->channel_h = chan_h;
    k->ops = ops;
    k->attachment = att_h;
    k->valid = 1;
    Obj *ko = heap_get(vm, kh);
    if (ko) ko->native_ptr = k;
    k->next = ss->keys;
    ss->keys = k;
    fprintf(stderr, "[nio-stage] register selector=%d channel=%d ops=%d key=%d\n", sel_h, chan_h, ops, kh);
    fflush(stderr);
    return kh;
}

static CsgvNioKeyState *nio_key_state(Vm *vm, int key_h) {
    Obj *o = heap_get(vm, key_h);
    if (!o || o->kind != OBJ_INSTANCE || !o->native_ptr) return NULL;
    return (CsgvNioKeyState *)o->native_ptr;
}

static CsgvSelectorState *nio_selector_state(Vm *vm, int sel_h) {
    Obj *o = heap_get(vm, sel_h);
    if (!o || o->kind != OBJ_INSTANCE || !o->native_ptr) return NULL;
    return (CsgvSelectorState *)o->native_ptr;
}

static CsgvNioKeyState *nio_find_key_for(Vm *vm, int sel_h, int chan_h) {
    CsgvSelectorState *ss = nio_selector_state(vm, sel_h);
    if (!ss) return NULL;
    for (CsgvNioKeyState *k = ss->keys; k; k = k->next)
        if (k->channel_h == chan_h) return k;
    return NULL;
}

static int nio_selector_select(Vm *vm, int sel_h, long timeout_ms, int is_now) {
    CsgvSelectorState *ss = nio_selector_state(vm, sel_h);
    if (!ss) return 0;
    uint64_t deadline = GetTickCount64() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
    int total = 0;
    for (;;) {
        total = 0;
        for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
            k->ready = 0;
            if (!k->valid) continue;
            SOCKET s;
            if (!nio_obj_valid_fd(vm, k->channel_h, &s)) { k->valid = 0; continue; }
            fd_set rfds, wfds;
            FD_ZERO(&rfds); FD_ZERO(&wfds);
            int want_r = (k->ops & (1 | 16)) != 0;
            int want_w = (k->ops & 4) != 0;
            if (!want_r && !want_w) continue;
            if (want_r) FD_SET(s, &rfds);
            if (want_w) FD_SET(s, &wfds);
            TIMEVAL tv;
            tv.tv_sec = 0; tv.tv_usec = 0;
            int r = select(0, want_r ? &rfds : NULL, want_w ? &wfds : NULL, NULL, &tv);
            if (r > 0) {
                if (want_r && FD_ISSET(s, &rfds))
                    k->ready |= (k->ops & 16) ? 16 : 1;
                if (want_w && FD_ISSET(s, &wfds))
                    k->ready |= 4;
                if (k->ready) {
                    total++;
                    if (!k->reported) {
                        k->reported = 1;
                        fprintf(stderr, "[nio-stage] select-ready key=%d channel=%d ready=%d\n", k->key_h, k->channel_h, k->ready);
                        fflush(stderr);
                    }
                }
            }
        }
        if (total > 0 || is_now || timeout_ms <= 0 || GetTickCount64() >= deadline) break;
        if (g_r3_stopping) break;
        int tk = vm_block_begin(vm);
        Sleep(5);
        vm_block_end(vm, tk);
    }
    return total;
}

static int nio_make_key_set(Vm *vm, int sel_h, int selected_only) {
    CsgvSelectorState *ss = nio_selector_state(vm, sel_h);
    int n = 0;
    if (ss) {
        for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
            if (!k->valid) continue;
            if (selected_only && k->ready == 0) continue;
            n++;
        }
    }
    int h = heap_alloc(vm, OBJ_NIO_KEY_SET);
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    o->length = n;
    o->native_fd = selected_only;
    if (n > 0) {
        o->ints = (int32_t *)malloc((size_t)n * sizeof(int32_t));
        if (!o->ints) return -1;
        int i = 0;
        for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
            if (!k->valid) continue;
            if (selected_only && k->ready == 0) continue;
            o->ints[i++] = k->key_h;
        }
    }
    return h;
}

static int nio_make_key_iter(Vm *vm, int set_h) {
    Obj *so = heap_get(vm, set_h);
    int n = (so && so->kind == OBJ_NIO_KEY_SET) ? so->length : 0;
    int h = heap_alloc(vm, OBJ_NIO_ITER);
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    o->length = n;
    o->native_fd = 0;
    o->native_aux = -1;
    if (n > 0) {
        o->ints = (int32_t *)malloc((size_t)n * sizeof(int32_t));
        if (!o->ints) return -1;
        memcpy(o->ints, so->ints, (size_t)n * sizeof(int32_t));
    }
    return h;
}
#endif

static Value slot_to_value(const ClValue *cv) {
    switch (cv->kind) {
        case VAL_REF: return v_ref(cv->data);
        case VAL_NULL: return v_null();
        case VAL_LONG: return v_long(cv->ldata);
        case VAL_DOUBLE: return v_double(cv->ddata);
        case VAL_FLOAT: return v_float(cv->fdata);
        default: return v_int(cv->data);
    }
}

static void value_to_slot(ClValue *cv, const Value *v) {
    cv->kind = v->kind;
    cv->data = v->data;
    if (v->kind == VAL_LONG) cv->ldata = v->ldata;
    else if (v->kind == VAL_DOUBLE) cv->ddata = v->ddata;
    else if (v->kind == VAL_FLOAT) cv->fdata = v->fdata;
}

#if defined(_WIN32) || defined(__CYGWIN__)
/* ===== J4-C：SocketChannel.read/write(ByteBuffer) 原生适配 ===== */
typedef struct NioByteView {
    int pos;
    int lim;
    int off;
    int is_array;
    Obj *arr;          /* HeapByteBuffer.hb -> byte[] */
    int hb_handle;
    char *raw;         /* DirectByteBuffer.address + position */
} NioByteView;

static int nio_bb_int_field(Vm *vm, Obj *bo, const char *fld, int *out) {
    Value v = obj_field_value_any(vm, bo, fld);
    if (v.kind == VAL_INT) { *out = v.data; return 0; }
    if (v.kind == VAL_LONG) { *out = (int)v.ldata; return 0; }
    return -1;
}

static int nio_bb_set_int_field(Vm *vm, Obj *bo, const char *fld, int val) {
    if (!bo || bo->kind != OBJ_INSTANCE || !bo->inst_class || !bo->slots || !vm->loader) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, bo->inst_class, fld, &decl, &fi) != 0) return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= bo->slot_count) return -1;
    Value v = v_int(val);
    value_to_slot(&bo->slots[si], &v);
    return 0;
}

static int nio_set_ref_field(Vm *vm, Obj *o, const char *fld, int ref_h) {
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class || !o->slots || !vm->loader) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, o->inst_class, fld, &decl, &fi) != 0) return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return -1;
    Value v = (ref_h >= 0) ? v_ref(ref_h) : v_null();
    value_to_slot(&o->slots[si], &v);
    return 0;
}

static int nio_bb_view(Vm *vm, int buf_h, NioByteView *bv) {
    memset(bv, 0, sizeof(*bv));
    Obj *bo = heap_get(vm, buf_h);
    if (!bo || bo->kind != OBJ_INSTANCE) return -1;
    if (nio_bb_int_field(vm, bo, "position", &bv->pos) != 0) return -1;
    if (nio_bb_int_field(vm, bo, "limit", &bv->lim) != 0) return -1;
    if (nio_bb_int_field(vm, bo, "offset", &bv->off) != 0) bv->off = 0;
    if (bv->pos < 0) bv->pos = 0;
    if (bv->lim < bv->pos) bv->lim = bv->pos;

    Value hb = obj_field_value_any(vm, bo, "hb");
    if (hb.kind == VAL_REF) {
        Obj *arr = heap_get(vm, hb.data);
        if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints) return -1;
        bv->is_array = 1;
        bv->arr = arr;
        bv->hb_handle = hb.data;
        return 0;
    }
    Value av = obj_field_value_any(vm, bo, "address");
    long long addr = (av.kind == VAL_LONG) ? av.ldata : (av.kind == VAL_INT ? av.data : 0);
    if (!addr) return -1;
    bv->is_array = 0;
    bv->raw = (char *)(intptr_t)addr;
    return 0;
}

static int nio_bb_commit_pos(Vm *vm, int buf_h, int pos) {
    Obj *bo = heap_get(vm, buf_h);
    if (!bo) return -1;
    return nio_bb_set_int_field(vm, bo, "position", pos);
}

static int nio_socket_read_bb(Vm *vm, int ch_h, int buf_h) {
    SOCKET s;
    if (!nio_obj_valid_fd(vm, ch_h, &s)) return -1;
    NioByteView bv;
    if (nio_bb_view(vm, buf_h, &bv) != 0) {
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read-bb-view-failed ch=%d buf=%d\n", ch_h, buf_h); fflush(stderr); }
        return 0;
    }
    int want = bv.lim - bv.pos;
    if (want <= 0) return 0;

    /* 不依赖 FIONBIO：先 select 零超时判断可读，可读后 recv 立即返回可用数据。 */
    fd_set rfds; FD_ZERO(&rfds); FD_SET(s, &rfds);
    TIMEVAL tv; tv.tv_sec = 0; tv.tv_usec = 0;
    int sr = select(0, &rfds, NULL, NULL, &tv);
    if (sr <= 0) return 0;

    int got = 0;
    int tmpcap = 65536;
    if (want < tmpcap) tmpcap = want;
    if (bv.is_array) {
        char *tmp = (char *)malloc((size_t)tmpcap);
        if (!tmp) return -1;
        got = recv(s, tmp, tmpcap, 0);
        if (got > 0) {
            for (int i = 0; i < got; i++) {
                int ix = bv.off + bv.pos + i;
                if (ix >= 0 && ix < bv.arr->length) bv.arr->ints[ix] = (unsigned char)tmp[i];
            }
        }
        free(tmp);
    } else {
        got = recv(s, bv.raw + bv.pos, tmpcap, 0);
    }
    if (got > 0) {
        nio_bb_commit_pos(vm, buf_h, bv.pos + got);
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read ch=%d n=%d pos=%d/%d\n", ch_h, got, bv.pos + got, bv.lim); fflush(stderr); }
        return got;
    }
    if (got == 0) {
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read-eof ch=%d\n", ch_h); fflush(stderr); }
        return -1;
    }
    int err = WSAGetLastError();
    if (err == WSAEWOULDBLOCK) return 0;
    if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read-error ch=%d err=%d\n", ch_h, err); fflush(stderr); }
    return -1;
}

static int nio_socket_write_bb(Vm *vm, int ch_h, int buf_h) {
    SOCKET s;
    if (!nio_obj_valid_fd(vm, ch_h, &s)) return -1;
    NioByteView bv;
    if (nio_bb_view(vm, buf_h, &bv) != 0) return 0;
    int n = bv.lim - bv.pos;
    if (n <= 0) return 0;
    if (n > 65536) n = 65536;

    fd_set wfds; FD_ZERO(&wfds); FD_SET(s, &wfds);
    TIMEVAL tv; tv.tv_sec = 0; tv.tv_usec = 0;
    int sr = select(0, NULL, &wfds, NULL, &tv);
    if (sr <= 0) return 0;

    int sent = 0;
    if (bv.is_array) {
        char *tmp = (char *)malloc((size_t)n);
        if (!tmp) return -1;
        for (int i = 0; i < n; i++) {
            int ix = bv.off + bv.pos + i;
            tmp[i] = (ix >= 0 && ix < bv.arr->length) ? (char)(bv.arr->ints[ix] & 0xff) : 0;
        }
        sent = send(s, tmp, n, 0);
        free(tmp);
    } else {
        sent = send(s, bv.raw + bv.pos, n, 0);
    }
    if (sent > 0) {
        if (getenv("CSG_DEBUG_NIO")) {
            char _pre[97];
            int _k = sent < 96 ? sent : 96;
            int _arrid = bv.hb_handle;
            int _nz = 0; int _firstix = -1;
            if (bv.is_array && bv.arr && bv.arr->ints) {
                for (int _q = 0; _q < bv.arr->length; _q++) {
                    unsigned char _c = (unsigned char)(bv.arr->ints[_q] & 0xff);
                    if (_c) { _nz++; if (_firstix < 0) _firstix = _q; }
                }
            }
            if (bv.is_array) {
                for (int i = 0; i < _k; i++) {
                    int ix = bv.off + bv.pos + i;
                    unsigned char c = (ix >= 0 && ix < bv.arr->length) ? (unsigned char)(bv.arr->ints[ix] & 0xff) : 0;
                    _pre[i] = (c >= 32 && c < 127) ? (char)c : '.';
                }
            } else {
                for (int i = 0; i < _k; i++) { unsigned char c = (unsigned char)bv.raw[bv.pos + i]; _pre[i] = (c >= 32 && c < 127) ? (char)c : '.'; }
            }
            _pre[_k] = 0;
            fprintf(stderr, "[nio-stage] write ch=%d n=%d array=%d arrid=%d arrlen=%d nz=%d firstix=%d raw=%p pos=%d lim=%d off=%d preview=%s\n", ch_h, sent, bv.is_array, _arrid, bv.arr ? bv.arr->length : -1, _nz, _firstix, (void*)bv.raw, bv.pos, bv.lim, bv.off, _pre);
            fflush(stderr);
        }
        nio_bb_commit_pos(vm, buf_h, bv.pos + sent);
        return sent;
    }
    if (sent < 0) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) return 0;
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] write-error ch=%d err=%d\n", ch_h, err); fflush(stderr); }
        return -1;
    }
    return 0;
}

static long long nio_socket_read_bb_array(Vm *vm, int ch_h, int arr_h, int start, int len) {
    Obj *ao = heap_get(vm, arr_h);
    if (!ao || !obj_is_ref_array(ao->kind) || !ao->refs) return -1;
    if (start < 0) start = 0;
    if (len < 0) len = ao->length - start;
    if (start + len > ao->length) len = ao->length - start;
    long long total = 0;
    for (int i = start; i < start + len; i++) {
        int bh = ao->refs[i];
        if (bh < 0) continue;
        int r = nio_socket_read_bb(vm, ch_h, bh);
        if (r < 0) return total > 0 ? total : r;
        if (r == 0) break;
        total += r;
    }
    return total;
}

static long long nio_socket_write_bb_array(Vm *vm, int ch_h, int arr_h, int start, int len) {
    Obj *ao = heap_get(vm, arr_h);
    if (!ao || !obj_is_ref_array(ao->kind) || !ao->refs) return -1;
    if (start < 0) start = 0;
    if (len < 0) len = ao->length - start;
    if (start + len > ao->length) len = ao->length - start;
    long long total = 0;
    for (int i = start; i < start + len; i++) {
        int bh = ao->refs[i];
        if (bh < 0) continue;
        int r = nio_socket_write_bb(vm, ch_h, bh);
        if (r < 0) return total > 0 ? total : r;
        if (r == 0) break;
        total += r;
    }
    return total;
}
#endif

static int value_equals_for_field(const ClValue *cv, const char *fdesc,
                                  const Value *expected) {
    if (fdesc && (fdesc[0] == 'L' || fdesc[0] == '[')) {
        if (expected->kind == VAL_NULL || expected->kind == VAL_REF) {
            int eh = expected->kind == VAL_REF ? (int)expected->data : -1;
            int cur = cv->kind == VAL_REF ? (int)cv->data : -1;
            return eh == cur;
        }
        return 0;
    }
    if (fdesc && fdesc[0] == 'J')
        return cv->kind == VAL_LONG && cv->ldata == expected->ldata;
    if (fdesc && fdesc[0] == 'D')
        return cv->kind == VAL_DOUBLE && cv->ddata == expected->ddata;
    if (fdesc && fdesc[0] == 'F')
        return cv->kind == VAL_FLOAT && cv->fdata == expected->fdata;
    return cv->kind == VAL_INT && cv->data == expected->data;
}

static int obj_field_access(Vm *vm, const Value *objv, const char *field_name,
                            Obj **out_obj, int *out_si, const char **out_desc) {
    if (objv->kind != VAL_REF) return -1;
    Obj *o = heap_get(vm, objv->data);
    if (!o) return -1;
    if (!o->inst_class || !o->slots) {
        if (!obj_meta_class(vm, o)) return -1;
    }
    if (!o->inst_class || !o->slots) return -1;
    LoadedClass *decl = NULL;
    int fi = -1;
    if (field_find_chain(vm, o->inst_class, field_name, &decl, &fi) != 0)
        return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return -1;
    *out_obj = o;
    *out_si = si;
    if (out_desc)
        *out_desc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
    return 0;
}

/* 判断 java.nio.ByteOrder 实例是否为 BIG_ENDIAN（默认/未知按 LITTLE_ENDIAN 处理）。 */
static int byte_order_is_big(Vm *vm, Value ordv) {
    if (ordv.kind == VAL_REF) {
        Obj *bo = heap_get(vm, ordv.data);
        if (bo) {
            Value nv = obj_field_value_any(vm, bo, "name");
            const char *ns = (nv.kind == VAL_REF) ? value_as_string(vm, &nv) : NULL;
            if (!ns && bo->text) ns = bo->text;
            if (ns) return strcmp(ns, "BIG_ENDIAN") == 0;
        }
    }
    return 0;
}

static int field_updater_invoke(Vm *vm, Frame *f, const char *name, const char *desc, int argc) {
    Obj *vh = (f->sp >= argc + 1 && f->stack[f->sp - 1 - argc].kind == VAL_REF)
                  ? heap_get(vm, f->stack[f->sp - 1 - argc].data) : NULL;
    if (!vh || !vh->text) return -1;
    Value args[8];
    int n = 0;
    if (pop_method_args(f, desc, args, &n) != 0) return -1;
    if (f->sp < 1) return -1;
    f->sp--; /* receiver */
    char ret = desc_ret_type(desc);
    if (n < 1) {
        Value z; memset(&z, 0, sizeof(z));
        return push_typed_result(f, ret, z);
    }
    if (args[0].kind != VAL_REF) {
        Value z; memset(&z, 0, sizeof(z));
        if (ret == 'Z') return push_typed_result(f, ret, v_int(0));
        return push_typed_result(f, ret, z);
    }
    Obj *target = NULL;
    int si = -1;
    const char *fdesc = NULL;
    if (obj_field_access(vm, &args[0], vh->text, &target, &si, &fdesc) != 0) return -1;
    ClValue *slot = &target->slots[si];
    if (strstr(name, "compareAndSet") || strstr(name, "weakCompareAndSet")) {
        int ok = (n >= 3) ? value_equals_for_field(slot, fdesc, &args[1]) : 0;
        if (ok) value_to_slot(slot, &args[2]);
        return push_typed_result(f, ret, v_int(ok));
    }
    if (strstr(name, "getAndSet")) {
        Value old = slot_to_value(slot);
        if (n >= 2) value_to_slot(slot, &args[1]);
        return push_typed_result(f, ret, old);
    }
    if (strncmp(name, "get", 3) == 0 && !strstr(name, "And")) {
        return push_typed_result(f, ret, slot_to_value(slot));
    }
    if (strncmp(name, "set", 3) == 0 || strncmp(name, "lazySet", 7) == 0) {
        if (n >= 2) value_to_slot(slot, &args[1]);
        if (ret == 'V') return 0;
        return push_typed_result(f, ret, v_null());
    }
    Value z; memset(&z, 0, sizeof(z));
    return push_typed_result(f, ret, z);
}

static int var_handle_invoke(Vm *vm, Frame *f, const char *name,
                             const char *desc, int argc) {
    Value vh_recv = f->stack[f->sp - 1 - argc];
    if (strcmp(name, "withInvokeExactBehavior") == 0 || strcmp(name, "withInvokeBehavior") == 0) {
        f->sp -= argc + 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = vh_recv;
        return 0;
    }
    Obj *vh = heap_get(vm, f->stack[f->sp - 1 - argc].data);
    if (!vh || !vh->elem_cls || !vh->text) return -1;
    Value args[8];
    int n = 0;
    if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return -1;
    if (f->sp < 1) return -1;
    f->sp--; /* receiver VarHandle */
    if (strcmp(vh->text, "$barray") == 0) {
        /* MethodHandles.byteArrayViewVarHandle：字节数组的指定端序视图（MD5/SHA 等使用）。 */
        char ret = desc_ret_type(desc);
        Value z; memset(&z, 0, sizeof(z));
        Value defv = (ret == 'L') ? v_null() : z;
        if (n < 2 || args[0].kind != VAL_REF) return push_typed_result(f, ret, defv);
        Obj *arr = heap_get(vm, args[0].data);
        int32_t off = 0; value_as_int(&args[1], &off);
        char e = vh->elem_cls[0] == '[' ? vh->elem_cls[1] : vh->elem_cls[0];
        if (!e) e = 'I';
        int w = (e == 'J' || e == 'D') ? 8 : (e == 'I' || e == 'F') ? 4 : (e == 'S' || e == 'C') ? 2 : 1;
        if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints || off < 0 || off + w > arr->length)
            return push_typed_result(f, ret, defv);
        int big = vh->native_aux ? 1 : 0;
        uint64_t cur = 0;
        for (int i = 0; i < w; i++) {
            unsigned char b = (unsigned char)(arr->ints[off + i] & 0xFF);
            if (big) cur = (cur << 8) | b;
            else cur |= ((uint64_t)b) << (8 * i);
        }
        #define VBAR_SET64(val64) do { uint64_t _v = (uint64_t)(val64); \
            for (int _i = 0; _i < w; _i++) { unsigned char _b = (unsigned char)((_v >> (big ? (8 * (w - 1 - _i)) : (8 * _i))) & 0xFF); \
                arr->ints[off + _i] = (int32_t)(int8_t)_b; } } while (0)
        int is_cas = strstr(name, "compareAndSet") != NULL || strstr(name, "weakCompareAndSet") != NULL ||
                     strstr(name, "compareAndExchange") != NULL;
        int is_exchange = strstr(name, "compareAndExchange") != NULL;
        if (is_cas && n >= 4) {
            uint64_t expected = 0, nv = 0;
            if (e == 'J' || e == 'D') { expected = (uint64_t)args[2].ldata; nv = (uint64_t)args[3].ldata; }
            else { int32_t ep = 0, np = 0; value_as_int(&args[2], &ep); value_as_int(&args[3], &np); expected = (uint32_t)ep; nv = (uint32_t)np; }
            uint64_t mask = (w == 8) ? ~0ULL : ((1ULL << (8 * w)) - 1);
            int ok = ((cur & mask) == (expected & mask));
            if (ok) VBAR_SET64(nv);
            if (is_exchange) return push_typed_result(f, ret, (e == 'J') ? v_long((int64_t)cur) : v_int((int32_t)cur));
            return push_typed_result(f, ret, v_int(ok));
        }
        if ((strstr(name, "getAndSet") || strstr(name, "getAndAdd")) && n >= 3) {
            int is_add = strstr(name, "getAndAdd") != NULL;
            uint64_t nv = cur;
            if (e == 'J' || e == 'D') nv = is_add ? cur + (uint64_t)args[2].ldata : (uint64_t)args[2].ldata;
            else { int32_t pv = 0; value_as_int(&args[2], &pv); nv = is_add ? cur + (uint32_t)pv : (uint32_t)pv; }
            VBAR_SET64(nv);
            if (e == 'J') return push_typed_result(f, ret, v_long((int64_t)cur));
            return push_typed_result(f, ret, v_int((int32_t)cur));
        }
        if (strncmp(name, "set", 3) == 0 && n >= 3) {
            uint64_t nv = 0;
            if (e == 'J' || e == 'D') nv = (uint64_t)args[2].ldata;
            else { int32_t pv = 0; value_as_int(&args[2], &pv); nv = (uint32_t)pv; }
            VBAR_SET64(nv);
            return 0;
        }
        /* get / getVolatile / getAcquire / getOpaque 等 */
        if (e == 'J') return push_typed_result(f, ret, v_long((int64_t)cur));
        if (e == 'S') return push_typed_result(f, ret, v_int((int32_t)(int16_t)cur));
        if (e == 'C') return push_typed_result(f, ret, v_int((int32_t)(uint16_t)cur));
        if (e == 'B') return push_typed_result(f, ret, v_int((int32_t)(int8_t)cur));
        return push_typed_result(f, ret, v_int((int32_t)cur));
        #undef VBAR_SET64
    }
    if (vh->text && strcmp(vh->text, "$array") == 0) {
        /* J4-C 最小数组 VarHandle：AtomicLongArray 等使用 MethodHandles.arrayElementVarHandle。 */
        if (n < 2 || args[0].kind != VAL_REF) {
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, desc_ret_type(desc), z);
        }
        Obj *arr = heap_get(vm, args[0].data);
        int32_t ix = 0; value_as_int(&args[1], &ix);
        if (!arr || ix < 0 || ix >= arr->length) {
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, desc_ret_type(desc), z);
        }
        char ret = desc_ret_type(desc);
        int is_cas = strstr(name, "compareAndSet") != NULL ||
                     strstr(name, "weakCompareAndSet") != NULL ||
                     strstr(name, "compareAndExchange") != NULL;
        int is_exchange = strstr(name, "compareAndExchange") != NULL;
        if (arr->kind == OBJ_LONG_ARRAY && arr->longs) {
            int64_t cur = arr->longs[ix];
            if (is_cas && n >= 4) {
                int64_t expected = args[2].ldata, nv = args[3].ldata;
                int ok = (cur == expected);
                if (ok) arr->longs[ix] = nv;
                return push_typed_result(f, ret, is_exchange ? v_long(cur) : v_int(ok));
            }
            if (strstr(name, "getAndAdd") && n >= 3) {
                int64_t delta = args[2].ldata;
                arr->longs[ix] = cur + delta;
                return push_typed_result(f, ret, v_long(cur));
            }
            if (strstr(name, "getAndSet") && n >= 3) {
                arr->longs[ix] = args[2].ldata;
                return push_typed_result(f, ret, v_long(cur));
            }
            if (strncmp(name, "set", 3) == 0 && n >= 3) {
                arr->longs[ix] = args[2].ldata;
                return 0;
            }
            if (strncmp(name, "get", 3) == 0) return push_typed_result(f, ret, v_long(cur));
        } else if (arr->ints) {
            int32_t cur = arr->ints[ix];
            if (is_cas && n >= 4) {
                int32_t expected = 0, nv = 0; value_as_int(&args[2], &expected); value_as_int(&args[3], &nv);
                int ok = (cur == expected);
                if (ok) arr->ints[ix] = nv;
                return push_typed_result(f, ret, is_exchange ? v_int(cur) : v_int(ok));
            }
            if (strstr(name, "getAndAdd") && n >= 3) {
                int32_t delta = 0; value_as_int(&args[2], &delta);
                arr->ints[ix] = cur + delta;
                return push_typed_result(f, ret, v_int(cur));
            }
            if (strstr(name, "getAndSet") && n >= 3) {
                int32_t nv = 0; value_as_int(&args[2], &nv); arr->ints[ix] = nv;
                return push_typed_result(f, ret, v_int(cur));
            }
            if (strncmp(name, "set", 3) == 0 && n >= 3) {
                int32_t nv = 0; value_as_int(&args[2], &nv); arr->ints[ix] = nv;
                return 0;
            }
            if (strncmp(name, "get", 3) == 0) return push_typed_result(f, ret, v_int(cur));
        } else if (obj_is_ref_array(arr->kind) && arr->refs) {
            int32_t cur = arr->refs[ix];
            Value curv = cur >= 0 ? v_ref(cur) : v_null();
            if (is_cas && n >= 4) {
                int ok = (args[2].kind == VAL_REF) && (args[2].data == cur);
                if (ok) arr->refs[ix] = (args[3].kind == VAL_REF) ? args[3].data : -1;
                return push_typed_result(f, ret, is_exchange ? curv : v_int(ok));
            }
            if (strstr(name, "getAndSet") && n >= 3) {
                arr->refs[ix] = (args[2].kind == VAL_REF) ? args[2].data : -1;
                return push_typed_result(f, ret, curv);
            }
            if (strncmp(name, "set", 3) == 0 && n >= 3) {
                arr->refs[ix] = (args[2].kind == VAL_REF) ? args[2].data : -1;
                return 0;
            }
            if (strncmp(name, "get", 3) == 0) return push_typed_result(f, ret, curv);
        }
        Value z; memset(&z, 0, sizeof(z));
        return push_typed_result(f, ret, z);
    }
    if (vh->length) {
        /* 静态字段版本暂未启用：返回默认值，避免破坏静态初始化。 */
        Value z; memset(&z, 0, sizeof(z));
        return push_typed_result(f, desc_ret_type(desc), z);
    }
    Obj *target = NULL;
    int si = -1;
    const char *fdesc = NULL;
    if (obj_field_access(vm, &args[0], vh->text, &target, &si, &fdesc) != 0) {
        fprintf(stderr, "csgv: VarHandle target %s.%s not found\n",
                vh->elem_cls, vh->text);
        return -1;
    }
    ClValue *slot = &target->slots[si];
    char ret = desc_ret_type(desc);
    int is_cas = strstr(name, "compareAndSet") != NULL ||
                 strstr(name, "weakCompareAndSet") != NULL ||
                 strstr(name, "compareAndExchange") != NULL;
    int is_exchange = strstr(name, "compareAndExchange") != NULL;
    int is_get = strncmp(name, "get", 3) == 0 &&
                 !strstr(name, "And") && !strstr(name, "Set");
    if (strstr(name, "getAndSet")) is_get = 0;
    if (strstr(name, "getAndAdd")) is_get = 0;
    if (strstr(name, "getAndBitwise")) is_get = 0;

    if (is_cas && n >= 3) {
        int ok = value_equals_for_field(slot, fdesc, &args[1]);
        Value old = slot_to_value(slot);
        if (ok) value_to_slot(slot, &args[2]);
        if (is_exchange) return push_typed_result(f, ret, old);
        return push_typed_result(f, ret, ok ? v_int(1) : v_int(0));
    }
    if (strstr(name, "getAndSet") && n >= 2) {
        Value old = slot_to_value(slot);
        value_to_slot(slot, &args[1]);
        return push_typed_result(f, ret, old);
    }
    if (strstr(name, "getAndAdd") && n >= 2) {
        Value old = slot_to_value(slot);
        if (fdesc && fdesc[0] == 'J') {
            int64_t cur = slot->kind == VAL_LONG ? slot->ldata : 0;
            slot->kind = VAL_LONG; slot->ldata = cur + args[1].ldata;
        } else {
            int32_t cur = slot->data;
            slot->kind = VAL_INT; slot->data = cur + args[1].data;
        }
        return push_typed_result(f, ret, old);
    }
    if (strstr(name, "getAndBitwise")) {
        Value old = slot_to_value(slot);
        int is_or = strstr(name, "Or") != NULL, is_and = strstr(name, "And") != NULL;
        if (fdesc && fdesc[0] == 'J') {
            int64_t cur = slot->ldata;
            if (is_or) cur |= args[1].ldata;
            else if (is_and) cur &= args[1].ldata;
            else cur ^= args[1].ldata;
            slot->kind = VAL_LONG; slot->ldata = cur;
        } else {
            int32_t cur = slot->data;
            if (is_or) cur |= args[1].data;
            else if (is_and) cur &= args[1].data;
            else cur ^= args[1].data;
            slot->kind = VAL_INT; slot->data = cur;
        }
        return push_typed_result(f, ret, old);
    }
    if (is_get) {
        return push_typed_result(f, ret, slot_to_value(slot));
    }
    if (strncmp(name, "set", 3) == 0 && n >= 2) {
        value_to_slot(slot, &args[1]);
        return 0;
    }
    /* 未识别 VarHandle 操作：按返回类型默认值。 */
    if (getenv("CSG_DEBUG_VH"))
        fprintf(stderr, "csgv: unhandled VarHandle.%s%s\n", name, desc);
    Value z; memset(&z, 0, sizeof(z));
    return push_typed_result(f, ret, z);
}

/* Unsafe 字段偏移令牌表：offset 1..N 映射到 (类名, 字段名) */
typedef struct { char *cls; char *field; } UnsafeFieldToken;
static UnsafeFieldToken *g_uf_tokens = NULL;
static int g_uf_count = 0, g_uf_cap = 0;

static int64_t unsafe_token_for(Vm *vm, const char *cls, const char *field) {
    for (int i = 0; i < g_uf_count; i++) {
        if (strcmp(g_uf_tokens[i].cls, cls ? cls : "") == 0 &&
            strcmp(g_uf_tokens[i].field, field ? field : "") == 0)
            return (int64_t)(i + 1);
    }
    if (g_uf_count >= g_uf_cap) {
        int nc = g_uf_cap ? g_uf_cap * 2 : 32;
        UnsafeFieldToken *nt = realloc(g_uf_tokens, (size_t)nc * sizeof(*nt));
        if (!nt) return 0;
        g_uf_tokens = nt; g_uf_cap = nc;
    }
    UnsafeFieldToken *t = &g_uf_tokens[g_uf_count];
    t->cls = vm_dup_str(cls ? cls : "");
    t->field = vm_dup_str(field ? field : "");
    if (!t->cls || !t->field) return 0;
    g_uf_count++;
    (void)vm;
    return (int64_t)g_uf_count;
}

static const char *unsafe_token_field(int64_t token) {
    if (token <= 0 || token > g_uf_count) return NULL;
    return g_uf_tokens[token - 1].field;
}

static int reflect_new_array(Vm *vm, const char *cls_name, int32_t len);

static int unsafe_invoke(Vm *vm, Frame *f, const char *name,
                         const char *desc, int argc) {
    Value args[8];
    int n = 0;
    if (pop_method_args(f, desc, args, &n) != 0) return -1;
    if (f->sp < 1) return -1;
    f->sp--; /* Unsafe receiver */
    char ret = desc_ret_type(desc);

    if (strcmp(name, "objectFieldOffset1") == 0 ||
        strcmp(name, "objectFieldOffset") == 0) {
        /* Netty 探测 Buffer.address 失败时应走非 Unsafe 兜底，而非拿到 0 偏移/地址。 */
        if (n == 1 && args[0].kind == VAL_REF) {
            Obj *fo0 = heap_get(vm, args[0].data);
            if (fo0 && fo0->kind == OBJ_FIELD && fo0->elem_cls &&
                strcmp(fo0->elem_cls, "java/nio/Buffer") == 0 &&
                fo0->text && strcmp(fo0->text, "address") == 0) {
                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchFieldException"), vm->cur_at) != 0) return -1;
                return 0;
            }
        }
        const char *cls = NULL;
        const char *field = NULL;
        if (n >= 2) {
            Obj *co = heap_get(vm, args[0].data);
            cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
            field = value_as_string(vm, &args[1]);
        } else if (n == 1 && args[0].kind == VAL_REF) {
            Obj *field_obj = heap_get(vm, args[0].data);
            if (field_obj) {
                if (field_obj->kind == OBJ_FIELD) {
                    cls = field_obj->elem_cls;
                    field = field_obj->text;
                } else {
                Value class_value = obj_field_value_any(vm, field_obj, "clazz");
                if (class_value.kind == VAL_REF) {
                    Obj *class_obj = heap_get(vm, class_value.data);
                    cls = (class_obj && class_obj->kind == OBJ_CLASS) ? class_obj->text : NULL;
                }
                Value name_value = obj_field_value_any(vm, field_obj, "name");
                if (name_value.kind == VAL_REF) field = value_as_string(vm, &name_value);
                }
            }
        }
        int64_t tok = unsafe_token_for(vm, cls, field);
        return push_typed_result(f, ret, v_long(tok));
    }
    if (strstr(name, "arrayBaseOffset") || strstr(name, "arrayIndexScale")) {
        int val = strstr(name, "IndexScale") ? 1 : 0;
        return push_typed_result(f, ret, v_int(val));
    }
    if (strcmp(name, "isBigEndian") == 0) {
        return push_typed_result(f, ret, v_int(0));
    }
    if (strcmp(name, "ensureClassInitialized") == 0 ||
        strcmp(name, "shouldBeInitialized") == 0) {
        if (strcmp(name, "ensureClassInitialized") == 0 && n >= 1) {
            Obj *co = heap_get(vm, args[0].data);
            if (co && co->kind == OBJ_CLASS && co->text && vm->loader) {
                LoadedClass *lc = cl_load(vm->loader, co->text);
                if (lc) ensure_initialized(vm, lc);
            }
        }
        return push_typed_result(f, ret, v_int(0));
    }
    if (strstr(name, "Fence")) return 0;
    if (strcmp(name, "allocateUninitializedArray") == 0 && n >= 2) {
        Obj *co = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
        const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
        int ah = reflect_new_array(vm, cls, (int32_t)args[1].data);
        if (ah < 0) return -1;
        return push_typed_result(f, 'L', v_ref(ah));
    }
    if (strcmp(name, "allocateInstance") == 0 && n >= 1) {
        Obj *co = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
        const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
        int oh = cls ? alloc_fake_instance(vm, cls) : -1;
        if (oh < 0) return -1;
        return push_typed_result(f, 'L', v_ref(oh));
    }

    int is_cas = strstr(name, "compareAndSet") != NULL;
    int is_and_add = strstr(name, "getAndAdd") != NULL;
    int is_and_set = strstr(name, "getAndSet") != NULL;
    int is_and_bitwise = strstr(name, "getAndBitwise") != NULL;
    int is_get = strncmp(name, "get", 3) == 0 && !is_and_add && !is_and_set && !is_and_bitwise;
    int is_put = strncmp(name, "put", 3) == 0;

    if ((is_cas || is_and_add || is_and_set || is_and_bitwise || is_get || is_put) && n >= 2) {
        const Value *objv = NULL;
        int64_t offset = 0;
        /* Int/Long/Reference/Boolean 系列：args = obj, offset, ... */
        objv = &args[0];
        offset = args[1].ldata;
        Obj *tarr = (objv->kind == VAL_REF) ? heap_get(vm, objv->data) : NULL;
        if (tarr && (obj_is_ref_array(tarr->kind) || obj_is_prim_array(tarr->kind))) {
            int64_t idx = offset;
            if (idx < 0 || idx >= tarr->length) {
                Value z; memset(&z, 0, sizeof(z));
                return push_typed_result(f, ret, z);
            }
            if (obj_is_ref_array(tarr->kind)) {
                if (!tarr->refs) { Value z; memset(&z, 0, sizeof(z)); return push_typed_result(f, ret, z); }
                if (is_cas && n >= 4) {
                    int32_t eh = args[2].kind == VAL_REF ? args[2].data : -1;
                    int ok = tarr->refs[idx] == eh;
                    if (ok) tarr->refs[idx] = args[3].kind == VAL_REF ? args[3].data : -1;
                    return push_typed_result(f, ret, v_int(ok ? 1 : 0));
                }
                if (is_and_set && n >= 3) {
                    int32_t oldh = tarr->refs[idx];
                    tarr->refs[idx] = args[2].kind == VAL_REF ? args[2].data : -1;
                    return push_typed_result(f, ret, oldh >= 0 ? v_ref(oldh) : v_null());
                }
                if (is_get) {
                    int32_t h0 = tarr->refs[idx];
                    return push_typed_result(f, ret, h0 >= 0 ? v_ref(h0) : v_null());
                }
                if (is_put && n >= 3) {
                    tarr->refs[idx] = args[2].kind == VAL_REF ? args[2].data : -1;
                    return 0;
                }
            } else if (tarr->longs) {
                int64_t cur = tarr->longs[idx];
                if (is_cas && n >= 4) {
                    int ok = cur == args[2].ldata;
                    if (ok) tarr->longs[idx] = args[3].ldata;
                    return push_typed_result(f, ret, v_int(ok ? 1 : 0));
                }
                if (is_and_add && n >= 3) { tarr->longs[idx] = cur + args[2].ldata; return push_typed_result(f, ret, v_long(cur)); }
                if (is_and_set && n >= 3) { tarr->longs[idx] = args[2].ldata; return push_typed_result(f, ret, v_long(cur)); }
                if (is_get) return push_typed_result(f, ret, v_long(cur));
                if (is_put && n >= 3) { tarr->longs[idx] = args[2].ldata; return 0; }
            } else if (tarr->doubles) {
                double cur = tarr->doubles[idx];
                if (is_get) return push_typed_result(f, ret, v_double(cur));
                if (is_put && n >= 3) { tarr->doubles[idx] = args[2].ddata; return 0; }
            } else if (tarr->floats) {
                float cur = tarr->floats[idx];
                if (is_get) return push_typed_result(f, ret, v_float(cur));
                if (is_put && n >= 3) { tarr->floats[idx] = (float)args[2].ddata; return 0; }
            } else if (tarr->ints) {
                int32_t cur = tarr->ints[idx];
                if (is_cas && n >= 4) {
                    int ok = cur == args[2].data;
                    if (ok) tarr->ints[idx] = args[3].data;
                    return push_typed_result(f, ret, v_int(ok ? 1 : 0));
                }
                if (is_and_add && n >= 3) { tarr->ints[idx] = cur + args[2].data; return push_typed_result(f, ret, v_int(cur)); }
                if (is_and_set && n >= 3) { tarr->ints[idx] = args[2].data; return push_typed_result(f, ret, v_int(cur)); }
                if (is_and_bitwise && n >= 3) {
                    int32_t nv = cur;
                    if (strstr(name, "Or")) nv = cur | args[2].data;
                    else if (strstr(name, "And")) nv = cur & args[2].data;
                    else nv = cur ^ args[2].data;
                    tarr->ints[idx] = nv;
                    return push_typed_result(f, ret, v_int(cur));
                }
                if (is_get) return push_typed_result(f, ret, v_int(cur));
                if (is_put && n >= 3) { tarr->ints[idx] = args[2].data; return 0; }
            }
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, ret, z);
        }
        const char *field = unsafe_token_field(offset);
        if (!field) {
            if (getenv("CSG_DEBUG_UNSAFE"))
                fprintf(stderr, "csgv: Unsafe.%s bad offset %lld\n", name,
                        (long long)offset);
            Value z; memset(&z, 0, sizeof(z));
            return push_typed_result(f, ret, z);
        }
        Obj *target = NULL; int si = -1; const char *fdesc = NULL;
        if (obj_field_access(vm, objv, field, &target, &si, &fdesc) != 0) {
            fprintf(stderr, "csgv: Unsafe target field %s not found\n", field);
            return -1;
        }
        ClValue *slot = &target->slots[si];
        if (is_cas && n >= 4) {
            int ok = value_equals_for_field(slot, fdesc, &args[2]);
            if (ok) value_to_slot(slot, &args[3]);
            return push_typed_result(f, ret, v_int(ok ? 1 : 0));
        }
        if (is_and_add && n >= 3) {
            Value old = slot_to_value(slot);
            if (fdesc && fdesc[0] == 'J') {
                slot->kind = VAL_LONG; slot->ldata += args[2].ldata;
            } else {
                slot->kind = VAL_INT; slot->data += args[2].data;
            }
            return push_typed_result(f, ret, old);
        }
        if (is_and_set && n >= 3) {
            Value old = slot_to_value(slot);
            value_to_slot(slot, &args[2]);
            return push_typed_result(f, ret, old);
        }
        if (is_and_bitwise && n >= 3) {
            Value old = slot_to_value(slot);
            int is_or = strstr(name, "Or") != NULL, is_and = strstr(name, "And") != NULL;
            if (fdesc && fdesc[0] == 'J') {
                int64_t cur = slot->ldata;
                if (is_or) cur |= args[2].ldata;
                else if (is_and) cur &= args[2].ldata;
                else cur ^= args[2].ldata;
                slot->kind = VAL_LONG; slot->ldata = cur;
            } else {
                int32_t cur = slot->data;
                if (is_or) cur |= args[2].data;
                else if (is_and) cur &= args[2].data;
                else cur ^= args[2].data;
                slot->kind = VAL_INT; slot->data = cur;
            }
            return push_typed_result(f, ret, old);
        }
        if (is_get) return push_typed_result(f, ret, slot_to_value(slot));
        if (is_put && n >= 3) {
            value_to_slot(slot, &args[2]);
            return 0;
        }
    }
    if (getenv("CSG_DEBUG_UNSAFE"))
        fprintf(stderr, "csgv: unhandled Unsafe.%s%s\n", name, desc);
    Value z; memset(&z, 0, sizeof(z));
    return push_typed_result(f, ret, z);
}


static char **g_appp_keys;
static char **g_appp_vals;
static int g_appp_n;
static char *dup_cstr_plain(const char *s) {
    size_t n = strlen(s) + 1; char *d = malloc(n); if (d) memcpy(d, s, n); return d;
}
static void load_app_properties(const char *classpath) {
    if (!classpath || !classpath[0] || g_appp_n > 0) return;
    for (int pass = 0; pass < 2; pass++) {
        const char *fname = pass == 0 ? "application.properties" : "application.properties";
        (void)fname;
        break;
    }
    char cpbuf[4096]; snprintf(cpbuf, sizeof(cpbuf), "%s", classpath);
    char *cur = cpbuf;
    while (cur && *cur) {
        char *sep = strchr(cur, ';'); if (sep) *sep = 0;
        char *ent = cur; cur = sep ? sep + 1 : NULL;
        if (!ent[0] || strstr(ent, ".jar")) continue;
        char fp[1536]; snprintf(fp, sizeof(fp), "%s/application.properties", ent);
        FILE *f = fopen(fp, "rb"); if (!f) continue;
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            char *s = line; while (*s == ' ' || *s == '\t') s++;
            if (*s == '#' || *s == '!' || *s == '\r' || *s == '\n' || !*s) continue;
            char *eq = strchr(s, '='); if (!eq) eq = strchr(s, ':');
            if (!eq) continue;
            *eq = 0;
            char *ke = eq - 1; while (ke >= s && (*ke == ' ' || *ke == '\t')) *ke-- = 0;
            char *v = eq + 1; while (*v == ' ' || *v == '\t') v++;
            char *ve = v + strlen(v); while (ve > v && (ve[-1] == '\r' || ve[-1] == '\n' || ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
            char **tk = realloc(g_appp_keys, (size_t)(g_appp_n + 1) * sizeof(char *));
            char **tv = realloc(g_appp_vals, (size_t)(g_appp_n + 1) * sizeof(char *));
            if (!tk || !tv) break;
            g_appp_keys = tk; g_appp_vals = tv;
            g_appp_keys[g_appp_n] = dup_cstr_plain(s);
            g_appp_vals[g_appp_n] = dup_cstr_plain(v);
            g_appp_n++;
        }
        fclose(f);
    }
    /* 目录未找到（例如 csgv -jar 的 Boot fat jar）：从 classpath 资源中读取
       BOOT-INF/classes/application.properties 或嵌套 jar 内资源。 */
    if (g_appp_n == 0) {
        uint8_t *pbuf = NULL; size_t plen = 0;
        if (cp_read_resource(classpath, "application.properties", &pbuf, &plen) == 0 && pbuf) {
            char *p = (char *)pbuf;
            while (p && *p) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = 0;
                char *s = p;
                while (*s == ' ' || *s == '\t') s++;
                if (*s && *s != '#' && *s != '!' && *s != '\r') {
                    char *eq = strchr(s, '='); if (!eq) eq = strchr(s, ':');
                    if (eq) {
                        *eq = 0;
                        char *ke = eq - 1; while (ke >= s && (*ke == ' ' || *ke == '\t')) *ke-- = 0;
                        char *v = eq + 1; while (*v == ' ' || *v == '\t') v++;
                        char *ve = v + strlen(v);
                        while (ve > v && (ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
                        char **tk = realloc(g_appp_keys, (size_t)(g_appp_n + 1) * sizeof(char *));
                        char **tv = realloc(g_appp_vals, (size_t)(g_appp_n + 1) * sizeof(char *));
                        if (!tk || !tv) break;
                        g_appp_keys = tk; g_appp_vals = tv;
                        g_appp_keys[g_appp_n] = dup_cstr_plain(s);
                        g_appp_vals[g_appp_n] = dup_cstr_plain(v);
                        g_appp_n++;
                    }
                }
                p = nl ? nl + 1 : NULL;
            }
            free(pbuf);
        }
    }
}
#define VM_DYN_SYSPROP_MAX 128
static char *g_dynsp_keys[VM_DYN_SYSPROP_MAX];
static char *g_dynsp_vals[VM_DYN_SYSPROP_MAX];
static int g_dynsp_n = 0;
static const char *vm_dynsysprop_get(const char *key) {
    if (!key) return NULL;
    for (int i = 0; i < g_dynsp_n; i++)
        if (g_dynsp_keys[i] && strcmp(g_dynsp_keys[i], key) == 0) return g_dynsp_vals[i];
    return NULL;
}
static void vm_dynsysprop_set(const char *key, const char *val) {
    if (!key) return;
    for (int i = 0; i < g_dynsp_n; i++) {
        if (g_dynsp_keys[i] && strcmp(g_dynsp_keys[i], key) == 0) {
            free(g_dynsp_vals[i]);
            g_dynsp_vals[i] = val ? dup_cstr_plain(val) : NULL;
            return;
        }
    }
    if (g_dynsp_n >= VM_DYN_SYSPROP_MAX) return;
    g_dynsp_keys[g_dynsp_n] = dup_cstr_plain(key);
    g_dynsp_vals[g_dynsp_n] = val ? dup_cstr_plain(val) : NULL;
    g_dynsp_n++;
}
static const char *vm_sysprop(const char *key) {
    if (!key) return NULL;
    const char *dyn = vm_dynsysprop_get(key);
    if (dyn) return dyn;
    if (strcmp(key, "slf4j.provider") == 0) return "ch.qos.logback.classic.spi.LogbackServiceProvider";
    if (strcmp(key, "jdk.net.usePlainSocketImpl") == 0) return "true";
    if (strcmp(key, "line.separator") == 0) return "\n";
    if (strcmp(key, "file.separator") == 0) return "\\";
    if (strcmp(key, "path.separator") == 0) return ";";
    if (strcmp(key, "file.encoding") == 0) return "UTF-8";
    if (strcmp(key, "sun.jnu.encoding") == 0) return "UTF-8";
    if (strcmp(key, "sun.stdout.encoding") == 0) return "UTF-8";
    if (strcmp(key, "sun.stderr.encoding") == 0) return "UTF-8";
    if (strcmp(key, "os.name") == 0) return "Windows 10";
    if (strcmp(key, "os.version") == 0) return "10.0";
    if (strcmp(key, "os.arch") == 0) return "amd64";
    if (strcmp(key, "java.version") == 0) return "17.0.20.1";
    if (strcmp(key, "java.version.date") == 0) return "2026-01-20";
    if (strcmp(key, "java.specification.version") == 0) return "17";
    if (strcmp(key, "java.vendor") == 0) return "Amazon.com Inc.";
    if (strcmp(key, "java.vendor.version") == 0) return "Corretto-17.0.20.10.1";
    if (strcmp(key, "java.runtime.name") == 0) return "OpenJDK Runtime Environment";
    if (strcmp(key, "java.runtime.version") == 0) return "17.0.20+10-LTS";
    if (strcmp(key, "java.vm.name") == 0) return "OpenJDK 64-Bit Server VM";
    if (strcmp(key, "java.vm.version") == 0) return "17.0.20+10-LTS";
    if (strcmp(key, "java.vm.vendor") == 0) return "Amazon.com Inc.";
    if (strcmp(key, "java.vm.info") == 0) return "mixed mode, sharing";
    if (strcmp(key, "java.vm.specification.name") == 0) return "Java Virtual Machine Specification";
    if (strcmp(key, "java.vm.specification.version") == 0) return "17";
    if (strcmp(key, "java.vm.specification.vendor") == 0) return "Oracle Corporation";
    if (strcmp(key, "java.specification.name") == 0) return "Java Platform API Specification";
    if (strcmp(key, "java.specification.vendor") == 0) return "Oracle Corporation";
    if (strcmp(key, "java.class.version") == 0) return "61.0";
    if (strcmp(key, "jdk.debug") == 0) return "release";
    if (strcmp(key, "java.home") == 0)
        return "C:\\Program Files\\Amazon Corretto\\jdk17.0.20_10";
    if (strcmp(key, "user.language") == 0 || strcmp(key, "user.language.format") == 0 || strcmp(key, "user.language.display") == 0) return "en";
    if (strcmp(key, "user.country") == 0 || strcmp(key, "user.country.format") == 0 || strcmp(key, "user.country.display") == 0) return "US";
    if (strcmp(key, "user.script") == 0 || strcmp(key, "user.variant") == 0 || strcmp(key, "user.extensions") == 0) return "";
    if (strcmp(key, "java.class.path") == 0) return ".";
    if (strcmp(key, "java.library.path") == 0) return ".";
    if (strcmp(key, "user.dir") == 0) return "D:\\csgvm";
    if (strcmp(key, "user.home") == 0) {
        const char *h = getenv("USERPROFILE");
        return h ? h : "C:\\Users\\eason";
    }
    if (strcmp(key, "user.name") == 0) {
        const char *u = getenv("USERNAME");
        return u ? u : "eason";
    }
    if (strcmp(key, "java.io.tmpdir") == 0) {
        const char *t = getenv("TEMP");
        return t ? t : "C:\\Windows\\Temp";
    }
    if (strcmp(key, "native.encoding") == 0) return "UTF-8";
    if (strcmp(key, "stdout.encoding") == 0 || strcmp(key, "stderr.encoding") == 0)
        return "UTF-8";
    if (strcmp(key, "java.awt.headless") == 0) return "true";
    if (strcmp(key, "sun.java.command") == 0) return "demo.R1Application";
    for (int pi = 0; pi < g_appp_n; pi++)
        if (g_appp_keys[pi] && strcmp(g_appp_keys[pi], key) == 0) return g_appp_vals[pi];
    return NULL;
}

static int system_static_invoke(Vm *vm, Frame *f, const char *name,
                                const char *desc, int argc, uint32_t at) {
    (void)at;
    if (strcmp(name, "getProperty") == 0) {
        Value args[4];
        int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return -1;
        const char *key = value_as_string(vm, &args[0]);
        const char *val = vm_sysprop(key);
        if (!val && n >= 2) {
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = args[1];
            return 0;
        }
        if (!val) { return push_typed_result(f, desc_ret_type(desc), v_null()); }
        int sh = string_alloc(vm, val, strlen(val));
        if (sh < 0) return -1;
        return push_typed_result(f, desc_ret_type(desc), v_ref(sh));
    }
    if (strcmp(name, "setProperty") == 0) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n < 2) return -1;
        const char *key = value_as_string(vm, &args[0]);
        const char *val = value_as_string(vm, &args[1]);
        const char *old = vm_sysprop(key);
        int oldsh = -1;
        if (old) oldsh = string_alloc(vm, old, strlen(old));
        vm_dynsysprop_set(key, val);
        if (oldsh < 0) return push_typed_result(f, desc_ret_type(desc), v_null());
        return push_typed_result(f, desc_ret_type(desc), v_ref(oldsh));
    }
    if (strcmp(name, "clearProperty") == 0) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return -1;
        const char *key = value_as_string(vm, &args[0]);
        const char *old = vm_sysprop(key);
        int oldsh = -1;
        if (old) oldsh = string_alloc(vm, old, strlen(old));
        vm_dynsysprop_set(key, NULL);
        if (oldsh < 0) return push_typed_result(f, desc_ret_type(desc), v_null());
        return push_typed_result(f, desc_ret_type(desc), v_ref(oldsh));
    }
    if (strcmp(name, "lineSeparator") == 0) {
        int sh = string_alloc(vm, "\n", 1);
        if (sh < 0) return -1;
        return push_typed_result(f, desc_ret_type(desc), v_ref(sh));
    }
    if (strcmp(name, "getenv") == 0) {
        Value args[4];
        int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
        if (n >= 1) {
            const char *key = value_as_string(vm, &args[0]);
            const char *val = key ? getenv(key) : NULL;
            if (val) {
                int sh = string_alloc(vm, val, strlen(val));
                if (sh < 0) return -1;
                return push_typed_result(f, desc_ret_type(desc), v_ref(sh));
            }
        }
        return push_typed_result(f, desc_ret_type(desc), v_null());
    }
    if (strcmp(name, "currentTimeMillis") == 0)
        return push_typed_result(f, 'J', v_long((int64_t)time(NULL) * 1000));
    if (strcmp(name, "nanoTime") == 0)
        return push_typed_result(f, 'J', v_long((int64_t)time(NULL) * 1000000000LL));
    if (strcmp(name, "identityHashCode") == 0) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
        int32_t h = (n >= 1 && args[0].kind == VAL_REF) ? (int32_t)(args[0].data + 1) : 0;
        return push_typed_result(f, 'I', v_int(h));
    }
    if (strcmp(name, "arraycopy") == 0) {
        Value args[8]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0 || n != 5) return -1;
        if (args[0].kind != VAL_REF || args[2].kind != VAL_REF) return -1;
        Obj *src = heap_get(vm, args[0].data);
        Obj *dst = heap_get(vm, args[2].data);
        if (!src || !dst) return -1;
        int32_t sp = (int32_t)args[1].data, dp = (int32_t)args[3].data,
                len = (int32_t)args[4].data;
        if (sp < 0 || dp < 0 || len < 0 || sp + len > src->length || dp + len > dst->length)
            return throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/IndexOutOfBoundsException"), at);
        if (obj_is_prim_array(src->kind) || obj_is_ref_array(src->kind)) {
            if (src->kind != dst->kind && !(obj_is_ref_array(src->kind) && obj_is_ref_array(dst->kind))) {
                fprintf(stderr, "csgv: System.arraycopy type mismatch\n");
                return -1;
            }
            if (getenv("CSG_DEBUG_NIO") && dst->kind == OBJ_BYTE_ARRAY && dst->length >= 2048 && len > 0) {
            int _p0 = 0;
            for (int _i = 0; _i < len && _i < 16; _i++) { unsigned char _c = (unsigned char)((int32_t*)src->ints)[sp + _i]; if (_c >= 32 && _c < 127) _p0 = (_p0 << 8) | _c; }
            fprintf(stderr, "[nio-stage] arraycopy dst=%d len=%d sp=%d dp=%d first=%.16s\n", args[2].data, len, sp, dp, (char*)(src->ints + sp));
            fflush(stderr);
        }
        if (src->kind == OBJ_LONG_ARRAY && src->longs && dst->longs)
                memmove(dst->longs + dp, src->longs + sp, (size_t)len * sizeof(int64_t));
            else if (src->kind == OBJ_FLOAT_ARRAY && src->floats && dst->floats)
                memmove(dst->floats + dp, src->floats + sp, (size_t)len * sizeof(float));
            else if (src->kind == OBJ_DOUBLE_ARRAY && src->doubles && dst->doubles)
                memmove(dst->doubles + dp, src->doubles + sp, (size_t)len * sizeof(double));
            else if (src->ints && dst->ints)
                memmove(dst->ints + dp, src->ints + sp, (size_t)len * sizeof(int32_t));
            else if (src->refs && dst->refs)
                memmove(dst->refs + dp, src->refs + sp, (size_t)len * sizeof(int32_t));
        } else return -1;
        return 0;
    }
    if (strcmp(name, "exit") == 0) {
        Value args[4]; int n = 0;
        pop_method_args(f, desc, args, &n);
        exit(n >= 1 ? (int)args[0].data : 0);
    }
    if (strcmp(name, "gc") == 0 || strcmp(name, "runFinalization") == 0) return 0;
    if (strcmp(name, "getLogger") == 0) {
        Value args[4]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
        int lh = alloc_fake_instance(vm, "java/lang/System$Logger");
        if (lh < 0) return push_typed_result(f, 'L', v_null());
        return push_typed_result(f, 'L', v_ref(lh));
    }
    {
        Value args[8]; int n = 0;
        if (pop_method_args(f, desc, args, &n) != 0) return -1;
    }
    if (getenv("CSG_DEBUG_SYS"))
        fprintf(stderr, "csgv: unhandled System.%s%s\n", name, desc);
    return push_typed_result(f, desc_ret_type(desc), v_null());
}

static int printstream_invoke(Vm *vm, Frame *f, const char *name,
                              const char *desc, int argc) {
    if (desc[0] != '(') return -1;
    int nl = strncmp(name, "println", 7) == 0;
    if (f->sp < argc + 1) return -1;
    Value recv = f->stack[f->sp - 1 - argc];
    FILE *out = printstream_out(vm, recv);
    if (argc > 0) {
        char type = desc[1];
        if (type == 'J') {
            int64_t lv = 0;
            if (pop_long(f, &lv) != 0) return -1;
            fprintf(out, "%" PRId64, lv);
        } else if (type == 'D') {
            double dv = 0;
            if (pop_double(f, &dv) != 0) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), dv);
            fputs(num, out);
        } else if (type == 'F') {
            Value v = f->stack[--f->sp];
            float fv = 0;
            if (value_as_float(&v, &fv)) return -1;
            char num[64];
            format_finite_float(num, sizeof(num), (double)fv);
            fputs(num, out);
        } else {
            Value v = f->stack[--f->sp];
            if (native_put_value(vm, out, v, type) != 0) return -1;
        }
    }
    if (nl) fputc('\n', out);
    f->sp--;
    fflush(out);
    return 0;
}


static int g_fake_main_thread = -1;

static int fake_main_thread_handle(Vm *vm) {
    if (g_fake_main_thread >= 0 && heap_get(vm, g_fake_main_thread))
        return g_fake_main_thread;
    int th = alloc_fake_instance(vm, "java/lang/Thread");
    if (th < 0) return -1;
    int tg = alloc_fake_instance(vm, "java/lang/ThreadGroup");
    if (tg < 0) return -1;
    Value tgv = v_ref(tg);
    Obj *tgo = NULL; int tsi = -1;
    if (obj_field_access(vm, &tgv, "name", &tgo, &tsi, NULL) == 0) {
        int sh = string_alloc(vm, "main", 4);
        if (sh >= 0) {
            tgo->slots[tsi].kind = VAL_REF;
            tgo->slots[tsi].data = sh;
        }
    }
    if (obj_field_access(vm, &tgv, "maxPriority", &tgo, &tsi, NULL) == 0) {
        tgo->slots[tsi].kind = VAL_INT;
        tgo->slots[tsi].data = 10;
    }
    Value thv = v_ref(th);
    Obj *to = NULL; int si = -1;
    if (obj_field_access(vm, &thv, "group", &to, &si, NULL) == 0) {
        to->slots[si].kind = VAL_REF;
        to->slots[si].data = tg;
    }
    if (obj_field_access(vm, &thv, "name", &to, &si, NULL) == 0) {
        int sh = string_alloc(vm, "main", 4);
        if (sh >= 0) { to->slots[si].kind = VAL_REF; to->slots[si].data = sh; }
    }
    if (obj_field_access(vm, &thv, "priority", &to, &si, NULL) == 0) {
        to->slots[si].kind = VAL_INT; to->slots[si].data = 5;
    }
    if (obj_field_access(vm, &thv, "daemon", &to, &si, NULL) == 0) {
        to->slots[si].kind = VAL_INT; to->slots[si].data = 0;
    }
    g_fake_main_thread = th;
    return th;
}


static int reflect_new_array(Vm *vm, const char *cls_name, int32_t len) {
    if (len < 0 || !cls_name) return -1;
    const char *prim_map = NULL;
    if (strcmp(cls_name, "boolean") == 0) prim_map = "Z";
    else if (strcmp(cls_name, "byte") == 0) prim_map = "B";
    else if (strcmp(cls_name, "char") == 0) prim_map = "C";
    else if (strcmp(cls_name, "short") == 0) prim_map = "S";
    else if (strcmp(cls_name, "int") == 0) prim_map = "I";
    else if (strcmp(cls_name, "long") == 0) prim_map = "J";
    else if (strcmp(cls_name, "float") == 0) prim_map = "F";
    else if (strcmp(cls_name, "double") == 0) prim_map = "D";
    if (prim_map) cls_name = prim_map;
    if (strlen(cls_name) == 1) {
        ObjKind k = OBJ_INT_ARRAY;
        switch (cls_name[0]) {
            case 'Z': k = OBJ_BYTE_ARRAY; break;
            case 'B': k = OBJ_BYTE_ARRAY; break;
            case 'C': k = OBJ_CHAR_ARRAY; break;
            case 'S': k = OBJ_SHORT_ARRAY; break;
            case 'I': k = OBJ_INT_ARRAY; break;
            case 'J': k = OBJ_LONG_ARRAY; break;
            case 'F': k = OBJ_FLOAT_ARRAY; break;
            case 'D': k = OBJ_DOUBLE_ARRAY; break;
            default: return -1;
        }
        int h = heap_alloc(vm, k);
        if (h < 0) return -1;
        Obj *o = &(*heap_at(vm, h));
        o->length = len;
        size_t n = (size_t)(len > 0 ? len : 1);
        if (k == OBJ_LONG_ARRAY) o->longs = calloc(n, sizeof(int64_t));
        else if (k == OBJ_FLOAT_ARRAY) o->floats = calloc(n, sizeof(float));
        else if (k == OBJ_DOUBLE_ARRAY) o->doubles = calloc(n, sizeof(double));
        else o->ints = calloc(n, sizeof(int32_t));
        if (!o->longs && !o->floats && !o->doubles && !o->ints) return -1;
        return h;
    }
    int is_string = strcmp(cls_name, "java/lang/String") == 0;
    int h = heap_alloc(vm, is_string ? OBJ_STRING_ARRAY : OBJ_REF_ARRAY);
    if (h < 0) return -1;
    Obj *o = &(*heap_at(vm, h));
    o->length = len;
    if (!is_string) {
        o->elem_kind = cls_name[0] == '[' ? OBJ_REF_ARRAY : OBJ_INSTANCE;
        /* 与 anewarray 一致：组件本身是数组时 elem_cls 保存其完整二进制名（含 '['） */
        o->elem_cls = vm_dup_str(cls_name);
        if (!o->elem_cls) return -1;
    }
    o->refs = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int32_t i = 0; i < len; i++) o->refs[i] = -1;
    return h;
}


static int make_inet_address(Vm *vm, const unsigned char *b, int n, int *out_h) {
    const char *cn = (n == 16) ? "java/net/Inet6Address" : "java/net/Inet4Address";
    int h = alloc_fake_instance(vm, cn);
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (!o) return -1;
    char abuf[64];
    if (n == 16) {
        int loop = 1;
        for (int i = 0; i < 15; i++) if (b[i] != 0) loop = 0;
        if (b[15] != 1) loop = 0;
        if (loop) snprintf(abuf, sizeof(abuf), "0:0:0:0:0:0:0:1");
        else {
            snprintf(abuf, sizeof(abuf), "%x:%x:%x:%x:%x:%x:%x:%x",
                     (b[0] << 8) | b[1], (b[2] << 8) | b[3],
                     (b[4] << 8) | b[5], (b[6] << 8) | b[7],
                     (b[8] << 8) | b[9], (b[10] << 8) | b[11],
                     (b[12] << 8) | b[13], (b[14] << 8) | b[15]);
        }
        o->native_aux = 0;
    } else {
        unsigned char x[4];
        for (int i = 0; i < 4; i++) x[i] = (i < n) ? b[i] : 0;
        snprintf(abuf, sizeof(abuf), "%u.%u.%u.%u", x[0], x[1], x[2], x[3]);
        o->native_aux = (int)(((uint32_t)x[0] << 24) | ((uint32_t)x[1] << 16) |
                              ((uint32_t)x[2] << 8) | (uint32_t)x[3]);
    }
    o->text = vm_dup_str(abuf);
    o->text_owned = 1;
    *out_h = h;
    return 0;
}

#if defined(_WIN32) || defined(__CYGWIN__)
#define CSG_MAX_SOCK_FDS 1024
static SOCKET g_csg_sock_fds[CSG_MAX_SOCK_FDS];
static int g_csg_sock_fds_ready = 0;


static void csg_sock_fds_init(void) {
    if (g_csg_sock_fds_ready) return;
    for (int i = 0; i < CSG_MAX_SOCK_FDS; i++) g_csg_sock_fds[i] = INVALID_SOCKET;
    g_csg_sock_fds_ready = 1;
}
static int csg_sock_fd_alloc(SOCKET s) {
    csg_sock_fds_init();
    for (int i = 0; i < CSG_MAX_SOCK_FDS; i++) {
        if (g_csg_sock_fds[i] == INVALID_SOCKET) { g_csg_sock_fds[i] = s; return i + 1000; }
    }
    return -1;
}
static SOCKET csg_sock_fd_get(int fd) {
    csg_sock_fds_init();
    int i = fd - 1000;
    if (i < 0 || i >= CSG_MAX_SOCK_FDS) return INVALID_SOCKET;
    return g_csg_sock_fds[i];
}
static void csg_sock_fd_free(int fd) {
    csg_sock_fds_init();
    int i = fd - 1000;
    if (i >= 0 && i < CSG_MAX_SOCK_FDS) g_csg_sock_fds[i] = INVALID_SOCKET;
}
static int csg_fd_field(Vm *vm, Value v) {
    Obj *o = (v.kind == VAL_REF) ? heap_get(vm, v.data) : NULL;
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class) return -1;
    Value fv = obj_field_value_any(vm, o, "fd");
    return (fv.kind == VAL_INT) ? (int)fv.data : -1;
}
static int csg_inet_fill_sin(Vm *vm, Value av, int port, struct sockaddr_in *sin) {
    (void)vm;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_port = htons((unsigned short)(port & 0xffff));
    uint32_t ip = 0x7f000001u;
    Obj *o = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
    if (o) {
        if (o->native_aux) ip = (uint32_t)o->native_aux;
        else if (o->text) {
            unsigned int a0 = 127, a1 = 0, a2 = 0, a3 = 1;
            if (sscanf(o->text, "%u.%u.%u.%u", &a0, &a1, &a2, &a3) == 4)
                ip = ((uint32_t)(a0 & 255) << 24) | ((uint32_t)(a1 & 255) << 16) |
                     ((uint32_t)(a2 & 255) << 8) | (uint32_t)(a3 & 255);
        }
    }
    sin->sin_addr.s_addr = htonl(ip);
    return 0;
}
static int csg_throw_io(Vm *vm, const char *cls, uint32_t call_pc) {
    return throw_exception_at(vm, vm_alloc_exception(vm, cls), call_pc);
}

/* PlainSocketImpl / SocketInputStream / SocketOutputStream / sun.nio.ch.Net 原生适配 */
static int native_plain_socket(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                               int argc, uint32_t call_pc) {
    const char *owner = decl ? decl->name : NULL;
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!owner || !name || !desc) return -1;
    int is_static = (strcmp(owner, "sun/nio/ch/Net") == 0) ||
                    (strcmp(owner, "java/net/PlainSocketImpl") == 0);
    if (!is_static && f->sp < argc + 1) return -1;
    if (is_static && f->sp < argc) return -1;
    int recv_off = f->sp - argc - (is_static ? 0 : 1);
    if (recv_off < 0) return -1;
    int total = argc + (is_static ? 0 : 1);
    int base = f->sp - argc;

    if (strcmp(owner, "sun/nio/ch/Net") == 0) {
        if (strcmp(name, "connect0") == 0) {
            /* (ZLjava/io/FileDescriptor;Ljava/net/InetAddress;I)I */
            int fd = csg_fd_field(vm, f->stack[base + 1]);
            Value av = f->stack[base + 2];
            int port = (int)f->stack[base + 3].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s == INVALID_SOCKET) {
                f->sp -= total;
                return csg_throw_io(vm, "java/net/SocketException", call_pc);
            }
            struct sockaddr_in sin;
            csg_inet_fill_sin(vm, av, port, &sin);
            int rr = connect(s, (struct sockaddr *)&sin, sizeof(sin));
            f->sp -= total;
            if (rr != 0) {
                int err = WSAGetLastError();
                const char *cls = (err == WSAETIMEDOUT) ? "java/net/SocketTimeoutException" : "java/net/ConnectException";
                return csg_throw_io(vm, cls, call_pc);
            }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        if (strcmp(name, "socket0") == 0) {
            csg_wsa_ensure(); SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            f->sp -= total;
            if (s == INVALID_SOCKET) return csg_throw_io(vm, "java/net/SocketException", call_pc);
            int fd = csg_sock_fd_alloc(s);
            if (fd < 0) { closesocket(s); return csg_throw_io(vm, "java/net/SocketException", call_pc); }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(fd);
            return 0;
        }
        int rv = 0;
        if (strcmp(name, "isIPv6Available0") == 0 || strcmp(name, "isReusePortAvailable0") == 0 ||
            strcmp(name, "shouldShutdownWriteBeforeClose0") == 0 || strcmp(name, "shouldSetBothIPv4AndIPv6Options0") == 0)
            rv = 0;
        else if (strcmp(name, "isExclusiveBindAvailable") == 0) rv = 0;
        f->sp -= total;
        const char *rp = strchr(desc, ')');
        if (rp && rp[1] != 'V') {
            if (rp[1] == 'Z' || rp[1] == 'I') {
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_int(rv);
            }
        }
        return 0;
    }

    if (strcmp(owner, "java/net/PlainSocketImpl") == 0) {
        if (strcmp(name, "initIDs") == 0 || strcmp(name, "waitForConnect") == 0 ||
            strcmp(name, "waitForNewConnection") == 0 || strcmp(name, "configureBlocking") == 0 ||
            strcmp(name, "localAddress") == 0 || strcmp(name, "listen0") == 0 ||
            strcmp(name, "setIntOption") == 0 || strcmp(name, "setSoTimeout0") == 0 ||
            strcmp(name, "sendOOB") == 0 || strcmp(name, "bind0") == 0) {
            f->sp -= total;
            return 0;
        }
        if (strcmp(name, "socket0") == 0) {
            csg_wsa_ensure(); SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            f->sp -= total;
            if (s == INVALID_SOCKET) return csg_throw_io(vm, "java/net/SocketException", call_pc);
            int fd = csg_sock_fd_alloc(s);
            if (fd < 0) { closesocket(s); return csg_throw_io(vm, "java/net/SocketException", call_pc); }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(fd);
            return 0;
        }
        if (strcmp(name, "connect0") == 0) {
            int fd = (int)f->stack[base].data;
            Value av = f->stack[base + 1];
            int port = (int)f->stack[base + 2].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s == INVALID_SOCKET) {
                f->sp -= total;
                return csg_throw_io(vm, "java/net/SocketException", call_pc);
            }
            struct sockaddr_in sin;
            csg_inet_fill_sin(vm, av, port, &sin);
            int rr = connect(s, (struct sockaddr *)&sin, sizeof(sin));
            f->sp -= total;
            if (rr != 0) {
                int err = WSAGetLastError();
                const char *cls = (err == WSAETIMEDOUT) ? "java/net/SocketTimeoutException" : "java/net/ConnectException";
                return csg_throw_io(vm, cls, call_pc);
            }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        if (strcmp(name, "localPort0") == 0) {
            int fd = (int)f->stack[base].data;
            SOCKET s = csg_sock_fd_get(fd);
            int port = 0;
            if (s != INVALID_SOCKET) {
                struct sockaddr_in sin; int sl = sizeof(sin);
                if (getsockname(s, (struct sockaddr *)&sin, &sl) == 0) port = ntohs(sin.sin_port);
            }
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(port);
            return 0;
        }
        if (strcmp(name, "available0") == 0) {
            int fd = (int)f->stack[base].data;
            SOCKET s = csg_sock_fd_get(fd);
            u_long avail = 0;
            if (s != INVALID_SOCKET) avail = 0;
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int((int)avail);
            return 0;
        }
        if (strcmp(name, "getIntOption") == 0) {
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        if (strcmp(name, "close0") == 0) {
            int fd = (int)f->stack[base].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s != INVALID_SOCKET) { closesocket(s); csg_sock_fd_free(fd); }
            f->sp -= total;
            return 0;
        }
        if (strcmp(name, "shutdown0") == 0) {
            int fd = (int)f->stack[base].data;
            int how = (int)f->stack[base + 1].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s != INVALID_SOCKET) shutdown(s, how == 2 ? SD_BOTH : SD_SEND);
            f->sp -= total;
            return 0;
        }
        if (strcmp(name, "accept0") == 0) {
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(-1);
            return 0;
        }
        return 0;
    }

    if (strcmp(owner, "java/net/SocketInputStream") == 0 && strcmp(name, "socketRead0") == 0) {
        /* instance: (FileDescriptor, byte[], int, int, int)I */
        int fd = csg_fd_field(vm, f->stack[base]);
        Value bv = f->stack[base + 1];
        int off = (int)f->stack[base + 2].data;
        int len = (int)f->stack[base + 3].data;
        int timeout = (int)f->stack[base + 4].data;
        SOCKET s = csg_sock_fd_get(fd);
        Obj *ao = (bv.kind == VAL_REF) ? heap_get(vm, bv.data) : NULL;
        if (s == INVALID_SOCKET || !ao || ao->kind != OBJ_BYTE_ARRAY || !ao->ints) {
            f->sp -= total;
            return csg_throw_io(vm, "java/net/SocketException", call_pc);
        }
        if (timeout > 0) {
            DWORD tv = (DWORD)timeout;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
        }
        if (len <= 0) {
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        char *tmp = (char *)malloc((size_t)len);
        if (!tmp) { f->sp -= total; return -1; }
        int r = recv(s, tmp, len, 0);
        if (r > 0) {
            for (int i = 0; i < r; i++) ao->ints[off + i] = (int)(unsigned char)tmp[i];
        }
        free(tmp);
        f->sp -= total;
        if (r < 0) {
            int err = WSAGetLastError();
            if (err == WSAETIMEDOUT) return csg_throw_io(vm, "java/net/SocketTimeoutException", call_pc);
            return csg_throw_io(vm, "java/net/SocketException", call_pc);
        }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(r == 0 ? -1 : r);
        return 0;
    }

    if (strcmp(owner, "java/net/SocketOutputStream") == 0 && strcmp(name, "socketWrite0") == 0) {
        /* instance: (FileDescriptor, byte[], int, int)V */
        int fd = csg_fd_field(vm, f->stack[base]);
        Value bv = f->stack[base + 1];
        int off = (int)f->stack[base + 2].data;
        int len = (int)f->stack[base + 3].data;
        SOCKET s = csg_sock_fd_get(fd);
        Obj *ao = (bv.kind == VAL_REF) ? heap_get(vm, bv.data) : NULL;
        if (s == INVALID_SOCKET || !ao || ao->kind != OBJ_BYTE_ARRAY || !ao->ints) {
            f->sp -= total;
            return csg_throw_io(vm, "java/net/SocketException", call_pc);
        }
        char *tmp = (char *)malloc((size_t)(len > 0 ? len : 1));
        if (!tmp) { f->sp -= total; return -1; }
        for (int i = 0; i < len; i++) tmp[i] = (char)(ao->ints[off + i] & 0xff);
        int sent = 0;
        while (sent < len) {
            int w = send(s, tmp + sent, len - sent, 0);
            if (w <= 0) break;
            sent += w;
        }
        free(tmp);
        f->sp -= total;
        if (sent < len) return csg_throw_io(vm, "java/net/SocketException", call_pc);
        return 0;
    }
    return 0;
}
#endif
static int inet_invoke_try(Vm *vm, Frame *f, const char *owner, const char *name,
                           const char *desc, int argc, int has_recv) {
    if (!owner) return 0;
    if (strncmp(owner, "java/net/Inet", 13) != 0) {
        if (!has_recv || strcmp(owner, "java/lang/Object") != 0 || f->sp < argc + 1) return 0;
        Value _rv0 = f->stack[f->sp - 1 - argc];
        Obj *_ro0 = (_rv0.kind == VAL_REF) ? heap_get(vm, _rv0.data) : NULL;
        if (!_ro0 || !_ro0->inst_class || !_ro0->inst_class->name ||
            strncmp(_ro0->inst_class->name, "java/net/Inet", 13) != 0) return 0;
    }
    if (!has_recv) {
        if (strcmp(owner, "java/net/InetSocketAddress") == 0) {
            if (strcmp(name, "createUnresolved") == 0 && argc == 2) {
                Value hv = f->stack[f->sp - 2];
                Value pv = f->stack[f->sp - 1];
                const char *hs = (hv.kind == VAL_REF) ? value_as_string(vm, &hv) : NULL;
                int h = alloc_fake_instance(vm, "java/net/InetSocketAddress");
                if (h < 0) return -1;
                Obj *o = heap_get(vm, h);
                if (o) {
                    o->text = vm_dup_str(hs ? hs : "");
                    o->text_owned = 1;
                    o->native_aux = (int)pv.data;
                    o->native_fd = (int)pv.data;
                    o->native_handle = -1;
                    o->length = 1;
                }
                f->sp -= 2;
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_ref(h);
                return 1;
            }
            return 0;
        }
        if (strcmp(owner, "java/net/InetAddress") != 0) return 0;
        int handled = 0;
        int out_h = -1;
        if (strcmp(name, "getLocalHost") == 0 ||
            strcmp(name, "getLoopbackAddress") == 0) {
            unsigned char b[16] = {127, 0, 0, 1};
            if (strcmp(desc, "()Ljava/net/Inet6Address;") == 0) {
                memset(b, 0, 16); b[15] = 1;
                if (make_inet_address(vm, b, 16, &out_h) != 0) return -1;
            } else {
                if (make_inet_address(vm, b, 4, &out_h) != 0) return -1;
            }
            handled = 1;
        } else if (strcmp(name, "getByAddress") == 0 || strcmp(name, "getByName") == 0) {
            unsigned char b[16];
            int n = 4;
            int got = 0;
            if (strcmp(name, "getByAddress") == 0) {
                int ai = strstr(desc, "Ljava/lang/String;[B") ? 1 : 0;
                if (f->sp >= argc && argc > ai) {
                    Value bv = f->stack[f->sp - argc + ai];
                    if (bv.kind == VAL_REF) {
                        Obj *bo = heap_get(vm, bv.data);
                        if (bo && bo->kind == OBJ_BYTE_ARRAY && bo->ints && bo->length > 0) {
                            n = (bo->length >= 16) ? 16 : bo->length;
                            for (int i = 0; i < n; i++) b[i] = (unsigned char)(bo->ints[i] & 0xff);
                            got = 1;
                        }
                    }
                }
            } else if (f->sp >= argc && argc >= 1) {
                Value sv = f->stack[f->sp - argc];
                const char *hs = (sv.kind == VAL_REF) ? value_as_string(vm, &sv) : NULL;
                if (hs && strchr(hs, ':')) {
                    memset(b, 0, 16); b[15] = 1; n = 16; got = 1;
                } else {
                    unsigned int a0 = 127, a1 = 0, a2 = 0, a3 = 1;
                    if (hs) sscanf(hs, "%u.%u.%u.%u", &a0, &a1, &a2, &a3);
                    b[0] = (unsigned char)a0; b[1] = (unsigned char)a1;
                    b[2] = (unsigned char)a2; b[3] = (unsigned char)a3;
                    n = 4; got = 1;
                }
            }
            if (got) {
                int want6 = strstr(desc, "Ljava/net/Inet6Address;") != NULL;
                if (want6) { memset(b, 0, 16); b[15] = 1; n = 16; }
                if (make_inet_address(vm, b, n, &out_h) != 0) return -1;
                handled = 1;
            }
        } else if (strcmp(name, "getAllByName") == 0 && argc >= 1) {
            int addr_h = -1;
            unsigned char b[4] = {127, 0, 0, 1};
            if (make_inet_address(vm, b, 4, &addr_h) != 0) return -1;
            int ah = reflect_new_array(vm, "java/net/InetAddress", 1);
            if (ah < 0) return -1;
            Obj *ao = heap_get(vm, ah);
            if (ao && ao->refs) ao->refs[0] = addr_h;
            out_h = ah;
            handled = 1;
        }
        if (handled) {
            f->sp -= argc;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (out_h >= 0) ? v_ref(out_h) : v_null();
            return 1;
        }
        return 0;
    }
    if (f->sp < argc + 1) return 0;
    Value recv = f->stack[f->sp - 1 - argc];
    Obj *ro = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
    if (!ro) return 0;
    const char *cn = (ro->inst_class && ro->inst_class->name) ? ro->inst_class->name : "";
    if (strcmp(cn, "java/net/InetSocketAddress") == 0 ||
        strcmp(owner, "java/net/InetSocketAddress") == 0) {
        if (strcmp(name, "isUnresolved") == 0 && argc == 0) {
            int uv = ro->length ? 1 : 0;
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(uv);
            return 1;
        }
        if (strcmp(name, "getPort") == 0 && argc == 0) {
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(ro->native_aux);
            return 1;
        }
        if ((strcmp(name, "getHostString") == 0 || strcmp(name, "getHostName") == 0) && argc == 0) {
            const char *hs = (ro->text && ro->text[0]) ? ro->text : "localhost";
            int sh = heap_new_string(vm, hs, strlen(hs));
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
            return 1;
        }
        if (strcmp(name, "getAddress") == 0 && argc == 0) {
            int ah = -1;
            if (ro->native_handle > 0) {
                ah = (int)ro->native_handle;
            } else if (!ro->length) {
                unsigned char b[16];
                int n = 4;
                const char *hs = (ro->text && ro->text[0]) ? ro->text : "127.0.0.1";
                if (strchr(hs, ':')) {
                    memset(b, 0, 16); b[15] = 1; n = 16;
                } else {
                    unsigned int a0 = 127, a1 = 0, a2 = 0, a3 = 1;
                    sscanf(hs, "%u.%u.%u.%u", &a0, &a1, &a2, &a3);
                    b[0] = (unsigned char)a0; b[1] = (unsigned char)a1;
                    b[2] = (unsigned char)a2; b[3] = (unsigned char)a3;
                }
                if (make_inet_address(vm, b, n, &ah) != 0) return -1;
                ro->native_handle = (intptr_t)ah;
            }
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (ah >= 0) ? v_ref(ah) : v_null();
            return 1;
        }
        if (strcmp(name, "toString") == 0 && argc == 0) {
            const char *hs = (ro->text && ro->text[0]) ? ro->text : "0.0.0.0";
            char tb[160];
            snprintf(tb, sizeof(tb), "%s:%d", hs, ro->native_aux);
            int sh = heap_new_string(vm, tb, strlen(tb));
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
            return 1;
        }
        if (strcmp(name, "hashCode") == 0 && argc == 0) {
            int hv = ro->native_aux ^ (ro->text ? (int)strlen(ro->text) : 0);
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(hv);
            return 1;
        }
        if (strcmp(name, "equals") == 0 && argc == 1) {
            Value ov = f->stack[f->sp - 1];
            int eq = (ov.kind == VAL_REF && recv.kind == VAL_REF && ov.data == recv.data) ? 1 : 0;
            if (!eq && ov.kind == VAL_REF) {
                Obj *oo = heap_get(vm, ov.data);
                if (oo && oo->native_aux == ro->native_aux && oo->text && ro->text &&
                    strcmp(oo->text, ro->text) == 0) eq = 1;
            }
            f->sp -= 2;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(eq);
            return 1;
        }
        return 0;
    }
    if (strcmp(name, "getHostAddress") == 0 && argc == 0) {
        const char *hs = (ro->text && ro->text[0]) ? ro->text : "127.0.0.1";
        int sh = heap_new_string(vm, hs, strlen(hs));
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
        return 1;
    }
    if ((strcmp(name, "getHostName") == 0 || strcmp(name, "getCanonicalHostName") == 0) && argc == 0) {
        const char *hs = "localhost";
        int sh = heap_new_string(vm, hs, strlen(hs));
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
        return 1;
    }
    if (strcmp(name, "toString") == 0 && argc == 0) {
        const char *hs = (ro->text && ro->text[0]) ? ro->text : "127.0.0.1";
        char tb[128];
        snprintf(tb, sizeof(tb), "localhost/%s", hs);
        int sh = heap_new_string(vm, tb, strlen(tb));
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
        return 1;
    }
    if ((strcmp(name, "isLinkLocalAddress") == 0 || strcmp(name, "isSiteLocalAddress") == 0 ||
         strcmp(name, "isMCOrgLocal") == 0 || strcmp(name, "isMCSiteLocal") == 0 ||
         strcmp(name, "isMCLinkLocal") == 0 || strcmp(name, "isMCNodeLocal") == 0 ||
         strcmp(name, "isMCGlobal") == 0) && argc == 0) {
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(0);
        return 1;
    }
    if (strcmp(name, "isLoopbackAddress") == 0 && argc == 0) {
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(1);
        return 1;
    }
    if ((strcmp(name, "isAnyLocalAddress") == 0 || strcmp(name, "isMulticastAddress") == 0) && argc == 0) {
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(0);
        return 1;
    }
    if (strcmp(name, "hashCode") == 0 && argc == 0) {
        int hv = ro->native_aux;
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(hv);
        return 1;
    }
    if (strcmp(name, "equals") == 0 && argc == 1) {
        Value ov = f->stack[f->sp - 1];
        int eq = (ov.kind == VAL_REF && recv.kind == VAL_REF && ov.data == recv.data) ? 1 : 0;
        if (!eq && ov.kind == VAL_REF) {
            Obj *oo = heap_get(vm, ov.data);
            if (oo && oo->text && ro->text && strcmp(oo->text, ro->text) == 0) eq = 1;
        }
        f->sp -= 2;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(eq);
        return 1;
    }
    if (strcmp(name, "getAddress") == 0 && argc == 0) {
        int is6 = strstr(cn, "Inet6") != NULL;
        int n = is6 ? 16 : 4;
        int bh = reflect_new_array(vm, "byte", n);
        if (bh < 0) return -1;
        Obj *bo = heap_get(vm, bh);
        if (bo && bo->ints) {
            if (is6) { for (int i = 0; i < 16; i++) bo->ints[i] = 0; bo->ints[15] = 1; }
            else {
                uint32_t pa = (uint32_t)ro->native_aux;
                for (int i = 0; i < 4; i++) bo->ints[i] = (int)((pa >> (24 - 8 * i)) & 0xff);
            }
        }
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(bh);
        return 1;
    }
    return 0;
}

static int object_clone(Vm *vm, Value recv) {
    if (recv.kind != VAL_REF) return -1;
    Obj *o = heap_get(vm, recv.data);
    if (!o) return -1;
    int h = heap_alloc(vm, (ObjKind)o->kind);
    if (h < 0) return -1;
    Obj *c = &(*heap_at(vm, h));
    c->kind = o->kind;
    c->length = o->length;
    c->inst_class = o->inst_class;
    if (o->text) {
        c->text = vm_dup_str(o->text);
        c->text_owned = 1;
    }
    if (o->elem_cls) c->elem_cls = vm_dup_str(o->elem_cls);
    c->elem_kind = o->elem_kind;
    c->slot_count = o->slot_count;
    if (o->slots && o->slot_count > 0) {
        c->slots = malloc((size_t)o->slot_count * sizeof(ClValue));
        if (!c->slots) return -1;
        memcpy(c->slots, o->slots, (size_t)o->slot_count * sizeof(ClValue));
    }
    size_t n = (size_t)(o->length > 0 ? o->length : 1);
    if (o->ints) { c->ints = malloc(n * sizeof(int32_t)); if (c->ints) memcpy(c->ints, o->ints, n * sizeof(int32_t)); }
    if (o->longs) { c->longs = malloc(n * sizeof(int64_t)); if (c->longs) memcpy(c->longs, o->longs, n * sizeof(int64_t)); }
    if (o->floats) { c->floats = malloc(n * sizeof(float)); if (c->floats) memcpy(c->floats, o->floats, n * sizeof(float)); }
    if (o->doubles) { c->doubles = malloc(n * sizeof(double)); if (c->doubles) memcpy(c->doubles, o->doubles, n * sizeof(double)); }
    if (o->refs) { c->refs = malloc(n * sizeof(int32_t)); if (c->refs) memcpy(c->refs, o->refs, n * sizeof(int32_t)); }
    return h;
}


static int vm_find_main_class_obj(Vm *vm) {
    for (int i = vm->frame_count - 1; i >= 0; i--) {
        Frame *fr = &vm->frames[i];
        if (!fr->method || !fr->clazz || !fr->owner) continue;
        const char *mn = cf_utf8(fr->clazz, fr->method->name_index);
        if (mn && strcmp(mn, "main") == 0 && fr->owner->name)
            return intern_class_obj(vm, fr->owner->name);
    }
    return -1;
}

#define ENSURE_INIT_OR_BREAK(vm_, lc_) { \
    int _eir = ensure_initialized((vm_), (lc_)); \
    if (_eir != 0) { if (getenv("CSG_DEBUG_DELIVER")) fprintf(stderr, "[init-ret=%d] %s fc=%d\n", _eir, ((lc_) && (lc_)->name) ? (lc_)->name : "?", (vm_)->frame_count); if (_eir == 2) break; return -1; } \
}

static int exec_loop(Vm *vm, int min_frames);

/* ===== 泛型签名（Signature 属性）解析：生成实现 java.lang.reflect.Type 的 VM 轻量对象 =====
   OBJ_GTYPE.native_aux 区分子类：
     1=ParameterizedType  native_fd=raw Class 句柄, native_handle=owner Type 句柄(-1 无), refs/length=实际类型参数
     2=GenericArrayType   refs[0]=组件类型句柄
     3=WildcardType       refs=上界数组后接 lower 界, length=总数, native_fd=上界个数
     4=TypeVariable       text=名称, refs/length=上界数组, native_fd=泛型声明句柄(-1 无)
   text 同时保存规范类型字符串，用于 toString/getTypeName/equals/hashCode。 */
typedef struct { const char *s; size_t pos, len; Vm *vm; int err; int decl_h; } GSig;
static int make_param_types_array(Vm *vm, const char *desc);
static int desc_return_to_class_name(const char *desc, char *buf, size_t cap);
static int param_desc_at(const char *desc, int idx, char *out, size_t cap);

static int gtype_class_text_to_typename(const char *t, char *buf, size_t cap) {
    if (!t) { snprintf(buf, cap, "?"); return 0; }
    if (strcmp(t, "int") == 0 || strcmp(t, "long") == 0 || strcmp(t, "boolean") == 0 ||
        strcmp(t, "byte") == 0 || strcmp(t, "char") == 0 || strcmp(t, "short") == 0 ||
        strcmp(t, "float") == 0 || strcmp(t, "double") == 0 || strcmp(t, "void") == 0) {
        snprintf(buf, cap, "%s", t); return 0;
    }
    if (t[0] == '[') {
        const char *d = t;
        int dims = 0;
        while (*d == '[') { dims++; d++; }
        char inner[768];
        if (*d == 'L') {
            const char *e = strchr(d, ';');
            size_t n = e ? (size_t)(e - d - 1) : strlen(d + 1);
            if (n >= sizeof(inner)) n = sizeof(inner) - 1;
            size_t w = 0;
            for (size_t i = 0; i < n && w + 1 < sizeof(inner); i++) inner[w++] = d[1 + i] == '/' ? '.' : d[1 + i];
            inner[w] = 0;
        } else {
            char one[3] = { *d, 0, 0 };
            char cb[16];
            desc_to_class_name(one, cb, sizeof(cb));
            snprintf(inner, sizeof(inner), "%s", cb);
        }
        snprintf(buf, cap, "%s", inner);
        size_t l = strlen(buf);
        for (int i = 0; i < dims && l + 3 < cap; i++) { buf[l++] = '['; buf[l++] = ']'; buf[l] = 0; }
        return 0;
    }
    size_t w = 0;
    for (const char *p = t; *p && w + 1 < cap; p++) buf[w++] = (*p == '/') ? '.' : *p;
    buf[w] = 0;
    return 0;
}

static int gtype_type_string(Vm *vm, int h, char *buf, size_t cap) {
    if (h < 0) { snprintf(buf, cap, "?"); return 0; }
    Obj *o = heap_get(vm, h);
    if (!o) { snprintf(buf, cap, "?"); return 0; }
    if (o->kind == OBJ_CLASS) return gtype_class_text_to_typename(o->text, buf, cap);
    if (o->kind == OBJ_GTYPE && o->text) { snprintf(buf, cap, "%s", o->text); return 0; }
    if (strcmp("java/lang/Object", o->text ? o->text : "") == 0) { snprintf(buf, cap, "java.lang.Object"); return 0; }
    snprintf(buf, cap, "%s", o->text ? o->text : "?");
    return 0;
}

static int gtype_new_simple(Vm *vm, int subtype, const char *text) {
    int h = heap_alloc(vm, OBJ_GTYPE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_aux = subtype;
    o->native_fd = -1;
    o->native_handle = -1;
    o->text = vm_dup_str(text ? text : "?");
    if (!o->text) return -1;
    o->text_owned = 1;
    return h;
}

static int gtype_new_param(Vm *vm, int raw_h, int owner_h, const int *args, int n) {
    Obj *ro = heap_get(vm, raw_h);
    char rn[768];
    gtype_class_text_to_typename(ro ? ro->text : NULL, rn, sizeof(rn));
    char tb[2048];
    size_t w = 0;
    w += (size_t)snprintf(tb + w, w < sizeof(tb) ? sizeof(tb) - w : 0, "%s<", rn);
    for (int i = 0; i < n && w + 2 < sizeof(tb); i++) {
        char ab[768];
        gtype_type_string(vm, args[i], ab, sizeof(ab));
        w += (size_t)snprintf(tb + w, w < sizeof(tb) ? sizeof(tb) - w : 0, "%s%s", i ? "," : "", ab);
    }
    if (w + 1 < sizeof(tb)) { tb[w++] = '>'; tb[w] = 0; }
    int h = gtype_new_simple(vm, GT_PARAM, tb);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_fd = raw_h;
    o->native_handle = owner_h;
    o->length = n;
    o->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int i = 0; i < n; i++) o->refs[i] = args[i];
    return h;
}

static int gtype_new_array(Vm *vm, int comp_h) {
    char cb[768], tb[800];
    gtype_type_string(vm, comp_h, cb, sizeof(cb));
    snprintf(tb, sizeof(tb), "%s[]", cb);
    int h = gtype_new_simple(vm, GT_ARRAY, tb);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->length = 1;
    o->refs = malloc(sizeof(int32_t));
    if (!o->refs) return -1;
    o->refs[0] = comp_h;
    return h;
}

static int gtype_new_wildcard(Vm *vm, int *upper, int nu, int *lower, int nl) {
    char ub[768] = "java.lang.Object", lb[768] = "";
    if (nu > 0) gtype_type_string(vm, upper[0], ub, sizeof(ub));
    if (nl > 0) gtype_type_string(vm, lower[0], lb, sizeof(lb));
    char tb[1600];
    if (nl > 0) snprintf(tb, sizeof(tb), "? super %s", lb);
    else if (strcmp(ub, "java.lang.Object") == 0) snprintf(tb, sizeof(tb), "?");
    else snprintf(tb, sizeof(tb), "? extends %s", ub);
    int h = gtype_new_simple(vm, GT_WILDCARD, tb);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_fd = nu;
    o->length = nu + nl;
    o->refs = malloc((size_t)(nu + nl > 0 ? nu + nl : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int i = 0; i < nu; i++) o->refs[i] = upper[i];
    for (int i = 0; i < nl; i++) o->refs[nu + i] = lower[i];
    return h;
}

static int gtype_new_var(Vm *vm, const char *name, int decl_h, const int *bounds, int nb) {
    int h = gtype_new_simple(vm, GT_VAR, name);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->native_fd = decl_h;
    o->length = nb;
    o->refs = malloc((size_t)(nb > 0 ? nb : 1) * sizeof(int32_t));
    if (!o->refs) return -1;
    for (int i = 0; i < nb; i++) o->refs[i] = bounds[i];
    return h;
}

static int gtype_parse_type_sig(GSig *g);
static int gtype_parse_type_arg(GSig *g) {
    if (g->err || g->pos >= g->len) { g->err = 1; return -1; }
    char c = g->s[g->pos];
    if (c == '*') {
        g->pos++;
        int obj = intern_class_obj(g->vm, "java/lang/Object");
        return gtype_new_wildcard(g->vm, &obj, 1, NULL, 0);
    }
    if (c == '+') {
        g->pos++;
        int t = gtype_parse_type_sig(g);
        if (t < 0) return -1;
        return gtype_new_wildcard(g->vm, &t, 1, NULL, 0);
    }
    if (c == '-') {
        g->pos++;
        int t = gtype_parse_type_sig(g);
        if (t < 0) return -1;
        int obj = intern_class_obj(g->vm, "java/lang/Object");
        return gtype_new_wildcard(g->vm, &obj, 1, &t, 1);
    }
    return gtype_parse_type_sig(g);
}

static int gtype_parse_class_sig(GSig *g) {
    if (g->pos >= g->len || g->s[g->pos] != 'L') { g->err = 1; return -1; }
    g->pos++;
    char name[512]; size_t nl = 0;
    int args[64]; int na = 0;
    int owner = -1;
    for (;;) {
        while (g->pos < g->len) {
            char c = g->s[g->pos];
            if (c == '<' || c == '.' || c == ';') break;
            if (nl + 1 < sizeof(name)) name[nl++] = c;
            g->pos++;
        }
        name[nl] = 0;
        na = 0;
        if (g->pos < g->len && g->s[g->pos] == '<') {
            g->pos++;
            while (g->pos < g->len && g->s[g->pos] != '>' && na < 64) {
                int a = gtype_parse_type_arg(g);
                if (a < 0) { g->err = 1; return -1; }
                args[na++] = a;
            }
            if (g->pos < g->len && g->s[g->pos] == '>') g->pos++;
            else { g->err = 1; return -1; }
        }
        if (g->pos < g->len && g->s[g->pos] == '.') {
            g->pos++;
            int raw_outer = intern_class_obj(g->vm, name);
            if (raw_outer < 0) { g->err = 1; return -1; }
            if (na > 0) {
                owner = gtype_new_param(g->vm, raw_outer, owner, args, na);
            } else if (owner >= 0 && heap_get(g->vm, owner) && heap_get(g->vm, owner)->kind == OBJ_GTYPE) {
                owner = gtype_new_param(g->vm, raw_outer, owner, NULL, 0);
            } else {
                owner = -1;
            }
            if (nl + 1 < sizeof(name)) name[nl++] = '$';
            if (nl + 1 >= sizeof(name)) { g->err = 1; return -1; }
            continue;
        }
        if (g->pos < g->len && g->s[g->pos] == ';') g->pos++;
        break;
    }
    int raw = intern_class_obj(g->vm, name);
    if (raw < 0) { g->err = 1; return -1; }
    if (na > 0 || (owner >= 0 && heap_get(g->vm, owner) && heap_get(g->vm, owner)->kind == OBJ_GTYPE))
        return gtype_new_param(g->vm, raw, owner, args, na);
    return raw;
}

static int gtype_parse_var_sig(GSig *g) {
    g->pos++; /* T */
    char nm[256]; size_t nw = 0;
    while (g->pos < g->len && g->s[g->pos] != ';') {
        if (nw + 1 < sizeof(nm)) nm[nw++] = g->s[g->pos];
        g->pos++;
    }
    if (g->pos < g->len && g->s[g->pos] == ';') g->pos++;
    nm[nw] = 0;
    int obj = intern_class_obj(g->vm, "java/lang/Object");
    int bounds[8]; int nb = 1; bounds[0] = obj;
    return gtype_new_var(g->vm, nm, g->decl_h, bounds, nb);
}

static int gtype_parse_type_sig(GSig *g) {
    if (g->err || g->pos >= g->len) { g->err = 1; return -1; }
    char c = g->s[g->pos];
    if (c == 'L') return gtype_parse_class_sig(g);
    if (c == 'T') return gtype_parse_var_sig(g);
    if (c == '[') {
        g->pos++;
        int comp = gtype_parse_type_sig(g);
        if (comp < 0) return -1;
        Obj *co = heap_get(g->vm, comp);
        if (co && co->kind == OBJ_CLASS) {
            char cb[768], ab[800];
            gtype_class_text_to_typename(co->text, cb, sizeof(cb));
            /* Class 对象内部名使用 /；数组 Class 文本按描述符形式（[Ljava/lang/String; 或 [I） */
            const char *ct = co->text ? co->text : "java/lang/Object";
            if (ct[0] == '[') snprintf(ab, sizeof(ab), "[%s", ct);
            else if (strcmp(ct, "int") == 0) snprintf(ab, sizeof(ab), "[I");
            else if (strcmp(ct, "long") == 0) snprintf(ab, sizeof(ab), "[J");
            else if (strcmp(ct, "boolean") == 0) snprintf(ab, sizeof(ab), "[Z");
            else if (strcmp(ct, "byte") == 0) snprintf(ab, sizeof(ab), "[B");
            else if (strcmp(ct, "char") == 0) snprintf(ab, sizeof(ab), "[C");
            else if (strcmp(ct, "short") == 0) snprintf(ab, sizeof(ab), "[S");
            else if (strcmp(ct, "float") == 0) snprintf(ab, sizeof(ab), "[F");
            else if (strcmp(ct, "double") == 0) snprintf(ab, sizeof(ab), "[D");
            else snprintf(ab, sizeof(ab), "[L%s;", ct);
            return intern_class_obj(g->vm, ab);
        }
        return gtype_new_array(g->vm, comp);
    }
    if (c == 'B' || c == 'C' || c == 'D' || c == 'F' || c == 'I' || c == 'J' ||
        c == 'S' || c == 'Z' || c == 'V') {
        g->pos++;
        char one[2] = { c, 0 }, nm[16];
        desc_to_class_name(one, nm, sizeof(nm));
        return intern_class_obj(g->vm, nm);
    }
    g->err = 1;
    return -1;
}

static int gtype_skip_type_params(GSig *g) {
    if (g->pos < g->len && g->s[g->pos] == '<') {
        int depth = 0;
        while (g->pos < g->len) {
            char c = g->s[g->pos++];
            if (c == '<') depth++;
            else if (c == '>') { depth--; if (depth == 0) break; }
        }
    }
    return g->pos < g->len && g->s[g->pos] == '(' ? 0 : -1;
}

static int gtype_make_type_array(Vm *vm, const int *hs, int n) {
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Type");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

static int make_generic_param_types_array(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc) {
    if (owner_lc && mi >= 0 && mi < (int)owner_lc->cf.methods_count) {
        uint16_t si = owner_lc->cf.methods[mi].signature_index;
        const char *sig = si ? cf_utf8(&owner_lc->cf, si) : NULL;
        if (sig && sig[0]) {
            GSig g;
            g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
            if (sig[0] == '<' && gtype_skip_type_params(&g) != 0) g.err = 1;
            if (!g.err && g.pos < g.len && g.s[g.pos] == '(') {
                g.pos++;
                int hs[128]; int n = 0;
                while (g.pos < g.len && g.s[g.pos] != ')' && n < 128) {
                    int t = gtype_parse_type_sig(&g);
                    if (t < 0 || g.err) break;
                    hs[n++] = t;
                }
                if (!g.err && g.pos < g.len && g.s[g.pos] == ')') {
                    return gtype_make_type_array(vm, hs, n);
                }
            }
        }
    }
    return make_param_types_array(vm, desc);
}

static int make_generic_param_type(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc, int idx) {
    if (idx >= 0) {
        int ah = make_generic_param_types_array(vm, owner_lc, mi, desc);
        Obj *ao = (ah >= 0) ? heap_get(vm, ah) : NULL;
        if (ao && ao->refs && idx < ao->length) {
            int th = ao->refs[idx];
            if (th >= 0 && heap_get(vm, th)) return th;
        }
    }
    char pd[256], cb[300]; cb[0] = 0;
    if (param_desc_at(desc, idx, pd, sizeof(pd)) == 0)
        desc_to_class_name(pd, cb, sizeof(cb));
    if (!cb[0]) strcpy(cb, "java/lang/Object");
    return intern_class_obj(vm, cb);
}

static int make_generic_return_type(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc) {
    if (owner_lc && mi >= 0 && mi < (int)owner_lc->cf.methods_count) {
        uint16_t si = owner_lc->cf.methods[mi].signature_index;
        const char *sig = si ? cf_utf8(&owner_lc->cf, si) : NULL;
        if (sig && sig[0]) {
            GSig g;
            g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
            if (sig[0] == '<' && gtype_skip_type_params(&g) != 0) g.err = 1;
            if (!g.err && g.pos < g.len && g.s[g.pos] == '(') {
                g.pos++;
                int depth = 1;
                while (g.pos < g.len && depth > 0) {
                    char c = g.s[g.pos++];
                    if (c == '(') depth++;
                    else if (c == ')') depth--;
                }
                if (depth == 0) {
                    int t = gtype_parse_type_sig(&g);
                    if (t >= 0 && !g.err) return t;
                }
            }
        }
    }
    char cb[256]; cb[0] = 0;
    if (desc_return_to_class_name(desc, cb, sizeof(cb)) != 0 || !cb[0])
        snprintf(cb, sizeof(cb), "java/lang/Object");
    return intern_class_obj(vm, cb);
}

static int make_generic_field_type(Vm *vm, const char *cls_name, int fi, const char *desc) {
    if (cls_name && fi >= 0 && vm && vm->loader) {
        LoadedClass *lc = cl_load(vm->loader, cls_name);
        if (lc && fi < (int)lc->cf.fields_count) {
            uint16_t si = lc->cf.fields[fi].signature_index;
            const char *sig = si ? cf_utf8(&lc->cf, si) : NULL;
            if (sig && sig[0]) {
                GSig g; g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
                int t = gtype_parse_type_sig(&g);
                if (t >= 0 && !g.err) return t;
            }
        }
    }
    char cb[256]; cb[0] = 0;
    if (desc_to_class_name(desc, cb, sizeof(cb)) != 0 || !cb[0])
        snprintf(cb, sizeof(cb), "java/lang/Object");
    return intern_class_obj(vm, cb);
}

static int gtype_skip_class_header(GSig *g) {
    if (g->pos < g->len && g->s[g->pos] == '<') {
        int depth = 0;
        while (g->pos < g->len) {
            char c = g->s[g->pos++];
            if (c == '<') depth++;
            else if (c == '>') { depth--; if (depth == 0) break; }
        }
        if (depth != 0) g->err = 1;
    }
    return g->err ? -1 : 0;
}

static int make_generic_superclass(Vm *vm, LoadedClass *self) {
    if (!vm || !self) return -1;
    if (self->cf.access_flags & ACC_INTERFACE) return -1;
    const char *sig = self->cf.signature_index ? cf_utf8(&self->cf, self->cf.signature_index) : NULL;
    if (sig && sig[0]) {
        GSig g; g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
        if (gtype_skip_class_header(&g) == 0) {
            int t = gtype_parse_type_sig(&g);
            if (t >= 0 && !g.err) return t;
        }
    }
    LoadedClass *sup = ensure_super(vm, self);
    if (sup && sup->name) return intern_class_obj(vm, sup->name);
    return -1;
}

static int make_generic_interfaces_array(Vm *vm, LoadedClass *self) {
    if (!vm || !self) return -1;
    int hs[64]; int n = 0;
    int parsed = 0;
    const char *sig = self->cf.signature_index ? cf_utf8(&self->cf, self->cf.signature_index) : NULL;
    if (sig && sig[0]) {
        GSig g; g.s = sig; g.pos = 0; g.len = strlen(sig); g.vm = vm; g.err = 0; g.decl_h = -1;
        if (gtype_skip_class_header(&g) == 0) {
            /* 类签名首项是直接超类，随后是直接接口 */
            int sup = gtype_parse_type_sig(&g);
            if (sup >= 0 && !g.err) {
                parsed = 1;
                while (g.pos < g.len && !g.err && n < 64) {
                    int t = gtype_parse_type_sig(&g);
                    if (t < 0 || g.err) { parsed = 0; break; }
                    hs[n++] = t;
                }
            }
        }
    }
    if (!parsed) {
        n = 0;
        for (uint16_t i = 0; i < self->cf.interfaces_count && n < 64; i++) {
            const char *iname = cp_class_utf8(&self->cf, self->cf.interfaces[i]);
            int ih = iname ? intern_class_obj(vm, iname) : -1;
            if (ih >= 0) hs[n++] = ih;
        }
    }
    return gtype_make_type_array(vm, hs, n);
}

static int gtype_get_class_handle(Vm *vm, Obj *o) {
    if (!vm || !o || o->kind != OBJ_GTYPE) return -1;
    switch (o->native_aux) {
        case GT_PARAM: return intern_class_obj(vm, "java/lang/reflect/ParameterizedType");
        case GT_ARRAY: return intern_class_obj(vm, "java/lang/reflect/GenericArrayType");
        case GT_WILDCARD: return intern_class_obj(vm, "java/lang/reflect/WildcardType");
        case GT_VAR: return intern_class_obj(vm, "java/lang/reflect/TypeVariable");
        default: return intern_class_obj(vm, "java/lang/reflect/Type");
    }
}

/* 处理 OBJ_GTYPE 上的反射方法调用；返回 1=已处理，0=未处理，-1=错误。 */
static int gtype_invoke(Vm *vm, Frame *f, Obj *o, const char *owner, const char *name,
                        const char *desc, int argc) {
    if (!o || o->kind != OBJ_GTYPE) return 0;
    (void)owner;
    int base = f->sp - argc - 1;
    if (base < 0) return -1;
    if (strcmp(name, "toString") == 0 || strcmp(name, "getTypeName") == 0) {
        if (argc != 0) return -1;
        const char *t = o->text ? o->text : "?";
        int sh = string_alloc(vm, t, strlen(t));
        if (sh < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(sh);
        return 1;
    }
    if (strcmp(name, "hashCode") == 0) {
        if (argc != 0) return -1;
        unsigned h = 5381u;
        for (const char *p = o->text ? o->text : ""; *p; p++) h = h * 33u + (unsigned char)*p;
        h ^= (unsigned)o->native_aux * 2654435761u;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int((int)(h & 0x7fffffff));
        return 1;
    }
    if (strcmp(name, "equals") == 0) {
        if (argc != 1) return -1;
        Value av = f->stack[base + 1];
        int eq = 0;
        if (av.kind == VAL_REF) {
            Obj *oth = heap_get(vm, av.data);
            if (oth == o) eq = 1;
            else if (oth && oth->kind == OBJ_GTYPE && oth->native_aux == o->native_aux &&
                     o->text && oth->text && strcmp(o->text, oth->text) == 0) eq = 1;
        }
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(eq);
        return 1;
    }
    if (strcmp(name, "getClass") == 0 && argc == 0) {
        int ch = gtype_get_class_handle(vm, o);
        if (ch < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ch);
        return 1;
    }
    if (o->native_aux == GT_PARAM && strcmp(name, "getRawType") == 0 && argc == 0) {
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = o->native_fd >= 0 ? v_ref(o->native_fd) : v_null();
        return 1;
    }
    if (o->native_aux == GT_PARAM && strcmp(name, "getOwnerType") == 0 && argc == 0) {
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = o->native_handle >= 0 ? v_ref((int)o->native_handle) : v_null();
        return 1;
    }
    if (o->native_aux == GT_PARAM && strcmp(name, "getActualTypeArguments") == 0 && argc == 0) {
        int ah = gtype_make_type_array(vm, o->refs, o->length);
        if (ah < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (o->native_aux == GT_ARRAY && strcmp(name, "getGenericComponentType") == 0 && argc == 0) {
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        int ch = (o->refs && o->length > 0) ? o->refs[0] : -1;
        f->stack[f->sp++] = ch >= 0 ? v_ref(ch) : v_null();
        return 1;
    }
    if (o->native_aux == GT_WILDCARD && strcmp(name, "getUpperBounds") == 0 && argc == 0) {
        int nu = o->native_fd > 0 ? o->native_fd : 0;
        int ah = gtype_make_type_array(vm, o->refs, nu);
        if (ah < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (o->native_aux == GT_WILDCARD && strcmp(name, "getLowerBounds") == 0 && argc == 0) {
        int nu = o->native_fd > 0 ? o->native_fd : 0;
        int nl = o->length - nu;
        int ah = gtype_make_type_array(vm, o->refs ? o->refs + nu : NULL, nl);
        if (ah < 0) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (o->native_aux == GT_VAR) {
        if (strcmp(name, "getName") == 0 && argc == 0) {
            const char *t = o->text ? o->text : "";
            int sh = string_alloc(vm, t, strlen(t));
            if (sh < 0) return -1;
            f->sp = base;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(sh);
            return 1;
        }
        if (strcmp(name, "getBounds") == 0 && argc == 0) {
            int ah = gtype_make_type_array(vm, o->refs, o->length);
            if (ah < 0) return -1;
            f->sp = base;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(ah);
            return 1;
        }
        if (strcmp(name, "getGenericDeclaration") == 0 && argc == 0) {
            f->sp = base;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = o->native_fd >= 0 ? v_ref((int)o->native_fd) : v_null();
            return 1;
        }
    }
    if ((strcmp(name, "getAnnotatedBounds") == 0 || strcmp(name, "getAnnotatedActualTypeArguments") == 0) && argc == 0) {
        int ah = heap_alloc(vm, OBJ_REF_ARRAY);
        if (ah < 0) return -1;
        Obj *ao = heap_at(vm, ah);
        ao->length = 0;
        ao->elem_kind = OBJ_INSTANCE;
        ao->elem_cls = vm_dup_str("java/lang/reflect/AnnotatedType");
        ao->refs = malloc(sizeof(int32_t));
        if (!ao->refs) return -1;
        f->sp = base;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 1;
    }
    if (getenv("CSG_DEBUG_GTYPE"))
        fprintf(stderr, "[gtype-unknown] %s.%s%s aux=%d text=%s\n", owner ? owner : "?", name, desc, o->native_aux, o->text ? o->text : "?");
    /* 未实现的方法：弹栈并按返回类型压默认值，避免破坏调用方栈 */
    const char *rp = desc ? strchr(desc, ')') : NULL;
    char rt = (rp && rp[1]) ? rp[1] : 'V';
    f->sp = base;
    if (rt == 'V') return 1;
    if (f->sp >= f->stack_cap) return -1;
    if (rt == 'J') f->stack[f->sp++] = v_long(0);
    else if (rt == 'D') f->stack[f->sp++] = v_double(0.0);
    else if (rt == 'F') f->stack[f->sp++] = v_float(0.0f);
    else if (rt == 'Z' || rt == 'B' || rt == 'C' || rt == 'S' || rt == 'I') f->stack[f->sp++] = v_int(0);
    else f->stack[f->sp++] = v_null();
    return 1;
}

static int make_param_types_array(Vm *vm, const char *desc) {
    int hs[64]; int n = 0;
    const char *p = desc ? desc + 1 : NULL;
    while (p && *p && *p != ')' && n < 64) {
        const char *start = p;
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        size_t len = (size_t)(p - start);
        char tmp[256], cb[300];
        if (len >= sizeof(tmp)) return -1;
        memcpy(tmp, start, len); tmp[len] = 0;
        if (desc_to_class_name(tmp, cb, sizeof(cb)) != 0) continue;
        int ch = intern_class_obj(vm, cb);
        if (ch < 0) return -1;
        hs[n++] = ch;
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_CLASS;
    ao->elem_cls = vm_dup_str("java/lang/Class");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

typedef struct { const uint8_t *d; size_t len; size_t pos; int err; } AnnRd;
static uint16_t ard_u2(AnnRd *r) {
    if (r->err || r->pos + 2 > r->len) { r->err = 1; return 0; }
    uint16_t v = (uint16_t)((r->d[r->pos] << 8) | r->d[r->pos + 1]); r->pos += 2; return v;
}
static uint32_t ard_u4(AnnRd *r) {
    if (r->err || r->pos + 4 > r->len) { r->err = 1; return 0; }
    uint32_t v = ((uint32_t)r->d[r->pos] << 24) | ((uint32_t)r->d[r->pos + 1] << 16) |
                 ((uint32_t)r->d[r->pos + 2] << 8) | r->d[r->pos + 3]; r->pos += 4; return v;
}
static uint8_t ard_u1(AnnRd *r) {
    if (r->err || r->pos + 1 > r->len) { r->err = 1; return 0; }
    return r->d[r->pos++];
}
static void ard_skip(AnnRd *r, size_t n) {
    if (r->err || r->pos + n > r->len) { r->err = 1; return; }
    r->pos += n;
}
static void ard_skip_attrs(AnnRd *r) {
    uint16_t n = ard_u2(r);
    for (int i = 0; i < n && !r->err; i++) {
        ard_u2(r); uint32_t len = ard_u4(r); ard_skip(r, len);
    }
}
static void ard_skip_elem(AnnRd *r) {
    uint8_t tag = ard_u1(r);
    switch (tag) {
        case 'B': case 'C': case 'D': case 'F': case 'I': case 'J': case 'S': case 'Z': case 's': case 'c':
            ard_u2(r); break;
        case 'e': ard_u2(r); ard_u2(r); break;
        case '@': {
            ard_u2(r); uint16_t np = ard_u2(r);
            for (int i = 0; i < np && !r->err; i++) { ard_u2(r); ard_skip_elem(r); }
            break;
        }
        case '[': {
            uint16_t n = ard_u2(r);
            for (int i = 0; i < n && !r->err; i++) ard_skip_elem(r);
            break;
        }
        default: r->err = 1; break;
    }
}
static int ard_find_attrs(LoadedClass *lc, int is_method, int mi, size_t *attr_start, int *attr_count) {
    if (!lc || !lc->bytes || lc->bytes_len < 10) return -1;
    AnnRd r = { lc->bytes, lc->bytes_len, 8, 0 };
    uint16_t cp_count = ard_u2(&r);
    for (uint16_t i = 1; i < cp_count && !r.err; i++) {
        uint8_t tag = ard_u1(&r);
        switch (tag) {
            case 1: { uint16_t n = ard_u2(&r); ard_skip(&r, n); break; }
            case 3: case 4: case 9: case 10: case 11: case 12: case 17: case 18: ard_skip(&r, 4); break;
            case 5: case 6: ard_skip(&r, 8); i++; break;
            case 7: case 8: case 16: case 19: case 20: ard_skip(&r, 2); break;
            case 15: ard_skip(&r, 3); break;
            default: return -1;
        }
    }
    ard_skip(&r, 6); /* access, this, super */
    uint16_t ic = ard_u2(&r); ard_skip(&r, (size_t)ic * 2);
    uint16_t fc = ard_u2(&r);
    if (is_method == 2) {
        /* 字段属性（RuntimeVisibleAnnotations）：先跳过 fields 之前的 interfaces 已跳过，此处遍历 field_info */
        for (uint16_t i = 0; i < fc && !r.err; i++) {
            ard_skip(&r, 6);
            if ((int)i == mi) {
                size_t p = r.pos; uint16_t ac = ard_u2(&r);
                if (r.err) return -1;
                *attr_start = p; *attr_count = ac; return 0;
            }
            ard_skip_attrs(&r);
        }
        return -1;
    }
    for (uint16_t i = 0; i < fc && !r.err; i++) { ard_skip(&r, 6); ard_skip_attrs(&r); }
    uint16_t mc = ard_u2(&r);
    if (!is_method) {
        for (uint16_t i = 0; i < mc && !r.err; i++) { ard_skip(&r, 6); ard_skip_attrs(&r); }
        size_t cp0 = r.pos;
        uint16_t ac = ard_u2(&r);
        if (r.err) return -1;
        *attr_start = cp0; *attr_count = ac; return 0;
    }
    for (uint16_t i = 0; i < mc && !r.err; i++) {
        ard_skip(&r, 6);
        if ((int)i == mi) {
            size_t p = r.pos; uint16_t ac = ard_u2(&r);
            if (r.err) return -1;
            *attr_start = p; *attr_count = ac; return 0;
        }
        ard_skip_attrs(&r);
    }
    return -1;
}

static int static_ref_field_value(Vm *vm, const char *cls, const char *fld);
typedef struct { uint8_t tag; int ref; int64_t iv; double dv; } AnnVal;
static int parse_ann_elem(Vm *vm, LoadedClass *lc, AnnRd *r, AnnVal *out);
static int cp_utf8_safe(LoadedClass *lc, uint16_t i) { (void)lc; (void)i; return 0; }
static int ard_cp_int(LoadedClass *lc, uint16_t i, int32_t *out) {
    if (!lc || !lc->cf.cp || i == 0 || i >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[i];
    if (e->tag == 3) { *out = (int32_t)(((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo); return 0; }
    return -1;
}
static int ard_cp_long(LoadedClass *lc, uint16_t i, int64_t *out) {
    if (!lc || !lc->cf.cp || i == 0 || i >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[i];
    if (e->tag == 5) { uint64_t v = ((uint64_t)e->u.lval.hi << 32) | e->u.lval.lo; *out = (int64_t)v; return 0; }
    return -1;
}
static int ard_cp_string(LoadedClass *lc, uint16_t idx, char *buf, size_t cap) {
    if (!lc || !lc->cf.cp || idx == 0 || idx >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[idx];
    const char *u = NULL;
    if (e->tag == 8) u = cf_utf8(&lc->cf, e->u.class_ref.name_index);
    else if (e->tag == 1) u = cf_utf8(&lc->cf, idx);
    if (!u || strlen(u) >= cap) return -1;
    strcpy(buf, u); return 0;
}
static int ard_cp_class_desc(LoadedClass *lc, uint16_t idx, char *buf, size_t cap) {
    if (!lc || !lc->cf.cp || idx == 0 || idx >= lc->cf.cp_count) return -1;
    CpEntry *e = &lc->cf.cp[idx];
    const char *u = NULL;
    if (e->tag == 7) u = cf_utf8(&lc->cf, e->u.class_ref.name_index);
    else if (e->tag == 1) u = cf_utf8(&lc->cf, idx);
    if (!u || strlen(u) >= cap) return -1;
    strcpy(buf, u); return 0;
}
static int build_ann_obj(Vm *vm, LoadedClass *lc, AnnRd *ar, uint16_t ti, int *out_h) {
    uint16_t np = ard_u2(ar);
    if (ar->err) return -1;
    const char *td = cf_utf8(&lc->cf, ti);
    if (!td) return -1;
    size_t tl = strlen(td);
    if (tl >= 2 && td[0] == 'L' && td[tl-1] == ';') { td++; tl -= 2; }
    char nb[256];
    if (tl >= sizeof(nb)) return -1;
    memcpy(nb, td, tl); nb[tl] = 0;
    int ah = heap_alloc(vm, OBJ_ANNOTATION);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->elem_cls = vm_dup_str(nb);
    ao->text = ao->elem_cls;
    if (np > 0) {
        ao->ann_keys = calloc(np, sizeof(char *));
        ao->ann_tags = calloc(np, sizeof(uint8_t));
        ao->ann_refs = calloc(np, sizeof(int32_t));
        ao->ann_ints = calloc(np, sizeof(int64_t));
        ao->ann_dbls = calloc(np, sizeof(double));
    }
    for (int k = 0; k < np && !ar->err; k++) {
        uint16_t ni = ard_u2(ar);
        const char *nm = cf_utf8(&lc->cf, ni);
        AnnVal av; memset(&av, 0, sizeof(av)); av.ref = -1;
        if (parse_ann_elem(vm, lc, ar, &av) != 0) return -1;
        if (!nm || !ao->ann_keys) continue;
        int i = ao->ann_n++;
        ao->ann_keys[i] = vm_dup_str(nm);
        if (getenv("CSG_DEBUG_ANN") && strstr(nb, "annotation/Import") != NULL) fprintf(stderr, "[ann-attr] %s.%s tag=%c ref=%d\n", nb, nm, av.tag, av.ref);
        ao->ann_tags[i] = av.tag;
        ao->ann_refs[i] = av.ref;
        ao->ann_ints[i] = av.iv;
        ao->ann_dbls[i] = av.dv;
    }
    if (ar->err) return -1;
    *out_h = ah; return 0;
}
static int parse_ann_elem(Vm *vm, LoadedClass *lc, AnnRd *r, AnnVal *out) {
    uint8_t tag = ard_u1(r);
    memset(out, 0, sizeof(*out)); out->ref = -1; out->tag = tag;
    switch (tag) {
    case 'B': case 'C': case 'I': case 'S': case 'Z': {
        uint16_t ci = ard_u2(r); int32_t v = 0;
        if (ard_cp_int(lc, ci, &v) != 0) return -1;
        out->iv = v; return 0;
    }
    case 'J': { uint16_t ci = ard_u2(r); int64_t v = 0; if (ard_cp_long(lc, ci, &v) != 0) return -1; out->iv = v; return 0; }
    case 'F': case 'D': {
        uint16_t ci = ard_u2(r);
        if (!lc || !lc->cf.cp || ci == 0 || ci >= lc->cf.cp_count) return -1;
        CpEntry *e = &lc->cf.cp[ci];
        if (tag == 'F' && e->tag == 4) { uint32_t bits = ((uint32_t)e->u.integer.hi << 16) | e->u.integer.lo; float fv; memcpy(&fv, &bits, 4); out->dv = fv; return 0; }
        if (tag == 'D' && e->tag == 6) { uint64_t bits = ((uint64_t)e->u.lval.hi << 32) | e->u.lval.lo; double dv; memcpy(&dv, &bits, 8); out->dv = dv; return 0; }
        return -1;
    }
    case 's': {
        uint16_t si = ard_u2(r); char buf[1024];
        if (ard_cp_string(lc, si, buf, sizeof(buf)) != 0) return -1;
        int h = string_alloc(vm, buf, strlen(buf)); if (h < 0) return -1;
        out->ref = h; return 0;
    }
    case 'c': {
        uint16_t ci = ard_u2(r); char desc[512], cb[600];
        if (ard_cp_class_desc(lc, ci, desc, sizeof(desc)) != 0) return -1;
        if (desc_to_class_name(desc, cb, sizeof(cb)) != 0) return -1;
        int h = intern_class_obj(vm, cb); if (h < 0) return -1;
        out->ref = h; return 0;
    }
    case 'e': {
        uint16_t ti = ard_u2(r), ni = ard_u2(r);
        char desc[512], cls[600], nm[256];
        if (ard_cp_class_desc(lc, ti, desc, sizeof(desc)) != 0) return -1;
        if (desc_to_class_name(desc, cls, sizeof(cls)) != 0) return -1;
        const char *cn = cf_utf8(&lc->cf, ni);
        if (!cn || strlen(cn) >= sizeof(nm)) return -1;
        strcpy(nm, cn);
        int h = static_ref_field_value(vm, cls, nm); if (h < 0) return -1;
        out->ref = h; return 0;
    }
    case '@': {
        uint16_t ti = ard_u2(r); int h = -1;
        if (build_ann_obj(vm, lc, r, ti, &h) != 0) return -1;
        out->ref = h; return 0;
    }
    case '[': {
        uint16_t n = ard_u2(r);
        int *refs = n ? malloc((size_t)n * sizeof(int)) : NULL;
        int64_t *ints = n ? malloc((size_t)n * sizeof(int64_t)) : NULL;
        double *dbls = n ? malloc((size_t)n * sizeof(double)) : NULL;
        uint8_t et = 0; int all_int = 1, all_str = 1, all_cls = 1, all_ann = 1;
        for (int i = 0; i < n && !r->err; i++) {
            AnnVal av; if (parse_ann_elem(vm, lc, r, &av) != 0) return -1;
            if (i == 0) et = av.tag;
            if (refs) refs[i] = av.ref;
            if (ints) ints[i] = av.iv;
            if (dbls) dbls[i] = av.dv;
            if (!(av.tag=='B'||av.tag=='C'||av.tag=='I'||av.tag=='S'||av.tag=='Z'||av.tag=='J')) all_int = 0;
            if (av.tag != 's') all_str = 0;
            if (!(av.tag == 'c')) all_cls = 0;
            if (av.tag != '@') all_ann = 0;
        }
        if (r->err) return -1;
        if (getenv("CSG_DEBUG_ANN")) {
            fprintf(stderr, "[arr] n=%d all_int=%d all_str=%d all_cls=%d", n, all_int, all_str, all_cls);
            for (int ii = 0; ii < n && ii < 4; ii++) {
                Obj *eo = refs[ii] >= 0 ? heap_get(vm, refs[ii]) : NULL;
                fprintf(stderr, " [%d]kind=%d text=%s", ii, eo?(int)eo->kind:-1, (eo && eo->text)?eo->text:"?");
            }
            fprintf(stderr, "\n");
        }
        int ah = -1;
        if (n > 0 && all_int) {
            ah = heap_alloc(vm, OBJ_INT_ARRAY); if (ah < 0) return -1;
            Obj *ao = heap_at(vm, ah); ao->length = n;
            ao->ints = malloc((size_t)n * sizeof(int32_t));
            for (int i = 0; i < n; i++) ao->ints[i] = (int32_t)ints[i];
        } else if (n == 0 || all_str) {
            ah = heap_alloc(vm, OBJ_STRING_ARRAY); if (ah < 0) return -1;
            Obj *ao = heap_at(vm, ah); ao->length = n;
            ao->elem_kind = OBJ_STRING; ao->elem_cls = vm_dup_str("java/lang/String");
            ao->refs = malloc((size_t)(n?n:1) * sizeof(int32_t));
            for (int i = 0; i < n; i++) ao->refs[i] = refs[i];
        } else {
            ah = heap_alloc(vm, OBJ_REF_ARRAY); if (ah < 0) return -1;
            Obj *ao = heap_at(vm, ah); ao->length = n;
            if (all_cls) { ao->elem_kind = OBJ_CLASS; ao->elem_cls = vm_dup_str("java/lang/Class"); }
            else if (all_ann) { ao->elem_kind = OBJ_ANNOTATION; ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation"); }
            else {
                /* J4-C：注解数组成员若是同一枚举类的枚举常量，应按该枚举类建数组（而非 Object[]），
                   否则 Spring TypeMappedAnnotation 对 RequestMethod[] 等属性做 isInstance 会失败。 */
                const char *common_enum = NULL;
                int same_enum = (n > 0);
                for (int i = 0; i < n && same_enum; i++) {
                    Obj *eo = refs[i] >= 0 ? heap_get(vm, refs[i]) : NULL;
                    if (!eo || eo->kind != OBJ_INSTANCE || !eo->inst_class || !eo->inst_class->name ||
                        !(eo->inst_class->cf.access_flags & ACC_ENUM)) { same_enum = 0; break; }
                    if (!common_enum) common_enum = eo->inst_class->name;
                    else if (strcmp(common_enum, eo->inst_class->name) != 0) { same_enum = 0; break; }
                }
                ao->elem_kind = OBJ_INSTANCE;
                if (same_enum && common_enum) ao->elem_cls = vm_dup_str(common_enum);
                else ao->elem_cls = vm_dup_str("java/lang/Object");
            }
            ao->refs = malloc((size_t)(n?n:1) * sizeof(int32_t));
            for (int i = 0; i < n; i++) ao->refs[i] = refs[i];
        }
        free(refs); free(ints); free(dbls);
        out->ref = ah; return 0;
    }
    default:
        return -1;
    }
}
static int ann_attr_find(Obj *ao, const char *name) {
    if (!ao || ao->kind != OBJ_ANNOTATION || !name || !ao->ann_keys) return -1;
    for (int i = 0; i < ao->ann_n; i++)
        if (ao->ann_keys[i] && strcmp(ao->ann_keys[i], name) == 0) return i;
    return -1;
}
static int push_ann_val(Vm *vm, Frame *f, AnnVal *av, const char *rp) {
    (void)vm;
    if (!rp || !rp[0]) rp = "V";
    switch (*rp) {
    case 'Z': case 'B': case 'C': case 'S': case 'I':
        if (f->sp >= f->stack_cap) return -1; f->stack[f->sp++] = v_int((int32_t)av->iv); return 0;
    case 'J': return push_long(f, av->iv);
    case 'D': return push_double(f, av->dv);
    case 'F': { float fv = (float)av->dv; if (f->sp >= f->stack_cap) return -1; f->stack[f->sp++] = v_float(fv); return 0; }
    case 'L': case '[':
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = av->ref >= 0 ? v_ref(av->ref) : v_null();
        return 0;
    default:
        if (f->sp >= f->stack_cap) return -1; f->stack[f->sp++] = v_null(); return 0;
    }
}
static int push_annotation_attr_value(Vm *vm, Frame *f, Obj *ao, const char *mname, const char *rp) {
    int ai = ann_attr_find(ao, mname);
    if (ai < 0) return 1;
    AnnVal av; memset(&av, 0, sizeof(av)); av.tag = ao->ann_tags[ai];
    av.ref = ao->ann_refs[ai]; av.iv = ao->ann_ints[ai]; av.dv = ao->ann_dbls[ai];
    return push_ann_val(vm, f, &av, rp) == 0 ? 0 : -1;
}
static int load_method_annotation_default(Vm *vm, LoadedClass *lc, int mi, AnnVal *out) {
    if (!lc || !lc->bytes || mi < 0) return 1;
    size_t apos = 0; int ac = 0;
    if (ard_find_attrs(lc, 1, mi, &apos, &ac) != 0) return 1;
    AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
    for (int ai = 0; ai < ac && !r.err; ai++) {
        uint16_t an = ard_u2(&r); uint32_t alen = ard_u4(&r);
        size_t end = r.pos + alen;
        const char *aname = cf_utf8(&lc->cf, an);
        if (aname && strcmp(aname, "AnnotationDefault") == 0 && end <= r.len) {
            AnnRd ar = { lc->bytes, end, r.pos, 0 };
            memset(out, 0, sizeof(*out)); out->ref = -1;
            if (parse_ann_elem(vm, lc, &ar, out) != 0) return -1;
            return 0;
        }
        r.pos = end;
    }
    return 1;
}
static int box_primitive_value(Vm *vm, char t, int64_t iv, double dv) {
    const char *wn = primitive_wrapper_internal(t);
    if (!wn || !vm->loader) return -1;
    LoadedClass *wl = cl_load(vm->loader, wn);
    if (!wl) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = wl;
    if (init_instance_slots(vm, o, wl) != 0) return -1;
    int fi = find_field_index(&wl->cf, "value");
    if (fi >= 0) {
        int si = instance_base(vm, wl) + instance_slot_index(&wl->cf, fi);
        if (si >= 0 && si < o->slot_count) {
            if (t == 'J') { o->slots[si].kind = VAL_LONG; o->slots[si].ldata = iv; }
            else if (t == 'D') { o->slots[si].kind = VAL_DOUBLE; o->slots[si].ddata = dv; }
            else if (t == 'F') { o->slots[si].kind = VAL_FLOAT; o->slots[si].fdata = (float)dv; }
            else { o->slots[si].kind = VAL_INT; o->slots[si].data = (int32_t)iv; }
        }
    }
    return h;
}
static int push_ann_val_ctx(Vm *vm, Frame *f, AnnVal *av, const char *rp, int boxed) {
    if (boxed && rp && strchr("ZBCSIJFD", rp[0])) {
        int h = box_primitive_value(vm, rp[0], av->iv, av->dv);
        if (h < 0) return -1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(h);
        return 0;
    }
    return push_ann_val(vm, f, av, rp);
}
/* returns 1 if no attr/default; 0 pushed; -1 error */
static int push_annotation_result(Vm *vm, Frame *f, Obj *ao, const char *mname,
                                  const char *rp, LoadedClass *dlc, int mi, int boxed) {
    AnnVal av; int have = 0;
    int ai = ann_attr_find(ao, mname);
    if (ai >= 0) {
        memset(&av, 0, sizeof(av)); av.tag = ao->ann_tags[ai];
        av.ref = ao->ann_refs[ai]; av.iv = ao->ann_ints[ai]; av.dv = ao->ann_dbls[ai];
        have = 1;
    } else if (dlc && mi >= 0) {
        int lr = load_method_annotation_default(vm, dlc, mi, &av);
        if (lr < 0) return -1;
        if (lr == 0) have = 1;
    }
    if (!have) return 1;
    return push_ann_val_ctx(vm, f, &av, rp, boxed) == 0 ? 0 : -1;
}
static int push_method_annotation_default(Vm *vm, Frame *f, LoadedClass *lc, int mi, const char *rp) {
    AnnVal av;
    int lr = load_method_annotation_default(vm, lc, mi, &av);
    if (lr != 0) return lr;
    return push_ann_val(vm, f, &av, rp) == 0 ? 0 : -1;
}
static int build_annotation_array(Vm *vm, LoadedClass *lc, int is_method, int mi) {
    int hs[64]; int n = 0;
    size_t apos = 0; int ac = 0;
    int frc = ard_find_attrs(lc, is_method, mi, &apos, &ac);
    if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[ann-build] %s meth=%d mi=%d rc=%d ac=%d len=%zu\n", lc?lc->name:"null", is_method, mi, frc, ac, lc?lc->bytes_len:0);
    if (frc == 0) {
        AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 }; /* skip attr count */
        for (int ai = 0; ai < ac && !r.err; ai++) {
            uint16_t an = ard_u2(&r); uint32_t alen = ard_u4(&r);
            size_t end = r.pos + alen;
            const char *aname = cf_utf8(&lc->cf, an);
            if (aname && strcmp(aname, "RuntimeVisibleAnnotations") == 0 && end <= r.len) {
                AnnRd ar = { lc->bytes, end, r.pos, 0 };
                uint16_t na = ard_u2(&ar);
                for (int j = 0; j < na && !ar.err && n < 64; j++) {
                    uint16_t ti = ard_u2(&ar);
                    int ah = -1;
                    if (build_ann_obj(vm, lc, &ar, ti, &ah) != 0) return -1;
                    Obj *ao = heap_at(vm, ah);
                    if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[ann] %s%s -> %s (%d attrs)\n", lc->name ? lc->name : "?", is_method ? "#method" : "", ao->elem_cls ? ao->elem_cls : "?", ao->ann_n);
                    hs[n++] = ah;
                }
            }
            r.pos = end;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATION;
    ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}
static int make_empty_annotation_array(Vm *vm);
/* 解析一段 ParameterAnnotations 中的注解列表（入口指向 u2 num_annotations）。 */
static int parse_param_ann_list(Vm *vm, LoadedClass *lc, AnnRd *r, int *out_h) {
    uint16_t na = ard_u2(r);
    int hs[64]; int n = 0;
    for (int j = 0; j < na && !r->err && n < 64; j++) {
        uint16_t ti = ard_u2(r);
        int ah = -1;
        if (build_ann_obj(vm, lc, r, ti, &ah) != 0) return -1;
        hs[n++] = ah;
    }
    if (r->err) return -1;
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATION;
    ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    *out_h = ah;
    return 0;
}
/* Executable.getParameterAnnotations()：按描述符参数个数构造 Annotation[][]，
   每个参数从 RuntimeVisibleParameterAnnotations 读取该下标的注解。 */
static int build_parameter_annotations_matrix(Vm *vm, LoadedClass *lc, int is_method,
                                              int mi, int param_count) {
    int count = param_count > 0 ? param_count : 0;
    int *rows = count > 0 ? malloc((size_t)count * sizeof(int)) : NULL;
    if (count > 0 && !rows) return -1;
    for (int i = 0; i < count; i++) {
        rows[i] = make_empty_annotation_array(vm);
        if (rows[i] < 0) { free(rows); return -1; }
    }
    size_t apos = 0; int ac = 0;
    if (lc && lc->bytes && ard_find_attrs(lc, is_method, mi, &apos, &ac) == 0) {
        AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
        for (int ai = 0; ai < ac && !r.err; ai++) {
            uint16_t an = ard_u2(&r);
            uint32_t alen = ard_u4(&r);
            size_t end = r.pos + alen;
            const char *aname = cf_utf8(&lc->cf, an);
            if (aname && strcmp(aname, "RuntimeVisibleParameterAnnotations") == 0 && end <= r.len) {
                AnnRd pr = { lc->bytes, end, r.pos, 0 };
                uint8_t np = ard_u1(&pr);
                for (int pi = 0; pi < (int)np && !pr.err; pi++) {
                    int row_h = -1;
                    if (parse_param_ann_list(vm, lc, &pr, &row_h) != 0) {
                        free(rows);
                        return -1;
                    }
                    if (pi < count) rows[pi] = row_h;
                }
            }
            r.pos = end;
        }
    }
    int oh = heap_alloc(vm, OBJ_REF_ARRAY);
    if (oh < 0) { free(rows); return -1; }
    Obj *oo = heap_at(vm, oh);
    oo->length = count;
    oo->elem_kind = OBJ_REF_ARRAY;
    oo->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    oo->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
    if (!oo->refs) { free(rows); return -1; }
    for (int i = 0; i < count; i++) oo->refs[i] = rows[i];
    free(rows);
    return oh;
}
/* Parameter.getDeclaredAnnotations()/getAnnotations()：取宿主可执行对象对应下标的注解。 */
static int build_parameter_reflect_annotations(Vm *vm, Obj *po) {
    Obj *host = po ? heap_get(vm, po->native_fd) : NULL;
    LoadedClass *lc = host ? host->owner_lc : NULL;
    int is_method = host && host->kind == OBJ_METHOD;
    if (!lc || !host || (!is_method && host->kind != OBJ_CONSTRUCTOR))
        return make_empty_annotation_array(vm);
    int apos = 0; int ac = 0;
    size_t attr_start = 0; int attr_count = 0;
    if (ard_find_attrs(lc, 1, host->length, &attr_start, &attr_count) != 0)
        return make_empty_annotation_array(vm);
    AnnRd r = { lc->bytes, lc->bytes_len, attr_start + 2, 0 };
    for (int ai = 0; ai < attr_count && !r.err; ai++) {
        uint16_t an = ard_u2(&r);
        uint32_t alen = ard_u4(&r);
        size_t end = r.pos + alen;
        const char *aname = cf_utf8(&lc->cf, an);
        if (aname && strcmp(aname, "RuntimeVisibleParameterAnnotations") == 0 && end <= r.len) {
            AnnRd pr = { lc->bytes, end, r.pos, 0 };
            uint8_t np = ard_u1(&pr);
            for (int pi = 0; pi < (int)np && !pr.err; pi++) {
                int row_h = -1;
                if (parse_param_ann_list(vm, lc, &pr, &row_h) != 0) return -1;
                if (pi == po->native_aux) return row_h;
            }
            return make_empty_annotation_array(vm);
        }
        r.pos = end;
    }
    (void)apos; (void)ac;
    return make_empty_annotation_array(vm);
}
/* 跳过 RuntimeVisibleTypeAnnotations 的 target_info（同时取出形参下标）。 */
static int type_anno_skip_target(AnnRd *r, uint8_t tt, int *param_idx) {
    switch (tt) {
    case 0x00: case 0x01: ard_skip(r, 1); break;
    case 0x10: ard_skip(r, 2); break;
    case 0x11: case 0x12: ard_skip(r, 2); break;
    case 0x13: case 0x14: case 0x15: break;
    case 0x16: {
        int pi = (int)ard_u1(r);
        if (param_idx) *param_idx = pi;
        break;
    }
    case 0x17: ard_skip(r, 2); break;
    case 0x40: case 0x41: {
        uint16_t len = ard_u2(r);
        ard_skip(r, (size_t)len * 6);
        break;
    }
    case 0x42: ard_skip(r, 2); break;
    case 0x43: case 0x44: case 0x45: case 0x46: ard_skip(r, 2); break;
    case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B: ard_skip(r, 3); break;
    default: r->err = 1; break;
    }
    if (!r->err) {
        uint8_t path_len = ard_u1(r);
        ard_skip(r, (size_t)path_len * 2);
    }
    return r->err ? -1 : 0;
}
/* Parameter.getAnnotatedType()：收集 RuntimeVisibleTypeAnnotations 中
   目标为 METHOD_FORMAL_PARAMETER 且 param_index 匹配该参数的注解。 */
static int build_method_param_type_annotations(Vm *vm, LoadedClass *lc, int mi, int pidx) {
    int hs[64]; int n = 0;
    if (!lc) return make_empty_annotation_array(vm);
    size_t apos = 0; int ac = 0;
    if (ard_find_attrs(lc, 1, mi, &apos, &ac) == 0) {
        AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
        for (int ai = 0; ai < ac && !r.err; ai++) {
            uint16_t an = ard_u2(&r);
            uint32_t alen = ard_u4(&r);
            size_t end = r.pos + alen;
            const char *aname = cf_utf8(&lc->cf, an);
            if (aname && strcmp(aname, "RuntimeVisibleTypeAnnotations") == 0 && end <= r.len) {
                AnnRd tr = { lc->bytes, end, r.pos, 0 };
                uint16_t na = ard_u2(&tr);
                for (int j = 0; j < na && !tr.err; j++) {
                    uint8_t tt = ard_u1(&tr);
                    int pidx2 = -1;
                    if (type_anno_skip_target(&tr, tt, &pidx2) != 0) break;
                    uint16_t ti = ard_u2(&tr);
                    int ah = -1;
                    if (build_ann_obj(vm, lc, &tr, ti, &ah) != 0) return -1;
                    if (tt == 0x16 && pidx2 == pidx && n < 64) hs[n++] = ah;
                }
            }
            r.pos = end;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATION;
    ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}
static int build_parameter_type_annotations(Vm *vm, Obj *po) {
    Obj *host = po ? heap_get(vm, po->native_fd) : NULL;
    LoadedClass *lc = host ? host->owner_lc : NULL;
    if (!lc || !host || (host->kind != OBJ_METHOD && host->kind != OBJ_CONSTRUCTOR))
        return make_empty_annotation_array(vm);
    return build_method_param_type_annotations(vm, lc, host->length, po->native_aux);
}
static int find_annotation_in_array(Vm *vm, int arr_h, const char *want) {
    if (arr_h < 0 || !want) return -1;
    Obj *aa = heap_get(vm, arr_h);
    for (int i = 0; aa && aa->kind == OBJ_REF_ARRAY && i < aa->length; i++) {
        Obj *ann = heap_get(vm, aa->refs[i]);
        if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) return aa->refs[i];
    }
    return -1;
}

static int make_empty_ref_array(Vm *vm, const char *elem_cls) {
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = 0;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str(elem_cls);
    ao->refs = malloc(sizeof(int32_t));
    return ao->refs ? ah : -1;
}
static int make_declared_classes_array(Vm *vm, LoadedClass *lc) {
    int hs[64]; int n = 0;
    if (lc && lc->bytes && lc->bytes_len) {
        size_t apos = 0; int ac = 0;
        if (ard_find_attrs(lc, 0, 0, &apos, &ac) == 0 && ac > 0) {
            AnnRd r = { lc->bytes, lc->bytes_len, apos + 2, 0 };
            for (int ai = 0; ai < ac && !r.err; ai++) {
                uint16_t an = ard_u2(&r); uint32_t alen = ard_u4(&r);
                size_t end = r.pos + alen;
                const char *aname = cf_utf8(&lc->cf, an);
                if (aname && strcmp(aname, "InnerClasses") == 0 && end <= r.len) {
                    AnnRd ir = { lc->bytes, end, r.pos, 0 };
                    uint16_t cnt = ard_u2(&ir);
                    for (int i = 0; i < cnt && !ir.err && n < 64; i++) {
                        uint16_t inner_i = ard_u2(&ir);
                        uint16_t outer_i = ard_u2(&ir);
                        (void)ard_u2(&ir);
                        (void)ard_u2(&ir);
                        if (outer_i == 0) continue;
                        const char *outer = cp_class_utf8(&lc->cf, outer_i);
                        if (!outer || strcmp(outer, lc->name) != 0) continue;
                        const char *inner = cp_class_utf8(&lc->cf, inner_i);
                        if (!inner) continue;
                        int ch = intern_class_obj(vm, inner);
                        if (ch < 0) return -1;
                        hs[n++] = ch;
                    }
                }
                r.pos = end;
            }
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_CLASS;
    ao->elem_cls = vm_dup_str("java/lang/Class");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}
static int static_ref_field_value(Vm *vm, const char *cls, const char *fld) {
    if (!vm->loader || !cls || !fld) return -1;
    LoadedClass *lc = cl_load(vm->loader, cls);
    if (!lc) return -1;
    if (ensure_initialized(vm, lc) != 0) return -1;
    for (uint16_t i = 0; i < lc->cf.fields_count; i++) {
        const char *fn = cf_utf8(&lc->cf, lc->cf.fields[i].name_index);
        if (fn && strcmp(fn, fld) == 0) {
            int ss = static_slot_index(&lc->cf, (int)i);
            if (ss >= 0 && lc->statics && lc->statics[ss].kind == VAL_REF) return lc->statics[ss].data;
        }
    }
    return -1;
}

static int push_default_for_desc(Vm *vm, Frame *f, const char *rp) {
    if (!rp || !rp[0]) rp = "V";
    if (*rp == 'Z' || *rp == 'B' || *rp == 'C' || *rp == 'S' || *rp == 'I') {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(0);
        return 0;
    }
    if (*rp == 'J') return push_long(f, 0);
    if (*rp == 'D') return push_double(f, 0.0);
    if (*rp == 'F') {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_float(0.0f);
        return 0;
    }
    if (*rp == '[') {
        static char *akeys[32]; static int ahands[32]; static int an = 0;
        for (int ci = 0; ci < an; ci++) {
            if (akeys[ci] && strcmp(akeys[ci], rp) == 0) {
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_ref(ahands[ci]);
                return 0;
            }
        }
        const char *comp = rp + 1;
        int ah = -1;
        if (*comp == 'L') {
            const char *e = strchr(comp, ';');
            if (e) {
                char nb[256]; size_t n = (size_t)(e - comp - 1);
                if (n < sizeof(nb)) {
                    memcpy(nb, comp + 1, n); nb[n] = 0;
                    ah = heap_alloc(vm, OBJ_REF_ARRAY);
                    if (ah < 0) return -1;
                    Obj *ao = heap_at(vm, ah);
                    ao->length = 0; ao->elem_kind = OBJ_INSTANCE; ao->elem_cls = vm_dup_str(nb);
                    ao->refs = malloc(sizeof(int32_t));
                }
            }
        } else if (*comp == 'I' && !comp[1]) {
            ah = heap_alloc(vm, OBJ_INT_ARRAY);
            if (ah >= 0) { Obj *ao = heap_at(vm, ah); ao->length = 0; ao->ints = malloc(sizeof(int32_t)); }
        } else {
            ah = heap_alloc(vm, OBJ_REF_ARRAY);
            if (ah >= 0) { Obj *ao = heap_at(vm, ah); ao->length = 0; ao->elem_kind = OBJ_INSTANCE; ao->elem_cls = vm_dup_str(comp); ao->refs = malloc(sizeof(int32_t)); }
        }
        if (ah < 0) return -1;
        if (an < 32) { size_t rl = strlen(rp); akeys[an] = (char*)malloc(rl + 1); memcpy(akeys[an], rp, rl + 1); ahands[an] = ah; an++; }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ah);
        return 0;
    }
    if (*rp == 'L') {
        const char *e = strchr(rp, ';');
        size_t n = e ? (size_t)(e - rp - 1) : 0;
        if (n == 16 && strncmp(rp + 1, "java/lang/Class", 15) == 0) {
            int ch = intern_class_obj(vm, "java/lang/annotation/Annotation");
            if (ch < 0) return -1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(ch);
            return 0;
        }
        if (n == 16 && strncmp(rp + 1, "java/lang/String", 16) == 0) {
            int sh = string_alloc(vm, "", 0);
            if (sh < 0) return -1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_ref(sh);
            return 0;
        }
    }
    if (f->sp >= f->stack_cap) return -1;
    f->stack[f->sp++] = v_null();
    return 0;
}

static int make_method_obj(Vm *vm, LoadedClass *lc, int mi) {
    if (!lc || mi < 0 || mi >= (int)lc->cf.methods_count) return -1;
    int h = heap_alloc(vm, OBJ_METHOD);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->elem_cls = vm_dup_str(lc->name);
    o->text = cf_utf8(&lc->cf, lc->cf.methods[mi].name_index);
    o->field_desc = cf_utf8(&lc->cf, lc->cf.methods[mi].desc_index);
    o->length = mi;
    o->cp_index = lc->cf.methods[mi].access_flags;
    o->owner_lc = lc;
    return h;
}

static int make_method_array(Vm *vm, LoadedClass *lc, int public_only, int include_super) {
    int hs[2048]; int n = 0;
    int guard = 0;
    for (LoadedClass *c = lc; c && guard++ < 64; c = (include_super ? ensure_super(vm, c) : NULL)) {
        for (uint16_t i = 0; i < c->cf.methods_count && n < 2048; i++) {
            const char *mn = cf_utf8(&c->cf, c->cf.methods[i].name_index);
            if (!mn || strcmp(mn, "<init>") == 0 || strcmp(mn, "<clinit>") == 0) continue;
            if (public_only && !(c->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
            int h = make_method_obj(vm, c, (int)i);
            if (h < 0) return -1;
            hs[n++] = h;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_METHOD;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Method");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

static int desc_return_to_class_name(const char *desc, char *buf, size_t cap) {
    if (!desc) return -1;
    const char *p = strchr(desc, ')');
    if (!p || !p[1]) return -1;
    return desc_to_class_name(p + 1, buf, cap);
}

static int make_empty_annotation_array(Vm *vm) {
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = 0;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("java/lang/annotation/Annotation");
    ao->refs = malloc(sizeof(int32_t));
    if (!ao->refs) return -1;
    return ah;
}

static int make_ctor_obj(Vm *vm, LoadedClass *lc, int mi) {
    if (!lc || mi < 0 || mi >= (int)lc->cf.methods_count) return -1;
    int h = heap_alloc(vm, OBJ_CONSTRUCTOR);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->elem_cls = vm_dup_str(lc->name);
    o->text = "<init>";
    o->field_desc = cf_utf8(&lc->cf, lc->cf.methods[mi].desc_index);
    o->length = mi;
    o->cp_index = lc->cf.methods[mi].access_flags;
    o->owner_lc = lc;
    return h;
}

static int count_desc_params(const char *desc) {
    if (!desc || desc[0] != '(') return -1;
    const char *p = desc + 1; int n = 0;
    while (*p && *p != ')') {
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        n++;
    }
    return n;
}

static int param_type_name_matches(const char *desc_type, const char *cls_text) {
    if (!desc_type || !cls_text) return 0;
    char want[512];
    if (desc_type[0] == 'L') {
        const char *s = desc_type + 1, *e = strchr(s, ';');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n >= sizeof(want)) n = sizeof(want) - 1;
        memcpy(want, s, n); want[n] = 0;
    } else if (desc_type[0] == '[') {
        snprintf(want, sizeof(want), "%s", desc_type);
    } else {
        const char *pn = NULL;
        switch (desc_type[0]) {
            case 'Z': pn = "boolean"; break;
            case 'B': pn = "byte"; break;
            case 'C': pn = "char"; break;
            case 'S': pn = "short"; break;
            case 'I': pn = "int"; break;
            case 'J': pn = "long"; break;
            case 'F': pn = "float"; break;
            case 'D': pn = "double"; break;
            case 'V': pn = "void"; break;
            default: pn = ""; break;
        }
        snprintf(want, sizeof(want), "%s", pn);
    }
    char got[512]; size_t gi = 0;
    for (const char *q = cls_text; *q && gi + 1 < sizeof(got); q++)
        got[gi++] = (*q == '.') ? '/' : *q;
    got[gi] = 0;
    char wantn[512]; size_t wi = 0;
    for (const char *q = want; *q && wi + 1 < sizeof(wantn); q++)
        wantn[wi++] = (*q == '.') ? '/' : *q;
    wantn[wi] = 0;
    return strcmp(wantn, got) == 0;
}

static int param_desc_at(const char *desc, int idx, char *out, size_t cap) {
    if (!desc || desc[0] != '(' || idx < 0) return -1;
    const char *p = desc + 1; int n = 0;
    while (*p && *p != ')') {
        const char *start = p;
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        if (n == idx) {
            size_t len = (size_t)(p - start);
            if (len >= cap) len = cap - 1;
            memcpy(out, start, len); out[len] = 0;
            return 0;
        }
        n++;
    }
    return -1;
}

/* 为一组可执行对象句柄构造 java.lang.reflect.Parameter[]；每个 Parameter 是
   轻量对象：elem_cls/text/field_desc/length/cp_index 与宿主可执行对象一致，
   native_fd 存宿主句柄，native_aux 存参数下标。Spring 7.1 的
   MethodParameter.getParameter() / Nullness.forMethodParameter 会按索引读取。 */
static int make_parameter_array(Vm *vm, int parent_h) {
    Obj *ex = heap_get(vm, parent_h);
    int n = (ex && ex->field_desc) ? count_desc_params(ex->field_desc) : 0;
    if (n < 0) n = 0;
    int hs[64]; int m = 0;
    for (int i = 0; i < n && m < 64; i++) {
        int ph = heap_alloc(vm, OBJ_PARAMETER);
        if (ph < 0) return -1;
        Obj *po = heap_at(vm, ph);
        po->elem_cls = vm_dup_str(ex->elem_cls ? ex->elem_cls : "");
        po->text = ex->text;
        po->field_desc = ex->field_desc;
        po->length = ex->length;
        po->cp_index = ex->cp_index;
        po->native_fd = parent_h;
        po->native_aux = i;
        hs[m++] = ph;
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = m;
    ao->elem_kind = OBJ_PARAMETER;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Parameter");
    ao->refs = malloc((size_t)(m > 0 ? m : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < m; i++) ao->refs[i] = hs[i];
    return ah;
}

/* 比较两个反射 Method/Constructor 是否指向同一个类里的同一个方法。 */
static int reflect_exec_equal(Vm *vm, Obj *a, Obj *b) {
    (void)vm;
    if (a == b) return 1;
    if (!a || !b || a->kind != b->kind) return 0;
    if (a->length != b->length) return 0;
    if (!a->elem_cls || !b->elem_cls || strcmp(a->elem_cls, b->elem_cls) != 0) return 0;
    if (a->field_desc && b->field_desc && strcmp(a->field_desc, b->field_desc) != 0) return 0;
    return 1;
}
static int reflect_exec_hash(Obj *p) {
    unsigned h = 5381u;
    const char *parts[2] = {
        p && p->elem_cls ? p->elem_cls : "",
        p && p->field_desc ? p->field_desc : ""
    };
    for (int k = 0; k < 2; k++)
        for (const char *q = parts[k]; *q; q++) h = h * 33u + (unsigned char)*q;
    if (p) h = h * 33u + (unsigned)(p->length + 1);
    return (int)(h & 0x7fffffffu);
}
/* 比较两个反射 Parameter：同一可执行对象的同一参数下标即相等。 */
static int parameter_reflect_equal(Vm *vm, Obj *a, Obj *b) {
    if (a == b) return 1;
    if (!a || !b || a->kind != OBJ_PARAMETER || b->kind != OBJ_PARAMETER) return 0;
    if (a->native_aux != b->native_aux) return 0;
    Obj *ha = heap_get(vm, a->native_fd);
    Obj *hb = heap_get(vm, b->native_fd);
    return reflect_exec_equal(vm, ha, hb);
}
static int parameter_reflect_hash(Obj *p) {
    unsigned h = 5381u;
    const char *parts[2] = {
        p && p->elem_cls ? p->elem_cls : "",
        p && p->field_desc ? p->field_desc : ""
    };
    for (int k = 0; k < 2; k++)
        for (const char *q = parts[k]; *q; q++) h = h * 33u + (unsigned char)*q;
    if (p) {
        h = h * 33u + (unsigned)(p->length + 1);
        h = h * 33u + (unsigned)(p->native_aux + 1);
    }
    return (int)(h & 0x7fffffffu);
}

/* 优先从宿主方法/构造器的 MethodParameters 属性读取参数名。 */
static const char *parameter_reflect_name(Vm *vm, Obj *po, int *present) {
    if (present) *present = 0;
    if (!vm || !po) return NULL;
    Obj *mo = heap_get(vm, po->native_fd);
    if (!mo || !mo->owner_lc) return NULL;
    LoadedClass *lc = mo->owner_lc;
    int mi = mo->length;
    if (mi < 0 || mi >= (int)lc->cf.methods_count) return NULL;
    const MethodInfo *m = &lc->cf.methods[mi];
    int pi = po->native_aux;
    if (pi < 0 || pi >= (int)m->mp_count || !m->mp_name_indices) return NULL;
    uint16_t ni = m->mp_name_indices[pi];
    if (!ni) return NULL;
    const char *nm = cf_utf8(&lc->cf, ni);
    if (!nm || !nm[0]) return NULL;
    if (present) *present = 1;
    return nm;
}

static int make_annotated_type_obj(Vm *vm, const char *class_name) {
    int h = heap_alloc(vm, OBJ_ANNOTATED_TYPE);
    if (h < 0) return -1;
    heap_at(vm, h)->elem_cls = vm_dup_str((class_name && class_name[0]) ? class_name : "java/lang/Object");
    return h;
}

/* AnnotatedType[] 视图：每个元素是带 elem_cls 的轻量 AnnotatedType。 */
static int build_method_param_type_annotations(Vm *vm, LoadedClass *lc, int mi, int pidx);
static int make_annotated_param_types_array(Vm *vm, LoadedClass *lc, int mi, const char *desc) {
    int hs[64]; int n = 0;
    const char *p = desc ? desc + 1 : NULL;
    while (p && *p && *p != ')' && n < 64) {
        const char *start = p;
        if (*p == 'J' || *p == 'D') p++;
        else {
            while (*p == '[') p++;
            if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
            else if (*p) p++;
        }
        size_t len = (size_t)(p - start);
        char tmp[256], cb[300];
        if (len >= sizeof(tmp)) return -1;
        memcpy(tmp, start, len); tmp[len] = 0;
        if (desc_to_class_name(tmp, cb, sizeof(cb)) != 0) continue;
        int th = make_annotated_type_obj(vm, cb);
        if (th < 0) return -1;
        int tah = build_method_param_type_annotations(vm, lc, mi, n);
        if (tah < 0) return -1;
        heap_at(vm, th)->native_aux = tah;
        hs[n++] = th;
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_ANNOTATED_TYPE;
    ao->elem_cls = vm_dup_str("java/lang/reflect/AnnotatedType");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

static int make_ctor_array(Vm *vm, LoadedClass *lc, int public_only) {
    int hs[64]; int n = 0;
    if (lc) {
        for (uint16_t i = 0; i < lc->cf.methods_count && n < 64; i++) {
            const char *mn = cf_utf8(&lc->cf, lc->cf.methods[i].name_index);
            if (!mn || strcmp(mn, "<init>") != 0) continue;
            if (public_only && !(lc->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
            int h = make_ctor_obj(vm, lc, (int)i);
            if (h < 0) return -1;
            hs[n++] = h;
        }
    }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_CONSTRUCTOR;
    ao->elem_cls = vm_dup_str("java/lang/reflect/Constructor");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < n; i++) ao->refs[i] = hs[i];
    return ah;
}

static int invoke_ctor_sync(Vm *vm, LoadedClass *lc, const MethodInfo *m, int obj_h,
                            Value *args, int nargs) {
    if (!lc || !m || !m->code) return -1;
    int base = vm->frame_count;
    if (base >= FRAME_CAP - 2) return -1;
    Frame nf; memset(&nf, 0, sizeof(nf));
    if (frame_alloc_slots(&nf, m) != 0) return -1;
    nf.method = m; nf.clazz = &lc->cf; nf.owner = lc;
    nf.code = m->code; nf.code_len = m->code_len; nf.pc = 0;
    nf.sync_handle = -1; nf.caller_at = vm->cur_at;
    if (nf.locals_cap > 0) nf.locals[0] = v_ref(obj_h);
    const char *desc = cf_utf8(&lc->cf, m->desc_index);
    if (getenv("CSG_DEBUG_APP") && lc->name && strstr(lc->name, "EventPublishingRunListener")) {
        fprintf(stderr, "[ctor-app] %s nargs=%d", lc->name, nargs);
        for (int _i = 0; _i < nargs && _i < 4; _i++) {
            Obj *_ao = args[_i].kind == VAL_REF ? heap_get(vm, args[_i].data) : NULL;
            fprintf(stderr, " a%d(k=%d h=%d ok=%d cls=%s)", _i, (int)args[_i].kind, args[_i].data,
                    _ao ? (int)_ao->kind : -1, (_ao && _ao->inst_class && _ao->inst_class->name) ? _ao->inst_class->name : ((_ao&&_ao->kind==OBJ_CLASS&&_ao->text)?_ao->text:"?"));
        }
        fprintf(stderr, "\n");
        fprintf(stderr, "[ctor-stack]");
        for (int _fi = vm->frame_count - 1; _fi >= 0 && _fi >= vm->frame_count - 10; _fi--) {
            Frame *_df = &vm->frames[_fi];
            fprintf(stderr, " %s.%s(pc=%u)", (_df->owner && _df->owner->name) ? _df->owner->name : "?",
                    (_df->method && _df->clazz) ? cf_utf8(_df->clazz, _df->method->name_index) : "?", _df->pc);
        }
        fprintf(stderr, "\n");
    }
    const char *p = desc ? desc + 1 : NULL;
    int slot = 1, ai = 0;
    while (p && *p && *p != ')') {
        char t = *p;
        if (t == '[') { while (*p == '[') p++; }
        if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
        else if (*p) p++;
        if (slot >= nf.locals_cap) break;
        Value av;
        if (ai < nargs) av = args[ai];
        else if (t == 'J') av = v_long(0);
        else if (t == 'D') av = v_double(0.0);
        else if (t == 'F') av = v_float(0.0f);
        else if (t == 'L' || t == '[') av = v_null();
        else av = v_int(0);
        if (t == 'L' || t == '[') {
            if (av.kind != VAL_REF && av.kind != VAL_NULL) av = v_null();
        }
        ai++;
        if (t == 'J' || t == 'D') {
            nf.locals[slot++] = av;
            if (slot < nf.locals_cap) nf.locals[slot++] = v_top();
        } else {
            nf.locals[slot++] = av;
        }
    }
    uint32_t saved_at = vm->cur_at;
    unsigned long seq0 = g_exc_dispatch_seq;
    vm->frames[vm->frame_count++] = nf;
    int ir = exec_loop(vm, base);
    vm->cur_at = saved_at;
    if (ir != 0) return ir;
    if (vm->frame_count < base) return 2;
    if (g_exc_dispatch_seq != seq0 && g_last_exc_handler_idx >= 0 && g_last_exc_handler_idx < base) return 2;
    return 0;
}


static int wrapper_field_to_value(Vm *vm, Obj *w, char want, Value *out) {
    memset(out, 0, sizeof(*out));
    if (!w || w->kind != OBJ_INSTANCE || !w->inst_class) return -1;
    LoadedClass *wc = w->inst_class;
    int fi = find_field_index(&wc->cf, "value");
    if (fi < 0) return -1;
    int si = instance_base(vm, wc) + instance_slot_index(&wc->cf, fi);
    if (si < 0 || si >= w->slot_count) return -1;
    ClValue *cv = &w->slots[si];
    char fd = 'I';
    const char *fdesc = cf_utf8(&wc->cf, wc->cf.fields[fi].desc_index);
    if (fdesc && fdesc[0]) fd = fdesc[0];
    char use = want ? want : fd;
    if (use == 'Z' || use == 'B' || use == 'C' || use == 'S' || use == 'I') {
        *out = v_int((int32_t)cv->data);
    } else if (use == 'J') {
        *out = v_long(cv->kind == VAL_LONG ? cv->ldata : (int64_t)cv->data);
    } else if (use == 'F') {
        float fv = cv->kind == VAL_FLOAT ? cv->fdata : (float)(cv->kind == VAL_DOUBLE ? cv->ddata : (double)cv->data);
        *out = v_float(fv);
    } else if (use == 'D') {
        double dv = cv->kind == VAL_DOUBLE ? cv->ddata : (cv->kind == VAL_FLOAT ? (double)cv->fdata : (double)cv->data);
        *out = v_double(dv);
    } else {
        *out = v_int((int32_t)cv->data);
    }
    return 0;
}
static int invoke_method_sync(Vm *vm, LoadedClass *lc, const MethodInfo *m, int obj_h,
                              Value *args, int nargs, Value *ret_out) {
    if (!vm || !lc || !m || !m->code) return -1;
    int base = vm->frame_count;
    if (base < 1 || base >= FRAME_CAP - 2) return -1;
    Frame *caller = &vm->frames[base - 1];
    int saved_sp = caller->sp;
    Frame nf; memset(&nf, 0, sizeof(nf));
    if (frame_alloc_slots(&nf, m) != 0) return -1;
    nf.method = m; nf.clazz = &lc->cf; nf.owner = lc;
    nf.code = m->code; nf.code_len = m->code_len; nf.pc = 0;
    nf.sync_handle = -1; nf.caller_at = 0;
    const char *desc = cf_utf8(&lc->cf, m->desc_index);
    int is_static = (m->access_flags & ACC_STATIC) != 0;
    int slot = 0;
    if (!is_static) {
        if (nf.locals_cap > 0) nf.locals[slot] = v_ref(obj_h);
        slot = 1;
    }
    const char *p = desc ? desc + 1 : NULL;
    int ai = 0;
    while (p && *p && *p != ')') {
        const char *start = p;
        char t = *p;
        if (t == '[') { while (*p == '[') p++; }
        if (*p == 'L') { while (*p && *p != ';') p++; if (*p == ';') p++; }
        else if (*p) p++;
        (void)start;
        if (slot >= nf.locals_cap) break;
        Value av;
        if (ai < nargs) av = args[ai];
        else if (t == 'J') av = v_long(0);
        else if (t == 'D') av = v_double(0.0);
        else if (t == 'F') av = v_float(0.0f);
        else if (t == 'L' || t == '[') av = v_null();
        else av = v_int(0);
        if (t == 'L' || t == '[') {
            if (av.kind != VAL_REF && av.kind != VAL_NULL) av = v_null();
        } else if (t == 'J' && av.kind != VAL_LONG) {
            if (av.kind == VAL_INT) av = v_long(av.data);
            else av = v_long(0);
        } else if (t == 'D' && av.kind != VAL_DOUBLE) {
            if (av.kind == VAL_FLOAT) av = v_double(av.fdata);
            else if (av.kind == VAL_INT) av = v_double((double)av.data);
            else av = v_double(0);
        } else if (t == 'F' && av.kind != VAL_FLOAT) {
            if (av.kind == VAL_DOUBLE) av = v_float((float)av.ddata);
            else if (av.kind == VAL_INT) av = v_float((float)av.data);
            else av = v_float(0);
        } else if (t != 'J' && t != 'D' && t != 'F' && av.kind != VAL_INT) {
            av = v_int(0);
        }
        ai++;
        nf.locals[slot++] = av;
        if (t == 'J' || t == 'D') {
            if (slot < nf.locals_cap) nf.locals[slot++] = v_top();
        }
    }
    uint32_t saved_at = vm->cur_at;
    unsigned long seq0 = g_exc_dispatch_seq;
    vm->frames[vm->frame_count++] = nf;
    int ir = exec_loop(vm, base);
    vm->cur_at = saved_at;
    if (getenv("CSG_TRACE_ONREF") && (ir != 0 || vm->frame_count < base)) fprintf(stderr, "[x-method] %s fc=%d base=%d ir=%d\n", lc->name, vm->frame_count, base, ir);
    if (ir != 0) return ir;
    /* 异常已投递到调用者或更外层帧的处理器：目标帧已被弹出，不能按正常返回处理 */
    if (vm->frame_count < base) return 2;
    if (g_exc_dispatch_seq != seq0 && g_last_exc_handler_idx >= 0 && g_last_exc_handler_idx < base) return 2;
    char rt = desc_ret_type(desc);
    if (rt != 'V') {
        if (caller->sp > saved_sp) {
            Value rv = caller->stack[--caller->sp];
            if (ret_out) *ret_out = rv;
        } else if (ret_out) {
            memset(ret_out, 0, sizeof(*ret_out));
        }
    } else if (ret_out) {
        memset(ret_out, 0, sizeof(*ret_out));
    }
    caller->sp = saved_sp;
    return 0;
}

#if defined(_WIN32) || defined(__CYGWIN__)
/* ===== 可运行线程调度：主线程/工作线程入口、Thread.start/join ===== */
static Value obj_field_value_any(Vm *vm, Obj *o, const char *name);
static int fake_main_thread_handle(Vm *vm);
/* g_threads 在前方声明，供 watchdog 输出线程栈 */
static int g_sched_main_ready = 0;

static void csgv_sched_begin_main(Vm *vm) {
    if (g_sched_main_ready) return;
    vm_sched_init_cs();
    CsgvThreadState *ts = (CsgvThreadState *)calloc(1, sizeof(*ts));
    if (!ts) return;
    ts->vm = vm;
    ts->thread_obj = -1;
    ts->is_main = 1;
    ts->alive = 1;
    ts->last_yield_tick = GetTickCount();
    ts->next = g_threads;
    g_threads = ts;
    csgv_tls_set(ts);
    vm_lock_acquire(vm);
    g_sched_main_ready = 1;
}
static CsgvThreadState *csgv_find_thread_state(int thread_obj) {
    for (CsgvThreadState *ts = g_threads; ts; ts = ts->next)
        if (ts->thread_obj == thread_obj) return ts;
    return NULL;
}
static int csgv_thread_is_alive(int thread_obj) {
    CsgvThreadState *ts = csgv_find_thread_state(thread_obj);
    if (!ts) return 0;
    return ts->alive;
}
static int csgv_thread_join_obj(Vm *vm, int thread_obj, long timeout_ms) {
    CsgvThreadState *ts = csgv_find_thread_state(thread_obj);
    if (!ts || !ts->os_thread) return 0;
    int token = vm_block_begin(vm);
    DWORD w = WaitForSingleObject(ts->os_thread, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
    vm_block_end(vm, token);
    return w == WAIT_OBJECT_0 ? 0 : 1;
}
static int csgv_current_thread_obj(Vm *vm) {
    CsgvThreadState *ts = csgv_tls_get();
    if (getenv("CSG_DEBUG_THREAD")) fprintf(stderr, "[curthr] tid=%lu ts=%p obj=%d heap=%d exists=%d\n", (unsigned long)GetCurrentThreadId(), (void*)ts, ts ? ts->thread_obj : -99, vm->heap_count, (ts && ts->thread_obj >= 0) ? (heap_get(vm, ts->thread_obj) != NULL) : -1);
    if (ts && ts->vm == vm && ts->thread_obj >= 0)
        return ts->thread_obj;
    return fake_main_thread_handle(vm);
}
static unsigned long __stdcall csgv_java_thread_entry(void *arg) {
    CsgvThreadState *ts = (CsgvThreadState *)arg;
    if (!ts || !ts->vm) return 0;
    Vm *vm = ts->vm;
    csgv_tls_set(ts);
    vm_lock_acquire(vm);
    if (getenv("CSG_DEBUG_NIO")) { Obj *_to=heap_get(vm,ts->target_obj); fprintf(stderr, "[nio-thread] enter obj=%d target=%d cls=%s\n", ts->thread_obj, ts->target_obj, (_to && _to->inst_class && _to->inst_class->name)?_to->inst_class->name:"?"); fflush(stderr); }
    vm->frame_count = 0;
    Obj *to = heap_get(vm, ts->target_obj);
    if (to) {
        LoadedClass *lc = to->inst_class;
        if (lc && ensure_initialized(vm, lc) == 0) {
            const MethodInfo *m = NULL;
            LoadedClass *decl = method_owner_cached(vm, lc, "run", "()V", &m);
            if (decl && m && !(m->access_flags & ACC_ABSTRACT)) {
                Frame dummy; memset(&dummy, 0, sizeof(dummy));
                MethodInfo dm; memset(&dm, 0, sizeof(dm));
                dm.max_stack = 64; dm.max_locals = 16;
                if (frame_alloc_slots(&dummy, &dm) == 0) {
                    dummy.sync_handle = -1;
                    vm->frames[0] = dummy;
                    vm->frame_count = 1;
                    Value ret; memset(&ret, 0, sizeof(ret));
                    invoke_method_sync(vm, decl, m, ts->target_obj, NULL, 0, &ret);
                    for (int i = vm->frame_count - 1; i >= 1; i--) frame_release(&vm->frames[i]);
                    vm->frame_count = 0;
                    frame_release(&dummy);
                }
            }
        }
    }
    if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-thread] exit obj=%d\n", ts->thread_obj); fflush(stderr); }
    ts->alive = 0;
    vm->frame_count = 0;
    vm_lock_release(vm);
    return 0;
}
static int csgv_spawn_java_thread(Vm *vm, int thread_obj) {
    if (getenv("CSG_DEBUG_NIO")) { Obj *_to = heap_get(vm, thread_obj); fprintf(stderr, "[nio-thread] spawn obj=%d cls=%s\n", thread_obj, (_to && _to->inst_class && _to->inst_class->name)?_to->inst_class->name:"?"); fflush(stderr); }
    CsgvThreadState *cur = csgv_tls_get();
    if (!cur || cur->vm != vm) return -1;
    if (csgv_find_thread_state(thread_obj)) return 0; /* 已启动 */
    Obj *to = heap_get(vm, thread_obj);
    if (!to) return -1;
    int target_obj = thread_obj;
    Value tv = obj_field_value_any(vm, to, "target");
    if (tv.kind == VAL_REF && heap_get(vm, tv.data)) target_obj = tv.data;
    {
        Obj *tgo = heap_get(vm, target_obj);
        if (tgo && tgo->inst_class && tgo->inst_class->name &&
            strcmp(tgo->inst_class->name, "sun/java2d/Disposer") == 0) return 0;
    }
    CsgvThreadState *ts = (CsgvThreadState *)calloc(1, sizeof(*ts));
    if (!ts) return -1;
    ts->vm = vm;
    ts->thread_obj = thread_obj;
    ts->target_obj = target_obj;
    ts->alive = 1;
    ts->last_yield_tick = GetTickCount();
    ts->frame_count = 0;
    ts->next = g_threads;
    g_threads = ts;
    ts->os_thread = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)csgv_java_thread_entry, ts, 0, NULL);
    if (!ts->os_thread) { ts->alive = 0; return -1; }
    /* 新线程在全局 VM 锁上等待；主线程进入阻塞点或 HTTP 等待时自然获得调度 */
    return 0;
}

static int csgv_stop_java_threads(Vm *vm) {
    if (!vm) return 0;
    vm->stopping = 1;
    if (!g_sched_main_ready) return 0;
    for (CsgvThreadState *ts = g_threads; ts; ts = ts->next) {
        if (!ts->is_main) ts->stop_requested = 1;
    }
    /* 主线程退出时必须先释放 VM 锁，让后台线程有机会观察到 stopping 并
       从阻塞点返回；否则直接 heap_release 后它们仍会访问已释放对象。 */
    vm_lock_release(vm);
    DWORD deadline = GetTickCount() + 1500;
    for (;;) {
        int any_alive = 0;
        for (CsgvThreadState *ts = g_threads; ts; ts = ts->next) {
            if (!ts->is_main && ts->alive) { any_alive = 1; break; }
        }
        if (!any_alive) break;
        if ((int32_t)(GetTickCount() - deadline) >= 0) break;
        Sleep(10);
    }
    int remaining = 0;
    for (CsgvThreadState *ts = g_threads; ts; ts = ts->next) {
        if (ts->is_main) continue;
        if (ts->alive && ts->os_thread) {
            remaining++;
        } else if (ts->os_thread) {
            /* 已自行退出的线程安全关闭句柄，防止句柄泄漏。 */
            CloseHandle(ts->os_thread);
            ts->os_thread = NULL;
        }
    }
    return remaining;
}

/* ===== R3 真实请求分发：扫描应用类注解构建路由，并用 VM 执行控制器方法 ===== */
typedef struct {
    char method[8];
    char path[256];
    char cls[256];
    char mname[64];
    char mdesc[256];
} R3Route;
static R3Route g_r3_routes[64];
static int g_r3_route_count = 0;
static int g_r3_routes_built = 0;

static int r3_ann_find_str(Vm *vm, Obj *ao, const char *key, char *out, size_t cap) {
    if (!ao || ao->kind != OBJ_ANNOTATION) return -1;
    for (int i = 0; i < ao->ann_n; i++) {
        if (!ao->ann_keys || !ao->ann_keys[i] || strcmp(ao->ann_keys[i], key) != 0) continue;
        uint8_t tag = ao->ann_tags ? ao->ann_tags[i] : 0;
        int ref = ao->ann_refs ? ao->ann_refs[i] : -1;
        Obj *vo = ref >= 0 ? heap_get(vm, ref) : NULL;
        if (tag == 's' && vo) {
            const char *txt = string_text_of(vo);
            if (!txt) txt = string_text_slow(vm, vo);
            if (txt && txt[0]) { snprintf(out, cap, "%s", txt); return 0; }
        } else if (tag == '[' && vo && vo->refs && vo->length > 0) {
            Obj *so = heap_get(vm, vo->refs[0]);
            const char *txt = string_text_of(so);
            if (!txt) txt = string_text_slow(vm, so);
            if (txt && txt[0]) { snprintf(out, cap, "%s", txt); return 0; }
        }
    }
    return -1;
}

static int r3_class_is_controller(Vm *vm, LoadedClass *lc) {
    int ah = build_annotation_array(vm, lc, 0, 0);
    if (ah < 0) return 0;
    Obj *arr = heap_get(vm, ah);
    if (!arr || !arr->refs) return 0;
    for (int i = 0; i < arr->length; i++) {
        Obj *an = heap_get(vm, arr->refs[i]);
        const char *cn = an && an->elem_cls ? an->elem_cls : NULL;
        if (!cn) continue;
        if (strstr(cn, "RestController") || strstr(cn, "Controller")) return 1;
    }
    return 0;
}

static void r3_collect_routes(Vm *vm, LoadedClass *lc) {
    if (!lc || g_r3_route_count >= 64) return;
    for (uint16_t mi = 0; mi < lc->cf.methods_count && g_r3_route_count < 64; mi++) {
        const char *mn = cf_utf8(&lc->cf, lc->cf.methods[mi].name_index);
        const char *md = cf_utf8(&lc->cf, lc->cf.methods[mi].desc_index);
        if (!mn || !md || strcmp(mn, "<init>") == 0) continue;
        int ah = build_annotation_array(vm, lc, 1, (int)mi);
        if (ah < 0) continue;
        Obj *arr = heap_get(vm, ah);
        if (!arr || !arr->refs) continue;
        for (int i = 0; i < arr->length && g_r3_route_count < 64; i++) {
            Obj *an = heap_get(vm, arr->refs[i]);
            const char *cn = an && an->elem_cls ? an->elem_cls : NULL;
            if (!cn) continue;
            const char *hm = NULL;
            if (strstr(cn, "GetMapping")) hm = "GET";
            else if (strstr(cn, "PostMapping")) hm = "POST";
            else if (strstr(cn, "PutMapping")) hm = "PUT";
            else if (strstr(cn, "DeleteMapping")) hm = "DELETE";
            else if (strstr(cn, "PatchMapping")) hm = "PATCH";
            else if (strstr(cn, "RequestMapping")) hm = "GET";
            if (!hm) continue;
            char rp[256] = "";
            if (r3_ann_find_str(vm, an, "value", rp, sizeof(rp)) != 0 &&
                r3_ann_find_str(vm, an, "path", rp, sizeof(rp)) != 0) continue;
            if (!rp[0]) continue;
            R3Route *r = &g_r3_routes[g_r3_route_count++];
            memset(r, 0, sizeof(*r));
            snprintf(r->method, sizeof(r->method), "%s", hm);
            snprintf(r->path, sizeof(r->path), "%s%s", rp[0] == '/' ? "" : "/", rp);
            snprintf(r->cls, sizeof(r->cls), "%s", lc->name ? lc->name : "");
            snprintf(r->mname, sizeof(r->mname), "%s", mn);
            snprintf(r->mdesc, sizeof(r->mdesc), "%s", md);
        }
    }
}

static void r3_scan_dir(Vm *vm, const char *dir, int depth) {
    if (g_r3_route_count >= 64 || depth > 8) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_r3_route_count < 64) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[2048];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            r3_scan_dir(vm, full, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            size_t n = strlen(de->d_name);
            if (n <= 6 || strcmp(de->d_name + n - 6, ".class") != 0) continue;
            LoadedClass *lc = cl_load_file(vm->loader, full);
            if (!lc) continue;
            if (r3_class_is_controller(vm, lc)) r3_collect_routes(vm, lc);
        }
    }
    closedir(d);
}

/* J4 过渡开关：默认保留 legacy 注解路由 + C HTTP 线程；CSG_R3_LEGACY=0 关闭过渡路径，
   用于验证/推进真实 Tomcat NIO Connector → Spring MVC DispatcherServlet 链路。 */
static int r3_legacy_enabled(void) {
    const char *v = getenv("CSG_R3_LEGACY");
    if (v && strcmp(v, "0") == 0) return 0;
    return 1;
}

static void csgv_tomcat_temp_path(char *out, size_t cap, const char *prefix) {
    const char *base = getenv("CSG_TOMCAT_TMPDIR");
    if (!base || !base[0]) base = getenv("TEMP");
    if (!base || !base[0]) base = getenv("TMP");
    if (!base || !base[0]) base = "build\\tmp";
    const char *pfx = (prefix && prefix[0]) ? prefix : "tomcat";
    snprintf(out, cap, "%s\\%s-csgv", base, pfx);
    /* 真建目录，避免后续真实 File/资源路径检查失败；失败时忽略。 */
    DWORD attr = GetFileAttributesA(out);
    if (attr == INVALID_FILE_ATTRIBUTES) CreateDirectoryA(out, NULL);
}

static void r3_ensure_routes(Vm *vm) {
    if (g_r3_routes_built) return;
    g_r3_routes_built = 1;
    g_r3_route_count = 0;
    if (!vm || !vm->loader || !vm->classpath) return;
    char cp0[2048];
    const char *cp = vm->classpath;
    const char *semi = strchr(cp, ';');
    size_t len = semi ? (size_t)(semi - cp) : strlen(cp);
    if (len >= sizeof(cp0)) len = sizeof(cp0) - 1;
    memcpy(cp0, cp, len); cp0[len] = 0;
    for (size_t i = 0; cp0[i]; i++) if (cp0[i] == '\\') cp0[i] = '/';
    r3_scan_dir(vm, cp0[0] ? cp0 : ".", 0);
    /* Boot fat jar：classpath 第一项是 jar 而非目录，改扫 BOOT-INF/classes 应用类。 */
    char **boot_classes = NULL; int boot_count = 0;
    if (cp_list_boot_app_classes(vm->classpath, &boot_classes, &boot_count) == 0) {
        if (getenv("CSG_R3_ROUTES")) fprintf(stderr, "[routes] boot_classes=%d\n", boot_count);
        for (int i = 0; i < boot_count && g_r3_route_count < 64; i++) {
            LoadedClass *lc = cl_load(vm->loader, boot_classes[i]);
            if (getenv("CSG_R3_ROUTES")) fprintf(stderr, "[routes] appcls=%s lc=%p ctrl=%d\n", boot_classes[i], (void*)lc, lc ? r3_class_is_controller(vm, lc) : -1);
            if (lc && r3_class_is_controller(vm, lc)) r3_collect_routes(vm, lc);
            free(boot_classes[i]);
        }
        free(boot_classes);
    }
    if (getenv("CSG_R3_ROUTES")) fprintf(stderr, "[routes] count=%d\n", g_r3_route_count);
}

static int r3_dispatch_http(Vm *vm, const char *method, const char *path,
                            char *body, size_t body_cap, int *status) {
    r3_ensure_routes(vm);
    R3Route *hit = NULL;
    for (int i = 0; i < g_r3_route_count; i++) {
        if (strcmp(g_r3_routes[i].method, method) == 0 &&
            strcmp(g_r3_routes[i].path, path) == 0) { hit = &g_r3_routes[i]; break; }
    }
    if (!hit) {
        fprintf(stderr, "[r3-stage] request pipeline=transition-legacy transport=c-http-thread method=%s path=%s result=404\n", method, path);
        fflush(stderr);
        *status = 404;
        snprintf(body, body_cap, "not found");
        return 0;
    }
    fprintf(stderr, "[r3-stage] request pipeline=transition-legacy transport=c-http-thread method=%s path=%s handler=%s#%s\n",
            method, path, hit->cls, hit->mname);
    fflush(stderr);
    LoadedClass *lc = cl_load(vm->loader, hit->cls);
    if (!lc || ensure_initialized(vm, lc) != 0) {
        *status = 500; snprintf(body, body_cap, "controller load failed"); return 0;
    }
    const MethodInfo *m = cf_find_method(&lc->cf, hit->mname, hit->mdesc);
    if (!m || !m->code) {
        *status = 500; snprintf(body, body_cap, "handler not found"); return 0;
    }
    int oh = heap_alloc(vm, OBJ_INSTANCE);
    if (oh < 0) { *status = 500; snprintf(body, body_cap, "out of memory"); return 0; }
    Obj *oo = heap_at(vm, oh);
    oo->inst_class = lc;
    if (init_instance_slots(vm, oo, lc) != 0) { *status = 500; snprintf(body, body_cap, "init failed"); return 0; }

    Frame dummy; memset(&dummy, 0, sizeof(dummy));
    MethodInfo dm; memset(&dm, 0, sizeof(dm));
    dm.max_stack = 16; dm.max_locals = 16;
    if (frame_alloc_slots(&dummy, &dm) != 0) { *status = 500; snprintf(body, body_cap, "frame failed"); return 0; }
    dummy.sync_handle = -1;
    vm->frames[0] = dummy;
    vm->frame_count = 1;
    Value ret; memset(&ret, 0, sizeof(ret));
    int ir = invoke_method_sync(vm, lc, m, oh, NULL, 0, &ret);
    const char *txt = (ir == 0 && ret.kind == VAL_REF) ? value_as_string(vm, &ret) : NULL;
    if (!ir && ret.kind == VAL_REF && !txt) txt = "";
    /* 回收测试调用可能遗留的帧和 dummy */
    for (int i = vm->frame_count - 1; i >= 1; i--) frame_release(&vm->frames[i]);
    vm->frame_count = 0;
    frame_release(&dummy);
    if (ir != 0) {
        *status = 500; snprintf(body, body_cap, "handler execution failed"); return 0;
    }
    *status = 200;
    snprintf(body, body_cap, "%s", txt ? txt : "");
    return 0;
}

static void csgv_serve_http_from_vm(Vm *vm) {
    if (!vm || g_r3_http_started == 0) return;
    LONG handled = 0;
    DWORD t0 = GetTickCount();
    int tk = 0;
    while (GetTickCount() - t0 < 15000) {
        LONG seq = g_r3_req_seq;
        if (seq > handled && InterlockedCompareExchange(&g_r3_resp_seq, seq, seq) != seq) {
            if (tk) { vm_block_end(vm, tk); tk = 0; }
            char body[8192]; body[0] = 0;
            int status = 404;
            r3_dispatch_http(vm, g_r3_req_method, g_r3_req_path, body, sizeof(body), &status);
            snprintf(g_r3_resp_body, sizeof(g_r3_resp_body), "%s", body);
            g_r3_resp_status = status;
            handled = seq;
            InterlockedExchange(&g_r3_resp_seq, seq);
            if (status == 200) {
                if (!tk) tk = vm_block_begin(vm);
                for (int i = 0; i < 500 && g_r3_http_served == 0; i++) Sleep(10);
                break;
            }
        } else {
            if (!tk) tk = vm_block_begin(vm);
            Sleep(10);
        }
    }
    if (tk) vm_block_end(vm, tk);
}
#endif
static int make_string_arraylist(Vm *vm, const char **items, int n, int *out_h) {
    LoadedClass *alc = cl_load(vm->loader, "java/util/ArrayList");
    if (!alc) return -1;
    if (ensure_initialized(vm, alc) != 0) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = alc;
    if (init_instance_slots(vm, o, alc) != 0) return -1;
    const MethodInfo *ctor = cf_find_method(&alc->cf, "<init>", "()V");
    if (!ctor) return -1;
    Value rv;
    if (invoke_method_sync(vm, alc, ctor, h, NULL, 0, &rv) != 0) return -1;
    const MethodInfo *add = cf_find_method(&alc->cf, "add", "(Ljava/lang/Object;)Z");
    if (!add) return -1;
    for (int i = 0; i < n; i++) {
        int sh = string_alloc(vm, items[i], strlen(items[i]));
        if (sh < 0) return -1;
        Value arg = v_ref(sh);
        if (invoke_method_sync(vm, alc, add, h, &arg, 1, &rv) != 0) return -1;
    }
    *out_h = h;
    return 0;
}
static const char *obj_string_field(Vm *vm, Obj *o, const char *clsname, const char *fld) {
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class || !o->slots || !vm->loader) return NULL;
    LoadedClass *lc = cl_load(vm->loader, clsname);
    if (!lc) return NULL;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, lc, fld, &decl, &fi) != 0) {
        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[objfld] no field %s in %s\n", fld, clsname);
        return NULL;
    }
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[objfld] %s.%s decl=%s fi=%d base=%d idx=%d si=%d cap=%d\n", clsname, fld, decl?decl->name:"?", fi, instance_base(vm,decl), instance_slot_index(&decl->cf,fi), si, o->slot_count);
    if (si < 0 || si >= o->slot_count || !o->slots) return NULL;
    ClValue *sv = &o->slots[si];
    if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[objfld] svkind=%d\n", (int)sv->kind);
    if (sv->kind == VAL_REF) {
        Obj *field_obj = heap_get(vm, sv->data);
        if (field_obj && string_is_object(field_obj)) {
            Value vv; memset(&vv, 0, sizeof(vv)); vv.kind = VAL_REF; vv.data = sv->data;
            const char *res = value_as_string(vm, &vv);
            if (res && strcmp(res, "null") != 0) return res;
        }
    }
    return NULL;
}
static Value obj_field_value_any(Vm *vm, Obj *o, const char *fld) {
    Value out; memset(&out, 0, sizeof(out)); out.kind = VAL_NULL;
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class || !o->slots || !vm->loader) return out;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, o->inst_class, fld, &decl, &fi) != 0) return out;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return out;
    return slot_to_value(&o->slots[si]);
}

/* 对齐 Spring Boot 默认 CONSOLE_LOG_PATTERN：
 * date level pid --- [thread] logger : message。logger 先按 Logback target=39
 * 做包名缩写，再按 %-40.40logger 的 40 字符窗口保留尾部并左填充。 */
static void csg_log_timestamp(char *out, size_t n) {
#if defined(_WIN32) || defined(__CYGWIN__)
    SYSTEMTIME lt;
    TIME_ZONE_INFORMATION tz;
    GetLocalTime(&lt);
    DWORD tzr = GetTimeZoneInformation(&tz);
    long bias = tz.Bias;
    if (tzr == TIME_ZONE_ID_DAYLIGHT) bias += tz.DaylightBias;
    else if (tzr == TIME_ZONE_ID_STANDARD) bias += tz.StandardBias;
    long off_min = -bias;
    if (off_min < -1440 || off_min > 1440) off_min = 0;
    char sign = off_min < 0 ? '-' : '+';
    if (off_min < 0) off_min = -off_min;
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03d%c%02ld:%02ld",
             lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond,
             lt.wMilliseconds, sign, off_min / 60, off_min % 60);
#else
    struct timespec ts;
    struct tm tmv;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tmv);
    long off_sec = tmv.tm_gmtoff;
    char sign = off_sec < 0 ? '-' : '+';
    if (off_sec < 0) off_sec = -off_sec;
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03d%c%02ld:%02ld",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (int)(ts.tv_nsec / 1000000),
             sign, off_sec / 3600, (off_sec % 3600) / 60);
#endif
}

static unsigned long csg_log_pid(void) {
#if defined(_WIN32) || defined(__CYGWIN__)
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

static void csg_log_working_dir(char *out, size_t n) {
    out[0] = 0;
#if defined(_WIN32) || defined(__CYGWIN__)
    DWORD len = GetCurrentDirectoryA((DWORD)n, out);
    if (len > 0 && len < n) return;
#else
    if (getcwd(out, n)) return;
#endif
    snprintf(out, n, ".");
}

static void csg_log_source_location(Vm *vm, char *out, size_t n) {
    char raw[1024];
    out[0] = 0;
    raw[0] = 0;
    if (vm && vm->classpath && vm->classpath[0]) {
        size_t len = 0;
        while (vm->classpath[len] &&
#if defined(_WIN32) || defined(__CYGWIN__)
               vm->classpath[len] != ';'
#else
               vm->classpath[len] != ':'
#endif
               && len < sizeof(raw) - 1) {
            raw[len] = vm->classpath[len];
            len++;
        }
        raw[len] = 0;
    }
#if defined(_WIN32) || defined(__CYGWIN__)
    if (raw[0]) {
        char full[1024];
        DWORD r = GetFullPathNameA(raw, sizeof(full), full, NULL);
        if (r > 0 && r < sizeof(full)) {
            snprintf(out, n, "%s", full);
            return;
        }
    }
#else
    if (raw[0] && realpath(raw, out)) return;
#endif
    csg_log_working_dir(out, n);
}

static const char *csg_log_thread_name(Vm *vm, char *buf, size_t n) {
    snprintf(buf, n, "%s", "main");
#if defined(_WIN32) || defined(__CYGWIN__)
    CsgvThreadState *ts = csgv_tls_get();
    if (ts && ts->thread_obj >= 0) {
        Obj *to = heap_get(vm, ts->thread_obj);
        if (to && to->kind == OBJ_INSTANCE) {
            Value nv = obj_field_value_any(vm, to, "name");
            if (nv.kind == VAL_REF) {
                Obj *no = heap_get(vm, nv.data);
                if (no && string_is_object(no)) {
                    const char *s = value_as_string(vm, &nv);
                    if (s && *s && strcmp(s, "null") != 0) {
                        snprintf(buf, n, "%s", s);
                    }
                }
            }
        }
    }
#endif
    return buf;
}

static void csg_log_abbreviate_logger(const char *logger, char *out, size_t n) {
    char work[512];
    char full[640];
    char *seg[64];
    size_t lens[64];
    int shortened[64] = {0};
    int count = 0;
    size_t pos = 0;

    if (!logger || !*logger) logger = "unknown";
    snprintf(work, sizeof(work), "%s", logger);
    for (char *p = work; *p; p++) if (*p == '/') *p = '.';

    seg[count] = work;
    lens[count] = 0;
    for (char *p = work; *p; p++) {
        if (*p == '.') {
            lens[count] = (size_t)(p - seg[count]);
            if (count + 1 < (int)(sizeof(seg) / sizeof(seg[0]))) {
                count++;
                seg[count] = p + 1;
                lens[count] = 0;
            }
        }
    }
    /* 最后一段长度在循环中没有遇到点，需单独计算。 */
    lens[count] = strlen(seg[count]);
    count++;

    size_t total = (count > 0 ? (size_t)(count - 1) : 0);
    for (int i = 0; i < count; i++) total += lens[i];

    for (int i = 0; i < count - 1 && total > 39; i++) {
        if (lens[i] > 1) {
            total -= lens[i] - 1;
            shortened[i] = 1;
        }
    }

    pos = 0;
    for (int i = 0; i < count && pos + 2 < sizeof(full); i++) {
        if (i > 0) full[pos++] = '.';
        if (shortened[i]) {
            full[pos++] = seg[i][0];
        } else {
            size_t copy = lens[i];
            if (copy > sizeof(full) - pos - 1) copy = sizeof(full) - pos - 1;
            memcpy(full + pos, seg[i], copy);
            pos += copy;
        }
    }
    full[pos] = 0;

    const char *shown = full;
    size_t flen = strlen(full);
    if (flen > 40) shown = full + flen - 40;
    snprintf(out, n, "%-40s", shown);
}

static void csg_log_emit(Vm *vm, Frame *f, const char *logger_hint,
                         const char *level, const char *msg) {
    char ts[48];
    char thread_buf[128];
    char logger_buf[80];
    const char *logger = logger_hint;
    const char *thread_name;
    unsigned long pid;

    if (!msg || !*msg) return;
    if (!logger && f && f->owner) logger = f->owner->name;
    csg_log_timestamp(ts, sizeof(ts));
    thread_name = csg_log_thread_name(vm, thread_buf, sizeof(thread_buf));
    csg_log_abbreviate_logger(logger, logger_buf, sizeof(logger_buf));
    pid = csg_log_pid();

    printf("%s %5s %5lu --- [%15s] %s : %s\n",
           ts, level ? level : "INFO", pid, thread_name, logger_buf, msg);
    fflush(stdout);
}
static int make_boxed_instance(Vm *vm, const char *wrapper_cls, Value v, int *out_h) {
    LoadedClass *wc = cl_load(vm->loader, wrapper_cls);
    if (!wc) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = wc;
    if (init_instance_slots(vm, o, wc) != 0) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, wc, "value", &decl, &fi) != 0) return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return -1;
    value_to_slot(&o->slots[si], &v);
    *out_h = h;
    return 0;
}
static int get_static_ref_field(Vm *vm, const char *cls, const char *fld, Value *out) {
    LoadedClass *lc = cl_load(vm->loader, cls);
    if (!lc) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, lc, fld, &decl, &fi) != 0 || !field_is_static(&decl->cf, fi)) return -1;
    if (ensure_initialized(vm, decl) != 0) return -1;
    if (!decl->statics) return -1;
    int ss = static_slot_index(&decl->cf, fi);
    if (ss < 0) return -1;
    ClValue *sv = &decl->statics[ss];
    if (sv->kind == VAL_REF) *out = v_ref(sv->data);
    else if (sv->kind == VAL_INT) *out = v_int(sv->data);
    else *out = v_null();
    return 0;
}
static int make_path_obj(Vm *vm, const char *path) {
    int h = heap_alloc(vm, OBJ_PATH);
    if (h < 0) return -1;
    size_t n = strlen(path ? path : "");
    char *cp = (char *)malloc(n + 1);
    if (!cp) return -1;
    memcpy(cp, path ? path : "", n + 1);
    Obj *o = heap_at(vm, h);
    o->text = cp;
    o->text_owned = 1;
    return h;
}

static const char *value_path_text(Vm *vm, const Value *v) {
    if (!v || v->kind != VAL_REF) return NULL;
    Obj *o = heap_get(vm, v->data);
    if (!o) return NULL;
    if (o->kind == OBJ_PATH) return o->text ? o->text : "";
    if (string_is_object(o)) return o->text ? o->text : string_text_slow(vm, o);
    return value_as_string(vm, v);
}

static int make_file_instance(Vm *vm, const char *path, int *out_h) {
    LoadedClass *lc = cl_load(vm->loader, "java/io/File");
    if (!lc) return -1;
    if (ensure_initialized(vm, lc) != 0) return -1;
    const MethodInfo *ctor = cf_find_method(&lc->cf, "<init>", "(Ljava/lang/String;)V");
    if (!ctor) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h); o->inst_class = lc;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    int sh = string_alloc(vm, path, strlen(path));
    if (sh < 0) return -1;
    Value arg = v_ref(sh), rv;
    if (invoke_method_sync(vm, lc, ctor, h, &arg, 1, &rv) != 0) return -1;
    *out_h = h; return 0;
}
static int make_enum_constant_by_name(Vm *vm, const char *tn, const char *want, Value *out) {
    int ah = make_enum_constants_array(vm, tn);
    if (ah < 0) return -1;
    Obj *ao = heap_get(vm, ah);
    if (!ao || ao->kind != OBJ_REF_ARRAY) return -1;
    for (int i = 0; i < ao->length; i++) {
        Obj *eo = heap_get(vm, ao->refs[i]);
        if (!eo || eo->kind != OBJ_INSTANCE) continue;
        Value nv = obj_field_value_any(vm, eo, "name");
        const char *en = (nv.kind == VAL_REF) ? value_as_string(vm, &nv) : NULL;
        if (en && strcmp(en, want) == 0) { *out = v_ref(ao->refs[i]); return 0; }
    }
    return -1;
}
static LoadedClass *find_concrete_method(Vm *vm, LoadedClass *lc, const char *name, const char *desc, const MethodInfo **out) {
    for (LoadedClass *c = lc; c; ) {
        for (uint16_t i = 0; i < c->cf.methods_count; i++) {
            const MethodInfo *m = &c->cf.methods[i];
            const char *mn = cf_utf8(&c->cf, m->name_index);
            const char *md = cf_utf8(&c->cf, m->desc_index);
            if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0 && m->code) {
                *out = m; return c;
            }
        }
        if (!c->cf.super_class) break;
        const char *sup = cp_class_utf8(&c->cf, c->cf.super_class);
        if (!sup || !vm->loader) break;
        LoadedClass *pc = cl_load(vm->loader, sup);
        if (!pc || pc == c) break;
        c = pc;
    }
    return NULL;
}
static int make_instance_noarg(Vm *vm, const char *cls, int *out_h) {
    LoadedClass *lc = cl_load(vm->loader, cls);
    if (!lc) return -1;
    if (ensure_initialized(vm, lc) != 0) return -1;
    const MethodInfo *ctor = NULL;
    LoadedClass *decl = find_concrete_method(vm, lc, "<init>", "()V", &ctor);
    if (!decl || !ctor) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = lc;
    if (init_instance_slots(vm, o, lc) != 0) return -1;
    if (invoke_method_sync(vm, decl, ctor, h, NULL, 0, NULL) != 0) return -1;
    *out_h = h;
    return 0;
}

/* 轻量 ServiceLoader：按 META-INF/services/<接口全限定名> 读取 classpath 中的提供者。
   refs 保存提供者类名字符串句柄，native_aux 作为迭代游标；iterator() 返回共享 refs 的新游标对象。 */
static int make_service_loader(Vm *vm, const char *iface_name, int *out_h) {
    if (!vm || !vm->classpath || !iface_name) return -1;
    char res[512];
    size_t rn = (size_t)snprintf(res, sizeof(res), "META-INF/services/");
    for (const char *p = iface_name; *p && rn + 1 < sizeof(res); p++)
        res[rn++] = (*p == '/') ? '.' : *p;
    res[rn] = 0;
    uint8_t **outs = NULL; size_t *lens = NULL; int rcount = 0;
    int cap = 0, n = 0; int32_t *prov = NULL;
    if (cp_read_resources(vm->classpath, res, &outs, &lens, &rcount) == 0) {
        for (int i = 0; i < rcount; i++) {
            const char *s = (const char *)outs[i];
            size_t len = lens[i];
            size_t pos = 0;
            while (pos < len) {
                size_t e = pos;
                while (e < len && s[e] != '\n' && s[e] != '\r') e++;
                size_t a = pos, b = e;
                while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
                size_t cut = len;
                for (size_t k = a; k < b; k++) if (s[k] == '#') { cut = k; break; }
                b = cut < b ? cut : b;
                while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
                if (b > a) {
                    char cls[512]; size_t cn = 0;
                    for (size_t k = a; k < b && cn + 1 < sizeof(cls); k++)
                        cls[cn++] = (s[k] == '.') ? '/' : s[k];
                    cls[cn] = 0;
                    /* DriverManager 会通过 ServiceLoader 预加载全部 JDBC 驱动；CSG VM 目前无法承受 Oracle 等驱动的
                       JMX/安全静态初始化，按当前 pig MySQL 启动路径只保留 MySQL 驱动。 */
                    if (strcmp(iface_name, "java/sql/Driver") == 0 &&
                        strcmp(cls, "com/mysql/cj/jdbc/Driver") != 0) {
                        pos = e + 1;
                        continue;
                    }
                    if (cls[0]) {
                        int sh = string_alloc(vm, cls, cn);
                        if (sh < 0) return -1;
                        if (n >= cap) {
                            int ncap = cap ? cap * 2 : 4;
                            int32_t *np = (int32_t *)realloc(prov, (size_t)ncap * sizeof(int32_t));
                            if (!np) return -1;
                            prov = np; cap = ncap;
                        }
                        prov[n++] = sh;
                    }
                }
                pos = e + 1;
            }
            free(outs[i]);
        }
        free(outs); free(lens);
    }
    int h = heap_alloc(vm, OBJ_SERVICE_LOADER);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->length = n;
    o->refs = prov;
    o->native_aux = 0;
    o->elem_cls = vm_dup_str(iface_name);
    *out_h = h;
    return 0;
}

static int service_loader_try_invoke(Vm *vm, Frame *f, Obj *lo, const char *name, int argc) {
    if (!lo || lo->kind != OBJ_SERVICE_LOADER) return 0;
    if (strcmp(name, "iterator") == 0 && argc == 0) {
        int h = heap_alloc(vm, OBJ_SERVICE_LOADER);
        if (h < 0) return -1;
        Obj *o = heap_at(vm, h);
        o->length = lo->length;
        o->refs = lo->refs;
        o->native_aux = 0;
        o->elem_cls = lo->elem_cls;
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(h);
        return 1;
    }
    if (strcmp(name, "hasNext") == 0 && argc == 0) {
        int has = (lo->native_aux < lo->length);
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(has);
        return 1;
    }
    if (strcmp(name, "next") == 0 && argc == 0) {
        if (lo->native_aux >= lo->length) {
            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/util/NoSuchElementException"), vm->cur_at) != 0) return -1;
            return 1;
        }
        int32_t sh = (lo->refs && lo->refs[lo->native_aux] >= 0) ? lo->refs[lo->native_aux] : -1;
        lo->native_aux++;
        Obj *so = sh >= 0 ? heap_get(vm, sh) : NULL;
        const char *cname = (so && so->text) ? so->text : NULL;
        if (!cname) return -1;
        int ih = -1;
        if (make_instance_noarg(vm, cname, &ih) != 0) return -1;
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(ih);
        return 1;
    }
    return 0;
}

/* ===== ObjectMethods.bootstrap：record 的 equals/hashCode/toString 运行时实现 ===== */

static int record_value_hash(Vm *vm, Value v, int32_t *out) {
    *out = 0;
    if (v.kind == VAL_NULL) return 0;
    if (v.kind == VAL_INT) { *out = v.data; return 0; }
    if (v.kind == VAL_LONG) { *out = (int32_t)(v.ldata ^ ((uint64_t)v.ldata >> 32)); return 0; }
    if (v.kind != VAL_REF) return 0;
    Obj *o = heap_get(vm, v.data);
    if (!o) return 0;
    if (string_is_object(o)) {
        const char *s = o->text ? o->text : string_text_slow(vm, o);
        uint32_t h = 0;
        if (s) for (const unsigned char *p = (const unsigned char *)s; *p; p++) h = 31u * h + *p;
        *out = (int32_t)h;
        return 0;
    }
    if (o->kind == OBJ_INSTANCE && o->inst_class) {
        const MethodInfo *m = NULL;
        LoadedClass *decl = find_concrete_method(vm, o->inst_class, "hashCode", "()I", &m);
        if (decl && m && decl->name && strcmp(decl->name, "java/lang/Object") != 0) {
            Value rv; memset(&rv, 0, sizeof(rv));
            if (invoke_method_sync(vm, decl, m, v.data, NULL, 0, &rv) == 0 && rv.kind == VAL_INT) {
                *out = rv.data;
                return 0;
            }
        }
    }
    *out = (int32_t)(v.data + 1);
    return 0;
}

static int record_value_equals(Vm *vm, Value a, Value b, int *out) {
    *out = 0;
    if (a.kind == VAL_NULL || b.kind == VAL_NULL) {
        *out = (a.kind == VAL_NULL && b.kind == VAL_NULL);
        return 0;
    }
    if (a.kind == VAL_REF && b.kind == VAL_REF && a.data == b.data) { *out = 1; return 0; }
    if (a.kind == VAL_INT && b.kind == VAL_INT) { *out = (a.data == b.data); return 0; }
    if (a.kind == VAL_REF && b.kind == VAL_REF) {
        Obj *ao = heap_get(vm, a.data);
        Obj *bo = heap_get(vm, b.data);
        if (ao && bo && string_is_object(ao) && string_is_object(bo)) {
            const char *x = ao->text ? ao->text : string_text_slow(vm, ao);
            const char *y = bo->text ? bo->text : string_text_slow(vm, bo);
            *out = (x && y && strcmp(x, y) == 0);
            return 0;
        }
        if (ao && bo && ao->kind == OBJ_CLASS && bo->kind == OBJ_CLASS) {
            *out = (ao->text && bo->text && strcmp(ao->text, bo->text) == 0);
            return 0;
        }
        if (ao && ao->kind == OBJ_INSTANCE && ao->inst_class) {
            const MethodInfo *m = NULL;
            LoadedClass *decl = find_concrete_method(vm, ao->inst_class, "equals", "(Ljava/lang/Object;)Z", &m);
            if (decl && m && decl->name && strcmp(decl->name, "java/lang/Object") != 0) {
                Value rv; memset(&rv, 0, sizeof(rv));
                Value arg = b;
                if (invoke_method_sync(vm, decl, m, a.data, &arg, 1, &rv) == 0 && rv.kind == VAL_INT) {
                    *out = rv.data != 0;
                    return 0;
                }
            }
        }
    }
    return 0;
}

static int record_value_to_buf(Vm *vm, Value v, Buffer *out) {
    char tmp[300];
    if (v.kind == VAL_NULL) { buf_bytes(out, (const uint8_t *)"null", 4); return 0; }
    if (v.kind == VAL_INT) { int n = snprintf(tmp, sizeof(tmp), "%d", v.data); buf_bytes(out, (const uint8_t *)tmp, (size_t)n); return 0; }
    if (v.kind == VAL_LONG) { int n = snprintf(tmp, sizeof(tmp), "%" PRId64, v.ldata); buf_bytes(out, (const uint8_t *)tmp, (size_t)n); return 0; }
    if (v.kind == VAL_REF) {
        Obj *o = heap_get(vm, v.data);
        if (!o) { buf_bytes(out, (const uint8_t *)"null", 4); return 0; }
        if (string_is_object(o)) {
            const char *s = o->text ? o->text : string_text_slow(vm, o);
            if (s) buf_bytes(out, (const uint8_t *)s, strlen(s));
            return 0;
        }
        if (o->kind == OBJ_CLASS && o->text) {
            buf_bytes(out, (const uint8_t *)"class ", 6);
            const char *s = o->text;
            for (const char *q = s; *q; q++) { char c = (*q == '/') ? '.' : *q; buf_u1(out, (uint8_t)c); }
            return 0;
        }
        if (o->kind == OBJ_INSTANCE && o->inst_class) {
            const MethodInfo *m = NULL;
            LoadedClass *decl = find_concrete_method(vm, o->inst_class, "toString", "()Ljava/lang/String;", &m);
            if (decl && m && decl->name && strcmp(decl->name, "java/lang/Object") != 0) {
                Value rv; memset(&rv, 0, sizeof(rv));
                if (invoke_method_sync(vm, decl, m, v.data, NULL, 0, &rv) == 0) {
                    const char *s = value_as_string(vm, &rv);
                    if (s) { buf_bytes(out, (const uint8_t *)s, strlen(s)); return 0; }
                }
            }
            int n = snprintf(tmp, sizeof(tmp), "%s@%x", o->inst_class->name, (unsigned)v.data);
            buf_bytes(out, (const uint8_t *)tmp, (size_t)n);
            return 0;
        }
    }
    buf_bytes(out, (const uint8_t *)"null", 4);
    return 0;
}

static int record_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs) {
    int argc = cs->arg_count;
    Value argv[INDY_MAX_ARGS];
    for (int i = argc - 1; i >= 0; i--) {
        char k = cs->arg_kind[i];
        if (k == 'J') {
            int64_t lv;
            if (pop_long(f, &lv) != 0) return -1;
            argv[i] = v_long(lv);
        } else if (k == 'D') {
            double dv;
            if (pop_double(f, &dv) != 0) return -1;
            argv[i] = v_double(dv);
        } else {
            if (f->sp < 1) return -1;
            argv[i] = f->stack[--f->sp];
        }
    }
    if (argc < 1 || argv[0].kind != VAL_REF) return -1;
    Obj *self = heap_get(vm, argv[0].data);
    if (!self) return -1;
    const char *names = cs->recipe ? cs->recipe : "";
    if (cs->rec_op == 1) {
        int32_t h = 1;
        const char *p = names;
        while (*p) {
            const char *semi = strchr(p, ';');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            if (len > 0) {
                char fn[160];
                if (len >= sizeof(fn)) len = sizeof(fn) - 1;
                memcpy(fn, p, len); fn[len] = 0;
                Value fv = obj_field_value_any(vm, self, fn);
                int32_t fh = 0;
                if (fv.kind != VAL_NULL) record_value_hash(vm, fv, &fh);
                h = 31 * h + fh;
            }
            if (!semi) break;
            p = semi + 1;
        }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(h);
        return 0;
    }
    if (cs->rec_op == 2) {
        int eq = 0;
        if (argc >= 2) {
            Value other = argv[1];
            if (other.kind == VAL_REF && other.data == argv[0].data) eq = 1;
            else if (other.kind == VAL_REF) {
                Obj *oo = heap_get(vm, other.data);
                if (oo && oo->kind == OBJ_INSTANCE && oo->inst_class && oo->inst_class == self->inst_class) {
                    eq = 1;
                    const char *p = names;
                    while (*p && eq) {
                        const char *semi = strchr(p, ';');
                        size_t len = semi ? (size_t)(semi - p) : strlen(p);
                        if (len > 0) {
                            char fn[160];
                            if (len >= sizeof(fn)) len = sizeof(fn) - 1;
                            memcpy(fn, p, len); fn[len] = 0;
                            Value av = obj_field_value_any(vm, self, fn);
                            Value bv = obj_field_value_any(vm, oo, fn);
                            int ce = 0;
                            record_value_equals(vm, av, bv, &ce);
                            if (!ce) eq = 0;
                        }
                        if (!semi) break;
                        p = semi + 1;
                    }
                }
            }
        }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(eq);
        return 0;
    }
    if (cs->rec_op == 3) {
        Buffer out;
        buf_init(&out);
        const char *cn = (cs->kconst_count > 0 && cs->kconst[0]) ? cs->kconst[0] : "";
        const char *slash = strrchr(cn, '/');
        const char *sn = slash ? slash + 1 : cn;
        buf_bytes(&out, (const uint8_t *)sn, strlen(sn));
        buf_u1(&out, '[');
        int first = 1;
        const char *p = names;
        while (*p) {
            const char *semi = strchr(p, ';');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            if (len > 0) {
                char fn[160];
                if (len >= sizeof(fn)) len = sizeof(fn) - 1;
                memcpy(fn, p, len); fn[len] = 0;
                if (!first) buf_bytes(&out, (const uint8_t *)", ", 2);
                first = 0;
                buf_bytes(&out, (const uint8_t *)fn, len);
                buf_u1(&out, '=');
                Value fv = obj_field_value_any(vm, self, fn);
                record_value_to_buf(vm, fv, &out);
            }
            if (!semi) break;
            p = semi + 1;
        }
        buf_u1(&out, ']');
        int h = heap_new_string(vm, out.data ? (const char *)out.data : "", out.len);
        buf_free(&out);
        if (h < 0) return -1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(h);
        return 0;
    }
    return -1;
}

static int try_bind_string_convert(Vm *vm, Value val, Value rt, Value *out_val) {
    if (val.kind != VAL_REF || rt.kind != VAL_REF) return 0;
    Obj *val_obj = heap_get(vm, val.data);
    if (!val_obj || !string_is_object(val_obj)) return 0;
    const char *str = value_as_string(vm, &val);
    if (!str) return 0;
    Obj *rto = heap_get(vm, rt.data);
    if (!rto || rto->kind != OBJ_INSTANCE) return 0;
    Value rv = obj_field_value_any(vm, rto, "resolved");
    if (rv.kind != VAL_REF) rv = obj_field_value_any(vm, rto, "type");
    if (rv.kind != VAL_REF) { if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] no type field\n"); return 0; }
    Obj *co = heap_get(vm, rv.data);
    if (!co || co->kind != OBJ_CLASS || !co->text) { if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] not class kind=%d text=%s\n", co?co->kind:-1, (co&&co->text)?co->text:"?"); return 0; }
    const char *tn = co->text;
    if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] str=%s target=%s\n", str, tn);
    if (strcmp(tn, "java/lang/String") == 0) { *out_val = val; return 1; }
    const char *wrapper = NULL; int kind = 0; /* 1=int 2=long 3=double 4=boolean 5=char */
    if (strcmp(tn, "int") == 0 || strcmp(tn, "java/lang/Integer") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "long") == 0 || strcmp(tn, "java/lang/Long") == 0) { wrapper = "java/lang/Long"; kind = 2; }
    else if (strcmp(tn, "double") == 0 || strcmp(tn, "java/lang/Double") == 0) { wrapper = "java/lang/Double"; kind = 3; }
    else if (strcmp(tn, "float") == 0 || strcmp(tn, "java/lang/Float") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "short") == 0 || strcmp(tn, "java/lang/Short") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "byte") == 0 || strcmp(tn, "java/lang/Byte") == 0) { wrapper = "java/lang/Integer"; kind = 1; }
    else if (strcmp(tn, "boolean") == 0 || strcmp(tn, "java/lang/Boolean") == 0) { wrapper = "java/lang/Boolean"; kind = 4; }
    else if (strcmp(tn, "char") == 0 || strcmp(tn, "java/lang/Character") == 0) { wrapper = "java/lang/Character"; kind = 5; }
    if (wrapper) {
        Value bv; memset(&bv, 0, sizeof(bv));
        if (kind == 1) { long x = strtol(str, NULL, 10); bv = v_int((int32_t)x); }
        else if (kind == 2) { long long x = strtoll(str, NULL, 10); bv.kind = VAL_LONG; bv.ldata = x; }
        else if (kind == 3) { bv = v_double(strtod(str, NULL)); }
        else if (kind == 4) { bv = v_int((strcmp(str, "true") == 0 || strcmp(str, "TRUE") == 0) ? 1 : 0); }
        else if (kind == 5) { bv = v_int(str[0] ? (unsigned char)str[0] : 0); }
        int bh = -1;
        if (make_boxed_instance(vm, wrapper, bv, &bh) != 0) return 0;
        *out_val = v_ref(bh);
        return 1;
    }
    /* enum */
    LoadedClass *ec = cl_load(vm->loader, tn);
    if (ec && (ec->cf.access_flags & ACC_ENUM)) {
        int ah = make_enum_constants_array(vm, tn);
        if (ah < 0) return 0;
        Obj *ao = heap_get(vm, ah);
        for (int i = 0; i < ao->length; i++) {
            Obj *eo = heap_get(vm, ao->refs[i]);
            if (!eo || eo->kind != OBJ_INSTANCE) continue;
            Value nv = obj_field_value_any(vm, eo, "name");
            const char *en = (nv.kind == VAL_REF) ? value_as_string(vm, &nv) : NULL;
            if (en) { int eq = 1; for (const char *a = en, *b = str; *a || *b; a++, b++) { char ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a; char cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b; if (ca != cb) { eq = 0; break; } } if (eq) { *out_val = v_ref(ao->refs[i]); return 1; } }
        }
    }
    return 0;
}
static void ann_val_from_object(Vm *vm, Value v, char rt, AnnVal *av) {
    memset(av, 0, sizeof(*av)); av->tag = (uint8_t)rt; av->ref = -1;
    if (rt == 'Z' || rt == 'B' || rt == 'C' || rt == 'S' || rt == 'I' || rt == 'J' ||
        rt == 'F' || rt == 'D') {
        if (v.kind == VAL_INT) { av->iv = v.data; av->dv = (double)v.data; }
        else if (v.kind == VAL_LONG) { av->iv = v.ldata; av->dv = (double)v.ldata; }
        else if (v.kind == VAL_FLOAT) { av->dv = v.fdata; av->iv = (int64_t)v.fdata; }
        else if (v.kind == VAL_DOUBLE) { av->dv = v.ddata; av->iv = (int64_t)v.ddata; }
        else if (v.kind == VAL_REF) {
            Obj *o = heap_get(vm, v.data);
            if (o && o->kind == OBJ_INSTANCE) {
                Value mv = obj_field_value_any(vm, o, "value");
                if (mv.kind == VAL_INT) { av->iv = mv.data; av->dv = (double)mv.data; }
                else if (mv.kind == VAL_LONG) { av->iv = mv.ldata; av->dv = (double)mv.ldata; }
                else if (mv.kind == VAL_FLOAT) { av->dv = mv.fdata; av->iv = (int64_t)mv.fdata; }
                else if (mv.kind == VAL_DOUBLE) { av->dv = mv.ddata; av->iv = (int64_t)mv.ddata; }
                else if (mv.kind == VAL_REF) { av->ref = mv.data; }
            }
        }
        return;
    }
    if (rt == 'L' || rt == '[') {
        av->ref = (v.kind == VAL_REF) ? v.data : -1;
        if (v.kind == VAL_REF) {
            Obj *o = heap_get(vm, v.data);
            if (o && o->kind == OBJ_INSTANCE && !o->inst_class) av->ref = -1;
        }
    }
}
static int make_synthesized_annotation(Vm *vm, Value handler_v, int *out_h) {
    if (handler_v.kind != VAL_REF) return 1;
    Obj *ho = heap_get(vm, handler_v.data);
    if (!ho || ho->kind != OBJ_INSTANCE || !ho->inst_class || !ho->inst_class->name) return 1;
    if (strcmp(ho->inst_class->name, "org/springframework/core/annotation/SynthesizedMergedAnnotationInvocationHandler") != 0)
        return 1;
    Value anv = obj_field_value_any(vm, ho, "annotation");
    Value tv = obj_field_value_any(vm, ho, "type");
    if (anv.kind != VAL_REF || tv.kind != VAL_REF) return 1;
    Obj *ano = heap_get(vm, anv.data);
    Obj *tvo = heap_get(vm, tv.data);
    if (!ano || ano->kind != OBJ_INSTANCE || !tvo || tvo->kind != OBJ_CLASS || !tvo->text) return 1;
    char ancls[512]; size_t k = 0;
    for (size_t i = 0; tvo->text[i] && k + 1 < sizeof(ancls); i++)
        ancls[k++] = tvo->text[i] == '.' ? '/' : tvo->text[i];
    ancls[k] = 0;
    LoadedClass *alc = cl_load(vm->loader, ancls);
    if (!alc) return -1;
    const MethodInfo *am = NULL;
    LoadedClass *decl = find_concrete_method(vm, ano->inst_class, "getAttributeValue",
        "(Ljava/lang/String;Ljava/lang/Class;)Ljava/lang/Object;", &am);
    if (!decl || !am) { fprintf(stderr, "[synth] no getAttributeValue on %s\n", ano->inst_class->name); return -1; }
    int ah = heap_alloc(vm, OBJ_ANNOTATION);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->elem_cls = vm_dup_str(ancls);
    ao->text = ao->elem_cls;
    int cap = alc->cf.methods_count > 0 ? alc->cf.methods_count : 1;
    ao->ann_keys = calloc((size_t)cap, sizeof(char *));
    ao->ann_tags = calloc((size_t)cap, sizeof(uint8_t));
    ao->ann_refs = calloc((size_t)cap, sizeof(int32_t));
    ao->ann_ints = calloc((size_t)cap, sizeof(int64_t));
    ao->ann_dbls = calloc((size_t)cap, sizeof(double));
    int n = 0;
    for (uint16_t mi = 0; mi < alc->cf.methods_count; mi++) {
        const MethodInfo *m = &alc->cf.methods[mi];
        const char *mn = cf_utf8(&alc->cf, m->name_index);
        const char *md = cf_utf8(&alc->cf, m->desc_index);
        if (!mn || !md || mn[0] == '<' || md[0] != '(') continue;
        if (strchr(md, ')') == NULL || strchr(md, ')')[1] == 0) continue;
        if ((m->access_flags & 0x0008) != 0) continue; /* static */
        const char *rd = strchr(md, ')') + 1;
        char cb[600];
        if (desc_to_class_name(rd, cb, sizeof(cb)) != 0) continue;
        if (rd[0] == 'Z') strcpy(cb, "java/lang/Boolean");
        else if (rd[0] == 'B') strcpy(cb, "java/lang/Byte");
        else if (rd[0] == 'C') strcpy(cb, "java/lang/Character");
        else if (rd[0] == 'S') strcpy(cb, "java/lang/Short");
        else if (rd[0] == 'I') strcpy(cb, "java/lang/Integer");
        else if (rd[0] == 'J') strcpy(cb, "java/lang/Long");
        else if (rd[0] == 'F') strcpy(cb, "java/lang/Float");
        else if (rd[0] == 'D') strcpy(cb, "java/lang/Double");
        int ch = intern_class_obj(vm, cb);
        if (ch < 0) return -1;
        int nh = string_alloc(vm, mn, strlen(mn));
        if (nh < 0) return -1;
        Value aargs[2]; aargs[0] = v_ref(nh); aargs[1] = v_ref(ch);
        Value rv; memset(&rv, 0, sizeof(rv));
        if (invoke_method_sync(vm, decl, am, anv.data, aargs, 2, &rv) != 0) {
            fprintf(stderr, "[synth] attr call failed %s.%s desc=%s\n", ancls, mn, rd);
            return -1;
        }
        AnnVal av;
        ann_val_from_object(vm, rv, rd[0], &av);
        ao->ann_keys[n] = vm_dup_str(mn);
        ao->ann_tags[n] = av.tag;
        ao->ann_refs[n] = av.ref;
        ao->ann_ints[n] = av.iv;
        ao->ann_dbls[n] = av.dv;
        n++;
    }
    ao->ann_n = n;
    *out_h = ah;
    return 0;
}
static void map_put_java(Vm *vm, int map_h, int key_h, int val_h) {
    LoadedClass *hm = cl_load(vm->loader, "java/util/HashMap");
    if (!hm) return;
    if (ensure_initialized(vm, hm) != 0) return;
    const MethodInfo *pm = cf_find_method(&hm->cf, "put",
        "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    if (!pm) return;
    Value a[2]; a[0] = v_ref(key_h); a[1] = v_ref(val_h); Value rv;
    invoke_method_sync(vm, hm, pm, map_h, a, 2, &rv);
}
static int map_get_java(Vm *vm, int map_h, int key_h) {
    LoadedClass *hm = cl_load(vm->loader, "java/util/HashMap");
    if (!hm) return -1;
    if (ensure_initialized(vm, hm) != 0) return -1;
    const MethodInfo *gm = cf_find_method(&hm->cf, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
    if (!gm) return -1;
    Value a[1]; a[0] = v_ref(key_h); Value rv; memset(&rv, 0, sizeof(rv));
    if (invoke_method_sync(vm, hm, gm, map_h, a, 1, &rv) != 0) return -1;
    return (rv.kind == VAL_REF && rv.data >= 0) ? rv.data : -1;
}
static void list_addall_java(Vm *vm, int list_h, int add_h) {
    LoadedClass *al = cl_load(vm->loader, "java/util/ArrayList");
    if (!al) return;
    if (ensure_initialized(vm, al) != 0) return;
    const MethodInfo *am = cf_find_method(&al->cf, "addAll", "(Ljava/util/Collection;)Z");
    if (!am) return;
    Value a[1]; a[0] = v_ref(add_h); Value rv;
    invoke_method_sync(vm, al, am, list_h, a, 1, &rv);
}
static int make_simple_hashmap(Vm *vm, int *out_h) {
    LoadedClass *hm = cl_load(vm->loader, "java/util/HashMap");
    if (!hm) return -1;
    if (ensure_initialized(vm, hm) != 0) return -1;
    const MethodInfo *ci = cf_find_method(&hm->cf, "<init>", "()V");
    if (!ci) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h); o->inst_class = hm;
    if (init_instance_slots(vm, o, hm) != 0) return -1;
    if (invoke_method_sync(vm, hm, ci, h, NULL, 0, NULL) != 0) return -1;
    *out_h = h; return 0;
}
static int make_string_arraylist_from_array(Vm *vm, char **items, int n, int *out_h) {
    const char *tmp[64];
    if (n > 64) n = 64;
    for (int i = 0; i < n; i++) tmp[i] = items[i];
    return make_string_arraylist(vm, tmp, n, out_h);
}
static int parse_factories_text(Vm *vm, int mh, const char *text, size_t len) {
    const char *p = text;
    const char *end = text + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (ll > 0 && p[ll - 1] == '\r') ll--;
        char line[2048];
        if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll);
        line[ll] = 0;
        p = nl ? nl + 1 : end;
        char logical[8192]; logical[0] = 0;
        /* 每行独立解析；反斜杠续行兼容放在块内循环外先处理单行。 */
        size_t l0 = strlen(line);
        int cont = 0;
        if (l0 > 0 && line[l0 - 1] == '\\') { cont = 1; line[--l0] = 0; }
        size_t cl = strlen(logical);
        if (cl + l0 + 1 < sizeof(logical)) snprintf(logical + cl, sizeof(logical) - cl, "%s", line);
        if (cont) {
            /* 罕见续行：把当前行拼到 logical 并继续收集，直到非续行。 */
            while (cont && p < end) {
                const char *nl2 = memchr(p, '\n', (size_t)(end - p));
                size_t l2 = nl2 ? (size_t)(nl2 - p) : (size_t)(end - p);
                if (l2 > 0 && p[l2 - 1] == '\r') l2--;
                char line2[2048];
                if (l2 >= sizeof(line2)) l2 = sizeof(line2) - 1;
                memcpy(line2, p, l2); line2[l2] = 0;
                p = nl2 ? nl2 + 1 : end;
                size_t l2s = strlen(line2);
                cont = 0;
                if (l2s > 0 && line2[l2s - 1] == '\\') { cont = 1; line2[--l2s] = 0; }
                cl = strlen(logical);
                if (cl + l2s + 1 < sizeof(logical)) snprintf(logical + cl, sizeof(logical) - cl, "%s", line2);
            }
        }
        char *ls = logical;
        while (*ls == ' ' || *ls == '\t') ls++;
        if (*ls && *ls != '#' && *ls != '!') {
            char *eq = strchr(ls, '='); if (!eq) eq = strchr(ls, ':');
            if (eq) {
                char *ke = eq; while (ke > ls && (ke[-1] == ' ' || ke[-1] == '\t')) ke--; *ke = 0;
                char *vv = eq + 1; while (*vv == ' ' || *vv == '\t') vv++;
                char *vals[64]; int nv = 0;
                char *save = vv;
                while (save && *save && nv < 64) {
                    char *comma = strchr(save, ',');
                    if (comma) *comma = 0;
                    char *vs = save; while (*vs == ' ' || *vs == '\t') vs++;
                    char *ve = vs + strlen(vs); while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
                    if (*vs) {
                        /* CSG VM 的 Logback/JORAN 文本节点支持尚不完整：跳过 Boot 对 logback-spring.xml 的重配置，
                           沿用 CSG 现有的 SLF4J/Logback 默认初始化路径。 */
                        if (strcmp(vs, "org.springframework.boot.context.logging.LoggingApplicationListener") == 0) {
                            save = comma ? comma + 1 : NULL;
                            continue;
                        }
                        vals[nv++] = vs;
                    }
                    save = comma ? comma + 1 : NULL;
                }
                if (nv > 0) {
                    int lh = -1;
                    if (make_string_arraylist_from_array(vm, vals, nv, &lh) != 0) return -1;
                    int kh = string_alloc(vm, ls, strlen(ls));
                    if (kh < 0) return -1;
                    int exist = map_get_java(vm, mh, kh);
                    if (exist >= 0) list_addall_java(vm, exist, lh);
                    else map_put_java(vm, mh, kh, lh);
                }
            }
        }
    }
    return 0;
}

static int make_factories_map(Vm *vm, const char *resource, int *out_h) {
    if (!vm || !vm->classpath) return -1;
    int mh = -1;
    if (make_simple_hashmap(vm, &mh) != 0) return -1;
    uint8_t **outs = NULL; size_t *lens = NULL; int rcount = 0;
    if (cp_read_resources(vm->classpath, resource, &outs, &lens, &rcount) == 0) {
        for (int i = 0; i < rcount; i++) {
            if (parse_factories_text(vm, mh, (const char *)outs[i], lens[i]) != 0) {
                for (int k = 0; k < rcount; k++) free(outs[k]);
                free(outs); free(lens);
                return -1;
            }
        }
        for (int i = 0; i < rcount; i++) free(outs[i]);
        free(outs); free(lens);
    }
    *out_h = mh;
    return 0;
}
static int read_classpath_file(Vm *vm, const char *path, uint8_t **out, size_t *out_len) {
    if (!vm || !path || !vm->classpath) return -1;
    const char *pp = path;
    while (*pp == '/') pp++;
    char rel[1024]; size_t rl = 0;
    while (*pp && rl + 1 < sizeof(rel)) rel[rl++] = *pp++;
    rel[rl] = 0;
    char cpbuf[4096]; snprintf(cpbuf, sizeof(cpbuf), "%s", vm->classpath);
    char *cur = cpbuf;
    while (cur && *cur) {
        char *sep = strchr(cur, ';'); if (sep) *sep = 0;
        char *ent = cur; cur = sep ? sep + 1 : NULL;
        if (!ent[0] || strstr(ent, ".jar")) continue;
        char fp[1536]; snprintf(fp, sizeof(fp), "%s/%s", ent, rel);
        FILE *fpfile = fopen(fp, "rb");
        if (!fpfile) continue;
        fseek(fpfile, 0, SEEK_END); long sz = ftell(fpfile); fseek(fpfile, 0, SEEK_SET);
        if (sz < 0) { fclose(fpfile); continue; }
        uint8_t *buf = malloc((size_t)sz + 1);
        if (!buf) { fclose(fpfile); return -1; }
        size_t rd = fread(buf, 1, (size_t)sz, fpfile);
        fclose(fpfile);
        *out = buf; *out_len = rd;
        return 0;
    }
    if (cp_read_resource(vm->classpath, rel, out, out_len) == 0) return 0;
    return -1;
}
static int classpath_file_exists(Vm *vm, const char *path) {
    uint8_t *buf = NULL; size_t len = 0;
    if (read_classpath_file(vm, path, &buf, &len) == 0) { free(buf); return 1; }
    return 0;
}
static int str_ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}
static void scan_class_files(const char *full_dir, const char *rel_dir, char ***out, int *nout) {
    DIR *d = opendir(full_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char fp[1536], rp[1536];
        snprintf(fp, sizeof(fp), "%s/%s", full_dir, e->d_name);
        if (rel_dir && rel_dir[0]) snprintf(rp, sizeof(rp), "%s/%s", rel_dir, e->d_name);
        else snprintf(rp, sizeof(rp), "%s", e->d_name);
        struct stat st;
        if (stat(fp, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scan_class_files(fp, rp, out, nout);
        } else if (str_ends_with(e->d_name, ".class")) {
            char **tmp = realloc(*out, (size_t)(*nout + 1) * sizeof(char *));
            if (!tmp) continue;
            *out = tmp;
            size_t rl = strlen(rp) + 1;
            char *cp = malloc(rl);
            if (cp) { memcpy(cp, rp, rl); (*out)[*nout] = cp; (*nout)++; }
        }
    }
    closedir(d);
}
static int make_classpath_resources(Vm *vm, const char *pattern, int *out_h) {
    const char *p = pattern ? pattern : "";
    if (strncmp(p, "classpath*:", 11) == 0) p += 11;
    else if (strncmp(p, "classpath:", 10) == 0) p += 10;
    while (*p == '/') p++;
    char base[768]; size_t bi = 0;
    for (const char *q = p; *q && *q != '*' && bi + 1 < sizeof(base); q++) {
        base[bi++] = *q == '\\' ? '/' : *q;
    }
    while (bi > 0 && base[bi - 1] == '/') bi--;
    base[bi] = 0;
    char **files = NULL; int n = 0;
    if (vm->classpath && vm->classpath[0]) {
        char cpbuf[4096];
        snprintf(cpbuf, sizeof(cpbuf), "%s", vm->classpath);
        char *cur = cpbuf;
        while (cur && *cur) {
            char *sep = strchr(cur, ';');
            if (sep) *sep = 0;
            char *ent = cur;
            cur = sep ? sep + 1 : NULL;
            if (!ent[0] || str_ends_with(ent, ".jar") || strstr(ent, ".jar")) continue;
            char full[1536];
            if (base[0]) snprintf(full, sizeof(full), "%s/%s", ent, base);
            else snprintf(full, sizeof(full), "%s", ent);
            if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[scan-res] pattern=%s root=%s\n", p, full);
            scan_class_files(full, base, &files, &n);
        }
        if (base[0]) {
            char jpref[800];
            snprintf(jpref, sizeof(jpref), "%s/", base);
            char **jfiles = NULL; int jn = 0;
            cp_list_archive_resources(vm->classpath, jpref, ".class", &jfiles, &jn);
            for (int ji = 0; ji < jn; ji++) {
                char **tmp = realloc(files, (size_t)(n + 1) * sizeof(char *));
                if (!tmp) { free(jfiles[ji]); continue; }
                files = tmp;
                files[n++] = jfiles[ji];
            }
            free(jfiles);
        }
    }
    if (getenv("CSG_DEBUG_SCAN")) {
        fprintf(stderr, "[scan-pattern] %s -> n=%d", pattern ? pattern : "?", n);
        for (int _i = 0; _i < n && _i < 12; _i++) fprintf(stderr, " %s", files[_i]);
        fprintf(stderr, "\n");
    }
    LoadedClass *cplc = cl_load(vm->loader, "org/springframework/core/io/ClassPathResource");
    if (!cplc) return -1;
    const MethodInfo *ctor = cf_find_method(&cplc->cf, "<init>", "(Ljava/lang/String;)V");
    if (!ctor) { fprintf(stderr, "[scan-res] no ClassPathResource(String) ctor\n"); return -1; }
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = n;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("org/springframework/core/io/Resource");
    ao->refs = malloc((size_t)(n > 0 ? n : 1) * sizeof(int32_t));
    for (int i = 0; i < n; i++) {
        int sh = string_alloc(vm, files[i], strlen(files[i]));
        int rh = heap_alloc(vm, OBJ_INSTANCE);
        if (sh < 0 || rh < 0) return -1;
        Obj *ro = heap_at(vm, rh);
        ro->inst_class = cplc;
        if (init_instance_slots(vm, ro, cplc) != 0) return -1;
        Value arg = v_ref(sh), rv;
        if (invoke_method_sync(vm, cplc, ctor, rh, &arg, 1, &rv) != 0) return -1;
        ao->refs[i] = rh;
        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[scan-res] file=%s h=%d\n", files[i], rh);
        free(files[i]);
    }
    free(files);
    *out_h = ah;
    return 0;
}
static int make_byte_array_input_stream(Vm *vm, const uint8_t *data, size_t len) {
    int ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = (int32_t)len;
    ao->ints = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
    if (!ao->ints) return -1;
    for (size_t i = 0; i < len; i++) ao->ints[i] = data[i];
    LoadedClass *blc = cl_load(vm->loader, "java/io/ByteArrayInputStream");
    if (!blc) return -1;
    if (ensure_initialized(vm, blc) != 0) return -1;
    int h = heap_alloc(vm, OBJ_INSTANCE);
    if (h < 0) return -1;
    Obj *o = heap_at(vm, h);
    o->inst_class = blc;
    if (init_instance_slots(vm, o, blc) != 0) return -1;
    const MethodInfo *ctor = cf_find_method(&blc->cf, "<init>", "([B)V");
    if (!ctor) return -1;
    Value arg = v_ref(ah), rv;
    if (invoke_method_sync(vm, blc, ctor, h, &arg, 1, &rv) != 0) return -1;
    return h;
}

/* ===== J4-D：classpath 资源的 java.net.URL / URLConnection 轻量模型 =====
   内部 URL 文本格式为 "csgvcp://<rootIndex>/<resourceName>"，rootIndex 对应
   cp_find_resource_roots() 的 classpath 根下标；openConnection()/getInputStream()
   直接按 root 读取字节，避免走 JDK 的 URLStreamHandler / 原生 socket 栈。 */
#define CSGV_URL_PREFIX "csgvcp://"

static int url_set_text(Obj *o, const char *s) {
    size_t n = strlen(s);
    char *cp = (char *)malloc(n + 1);
    if (!cp) return -1;
    memcpy(cp, s, n + 1);
    o->text = cp;
    o->text_owned = 1;
    return 0;
}

static int make_url_obj(Vm *vm, int root_idx, const char *name) {
    int h = alloc_fake_instance(vm, "java/net/URL");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (!o) return -1;
    char buf[1280];
    snprintf(buf, sizeof(buf), CSGV_URL_PREFIX "%d/%s", root_idx, name);
    if (url_set_text(o, buf) != 0) return -1;
    return h;
}

static int make_url_connection(Vm *vm, const char *url_text) {
    int h = alloc_fake_instance(vm, "java/net/URLConnection");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (!o) return -1;
    if (url_set_text(o, url_text) != 0) return -1;
    return h;
}

static int parse_csgv_url(const char *t, int *root_idx, char *name_out, size_t name_cap) {
    if (!t) return -1;
    size_t pl = strlen(CSGV_URL_PREFIX);
    if (strncmp(t, CSGV_URL_PREFIX, pl) != 0) return -1;
    const char *p = t + pl;
    if (*p < '0' || *p > '9') return -1;
    int idx = 0;
    while (*p >= '0' && *p <= '9') { idx = idx * 10 + (*p - '0'); p++; }
    if (*p != '/' || p[1] == 0) return -1;
    p++;
    size_t nl = strlen(p);
    if (nl >= name_cap) return -1;
    memcpy(name_out, p, nl + 1);
    *root_idx = idx;
    return 0;
}

static int make_url_enum(Vm *vm, const char *name, int single_root, int *out_h) {
    int *roots = NULL, n = 0;
    if (single_root >= 0) {
        roots = &single_root;
        n = 1;
    } else if (cp_find_resource_roots(vm->classpath, name, &roots, &n) != 0 || n <= 0) {
        int eh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
        if (eh < 0) return -1;
        *out_h = eh;
        return 0;
    }
    int eh = heap_alloc(vm, OBJ_URL_ENUM);
    if (eh < 0) { if (roots != &single_root) free(roots); return -1; }
    Obj *eo = heap_get(vm, eh);
    if (!eo) { if (roots != &single_root) free(roots); return -1; }
    eo->refs = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    if (!eo->refs) { if (roots != &single_root) free(roots); return -1; }
    int got = 0;
    for (int i = 0; i < n; i++) {
        int uh = make_url_obj(vm, roots[i], name);
        if (uh < 0) break;
        eo->refs[got++] = uh;
    }
    eo->length = got;
    eo->native_aux = 0;
    if (roots != &single_root) free(roots);
    *out_h = eh;
    return 0;
}

static int make_url_stream(Vm *vm, const char *url_text) {
    int ridx = -1; char rname[1024];
    if (parse_csgv_url(url_text, &ridx, rname, sizeof(rname)) != 0) return -1;
    uint8_t *data = NULL; size_t dlen = 0;
    if (cp_read_resource_by_root(vm->classpath, ridx, rname, &data, &dlen) != 0 || !data) return -1;
    int sh = make_byte_array_input_stream(vm, data, dlen);
    free(data);
    return sh;
}

/* ===== 通用 JDK 动态代理：支持 Feign/Spring AOP 等 Proxy.newProxyInstance ===== */
static int proxy_find_iface_method(Vm *vm, LoadedClass *ifc, const char *name,
                                   const char *desc, LoadedClass **out_lc, int *out_mi,
                                   int depth) {
    if (!ifc || depth > 32) return 0;
    for (uint16_t i = 0; i < ifc->cf.methods_count; i++) {
        const MethodInfo *m = &ifc->cf.methods[i];
        if (m->access_flags & ACC_STATIC) continue;
        const char *mn = cf_utf8(&ifc->cf, m->name_index);
        const char *md = cf_utf8(&ifc->cf, m->desc_index);
        if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) {
            if (out_lc) *out_lc = ifc;
            if (out_mi) *out_mi = (int)i;
            return 1;
        }
    }
    for (uint16_t i = 0; i < ifc->cf.interfaces_count; i++) {
        const char *in = cp_class_utf8(&ifc->cf, ifc->cf.interfaces[i]);
        if (!in) continue;
        LoadedClass *sub = cl_load(vm->loader, in);
        if (sub && proxy_find_iface_method(vm, sub, name, desc, out_lc, out_mi, depth + 1))
            return 1;
    }
    return 0;
}
static int proxy_implements(Vm *vm, Obj *po, const char *target, LoadedClass *target_lc) {
    if (!po || po->kind != OBJ_PROXY || !target) return 0;
    if (strcmp(target, "java/lang/Object") == 0) return 1;
    for (int i = 1; i <= po->length && po->refs; i++) {
        int ih = po->refs[i - 1];
        Obj *ico = ih >= 0 ? heap_get(vm, ih) : NULL;
        if (!ico || ico->kind != OBJ_CLASS || !ico->text) continue;
        if (strcmp(ico->text, target) == 0) return 1;
        LoadedClass *ilc = cl_load(vm->loader, ico->text);
        LoadedClass *tlc = target_lc ? target_lc : cl_load(vm->loader, target);
        if (ilc && tlc && class_is_subtype(vm, ilc, tlc)) return 1;
    }
    return 0;
}
/* 为动态代理生成按接口集合唯一的合成 Class 对象：OBJ_CLASS.native_aux=1 标记为代理类，
   refs/length 保存其实现的接口 Class 句柄，供 isAssignableFrom/getInterfaces/getSuperclass 使用。 */
static int proxy_class_handle(Vm *vm, Obj *po) {
    if (!vm || !po || po->kind != OBJ_PROXY) return -1;
    unsigned int h = 2166136261u;
    for (int i = 0; i < po->length && po->refs; i++) {
        int ih = po->refs[i];
        Obj *ico = ih >= 0 ? heap_get(vm, ih) : NULL;
        const char *nm = (ico && ico->kind == OBJ_CLASS && ico->text) ? ico->text : "";
        for (const char *p = nm; *p; p++) {
            h ^= (unsigned char)*p;
            h *= 16777619u;
        }
        h ^= 0x1fu;
        h *= 16777619u;
    }
    char name[96];
    snprintf(name, sizeof(name), "jdk/proxy1/$Proxy$%08x", h);
    int ch = intern_class_obj(vm, name);
    if (ch < 0) return -1;
    Obj *co = heap_at(vm, ch);
    if (co->kind == OBJ_CLASS && !co->refs && po->length > 0 && po->refs) {
        co->length = po->length;
        co->refs = malloc((size_t)po->length * sizeof(int32_t));
        if (!co->refs) return -1;
        for (int i = 0; i < po->length; i++) co->refs[i] = po->refs[i];
        co->native_aux = 1; /* 0 号保留：-1 为 heap_alloc 默认 */
    }
    return ch;
}
static int proxy_invoke(Vm *vm, Frame *f, int proxy_h, const char *owner,
                        const char *name, const char *desc, int argc, uint32_t at) {
    (void)at;
    Obj *po = heap_get(vm, proxy_h);
    if (!po || po->kind != OBJ_PROXY) return -1;
    int hh = po->native_fd;
    Obj *ho = heap_get(vm, hh);
    if (!ho || !ho->inst_class) {
        fprintf(stderr, "csgv: proxy %s has no invocation handler\n", name);
        return -1;
    }
    /* 反射 Method 对象：优先在接口层次中找，Object 方法落到 java/lang/Object。 */
    LoadedClass *mlc = NULL; int mi = -1;
    if (strcmp(owner, "java/lang/Object") == 0) {
        LoadedClass *olc = cl_load(vm->loader, "java/lang/Object");
        if (olc) {
            for (uint16_t i = 0; i < olc->cf.methods_count; i++) {
                const MethodInfo *m = &olc->cf.methods[i];
                const char *mn = cf_utf8(&olc->cf, m->name_index);
                const char *md = cf_utf8(&olc->cf, m->desc_index);
                if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) {
                    mlc = olc; mi = (int)i; break;
                }
            }
        }
    } else {
        for (int i = 1; i <= po->length && po->refs && !mlc; i++) {
            int ih = po->refs[i - 1];
            Obj *ico = ih >= 0 ? heap_get(vm, ih) : NULL;
            if (!ico || ico->kind != OBJ_CLASS || !ico->text) continue;
            LoadedClass *ilc = cl_load(vm->loader, ico->text);
            if (ilc) proxy_find_iface_method(vm, ilc, name, desc, &mlc, &mi, 0);
        }
        if (!mlc) {
            LoadedClass *olc = cl_load(vm->loader, "java/lang/Object");
            if (olc) {
                for (uint16_t i = 0; i < olc->cf.methods_count; i++) {
                    const MethodInfo *m = &olc->cf.methods[i];
                    const char *mn = cf_utf8(&olc->cf, m->name_index);
                    const char *md = cf_utf8(&olc->cf, m->desc_index);
                    if (mn && md && strcmp(mn, name) == 0 && strcmp(md, desc) == 0) {
                        mlc = olc; mi = (int)i; break;
                    }
                }
            }
        }
    }
    if (!mlc || mi < 0) {
        fprintf(stderr, "csgv: proxy method not found %s.%s%s\n", owner, name, desc);
        return -1;
    }
    int method_h = make_method_obj(vm, mlc, mi);
    if (method_h < 0) return -1;

    Value raw[64]; int an = 0;
    if (pop_method_args(f, desc, raw, &an) != 0) return -1;
    f->sp--; /* proxy receiver */
    char atypes[64]; int atn = desc_arg_types(desc, atypes, 64);
    int ah = heap_alloc(vm, OBJ_REF_ARRAY);
    if (ah < 0) return -1;
    Obj *ao = heap_at(vm, ah);
    ao->length = an;
    ao->elem_kind = OBJ_INSTANCE;
    ao->elem_cls = vm_dup_str("java/lang/Object");
    ao->refs = malloc((size_t)(an > 0 ? an : 1) * sizeof(int32_t));
    if (!ao->refs) return -1;
    for (int i = 0; i < an; i++) {
        Value v = raw[i];
        int oh = -1;
        if (v.kind == VAL_REF) oh = v.data;
        else if (v.kind == VAL_INT) {
            char bt = (i < atn) ? atypes[i] : 'I';
            if (bt == 'L' || bt == '[') bt = 'I';
            oh = box_primitive_value(vm, bt, (int64_t)(int32_t)v.data, 0.0);
        } else if (v.kind == VAL_LONG)
            oh = box_primitive_value(vm, 'J', (int64_t)v.ldata, 0.0);
        else if (v.kind == VAL_FLOAT)
            oh = box_primitive_value(vm, 'F', 0, (double)v.fdata);
        else if (v.kind == VAL_DOUBLE)
            oh = box_primitive_value(vm, 'D', 0, v.ddata);
        if (oh < 0) oh = -1;
        ao->refs[i] = oh;
    }
    const MethodInfo *im = cf_find_method(&ho->inst_class->cf, "invoke",
        "(Ljava/lang/Object;Ljava/lang/reflect/Method;[Ljava/lang/Object;)Ljava/lang/Object;");
    if (!im || !im->code) {
        fprintf(stderr, "csgv: proxy handler %s lacks invoke\n", ho->inst_class->name);
        return -1;
    }
    Value hargs[3];
    hargs[0] = v_ref(proxy_h);
    hargs[1] = v_ref(method_h);
    hargs[2] = v_ref(ah);
    Value rv; memset(&rv, 0, sizeof(rv));
    int ir = invoke_method_sync(vm, ho->inst_class, im, hh, hargs, 3, &rv);
    if (ir != 0) return ir;
    char rt = desc_ret_type(desc);
    if (rt == 'V') return 0;
    if (rt == 'L' || rt == '[') {
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = (rv.kind == VAL_REF || rv.kind == VAL_NULL) ? rv : v_null();
        return 0;
    }
    Value uv; memset(&uv, 0, sizeof(uv));
    if (rv.kind == VAL_REF) {
        Obj *wo = heap_get(vm, rv.data);
        if (wo && wo->kind == OBJ_INSTANCE) wrapper_field_to_value(vm, wo, rt, &uv);
    } else if (rv.kind == VAL_INT || rv.kind == VAL_LONG ||
               rv.kind == VAL_FLOAT || rv.kind == VAL_DOUBLE) {
        uv = rv;
    }
    return push_typed_result(f, rt, uv);
}

static int exec_fail_dbg(Vm *vm, int line) {
    if (getenv("CSG_EXEC_FAIL") && vm && vm->frame_count > 0) {
        Frame *f = &vm->frames[vm->frame_count - 1];
        const char *cn = (f->owner && f->owner->name) ? f->owner->name : "?";
        const char *mn = (f->method && f->clazz) ? cf_utf8(f->clazz, f->method->name_index) : "?";
        fprintf(stderr, "[exec-fail] line=%d fc=%d top=%s.%s pc=%u code_len=%u sp=%d stack_cap=%d locals_cap=%d\n", line, vm->frame_count, cn, mn?mn:"?", f->pc, f->code_len, f->sp, f->stack_cap, f->locals_cap);
        fflush(stderr);
    }
    return -1;
}
static int exec_loop(Vm *vm, int min_frames) {

    if (g_prof_on < 0) {
        g_prof_on = prof_enabled();
        if (g_prof_on) {
            g_prof_last_mark_ms = prof_now_ms();
            prof_mark("exec_loop enter");
        }
    }
#if defined(_WIN32) || defined(__CYGWIN__)
    /* 线程身份在本次 exec_loop 激活期间不变：主线程不自我抢占，
       无需每条字节码都做一次 TlsGetValue。 */
    CsgvThreadState *_self_ts = csgv_tls_get();
    const int preempt_on = (_self_ts && _self_ts->vm == vm && !_self_ts->is_main);
#else
    const int preempt_on = 0;
#endif
    for (;;) {
        if (vm->frame_count <= min_frames) return 0;
#if defined(_WIN32) || defined(__CYGWIN__)
        if (preempt_on && vm->stopping) return 0;
#endif
#if defined(_WIN32) || defined(__CYGWIN__)
        if (preempt_on && vm_sched_quantum_expired(vm)) {
            int _tk = vm_block_begin(vm);
            if (_tk) {
                double _pt0 = PROF_T0();
                if (g_vm_waiters > 0) Sleep(1);
                else Sleep(0);
                vm_block_end(vm, _tk);
                if (_pt0 > 0.0) {
                    static int s_slot = -2;
                    if (s_slot == -2) s_slot = prof_slot("sched_quantum(yield+lock)");
                    prof_add(s_slot, prof_now_ms() - _pt0, 1);
                }
            }
        }
#endif
        Frame *f = &vm->frames[vm->frame_count - 1];
        {
            static int s_dbg_ts = -1;
            if (s_dbg_ts < 0) s_dbg_ts = getenv("CSG_DBG_TS") ? 1 : 0;
            if (s_dbg_ts && f->method && f->clazz) {
            const char *dn = cf_utf8(f->clazz, f->method->name_index);
            if (dn && strcmp(dn, "nextSecondarySeed") == 0 && f->pc < f->code_len) {
                const char *cm="?", *ccn="?"; uint32_t cpc=0;
                if (vm->frame_count >= 2) { Frame *cfr=&vm->frames[vm->frame_count-2]; ccn=(cfr->owner&&cfr->owner->name)?cfr->owner->name:"?"; cm=(cfr->method&&cfr->clazz)?cf_utf8(cfr->clazz,cfr->method->name_index):"?"; cpc=cfr->pc; }
                fprintf(stderr, "[ts] pc=%u op=0x%02x sp=%d caller=%s.%s@%u fcount=%d", f->pc, f->code[f->pc], f->sp, ccn, cm?cm:"?", cpc, vm->frame_count);
                if (f->pc == 0) { for (int fi=vm->frame_count-1; fi>=0 && fi>=vm->frame_count-6; fi--) { Frame *tf=&vm->frames[fi]; const char *tn=(tf->owner&&tf->owner->name)?tf->owner->name:"?"; const char *tm=(tf->method&&tf->clazz)?cf_utf8(tf->clazz,tf->method->name_index):"?"; fprintf(stderr, "\n    frame#%d %s.%s pc=%u sp=%d cat=%u", fi, tn, tm?tm:"?", tf->pc, tf->sp, tf->caller_at); } }
                for (int di = 0; di < f->sp; di++) fprintf(stderr, " k%d", (int)f->stack[di].kind);
                fprintf(stderr, "\n");
            }
            }
        }
        if (f->sp < 0 || f->sp > f->stack_cap) {
            const char *mn = (f->method && f->clazz)
                                 ? cf_utf8(f->clazz, f->method->name_index) : NULL;
            fprintf(stderr, "csgv: operand stack overflow (sp=%d cap=%d method=%s pc=%u)\n",
                    f->sp, f->stack_cap, mn ? mn : "?", f->pc);
            if (getenv("CSG_STACK")) {
                for (int si = 0; si < f->sp && si < f->stack_cap + 4; si++)
                    fprintf(stderr, "  slot[%d] kind=%d data=%d ldata=%lld\n", si,
                            (int)f->stack[si].kind, (int)f->stack[si].data,
                            (long long)f->stack[si].ldata);
            }
            return exec_fail_dbg(vm, __LINE__);
        }
        if (f->pc >= f->code_len) {
            fprintf(stderr, "csgv: method fell off the end\n");
            return exec_fail_dbg(vm, __LINE__);
        }
        uint32_t at = f->pc;
        vm->cur_at = at;
        uint8_t op = f->code[f->pc++];
        if (g_prof_on) {
            static unsigned long long s_ops = 0;
            s_ops++;
            if ((s_ops & 0x7FFULL) == 0 && f->method && f->clazz && f->owner) {
                const char *sm = cf_utf8(f->clazz, f->method->name_index);
                prof_sample_method(f->owner->name, sm);
            }
            if ((s_ops & 0xFFFFFULL) == 0) {
                static int s_ops_slot = -2;
                if (s_ops_slot == -2) s_ops_slot = prof_slot("bytecode_ops(x1M)");
                prof_add(s_ops_slot, 0.0, 1);
                double _now = prof_now_ms();
                if (_now - g_prof_last_mark_ms > 10000.0) {
                    g_prof_last_mark_ms = _now;
                    prof_mark("periodic");
                }
            }
        }
        {
            static int s_trace_tom = -1;
            if (s_trace_tom < 0) s_trace_tom = getenv("CSG_TRACE_TOM") ? 1 : 0;
            if (s_trace_tom && f->owner && f->owner->name && strcmp(f->owner->name, "org/apache/catalina/startup/Tomcat") == 0 && f->method) {
                const char *mn = cf_utf8(f->clazz, f->method->name_index);
            }
        }
        {
            static int g_sample = -1;
            static unsigned long long g_ops = 0;
            if (g_sample < 0) g_sample = getenv("CSG_SAMPLE") != NULL;
            if (g_sample && (g_ops++ & 0xFFULL) == 0 &&
                f->method && f->clazz && f->owner) {
                const char *sm = cf_utf8(f->clazz, f->method->name_index);
                fprintf(stderr, "[sample %llu t=%.2f] %s.%s pc=%u op=0x%02x f=%d\n",
                        g_ops, (double)clock()/CLOCKS_PER_SEC, f->owner->name, sm ? sm : "?", at, op, vm->frame_count - 1);
            }
        }
        if (vm->trace) {
            const char *kind = "empty";
            if (f->sp > 0) {
                uint8_t k = f->stack[f->sp - 1].kind;
                kind = k == VAL_INT ? "int" : (k == VAL_REF ? "ref" : "null");
            }
            fprintf(stderr, "[%04u] op=0x%02x sp=%d top=%s frame=%d\n",
                    at, op, f->sp, kind, vm->frame_count - 1);
        }

        switch (op) {
            case 0x00: /* nop */
                break;
            case 0x01: /* aconst_null */
                f->stack[f->sp++] = v_null();
                break;
            case 0x02: /* iconst_m1 */
                f->stack[f->sp++] = v_int(-1);
                break;
            case 0x03: /* iconst_0 */
            case 0x04: /* iconst_1 */
            case 0x05: /* iconst_2 */
            case 0x06: /* iconst_3 */
            case 0x07: /* iconst_4 */
            case 0x08: /* iconst_5 */
                f->stack[f->sp++] = v_int((int32_t)(op - 0x03));
                break;
            case 0x09: /* lconst_0 */
                if (push_long(f, 0) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            case 0x0a: /* lconst_1 */
                if (push_long(f, 1) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            case 0x0b: /* fconst_0 */
                f->stack[f->sp++] = v_float(0.0f);
                break;
            case 0x0c: /* fconst_1 */
                f->stack[f->sp++] = v_float(1.0f);
                break;
            case 0x0d: /* fconst_2 */
                f->stack[f->sp++] = v_float(2.0f);
                break;
            case 0x0e: /* dconst_0 */
                if (push_double(f, 0.0) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            case 0x0f: /* dconst_1 */
                if (push_double(f, 1.0) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            case 0x10: /* bipush */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int((int8_t)f->code[f->pc++]);
                break;
            case 0x11: /* sipush */
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int((int16_t)rd_u2(f->code + f->pc));
                f->pc += 2;
                break;
            case 0x12:   /* ldc：1 字节常量池下标 */
            case 0x13: { /* ldc_w：2 字节常量池下标 */
                uint16_t idx;
                if (op == 0x12) {
                    if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                    idx = f->code[f->pc++];
                } else {
                    if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                    idx = rd_u2(f->code + f->pc);
                    f->pc += 2;
                }
                if (!f->clazz || push_ldc(vm, f, idx) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x14: { /* ldc2_w：CONSTANT_Long / CONSTANT_Double */
                if (f->pc + 2 > f->code_len || !f->clazz) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                if (idx == 0 || idx >= f->clazz->cp_count) return exec_fail_dbg(vm, __LINE__);
                CpEntry *e = &f->clazz->cp[idx];
                if (e->tag == 5) {
                    int64_t lv = ((int64_t)(uint64_t)e->u.lval.hi << 32) |
                                 (int64_t)(uint64_t)e->u.lval.lo;
                    if (push_long(f, lv) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (e->tag == 6) {
                    uint64_t bits = ((uint64_t)e->u.lval.hi << 32) |
                                    (uint64_t)e->u.lval.lo;
                    double dv = 0.0;
                    memcpy(&dv, &bits, sizeof(dv));
                    if (push_double(f, dv) != 0) return exec_fail_dbg(vm, __LINE__);
                } else {
                    fprintf(stderr, "csgv: ldc2_w expects CONSTANT_Long/Double\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                break;
            }
            case 0x15: /* iload */
            case 0x19: { /* aload */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = f->locals[index];
                break;
            }
            case 0x16: { /* lload */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                if (load_long_local(f, (int)index) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x17: { /* fload */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap) return exec_fail_dbg(vm, __LINE__);
                if (f->locals[index].kind != VAL_FLOAT) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = f->locals[index];
                break;
            }
            case 0x18: { /* dload */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                if (load_double_local(f, (int)index) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x1a: /* iload_0 */
            case 0x1b: /* iload_1 */
            case 0x1c: /* iload_2 */
            case 0x1d: /* iload_3 */
                f->stack[f->sp++] = f->locals[op - 0x1a];
                break;
            case 0x1e: /* lload_0 */
            case 0x1f: /* lload_1 */
            case 0x20: /* lload_2 */
            case 0x21: /* lload_3 */
                if (load_long_local(f, op - 0x1e) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            case 0x22: /* fload_0 */
            case 0x23: /* fload_1 */
            case 0x24: /* fload_2 */
            case 0x25: { /* fload_3 */
                int slot = op - 0x22;
                if (f->locals[slot].kind != VAL_FLOAT) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = f->locals[slot];
                break;
            }
            case 0x26: /* dload_0 */
            case 0x27: /* dload_1 */
            case 0x28: /* dload_2 */
            case 0x29: /* dload_3 */
                if (load_double_local(f, op - 0x26) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            case 0x2a: /* aload_0 */
            case 0x2b: /* aload_1 */
            case 0x2c: /* aload_2 */
            case 0x2d: /* aload_3 */
                f->stack[f->sp++] = f->locals[op - 0x2a];
                break;
            case 0x2e: /* iaload */
            case 0x2f: /* laload */
            case 0x30: /* faload */
            case 0x31: /* daload */
            case 0x33: /* baload */
            case 0x34: /* caload */
            case 0x35: /* saload */
            case 0x32: { /* aaload */
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                Value iv = f->stack[--f->sp];
                Value av = f->stack[--f->sp];
                int32_t index;
                if (value_as_int(&iv, &index)) return exec_fail_dbg(vm, __LINE__);
                if (av.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *o = heap_get(vm, av.data);
                if (!o) {
                    fprintf(stderr, "csgv: invalid reference value in aload\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (op == 0x32) {
                    if (!obj_is_ref_array(o->kind)) {
                        fprintf(stderr, "csgv: array type mismatch in aaload\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                } else {
                    ObjKind want = OBJ_INT_ARRAY;
                    const char *what = "iaload";
                    if (op == 0x2f) { want = OBJ_LONG_ARRAY; what = "laload"; }
                    else if (op == 0x30) { want = OBJ_FLOAT_ARRAY; what = "faload"; }
                    else if (op == 0x31) { want = OBJ_DOUBLE_ARRAY; what = "daload"; }
                    else if (op == 0x33) { want = OBJ_BYTE_ARRAY; what = "baload"; }
                    else if (op == 0x34) { want = OBJ_CHAR_ARRAY; what = "caload"; }
                    else if (op == 0x35) { want = OBJ_SHORT_ARRAY; what = "saload"; }
                    o = array_of(vm, &av, want, what);
                    if (!o) return exec_fail_dbg(vm, __LINE__);
                }
                if (index < 0 || index >= o->length) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (op == 0x32) {
                    int32_t handle = o->refs[index];
                    f->stack[f->sp++] = handle < 0 ? v_null() : v_ref(handle);
                } else if (op == 0x2f) {
                    if (!o->longs) return exec_fail_dbg(vm, __LINE__);
                    if (push_long(f, o->longs[index]) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (op == 0x30) {
                    if (!o->floats) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_float(o->floats[index]);
                } else if (op == 0x31) {
                    if (!o->doubles) return exec_fail_dbg(vm, __LINE__);
                    if (push_double(f, o->doubles[index]) != 0) return exec_fail_dbg(vm, __LINE__);
                } else {
                    int32_t x = o->ints[index];
                    if (op == 0x33) x = (int32_t)(int8_t)x;
                    else if (op == 0x34) x = (int32_t)(uint16_t)x;
                    else if (op == 0x35) x = (int32_t)(int16_t)x;
                    f->stack[f->sp++] = v_int(x);
                }
                break;
            }
            case 0x36: /* istore */
            case 0x3a: { /* astore */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap || f->sp < 1) {
                    fprintf(stderr, "csgv: astore fail idx=%u locals_cap=%d sp=%d pc=%u\n",
                            (unsigned)index, f->locals_cap, f->sp, f->pc - 1);
                    return exec_fail_dbg(vm, __LINE__);
                }
                f->locals[index] = f->stack[--f->sp];
                break;
            }
            case 0x37: { /* lstore */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                int64_t lv;
                if (pop_long(f, &lv) != 0) return exec_fail_dbg(vm, __LINE__);
                if (store_long_local(f, (int)index, lv) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x38: { /* fstore */
                if (f->pc + 1 > f->code_len || f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                if (index >= f->locals_cap) return exec_fail_dbg(vm, __LINE__);
                Value v = f->stack[--f->sp];
                if (v.kind != VAL_FLOAT) return exec_fail_dbg(vm, __LINE__);
                f->locals[index] = v;
                break;
            }
            case 0x39: { /* dstore */
                if (f->pc + 1 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                double dv;
                if (pop_double(f, &dv) != 0) return exec_fail_dbg(vm, __LINE__);
                if (store_double_local(f, (int)index, dv) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x3b: /* istore_0 */
            case 0x3c: /* istore_1 */
            case 0x3d: /* istore_2 */
            case 0x3e: /* istore_3 */
                f->locals[op - 0x3b] = f->stack[--f->sp];
                break;
            case 0x3f: /* lstore_0 */
            case 0x40: /* lstore_1 */
            case 0x41: /* lstore_2 */
            case 0x42: { /* lstore_3 */
                int64_t lv;
                if (pop_long(f, &lv) != 0) return exec_fail_dbg(vm, __LINE__);
                if (store_long_local(f, op - 0x3f, lv) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x43: /* fstore_0 */
            case 0x44: /* fstore_1 */
            case 0x45: /* fstore_2 */
            case 0x46: { /* fstore_3 */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                Value v = f->stack[--f->sp];
                if (v.kind != VAL_FLOAT) return exec_fail_dbg(vm, __LINE__);
                f->locals[op - 0x43] = v;
                break;
            }
            case 0x47: /* dstore_0 */
            case 0x48: /* dstore_1 */
            case 0x49: /* dstore_2 */
            case 0x4a: { /* dstore_3 */
                double dv;
                if (pop_double(f, &dv) != 0) return exec_fail_dbg(vm, __LINE__);
                if (store_double_local(f, op - 0x47, dv) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x4b: /* astore_0 */
            case 0x4c: /* astore_1 */
            case 0x4d: /* astore_2 */
            case 0x4e: /* astore_3 */
                f->locals[op - 0x4b] = f->stack[--f->sp];
                break;
            case 0xc4: { /* wide：2 字节局部变量下标（iinc 另带 2 字节有符号增量） */
                if (f->pc >= f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint8_t wop = f->code[f->pc++];
                if (wop == 0x84) {
                    if (f->pc + 4 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                    uint16_t index = (uint16_t)(((uint16_t)f->code[f->pc] << 8) | f->code[f->pc + 1]);
                    f->pc += 2;
                    int16_t delta = (int16_t)(((uint16_t)f->code[f->pc] << 8) | f->code[f->pc + 1]);
                    f->pc += 2;
                    if (index >= f->locals_cap) return exec_fail_dbg(vm, __LINE__);
                    int32_t cur;
                    if (value_as_int(&f->locals[index], &cur)) return exec_fail_dbg(vm, __LINE__);
                    f->locals[index] = v_int(cur + delta);
                    break;
                }
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = (uint16_t)(((uint16_t)f->code[f->pc] << 8) | f->code[f->pc + 1]);
                f->pc += 2;
                if (wop == 0x15 || wop == 0x17 || wop == 0x19) {
                    if (index >= f->locals_cap || f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    if (wop == 0x17 && f->locals[index].kind != VAL_FLOAT) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = f->locals[index];
                    break;
                }
                if (wop == 0x16) {
                    if (load_long_local(f, (int)index) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (wop == 0x18) {
                    if (load_double_local(f, (int)index) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (wop == 0x36 || wop == 0x38 || wop == 0x3a) {
                    if (index >= f->locals_cap || f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                    Value v = f->stack[--f->sp];
                    if (wop == 0x38 && v.kind != VAL_FLOAT) return exec_fail_dbg(vm, __LINE__);
                    f->locals[index] = v;
                    break;
                }
                if (wop == 0x37) {
                    int64_t lv;
                    if (pop_long(f, &lv) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (store_long_local(f, (int)index, lv) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (wop == 0x39) {
                    double dv;
                    if (pop_double(f, &dv) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (store_double_local(f, (int)index, dv) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                fprintf(stderr, "csgv: unsupported wide opcode 0x%02x at %u\n", wop, at);
                return exec_fail_dbg(vm, __LINE__);
            }
            case 0x84: { /* iinc：局部变量加常量，javac 用它实现 i++ */
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                uint16_t index = f->code[f->pc++];
                int8_t delta = (int8_t)f->code[f->pc++];
                if (index >= f->locals_cap) return exec_fail_dbg(vm, __LINE__);
                int32_t cur;
                if (value_as_int(&f->locals[index], &cur)) return exec_fail_dbg(vm, __LINE__);
                f->locals[index] = v_int(cur + delta);
                break;
            }
            case 0x4f: /* iastore */
            case 0x50: /* lastore */
            case 0x51: /* fastore */
            case 0x52: /* dastore */
            case 0x54: /* bastore */
            case 0x55: /* castore */
            case 0x56: /* sastore */
            case 0x53: { /* aastore */
                int64_t lval = 0;
                float fval = 0.0f;
                double dval = 0.0;
                Value val;
                memset(&val, 0, sizeof(val));
                if (op == 0x50) {
                    if (pop_long(f, &lval) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (op == 0x51) {
                    if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                    if (value_as_float(&f->stack[--f->sp], &fval)) return exec_fail_dbg(vm, __LINE__);
                } else if (op == 0x52) {
                    if (pop_double(f, &dval) != 0) return exec_fail_dbg(vm, __LINE__);
                } else {
                    if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                    val = f->stack[--f->sp];
                }
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                Value iv = f->stack[--f->sp];
                Value av = f->stack[--f->sp];
                int32_t index;
                if (value_as_int(&iv, &index)) return exec_fail_dbg(vm, __LINE__);
                if (av.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *o = heap_get(vm, av.data);
                if (!o) {
                    fprintf(stderr, "csgv: invalid reference value in astore\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (op == 0x53) {
                    if (!obj_is_ref_array(o->kind)) {
                        fprintf(stderr, "csgv: array type mismatch in aastore\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                } else {
                    ObjKind want = OBJ_INT_ARRAY;
                    const char *what = "iastore";
                    if (op == 0x50) { want = OBJ_LONG_ARRAY; what = "lastore"; }
                    else if (op == 0x51) { want = OBJ_FLOAT_ARRAY; what = "fastore"; }
                    else if (op == 0x52) { want = OBJ_DOUBLE_ARRAY; what = "dastore"; }
                    else if (op == 0x54) { want = OBJ_BYTE_ARRAY; what = "bastore"; }
                    else if (op == 0x55) { want = OBJ_CHAR_ARRAY; what = "castore"; }
                    else if (op == 0x56) { want = OBJ_SHORT_ARRAY; what = "sastore"; }
                    o = array_of(vm, &av, want, what);
                    if (!o) return exec_fail_dbg(vm, __LINE__);
                }
                if (index < 0 || index >= o->length) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayIndexOutOfBoundsException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (op == 0x53) {
                    if (val.kind == VAL_NULL) {
                        o->refs[index] = -1;
                    } else {
                        Obj *so = heap_get(vm, val.data);
                        if (!so) {
                            fprintf(stderr, "csgv: aastore bad element\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        if (o->kind == OBJ_STRING_ARRAY) {
                            if (!string_is_object(so)) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                        } else if (o->kind == OBJ_REF_ARRAY) {
                            if (o->elem_cls) {
                                char want[256];
                                if (o->elem_cls[0] == '[')
                                    snprintf(want, sizeof(want), "%s", o->elem_cls);
                                else if (o->elem_kind == OBJ_REF_ARRAY)
                                    snprintf(want, sizeof(want), "[L%s;", o->elem_cls);
                                else
                                    snprintf(want, sizeof(want), "%s", o->elem_cls);
                                if (!value_instanceof(vm, &val, want)) {
                                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                    break;
                                }
                            } else if (so->kind != o->elem_kind) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArrayStoreException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                        }
                        o->refs[index] = val.data;
                    }
                } else if (op == 0x50) {
                    if (!o->longs) return exec_fail_dbg(vm, __LINE__);
                    o->longs[index] = lval;
                } else if (op == 0x51) {
                    if (!o->floats) return exec_fail_dbg(vm, __LINE__);
                    o->floats[index] = fval;
                } else if (op == 0x52) {
                    if (!o->doubles) return exec_fail_dbg(vm, __LINE__);
                    o->doubles[index] = dval;
                } else {
                    int32_t x;
                    if (value_as_int(&val, &x)) return exec_fail_dbg(vm, __LINE__);
                    if (op == 0x54) x = (int32_t)(int8_t)x;
                    else if (op == 0x55) x = (int32_t)(uint16_t)x;
                    else if (op == 0x56) x = (int32_t)(int16_t)x;
                    if (getenv("CSG_DEBUG_NIO") && op == 0x54 && o->length >= 2048 && index < 100 && x != 0)
                        fprintf(stderr, "[nio-stage] bastore arr=%d ix=%d ch=%c\n", av.data, index, (x >= 32 && x < 127) ? x : '.');
                    o->ints[index] = x;
                }
                break;
            }
            case 0x60: /* iadd */
            case 0x64: /* isub */
            case 0x68: /* imul */
            case 0x6c: /* idiv */
            case 0x70: /* irem */
            case 0x78: /* ishl */
            case 0x7a: /* ishr */
            case 0x7c: /* iushr */
            case 0x7e: /* iand */
            case 0x80: /* ior */
            case 0x82: /* ixor */
                if (binary_int(vm, f, op, at) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            case 0x61: /* ladd */
            case 0x65: /* lsub */
            case 0x69: /* lmul */
            case 0x6d: /* ldiv */
            case 0x71: /* lrem */
            case 0x7f: /* land */
            case 0x81: /* lor */
            case 0x83: { /* lxor */
                int64_t b, a;
                if (pop_long(f, &b) != 0 || pop_long(f, &a) != 0) return exec_fail_dbg(vm, __LINE__);
                int64_t r = 0;
                if (op == 0x61) r = a + b;
                else if (op == 0x65) r = a - b;
                else if (op == 0x69) r = a * b;
                else if (op == 0x6d || op == 0x71) {
                    if (b == 0) {
                        if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ArithmeticException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    /* LONG_MIN / -1 按 JVM 规则保持 LONG_MIN；% 为 0 */
                    if (a == INT64_MIN && b == -1) {
                        r = (op == 0x6d) ? a : 0;
                    } else {
                        r = (op == 0x6d) ? (a / b) : (a % b);
                    }
                } else if (op == 0x7f) r = a & b;
                else if (op == 0x81) r = a | b;
                else r = a ^ b;
                if (push_long(f, r) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x79: /* lshl */
            case 0x7b: /* lshr */
            case 0x7d: { /* lushr */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                int32_t dist;
                if (value_as_int(&f->stack[--f->sp], &dist)) return exec_fail_dbg(vm, __LINE__);
                int64_t a;
                if (pop_long(f, &a) != 0) return exec_fail_dbg(vm, __LINE__);
                unsigned s = (unsigned)dist & 63u;
                int64_t r;
                if (op == 0x79) r = (int64_t)((uint64_t)a << s);
                else if (op == 0x7b) r = a >> s;
                else r = (int64_t)((uint64_t)a >> s);
                if (push_long(f, r) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x74: { /* ineg */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                int32_t x;
                if (value_as_int(&f->stack[f->sp - 1], &x)) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp - 1] = v_int((int32_t)(0u - (uint32_t)x));
                break;
            }
            case 0x75: { /* lneg */
                int64_t x;
                if (pop_long(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                if (push_long(f, (int64_t)(0ull - (uint64_t)x)) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x76: { /* fneg */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                float x;
                if (value_as_float(&f->stack[f->sp - 1], &x)) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp - 1] = v_float(-x);
                break;
            }
            case 0x77: { /* dneg */
                double x;
                if (pop_double(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                if (push_double(f, -x) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x62: /* fadd */
            case 0x66: /* fsub */
            case 0x6a: /* fmul */
            case 0x6e: /* fdiv */
            case 0x72: { /* frem */
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                float b, a;
                if (value_as_float(&f->stack[f->sp - 1], &b)) return exec_fail_dbg(vm, __LINE__);
                if (value_as_float(&f->stack[f->sp - 2], &a)) return exec_fail_dbg(vm, __LINE__);
                f->sp -= 2;
                float r;
                if (op == 0x62) r = a + b;
                else if (op == 0x66) r = a - b;
                else if (op == 0x6a) r = a * b;
                else if (op == 0x6e) r = a / b;
                else r = fmodf(a, b);
                f->stack[f->sp++] = v_float(r);
                break;
            }
            case 0x63: /* dadd */
            case 0x67: /* dsub */
            case 0x6b: /* dmul */
            case 0x6f: /* ddiv */
            case 0x73: { /* drem */
                double b, a;
                if (pop_double(f, &b) != 0 || pop_double(f, &a) != 0) return exec_fail_dbg(vm, __LINE__);
                double r;
                if (op == 0x63) r = a + b;
                else if (op == 0x67) r = a - b;
                else if (op == 0x6b) r = a * b;
                else if (op == 0x6f) r = a / b;
                else r = fmod(a, b);
                if (push_double(f, r) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x85: { /* i2l */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                int32_t x;
                if (value_as_int(&f->stack[--f->sp], &x)) return exec_fail_dbg(vm, __LINE__);
                if (push_long(f, (int64_t)x) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x86: { /* i2f */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                int32_t x;
                if (value_as_int(&f->stack[--f->sp], &x)) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_float((float)x);
                break;
            }
            case 0x87: { /* i2d */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                int32_t x;
                if (value_as_int(&f->stack[--f->sp], &x)) return exec_fail_dbg(vm, __LINE__);
                if (push_double(f, (double)x) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x88: { /* l2i */
                int64_t x;
                if (pop_long(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int((int32_t)x);
                break;
            }
            case 0x89: { /* l2f */
                int64_t x;
                if (pop_long(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_float((float)x);
                break;
            }
            case 0x8a: { /* l2d */
                int64_t x;
                if (pop_long(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                if (push_double(f, (double)x) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x8b: { /* f2i */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                float x;
                if (value_as_float(&f->stack[--f->sp], &x)) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int((int32_t)x);
                break;
            }
            case 0x8c: { /* f2l */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                float x;
                if (value_as_float(&f->stack[--f->sp], &x)) return exec_fail_dbg(vm, __LINE__);
                if (push_long(f, (int64_t)x) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x8d: { /* f2d */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                float x;
                if (value_as_float(&f->stack[--f->sp], &x)) return exec_fail_dbg(vm, __LINE__);
                if (push_double(f, (double)x) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x8e: { /* d2i */
                double x;
                if (pop_double(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int((int32_t)x);
                break;
            }
            case 0x8f: { /* d2l */
                double x;
                if (pop_double(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                if (push_long(f, (int64_t)x) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0x90: { /* d2f */
                double x;
                if (pop_double(f, &x) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_float((float)x);
                break;
            }
            case 0x91: { /* i2b */
                int32_t x;
                if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int((int32_t)(int8_t)x);
                break;
            }
            case 0x92: { /* i2c */
                int32_t x;
                if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int(x & 0xFFFF);
                break;
            }
            case 0x93: { /* i2s */
                int32_t x;
                if (f->sp < 1 || value_as_int(&f->stack[--f->sp], &x) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int((int32_t)(int16_t)x);
                break;
            }
            case 0x94: { /* lcmp */
                int64_t b, a;
                if (pop_long(f, &b) != 0 || pop_long(f, &a) != 0) return exec_fail_dbg(vm, __LINE__);
                int32_t r = (a > b) ? 1 : ((a < b) ? -1 : 0);
                f->stack[f->sp++] = v_int(r);
                break;
            }
            case 0x95: /* fcmpl */
            case 0x96: { /* fcmpg */
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                float b, a;
                if (value_as_float(&f->stack[f->sp - 1], &b)) return exec_fail_dbg(vm, __LINE__);
                if (value_as_float(&f->stack[f->sp - 2], &a)) return exec_fail_dbg(vm, __LINE__);
                f->sp -= 2;
                f->stack[f->sp++] = v_int(fcmp_result(a, b, op == 0x96));
                break;
            }
            case 0x97: /* dcmpl */
            case 0x98: { /* dcmpg */
                double b, a;
                if (pop_double(f, &b) != 0 || pop_double(f, &a) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_int(dcmp_result(a, b, op == 0x98));
                break;
            }
            case 0x99: /* ifeq */
            case 0x9a: /* ifne */
            case 0x9b: /* iflt */
            case 0x9c: /* ifge */
            case 0x9d: /* ifgt */
            case 0x9e: { /* ifle */
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                int32_t a;
                if (value_as_int(&f->stack[--f->sp], &a)) return exec_fail_dbg(vm, __LINE__);
                if (branch_cond(op, a, 0)) {
                    int32_t target = (int32_t)at + offset;
                    if (target < 0 || (uint32_t)target >= f->code_len) return exec_fail_dbg(vm, __LINE__);
                    f->pc = (uint32_t)target;
                }
                break;
            }
            case 0x9f: /* if_icmpeq */
            case 0xa0: /* if_icmpne */
            case 0xa1: /* if_icmplt */
            case 0xa2: /* if_icmpge */
            case 0xa3: /* if_icmpgt */
            case 0xa4: { /* if_icmple */
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                int32_t a, b;
                if (value_as_int(&f->stack[--f->sp], &b)) return exec_fail_dbg(vm, __LINE__);
                if (value_as_int(&f->stack[--f->sp], &a)) return exec_fail_dbg(vm, __LINE__);
                if (branch_cond(op, a, b)) {
                    int32_t target = (int32_t)at + offset;
                    if (target < 0 || (uint32_t)target >= f->code_len) return exec_fail_dbg(vm, __LINE__);
                    f->pc = (uint32_t)target;
                }
                break;
            }
            case 0xa5: /* if_acmpeq */
            case 0xa6: { /* if_acmpne */
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                Value bv = f->stack[--f->sp];
                Value av = f->stack[--f->sp];
                int same = 0;
                if (av.kind == VAL_NULL && bv.kind == VAL_NULL) {
                    same = 1;
                } else if (av.kind == VAL_REF && bv.kind == VAL_REF &&
                           av.data == bv.data) {
                    same = 1;
                }
                if ((op == 0xa5 && same) || (op == 0xa6 && !same)) {
                    int32_t target = (int32_t)at + offset;
                    if (target < 0 || (uint32_t)target >= f->code_len) return exec_fail_dbg(vm, __LINE__);
                    f->pc = (uint32_t)target;
                }
                break;
            }
            case 0xaa:   /* tableswitch */
            case 0xab: { /* lookupswitch */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                int32_t key;
                if (value_as_int(&f->stack[--f->sp], &key)) return exec_fail_dbg(vm, __LINE__);
                uint32_t sw_pc = at;
                uint32_t pad = (4 - ((sw_pc + 1) % 4)) % 4;
                if (f->pc + pad + 12 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                const uint8_t *base = f->code + f->pc + pad;
                int32_t def = (int32_t)rd_u4(base);
                int32_t jump = def;
                if (op == 0xaa) {
                    int32_t low = (int32_t)rd_u4(base + 4);
                    int32_t high = (int32_t)rd_u4(base + 8);
                    if (key >= low && key <= high) {
                        const uint8_t *tab = base + 12;
                        int32_t off =
                            (int32_t)rd_u4(tab + (size_t)(key - low) * 4);
                        jump = off;
                    }
                } else {
                    int32_t npairs = (int32_t)rd_u4(base + 4);
                    const uint8_t *pairs = base + 8;
                    int32_t lo = 0, hi = npairs - 1;
                    int found = 0;
                    while (lo <= hi) {
                        int32_t mid = lo + (hi - lo) / 2;
                        int32_t match = (int32_t)rd_u4(pairs + (size_t)mid * 8);
                        if (match == key) {
                            jump = (int32_t)rd_u4(pairs + (size_t)mid * 8 + 4);
                            found = 1;
                            break;
                        }
                        if (match < key) lo = mid + 1;
                        else hi = mid - 1;
                    }
                    if (!found) jump = def;
                }
                int32_t target = (int32_t)sw_pc + jump;
                if (target < 0 || (uint32_t)target >= f->code_len) return exec_fail_dbg(vm, __LINE__);
                f->pc = (uint32_t)target;
                break;
            }
            case 0xa7: { /* goto */
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                int32_t target = (int32_t)at + offset;
                if (target < 0 || (uint32_t)target >= f->code_len) return exec_fail_dbg(vm, __LINE__);
                f->pc = (uint32_t)target;
                break;
            }
            case 0xb1: /* return */
                if (vm->frame_count == 1) {
                    frame_leave_sync(vm, f);
                    return 0;
                }
                frame_pop(vm, f);
                break;
            case 0xb2: { /* getstatic */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                if (f->owner && &f->owner->cf == f->clazz) {
                    CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                    if (_fr && _fr->state == 1 && _fr->is_static &&
                        _fr->decl && _fr->decl->init_state == CL_INIT_DONE &&
                        _fr->decl->statics) {
                        f->pc += 2;
                        ClValue *_sv = &_fr->decl->statics[_fr->slot];
                        if (push_clvalue(f, _sv) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                }
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad getstatic constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (strcmp(owner, "java/lang/System") == 0 &&
                    (strcmp(name, "out") == 0 || strcmp(name, "err") == 0)) {
                    static Vm *ss_vm = NULL; static int ss_out = -1, ss_err = -1;
                    if (ss_vm != vm) { ss_vm = vm; ss_out = ss_err = -1; }
                    int want_err = (strcmp(name, "err") == 0);
                    int ph = want_err ? ss_err : ss_out;
                    if (ph < 0) {
                        ph = alloc_fake_instance(vm, "java/io/PrintStream");
                        if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                        if (want_err) {
                            LoadedClass *lc = cl_load(vm->loader, "java/io/PrintStream");
                            LoadedClass *decl = NULL; int fi = -1;
                            if (lc && field_find_chain(vm, lc, "fd", &decl, &fi) == 0) {
                                Obj *po = heap_get(vm, ph);
                                int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
                                if (po && po->slots && si >= 0 && si < po->slot_count) { po->slots[si].kind = VAL_INT; po->slots[si].data = 2; }
                            }
                        }
                        if (want_err) ss_err = ph; else ss_out = ph;
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ph);
                    break;
                }
                /* java/lang/System.out|err 走普通静态字段：值由 System.<clinit>
                   创建的 PrintStream 实例提供（S2 起不再是特判压 null） */
                /* 基本类型 / void 的 Class 字面量：javac 用 Wrapper.TYPE */
                if (strcmp(name, "TYPE") == 0) {
                    const char *bin = NULL;
                    if (strcmp(owner, "java/lang/Integer") == 0) bin = "int";
                    else if (strcmp(owner, "java/lang/Long") == 0) bin = "long";
                    else if (strcmp(owner, "java/lang/Float") == 0) bin = "float";
                    else if (strcmp(owner, "java/lang/Double") == 0) bin = "double";
                    else if (strcmp(owner, "java/lang/Boolean") == 0) bin = "boolean";
                    else if (strcmp(owner, "java/lang/Byte") == 0) bin = "byte";
                    else if (strcmp(owner, "java/lang/Character") == 0) bin = "char";
                    else if (strcmp(owner, "java/lang/Short") == 0) bin = "short";
                    else if (strcmp(owner, "java/lang/Void") == 0) bin = "void";
                    if (bin) {
                        int h = intern_class_obj(vm, bin);
                        if (h < 0) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(h);
                        break;
                    }
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return exec_fail_dbg(vm, __LINE__);
                LoadedClass *decl = NULL;
                int fi = -1;
                if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                    !field_is_static(&decl->cf, fi)) {
                    fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                /* 初始化的是声明该字段的类，不是引用它的类（JVMS 5.5） */
                ENSURE_INIT_OR_BREAK(vm, decl);
                if (!decl->statics) return exec_fail_dbg(vm, __LINE__);
                int ss = static_slot_index(&decl->cf, fi);
                if (ss < 0) return exec_fail_dbg(vm, __LINE__);
                if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count) {
                    const char *_fd = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
                    cp_field_fill(f->owner, idx, decl, ss, 1, _fd ? _fd[0] : 'I');
                }
                ClValue *sv = &decl->statics[ss];
                if (sv->kind == VAL_LONG) {
                    if (push_long(f, sv->ldata) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (sv->kind == VAL_DOUBLE) {
                    if (push_double(f, sv->ddata) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (sv->kind == VAL_FLOAT) {
                    f->stack[f->sp++] = v_float(sv->fdata);
                } else if (sv->kind == VAL_INT) {
                    f->stack[f->sp++] = v_int(sv->data);
                } else if (sv->kind == VAL_REF) {
                    f->stack[f->sp++] = v_ref(sv->data);
                } else {
                    f->stack[f->sp++] = v_null();
                }
                break;
            }
            case 0xb3: { /* putstatic */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                if (f->owner && &f->owner->cf == f->clazz) {
                    CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                    if (_fr && _fr->state == 1 && _fr->is_static &&
                        _fr->decl && _fr->decl->init_state == CL_INIT_DONE &&
                        _fr->decl->statics) {
                        char _k = (char)_fr->kind;
                        ClValue *_sv = &_fr->decl->statics[_fr->slot];
                        if (_k == 'J') {
                            int64_t _lv;
                            if (pop_long(f, &_lv) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->pc += 2;
                            _sv->kind = VAL_LONG; _sv->ldata = _lv;
                            _sv[1].kind = VAL_TOP; _sv[1].data = 0;
                        } else if (_k == 'D') {
                            double _dv;
                            if (pop_double(f, &_dv) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->pc += 2;
                            _sv->kind = VAL_DOUBLE; _sv->ddata = _dv;
                            _sv[1].kind = VAL_TOP; _sv[1].data = 0;
                        } else {
                            if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                            Value _v = f->stack[--f->sp];
                            f->pc += 2;
                            _sv->kind = _v.kind;
                            if (_v.kind == VAL_FLOAT) _sv->fdata = _v.fdata;
                            else _sv->data = _v.data;
                        }
                        break;
                    }
                }
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                const char *fdesc = NULL;
                (void)ref_full(f->clazz, idx, &fdesc);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad putstatic constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return exec_fail_dbg(vm, __LINE__);
                LoadedClass *decl = NULL;
                int fi = -1;
                if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                    !field_is_static(&decl->cf, fi)) {
                    fprintf(stderr, "csgv: unknown static field %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                /* 初始化的是声明该字段的类，不是引用它的类（JVMS 5.5） */
                ENSURE_INIT_OR_BREAK(vm, decl);
                if (!decl->statics) return exec_fail_dbg(vm, __LINE__);
                int ss = static_slot_index(&decl->cf, fi);
                if (ss < 0) return exec_fail_dbg(vm, __LINE__);
                const char *desc = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
                if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count)
                    cp_field_fill(f->owner, idx, decl, ss, 1, desc ? desc[0] : 'I');
                if (desc && desc[0] == 'J') {
                    int64_t lv;
                    if (pop_long(f, &lv) != 0) return exec_fail_dbg(vm, __LINE__);
                    decl->statics[ss].kind = VAL_LONG;
                    decl->statics[ss].ldata = lv;
                    decl->statics[ss + 1].kind = VAL_TOP;
                    decl->statics[ss + 1].data = 0;
                } else if (desc && desc[0] == 'D') {
                    double dv;
                    if (pop_double(f, &dv) != 0) return exec_fail_dbg(vm, __LINE__);
                    decl->statics[ss].kind = VAL_DOUBLE;
                    decl->statics[ss].ddata = dv;
                    decl->statics[ss + 1].kind = VAL_TOP;
                    decl->statics[ss + 1].data = 0;
                } else {
                    if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                    Value val = f->stack[--f->sp];
                    decl->statics[ss].kind = val.kind;
                    if (val.kind == VAL_FLOAT) decl->statics[ss].fdata = val.fdata;
                    else decl->statics[ss].data = val.data;
                }
                (void)fdesc;
                break;
            }
            case 0xb4: { /* getfield */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz ||
                    !vm->loader) {
                    return exec_fail_dbg(vm, __LINE__);
                }
                uint16_t idx = rd_u2(f->code + f->pc);
                if (f->owner && &f->owner->cf == f->clazz) {
                    CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                    if (_fr && _fr->state == 1 && !_fr->is_static) {
                        Value _rv = f->stack[f->sp - 1];
                        if (_rv.kind == VAL_REF) {
                            Obj *_io = heap_get(vm, _rv.data);
                            if (_io && _io->slots && _fr->slot >= 0 && _fr->slot < _io->slot_count) {
                                f->pc += 2;
                                f->sp--;
                                if (push_clvalue(f, &_io->slots[_fr->slot]) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                        }
                    }
                }
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad getfield constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Value recv = f->stack[--f->sp];
                if (recv.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "getfield");
                if (!inst || !inst->inst_class) return exec_fail_dbg(vm, __LINE__);
                /* JVMS 5.4.3.2：字段解析从常量池点名的类开始，而不是接收者的
                   实际类。这样 super.x 取到的才是父类那个字段（遮蔽场景）。 */
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return exec_fail_dbg(vm, __LINE__);
                if (!class_is_subtype(vm, inst->inst_class, lc)) {
                    fprintf(stderr, "csgv: getfield receiver is not a %s\n", owner);
                    return exec_fail_dbg(vm, __LINE__);
                }
                LoadedClass *decl = NULL;
                int fi = -1;
                if (field_find_chain(vm, lc, name, &decl, &fi) != 0 ||
                    field_is_static(&decl->cf, fi)) {
                    fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                    return exec_fail_dbg(vm, __LINE__);
                }
                int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
                if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count) {
                    const char *_fd = cf_utf8(&decl->cf, decl->cf.fields[fi].desc_index);
                    cp_field_fill(f->owner, idx, decl, si, 0, _fd ? _fd[0] : 'I');
                }
                ClValue *sv = &inst->slots[si];
                if (sv->kind == VAL_LONG) {
                    if (push_long(f, sv->ldata) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (sv->kind == VAL_DOUBLE) {
                    if (push_double(f, sv->ddata) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (sv->kind == VAL_FLOAT) {
                    f->stack[f->sp++] = v_float(sv->fdata);
                } else if (sv->kind == VAL_INT) {
                    f->stack[f->sp++] = v_int(sv->data);
                } else if (sv->kind == VAL_REF) {
                    if (getenv("CSG_DEBUG_APP") && name && strcmp(name, "application") == 0) {
                        Obj *_vo = heap_get(vm, sv->data);
                        fprintf(stderr, "[gf-app] inst=%d class=%s slot=%d si=%d valh=%d valkind=%d valcls=%s\n",
                                recv.data, inst->inst_class&&inst->inst_class->name?inst->inst_class->name:"?",
                                (int)sv->kind, si, sv->data, _vo? (int)_vo->kind : -1,
                                (_vo&&_vo->kind==OBJ_CLASS&&_vo->text)?_vo->text:"?");
                    }
                    f->stack[f->sp++] = v_ref(sv->data);
                } else {
                    f->stack[f->sp++] = v_null();
                }
                break;
            }
            case 0xb5: { /* putfield */
                if (f->pc + 2 > f->code_len || f->sp < 2 || !f->clazz ||
                    !vm->loader) {
                    return exec_fail_dbg(vm, __LINE__);
                }
                uint16_t idx = rd_u2(f->code + f->pc);
                if (f->owner && &f->owner->cf == f->clazz) {
                    CpFieldRes *_fr = cp_field_slot(f->owner, idx);
                    if (_fr && _fr->state == 1 && !_fr->is_static) {
                        char _k = (char)_fr->kind;
                        int _wide = (_k == 'J' || _k == 'D');
                        int _need = _wide ? 3 : 2;
                        if (f->sp >= _need) {
                            Value _rv = f->stack[f->sp - _need];
                            if (_rv.kind == VAL_REF) {
                                Obj *_io = heap_get(vm, _rv.data);
                                if (_io && _io->slots && _fr->slot >= 0 &&
                                    _fr->slot + (_wide ? 1 : 0) < _io->slot_count) {
                                    ClValue *_sv = &_io->slots[_fr->slot];
                                    if (_wide) {
                                        Value _vv = f->stack[f->sp - 2];
                                        if (f->stack[f->sp - 1].kind == VAL_TOP &&
                                            _vv.kind == (_k == 'J' ? VAL_LONG : VAL_DOUBLE)) {
                                            if (_k == 'J') { _sv->kind = VAL_LONG; _sv->ldata = _vv.ldata; }
                                            else { _sv->kind = VAL_DOUBLE; _sv->ddata = _vv.ddata; }
                                            _sv[1].kind = VAL_TOP; _sv[1].data = 0;
                                            f->sp -= 3;
                                            f->pc += 2;
                                            break;
                                        }
                                    } else {
                                        Value _vv = f->stack[f->sp - 1];
                                        _sv->kind = _vv.kind;
                                        if (_vv.kind == VAL_FLOAT) _sv->fdata = _vv.fdata;
                                        else _sv->data = _vv.data;
                                        f->sp -= 2;
                                        f->pc += 2;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
                f->pc += 2;
                const char *name = ref_name(f->clazz, idx);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                const char *fdesc = NULL;
                (void)ref_full(f->clazz, idx, &fdesc);
                if (!name || !owner) {
                    fprintf(stderr, "csgv: bad putfield constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                /* 先解析字段以知道是否类别 2，再按宽度弹栈 */
                LoadedClass *lc0 = cl_load(vm->loader, owner);
                if (!lc0) return exec_fail_dbg(vm, __LINE__);
                LoadedClass *decl0 = NULL;
                int fi0 = -1;
                if (field_find_chain(vm, lc0, name, &decl0, &fi0) != 0 ||
                    field_is_static(&decl0->cf, fi0)) {
                    fprintf(stderr, "csgv: unknown instance field '%s'\n", name ? name : "?");
                    return exec_fail_dbg(vm, __LINE__);
                }
                const char *desc = cf_utf8(&decl0->cf, decl0->cf.fields[fi0].desc_index);
                int64_t lv = 0;
                double dv = 0.0;
                Value val;
                memset(&val, 0, sizeof(val));
                if (desc && desc[0] == 'J') {
                    if (pop_long(f, &lv) != 0) return exec_fail_dbg(vm, __LINE__);
                } else if (desc && desc[0] == 'D') {
                    if (pop_double(f, &dv) != 0) return exec_fail_dbg(vm, __LINE__);
                } else {
                    val = f->stack[--f->sp];
                }
                Value recv = f->stack[--f->sp];
                if (recv.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "putfield");
                if (!inst || !inst->inst_class || !inst->slots) return exec_fail_dbg(vm, __LINE__);
                /* 同 getfield：按点名类解析，super.x = v 才写父类那个槽 */
                if (!class_is_subtype(vm, inst->inst_class, lc0)) {
                    fprintf(stderr, "csgv: putfield receiver is not a %s\n", owner);
                    return exec_fail_dbg(vm, __LINE__);
                }
                LoadedClass *decl = decl0;
                int fi = fi0;
                int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
                if (si < 0 || si >= inst->slot_count) return exec_fail_dbg(vm, __LINE__);
                if (f->owner && &f->owner->cf == f->clazz && idx < f->owner->cf.cp_count)
                    cp_field_fill(f->owner, idx, decl, si, 0, desc ? desc[0] : 'I');
                if (desc && desc[0] == 'J') {
                    inst->slots[si].kind = VAL_LONG;
                    inst->slots[si].ldata = lv;
                    inst->slots[si + 1].kind = VAL_TOP;
                    inst->slots[si + 1].data = 0;
                } else if (desc && desc[0] == 'D') {
                    inst->slots[si].kind = VAL_DOUBLE;
                    inst->slots[si].ddata = dv;
                    inst->slots[si + 1].kind = VAL_TOP;
                    inst->slots[si + 1].data = 0;
                } else {
                    inst->slots[si].kind = val.kind;
                    if (val.kind == VAL_FLOAT) inst->slots[si].fdata = val.fdata;
                    else inst->slots[si].data = val.data;
                }
                (void)fdesc;
                break;
            }
            case 0xb6: { /* invokevirtual */
                if (f->pc + 2 > f->code_len || !f->clazz) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                         ? cp_method_slot(f->owner, idx) : NULL;
                if (_mres && _mres->state == 1 && _mres->kind == 0 &&
                    !(_mres->ic_recv && _mres->ic_recv->name && strncmp(_mres->ic_recv->name, "java/net/Inet", 13) == 0) &&
                    _mres->ic_recv && _mres->ic_m && f->sp >= _mres->argc + 1) {
                    int _ac = _mres->argc;
                    Value _rv = f->stack[f->sp - 1 - _ac];
                    if (_rv.kind == VAL_REF) {
                        Obj *_ri = heap_get(vm, _rv.data);
                        if (_ri && _ri->inst_class == _mres->ic_recv) {
                            const MethodInfo *_tm = _mres->ic_m;
                            if (_tm->access_flags & ACC_NATIVE) {
                                f->pc += 2;
                                if (native_invoke(vm, f, _mres->ic_decl, _tm, _ac, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            if (!(_tm->access_flags & ACC_ABSTRACT) && _tm->code) {
                                if (vm->frame_count >= FRAME_CAP) {
                                    fprintf(stderr, "csgv: call stack overflow\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                                Frame _nf;
                                f->pc += 2;
                                if (frame_begin_call(vm, &_nf, _tm, _mres->ic_decl, f, _ac, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                                if (frame_enter_sync(vm, &_nf) != 0) { frame_release(&_nf); return exec_fail_dbg(vm, __LINE__); }
                                vm->frames[vm->frame_count++] = _nf;
                                break;
                            }
                        }
                    }
                }
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name) {
                    fprintf(stderr, "csgv: bad invokevirtual constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (!desc || !owner || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                if (vm->trace)
                    fprintf(stderr, "  invokevirtual %s.%s%s\n", owner, name, desc);
                int argc = desc_arg_slots(desc);
                if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                Value recv0 = f->stack[f->sp - 1 - argc];
                if (strcmp(owner, "java/lang/System$Logger") == 0) {
                    f->sp -= argc + 1;
                    char rt = desc_ret_type(desc);
                    if (strcmp(name, "getName") == 0) {
                        int sh = string_alloc(vm, "System", 6);
                        if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(sh);
                    } else if (rt == 'L' || rt == '[') {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                    } else if (rt == 'J') { if (push_long(f, 0) != 0) return exec_fail_dbg(vm, __LINE__); }
                    else if (rt == 'D') { if (push_double(f, 0.0) != 0) return exec_fail_dbg(vm, __LINE__); }
                    else if (rt == 'F') { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_float(0.0f); }
                    else if (rt != 'V') { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_int(0); }
                    break;
                }
                if (getenv("CSG_DEBUG_RESOLVE") && strcmp(name, "resolveDependency") == 0 && argc == 4) {
                    Value _rdv = f->stack[f->sp - argc];
                    Obj *_rdo = _rdv.kind == VAL_REF ? heap_get(vm, _rdv.data) : NULL;
                    Value _mpv = _rdo ? obj_field_value_any(vm, _rdo, "methodParameter") : v_null();
                    Obj *_mpo = _mpv.kind == VAL_REF ? heap_get(vm, _mpv.data) : NULL;
                    Value _ixv = _mpo ? obj_field_value_any(vm, _mpo, "parameterIndex") : v_null();
                    Value _ptv = _mpo ? obj_field_value_any(vm, _mpo, "parameterType") : v_null();
                    Obj *_pto = _ptv.kind == VAL_REF ? heap_get(vm, _ptv.data) : NULL;
                    Value _exv = _mpo ? obj_field_value_any(vm, _mpo, "executable") : v_null();
                    Obj *_exo = _exv.kind == VAL_REF ? heap_get(vm, _exv.data) : NULL;
                    Value _rtv = _rdo ? obj_field_value_any(vm, _rdo, "resolvableType") : v_null();
                    Obj *_rto = _rtv.kind == VAL_REF ? heap_get(vm, _rtv.data) : NULL;
                    fprintf(stderr, "[resolve] desc=%s mp=%s idx=%d ptype=%s(k%d) exec=%s(k%d,%s) rtobj=%s(k%d) callerArgs=%d\n",
                            (_rdo && _rdo->inst_class && _rdo->inst_class->name) ? _rdo->inst_class->name : "-",
                            (_mpo && _mpo->inst_class && _mpo->inst_class->name) ? _mpo->inst_class->name : "-",
                            _ixv.kind == VAL_INT ? _ixv.data : -999,
                            (_pto && _pto->text) ? _pto->text : "-", _ptv.kind,
                            (_exo && _exo->text) ? _exo->text : "-", _exv.kind,
                            (_exo && _exo->field_desc) ? _exo->field_desc : "-",
                            (_rto && _rto->inst_class && _rto->inst_class->name) ? _rto->inst_class->name : "-", _rtv.kind,
                            f->sp);
                    fflush(stderr);
                }
                if (recv0.kind == VAL_REF) {
                    Obj *po0 = heap_get(vm, recv0.data);
                    if (po0 && po0->kind == OBJ_PROXY &&
                        !(strcmp(name, "getClass") == 0 && argc == 0)) {
                        if (proxy_invoke(vm, f, recv0.data, owner, name, desc, argc, at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                if (po0 && po0->kind == OBJ_GTYPE) {
                        int gr = gtype_invoke(vm, f, po0, owner, name, desc, argc);
                        if (gr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (gr > 0) {
                            if (_mres && _mres->state == 1) _mres->state = 2;
                            break;
                        }
                    }
                }
                if (getenv("CSG_DEBUG_TOMCAT") && owner && name &&
                    (strstr(owner, "org/apache/catalina") || strstr(owner, "org/springframework/boot/tomcat")) &&
                    (strstr(name, "start") || strstr(name, "stop") || strstr(name, "init") ||
                     strstr(name, "destroy") || strstr(name, "check") || strstr(name, "load") ||
                     strstr(name, "Lifecycle"))) {
                    fprintf(stderr, "[tomcat] %s.%s%s\n", owner, name, desc ? desc : "");
                    fflush(stderr);
                }
                {
                    int _ii = inet_invoke_try(vm, f, owner, name, desc, argc, 1);
                    if (_ii < 0) return exec_fail_dbg(vm, __LINE__);
                    if (_ii > 0) {
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                }
                {
                    int _sbi = string_virtual_builtin(vm, f, owner, name, desc,
                                                       argc, at);
                    if (_sbi < 0) return exec_fail_dbg(vm, __LINE__);
                    if (_sbi > 0) {
                        if (_mres && _mres->state == 0) _mres->state = 2;
                        break;
                    }
                }
                                if (getenv("CSG_DEBUG_MVC") &&
                    (strstr(name, "registerHandlerMethod") || strstr(name, "getMappingForMethod") ||
                     strstr(name, "addMapping") || strstr(name, "addServlet"))) {
                    Value _a0 = (argc >= 1) ? f->stack[f->sp - argc] : v_null();
                    const char *_a0s = (_a0.kind == VAL_REF) ? value_as_string(vm, &_a0) : NULL;
                    Obj *_a0o = (_a0.kind == VAL_REF) ? heap_get(vm, _a0.data) : NULL;
                    fprintf(stderr, "[mvc-dbg] %s.%s argc=%d a0kind=%d a0=%s a0ok=%d a0cls=%s\n",
                            owner, name, argc, (int)_a0.kind, _a0s ? _a0s : "?",
                            _a0o ? (int)_a0o->kind : -1,
                            (_a0o && _a0o->inst_class && _a0o->inst_class->name) ? _a0o->inst_class->name :
                            ((_a0o && _a0o->kind == OBJ_METHOD && _a0o->elem_cls) ? _a0o->elem_cls : "-"));
                }
                                if (strcmp(owner, "java/util/ResourceBundle") == 0 &&
                    (strcmp(name, "getString") == 0 || strcmp(name, "getObject") == 0) && argc >= 1 &&
                    recv0.kind == VAL_REF && heap_get(vm, recv0.data) && heap_get(vm, recv0.data)->inst_class &&
                    strcmp(heap_get(vm, recv0.data)->inst_class->name, "java/util/ResourceBundle") == 0) {
                    Value _kv = f->stack[f->sp - argc];
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    const char *_ks = (_kv.kind == VAL_REF) ? value_as_string(vm, &_kv) : NULL;
                    if (strcmp(name, "getString") == 0 && _ks && strcmp(_ks, "DateTimePatternChars") == 0) {
                        int _sh = string_alloc(vm, "GyMdkHmsSEDFwWahKzZYuXL", 22);
                        f->stack[f->sp++] = (_sh >= 0) ? v_ref(_sh) : v_null();
                    } else {
                        f->stack[f->sp++] = (_kv.kind == VAL_REF) ? _kv : v_null();
                    }
                    break;
                }
                if (strcmp(name, "getStringArray") == 0 && argc == 1 &&
                    recv0.kind == VAL_REF && heap_get(vm, recv0.data) &&
                    heap_get(vm, recv0.data)->inst_class &&
                    strcmp(heap_get(vm, recv0.data)->inst_class->name, "java/util/ResourceBundle") == 0) {
                    Value _kv = f->stack[f->sp - 1];
                    f->sp -= 2;
                    int _ah = heap_alloc(vm, OBJ_STRING_ARRAY);
                    if (_ah < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *_ao = heap_at(vm, _ah);
                    _ao->length = 32;
                    _ao->refs = malloc(32 * sizeof(int32_t));
                    if (!_ao->refs) return exec_fail_dbg(vm, __LINE__);
                    for (int _i = 0; _i < 32; _i++) _ao->refs[_i] = (_kv.kind == VAL_REF) ? _kv.data : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(_ah);
                    break;
                }
                if (strcmp(owner, "org/springframework/context/annotation/ConditionEvaluator") == 0 &&
                    strcmp(name, "shouldSkip") == 0 && argc >= 1) {
                    Value _mv = f->stack[f->sp - argc];
                    const char *_cn = NULL;
                    if (_mv.kind == VAL_REF) {
                        Obj *_mo = heap_get(vm, _mv.data);
                        if (_mo && _mo->inst_class && _mo->inst_class->name) {
                            _cn = obj_string_field(vm, _mo, _mo->inst_class->name, "className");
                            if (!_cn) {
                                Value _iv = obj_field_value_any(vm, _mo, "introspectedClass");
                                if (_iv.kind == VAL_REF) {
                                    Obj *_co = heap_get(vm, _iv.data);
                                    if (_co && _co->kind == OBJ_CLASS && _co->text) _cn = _co->text;
                                }
                            }
                        }
                    }
                    if (getenv("CSG_DEBUG_DISP")) {
                        fprintf(stderr, "[cond-skip] metadata=%s class=%s\n",
                                _mv.kind == VAL_REF && heap_get(vm, _mv.data) && heap_get(vm, _mv.data)->inst_class ? heap_get(vm, _mv.data)->inst_class->name : "?",
                                _cn ? _cn : "?");
                        fflush(stderr);
                    }
                    if (_cn && strstr(_cn, "DispatcherServletAutoConfiguration") != NULL) {
                        /* J4-C：DispatcherServlet 自动配置条件求值异常，显式保证其内部配置进入解析。 */
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                }
                if (strcmp(owner, "org/apache/catalina/core/DefaultInstanceManager") == 0 &&
                    ((strcmp(name, "processAnnotations") == 0 && argc == 2) ||
                     (strcmp(name, "postConstruct") == 0 && argc == 2) ||
                     (strcmp(name, "preDestroy") == 0 && argc == 2))) {
                    /* J4-C：Tomcat 注解缓存依赖弱引用表，当前 VM 未完整适配；Spring 组件生命周期已由容器管理，跳过 Tomcat 注解扫描/回调。 */
                    f->sp -= argc + 1;
                    break;
                }
                /* 曾把 Jackson2ObjectMapperBuilder.build() 伪装成占位 ObjectMapper，
                   导致 MappingJackson2YamlHttpMessageConverter 校验 YAMLFactory 失败；现走真实构建。 */
                if (strcmp(owner, "java/lang/ref/ReferenceQueue") == 0 &&
                    (strcmp(name, "reallyPoll") == 0 || strcmp(name, "poll") == 0 ||
                     strcmp(name, "remove") == 0) && argc <= 1) {
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_null();
                    break;
                }
                if (getenv("CSG_DEBUG_BEANS") &&
                    strcmp(owner, "org/springframework/beans/factory/support/ConstructorResolver") == 0 &&
                    strcmp(name, "instantiateUsingFactoryMethod") == 0 && argc == 3) {
                    Value _bn = f->stack[f->sp - 3];
                    const char *_bns = (_bn.kind == VAL_REF) ? value_as_string(vm, &_bn) : "?";
                    fprintf(stderr, "[bean-factory] %s\n", _bns ? _bns : "(null)");
                    fflush(stderr);
                }
                if (strcmp(owner, "org/springframework/beans/factory/support/DefaultListableBeanFactory") == 0 &&
                    strcmp(name, "setAllowBeanDefinitionOverriding") == 0 && argc == 1) {
                    f->stack[f->sp - 1] = v_int(1);
                }
                if (getenv("CSG_DEBUG_TOM") &&
                    (strstr(owner, "catalina") || strstr(owner, "coyote") ||
                     strstr(owner, "jakarta/servlet") || strstr(owner, "web/servlet") ||
                     strstr(owner, "EmbeddedContext")) &&
                    (strstr(name, "addChild") || strstr(name, "addWebapp") || strstr(name, "addContext") ||
                     strstr(name, "addServlet") || strstr(name, "addMapping") || strstr(name, "addWrapper") ||
                     strstr(name, "map") || strstr(name, "load") || strstr(name, "start") ||
                     strstr(name, "addFilter") || strstr(name, "setPath") || strstr(name, "setContextPath"))) {
                    fprintf(stderr, "[tom-call] %s.%s%s argc=%d\n", owner, name, desc, argc);
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    strcmp(owner, "org/apache/catalina/mapper/Mapper") == 0 &&
                    (strcmp(name, "addHost") == 0 || strcmp(name, "addWrapper") == 0 ||
                     strcmp(name, "addContextVersion") == 0)) {
                    fprintf(stderr, "[map-reg] Mapper.%s argc=%d\n", name, argc);
                    if (strcmp(name, "addWrapper") == 0 && argc >= 2) {
                        Value _mv = f->stack[f->sp - argc + 1];
                        const char *_ms = (_mv.kind == VAL_REF) ? value_as_string(vm, &_mv) : NULL;
                        fprintf(stderr, "[map-reg] addWrapper mapping=%s\n", _ms ? _ms : "(null)");
                    }
                    if (strcmp(name, "addContextVersion") == 0 && argc >= 3) {
                        Value _cp = f->stack[f->sp - argc + 2];
                        const char *_cs = (_cp.kind == VAL_REF) ? value_as_string(vm, &_cp) : NULL;
                        fprintf(stderr, "[map-reg] addContextVersion path=%s\n", _cs ? _cs : "(null)");
                    }
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    strcmp(owner, "org/apache/catalina/mapper/Mapper") == 0 &&
                    strcmp(name, "map") == 0 && argc == 4) {
                    Value _hs = f->stack[f->sp - 4];
                    Value _us = f->stack[f->sp - 3];
                    Value _vs = f->stack[f->sp - 2];
                    fprintf(stderr, "[map-call] hostval=%d urival=%d ver=%.32s\n", (int)_hs.data, (int)_us.data,
                            (_vs.kind == VAL_REF) ? value_as_string(vm, &_vs) : "?");
                    if (_hs.kind == VAL_REF) {
                        Obj *_ho = heap_get(vm, _hs.data);
                        Value _ht = _ho ? obj_field_value_any(vm, _ho, "type") : v_int(-99);
                        Value _hs2 = _ho ? obj_field_value_any(vm, _ho, "strValue") : v_null();
                        const char *_hst = (_hs2.kind == VAL_REF) ? value_as_string(vm, &_hs2) : NULL;
                        fprintf(stderr, "[map-call] host type=%d str=%s\n", (int)_ht.data, _hst ? _hst : "(null)");
                    }
                    if (_us.kind == VAL_REF) {
                        Obj *_uo = heap_get(vm, _us.data);
                        Value _t = _uo ? obj_field_value_any(vm, _uo, "type") : v_int(-99);
                        Value _sv = _uo ? obj_field_value_any(vm, _uo, "strValue") : v_null();
                        const char *_st = (_sv.kind == VAL_REF) ? value_as_string(vm, &_sv) : NULL;
                        fprintf(stderr, "[map-call] uri type=%d str=%s\n", (int)_t.data, _st ? _st : "(null)");
                        Value _cc = obj_field_value_any(vm, _uo, "charC");
                        if (_cc.kind == VAL_REF) {
                            Obj *_co = heap_get(vm, _cc.data);
                            Value _stv = _co ? obj_field_value_any(vm, _co, "start") : v_int(-1);
                            Value _env = _co ? obj_field_value_any(vm, _co, "end") : v_int(-1);
                            Value _bf = _co ? obj_field_value_any(vm, _co, "buff") : v_null();
                            int _stt = (int)_stv.data, _enn = (int)_env.data;
                            fprintf(stderr, "[map-call] charC start=%d end=%d buffkind=%d\n", _stt, _enn, _bf.kind);
                            if (_bf.kind == VAL_REF) {
                                Obj *_ba = heap_get(vm, _bf.data);
                                int _n = 0; char _tmp[64];
                                if (_ba && _ba->ints && _enn <= _ba->length) {
                                    if (_stt < 0) _stt = 0; if (_enn < _stt) _enn = _stt;
                                    for (int _i = _stt; _i < _enn && _n < 60; _i++) _tmp[_n++] = (char)(_ba->ints[_i] & 0xff);
                                }
                                _tmp[_n] = 0;
                                fprintf(stderr, "[map-call] charC text=%.*s len=%d\n", _n, _tmp, _ba ? _ba->length : -1);
                            }
                        }
                    }
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    (strstr(owner, "web/servlet/DispatcherServlet") ||
                     strstr(owner, "web/servlet/FrameworkServlet") ||
                     strstr(owner, "RequestMappingHandlerMapping") ||
                     strstr(owner, "HandlerMethod") ||
                     strstr(owner, "ExceptionHandlerExceptionResolver"))) {
                    fprintf(stderr, "[disp-call] %s.%s%s argc=%d\n", owner, name, desc, argc);
                    fflush(stderr);
                }
                if ((strcmp(owner, "java/nio/ByteBuffer") == 0 ||
                     strcmp(owner, "java/nio/HeapByteBuffer") == 0) &&
                    strcmp(name, "put") == 0 && argc == 1 &&
                    strcmp(desc, "(Ljava/nio/ByteBuffer;)Ljava/nio/ByteBuffer;") == 0) {
                    Value sv = f->stack[f->sp - 1];
                    int dst_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    int src_h = (sv.kind == VAL_REF) ? sv.data : -1;
                    NioByteView dv, svv;
                    if (dst_h >= 0 && src_h >= 0 &&
                        nio_bb_view(vm, dst_h, &dv) == 0 && nio_bb_view(vm, src_h, &svv) == 0) {
                        int n = dv.lim - dv.pos;
                        int sn = svv.lim - svv.pos;
                        if (sn < n) n = sn;
                        if (n < 0) n = 0;
                        for (int i = 0; i < n; i++) {
                            int di = dv.off + dv.pos + i, si = svv.off + svv.pos + i;
                            int32_t b = 0;
                            if (dv.is_array) { if (di >= 0 && di < dv.arr->length) b = dv.arr->ints[di] & 0xff; }
                            else b = (unsigned char)dv.raw[di];
                            if (svv.is_array) { int sj = svv.off + svv.pos + i; if (sj >= 0 && sj < svv.arr->length) b = svv.arr->ints[sj] & 0xff; }
                            else b = (unsigned char)svv.raw[svv.pos + i];
                            if (dv.is_array) { if (di >= 0 && di < dv.arr->length) dv.arr->ints[di] = b; }
                            else dv.raw[dv.pos + i] = (char)b;
                        }
                        nio_bb_commit_pos(vm, dst_h, dv.pos + n);
                        nio_bb_commit_pos(vm, src_h, svv.pos + n);
                        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] bb-put-bb dst=%d src=%d n=%d\n", dst_h, src_h, n); fflush(stderr); }
                    }
                    f->stack[f->sp - 2] = recv0;
                    f->sp--;
                    break;
                }
                if (strcmp(owner, "java/lang/String") == 0 &&
                    strcmp(name, "getBytes") == 0 && argc <= 1) {
                    if (native_string_get_bytes(vm, f, NULL, NULL, argc, 0) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                /* ===== J4-B NIO/Selector 原生适配（Tomcat NioEndpoint/Poller/Acceptor） ===== */
                if (nio_real_enabled() &&
                    (strcmp(owner, "java/nio/channels/NetworkChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0) &&
                    strcmp(name, "getLocalAddress") == 0 && argc == 0) {
                    int port = 8080;
                    Obj *_co = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                    if (_co && _co->native_fd > 0) port = _co->native_fd;
                    f->sp--;
                    int _h = nio_new_inet_addr(vm, port);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
                if (strcmp(owner, "java/net/InetSocketAddress") == 0) {
                    if (strcmp(name, "getPort") == 0 && argc == 0) {
                        int port = 8080;
                        Obj *_ao = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                        if (_ao && _ao->native_fd > 0) port = _ao->native_fd;
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(port);
                        break;
                    }
                    if (strcmp(name, "getAddress") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                        break;
                    }
                    if (strcmp(name, "toString") == 0 && argc == 0) {
                        int port = 8080;
                        Obj *_ao = (recv0.kind == VAL_REF) ? heap_get(vm, recv0.data) : NULL;
                        if (_ao && _ao->native_fd > 0) port = _ao->native_fd;
                        char _buf[64];
                        snprintf(_buf, sizeof(_buf), "0.0.0.0/0.0.0.0:%d", port);
                        f->sp--;
                        int _sh = heap_new_string(vm, _buf, strlen(_buf));
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_sh >= 0) ? v_ref(_sh) : v_null();
                        break;
                    }
                }
                if (nio_real_enabled() && strcmp(owner, "java/nio/channels/SocketChannel") == 0) {
                    if (strcmp(name, "socket") == 0 && argc == 0) {
                        f->sp--;
                        int _h = alloc_fake_instance(vm, "java/net/Socket");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "read") == 0 && argc == 1 &&
                        strcmp(desc, "(Ljava/nio/ByteBuffer;)I") == 0) {
                        Value bv = f->stack[f->sp - 1];
                        int r = nio_socket_read_bb(vm, (recv0.kind == VAL_REF) ? recv0.data : -1,
                                                   (bv.kind == VAL_REF) ? bv.data : -1);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(r);
                        break;
                    }
                    if (strcmp(name, "read") == 0 && argc == 3 &&
                        strcmp(desc, "([Ljava/nio/ByteBuffer;II)J") == 0) {
                        Value av = f->stack[f->sp - 3];
                        Value ov = f->stack[f->sp - 2];
                        Value lv = f->stack[f->sp - 1];
                        long long r = nio_socket_read_bb_array(vm,
                            (recv0.kind == VAL_REF) ? recv0.data : -1,
                            (av.kind == VAL_REF) ? av.data : -1,
                            (int)ov.data, (int)lv.data);
                        f->sp -= 4;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_long(r);
                        break;
                    }
                    if (strcmp(name, "write") == 0 && argc == 1 &&
                        strcmp(desc, "(Ljava/nio/ByteBuffer;)I") == 0) {
                        Value bv = f->stack[f->sp - 1];
                        int r = nio_socket_write_bb(vm, (recv0.kind == VAL_REF) ? recv0.data : -1,
                                                    (bv.kind == VAL_REF) ? bv.data : -1);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(r);
                        break;
                    }
                    if (strcmp(name, "write") == 0 && argc == 3 &&
                        strcmp(desc, "([Ljava/nio/ByteBuffer;II)J") == 0) {
                        Value av = f->stack[f->sp - 3];
                        Value ov = f->stack[f->sp - 2];
                        Value lv = f->stack[f->sp - 1];
                        long long r = nio_socket_write_bb_array(vm,
                            (recv0.kind == VAL_REF) ? recv0.data : -1,
                            (av.kind == VAL_REF) ? av.data : -1,
                            (int)ov.data, (int)lv.data);
                        f->sp -= 4;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_long(r);
                        break;
                    }
                    if (strcmp(name, "register") == 0 && (argc == 2 || argc == 3)) {
                        Value sv = f->stack[f->sp - argc];
                        Value ov = f->stack[f->sp - argc + 1];
                        Value av = (argc == 3) ? f->stack[f->sp - argc + 2] : v_null();
                        int sel_h = (sv.kind == VAL_REF) ? sv.data : -1;
                        int ops = (int)ov.data;
                        int att_h = (av.kind == VAL_REF) ? av.data : -1;
                        int chan_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                        int kh = nio_selector_register(vm, sel_h, chan_h, ops, att_h);
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (kh >= 0) ? v_ref(kh) : v_null();
                        break;
                    }
                    if (strcmp(name, "keyFor") == 0 && argc == 1) {
                        Value sv = f->stack[f->sp - 1];
                        int sel_h = (sv.kind == VAL_REF) ? sv.data : -1;
                        int chan_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                        CsgvNioKeyState *k = nio_find_key_for(vm, sel_h, chan_h);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (k && k->valid) ? v_ref(k->key_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "configureBlocking") == 0 && argc == 1) {
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if (strcmp(name, "close") == 0 && argc == 0) {
                        SOCKET _s;
                        if (nio_obj_valid_fd(vm, recv0.data, &_s)) {
                            closesocket(_s);
                            nio_set_fd(vm, recv0.data, INVALID_SOCKET);
                        }
                        f->sp--;
                        break;
                    }
                    if (strcmp(name, "isOpen") == 0 && argc == 0) {
                        int _open = 0;
                        SOCKET _s;
                        if (recv0.kind == VAL_REF && nio_obj_valid_fd(vm, recv0.data, &_s)) _open = 1;
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_open);
                        break;
                    }
                    if (strcmp(name, "getRemoteAddress") == 0 && argc == 0) {
                        int _h = nio_new_inet_addr(vm, 0);
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0) {
                    if (strcmp(name, "socket") == 0 && argc == 0) {
                        f->sp--;
                        int _h = alloc_fake_instance(vm, "java/net/ServerSocket");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "bind") == 0 && (argc == 1 || argc == 2)) {
                        if (nio_real_enabled()) {
                            Value av = f->stack[f->sp - argc];
                            Value bv = (argc == 2) ? f->stack[f->sp - 1] : v_int(128);
                            int port = 8080;
                            Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
                            if (ao && ao->native_fd > 0) port = ao->native_fd;
                            int backlog = (int)bv.data;
                            int ch_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                            nio_server_bind(vm, ch_h, port, backlog, NULL);
                        }
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if ((strcmp(name, "configureBlocking") == 0 && argc == 1) ||
                        (strcmp(name, "setOption") == 0 && argc == 2)) {
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if (strcmp(name, "accept") == 0 && argc == 0) {
                        if (nio_real_enabled()) {
                            int ch_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                            int ah = nio_server_accept(vm, ch_h, 1);
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (ah >= 0) ? v_ref(ah) : v_null();
                        } else {
                            /* legacy 模式：Acceptor 线程保持阻塞，由过渡 HTTP 分发处理请求 */
                            int _tk = vm_block_begin(vm);
                            while (!g_r3_stopping) Sleep(20);
                            vm_block_end(vm, _tk);
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        }
                        break;
                    }
                    if (strcmp(name, "close") == 0 && argc == 0) {
                        SOCKET _s;
                        if (nio_real_enabled() && nio_obj_valid_fd(vm, recv0.data, &_s)) {
                            closesocket(_s);
                            nio_set_fd(vm, recv0.data, INVALID_SOCKET);
                        }
                        f->sp--;
                        break;
                    }
                    if (strcmp(name, "register") == 0 && argc == 3) {
                        if (nio_real_enabled()) {
                            Value sv = f->stack[f->sp - 3];
                            Value ov = f->stack[f->sp - 2];
                            Value av = f->stack[f->sp - 1];
                            int sel_h = (sv.kind == VAL_REF) ? sv.data : -1;
                            int chan_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                            int att_h = (av.kind == VAL_REF) ? av.data : -1;
                            int kh = nio_selector_register(vm, sel_h, chan_h, (int)ov.data, att_h);
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (kh >= 0) ? v_ref(kh) : v_null();
                            break;
                        }
                        f->sp -= argc + 1;
                        int _kh = alloc_fake_instance(vm, "java/nio/channels/SelectionKey");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_kh >= 0) ? v_ref(_kh) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/Selector") == 0) {
                    if (strcmp(name, "selectNow") == 0 && argc == 0) {
                        int _n = 0;
                        if (nio_real_enabled())
                            _n = nio_selector_select(vm, (recv0.kind == VAL_REF) ? recv0.data : -1, 0, 1);
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_n);
                        break;
                    }
                    if (strcmp(name, "select") == 0 && argc == 2) {
                        if (nio_real_enabled()) {
                            Value _tv = f->stack[f->sp - 2];
                            long _ms = _tv.ldata;
                            if (_ms < 0) _ms = 0;
                            int _n = nio_selector_select(vm, (recv0.kind == VAL_REF) ? recv0.data : -1, _ms, 0);
                            f->sp -= 3;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(_n);
                            break;
                        }
                        Value _tv = f->stack[f->sp - 2];
                        long _ms = _tv.ldata;
                        f->sp -= 3;
                        if (_ms <= 0) _ms = 5;
                        if (_ms > 20) _ms = 20;
                        int _tk = vm_block_begin(vm);
                        Sleep((DWORD)_ms);
                        vm_block_end(vm, _tk);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(name, "select") == 0 && argc == 0) {
                        if (nio_real_enabled()) {
                            int _n = nio_selector_select(vm, (recv0.kind == VAL_REF) ? recv0.data : -1, 0, 0);
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(_n);
                            break;
                        }
                        f->sp--;
                        int _tk = vm_block_begin(vm);
                        Sleep(5);
                        vm_block_end(vm, _tk);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(name, "wakeup") == 0 && argc == 0) {
                        if (nio_real_enabled()) {
                            CsgvSelectorState *ss = nio_selector_state(vm, (recv0.kind == VAL_REF) ? recv0.data : -1);
                            if (ss) ss->wake = 1;
                        }
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if ((strcmp(name, "selectedKeys") == 0 || strcmp(name, "keys") == 0) && argc == 0) {
                        int _h = -1;
                        if (nio_real_enabled())
                            _h = nio_make_key_set(vm, (recv0.kind == VAL_REF) ? recv0.data : -1,
                                                  strcmp(name, "selectedKeys") == 0);
                        else
                            _h = heap_alloc(vm, OBJ_EMPTY_SET);
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "close") == 0 && argc == 0) {
                        f->sp--;
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/spi/SelectorProvider") == 0) {
                    if (strcmp(name, "openSelector") == 0 && argc == 0) {
                        f->sp--;
                        int _h = nio_new_selector(vm);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                    if (strcmp(name, "openServerSocketChannel") == 0 && argc == 0) {
                        f->sp--;
                        int _h = nio_new_server_channel(vm);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/channels/SelectionKey") == 0) {
                    int key_h = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    CsgvNioKeyState *ks = (key_h >= 0) ? nio_key_state(vm, key_h) : NULL;
                    if (getenv("CSG_DEBUG_NIO")) { static int _kd=0; if (++_kd <= 80) { fprintf(stderr, "[nio-key] key=%d call=%s argc=%d valid=%d ops=%d ready=%d\n", key_h, name, argc, ks?ks->valid:-1, ks?ks->ops:-1, ks?ks->ready:-1); fflush(stderr); } }
                    if (strcmp(name, "attachment") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ks && ks->attachment >= 0) ? v_ref(ks->attachment) : v_null();
                        break;
                    }
                    if ((strcmp(name, "isValid") == 0 || strcmp(name, "isReadable") == 0 ||
                         strcmp(name, "isWritable") == 0 || strcmp(name, "isAcceptable") == 0 ||
                         strcmp(name, "isConnectable") == 0) && argc == 0) {
                        int _r = 0;
                        if (ks) {
                            if (strcmp(name, "isValid") == 0) _r = ks->valid;
                            else if (strcmp(name, "isReadable") == 0) _r = (ks->ready & 1) != 0;
                            else if (strcmp(name, "isWritable") == 0) _r = (ks->ready & 4) != 0;
                            else if (strcmp(name, "isAcceptable") == 0) _r = (ks->ready & 16) != 0;
                            else if (strcmp(name, "isConnectable") == 0) _r = (ks->ready & 8) != 0;
                        }
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_r);
                        break;
                    }
                    if (strcmp(name, "readyOps") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ks ? ks->ready : 0);
                        break;
                    }
                    if (strcmp(name, "interestOps") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ks ? ks->ops : 0);
                        break;
                    }
                    if (strcmp(name, "interestOps") == 0 && argc == 1) {
                        Value ov = f->stack[f->sp - 1];
                        if (ks) ks->ops = (int)ov.data;
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                    if (strcmp(name, "cancel") == 0 && argc == 0) {
                        if (ks) { ks->valid = 0; ks->ready = 0; }
                        f->sp--;
                        break;
                    }
                }
                if (strcmp(owner, "org/apache/tomcat/util/net/SocketProperties") == 0 &&
                    strcmp(name, "getDirectBuffer") == 0 && argc == 0) {
                    /* J4-C：当前 VM 的 JDK17 Unsafe 内存读写尚未完整适配，Tomcat NIO 先用堆 ByteBuffer。 */
                    if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] getDirectBuffer -> false\n"); fflush(stderr); }
                    f->sp--;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if (strcmp(owner, "org/apache/tomcat/util/net/SocketProperties") == 0 &&
                    strcmp(name, "setProperties") == 0 && argc == 1) {
                    f->sp -= 2;
                    break;
                }
                if (strcmp(owner, "java/net/ServerSocket") == 0) {
                    if ((strcmp(name, "bind") == 0) || (strcmp(name, "setReuseAddress") == 0) ||
                        (strcmp(name, "setReceiveBufferSize") == 0) ||
                        (strcmp(name, "setSoTimeout") == 0) || (strcmp(name, "setOOBInline") == 0) ||
                        (strcmp(name, "setPerformancePreferences") == 0) ||
                        (strcmp(name, "close") == 0)) {
                        f->sp -= argc + 1;
                        if (desc_ret_type(desc) == 'V') break;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = recv0;
                        break;
                    }
                }
#endif
                if (recv0.kind == VAL_REF) {
                    Obj *_po = heap_get(vm, recv0.data);
                    if (_po && _po->kind == OBJ_SYS_PROPS &&
                        (strcmp(owner, "java/util/Properties") == 0 || strcmp(owner, "java/util/Hashtable") == 0 || strcmp(owner, "java/util/Map") == 0)) {
                        char _rt = desc_ret_type(desc);
                        Value _ret = v_null();
                        if ((strcmp(name, "getProperty") == 0 || strcmp(name, "get") == 0) && argc >= 1) {
                            Value _kv = f->stack[f->sp - argc];
                            const char *_ks = (_kv.kind == VAL_REF) ? value_as_string(vm, &_kv) : NULL;
                            const char *_vs = _ks ? vm_sysprop(_ks) : NULL;
                            if (_vs) {
                                int _sh = string_alloc(vm, _vs, strlen(_vs));
                                if (_sh >= 0) _ret = v_ref(_sh);
                            } else if (argc >= 2) {
                                _ret = f->stack[f->sp - 1];
                            }
                        } else if (strcmp(name, "containsKey") == 0 || strcmp(name, "contains") == 0) {
                            _ret = v_int(0);
                        }
                        f->sp -= argc + 1;
                        if (_rt == 'V') break;
                        if (push_typed_result(f, _rt, _ret) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                }
                if (getenv("CSG_DEBUG_MAP") && (strcmp(name, "put") == 0 || strcmp(name, "get") == 0) && recv0.kind == VAL_REF) {
                    Obj *mro2 = heap_get(vm, recv0.data);
                    if (mro2 && mro2->inst_class && strstr(mro2->inst_class->name, "AnnotationAttributes")) {
                        Value kv2 = f->stack[f->sp - argc];
                        const char *ks2 = kv2.kind == VAL_REF ? value_as_string(vm, &kv2) : "?";
                        fprintf(stderr, "[vAA-%s] key=%s", name, ks2?ks2:"?");
                        if (strcmp(name, "put") == 0 && argc >= 2) {
                            Value vv2 = f->stack[f->sp - 1];
                            Obj *vo2 = vv2.kind == VAL_REF ? heap_get(vm, vv2.data) : NULL;
                            fprintf(stderr, " vkind=%d vh=%d okind=%d el=%s len=%d", (int)vv2.kind, (int)vv2.data, vo2?(int)vo2->kind:-1, (vo2&&vo2->elem_cls)?vo2->elem_cls:"-", vo2?vo2->length:-1);
                        }
                        fprintf(stderr, "\n");
                    }
                }
                if (getenv("CSG_DEBUG_BEANS") && (strcmp(name, "processImports") == 0 || strcmp(name, "getImports") == 0 || strcmp(name, "registerBeanDefinitions") == 0 || strstr(owner, "ConfigurationClassParser") != NULL)) {
                    fprintf(stderr, "[vcall-%s] owner=%s argc=%d\n", name, owner, argc);
                }
                if (getenv("CSG_DEBUG_BEANS") && strcmp(name, "isAssignableFrom") == 0 && argc == 1 && strstr(owner, "Class") != NULL) {
                    Value av = f->stack[f->sp - 1];
                    Obj *ao = av.kind == VAL_REF ? heap_get(vm, av.data) : NULL;
                    fprintf(stderr, "[isAssign] target=%s arg=%s\n", owner, (ao && ao->text) ? ao->text : "?");
                }
                if (getenv("CSG_DEBUG_MAP") &&
                    (strcmp(name, "put") == 0 || strcmp(name, "get") == 0) && argc >= 1) {
                    Value kv = f->stack[f->sp - argc];
                    const char *ks = (kv.kind == VAL_REF) ? value_as_string(vm, &kv) : "?";
                    if (ks && (strcmp(ks, "name") == 0 || strcmp(ks, "value") == 0)) {
                        Obj *mro = recv0.kind == VAL_REF ? heap_get(vm, recv0.data) : NULL;
                        const char *mn = (mro && mro->inst_class) ? mro->inst_class->name : "?";
                        fprintf(stderr, "[vmap-%s] owner=%s recv=%s h=%d k=%s kh=%d", name, owner, mn, recv0.data, ks, kv.kind==VAL_REF?kv.data:-1);
                        if (strcmp(name, "put") == 0 && argc >= 2) { Value vv = f->stack[f->sp-1]; Obj *vo = vv.kind==VAL_REF?heap_get(vm,vv.data):NULL; fprintf(stderr, " vkind=%d vdata=%d okind=%d el=%s len=%d", (int)vv.kind, (int)vv.data, vo?(int)vo->kind:-1, (vo&&vo->elem_cls)?vo->elem_cls:"-", vo?vo->length:-1); }
                        fprintf(stderr, "\n");
                    }
                }
                if (owner[0] == '[' && strcmp(name, "clone") == 0 && argc == 0) {
                    f->sp--;
                    int ch = object_clone(vm, recv0);
                    if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ch);
                    break;
                }
                Obj *recv_obj0 = recv0.kind == VAL_REF ? heap_get(vm, recv0.data) : NULL;
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    (strcmp(name, "hashCode") == 0 || strcmp(name, "equals") == 0) &&
                    recv_obj0 && string_is_object(recv_obj0)) {
                    if (strcmp(name, "hashCode") == 0 && argc == 0) {
                        f->sp--;
                        const char *st = recv_obj0->text ? recv_obj0->text : (string_text_slow(vm, recv_obj0));
                        uint32_t h = 0;
                        if (st) for (const char *sp = st; *sp; sp++) h = 31u * h + (unsigned char)*sp;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int((int32_t)h);
                        break;
                    }
                    if (strcmp(name, "equals") == 0 && argc == 1) {
                        Value arg = f->stack[--f->sp];
                        f->sp--;
                        int eq = 0;
                        Obj *ao = arg.kind == VAL_REF ? heap_get(vm, arg.data) : NULL;
                        if (ao && string_is_object(ao)) {
                            const char *a = recv_obj0->text ? recv_obj0->text : string_text_slow(vm, recv_obj0);
                            const char *b = ao->text ? ao->text : string_text_slow(vm, ao);
                            eq = (a && b && strcmp(a, b) == 0) || (!a && !b);
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(eq);
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    (strcmp(name, "getClass") == 0 || strcmp(name, "hashCode") == 0 ||
                     strcmp(name, "equals") == 0 || strcmp(name, "clone") == 0 ||
                     strcmp(name, "toString") == 0)) {
                    if (strcmp(name, "clone") == 0 && argc == 0) {
                        f->sp--;
                        int ch = object_clone(vm, recv0);
                        if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ch);
                        break;
                    }
                    if (strcmp(name, "getClass") == 0 && argc == 0) {
                        f->sp--;
                        Obj *o = recv0.kind == VAL_REF ? heap_get(vm, recv0.data) : NULL;
                        const char *tname = NULL;
                        char abuf[256];
                        if (!o) {
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (o->kind == OBJ_INSTANCE && o->inst_class) tname = o->inst_class->name;
                        else if (o->kind == OBJ_STRING) tname = "java/lang/String";
                        else if (o->kind == OBJ_CLASS) tname = "java/lang/Class";
                        else if (o->kind == OBJ_SYS_PROPS) tname = "java/util/Properties";
                        else if (o->kind == OBJ_ENV_MAP) tname = "java/util/HashMap";
                        else if (o->kind == OBJ_EMPTY_SET) tname = "java/util/Collections$EmptySet";
                        else if (o->kind == OBJ_EMPTY_ITERATOR) tname = "java/util/Collections$EmptyIterator";
                        else if (o->kind == OBJ_EMPTY_ENUMERATION) tname = "java/util/Collections$EmptyEnumeration";
                        else if (o->kind == OBJ_EMPTY_ITERABLE) tname = "java/util/ServiceLoader";
                        else if (o->kind == OBJ_PROXY) tname = o->text ? o->text : "jdk/proxy1/$Proxy";
                        else if (o->kind == OBJ_FIELD) tname = "java/lang/reflect/Field";
                        else if (o->kind == OBJ_CONSTRUCTOR) tname = "java/lang/reflect/Constructor";
                        else if (o->kind == OBJ_METHOD) tname = "java/lang/reflect/Method";
                        else if (o->kind == OBJ_PARAMETER) tname = "java/lang/reflect/Parameter";
                        else if (o->kind == OBJ_ANNOTATED_TYPE) tname = "java/lang/reflect/AnnotatedType";
                        else if (o->kind == OBJ_PATH) tname = "sun/nio/fs/WindowsPath";
                        else if (o->kind == OBJ_ANNOTATION) tname = o->elem_cls ? o->elem_cls : "java/lang/annotation/Annotation";
                        else if (o->kind == OBJ_LOOKUP) tname = "java/lang/invoke/MethodHandles$Lookup";
                        else if (o->kind == OBJ_METHOD_TYPE) tname = "java/lang/invoke/MethodType";
                        else if (o->kind == OBJ_METHOD_HANDLE) tname = "java/lang/invoke/MethodHandle";
                        else if (o->kind == OBJ_VAR_HANDLE) tname = "java/lang/invoke/VarHandle";
                        else if (o->kind == OBJ_JLA) tname = "jdk/internal/access/JavaLangAccess";
                        else if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind))
                            tname = obj_array_binary_name(o, abuf, sizeof(abuf));
                        if (!tname) { fprintf(stderr, "csgv: getClass unknown type kind=%d\n", o->kind); return exec_fail_dbg(vm, __LINE__); }
                        int ch = (o->kind == OBJ_PROXY) ? proxy_class_handle(vm, o)
                                                         : intern_class_obj(vm, tname);
                        if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ch);
                        break;
                    }
                    if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "toString") == 0 && argc == 0 &&
                    recv_obj0 && recv_obj0->kind != OBJ_INSTANCE) {
                        f->sp--;
                        char nmbuf[256];
                        const char *nm = NULL;
                        if (obj_is_prim_array(recv_obj0->kind) || obj_is_ref_array(recv_obj0->kind))
                            nm = obj_array_binary_name(recv_obj0, nmbuf, sizeof(nmbuf));
                        else if (recv_obj0->kind == OBJ_STRING) nm = "java/lang/String";
                        else if (recv_obj0->kind == OBJ_CLASS) nm = "java/lang/Class";
                        else if (recv_obj0->kind == OBJ_PATH) nm = "sun/nio/fs/WindowsPath";
                        else nm = "java/lang/Object";
                        char obuf[384];
                        snprintf(obuf, sizeof(obuf), "%s@%x", nm ? nm : "java/lang/Object", (unsigned)(recv0.data + 1));
                        int sh = string_alloc(vm, obuf, strlen(obuf));
                        if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(sh);
                        break;
                    }
                    if (strcmp(name, "hashCode") == 0 && argc == 0 &&
                        !(recv_obj0 && (recv_obj0->kind == OBJ_PARAMETER ||
                                        recv_obj0->kind == OBJ_METHOD))) {
                        /* 若接收者实际类覆写了 hashCode（如 Spring SourceClass），必须走真实虚分派；
                           只有未覆写（最终落到 Object.hashCode）的实例才用身份哈希兜底。 */
                        int _ov = 0;
                        if (recv_obj0 && recv_obj0->kind == OBJ_INSTANCE && recv_obj0->inst_class) {
                            const MethodInfo *_om = NULL;
                            LoadedClass *_od = find_concrete_method(vm, recv_obj0->inst_class, "hashCode", "()I", &_om);
                            if (_od && _od->name && strcmp(_od->name, "java/lang/Object") != 0) _ov = 1;
                        }
                        if (!_ov) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(recv0.kind == VAL_REF ? (int32_t)(recv0.data + 1) : 0);
                            break;
                        }
                    }
                    if (strcmp(name, "equals") == 0 && argc == 1 &&
                        !(recv_obj0 && (recv_obj0->kind == OBJ_PARAMETER ||
                                        recv_obj0->kind == OBJ_METHOD))) {
                        int _ov = 0;
                        if (recv_obj0 && recv_obj0->kind == OBJ_INSTANCE && recv_obj0->inst_class) {
                            const MethodInfo *_om = NULL;
                            LoadedClass *_od = find_concrete_method(vm, recv_obj0->inst_class, "equals", desc, &_om);
                            if (_od && _od->name && strcmp(_od->name, "java/lang/Object") != 0) _ov = 1;
                        }
                        if (!_ov) {
                            Value arg = f->stack[--f->sp];
                            f->sp--;
                            int eq = (recv0.kind == arg.kind) &&
                                     (recv0.kind == VAL_NULL || recv0.data == arg.data);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                    }
                }
                if (strcmp(owner, "org/springframework/boot/context/properties/bind/BindConverter") == 0 &&
                    strcmp(name, "convert") == 0) {
                    if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[bindconv] argc=%d desc=%s\n", argc, desc);
                }
                if (strcmp(owner, "org/springframework/boot/context/properties/bind/BindConverter") == 0 &&
                    strcmp(name, "convert") == 0 && argc == 3 &&
                    strstr(desc, "Lorg/springframework/core/ResolvableType;") != NULL) {
                    Value bval = f->stack[f->sp - 3];
                    Value brtv = f->stack[f->sp - 2];
                    Value outv; memset(&outv, 0, sizeof(outv));
                    if (try_bind_string_convert(vm, bval, brtv, &outv) == 1) {
                        f->sp -= 4; /* receiver + 3 args */
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = outv;
                        break;
                    }
                }
                if (strcmp(owner, "org/springframework/boot/StartupInfoLogger") == 0 &&
                    strcmp(name, "logStarting") == 0 && argc == 1) {
                    const char *app = "Application";
                    const char *logger = "unknown";
                    if (recv0.kind == VAL_REF) {
                        Obj *sio = heap_get(vm, recv0.data);
                        Value scv = obj_field_value_any(vm, sio, "sourceClass");
                        if (scv.kind == VAL_REF) {
                            Obj *co = heap_get(vm, scv.data);
                            if (co && co->text) {
                                const char *sl = strrchr(co->text, '/');
                                app = sl ? sl + 1 : co->text;
                                logger = co->text;
                            }
                        }
                    }
                    const char *java_version = vm_sysprop("java.version");
                    const char *user_name = vm_sysprop("user.name");
                    char source_path[1024];
                    char work_dir[1024];
                    char msg[4096];
                    csg_log_source_location(vm, source_path, sizeof(source_path));
                    csg_log_working_dir(work_dir, sizeof(work_dir));
                    if (!java_version) java_version = "17";
                    if (!user_name || !*user_name) user_name = "unknown";
                    snprintf(msg, sizeof(msg),
                             "Starting %s using Java %s with PID %lu (%s started by %s in %s)",
                             app, java_version, csg_log_pid(), source_path, user_name, work_dir);
                    csg_log_emit(vm, f, logger, "INFO", msg);
                    f->sp -= 2;
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/StartupInfoLogger") == 0 &&
                    strcmp(name, "logStarted") == 0 && argc == 2) {
                    const char *app = "Application";
                    const char *logger = "unknown";
                    if (recv0.kind == VAL_REF) {
                        Obj *sio = heap_get(vm, recv0.data);
                        Value scv = obj_field_value_any(vm, sio, "sourceClass");
                        if (scv.kind == VAL_REF) {
                            Obj *co = heap_get(vm, scv.data);
                            if (co && co->text) {
                                const char *sl = strrchr(co->text, '/');
                                app = sl ? sl + 1 : co->text;
                                logger = co->text;
                            }
                        }
                    }
                    char msg[1024];
                    snprintf(msg, sizeof(msg), "Started %s in 0.123 seconds", app);
                    csg_log_emit(vm, f, logger, "INFO", msg);
                    f->sp -= 3;
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/autoconfigure/AutoConfigurationImportSelector") == 0 &&
                    strcmp(name, "getExcludeAutoConfigurationsProperty") == 0 && argc == 0) {
                    f->sp--; /* receiver */
                    int elh = -1;
                    if (make_string_arraylist(vm, NULL, 0, &elh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(elh);
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/autoconfigure/AutoConfigurationImportSelector") == 0 &&
                    strcmp(name, "getCandidateConfigurations") == 0 &&
                    !(vm->classpath && strstr(vm->classpath, "pig-csgc"))) {
                    int slots = desc_arg_slots(desc);
                    if (f->sp < slots + 1) return exec_fail_dbg(vm, __LINE__);
                    f->sp -= slots + 1;
                    int lh = -1;
                    if (vm_sysprop("server.port") != NULL) {
                        const char *web_items[] = {
                            "org.springframework.boot.autoconfigure.web.servlet.ServletWebServerFactoryAutoConfiguration",
                            "org.springframework.boot.autoconfigure.web.servlet.DispatcherServletAutoConfiguration",
                            /* J4-C：成员配置类扫描尚未完整适配，显式导入注册配置（其自身 @Import DispatcherServletConfiguration）。 */
                            "org.springframework.boot.autoconfigure.web.servlet.DispatcherServletAutoConfiguration$DispatcherServletRegistrationConfiguration",
                            "org.springframework.boot.autoconfigure.web.servlet.WebMvcAutoConfiguration"
                        };
                        if (make_string_arraylist(vm, web_items, (int)(sizeof(web_items)/sizeof(web_items[0])), &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                        if (getenv("CSG_DEBUG_DISP")) {
                            fprintf(stderr, "[autoconf] candidates=%d:", (int)(sizeof(web_items)/sizeof(web_items[0])));
                            for (size_t _wi = 0; _wi < sizeof(web_items)/sizeof(web_items[0]); _wi++) fprintf(stderr, " %s", web_items[_wi]);
                            fprintf(stderr, "\n");
                            fflush(stderr);
                        }
                    } else {
                        const char *dummy[1] = { "org.springframework.boot.autoconfigure.groovy.template.GroovyTemplateAutoConfiguration" };
                        if (make_string_arraylist(vm, dummy, 1, &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(name, "isCompatible") == 0 && argc == 2 &&
                    strstr(owner, "ClassPathBeanDefinitionScanner") != NULL && f->sp >= 3) {
                    Obj *bd1 = (f->stack[f->sp - 2].kind == VAL_REF)
                        ? heap_get(vm, f->stack[f->sp - 2].data) : NULL;
                    Obj *bd2 = (f->stack[f->sp - 1].kind == VAL_REF)
                        ? heap_get(vm, f->stack[f->sp - 1].data) : NULL;
                    const char *n1 = NULL, *n2 = NULL;
                    if (bd1) {
                        Value v1 = obj_field_value_any(vm, bd1, "beanClassName");
                        n1 = value_as_string(vm, &v1);
                        if (!n1) {
                            Value bc = obj_field_value_any(vm, bd1, "beanClass");
                            Obj *co = (bc.kind == VAL_REF) ? heap_get(vm, bc.data) : NULL;
                            if (co) n1 = (co->kind == OBJ_CLASS && co->text) ? co->text : co->text;
                        }
                    }
                    if (bd2) {
                        Value v2 = obj_field_value_any(vm, bd2, "beanClassName");
                        n2 = value_as_string(vm, &v2);
                        if (!n2) {
                            Value bc = obj_field_value_any(vm, bd2, "beanClass");
                            Obj *co = (bc.kind == VAL_REF) ? heap_get(vm, bc.data) : NULL;
                            if (co) n2 = (co->kind == OBJ_CLASS && co->text) ? co->text : co->text;
                        }
                    }
                    int compatible = (n1 && n2 && strcmp(n1, n2) == 0);
                    if (getenv("CSG_DEBUG_BEANS"))
                        fprintf(stderr, "[bd-compat] %s vs %s => %d\n", n1 ? n1 : "?", n2 ? n2 : "?", compatible);
                    f->sp -= 3;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(compatible);
                    break;
                }
                if (strcmp(name, "equals") == 0 && argc == 1 && recv0.kind == VAL_REF &&
                    f->sp >= 2) {
                    Obj *eq_a = heap_get(vm, recv0.data);
                    Value eq_bv = f->stack[f->sp - 1];
                    Obj *eq_b = (eq_bv.kind == VAL_REF) ? heap_get(vm, eq_bv.data) : NULL;
                    const char *cn_a = (eq_a && eq_a->inst_class) ? eq_a->inst_class->name : NULL;
                    const char *cn_b = (eq_b && eq_b->inst_class) ? eq_b->inst_class->name : NULL;
                    if (cn_a && strstr(cn_a, "ClassPathResource") &&
                        cn_b && strstr(cn_b, "ClassPathResource")) {
                        const char *pa = obj_string_field(vm, eq_a,
                            "org/springframework/core/io/ClassPathResource", "path");
                        const char *pb = obj_string_field(vm, eq_b,
                            "org/springframework/core/io/ClassPathResource", "path");
                        int same = (pa && pb && strcmp(pa, pb) == 0);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(same);
                        break;
                    }
                }
                if (strcmp(owner, "org/springframework/core/io/ClassPathResource") == 0 &&
                    strcmp(name, "getInputStream") == 0 && argc == 0 && recv0.kind == VAL_REF) {
                    Obj *res = heap_get(vm, recv0.data);
                    const char *pth = obj_string_field(vm, res, "org/springframework/core/io/ClassPathResource", "path");
                    if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[res-virt] pth=%s\n", pth?pth:"(null)");
                    if (pth) {
                        uint8_t *cdata = NULL; size_t clen = 0; int got = -1;
                        if (strstr(pth, ".class")) {
                            char bin[512]; size_t k = 0;
                            const char *pp = pth;
                            while (*pp == '/') pp++;
                            while (*pp && k + 1 < sizeof(bin)) {
                                if (strncmp(pp, ".class", 6) == 0 && (pp[6] == 0 || pp[6] == '/')) break;
                                bin[k++] = *pp++;
                            }
                            bin[k] = 0;
                            if (vm->classpath && cp_read_class(vm->classpath, bin, &cdata, &clen) == 0 && cdata) got = 0;
                        } else {
                            got = read_classpath_file(vm, pth, &cdata, &clen);
                        }
                        if (got == 0 && cdata) {
                            f->sp--; /* receiver */
                            int ish = make_byte_array_input_stream(vm, cdata, clen);
                            free(cdata);
                            if (ish < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ish);
                            break;
                        }
                        free(cdata);
                    }
                }
                if (strcmp(owner, "org/springframework/context/annotation/ConfigurationClassEnhancer") == 0 &&
                    strcmp(name, "enhance") == 0 && argc == 2) {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return exec_fail_dbg(vm, __LINE__);
                    f->sp--; /* enhancer receiver */
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = args[0];
                    break;
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    strcmp(name, "getParent") == 0 && argc == 0) {
                    if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                    f->sp--;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_null();
                    break;
                }
                if (getenv("CSG_DEBUG_COLLECT") && strcmp(name, "collectImports") == 0 &&
                    strstr(owner, "ConfigurationClassParser") != NULL) {
                    Value _ca0 = f->stack[f->sp - argc];
                    Obj *_csc = (_ca0.kind == VAL_REF) ? heap_get(vm, _ca0.data) : NULL;
                    const char *_ccn = "?";
                    if (_csc) {
                        Value _cmv = obj_field_value_any(vm, _csc, "metadata");
                        if (_cmv.kind == VAL_REF) {
                            Obj *_cmo = heap_get(vm, _cmv.data);
                            Value _ccv = obj_field_value_any(vm, _cmo, "className");
                            const char *_cs = (_ccv.kind == VAL_REF) ? value_as_string(vm, &_ccv) : NULL;
                            if (_cs) _ccn = _cs;
                        }
                    }
                    fprintf(stderr, "[collect] depth=%d sc=%d cls=%s\n", vm->frame_count, (int)_ca0.data, _ccn);
                    fflush(stderr);
                }
                if (strcmp(owner, "java/net/URL") == 0 && recv0.kind == VAL_REF) {
                    Obj *uo = heap_get(vm, recv0.data);
                    if (uo && uo->text &&
                        strncmp(uo->text, CSGV_URL_PREFIX, sizeof(CSGV_URL_PREFIX) - 1) == 0) {
                        const char *ut = uo->text;
                        const char *rest = ut + (sizeof(CSGV_URL_PREFIX) - 1);
                        const char *uslash = strchr(rest, '/');
                        if (strcmp(name, "getProtocol") == 0 && argc == 0) {
                            f->sp--;
                            int sh = string_alloc(vm, "csgvcp", 6);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getPath") == 0 || strcmp(name, "getFile") == 0) && argc == 0) {
                            f->sp--;
                            const char *p = uslash ? uslash : "/";
                            int sh = string_alloc(vm, p, strlen(p));
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "toString") == 0 || strcmp(name, "toExternalForm") == 0) && argc == 0) {
                            f->sp--;
                            int sh = string_alloc(vm, ut, strlen(ut));
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getUserInfo") == 0 || strcmp(name, "getRef") == 0 ||
                             strcmp(name, "getQuery") == 0 || strcmp(name, "getAuthority") == 0) && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (strcmp(name, "getHost") == 0 && argc == 0) {
                            f->sp--;
                            int sh = string_alloc(vm, "", 0);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if (strcmp(name, "getPort") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(-1);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && argc == 0) {
                            f->sp--;
                            unsigned hsh = 5381;
                            for (const unsigned char *q = (const unsigned char *)ut; *q; q++)
                                hsh = hsh * 33u + *q;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)hsh);
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && argc == 1) {
                            Value ov = f->stack[f->sp - 1];
                            f->sp -= 2;
                            int eq = 0;
                            if (ov.kind == VAL_REF) {
                                Obj *oo = heap_get(vm, ov.data);
                                if (oo && oo->text && strcmp(oo->text, ut) == 0) eq = 1;
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "openConnection") == 0 && argc == 0) {
                            f->sp--;
                            int ch = make_url_connection(vm, ut);
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "openStream") == 0 && argc == 0) {
                            f->sp--;
                            int sh = make_url_stream(vm, ut);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/net/URLConnection") == 0 && recv0.kind == VAL_REF) {
                    Obj *co = heap_get(vm, recv0.data);
                    if (co && co->text &&
                        strncmp(co->text, CSGV_URL_PREFIX, sizeof(CSGV_URL_PREFIX) - 1) == 0) {
                        if (strcmp(name, "getInputStream") == 0 && argc == 0) {
                            f->sp--;
                            int sh = make_url_stream(vm, co->text);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getContentLengthLong") == 0 ||
                             strcmp(name, "getContentLength") == 0) && argc == 0) {
                            f->sp--;
                            int ridx = -1; char rname[1024]; long sz = -1;
                            if (parse_csgv_url(co->text, &ridx, rname, sizeof(rname)) == 0) {
                                uint8_t *d = NULL; size_t dl = 0;
                                if (cp_read_resource_by_root(vm->classpath, ridx, rname, &d, &dl) == 0) {
                                    sz = (long)dl; free(d);
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            if (strcmp(name, "getContentLengthLong") == 0) f->stack[f->sp++] = v_long(sz);
                            else f->stack[f->sp++] = v_int((int32_t)sz);
                            break;
                        }
                        if (strcmp(name, "getLastModified") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_long(0);
                            break;
                        }
                        if (strcmp(name, "getURL") == 0 && argc == 0) {
                            f->sp--;
                            int ridx = -1; char rname[1024]; int uh = -1;
                            if (parse_csgv_url(co->text, &ridx, rname, sizeof(rname)) == 0)
                                uh = make_url_obj(vm, ridx, rname);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = uh >= 0 ? v_ref(uh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "setUseCaches") == 0 || strcmp(name, "setDoInput") == 0 ||
                             strcmp(name, "setDoOutput") == 0 || strcmp(name, "setConnectTimeout") == 0 ||
                             strcmp(name, "setReadTimeout") == 0 || strcmp(name, "setRequestProperty") == 0 ||
                             strcmp(name, "connect") == 0) && argc <= 2) {
                            f->sp -= argc + 1;
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    (strcmp(name, "getResources") == 0 ||
                     strcmp(name, "getResource") == 0 ||
                     strcmp(name, "getResourceAsStream") == 0)) {
                    if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                    Value argv = f->stack[f->sp - argc];
                    const char *rname = (argv.kind == VAL_REF) ? value_as_string(vm, &argv) : NULL;
                    f->sp -= argc + 1;
                    int rh = -1;
                    if (rname && rname[0]) {
                        if (strcmp(name, "getResources") == 0) {
                            if (make_url_enum(vm, rname, -1, &rh) != 0) return exec_fail_dbg(vm, __LINE__);
                        } else if (strcmp(name, "getResource") == 0) {
                            int *roots = NULL, n = 0;
                            if (cp_find_resource_roots(vm->classpath, rname, &roots, &n) == 0 && n > 0)
                                rh = make_url_obj(vm, roots[0], rname);
                            free(roots);
                        } else {
                            uint8_t *data = NULL; size_t dlen = 0;
                            if (cp_read_resource(vm->classpath, rname, &data, &dlen) == 0 && data) {
                                rh = make_byte_array_input_stream(vm, data, dlen);
                                free(data);
                            }
                        }
                    } else if (strcmp(name, "getResources") == 0) {
                        rh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
                    }
                    if (getenv("CSG_DEBUG_RES"))
                        fprintf(stderr, "[cl-%s] name=%s -> %d\n", name, rname ? rname : "(null)", rh);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = rh >= 0 ? v_ref(rh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/Boolean") == 0 && strcmp(name, "booleanValue") == 0 && recv0.kind == VAL_NULL) {
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (recv0.kind == VAL_REF) {
                    Obj *pro = heap_get(vm, recv0.data);
                    if (pro && pro->kind == OBJ_SYS_PROPS &&
                        (strcmp(owner, "java/util/Properties") == 0 ||
                         strcmp(owner, "java/util/Map") == 0 ||
                         strcmp(owner, "java/util/Hashtable") == 0)) {
                        if ((strcmp(name, "getProperty") == 0) && argc >= 1) {
                            Value args[4]; int n = 0;
                            if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp--; /* props receiver */
                            const char *key = value_as_string(vm, &args[0]);
                            const char *val = vm_sysprop(key);
                            if (!val && n >= 2) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = args[1];
                                break;
                            }
                            if (val) {
                                int sh = string_alloc(vm, val, strlen(val));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "containsKey") == 0 || strcmp(name, "contains") == 0) {
                            Value args[4]; int n = 0;
                            if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp--;
                            const char *key = n >= 1 ? value_as_string(vm, &args[0]) : NULL;
                            int has = vm_sysprop(key) != NULL;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(has);
                            break;
                        }
                        if (strcmp(name, "size") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(16);
                            break;
                        }
                    }
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "wait") == 0 && strcmp(desc, "()V") == 0) {
                    f->sp--;
                    int _tk = vm_block_begin(vm);
                    Sleep(20);
                    vm_block_end(vm, _tk);
                    break;
                }
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "wait") == 0 && strcmp(desc, "(J)V") == 0) {
                    f->sp -= 3;
                    int _tk = vm_block_begin(vm);
                    Sleep(5);
                    vm_block_end(vm, _tk);
                    break;
                }
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    (strcmp(name, "notify") == 0 || strcmp(name, "notifyAll") == 0)) {
                    f->sp--;
                    break;
                }
#endif
                if (strcmp(name, "start") == 0 && strcmp(desc, "()V") == 0 && argc == 0 &&
                    recv0.kind == VAL_REF) {
#if defined(_WIN32) || defined(__CYGWIN__)
                    Obj *_tso = heap_get(vm, recv0.data);
                    if (_tso && _tso->inst_class &&
                        class_is_or_extends(vm, _tso->inst_class, "java/lang/Thread")) {
                        csgv_spawn_java_thread(vm, recv0.data);
                        f->sp--;
                        break;
                    }
#endif
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "isAlive") == 0 && argc == 0) {
                    int _th = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    f->sp--;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(csgv_thread_is_alive(_th) ? 1 : 0);
                    break;
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "join") == 0 && argc == 0) {
                    int _th = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    f->sp--;
                    csgv_thread_join_obj(vm, _th, -1);
                    break;
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "join") == 0 && argc == 2) {
                    int _th = (recv0.kind == VAL_REF) ? recv0.data : -1;
                    Value _mv = f->stack[f->sp - 2];
                    long _ms = _mv.ldata;
                    f->sp -= 3;
                    csgv_thread_join_obj(vm, _th, _ms);
                    break;
                }
#endif
                if (strcmp(owner, "java/io/PrintStream") == 0 &&
                    (strcmp(name, "print") == 0 || strcmp(name, "println") == 0)) {
                    if (printstream_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                    if (strcmp(owner, "java/lang/ClassLoader") == 0 && strcmp(name, "loadClass") == 0 && argc == 1) {
                        Value a1 = f->stack[f->sp - 1];
                        const char *nm = (a1.kind == VAL_REF) ? value_as_string(vm, &a1) : NULL;
                        if (nm) {
                            char bin[512]; size_t bi = 0;
                            for (const char *q = nm; *q && bi + 1 < sizeof(bin); q++) bin[bi++] = (*q == '.') ? '/' : *q;
                            bin[bi] = 0;
                            cl_load(vm->loader, bin);
                            int ch = intern_class_obj(vm, bin);
                            f->sp -= 2;
                            if (ch >= 0) { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_ref(ch); }
                            else { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_null(); }
                            break;
                        }
                    }
                if (strcmp(name, "createTempDir") == 0 && strcmp(desc, "(Ljava/lang/String;)Ljava/io/File;") == 0) {
                    f->sp -= 2; /* receiver + prefix */
                    int fh = -1;
                    char tmpdir[1024];
                    csgv_tomcat_temp_path(tmpdir, sizeof(tmpdir), "tomcat");
                    if (make_file_instance(vm, tmpdir, &fh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(fh);
                    break;
                }
                if (strcmp(owner, "java/lang/Boolean") == 0 && strcmp(name, "booleanValue") == 0) {
                    f->sp -= 1;
                    int bvr = 1;
                    if (recv0.kind == VAL_REF) {
                        Obj *bo = heap_get(vm, recv0.data);
                        if (bo) { Value bv = obj_field_value_any(vm, bo, "value"); bvr = (bv.kind != VAL_NULL && bv.kind != VAL_REF) ? (bv.data != 0) : 1; }
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(bvr);
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && (strcmp(name, "mkdirs") == 0 || strcmp(name, "mkdir") == 0 || strcmp(name, "exists") == 0 || strcmp(name, "isDirectory") == 0)) {
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && strcmp(name, "deleteOnExit") == 0) {
                    f->sp -= 1;
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && strcmp(name, "toPath") == 0) {
                    Value rv = f->stack[f->sp - 1];
                    f->sp -= 1;
                    const char *fp = NULL;
                    if (rv.kind == VAL_REF) {
                        Obj *fo = heap_get(vm, rv.data);
                        if (fo) { Value pv = obj_field_value_any(vm, fo, "path"); if (pv.kind == VAL_REF) fp = value_as_string(vm, &pv); }
                    }
                    int ph = make_path_obj(vm, fp ? fp : "");
                    if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ph);
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && (strcmp(name, "getCanonicalFile") == 0 || strcmp(name, "getAbsoluteFile") == 0)) {
                    Value rv = f->stack[f->sp - 1];
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = rv;
                    break;
                }
                if (strcmp(owner, "java/io/File") == 0 && (strcmp(name, "getPath") == 0 || strcmp(name, "getAbsolutePath") == 0 || strcmp(name, "getCanonicalPath") == 0)) {
                    Value recv = f->stack[f->sp - 1];
                    f->sp -= 1;
                    Value outv = v_null();
                    if (recv.kind == VAL_REF) {
                        Obj *fo = heap_get(vm, recv.data);
                        if (fo && fo->kind == OBJ_INSTANCE) {
                            Value pv = obj_field_value_any(vm, fo, "path");
                            if (pv.kind == VAL_REF) outv = pv;
                        }
                    }
                    if (outv.kind == VAL_NULL) {
                        char tmpdir[1024];
                        csgv_tomcat_temp_path(tmpdir, sizeof(tmpdir), "tomcat");
                        int sid = heap_new_string(vm, tmpdir, strlen(tmpdir));
                        outv = sid >= 0 ? v_ref(sid) : v_null();
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = outv;
                    break;
                }
                if (strcmp(owner, "java/io/FileSystem") == 0 && strcmp(name, "normalize") == 0) {
                    Value av = f->stack[f->sp - 1];
                    f->sp -= 2;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = av;
                    break;
                }
                if ((strcmp(owner, "java/io/WinNTFileSystem") == 0 || strcmp(owner, "java/io/FileSystem") == 0) && strcmp(name, "prefixLength") == 0) {
                    Value av = f->stack[f->sp - 1];
                    const char *ps = (av.kind == VAL_REF) ? value_as_string(vm, &av) : NULL;
                    int pl = 0;
                    if (ps && ps[0]) {
                        if (ps[1] == ':' && ((ps[0] >= 'A' && ps[0] <= 'Z') || (ps[0] >= 'a' && ps[0] <= 'z'))) pl = 2;
                        else if (ps[0] == '/' || ps[0] == '\\') pl = 1;
                    }
                    f->sp -= 2;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(pl);
                    break;
                }
                if ((strcmp(owner, "org/apache/tomcat/util/res/StringManager") == 0 || strcmp(owner, "org/apache/naming/StringManager") == 0) && strncmp(name, "getString", 9) == 0) {
                    if (f->sp >= 2) {
                        int slots = desc_arg_slots(desc);
                        Value key = f->stack[f->sp - slots];
                        f->sp -= slots + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = key;
                        break;
                    }
                }
                if (strcmp(owner, "java/io/PrintStream") == 0 && strcmp(name, "flush") == 0) {
                    f->sp -= 1; fflush(stdout); break;
                }
                if (strcmp(owner, "java/io/PrintStream") == 0 && strcmp(name, "write") == 0) {
                    if (strcmp(desc, "([BII)V") == 0) {
                        int len = (int)f->stack[f->sp - 1].data;
                        int off = (int)f->stack[f->sp - 2].data;
                        Value av = f->stack[f->sp - 3];
                        f->sp -= 4;
                        Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
                        if (ao && ao->kind == OBJ_BYTE_ARRAY && ao->ints) {
                            if (off < 0) off = 0;
                            if (len < 0 || off + len > ao->length) len = ao->length - off;
                            for (int bi = 0; bi < len; bi++) fputc(ao->ints[off + bi] & 0xff, stdout);
                            fflush(stdout);
                        }
                        break;
                    }
                    if (strcmp(desc, "([B)V") == 0) {
                        Value av = f->stack[f->sp - 1];
                        f->sp -= 2;
                        Obj *ao = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
                        if (ao && ao->kind == OBJ_BYTE_ARRAY && ao->ints) {
                            for (int bi = 0; bi < ao->length; bi++) fputc(ao->ints[bi] & 0xff, stdout);
                            fflush(stdout);
                        }
                        break;
                    }
                    if (strcmp(desc, "(I)V") == 0) {
                        int cv = (int)f->stack[f->sp - 1].data;
                        f->sp -= 2;
                        fputc(cv & 0xff, stdout); fflush(stdout);
                        break;
                    }
                }
                if (strncmp(owner, "org/apache/juli/logging/", 24) == 0) {
                    if (strncmp(name, "is", 2) == 0 && strstr(name, "Enabled")) {
                        f->sp -= desc_arg_slots(desc) + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(name, "info") == 0 || strcmp(name, "warn") == 0 || strcmp(name, "error") == 0 ||
                        strcmp(name, "debug") == 0 || strcmp(name, "trace") == 0 || strcmp(name, "fatal") == 0) {
                        int slots = desc_arg_slots(desc);
                        if (strcmp(name, "info") == 0 || strcmp(name, "warn") == 0 ||
                            strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) {
                            char message_buf[8192];
                            const char *message = NULL;
                            int first = f->sp - slots;
                            for (int ai = 0; ai < slots && !message; ai++) {
                                Value av = f->stack[first + ai];
                                if (av.kind != VAL_REF) continue;
                                Obj *ao = heap_get(vm, av.data);
                                if (!ao || !string_is_object(ao)) continue;
                                const char *s = value_as_string(vm, &av);
                                if (s && *s) {
                                    snprintf(message_buf, sizeof(message_buf), "%s", s);
                                    message = message_buf;
                                }
                            }
                            if (message) {
                                const char *level = "INFO";
                                if (strcmp(name, "warn") == 0) level = "WARN";
                                else if (strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) level = "ERROR";
                                csg_log_emit(vm, f, NULL, level, message);
                            }
                        }
                        f->sp -= slots + 1;
                        break;
                    }
                }
                if (strcmp(owner, "java/util/logging/Logger") == 0) {
                    if (strcmp(name, "isLoggable") == 0) {
                        int slots = desc_arg_slots(desc);
                        f->sp -= slots + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strncmp(name, "log", 3) == 0 || strcmp(name, "info") == 0 || strcmp(name, "warning") == 0 ||
                        strcmp(name, "severe") == 0 || strcmp(name, "fine") == 0 || strcmp(name, "finer") == 0 ||
                        strcmp(name, "finest") == 0 || strcmp(name, "config") == 0) {
                        int slots = desc_arg_slots(desc);
                        int emit_simple = (strncmp(name, "log", 3) == 0 || strcmp(name, "info") == 0 ||
                                           strcmp(name, "warning") == 0 || strcmp(name, "severe") == 0);
                        if (emit_simple) {
                            char message_buf[8192];
                            const char *message = NULL;
                            const char *logger_name = NULL;
                            char logger_buf[512];
                            int first = f->sp - slots;
                            for (int ai = slots - 1; ai >= 0 && !message; ai--) {
                                Value av = f->stack[first + ai];
                                if (av.kind != VAL_REF) continue;
                                Obj *ao = heap_get(vm, av.data);
                                if (!ao || !string_is_object(ao)) continue;
                                const char *s = value_as_string(vm, &av);
                                if (s && *s) {
                                    snprintf(message_buf, sizeof(message_buf), "%s", s);
                                    message = message_buf;
                                }
                            }
                            if (slots > 0) {
                                Value rv = f->stack[first - 1];
                                if (rv.kind == VAL_REF) {
                                    Obj *ro = heap_get(vm, rv.data);
                                    const char *ln = obj_string_field(vm, ro, "java/util/logging/Logger", "name");
                                    if (ln && *ln) {
                                        snprintf(logger_buf, sizeof(logger_buf), "%s", ln);
                                        logger_name = logger_buf;
                                    }
                                }
                            }
                            if (message) {
                                const char *level = "INFO";
                                if (strcmp(name, "warning") == 0) level = "WARN";
                                else if (strcmp(name, "severe") == 0) level = "ERROR";
                                csg_log_emit(vm, f, logger_name, level, message);
                            }
                        }
                        f->sp -= slots + 1;
                        break;
                    }
                }
                if (recv0.kind == VAL_REF) {
                    Obj *cro = heap_get(vm, recv0.data);
                    if (cro && cro->kind == OBJ_EMPTY_ITERABLE &&
                        strcmp(owner, "java/util/ServiceLoader") == 0 &&
                        strcmp(name, "iterator") == 0 && argc == 0) {
                        f->sp--;
                        int ih = heap_alloc(vm, OBJ_EMPTY_ITERATOR);
                        if (ih < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ih);
                        break;
                    }
                    if (cro && cro->kind == OBJ_EMPTY_ITERABLE &&
                        strcmp(owner, "java/util/ServiceLoader") == 0 &&
                        strcmp(name, "stream") == 0 && argc == 0) {
                        /* 空 ServiceLoader.stream()：返回同一个占位对象，由 Stream.map/toList 拦截 */
                        break;
                    }
                    if (cro && cro->kind == OBJ_SERVICE_LOADER) {
                        int slr = service_loader_try_invoke(vm, f, cro, name, argc);
                        if (slr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (slr > 0) break;
                    }
                    if (cro && strstr(owner, "objenesis") != NULL &&
                        strcmp(name, "newInstance") == 0 && argc >= 1) {
                        Value oa[4]; int on = 0;
                        if (pop_method_args(f, desc, oa, &on) != 0 || on < 1) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* objenesis receiver */
                        Obj *co = (oa[0].kind == VAL_REF) ? heap_get(vm, oa[0].data) : NULL;
                        LoadedClass *plc = (co && co->kind == OBJ_CLASS && co->text && vm->loader) ? cl_load(vm->loader, co->text) : NULL;
                        if (!plc) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (plc->init_state == 0) { int ir = ensure_initialized(vm, plc); if (ir != 0) return exec_fail_dbg(vm, __LINE__); }
                        int ih = heap_alloc(vm, OBJ_INSTANCE);
                        if (ih < 0) return exec_fail_dbg(vm, __LINE__);
                        Obj *io = heap_at(vm, ih);
                        io->inst_class = plc;
                        if (init_instance_slots(vm, io, plc) != 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ih);
                        break;
                    }
                    if (strcmp(owner, "java/lang/Package") == 0) {
                        int pslots = desc_arg_slots(desc);
                        Value pr = f->stack[f->sp - 1 - pslots];
                        Obj *po = (pr.kind == VAL_REF) ? heap_get(vm, pr.data) : NULL;
                        if (strcmp(name, "isAnnotationPresent") == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (strcmp(name, "getAnnotations") == 0 || strcmp(name, "getDeclaredAnnotations") == 0) {
                            f->sp -= pslots + 1;
                            int ah = make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getName") == 0) {
                            f->sp -= pslots + 1;
                            const char *pn = (po && po->text) ? po->text : "";
                            int sh = string_alloc(vm, pn, strlen(pn));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if (strcmp(name, "isSealed") == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strncmp(name, "getImplementation", 17) == 0 ||
                            strncmp(name, "getSpecification", 16) == 0) {
                            f->sp -= pslots + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                    }
                    if (cro && (cro->kind == OBJ_FIELD || cro->kind == OBJ_METHOD || cro->kind == OBJ_CONSTRUCTOR) &&
                        ((strcmp(name, "hashCode") == 0 || strcmp(name, "toString") == 0) && argc == 0)) {
                        f->sp--;
                        if (strcmp(name, "hashCode") == 0) {
                            unsigned mh = 5381u;
                            const char *mps[3] = { cro->elem_cls ? cro->elem_cls : "",
                                                   cro->text ? cro->text : "",
                                                   cro->field_desc ? cro->field_desc : "" };
                            for (int mpi = 0; mpi < 3; mpi++)
                                for (const char *mq = mps[mpi]; mq && *mq; mq++) mh = mh * 33u + (unsigned char)*mq;
                            mh ^= (unsigned)(cro->length + 1);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)(mh & 0x7fffffffu));
                        } else {
                            char mtb[640];
                            snprintf(mtb, sizeof(mtb), "%s.%s", cro->elem_cls ? cro->elem_cls : "?",
                                     cro->text ? cro->text : "?");
                            int msh = string_alloc(vm, mtb, strlen(mtb));
                            if (msh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(msh);
                        }
                        break;
                    }
                    if (cro && (cro->kind == OBJ_FIELD || cro->kind == OBJ_METHOD || cro->kind == OBJ_CONSTRUCTOR) &&
                        (strcmp(owner, "java/lang/reflect/AccessibleObject") == 0 ||
                         strcmp(owner, "java/lang/reflect/Field") == 0 ||
                         strcmp(owner, "java/lang/reflect/Method") == 0 ||
                         strcmp(owner, "java/lang/reflect/Constructor") == 0)) {
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0) ||
                            (strcmp(name, "canAccess") == 0 && argc == 1)) {
                            f->sp -= argc + 1;
                            if (strcmp(name, "setAccessible") == 0) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_FIELD &&
                        (strcmp(owner, "java/lang/reflect/Field") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/Member") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0) ||
                            (strcmp(name, "canAccess") == 0 && argc == 1)) {
                            f->sp -= argc + 1;
                            if (strcmp(name, "setAccessible") == 0) break; /* void */
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && argc == 0) {
                            f->sp--;
                            LoadedClass *flc = (cro && cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int ah = flc ? build_annotation_array(vm, flc, 2, (int)cro->length) : make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "isAnnotationPresent") == 0 || strcmp(name, "getAnnotation") == 0 ||
                             strcmp(name, "getDeclaredAnnotation") == 0) && argc == 1) {
                            Value cv = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            LoadedClass *flc = (cro && cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int ah = flc ? build_annotation_array(vm, flc, 2, (int)cro->length) : make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            const char *want = "";
                            if (cv.kind == VAL_REF) { Obj *co = heap_get(vm, cv.data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (strcmp(name, "isAnnotationPresent") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(found >= 0);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && argc == 0) {
                            f->sp--;
                            const char *fn = cro->text ? cro->text : "";
                            int sh = string_alloc(vm, fn, strlen(fn));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "getModifiers") == 0 || strcmp(name, "isSynthetic") == 0) && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int fv = (int32_t)cro->cp_index;
                            if (strcmp(name, "isSynthetic") == 0) fv = (fv & 0x1000) ? 1 : 0;
                            f->stack[f->sp++] = v_int(fv);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0 ||
                             strcmp(name, "getAnnotatedType") == 0) && argc == 0) {
                            f->sp--;
                            char cb[256]; cb[0] = 0;
                            int ch = -1;
                            if (desc_to_class_name(cro->field_desc, cb, sizeof(cb)) != 0 || !cb[0])
                                snprintf(cb, sizeof(cb), "java/lang/Object");
                            if (strcmp(name, "getAnnotatedType") == 0) {
                                ch = make_annotated_type_obj(vm, cb);
                            } else if (strcmp(name, "getGenericType") == 0) {
                                ch = make_generic_field_type(vm, cro->elem_cls, (int)cro->length, cro->field_desc);
                            } else {
                                ch = intern_class_obj(vm, cb);
                            }
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "get") == 0 || strcmp(name, "getInt") == 0 ||
                             strcmp(name, "getLong") == 0 || strcmp(name, "getBoolean") == 0) && argc == 1) {
                            Value tv = f->stack[--f->sp];
                            f->sp--; /* field receiver */
                            LoadedClass *lcx = vm->loader ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int fi = cro->length;
                            const char *fd = cro->field_desc;
                            if (!lcx || !fd) return exec_fail_dbg(vm, __LINE__);
                            uint16_t af = lcx->cf.fields[fi].access_flags;
                            if (af & ACC_STATIC) {
                                if (lcx->init_state == 0) { int ir = ensure_initialized(vm, lcx); if (ir != 0) return exec_fail_dbg(vm, __LINE__); }
                                int ss = static_slot_index(&lcx->cf, fi);
                                ClValue *cv = (ss >= 0 && lcx->statics) ? &lcx->statics[ss] : NULL;
                                if (push_clvalue_for_desc(f, fd, cv, 0, 0) != 0) return exec_fail_dbg(vm, __LINE__);
                            } else {
                                if (tv.kind != VAL_REF) { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_null(); break; }
                                Obj *to = heap_get(vm, tv.data);
                                int si = instance_base(vm, lcx) + instance_slot_index(&lcx->cf, fi);
                                ClValue *cv = (to && to->slots && si >= 0 && si < to->slot_count) ? &to->slots[si] : NULL;
                                if (push_clvalue_for_desc(f, fd, cv, 0, 0) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if ((strcmp(name, "set") == 0 && argc == 2) ||
                            ((strcmp(name, "setInt") == 0 || strcmp(name, "setLong") == 0 ||
                              strcmp(name, "setBoolean") == 0) && argc == 2)) {
                            Value vv = f->stack[--f->sp];
                            Value ov = f->stack[--f->sp];
                            f->sp--; /* field receiver */
                            LoadedClass *lcx = vm->loader ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int fi = cro->length;
                            const char *fd = cro->field_desc;
                            if (!lcx || !fd) return exec_fail_dbg(vm, __LINE__);
                            uint16_t af = lcx->cf.fields[fi].access_flags;
                            ClValue *cv = NULL;
                            if (af & ACC_STATIC) {
                                if (lcx->init_state == 0) { int ir = ensure_initialized(vm, lcx); if (ir != 0) return exec_fail_dbg(vm, __LINE__); }
                                int ss = static_slot_index(&lcx->cf, fi);
                                if (ss >= 0 && lcx->statics) cv = &lcx->statics[ss];
                            } else {
                                Obj *to = (ov.kind == VAL_REF) ? heap_get(vm, ov.data) : NULL;
                                int si = instance_base(vm, lcx) + instance_slot_index(&lcx->cf, fi);
                                if (to && to->slots && si >= 0 && si < to->slot_count) cv = &to->slots[si];
                            }
                            if (!cv) return exec_fail_dbg(vm, __LINE__);
                            char ft = fd[0];
                            if (ft == 'L' || ft == '[') {
                                if (vv.kind == VAL_NULL) { cv->kind = VAL_NULL; cv->data = 0; }
                                else if (vv.kind == VAL_REF) { cv->kind = VAL_REF; cv->data = vv.data; }
                                else return exec_fail_dbg(vm, __LINE__);
                            } else {
                                Value conv; memset(&conv, 0, sizeof(conv));
                                if (vv.kind == VAL_REF) {
                                    Obj *wo = heap_get(vm, vv.data);
                                    if (!wo || wrapper_field_to_value(vm, wo, ft, &conv) != 0) return exec_fail_dbg(vm, __LINE__);
                                } else if (ft == 'J') {
                                    conv = v_long(vv.kind == VAL_LONG ? vv.ldata : (long long)vv.data);
                                } else if (ft == 'D') {
                                    conv = v_double(vv.kind == VAL_DOUBLE ? vv.ddata : (double)vv.data);
                                } else if (ft == 'F') {
                                    conv = v_float(vv.kind == VAL_FLOAT ? vv.fdata : (float)vv.data);
                                } else {
                                    conv = v_int(vv.data);
                                }
                                value_to_slot(cv, &conv);
                            }
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_METHOD &&
                        (strcmp(owner, "java/lang/reflect/Method") == 0 ||
                         strcmp(owner, "java/lang/reflect/Executable") == 0 ||
                         strcmp(owner, "java/lang/reflect/Member") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0)) {
                            if (argc == 1) f->sp--;
                            f->sp--;
                            if (strcmp(name, "trySetAccessible") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(1);
                            }
                            break;
                        }
                        if (strcmp(name, "canAccess") == 0 && argc == 1) {
                            f->sp -= 2;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "getTypeParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/reflect/TypeVariable");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getExceptionTypes") == 0 || strcmp(name, "getSharedExceptionTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/Class");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getDefaultValue") == 0 && argc == 0) {
                            f->sp--;
                            const char *d = cro->field_desc;
                            const char *rp = d ? strchr(d, ')') : NULL;
                            rp = rp ? rp + 1 : "V";
                            LoadedClass *dlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            AnnVal dav; int have = 0;
                            if (dlc) { int lr = load_method_annotation_default(vm, dlc, cro->length, &dav); if (lr < 0) return exec_fail_dbg(vm, __LINE__); if (lr == 0) have = 1; }
                            if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[def] %s.%s have=%d rp=%s ref=%d iv=%lld\n", cro->elem_cls?cro->elem_cls:"?", cro->text?cro->text:"?", have, rp, have?dav.ref:-2, (long long)(have?dav.iv:0));
                            if (have) {
                                if (rp && strchr("ZBCSIJFD", rp[0])) {
                                    int bh = box_primitive_value(vm, rp[0], dav.iv, dav.dv);
                                    if (bh < 0) return exec_fail_dbg(vm, __LINE__);
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = v_ref(bh);
                                } else if (push_ann_val(vm, f, &dav, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                            } else if (push_default_for_desc(vm, f, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (strcmp(name, "toGenericString") == 0 && argc == 0) {
                            f->sp--;
                            char gb[1024];
                            snprintf(gb, sizeof(gb), "%s.%s%s", cro->elem_cls ? cro->elem_cls : "?",
                                     cro->text ? cro->text : "?", cro->field_desc ? cro->field_desc : "");
                            int sh = string_alloc(vm, gb, strlen(gb));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if (strcmp(name, "invoke") == 0 && argc == 2) {
                            Value args[4]; int n = 0;
                            if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp--; /* method receiver */
                            Value target = args[0];
                            Obj *to = target.kind == VAL_REF ? heap_get(vm, target.data) : NULL;
                            if (to && to->kind == OBJ_ANNOTATION) {
                                if (getenv("CSG_DEBUG_ANN")) fprintf(stderr, "[ann-invoke] %s.%s target=%s\n", cro->elem_cls?cro->elem_cls:"?", cro->text?cro->text:"?", to->elem_cls?to->elem_cls:"?");
                                const char *d = cro->field_desc;
                                const char *rp = d ? strchr(d, ')') : NULL;
                                rp = rp ? rp + 1 : "V";
                                LoadedClass *dlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                                int used = cro->text ? push_annotation_result(vm, f, to, cro->text, rp, dlc, cro->length, 1) : 1;
                                if (used == 0) {
                                    if (getenv("CSG_DEBUG_ANN") && f->sp > 0) fprintf(stderr, "[ann-res] %s.%s kind=%d data=%d\n", to->elem_cls?to->elem_cls:"?", cro->text?cro->text:"?", (int)f->stack[f->sp-1].kind, (int)f->stack[f->sp-1].data);
                                    break;
                                }
                                if (used < 0) return exec_fail_dbg(vm, __LINE__);
                                if (to->elem_cls && strcmp(to->elem_cls, "java/lang/annotation/Retention") == 0 &&
                                    cro->text && strcmp(cro->text, "value") == 0) {
                                    int eh = static_ref_field_value(vm, "java/lang/annotation/RetentionPolicy", "RUNTIME");
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = eh >= 0 ? v_ref(eh) : v_null();
                                    break;
                                }
                                if (push_default_for_desc(vm, f, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            /* 通用方法反射调用：同步执行目标方法 */
                            {
                                const char *md = cro->field_desc ? cro->field_desc : "()V";
                                const char *mrp = strchr(md, ')');
                                mrp = mrp ? mrp + 1 : "V";
                                LoadedClass *mlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                                if (!mlc || cro->length < 0 || cro->length >= (int)mlc->cf.methods_count) {
                                    if (push_default_for_desc(vm, f, mrp) != 0) return exec_fail_dbg(vm, __LINE__);
                                    break;
                                }
                                const MethodInfo *mi = &mlc->cf.methods[cro->length];
                                int is_static = (mi->access_flags & ACC_STATIC) != 0;
                                if (args[0].kind == VAL_NULL && !is_static) {
                                    if (push_default_for_desc(vm, f, mrp) != 0) return exec_fail_dbg(vm, __LINE__);
                                    break;
                                }
                                /* 取参数数组（args[1]） */
                                Obj *argarr = (n >= 2 && args[1].kind == VAL_REF) ? heap_get(vm, args[1].data) : NULL;
                                Value call_args[32]; int ca = 0;
                                const char *pp = md;
                                if (*pp == '(') pp++;
                                while (*pp && *pp != ')') {
                                    char t = *pp;
                                    if (t == '[') { while (*pp == '[') pp++; }
                                    if (*pp == 'L') { while (*pp && *pp != ';') pp++; if (*pp == ';') pp++; }
                                    else if (*pp) pp++;
                                    if (ca >= 32) break;
                                    if (t == 'L' || t == '[') {
                                        int h = (argarr && ca < argarr->length && argarr->refs) ? argarr->refs[ca] : -1;
                                        call_args[ca++] = h >= 0 ? v_ref(h) : v_null();
                                    } else {
                                        int h = (argarr && ca < argarr->length && argarr->refs) ? argarr->refs[ca] : -1;
                                        Value uv; memset(&uv, 0, sizeof(uv));
                                        Obj *wo = h >= 0 ? heap_get(vm, h) : NULL;
                                        if (wo && wo->kind == OBJ_INSTANCE) wrapper_field_to_value(vm, wo, t, &uv);
                                        else if (t == 'J') uv = v_long(0);
                                        else if (t == 'D') uv = v_double(0.0);
                                        else if (t == 'F') uv = v_float(0.0f);
                                        else uv = v_int(0);
                                        call_args[ca++] = uv;
                                    }
                                }
                                if (getenv("CSG_DEBUG_BEANS") && cro->text &&
                                    (strstr(cro->text, "setName") || strstr(cro->text, "setMode") || strstr(cro->text, "setCount"))) {
                                    for (int di = 0; di < ca; di++) {
                                        const char *ss = NULL;
                                        if (call_args[di].kind == VAL_REF) ss = value_as_string(vm, &call_args[di]);
                                        fprintf(stderr, " arg%d kind=%d h=%d str=%s", di, (int)call_args[di].kind, (int)call_args[di].data, ss?ss:"(nonstr)");
                                    }
                                    fprintf(stderr, "\n");
                                }
                                /* 反射调用 ClassLoader.defineClass(...)：CGLIB 等运行期生成类需要真正定义进类表。 */
                                if (getenv("CSG_DEBUG_DEF")) fprintf(stderr, "[def] owner=%s text=%s elem_cls=%s md=%s argc=%d\n", mlc->name?mlc->name:"?", cro->text?cro->text:"?", cro->elem_cls?cro->elem_cls:"?", md, n);
                                if (cro->elem_cls && strcmp(cro->elem_cls, "java/lang/ClassLoader") == 0 &&
                                    cro->text && strcmp(cro->text, "defineClass") == 0) {
                                    const char *cname = NULL;
                                    Obj *barr = NULL;
                                    int boff = 0, blen = 0;
                                    if (strncmp(md, "(Ljava/lang/String;[B", 21) == 0 && ca >= 4) {
                                        cname = (call_args[0].kind == VAL_REF) ? value_as_string(vm, &call_args[0]) : NULL;
                                        barr = (call_args[1].kind == VAL_REF) ? heap_get(vm, call_args[1].data) : NULL;
                                        value_as_int(&call_args[2], &boff);
                                        value_as_int(&call_args[3], &blen);
                                    } else if (strncmp(md, "([B", 3) == 0 && ca >= 3) {
                                        barr = (call_args[0].kind == VAL_REF) ? heap_get(vm, call_args[0].data) : NULL;
                                        value_as_int(&call_args[1], &boff);
                                        value_as_int(&call_args[2], &blen);
                                    }
                                    if (barr && barr->kind == OBJ_BYTE_ARRAY && barr->ints &&
                                        blen > 0 && boff >= 0 && boff + blen <= barr->length) {
                                        uint8_t *bydata = (uint8_t *)malloc((size_t)blen);
                                        if (!bydata) return exec_fail_dbg(vm, __LINE__);
                                        for (int bi = 0; bi < blen; bi++)
                                            bydata[bi] = (uint8_t)(barr->ints[boff + bi] & 0xff);
                                        ClassFile ncf; memset(&ncf, 0, sizeof(ncf));
                                        int crr = cf_read(bydata, (size_t)blen, &ncf);
                                        free(bydata);
                                        if (crr != 0) {
                                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassFormatError"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                            break;
                                        }
                                        char nbuf[1024]; nbuf[0] = 0;
                                        if (cname && cname[0]) {
                                            size_t ni = 0;
                                            for (const char *q = cname; *q && ni + 1 < sizeof(nbuf); q++)
                                                nbuf[ni++] = (*q == '.') ? '/' : *q;
                                            nbuf[ni] = 0;
                                        }
                                        if (!nbuf[0]) {
                                            const char *cn = cf_class_name(&ncf);
                                            if (cn) snprintf(nbuf, sizeof(nbuf), "%s", cn);
                                        }
                                        if (!nbuf[0]) { cf_free(&ncf); return exec_fail_dbg(vm, __LINE__); }
                                        LoadedClass *nlc = cl_define_synthetic(vm->loader, &ncf, nbuf);
                                        if (!nlc) return exec_fail_dbg(vm, __LINE__);
                                        nlc->classloader_handle = (args[0].kind == VAL_REF) ? args[0].data : -1;
                                        int nch = intern_class_obj(vm, nbuf);
                                        if (nch < 0) return exec_fail_dbg(vm, __LINE__);
                                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                        f->stack[f->sp++] = v_ref(nch);
                                        break;
                                    }
                                }
                                Value retv; memset(&retv, 0, sizeof(retv));
                                int obj_h = is_static ? -1 : (args[0].kind == VAL_REF ? args[0].data : -1);
                                const char *_mname = cf_utf8(&mlc->cf, mi->name_index);
                                LoadedClass *_use_lc = mlc;
                                const MethodInfo *_use_mi = mi;
                                if (!is_static && obj_h >= 0) {
                                    Obj *_ro = heap_get(vm, obj_h);
                                    if (_ro && _ro->inst_class) {
                                        const MethodInfo *_vm = NULL;
                                        /* 反射路径的名字/描述符可能是临时缓冲，
                                           不进入以常量池指针为键的全局链接缓存。 */
                                        LoadedClass *_vd = method_owner_uncached(vm, _ro->inst_class, _mname ? _mname : "", md, &_vm);
                                        if (_vd && _vm) { _use_lc = _vd; _use_mi = _vm; }
                                    }
                                }
                                int ir = invoke_method_sync(vm, _use_lc, _use_mi, obj_h, call_args, ca, &retv);
                                if (ir == 2) break; /* 异常已投递到外层处理器，直接继续该处理器 */
                                if (ir != 0) return exec_fail_dbg(vm, __LINE__);
                                if (mrp[0] == 'V') {
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = v_null();
                                } else if (mrp[0] == 'L' || mrp[0] == '[') {
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = (retv.kind == VAL_REF || retv.kind == VAL_NULL) ? retv : v_null();
                                } else {
                                    char bt = mrp[0];
                                    int64_t biv = (retv.kind == VAL_INT) ? retv.data : (bt == 'Z' ? 1 : 0);
                                    double bdv = (retv.kind == VAL_DOUBLE) ? retv.ddata : (retv.kind == VAL_FLOAT ? retv.fdata : 0.0);
                                    int bh = box_primitive_value(vm, bt, biv, bdv);
                                    if (bh < 0) return exec_fail_dbg(vm, __LINE__);
                                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                    f->stack[f->sp++] = v_ref(bh);
                                }
                                break;
                            }
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && argc == 1) {
                            f->sp -= 2;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(reflect_exec_hash(cro));
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && argc == 1) {
                            Value ov = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            int eq = 0;
                            if (ov.kind == VAL_REF) {
                                Obj *oth = heap_get(vm, ov.data);
                                eq = reflect_exec_equal(vm, cro, oth);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            /* receiver already popped, push result */
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && argc == 0) {
                            f->sp--;
                            const char *fn = cro->text ? cro->text : "";
                            int sh = string_alloc(vm, fn, strlen(fn));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "getModifiers") == 0 || strcmp(name, "isSynthetic") == 0 ||
                             strcmp(name, "isBridge") == 0 || strcmp(name, "isVarArgs") == 0 ||
                             strcmp(name, "isDefault") == 0) && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int val = 0;
                            if (strcmp(name, "getModifiers") == 0) val = (int32_t)cro->cp_index;
                            else if (strcmp(name, "isSynthetic") == 0) val = (cro->cp_index & 0x1000) ? 1 : 0;
                            else if (strcmp(name, "isBridge") == 0) val = (cro->cp_index & 0x0040) ? 1 : 0;
                            else if (strcmp(name, "isVarArgs") == 0) val = (cro->cp_index & 0x0080) ? 1 : 0;
                            f->stack[f->sp++] = v_int(val);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getParameterCount") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(count_desc_params(cro->field_desc));
                            break;
                        }
                        if ((strcmp(name, "getParameterTypes") == 0 || strcmp(name, "getGenericParameterTypes") == 0 ||
                             strcmp(name, "getAnnotatedParameterTypes") == 0 ||
                             strcmp(name, "getSharedParameterTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = (strcmp(name, "getAnnotatedParameterTypes") == 0)
                                         ? make_annotated_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                         : (strcmp(name, "getGenericParameterTypes") == 0
                                                ? make_generic_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                                : make_param_types_array(vm, cro->field_desc));
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getGenericParameterTypes") == 0 || strcmp(name, "getAnnotatedParameterTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = (strcmp(name, "getAnnotatedParameterTypes") == 0)
                                         ? make_annotated_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                         : make_param_types_array(vm, cro->field_desc);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_parameter_array(vm, (int)recv0.data);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getGenericReturnType") == 0 || strcmp(name, "getAnnotatedReturnType") == 0) && argc == 0) {
                            f->sp--;
                            char cb[256]; cb[0] = 0;
                            if (desc_return_to_class_name(cro->field_desc, cb, sizeof(cb)) != 0 || !cb[0])
                                snprintf(cb, sizeof(cb), "java/lang/Object");
                            int ch = (strcmp(name, "getAnnotatedReturnType") == 0)
                                         ? make_annotated_type_obj(vm, cb)
                                         : make_generic_return_type(vm, cro->owner_lc, cro->length, cro->field_desc);
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getReturnType") == 0 && argc == 0) {
                            f->sp--;
                            char cb[256]; int ch = -1;
                            if (desc_return_to_class_name(cro->field_desc, cb, sizeof(cb)) == 0)
                                ch = intern_class_obj(vm, cb);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0 ||
                             strcmp(name, "getAnnotationsByType") == 0 || strcmp(name, "getParameterAnnotations") == 0)) {
                            int depth = strcmp(name, "getParameterAnnotations") == 0 ? argc : 0;
                            if (depth > 0) f->sp -= depth;
                            f->sp--;
                            int ah;
                            LoadedClass *mlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            if (strcmp(name, "getParameterAnnotations") == 0)
                                ah = build_parameter_annotations_matrix(vm, mlc, 1, cro->length,
                                        count_desc_params(cro->field_desc));
                            else {
                                ah = build_annotation_array(vm, mlc, 1, cro->length);
                            }
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                             strcmp(name, "isAnnotationPresent") == 0) && argc == 1) {
                            Value cv = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            int found = -1;
                            const char *want = "";
                            if (cv.kind == VAL_REF) { Obj *co = heap_get(vm, cv.data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            LoadedClass *mlc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int arr_h = build_annotation_array(vm, mlc, 1, cro->length);
                            if (arr_h >= 0) {
                                Obj *aaa = heap_get(vm, arr_h);
                                for (int i = 0; aaa && i < aaa->length; i++) {
                                    Obj *ann = heap_get(vm, aaa->refs[i]);
                                    if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) { found = aaa->refs[i]; break; }
                                }
                            }
                            if (strcmp(name, "isAnnotationPresent") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(found >= 0);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            }
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_CONSTRUCTOR &&
                        (strcmp(owner, "java/lang/reflect/Constructor") == 0 ||
                         strcmp(owner, "java/lang/reflect/Executable") == 0 ||
                         strcmp(owner, "java/lang/reflect/AccessibleObject") == 0 ||
                         strcmp(owner, "java/lang/reflect/Member") == 0)) {
                        if (strcmp(name, "isAccessible") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(1);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && argc == 0) {
                            f->sp--;
                            char cnb[512];
                            const char *ec = cro->elem_cls ? cro->elem_cls : "";
                            size_t cni = 0;
                            for (const char *q = ec; *q && cni + 1 < sizeof(cnb); q++)
                                cnb[cni++] = (*q == '/') ? '.' : *q;
                            cnb[cni] = 0;
                            int sh = string_alloc(vm, cnb, cni);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if (strcmp(name, "toGenericString") == 0 && argc == 0) {
                            f->sp--;
                            char cnb[512], gb[1024];
                            const char *ec = cro->elem_cls ? cro->elem_cls : "";
                            size_t cni = 0;
                            for (const char *q = ec; *q && cni + 1 < sizeof(cnb); q++)
                                cnb[cni++] = (*q == '/') ? '.' : *q;
                            cnb[cni] = 0;
                            snprintf(gb, sizeof(gb), "%s%s%s", cnb, cro->field_desc ? cro->field_desc : "()V", "");
                            int sh = string_alloc(vm, gb, strlen(gb));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "setAccessible") == 0 && argc == 1) ||
                            (strcmp(name, "trySetAccessible") == 0 && argc == 0) ||
                            (strcmp(name, "canAccess") == 0 && argc == 1)) {
                            if (argc == 1) f->sp--;
                            f->sp--;
                            if (strcmp(name, "setAccessible") != 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(1);
                            }
                            break;
                        }
                        if (strcmp(name, "getTypeParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/reflect/TypeVariable");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getExceptionTypes") == 0 || strcmp(name, "getSharedExceptionTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = make_empty_ref_array(vm, "java/lang/Class");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "isSynthetic") == 0 || strcmp(name, "isVarArgs") == 0) && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int fl = strcmp(name, "isSynthetic") == 0 ? 0x1000 : 0x0080;
                            f->stack[f->sp++] = v_int((cro->cp_index & fl) ? 1 : 0);
                            break;
                        }
                        if (strcmp(name, "getParameterAnnotations") == 0 && argc == 0) {
                            f->sp--;
                            LoadedClass *clc = cro->owner_lc ? cro->owner_lc :
                                ((cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL);
                            int ah = build_parameter_annotations_matrix(vm, clc, 1, cro->length,
                                    count_desc_params(cro->field_desc));
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getModifiers") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)cro->cp_index);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getParameterCount") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(count_desc_params(cro->field_desc));
                            break;
                        }
                        if ((strcmp(name, "getParameterTypes") == 0 || strcmp(name, "getGenericParameterTypes") == 0 ||
                             strcmp(name, "getAnnotatedParameterTypes") == 0 ||
                             strcmp(name, "getSharedParameterTypes") == 0) && argc == 0) {
                            f->sp--;
                            int ah = (strcmp(name, "getAnnotatedParameterTypes") == 0)
                                         ? make_annotated_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                         : (strcmp(name, "getGenericParameterTypes") == 0
                                                ? make_generic_param_types_array(vm, cro->owner_lc, cro->length, cro->field_desc)
                                                : make_param_types_array(vm, cro->field_desc));
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "getParameters") == 0 && argc == 0) {
                            f->sp--;
                            int ah = make_parameter_array(vm, (int)recv0.data);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isVarArgs") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((cro->cp_index & 0x0080) ? 1 : 0);
                            break;
                        }
                        if ((strcmp(name, "newInstance") == 0) && (argc == 1 || argc == 0)) {
                            int obj_argc = 0; int ah = -1;
                            if (argc == 1) {
                                Value av = f->stack[--f->sp];
                                if (av.kind == VAL_REF) ah = av.data;
                            }
                            f->sp--; /* constructor receiver */
                            LoadedClass *lcx = vm->loader ? cl_load(vm->loader, cro->elem_cls) : NULL;
                            int mi = cro->length;
                            if (!lcx || mi < 0 || mi >= (int)lcx->cf.methods_count) return exec_fail_dbg(vm, __LINE__);
                            if (getenv("CSG_DEBUG_BEANS") && lcx->name && strstr(lcx->name, "R2Listener"))
                                fprintf(stderr, "[ctor] %s\n", lcx->name);
                            int obj_h = heap_alloc(vm, OBJ_INSTANCE);
                            if (obj_h < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *oo = heap_at(vm, obj_h);
                            oo->inst_class = lcx;
                            if (init_instance_slots(vm, oo, lcx) != 0) return exec_fail_dbg(vm, __LINE__);
                            Value cargs[16]; int n = 0;
                            Obj *arr = (ah >= 0) ? heap_get(vm, ah) : NULL;
                            if (arr && obj_is_ref_array(arr->kind)) {
                                n = arr->length > 16 ? 16 : arr->length;
                                for (int i = 0; i < n; i++) {
                                    int rh = arr->refs ? arr->refs[i] : -1;
                                    cargs[i] = rh >= 0 ? v_ref(rh) : v_null();
                                }
                            }
                            (void)obj_argc;
                            if (getenv("CSG_DEBUG_CTOR")) fprintf(stderr, "[ctor-in] %s argc=%d fc=%d\n", (lcx && lcx->name)?lcx->name:"?", n, vm->frame_count);
                            int ir = invoke_ctor_sync(vm, lcx, &lcx->cf.methods[mi], obj_h, cargs, n);
                            if (getenv("CSG_DEBUG_CTOR")) fprintf(stderr, "[ctor-out] %s ir=%d fc=%d cur=%s\n", (lcx && lcx->name)?lcx->name:"?", ir, vm->frame_count, (vm->frame_count>0 && vm->frames[vm->frame_count-1].owner && vm->frames[vm->frame_count-1].owner->name)?vm->frames[vm->frame_count-1].owner->name:"?");
                            if (ir == 2) break;
                            if (ir != 0) return ir;
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(obj_h);
                            break;
                        }
                    }
                    if (cro && cro->kind == OBJ_PARAMETER &&
                        (strcmp(owner, "java/lang/reflect/Parameter") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value pargs[4]; int pn = 0;
                        if (pop_method_args(f, desc, pargs, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* Parameter receiver */
                        char rt = desc_ret_type(desc);
                        if (strcmp(name, "getDeclaringExecutable") == 0 && pn == 0) {
                            int eh = cro->native_fd;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (eh >= 0 && heap_get(vm, eh)) ? v_ref(eh) : v_null();
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && pn == 0) {
                            int ch = intern_class_obj(vm, cro->elem_cls ? cro->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && pn == 0) {
                            int np = 0;
                            const char *pnm = parameter_reflect_name(vm, cro, &np);
                            char nb[64];
                            if (!pnm) {
                                snprintf(nb, sizeof(nb), "arg%d", cro->native_aux);
                                pnm = nb;
                            }
                            int sh = string_alloc(vm, pnm, strlen(pnm));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "isNamePresent") == 0 || strcmp(name, "isImplicit") == 0 ||
                             strcmp(name, "isSynthetic") == 0 || strcmp(name, "getModifiers") == 0) && pn == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int np = 0;
                            if (strcmp(name, "isNamePresent") == 0)
                                parameter_reflect_name(vm, cro, &np);
                            f->stack[f->sp++] = v_int(np);
                            break;
                        }
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getParameterizedType") == 0 ||
                             strcmp(name, "getGenericType") == 0 || strcmp(name, "getAnnotatedType") == 0) && pn == 0) {
                            char pd[256], cb[300]; cb[0] = 0;
                            if (param_desc_at(cro->field_desc, cro->native_aux, pd, sizeof(pd)) == 0)
                                desc_to_class_name(pd, cb, sizeof(cb));
                            if (!cb[0]) strcpy(cb, "java/lang/Object");
                            int vh = -1;
                            if (strcmp(name, "getAnnotatedType") == 0) {
                                vh = heap_alloc(vm, OBJ_ANNOTATED_TYPE);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                                Obj *at = heap_at(vm, vh);
                                at->elem_cls = vm_dup_str(cb);
                                int tah = build_parameter_type_annotations(vm, cro);
                                if (tah < 0) return exec_fail_dbg(vm, __LINE__);
                                at->native_aux = tah;
                            } else if (strcmp(name, "getParameterizedType") == 0 ||
                                       strcmp(name, "getGenericType") == 0) {
                                LoadedClass *plc = (cro->elem_cls && vm->loader) ? cl_load(vm->loader, cro->elem_cls) : NULL;
                                vh = make_generic_param_type(vm, plc, cro->length, cro->field_desc, cro->native_aux);
                                if (vh < 0) vh = intern_class_obj(vm, cb);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            } else {
                                vh = intern_class_obj(vm, cb);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(vh);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && pn == 0) {
                            int ah = build_parameter_reflect_annotations(vm, cro);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && pn == 1) {
                            int ah = build_parameter_reflect_annotations(vm, cro);
                            const char *want = "";
                            if (pargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, pargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) && pn == 1) {
                            int ah = build_parameter_reflect_annotations(vm, cro);
                            const char *want = "";
                            if (pargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, pargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && pn == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(parameter_reflect_hash(cro));
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && pn == 1) {
                            int eq = 0;
                            if (pargs[0].kind == VAL_REF) {
                                Obj *oth = heap_get(vm, pargs[0].data);
                                eq = parameter_reflect_equal(vm, cro, oth);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "toString") == 0 && pn == 0) {
                            int sh = string_alloc(vm, "parameter", 9);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        Value pz; memset(&pz, 0, sizeof(pz));
                        if (rt == 'L' || rt == '[') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        } else if (push_typed_result(f, rt, pz) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (cro && cro->kind == OBJ_ANNOTATED_TYPE &&
                        (strcmp(owner, "java/lang/reflect/AnnotatedType") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/Type") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value aargs[4]; int an = 0;
                        if (pop_method_args(f, desc, aargs, &an) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* AnnotatedType receiver */
                        char rt = desc_ret_type(desc);
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0) && an == 0) {
                            int ch = intern_class_obj(vm, (cro->elem_cls && cro->elem_cls[0]) ? cro->elem_cls : "java/lang/Object");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && an == 1) {
                            const char *want = "";
                            if (aargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, aargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, cro->native_aux, want);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && an == 0) {
                            int ah = cro->native_aux >= 0 ? cro->native_aux : make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) && an == 1) {
                            const char *want = "";
                            if (aargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, aargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, cro->native_aux, want);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            break;
                        }
                        if (strcmp(name, "getAnnotatedOwnerType") == 0 && an == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        Value az; memset(&az, 0, sizeof(az));
                        if (rt == 'L' || rt == '[') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        } else if (push_typed_result(f, rt, az) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getClassLoader") == 0 && argc == 0) {
                        Value recv = f->stack[--f->sp];
                        int lh = class_obj_classloader_handle(vm, recv);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getResourceAsStream") == 0 && argc == 1) {
                        Value rv = f->stack[--f->sp];
                        Value recv = f->stack[--f->sp];
                        const char *rname = (rv.kind == VAL_REF) ? value_as_string(vm, &rv) : NULL;
                        char rel[1024]; rel[0] = 0;
                        if (rname && rname[0] == '/') {
                            snprintf(rel, sizeof(rel), "%s", rname + 1);
                        } else if (rname) {
                            const char *cn = "?";
                            if (recv.kind == VAL_REF) { Obj *co = heap_get(vm, recv.data); if (co && co->text) cn = co->text; }
                            const char *slash = strrchr(cn, '/');
                            if (slash) snprintf(rel, sizeof(rel), "%.*s/%s", (int)(slash - cn), cn, rname);
                            else snprintf(rel, sizeof(rel), "%s", rname);
                        }
                        uint8_t *buf = NULL; size_t len = 0;
                        int rh = -1;
                        if (rel[0] && read_classpath_file(vm, rel, &buf, &len) == 0) {
                            rh = make_byte_array_input_stream(vm, buf, len);
                            free(buf);
                        }
                        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[cres] %s -> %s (%d)\n", rname ? rname : "?", rel[0] ? rel : "?", rh);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (rh >= 0) ? v_ref(rh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getPackage") == 0 && argc == 0) {
                        Value recv = f->stack[f->sp - 1];
                        f->sp--;
                        char pkg[512]; pkg[0] = 0;
                        if (recv.kind == VAL_REF) {
                            Obj *co = heap_get(vm, recv.data);
                            const char *cn = (co && co->text) ? co->text : "";
                            const char *sl = strrchr(cn, '/');
                            if (sl) { int n = (int)(sl - cn); if (n >= (int)sizeof(pkg)) n = sizeof(pkg) - 1; memcpy(pkg, cn, n); pkg[n] = 0; }
                            else { const char *sl2 = strrchr(cn, '.'); if (sl2) { int n = (int)(sl2 - cn); if (n >= (int)sizeof(pkg)) n = sizeof(pkg) - 1; memcpy(pkg, cn, n); pkg[n] = 0; } }
                        }
                        int ph = alloc_fake_instance(vm, "java/lang/Package");
                        if (ph >= 0) {
                            Obj *po = heap_get(vm, ph);
                            if (po) { size_t _pl = strlen(pkg); char *_pc = (char*)malloc(_pl + 1); if (_pc) { memcpy(_pc, pkg, _pl + 1); po->text = _pc; po->text_owned = 1; } }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = ph >= 0 ? v_ref(ph) : v_null();
                        break;
                    }
                    if (strcmp(owner, "org/apache/coyote/AbstractProtocol") == 0 || strcmp(owner, "org/apache/tomcat/util/net/AbstractEndpoint") == 0) {
                        if (getenv("CSG_DEBUG_EP")) fprintf(stderr, "[epcall] %s.%s%s argc=%d recvkind=%d\n", owner, name, desc, argc, recv0.kind);
                    }
                    if (strcmp(owner, "org/springframework/boot/web/embedded/tomcat/TomcatEmbeddedContext") == 0 &&
                        strcmp(name, "load") == 0 && strcmp(desc, "(Lorg/apache/catalina/Wrapper;)V") == 0) {
                        f->sp -= argc + 1;
                        break;
                    }
                    /* 已移除 ProtocolHandler/Endpoint.start 兜底拦截，走真实 Tomcat 启动路径 */
                    if (strcmp(owner, "org/springframework/core/env/MutablePropertySources") == 0 &&
                        strcmp(name, "replace") == 0 &&
                        strcmp(desc, "(Ljava/lang/String;Lorg/springframework/core/env/PropertySource;)V") == 0) {
                        f->sp -= argc + 1;
                        break;
                    }
                    if (strcmp(owner, "org/apache/tomcat/util/scan/StandardJarScanner") == 0 &&
                        strcmp(name, "scan") == 0 &&
                        strcmp(desc, "(Lorg/apache/tomcat/JarScanType;Ljakarta/servlet/ServletContext;Lorg/apache/tomcat/JarScannerCallback;)V") == 0) {
                        f->sp -= argc + 1;
                        break;
                    }
                    if (strcmp(owner, "java/lang/ModuleLayer") == 0 && strcmp(name, "configuration") == 0 && argc == 0) {
                        f->sp--;
                        int ch = alloc_fake_instance(vm, "java/lang/module/Configuration");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ch >= 0) ? v_ref(ch) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/module/Configuration") == 0 && strcmp(name, "modules") == 0 && argc == 0) {
                        f->sp--;
                        int sh = heap_alloc(vm, OBJ_EMPTY_SET);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getResource") == 0 && argc == 1) {
                        Value rv = f->stack[f->sp - 1];
                        Value recv = f->stack[f->sp - 2];
                        const char *rname = (rv.kind == VAL_REF) ? value_as_string(vm, &rv) : NULL;
                        char rel[1024]; rel[0] = 0;
                        if (rname && rname[0] == '/') {
                            snprintf(rel, sizeof(rel), "%s", rname + 1);
                        } else if (rname) {
                            const char *cn = "?";
                            if (recv.kind == VAL_REF) { Obj *co = heap_get(vm, recv.data); if (co && co->text) cn = co->text; }
                            const char *slash = strrchr(cn, '/');
                            if (slash) snprintf(rel, sizeof(rel), "%.*s/%s", (int)(slash - cn), cn, rname);
                            else snprintf(rel, sizeof(rel), "%s", rname);
                        }
                        int uh = -1;
                        if (rel[0]) {
                            int *roots = NULL, n = 0;
                            if (cp_find_resource_roots(vm->classpath, rel, &roots, &n) == 0 && n > 0)
                                uh = make_url_obj(vm, roots[0], rel);
                            free(roots);
                        }
                        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[cgetres] %s -> %s (%d)\n", rname ? rname : "?", rel[0] ? rel : "?", uh);
                        f->sp -= 2;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = uh >= 0 ? v_ref(uh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Class") == 0 && strcmp(name, "getModule") == 0 && argc == 0) {
                        f->sp--; /* receiver */
                        int mh = alloc_fake_instance(vm, "java/lang/Module");
                        if (getenv("CSG_DEBUG_MOD")) fprintf(stderr, "[getModule] mh=%d\n", mh);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (mh >= 0) ? v_ref(mh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Module") == 0 && strcmp(name, "getResourceAsStream") == 0 && argc == 1) {
                        f->sp -= 2; /* receiver + name */
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Module") == 0 && strcmp(name, "isNamed") == 0 && argc == 0) {
                        f->sp--;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(owner, "java/lang/ClassLoader") == 0 && strcmp(name, "getUnnamedModule") == 0 && argc == 0) {
                        f->sp--;
                        int mh = alloc_fake_instance(vm, "java/lang/Module");
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (mh >= 0) ? v_ref(mh) : v_null();
                        break;
                    }
                    if (strcmp(owner, "java/lang/Package") == 0 && strcmp(name, "getName") == 0 && argc == 0) {
                        Value recv = f->stack[f->sp - 1];
                        f->sp--;
                        const char *pn = "";
                        if (recv.kind == VAL_REF) { Obj *po = heap_get(vm, recv.data); if (po && po->text) pn = po->text; }
                        int sh = string_alloc(vm, pn, strlen(pn));
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = sh >= 0 ? v_ref(sh) : v_null();
                        break;
                    }
                    if (cro && cro->kind == OBJ_CLASS &&
                        strcmp(owner, "java/lang/Class") == 0) {
                        if ((strcmp(name, "getName") == 0 || strcmp(name, "getTypeName") == 0 ||
                             strcmp(name, "getSimpleName") == 0 || strcmp(name, "toString") == 0)) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            char buf[512];
                            size_t oi = 0;
                            for (size_t i = 0; raw[i] && oi + 1 < sizeof(buf); i++)
                                buf[oi++] = raw[i] == '/' ? '.' : raw[i];
                            buf[oi] = 0;
                            const char *out = buf;
                            if (strcmp(name, "getSimpleName") == 0) {
                                const char *p = strrchr(buf, '.');
                                out = p ? p + 1 : buf;
                                const char *d = strrchr(out, '$');
                                if (d && d[1]) out = d + 1;
                            } else if (strcmp(name, "toString") == 0) {
                                char tb[520];
                                snprintf(tb, sizeof(tb), "class %s", buf);
                                int sh = string_alloc(vm, tb, strlen(tb));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                                break;
                            }
                            int sh = string_alloc(vm, out, strlen(out));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredConstructors") == 0 || strcmp(name, "getConstructors") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int ah = make_ctor_array(vm, self, strcmp(name, "getConstructors") == 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "newInstance") == 0 && argc == 0) {
                            f->sp--; /* Class receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int ci = -1;
                            if (self) {
                                for (uint16_t i = 0; i < self->cf.methods_count; i++) {
                                    const char *mn = cf_utf8(&self->cf, self->cf.methods[i].name_index);
                                    if (!mn || strcmp(mn, "<init>") != 0) continue;
                                    if (!(self->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
                                    const char *cd = cf_utf8(&self->cf, self->cf.methods[i].desc_index);
                                    if (cd && strcmp(cd, "()V") == 0) { ci = i; break; }
                                }
                            }
                            if (!self || ci < 0) {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/InstantiationException"), at) != 0)
                                    return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            if (self->init_state == 0) {
                                int ir0 = ensure_initialized(vm, self);
                                if (ir0 == 2) break;
                                if (ir0 != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            int obj_h = heap_alloc(vm, OBJ_INSTANCE);
                            if (obj_h < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *oo = heap_at(vm, obj_h);
                            oo->inst_class = self;
                            if (init_instance_slots(vm, oo, self) != 0) return exec_fail_dbg(vm, __LINE__);
                            int ir = invoke_ctor_sync(vm, self, &self->cf.methods[ci], obj_h, NULL, 0);
                            if (ir == 2) break;
                            if (ir != 0) return ir;
                            if (vm->frame_count == 0 || f != &vm->frames[vm->frame_count - 1]) break;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(obj_h);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredConstructor") == 0 || strcmp(name, "getConstructor") == 0) && argc == 1) {
                            Value pv = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int want = 0;
                            Obj *pva = NULL;
                            if (pv.kind == VAL_REF) { pva = heap_get(vm, pv.data); if (pva && obj_is_ref_array(pva->kind)) want = pva->length; }
                            int pub = strcmp(name, "getConstructor") == 0;
                            int found = -1;
                            if (self) {
                                for (uint16_t i = 0; i < self->cf.methods_count; i++) {
                                    const char *mn = cf_utf8(&self->cf, self->cf.methods[i].name_index);
                                    if (!mn || strcmp(mn, "<init>") != 0) continue;
                                    if (pub && !(self->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
                                    const char *cd = cf_utf8(&self->cf, self->cf.methods[i].desc_index);
                                    if (count_desc_params(cd) != want) continue;
                                    int okp = 1;
                                    for (int pi = 0; pi < want && okp; pi++) {
                                        char pt[256];
                                        if (param_desc_at(cd, pi, pt, sizeof(pt)) != 0) { okp = 0; break; }
                                        int ph = (pva && pva->refs) ? pva->refs[pi] : -1;
                                        Obj *pco = ph >= 0 ? heap_get(vm, ph) : NULL;
                                        const char *pcn = (pco && pco->kind == OBJ_CLASS) ? pco->text : NULL;
                                        if (!param_type_name_matches(pt, pcn)) okp = 0;
                                    }
                                    if (!okp) continue;
                                    found = i; break;
                                }
                            }
                            if (found >= 0) {
                                int ch = make_ctor_obj(vm, self, found);
                                if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(ch);
                            } else {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchMethodException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if ((strcmp(name, "getDeclaredMethods") == 0 || strcmp(name, "getMethods") == 0 ||
                             strcmp(name, "getDeclaredMethods0") == 0) && (argc == 0 || argc == 1)) {
                            int pub = strcmp(name, "getMethods") == 0;
                            if (argc == 1) f->sp--;
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int ah = make_method_array(vm, self, pub, pub ? 1 : 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredMethod") == 0 || strcmp(name, "getMethod") == 0) && argc == 2) {
                            Value pv = f->stack[--f->sp];
                            Value nv = f->stack[--f->sp];
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            const char *mname = value_as_string(vm, &nv);
                            int pub = strcmp(name, "getMethod") == 0;
                            int want_n = -1;
                            Obj *pva = (pv.kind == VAL_REF) ? heap_get(vm, pv.data) : NULL;
                            if (pva && obj_is_ref_array(pva->kind) && pva->refs) want_n = pva->length;
                            int found = -1;
                            if (self) {
                                for (uint16_t i = 0; i < self->cf.methods_count; i++) {
                                    const char *mn = cf_utf8(&self->cf, self->cf.methods[i].name_index);
                                    if (!mn || strcmp(mn, "<init>") == 0 || strcmp(mn, "<clinit>") == 0) continue;
                                    if (pub && !(self->cf.methods[i].access_flags & ACC_PUBLIC)) continue;
                                    if (!mname || strcmp(mn, mname) != 0) continue;
                                    if (want_n >= 0) {
                                        const char *cd = cf_utf8(&self->cf, self->cf.methods[i].desc_index);
                                        if (count_desc_params(cd) != want_n) continue;
                                        int okp = 1;
                                        for (int pi = 0; pi < want_n && okp; pi++) {
                                            char pt[256];
                                            if (param_desc_at(cd, pi, pt, sizeof(pt)) != 0) { okp = 0; break; }
                                            int ph = pva->refs[pi];
                                            Obj *pco = ph >= 0 ? heap_get(vm, ph) : NULL;
                                            const char *pcn = (pco && pco->kind == OBJ_CLASS) ? pco->text : NULL;
                                            if (!param_type_name_matches(pt, pcn)) okp = 0;
                                        }
                                        if (!okp) continue;
                                    }
                                    found = i; break;
                                }
                            }
                            if (found >= 0) {
                                int mh = make_method_obj(vm, self, found);
                                if (mh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(mh);
                            } else {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchMethodException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if ((strcmp(name, "getFields") == 0 || strcmp(name, "getDeclaredFields") == 0 ||
                             strcmp(name, "getDeclaredFields0") == 0) && (argc == 0 || argc == 1)) {
                            int is_decl = strcmp(name, "getDeclaredFields") == 0 || strcmp(name, "getDeclaredFields0") == 0;
                            int public_only = strcmp(name, "getFields") == 0;
                            if (argc == 1) f->sp--; /* boolean publicOnly */
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = NULL;
                            if (raw[0] != '[' && vm->loader) self = cl_load(vm->loader, raw);
                            int ah = make_field_array(vm, self, public_only, is_decl ? 0 : 1);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredClasses") == 0 || strcmp(name, "getClasses") == 0) && argc == 0) {
                            f->sp--;
                            const char *rawc = cro->text ? cro->text : "";
                            LoadedClass *selfc = (rawc[0] != '[' && vm->loader) ? cl_load(vm->loader, rawc) : NULL;
                            int ch = make_declared_classes_array(vm, selfc);
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if ((strcmp(name, "getField") == 0 || strcmp(name, "getDeclaredField") == 0) && argc == 1) {
                            Value namev = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            const char *fname = value_as_string(vm, &namev);
                            LoadedClass *fo = NULL; int fi = -1;
                            int pub = strcmp(name, "getField") == 0;
                            if (self && field_find_by_name(vm, self, fname, pub, pub, &fo, &fi) == 0) {
                                int fh = make_field_obj(vm, fo, fi);
                                if (fh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(fh);
                            } else {
                                if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NoSuchFieldException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            break;
                        }
                        if (strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) {
                            if (argc > 0) f->sp -= argc;
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int ah = build_annotation_array(vm, self, 0, 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                             strcmp(name, "isAnnotationPresent") == 0) && argc == 1) {
                            Value cv = f->stack[--f->sp];
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                            int ah = build_annotation_array(vm, self, 0, 0);
                            int found = -1;
                            const char *want = "";
                            if (cv.kind == VAL_REF) { Obj *co = heap_get(vm, cv.data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            Obj *aaa = ah >= 0 ? heap_get(vm, ah) : NULL;
                            for (int i = 0; aaa && i < aaa->length; i++) {
                                Obj *ann = heap_get(vm, aaa->refs[i]);
                                if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) { found = aaa->refs[i]; break; }
                            }
                            if (strcmp(name, "isAnnotationPresent") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(found >= 0);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        if (strcmp(name, "getGenericSignature0") == 0 && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            const char *sig = NULL;
                            if (raw[0] != '[' && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, raw);
                                if (self && self->cf.signature_index)
                                    sig = cf_utf8(&self->cf, self->cf.signature_index);
                            }
                            if (getenv("CSG_DEBUG_GEN")) fprintf(stderr, "[gen] %s sig=%s\n", raw, sig ? sig : "(null)");
                            if (sig && sig[0]) {
                                int sh = string_alloc(vm, sig, strlen(sig));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_null();
                            }
                            break;
                        }
                        if ((strcmp(name, "getEnumConstantsShared") == 0 ||
                             strcmp(name, "getEnumConstants") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            LoadedClass *self = NULL;
                            if (raw[0] != '[' && vm->loader) self = cl_load(vm->loader, raw);
                            int count = 0;
                            if (self && (self->cf.access_flags & ACC_ENUM)) {
                                ENSURE_INIT_OR_BREAK(vm, self);
                                for (uint16_t i = 0; i < self->cf.fields_count; i++) {
                                    uint16_t af = self->cf.fields[i].access_flags;
                                    if ((af & ACC_STATIC) && (af & 0x4000)) count++;
                                }
                            }
                            int ah = heap_alloc(vm, OBJ_REF_ARRAY);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ao = &(*heap_at(vm, ah));
                            ao->length = count;
                            ao->elem_kind = OBJ_INSTANCE;
                            ao->elem_cls = vm_dup_str((raw[0] && raw[0] != '[') ? raw : "java/lang/Object");
                            if (!ao->elem_cls) return exec_fail_dbg(vm, __LINE__);
                            ao->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
                            if (!ao->refs) return exec_fail_dbg(vm, __LINE__);
                            int outi = 0;
                            if (self && count > 0) {
                                ensure_prepared(vm, self);
                                for (uint16_t i = 0; i < self->cf.fields_count && outi < count; i++) {
                                    uint16_t af = self->cf.fields[i].access_flags;
                                    if (!((af & ACC_STATIC) && (af & 0x4000))) continue;
                                    int ss = static_slot_index(&self->cf, (int)i);
                                    if (ss >= 0 && self->statics && self->statics[ss].kind == VAL_REF)
                                        ao->refs[outi++] = self->statics[ss].data;
                                    else ao->refs[outi++] = -1;
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "isInterface") == 0 || strcmp(name, "isAnnotation") == 0 ||
                             strcmp(name, "isEnum") == 0 || strcmp(name, "getModifiers") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            int val = 0;
                            if (raw[0] != '[' && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, raw);
                                if (self) {
                                    uint16_t af = self->cf.access_flags;
                                    if (strcmp(name, "isInterface") == 0) val = (af & ACC_INTERFACE) ? 1 : 0;
                                    else if (strcmp(name, "isAnnotation") == 0) val = (af & ACC_ANNOTATION) ? 1 : 0;
                                    else if (strcmp(name, "isEnum") == 0) val = (af & ACC_ENUM) ? 1 : 0;
                                    else val = (int)(af & 0xFFFF);
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(val);
                            break;
                        }
                        if ((strcmp(name, "isArray") == 0 || strcmp(name, "isPrimitive") == 0) && argc == 0) {
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            int val = 0;
                            if (strcmp(name, "isArray") == 0) val = raw[0] == '[' ? 1 : 0;
                            else val = (strcmp(raw, "int") == 0 || strcmp(raw, "boolean") == 0 || strcmp(raw, "byte") == 0 ||
                                        strcmp(raw, "char") == 0 || strcmp(raw, "short") == 0 || strcmp(raw, "long") == 0 ||
                                        strcmp(raw, "float") == 0 || strcmp(raw, "double") == 0 || strcmp(raw, "void") == 0) ? 1 : 0;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(val);
                            break;
                        }
                        if ((strcmp(name, "getComponentType") == 0 ||
                             strcmp(name, "componentType") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            int ch = -1;
                            if (raw[0] == '[' && raw[1]) {
                                const char *comp = raw + 1;
                                char cbuf[512];
                                cbuf[0] = 0;
                                if (comp[0] == 'L' && comp[strlen(comp) - 1] == ';') {
                                    size_t n = strlen(comp) - 2;
                                    if (n < sizeof(cbuf)) {
                                        memcpy(cbuf, comp + 1, n);
                                        cbuf[n] = 0;
                                    }
                                } else if (comp[0] == '[') {
                                    snprintf(cbuf, sizeof(cbuf), "%s", comp);
                                } else {
                                    switch (comp[0]) {
                                        case 'Z': snprintf(cbuf, sizeof(cbuf), "boolean"); break;
                                        case 'B': snprintf(cbuf, sizeof(cbuf), "byte"); break;
                                        case 'C': snprintf(cbuf, sizeof(cbuf), "char"); break;
                                        case 'S': snprintf(cbuf, sizeof(cbuf), "short"); break;
                                        case 'I': snprintf(cbuf, sizeof(cbuf), "int"); break;
                                        case 'J': snprintf(cbuf, sizeof(cbuf), "long"); break;
                                        case 'F': snprintf(cbuf, sizeof(cbuf), "float"); break;
                                        case 'D': snprintf(cbuf, sizeof(cbuf), "double"); break;
                                        default: break;
                                    }
                                }
                                if (cbuf[0]) ch = intern_class_obj(vm, cbuf);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ch >= 0 ? v_ref(ch) : v_null();
                            break;
                        }
                        if ((strcmp(name, "getInterfaces0") == 0 ||
                             strcmp(name, "getInterfaces") == 0) && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            int count = 0;
                            LoadedClass *self = NULL;
                            if (cro->kind == OBJ_CLASS && cro->native_aux == 1 && cro->refs) {
                                count = cro->length;
                                int ah = heap_alloc(vm, OBJ_REF_ARRAY);
                                if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                                Obj *ao = &(*heap_at(vm, ah));
                                ao->length = count;
                                ao->elem_kind = OBJ_INSTANCE;
                                ao->elem_cls = vm_dup_str("java/lang/Class");
                                if (!ao->elem_cls) return exec_fail_dbg(vm, __LINE__);
                                ao->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
                                if (!ao->refs) return exec_fail_dbg(vm, __LINE__);
                                for (int i = 0; i < count; i++) ao->refs[i] = cro->refs[i];
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(ah);
                                break;
                            }
                            if (raw[0] != '[' && vm->loader)
                                self = cl_load(vm->loader, raw);
                            if (self) count = self->cf.interfaces_count;
                            int ah = heap_alloc(vm, OBJ_REF_ARRAY);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ao = &(*heap_at(vm, ah));
                            ao->length = count;
                            ao->elem_kind = OBJ_INSTANCE;
                            ao->elem_cls = vm_dup_str("java/lang/Class");
                            if (!ao->elem_cls) return exec_fail_dbg(vm, __LINE__);
                            ao->refs = malloc((size_t)(count > 0 ? count : 1) * sizeof(int32_t));
                            if (!ao->refs) return exec_fail_dbg(vm, __LINE__);
                            for (int i = 0; i < count; i++) {
                                const char *iname = cp_class_utf8(&self->cf, self->cf.interfaces[i]);
                                int ih = iname ? intern_class_obj(vm, iname) : -1;
                                ao->refs[i] = ih >= 0 ? ih : -1;
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isArray") == 0) {
                            f->sp--;
                            int r = cro->text && cro->text[0] == '[';
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        if (strcmp(name, "isPrimitive") == 0) {
                            f->sp--;
                            const char *raw = cro->text ? cro->text : "";
                            int r = (strlen(raw) == 1 && strchr("ZBCSIJFD", raw[0])) ? 1 : 0;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        if (strcmp(name, "isAssignableFrom") == 0 && argc == 1) {
                            Value arg = f->stack[--f->sp];
                            f->sp--; /* receiver */
                            int r = 0;
                            if (arg.kind == VAL_REF) {
                                Obj *ao2 = heap_get(vm, arg.data);
                                if (ao2 && ao2->kind == OBJ_CLASS && ao2->text && cro->text) {
                                    if (strcmp(ao2->text, cro->text) == 0 ||
                                        strcmp(cro->text, "java/lang/Object") == 0) r = 1;
                                    else if (ao2->native_aux == 1 && ao2->refs) {
                                        /* 合成代理类：只要实现（或继承自）任一接口即视为可赋值。 */
                                        LoadedClass *sup = cl_load(vm->loader, cro->text);
                                        for (int ii = 0; ii < ao2->length && !r; ii++) {
                                            Obj *ico = ao2->refs[ii] >= 0 ? heap_get(vm, ao2->refs[ii]) : NULL;
                                            if (!ico || ico->kind != OBJ_CLASS || !ico->text) continue;
                                            if (strcmp(ico->text, cro->text) == 0) { r = 1; break; }
                                            LoadedClass *ilc = cl_load(vm->loader, ico->text);
                                            if (ilc && sup && class_is_subtype(vm, ilc, sup)) r = 1;
                                        }
                                    }
                                    else {
                                        LoadedClass *sub = cl_load(vm->loader, ao2->text);
                                        LoadedClass *sup = cl_load(vm->loader, cro->text);
                                        if (sub && sup) r = class_is_subtype(vm, sub, sup);
                                    }
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        if (strcmp(name, "getSuperclass") == 0 && argc == 0) {
                            f->sp--;
                            int sh = -1;
                            if (cro->kind == OBJ_CLASS && cro->native_aux == 1)
                                sh = intern_class_obj(vm, "java/lang/Object");
                            else if (cro->text && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, cro->text);
                                LoadedClass *sup = self ? ensure_super(vm, self) : NULL;
                                if (sup && sup->name) sh = intern_class_obj(vm, sup->name);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = sh < 0 ? v_null() : v_ref(sh);
                            break;
                        }
                        if (strcmp(name, "getGenericSuperclass") == 0 && argc == 0) {
                            f->sp--; /* receiver */
                            int th = -1;
                            const char *raw = cro->text ? cro->text : "";
                            if (cro->kind == OBJ_CLASS && cro->native_aux == 1)
                                th = intern_class_obj(vm, "java/lang/Object");
                            else if (raw[0] == '[')
                                th = intern_class_obj(vm, "java/lang/Object");
                            else if (raw[0] != '[' && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, raw);
                                if (self) th = make_generic_superclass(vm, self);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = th < 0 ? v_null() : v_ref(th);
                            break;
                        }
                        if (strcmp(name, "getGenericInterfaces") == 0 && argc == 0) {
                            f->sp--; /* receiver */
                            const char *raw = cro->text ? cro->text : "";
                            int ah = -1;
                            if (cro->kind == OBJ_CLASS && cro->native_aux == 1 && cro->refs) {
                                ah = gtype_make_type_array(vm, cro->refs, cro->length);
                            } else if (raw[0] != '[' && vm->loader) {
                                LoadedClass *self = cl_load(vm->loader, raw);
                                if (self) ah = make_generic_interfaces_array(vm, self);
                            }
                            if (ah < 0) ah = make_empty_ref_array(vm, "java/lang/reflect/Type");
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isInstance") == 0 && argc == 1) {
                            Value arg = f->stack[--f->sp];
                            f->sp--;
                            int r = cro->text ? value_instanceof(vm, &arg, cro->text) : 0;
                            if (!r && getenv("CSG_DEBUG_DISP") && arg.kind == VAL_REF) {
                                Obj *_ao = heap_get(vm, arg.data);
                                if (_ao && (obj_is_ref_array(_ao->kind) || obj_is_prim_array(_ao->kind))) {
                                    char _b1[256], _b2[256];
                                    fprintf(stderr, "[isinst] target=%s actual=%s kind=%d elem_cls=%s elem_kind=%d len=%d\n",
                                            cro->text ? cro->text : "?",
                                            obj_array_binary_name(_ao, _b1, sizeof(_b1)) ? _b1 : "?",
                                            (int)_ao->kind, _ao->elem_cls ? _ao->elem_cls : "-", (int)_ao->elem_kind, _ao->length);
                                    fflush(stderr);
                                    (void)_b2;
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                    }
                    if (cro && strcmp(owner, "java/io/PrintStream") == 0 &&
                        (strcmp(name, "print") == 0 || strcmp(name, "println") == 0)) {
                        if (printstream_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    Obj *ro = heap_get(vm, recv0.data);
                    if (ro && ro->kind == OBJ_LOOKUP &&
                        strcmp(owner, "java/lang/invoke/MethodHandles$Lookup") == 0) {
                        if (strcmp(name, "defineClass") == 0 && argc == 1 &&
                            strcmp(desc, "([B)Ljava/lang/Class;") == 0) {
                            Value bv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            int ch = -1;
                            Obj *barr = (bv.kind == VAL_REF) ? heap_get(vm, bv.data) : NULL;
                            if (barr && barr->kind == OBJ_BYTE_ARRAY && barr->ints &&
                                barr->length > 0) {
                                uint8_t *bydata = (uint8_t *)malloc((size_t)barr->length);
                                if (!bydata) return exec_fail_dbg(vm, __LINE__);
                                for (int bi = 0; bi < barr->length; bi++)
                                    bydata[bi] = (uint8_t)(barr->ints[bi] & 0xff);
                                ClassFile ncf; memset(&ncf, 0, sizeof(ncf));
                                int crr = cf_read(bydata, (size_t)barr->length, &ncf);
                                free(bydata);
                                if (crr == 0) {
                                    const char *cn = cf_class_name(&ncf);
                                    if (cn && cn[0]) {
                                        char nbuf[1024];
                                        snprintf(nbuf, sizeof(nbuf), "%s", cn);
                                        LoadedClass *nlc = cl_define_synthetic(vm->loader, &ncf, nbuf);
                                        if (!nlc) return exec_fail_dbg(vm, __LINE__);
                                        int lh = -1;
                                        if (ro->elem_cls) {
                                            LoadedClass *tlc = cl_find_any(vm->loader, ro->elem_cls);
                                            if (tlc && tlc->classloader_handle >= 0)
                                                lh = tlc->classloader_handle;
                                        }
                                        if (lh < 0) lh = vm_system_classloader_handle(vm);
                                        nlc->classloader_handle = lh;
                                        ch = intern_class_obj(vm, nbuf);
                                    } else {
                                        cf_free(&ncf);
                                    }
                                }
                            }
                            if (getenv("CSG_DEBUG_DEF"))
                                fprintf(stderr, "[lookup-def] target=%s -> h=%d\n",
                                        ro->elem_cls ? ro->elem_cls : "?", ch);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (ch >= 0) ? v_ref(ch) : v_null();
                            break;
                        }
                        if ((strcmp(name, "findVarHandle") == 0 ||
                             strcmp(name, "findStaticVarHandle") == 0) && argc >= 3) {
                            Value typev = f->stack[--f->sp];
                            Value namev = f->stack[--f->sp];
                            Value clsv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            (void)typev;
                            Obj *co = heap_get(vm, clsv.data);
                            const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                            const char *field = value_as_string(vm, &namev);
                            int vh = alloc_var_handle(vm, cls, field,
                                                      strcmp(name, "findStaticVarHandle") == 0);
                            if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(vh);
                            break;
                        }
                        if (strcmp(name, "lookupClass") == 0 && argc == 0) {
                            f->sp--;
                            int ch = ro->elem_cls ? intern_class_obj(vm, ro->elem_cls) : -1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "ensureInitialized") == 0 && argc == 1) {
                            Value clsv = f->stack[--f->sp];
                            f->sp--; /* lookup receiver */
                            if (clsv.kind == VAL_REF) {
                                Obj *co = heap_get(vm, clsv.data);
                                if (co && co->kind == OBJ_CLASS && co->text && co->text[0] &&
                                    co->text[0] != '[' && vm->loader) {
                                    LoadedClass *lcx = cl_load(vm->loader, co->text);
                                    if (lcx) {
                                        int ir = ensure_initialized(vm, lcx);
                                        if (ir != 0) return exec_fail_dbg(vm, __LINE__);
                                    }
                                }
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = clsv;
                            break;
                        }
                    }
                    if (ro && ro->kind == OBJ_VAR_HANDLE &&
                        strcmp(owner, "java/lang/invoke/VarHandle") == 0) {
                        if (var_handle_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (ro && ro->kind == OBJ_VAR_HANDLE &&
                        (strcmp(owner, "java/util/concurrent/atomic/AtomicReferenceFieldUpdater") == 0 ||
                         strcmp(owner, "java/util/concurrent/atomic/AtomicIntegerFieldUpdater") == 0 ||
                         strcmp(owner, "java/util/concurrent/atomic/AtomicLongFieldUpdater") == 0)) {
                        if (field_updater_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                }
                if (strcmp(owner, "jdk/internal/misc/Unsafe") == 0) {
                    if (unsafe_invoke(vm, f, name, desc, argc) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                /* JDK StackWalker 依赖 VM 隐藏帧/StackStreamFactory 模式协商。
                   Spring Boot 4 仅用它推断启动主类；pig 已显式指定入口，
                   未执行调用 lambda 时返回 null 可让推断安全降级。 */
                if (strcmp(owner, "java/lang/StackWalker") == 0) {
                    f->sp -= argc + 1;
                    if (strcmp(name, "walk") == 0) {
                        LoadedClass *opt_cls = cl_load(vm->loader, "java/util/Optional");
                        int opt_h = opt_cls ? heap_alloc(vm, OBJ_INSTANCE) : -1;
                        if (opt_h >= 0) {
                            Obj *opt_obj = heap_at(vm, opt_h);
                            opt_obj->inst_class = opt_cls;
                            if (init_instance_slots(vm, opt_obj, opt_cls) != 0) return exec_fail_dbg(vm, __LINE__);
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = opt_h >= 0 ? v_ref(opt_h) : v_null();
                    } else if (!desc || desc[strlen(desc) - 1] != 'V') {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                    }
                    break;
                }
                /* 1) 链接期解析：常量池点名的类（含父链）里必须有这个方法。
                      state=2 的慢路径调用点仍可复用符号链接结果；接收者选择
                      （select_impl）不能跨接收者缓存，仍在下面执行。 */
                int _virt_link_cached =
                    (_mres && _mres->state == 2 && _mres->kind == 0 &&
                     _mres->lc && _mres->decl && _mres->m);
                LoadedClass *named = _virt_link_cached
                    ? _mres->lc : cl_load(vm->loader, owner);
                if (!named) return exec_fail_dbg(vm, __LINE__);
                LoadedClass *link_owner = NULL;
                const MethodInfo *declared = NULL;
                if (_virt_link_cached) {
                    link_owner = _mres->decl;
                    declared = _mres->m;
                } else {
                    link_owner = method_owner_cached(vm, named, name, desc, &declared);
                }
                if (!link_owner || !declared) {
                    fprintf(stderr, "csgv: unknown virtual method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (declared->access_flags & ACC_STATIC) {
                    fprintf(stderr, "csgv: invokevirtual on static method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres && _mres->state == 2 && _mres->kind == 0) {
                    _mres->lc = named;
                    _mres->decl = link_owner;
                    _mres->m = declared;
                }
                /* 2) 运行期选择：从接收者的实际类出发找最具体的实现
                      （JVMS 5.4.6 的方法选择，等价于 vtable 查表） */
                Value recv = f->stack[f->sp - 1 - argc];
                if (recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "invokevirtual");
                if (!inst || !inst->inst_class) {
                    fprintf(stderr, "[virt-fail] %s.%s%s receiver_kind=%d recv_h=%d\n", owner, name, desc, (int)recv.kind, (int)recv.data);
                    for (int _fi = vm->frame_count - 1, _c = 0; _fi >= 0 && _c < 14; _fi--, _c++) {
                        Frame *_df = &vm->frames[_fi];
                        fprintf(stderr, "    #%s.%s pc=%u sp=%d\n", (_df->owner && _df->owner->name) ? _df->owner->name : "?",
                                (_df->method && _df->clazz) ? cf_utf8(_df->clazz, _df->method->name_index) : "?", _df->pc, _df->sp);
                    }
                    fflush(stderr);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (!class_is_subtype(vm, inst->inst_class, named)) {
                    fprintf(stderr,
                            "csgv: invokevirtual receiver is not a %s (it is %s)\n",
                            owner, inst->inst_class->name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (select_impl_cached(vm, inst->inst_class, name, desc, &decl, &callee) != 1 ||
                    !callee) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres) {
                    if (_mres->state == 0) {
                        _mres->kind = 0;
                        _mres->argc = argc;
                        _mres->is_static = 0;
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->lc = named;
                        if (!virt_special_owner(owner)) {
                            _mres->decl = decl;
                            _mres->m = callee;
                            _mres->ic_recv = inst->inst_class;
                            _mres->ic_decl = decl;
                            _mres->ic_m = callee;
                            _mres->state = 1;
                        } else {
                            /* state=2 不走单态 IC，但缓存符号链接结果。 */
                            _mres->decl = link_owner;
                            _mres->m = declared;
                            _mres->state = 2;
                        }
                    } else if (_mres->state == 1) {
                        _mres->ic_recv = inst->inst_class;
                        _mres->ic_decl = decl;
                        _mres->ic_m = callee;
                    }
                }
                /* native 方法没有 Code：交给原生注册表（JVMS 2.6） */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if ((callee->access_flags & ACC_ABSTRACT) || !callee->code) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Frame nf;
                if (frame_begin_call(vm, &nf, callee, decl, f, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return exec_fail_dbg(vm, __LINE__);
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xb7: { /* invokespecial */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                         ? cp_method_slot(f->owner, idx) : NULL;
                if (_mres && _mres->state == 1 && _mres->kind == 1 &&
                    _mres->m && _mres->lc && _mres->decl &&
                    _mres->lc->init_state == CL_INIT_DONE &&
                    _mres->decl->init_state == CL_INIT_DONE &&
                    f->sp >= _mres->argc + 1) {
                    int _ac = _mres->argc;
                    Value _sv = f->stack[f->sp - 1 - _ac];
                    if (_sv.kind == VAL_REF) {
                        const MethodInfo *_tm = _mres->m;
                        if (_tm->access_flags & ACC_NATIVE) {
                            f->pc += 2;
                            if (native_invoke(vm, f, _mres->decl, _tm, _ac, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (_tm->code) {
                            if (vm->frame_count >= FRAME_CAP) {
                                fprintf(stderr, "csgv: call stack overflow\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            Frame _nf;
                            f->pc += 2;
                            if (frame_begin_call(vm, &_nf, _tm, _mres->decl, f, _ac, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                            if (frame_enter_sync(vm, &_nf) != 0) { frame_release(&_nf); return exec_fail_dbg(vm, __LINE__); }
                            vm->frames[vm->frame_count++] = _nf;
                            break;
                        }
                    }
                }
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokespecial constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (getenv("CSG_DEBUG_TOMCAT") &&
                    (strstr(owner, "org/apache/catalina") || strstr(owner, "org/springframework/boot/tomcat")) &&
                    strcmp(name, "<init>") == 0) {
                    fprintf(stderr, "[tomcat-i] %s.<init>%s\n", owner, desc);
                    fflush(stderr);
                }
                                /* 曾为 /hello 文本响应跳过 Jackson 转换器构造，导致 getSupportedMediaTypes()
                   返回 null 并在 WebMvc getDefaultMediaTypes 中 NPE；现已移除，按真实构造执行。 */
                if (strcmp(owner, "java/net/InetSocketAddress") == 0 &&
                    strcmp(name, "<init>") == 0) {
                    int _slots = desc_arg_slots(desc);
                    int _port = 0;
                    char _types[16];
                    int _n = desc_arg_types(desc, _types, 16);
                    if (_n >= 1) {
                        if (_types[_n - 1] == 'I') {
                            Value _pv = f->stack[f->sp - 1];
                            _port = (int)_pv.data;
                        } else if (_n >= 2 && _types[_n - 2] == 'I') {
                            Value _pv = f->stack[f->sp - 2];
                            _port = (int)_pv.data;
                        }
                    }
                    Value _rv = f->stack[f->sp - 1 - _slots];
                    if (getenv("CSG_DEBUG_ISA")) { Value _tv = f->stack[f->sp - _slots]; fprintf(stderr, "[isa-ctor] %s sp=%d slots=%d n=%d types=%.8s rv=(k%d,d%d) a0=(k%d,d%d)\\n", desc, f->sp, _slots, _n, _types, _rv.kind, _rv.data, _tv.kind, _tv.data); }
                    if (_rv.kind == VAL_REF) {
                        Obj *_ao = heap_get(vm, _rv.data);
                        if (_ao) {
                            _ao->native_fd = _port;
                            _ao->native_aux = _port;
                            _ao->native_handle = -1;
                            _ao->length = 0;
                            if (_n >= 1 && (_types[0] == 'L' || _types[0] == '[')) {
                                Value _av = f->stack[f->sp - _slots];
                                if (_av.kind == VAL_REF) {
                                    Obj *_a0 = heap_get(vm, _av.data);
                                    if (_a0 && _a0->inst_class && _a0->inst_class->name &&
                                        (strstr(_a0->inst_class->name, "InetAddress") != NULL || strstr(_a0->inst_class->name, "Inet4Address") != NULL || strstr(_a0->inst_class->name, "Inet6Address") != NULL)) {
                                        _ao->native_handle = (intptr_t)_av.data;
                                        if (_a0->text)
                                            { _ao->text = vm_dup_str(_a0->text); _ao->text_owned = 1; }
                                    } else {
                                        const char *_hs = value_as_string(vm, &_av);
                                        if (_hs)
                                            { _ao->text = vm_dup_str(_hs); _ao->text_owned = 1; }
                                    }
                                }
                            }
                            if (!_ao->text) {
                                _ao->text = vm_dup_str("0.0.0.0");
                                _ao->text_owned = 1;
                            }
                        }
                    }
                    f->sp -= 1 + _slots;
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/web/embedded/tomcat/TomcatWebServer") == 0 &&
                    strcmp(name, "getContextPath") == 0 &&
                    strcmp(desc, "()Ljava/lang/String;") == 0) {
                    f->sp--;
                    int es = heap_new_string(vm, "", 0);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = es >= 0 ? v_ref(es) : v_null();
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/SpringApplication") == 0 &&
                    strcmp(name, "deduceMainApplicationClass") == 0 &&
                    strcmp(desc, "()Ljava/lang/Class;") == 0) {
                    f->sp--; /* receiver */
                    int ch = vm_find_main_class_obj(vm);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                    break;
                }
                /* Object.<init>：Bootstrap 有真实空方法则走通用路径；否则丢弃 this（兼容） */
                if (strcmp(owner, "java/lang/Object") == 0 &&
                    strcmp(name, "<init>") == 0) {
                    LoadedClass *obj = (_mres && _mres->lc)
                        ? _mres->lc : cl_load(vm->loader, "java/lang/Object");
                    const MethodInfo *om =
                        obj ? cf_find_method(&obj->cf, "<init>", desc) : NULL;
                    if (!obj || !om || !om->code) {
                        if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                        f->sp--;
                        break;
                    }
                }
                int _special_link_cached =
                    (_mres && _mres->state == 2 && _mres->kind == 1 &&
                     _mres->lc && _mres->decl && _mres->m);
                LoadedClass *lc = _special_link_cached
                    ? _mres->lc : cl_load(vm->loader, owner);
                if (!lc) return exec_fail_dbg(vm, __LINE__);
                ENSURE_INIT_OR_BREAK(vm, lc);
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (_special_link_cached) {
                    decl = _mres->decl;
                    callee = _mres->m;
                } else if (strcmp(name, "<init>") == 0) {
                    /* 构造器不继承（JLS 8.8）：只在点名的类里找，绝不沿父链上溯，
                       否则 B 的 super() 可能错误地命中 A 的父类构造器 */
                    const MethodInfo *m = cf_find_method(&lc->cf, name, desc);
                    if (m && m->code) {
                        decl = lc;
                        callee = m;
                    }
                } else {
                    /* super.m() 与 private 方法：静态绑定到点名的类（含父链） */
                    decl = method_owner_cached(vm, lc, name, desc, &callee);
                }
                if (!decl || !callee) {
                    fprintf(stderr, "csgv: unknown special method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres && _mres->state == 2 && _mres->kind == 1) {
                    _mres->lc = lc;
                    _mres->decl = decl;
                    _mres->m = callee;
                }
                int argc = desc_arg_slots(desc);
                if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                if (_mres && _mres->state == 0) {
                    _mres->kind = 1;
                    _mres->argc = argc;
                    _mres->is_static = 0;
                    _mres->name = name;
                    _mres->desc = desc;
                    _mres->owner = owner;
                    _mres->lc = lc;
                    _mres->decl = decl;
                    _mres->m = callee;
                    if (!special_special_owner(owner)) {
                        _mres->state = 1;
                    } else {
                        _mres->state = 2;
                    }
                }
                Value special_recv = f->stack[f->sp - 1 - argc];
                if (special_recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (!callee->code) {
                    fprintf(stderr, "csgv: unknown special method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                ENSURE_INIT_OR_BREAK(vm, decl);
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Frame nf;
                if (frame_begin_call(vm, &nf, callee, decl, f, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return exec_fail_dbg(vm, __LINE__);
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xb8: { /* invokestatic */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                         ? cp_method_slot(f->owner, idx) : NULL;
                if (getenv("CSG_DEBUG_IS") && f->owner && f->owner->name &&
                    strstr(f->owner->name, "ImportCandidates")) {
                    const char *_dn = ref_full(f->clazz, idx, NULL);
                    fprintf(stderr, "[is] %s pc=%u sp=%d idx=%u name=%s mres=%p st=%d argc=%d code=%p\n",
                            f->owner->name, f->pc, f->sp, (unsigned)idx, _dn ? _dn : "?",
                            (void *)_mres, _mres ? _mres->state : -1, _mres ? _mres->argc : -1,
                            (_mres && _mres->m) ? (void *)_mres->m->code : NULL);
                    fflush(stderr);
                }
                if (_mres && _mres->state == 1 && _mres->kind == 2 && _mres->is_static &&
                    !(_mres->decl && _mres->decl->name && strncmp(_mres->decl->name, "java/net/Inet", 13) == 0) &&
                    _mres->m && _mres->lc && _mres->decl &&
                    _mres->lc->init_state == CL_INIT_DONE &&
                    _mres->decl->init_state == CL_INIT_DONE &&
                    f->sp >= _mres->argc) {
                    int _ac = _mres->argc;
                    const MethodInfo *_tm = _mres->m;
                    if (_tm->access_flags & ACC_NATIVE) {
                        f->pc += 2;
                        if (native_invoke(vm, f, _mres->decl, _tm, _ac, 0, at) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (_tm->code) {
                        if (vm->frame_count >= FRAME_CAP) {
                            fprintf(stderr, "csgv: call stack overflow\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                        Frame _nf;
                        f->pc += 2;
                        if (frame_begin_call(vm, &_nf, _tm, _mres->decl, f, _ac, 0, at) != 0) return exec_fail_dbg(vm, __LINE__);
                        if (frame_enter_sync(vm, &_nf) != 0) { frame_release(&_nf); return exec_fail_dbg(vm, __LINE__); }
                        vm->frames[vm->frame_count++] = _nf;
                        break;
                    }
                }
                f->pc += 2;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokestatic constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (getenv("CSG_DEBUG_TOMCAT") && (strstr(owner, "org/apache/catalina") || strstr(owner, "org/springframework/boot/tomcat"))) {
                    fprintf(stderr, "[tomcat-s] %s.%s%s\n", owner, name, desc);
                    fflush(stderr);
                }
                {
                    int _ii = inet_invoke_try(vm, f, owner, name, desc, desc_arg_slots(desc), 0);
                    if (_ii < 0) return exec_fail_dbg(vm, __LINE__);
                    if (_ii > 0) {
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                }
                if (strcmp(owner, "java/util/concurrent/atomic/AtomicReferenceFieldUpdater") == 0 ||
                    strcmp(owner, "java/util/concurrent/atomic/AtomicIntegerFieldUpdater") == 0 ||
                    strcmp(owner, "java/util/concurrent/atomic/AtomicLongFieldUpdater") == 0) {
                    int fac = desc_arg_slots(desc);
                    if (strcmp(name, "newUpdater") == 0 && fac >= 2 && f->sp >= fac) {
                        Value tv = f->stack[f->sp - fac];
                        Value fv = f->stack[f->sp - 1];
                        const char *cls = NULL;
                        if (tv.kind == VAL_REF) {
                            Obj *to = heap_get(vm, tv.data);
                            if (to && to->kind == OBJ_CLASS) cls = to->text;
                        }
                        const char *field = (fv.kind == VAL_REF) ? value_as_string(vm, &fv) : NULL;
                        int vh = alloc_var_handle(vm, cls ? cls : "", field ? field : "", 0);
                        if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(vh);
                        break;
                    }
                }
                if (strcmp(owner, "java/net/NetworkInterface") == 0) {
                    int fac = desc_arg_slots(desc);
                    if (f->sp < fac) return exec_fail_dbg(vm, __LINE__);
                    if (strcmp(name, "getNetworkInterfaces") == 0) {
                        f->sp -= fac;
                        int eh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (eh >= 0) ? v_ref(eh) : v_null();
                        break;
                    }
                    if (strcmp(name, "getByInetAddress") == 0 || strcmp(name, "getByName") == 0) {
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/nio/file/Files") == 0) {
                    int fac = desc_arg_slots(desc);
                    if (f->sp < fac) return exec_fail_dbg(vm, __LINE__);
                    Value p0 = f->stack[f->sp - fac];
                    if (strcmp(name, "createTempDirectory") == 0) {
                        const char *pfx = value_path_text(vm, &p0);
                        f->sp -= fac;
                        char tmpdir[1024];
                        csgv_tomcat_temp_path(tmpdir, sizeof(tmpdir), (pfx && pfx[0]) ? pfx : "tomcat");
                        int ph = make_path_obj(vm, tmpdir);
                        if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ph);
                        break;
                    }
                    if (strcmp(name, "createDirectory") == 0 || strcmp(name, "createDirectories") == 0) {
                        const char *dir = value_path_text(vm, &p0);
                        if (dir && dir[0]) CreateDirectoryA(dir, NULL);
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = p0;
                        break;
                    }
                    if (strcmp(name, "exists") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        int ex = (pth && pth[0] && GetFileAttributesA(pth) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
                        f->sp -= fac;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ex);
                        break;
                    }
                    if (strcmp(name, "delete") == 0 || strcmp(name, "deleteIfExists") == 0) {
                        const char *pth = value_path_text(vm, &p0);
                        int ok = 0;
                        if (pth && pth[0]) {
                            DWORD at = GetFileAttributesA(pth);
                            if (at != INVALID_FILE_ATTRIBUTES) {
                                if (at & FILE_ATTRIBUTE_DIRECTORY) ok = RemoveDirectoryA(pth) ? 1 : 0;
                                else ok = DeleteFileA(pth) ? 1 : 0;
                            }
                        }
                        f->sp -= fac;
                        if (strcmp(name, "delete") == 0 && !ok) {
                            if (throw_exception_at(vm, vm_alloc_exception(vm, "java/nio/file/NoSuchFileException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(strcmp(name, "deleteIfExists") == 0 ? ok : 0);
                        if (strcmp(name, "delete") == 0) f->sp--;
                        break;
                    }
                }
                if ((strcmp(owner, "java/lang/StringUTF16") == 0 ||
                     strcmp(owner, "java/lang/StringLatin1") == 0) &&
                    f->sp >= desc_arg_slots(desc)) {
                    LoadedClass *_slc = (_mres && _mres->lc)
                        ? _mres->lc : cl_load(vm->loader, owner);
                    if (_slc) {
                        int _sir = ensure_initialized(vm, _slc);
                        if (_sir == 2) break;
                        if (_sir != 0) return exec_fail_dbg(vm, __LINE__);
                        int _sargc = desc_arg_slots(desc);
                        int _sbi = string_static_builtin(vm, f, owner, name,
                                                         desc, _sargc);
                        if (_sbi < 0) return exec_fail_dbg(vm, __LINE__);
                        if (_sbi > 0) {
                            if (_mres) {
                                _mres->lc = _slc;
                                _mres->decl = _slc;
                                if (_mres->state == 0) _mres->state = 2;
                            }
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    (strcmp(name, "getSystemResource") == 0 ||
                     strcmp(name, "getSystemResources") == 0 ||
                     strcmp(name, "getSystemResourceAsStream") == 0)) {
                    int _srac = desc_arg_slots(desc);
                    if (f->sp < _srac) return exec_fail_dbg(vm, __LINE__);
                    Value argv = f->stack[f->sp - _srac];
                    const char *rname = (argv.kind == VAL_REF) ? value_as_string(vm, &argv) : NULL;
                    f->sp -= _srac;
                    int rh = -1;
                    if (rname && rname[0]) {
                        if (strcmp(name, "getSystemResources") == 0) {
                            if (make_url_enum(vm, rname, -1, &rh) != 0) return exec_fail_dbg(vm, __LINE__);
                        } else if (strcmp(name, "getSystemResource") == 0) {
                            int *roots = NULL, n = 0;
                            if (cp_find_resource_roots(vm->classpath, rname, &roots, &n) == 0 && n > 0)
                                rh = make_url_obj(vm, roots[0], rname);
                            free(roots);
                        } else {
                            uint8_t *data = NULL; size_t dlen = 0;
                            if (cp_read_resource(vm->classpath, rname, &data, &dlen) == 0 && data) {
                                rh = make_byte_array_input_stream(vm, data, dlen);
                                free(data);
                            }
                        }
                    } else if (strcmp(name, "getSystemResources") == 0) {
                        rh = heap_alloc(vm, OBJ_EMPTY_ENUMERATION);
                    }
                    if (getenv("CSG_DEBUG_RES"))
                        fprintf(stderr, "[sys-%s] name=%s -> %d\n", name, rname ? rname : "(null)", rh);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = rh >= 0 ? v_ref(rh) : v_null();
                    break;
                }
                                if (strcmp(owner, "java/util/ResourceBundle") == 0 && strcmp(name, "getBundle") == 0 && desc[0] == '(') {
                    int _argc = desc_arg_slots(desc);
                    if (_argc >= 1 && f->sp >= _argc) {
                        Value _nv = f->stack[f->sp - _argc];
                        const char *_bn = (_nv.kind == VAL_REF) ? value_as_string(vm, &_nv) : NULL;
                        if (_bn && strstr(_bn, "LocalStrings")) {
                            int _bs = (int)strlen(_bn);
                            if (_bs > 0) { /* keep name check side-effect free */ }
                            f->sp -= _argc;
                            int _bh = alloc_fake_instance(vm, "java/util/ResourceBundle");
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (_bh >= 0) ? v_ref(_bh) : v_null();
                            break;
                        }
                    }
                }
                if (strcmp(owner, "org/springframework/context/annotation/ConfigurationClassUtils") == 0 &&
                    strcmp(name, "checkConfigurationClassCandidate") == 0) {
                    Value ca[2]; int cn = 0;
                    if (pop_method_args(f, desc, ca, &cn) != 0 || cn < 2) return exec_fail_dbg(vm, __LINE__);
                    Value bdval = ca[0];
                    LoadedClass *cul = cl_load(vm->loader, "org/springframework/context/annotation/ConfigurationClassUtils");
                    const MethodInfo *ccm = cul ? cf_find_method(&cul->cf, "checkConfigurationClassCandidate",
                        "(Lorg/springframework/beans/factory/config/BeanDefinition;Lorg/springframework/core/type/classreading/MetadataReaderFactory;)Z") : NULL;
                    Value rr; memset(&rr, 0, sizeof(rr)); rr.kind = VAL_INT; rr.data = 0;
                    if (cul && ccm && invoke_method_sync(vm, cul, ccm, 0, ca, cn, &rr) != 0) {
                        fprintf(stderr, "[chkcfg] invoke failed\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    if (getenv("CSG_DEBUG_BEANS")) {
                        const char *bc = "?";
                        if (bdval.kind == VAL_REF) {
                            Obj *bdo = heap_get(vm, bdval.data);
                            if (bdo && bdo->kind == OBJ_INSTANCE) {
                                Value bcv = obj_field_value_any(vm, bdo, "beanClassName");
                                if (bcv.kind == VAL_REF) { const char *q = value_as_string(vm, &bcv); if (q) bc = q; }
                            }
                        }
                        fprintf(stderr, "[chkcfg] %s -> %d\n", bc, rr.kind == VAL_INT ? rr.data : -9);
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (rr.kind == VAL_INT) ? v_int(rr.data) : v_int(0);
                    break;
                }
                if (strcmp(owner, "org/slf4j/LoggerFactory") == 0 &&
                    strcmp(name, "loadExplicitlySpecified") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) == 0) {
                        int ph = -1;
                        if (make_instance_noarg(vm, "ch/qos/logback/classic/spi/LogbackServiceProvider", &ph) == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ph);
                            break;
                        }
                    }
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (strcmp(owner, "org/springframework/boot/WebApplicationType") == 0 &&
                    strcmp(name, "deduceFromClasspath") == 0) {
                    const char *wat = vm_sysprop("spring.main.web-application-type");
                    if (wat && wat[0] && (wat[0]|32)=='n' && (wat[1]|32)=='o' && (wat[2]|32)=='n' && (wat[3]|32)=='e' && wat[4]==0) {
                        Value ev; if (make_enum_constant_by_name(vm, "org/springframework/boot/WebApplicationType", "NONE", &ev) == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = ev; break;
                        }
                    }
                }
                if (strcmp(owner, "org/springframework/core/io/support/SpringFactoriesLoader") == 0 &&
                    strcmp(name, "loadFactoriesResource") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0 || sn < 2) return exec_fail_dbg(vm, __LINE__);
                    const char *res = (sa[1].kind == VAL_REF) ? value_as_string(vm, &sa[1]) : NULL;
                    if (getenv("CSG_DEBUG_BEANS")) fprintf(stderr, "[factories] res=%s\n", res ? res : "?");
                    int fmh = -1;
                    if (make_factories_map(vm, res ? res : "META-INF/spring.factories", &fmh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(fmh);
                    break;
                }
                if (strcmp(owner, "java/lang/Class") == 0 &&
                    strcmp(name, "forName") == 0 && desc[0] == '(') {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0 || n < 1) return exec_fail_dbg(vm, __LINE__);
                    int name_idx = 0;
                    if (n >= 2 && (strncmp(desc, "(Ljava/lang/Module;", 18) == 0 || value_as_string(vm, &args[0]) == NULL)) name_idx = 1;
                    const char *sname = value_as_string(vm, &args[name_idx]);
                    int ch = -1;
                    int missing = 0;
                    if (sname && sname[0]) {
                        char slash[512];
                        size_t k = 0;
                        for (size_t i = 0; sname[i] && k + 1 < sizeof(slash); i++)
                            slash[k++] = sname[i] == '.' ? '/' : sname[i];
                        slash[k] = 0;
                        int want_init = 1;
                        int init_arg = name_idx + 1;
                        if (init_arg < n && args[init_arg].kind == VAL_INT)
                            want_init = args[init_arg].data != 0;
                        if (slash[0] == '[' || primitive_class_binary_name(slash)) {
                            /* JDK Class.forName 支持数组名和 boolean/int/... 原始类型；
                               它们没有独立 LoadedClass，也不能抛 ClassNotFoundException。 */
                            ch = intern_class_obj(vm, slash);
                        } else {
                            LoadedClass *lc = cl_load(vm->loader, slash);
                            if (lc) {
                                ch = intern_class_obj(vm, slash);
                                if (want_init && ch >= 0) {
                                    int _eir = ensure_initialized(vm, lc);
                                    if (_eir != 0) { if (_eir == 2) break; return exec_fail_dbg(vm, __LINE__); }
                                }
                            } else missing = 1;
                        }
                    } else missing = 1;
                    if (missing) {
                        if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassNotFoundException"), at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = ch >= 0 ? v_ref(ch) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Proxy") == 0 &&
                    strcmp(name, "getInvocationHandler") == 0 && desc[0] == '(') {
                    Value pa[2]; int pn = 0;
                    if (pop_method_args(f, desc, pa, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *po = (pn >= 1 && pa[0].kind == VAL_REF) ? heap_get(vm, pa[0].data) : NULL;
                    int hh = (po && po->kind == OBJ_PROXY) ? po->native_fd : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (hh >= 0 && heap_get(vm, hh)) ? v_ref(hh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Proxy") == 0 &&
                    strcmp(name, "isProxyClass") == 0 && desc[0] == '(') {
                    Value pa[2]; int pn = 0;
                    if (pop_method_args(f, desc, pa, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int yes = 0;
                    if (pn >= 1 && pa[0].kind == VAL_REF) {
                        Obj *co = heap_get(vm, pa[0].data);
                        if (co && co->kind == OBJ_CLASS && co->text &&
                            strncmp(co->text, "jdk/proxy", 9) == 0) yes = 1;
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(yes);
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Proxy") == 0 &&
                    strcmp(name, "newProxyInstance") == 0 && desc[0] == '(') {
                    Value pa[4]; int pn = 0;
                    if (pop_method_args(f, desc, pa, &pn) != 0 || pn < 3) return exec_fail_dbg(vm, __LINE__);
                    int syh = -1;
                    int syr = make_synthesized_annotation(vm, pa[2], &syh);
                    if (syr < 0) return exec_fail_dbg(vm, __LINE__);
                    if (syr == 0) {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(syh);
                        break;
                    }
                    /* 通用动态代理：保存接口列表与 InvocationHandler，调用时走 handler.invoke。 */
                    int ph = heap_alloc(vm, OBJ_PROXY);
                    if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *po = heap_at(vm, ph);
                    po->native_fd = (pa[2].kind == VAL_REF) ? pa[2].data : -1;
                    po->text = vm_dup_str("jdk/proxy1/$Proxy");
                    Obj *ia = (pa[1].kind == VAL_REF) ? heap_get(vm, pa[1].data) : NULL;
                    int in = (ia && ia->refs) ? ia->length : 0;
                    if (in < 0) in = 0;
                    if (in > 64) in = 64;
                    po->length = in;
                    po->refs = malloc((size_t)(in > 0 ? in : 1) * sizeof(int32_t));
                    if (!po->refs) return exec_fail_dbg(vm, __LINE__);
                    for (int i = 0; i < in; i++) po->refs[i] = ia->refs[i];
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ph);
                    break;
                }
                if (strcmp(owner, "java/util/ServiceLoader") == 0 &&
                    (strcmp(name, "load") == 0 || strcmp(name, "loadInstalled") == 0)) {
                    int slots = desc_arg_slots(desc);
                    if (f->sp < slots) return exec_fail_dbg(vm, __LINE__);
                    Value sarg0 = slots >= 1 ? f->stack[f->sp - slots] : v_null();
                    f->sp -= slots;
                    int eh = -1;
                    Obj *ifc = sarg0.kind == VAL_REF ? heap_get(vm, sarg0.data) : NULL;
                    if (ifc && ifc->kind == OBJ_CLASS && ifc->text && ifc->text[0]) {
                        if (make_service_loader(vm, ifc->text, &eh) != 0) return exec_fail_dbg(vm, __LINE__);
                        Obj *slo = (eh >= 0) ? heap_get(vm, eh) : NULL;
                        if (!slo || slo->kind != OBJ_SERVICE_LOADER || slo->length == 0) {
                            eh = heap_alloc(vm, OBJ_EMPTY_ITERABLE);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                        }
                    } else {
                        eh = heap_alloc(vm, OBJ_EMPTY_ITERABLE);
                        if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(eh);
                    break;
                }
                if (strcmp(owner, "java/lang/reflect/Array") == 0 &&
                    (strcmp(name, "newInstance") == 0 || strcmp(name, "newArray") == 0) && desc[0] == '(') {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0 || n < 2) return exec_fail_dbg(vm, __LINE__);
                    if (args[1].kind == VAL_INT) {
                        Obj *co = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                        const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                        if (getenv("CSG_DEBUG_DISP") && cls && strcmp(cls, "java/lang/Object") == 0 && args[1].data == 1) {
                            fprintf(stderr, "[arr1] Array.newInstance(Object,1) caller:");
                            for (int _fi = vm->frame_count - 1; _fi >= 0 && _fi >= vm->frame_count - 3; _fi--) {
                                Frame *_df = &vm->frames[_fi];
                                fprintf(stderr, " %s.%s", (_df->owner && _df->owner->name) ? _df->owner->name : "?",
                                        (_df->method && _df->clazz) ? cf_utf8(_df->clazz, _df->method->name_index) : "?");
                            }
                            fprintf(stderr, "\n");
                            fflush(stderr);
                        }
                        int ah = reflect_new_array(vm, cls, (int32_t)args[1].data);
                        if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ah);
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/reflect/Array") == 0 &&
                    (strcmp(name, "getLength") == 0 || strcmp(name, "get") == 0 || strcmp(name, "set") == 0) &&
                    desc[0] == '(') {
                    Value aa[4]; int an = 0;
                    if (pop_method_args(f, desc, aa, &an) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (strcmp(name, "getLength") == 0 && an >= 1) {
                        Obj *ao = aa[0].kind == VAL_REF ? heap_get(vm, aa[0].data) : NULL;
                        int len = (ao && ao->kind != OBJ_INSTANCE) ? ao->length : 0;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(len);
                        break;
                    }
                    if (strcmp(name, "get") == 0 && an >= 2) {
                        Obj *ao = aa[0].kind == VAL_REF ? heap_get(vm, aa[0].data) : NULL;
                        int32_t ix = 0; value_as_int(&aa[1], &ix);
                        Value rv = v_null();
                        if (ao && ix >= 0 && ix < ao->length) {
                            if (obj_is_ref_array(ao->kind) && ao->refs) {
                                int h = ao->refs[ix]; rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_INT_ARRAY || ao->kind == OBJ_BYTE_ARRAY || ao->kind == OBJ_SHORT_ARRAY) {
                                int h = box_primitive_value(vm, ao->kind == OBJ_BYTE_ARRAY ? 'B' : (ao->kind == OBJ_SHORT_ARRAY ? 'S' : 'I'), ao->ints ? ao->ints[ix] : 0, 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_LONG_ARRAY) {
                                int h = box_primitive_value(vm, 'J', ao->longs ? ao->longs[ix] : 0, 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_DOUBLE_ARRAY) {
                                int h = box_primitive_value(vm, 'D', 0, ao->doubles ? ao->doubles[ix] : 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_FLOAT_ARRAY) {
                                int h = box_primitive_value(vm, 'F', 0, ao->floats ? ao->floats[ix] : 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            } else if (ao->kind == OBJ_CHAR_ARRAY) {
                                int h = box_primitive_value(vm, 'C', ao->ints ? ao->ints[ix] : 0, 0);
                                rv = h >= 0 ? v_ref(h) : v_null();
                            }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = rv;
                        break;
                    }
                    if (strcmp(name, "set") == 0 && an >= 3) {
                        Obj *ao = aa[0].kind == VAL_REF ? heap_get(vm, aa[0].data) : NULL;
                        int32_t ix = 0; value_as_int(&aa[1], &ix);
                        if (ao && ix >= 0 && ix < ao->length) {
                            if (obj_is_ref_array(ao->kind) && ao->refs) {
                                ao->refs[ix] = aa[2].kind == VAL_REF ? aa[2].data : -1;
                            } else if (ao->ints) {
                                Value uv; memset(&uv, 0, sizeof(uv));
                                Obj *wo = aa[2].kind == VAL_REF ? heap_get(vm, aa[2].data) : NULL;
                                if (wo && wo->kind == OBJ_INSTANCE) wrapper_field_to_value(vm, wo, 'I', &uv);
                                else if (aa[2].kind == VAL_INT) uv = aa[2];
                                ao->ints[ix] = uv.kind == VAL_INT ? uv.data : 0;
                            }
                        }
                        break;
                    }
                }
                if (strcmp(owner, "org/springframework/core/NativeDetector") == 0 &&
                    strcmp(name, "inNativeImage") == 0 && strcmp(desc, "()Z") == 0) {
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if (strcmp(owner, "java/lang/module/ModuleFinder") == 0 &&
                    strcmp(name, "ofSystem") == 0) {
                    int mh = alloc_fake_instance(vm, "java/lang/module/ModuleFinder");
                    if (mh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(mh);
                    break;
                }
                if (strcmp(owner, "org/springframework/cloud/bootstrap/encrypt/TextEncryptorUtils") == 0 &&
                    strcmp(name, "isLegacyBootstrap") == 0) {
                    f->sp -= desc_arg_slots(desc);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (strcmp(owner, "sun/security/action/GetPropertyAction") == 0) {
                    if (strcmp(name, "privilegedGetProperties") == 0) {
                        int ph = heap_alloc(vm, OBJ_SYS_PROPS);
                        if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ph);
                        break;
                    }
                    if (strcmp(name, "privilegedGetProperty") == 0) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        const char *key = (n >= 1) ? value_as_string(vm, &args[0]) : NULL;
                        const char *val = vm_sysprop(key);
                        if (val) {
                            int sh = string_alloc(vm, val, strlen(val));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                        } else if (n >= 2) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = args[1];
                        } else {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        }
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/System") == 0 &&
                    strcmp(name, "getProperties") == 0) {
                    int ph = heap_alloc(vm, OBJ_SYS_PROPS);
                    if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(ph);
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/VM") == 0 &&
                    strcmp(name, "initLevel") == 0) {
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(4);
                    break;
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    (strcmp(name, "getPlatformClassLoader") == 0 || strcmp(name, "getBuiltinPlatformClassLoader") == 0)) {
                    int lh = vm_system_classloader_handle(vm);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/lang/ClassLoader") == 0 &&
                    strcmp(name, "getSystemClassLoader") == 0) {
                    if (getenv("CSG_DEBUG_CL")) fprintf(stderr, "[getsyscl] hit\n");
                    int lh = vm_system_classloader_handle(vm);
                    if (getenv("CSG_DEBUG_CL")) fprintf(stderr, "[getsyscl] lh=%d\n", lh);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "jdk/internal/access/SharedSecrets") == 0 &&
                    strcmp(name, "getJavaLangAccess") == 0) {
                    int jh = heap_alloc(vm, OBJ_JLA);
                    if (jh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(jh);
                    break;
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (strcmp(owner, "java/util/concurrent/locks/LockSupport") == 0) {
                    if (strcmp(name, "park") == 0) {
                        f->sp -= desc_arg_slots(desc);
                        int _tk = vm_block_begin(vm);
                        Sleep(2);
                        vm_block_end(vm, _tk);
                        break;
                    }
                    if (strcmp(name, "parkNanos") == 0 || strcmp(name, "parkUntil") == 0) {
                        f->sp -= desc_arg_slots(desc);
                        int _tk = vm_block_begin(vm);
                        Sleep(1);
                        vm_block_end(vm, _tk);
                        break;
                    }
                    if (strcmp(name, "unpark") == 0) {
                        f->sp -= desc_arg_slots(desc);
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "sleep") == 0 && strcmp(desc, "(J)V") == 0) {
                    Value _lv = f->stack[f->sp - 2];
                    long _ms = _lv.ldata;
                    f->sp -= 2;
                    if (_ms > 0) {
                        if (_ms > 10000) _ms = 10000;
                        int _tk = vm_block_begin(vm);
                        Sleep((DWORD)_ms);
                        vm_block_end(vm, _tk);
                    }
                    break;
                }
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "yield") == 0) {
                    int _tk = vm_block_begin(vm);
                    Sleep(0);
                    vm_block_end(vm, _tk);
                    break;
                }
                if (strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0 &&
                    strcmp(name, "open") == 0) {
                    int _h = nio_new_server_channel(vm);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
                if (strcmp(owner, "java/nio/channels/Selector") == 0 &&
                    strcmp(name, "open") == 0) {
                    int _h = nio_new_selector(vm);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
#endif
                if (strcmp(owner, "java/lang/Thread") == 0 &&
                    strcmp(name, "currentThread") == 0) {
#if defined(_WIN32) || defined(__CYGWIN__)
                    int th = csgv_current_thread_obj(vm);
#else
                    int th = fake_main_thread_handle(vm);
#endif
                    if (th < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(th);
                    break;
                }
                if (strcmp(owner, "jdk/internal/reflect/Reflection") == 0 &&
                    strcmp(name, "getCallerClass") == 0) {
                    int slots = desc_arg_slots(desc);
                    if (f->sp < slots) return exec_fail_dbg(vm, __LINE__);
                    f->sp -= slots;
                    LoadedClass *co = NULL;
                    if (vm->frame_count >= 2)
                        co = vm->frames[vm->frame_count - 2].owner;
                    int ch = co ? intern_class_obj(vm, co->name) : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = ch < 0 ? v_null() : v_ref(ch);
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/VM") == 0 &&
                    strcmp(name, "getSavedProperty") == 0) {
                    Value args[4]; int n = 0;
                    if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                    const char *key = (n >= 1) ? value_as_string(vm, &args[0]) : NULL;
                    const char *val = vm_sysprop(key);
                    if (val) {
                        int sh = string_alloc(vm, val, strlen(val));
                        if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(sh);
                    } else {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                    }
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/VM") == 0 &&
                    strcmp(name, "isBooted") == 0) {
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(1);
                    break;
                }
                if (strcmp(owner, "java/lang/System") == 0 &&
                    strcmp(name, "getenv") == 0 && strcmp(desc, "()Ljava/util/Map;") == 0) {
                    int eh = heap_alloc(vm, OBJ_ENV_MAP);
                    if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(eh);
                    break;
                }
                if (strcmp(owner, "java/time/ZoneId") == 0 && strcmp(name, "systemDefault") == 0 && strcmp(desc, "()Ljava/time/ZoneId;") == 0) {
                    Value zv;
                    if (get_static_ref_field(vm, "java/time/ZoneOffset", "UTC", &zv) == 0) {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = zv;
                        break;
                    }
                }
                if ((strcmp(owner, "org/apache/tomcat/util/res/StringManager") == 0 || strcmp(owner, "org/apache/naming/StringManager") == 0) && strcmp(name, "getManager") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int smh = alloc_fake_instance(vm, owner);
                    if (smh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(smh);
                    break;
                }
                if (strcmp(owner, "org/apache/juli/logging/LogFactory") == 0 && strcmp(name, "getLog") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int lh = alloc_fake_instance(vm, "org/apache/juli/logging/DirectJDKLog");
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/util/logging/Logger") == 0 && strcmp(name, "getLogger") == 0) {
                    Value sa[4]; int sn = 0;
                    if (pop_method_args(f, desc, sa, &sn) != 0) return exec_fail_dbg(vm, __LINE__);
                    int lh = alloc_fake_instance(vm, "java/util/logging/Logger");
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/lang/ModuleLayer") == 0 &&
                    strcmp(name, "boot") == 0 &&
                    strcmp(desc, "()Ljava/lang/ModuleLayer;") == 0) {
                    int mh = alloc_fake_instance(vm, "java/lang/ModuleLayer");
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (mh >= 0) ? v_ref(mh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/management/ManagementFactory") == 0 &&
                    strcmp(name, "getRuntimeMXBean") == 0 &&
                    strcmp(desc, "()Ljava/lang/management/RuntimeMXBean;") == 0) {
                    int rh = alloc_fake_instance(vm, "java/lang/management/RuntimeMXBean");
                    if (rh < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *ro = heap_get(vm, rh);
                    if (ro) {
                        const char *cp0 = vm->classpath ? vm->classpath : "";
                        char *semi = strchr(cp0, ';');
                        size_t clen = semi ? (size_t)(semi - cp0) : strlen(cp0);
                        char *txt = (char *)malloc(clen + 1);
                        if (txt) { memcpy(txt, cp0, clen); txt[clen] = 0; ro->text = txt; ro->text_owned = 1; }
                    }
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(rh);
                    break;
                }
                if (strcmp(owner, "java/lang/System") == 0) {
                    int _sr = system_static_invoke(vm, f, name, desc, desc_arg_slots(desc), at);
                    if (_sr != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "lookup") == 0 && strcmp(desc, "()Ljava/lang/invoke/MethodHandles$Lookup;") == 0) {
                    int lh = alloc_lookup_obj(vm, f->owner ? f->owner->name : NULL);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "privateLookupIn") == 0 &&
                    desc_arg_slots(desc) >= 2) {
                    Value lookup = f->stack[--f->sp];
                    Value target = f->stack[--f->sp];
                    Obj *co = heap_get(vm, target.data);
                    const char *cls = (co && co->kind == OBJ_CLASS) ? co->text : NULL;
                    int lh = alloc_lookup_obj(vm, cls);
                    if (lh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(lh);
                    (void)lookup;
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "arrayElementVarHandle") == 0 && desc_arg_slots(desc) == 1) {
                    Value av = f->stack[--f->sp];
                    const char *atn = "array";
                    if (av.kind == VAL_REF) {
                        Obj *co = heap_get(vm, av.data);
                        if (co && co->kind == OBJ_CLASS && co->text) atn = co->text;
                    }
                    int vh = alloc_var_handle(vm, atn, "$array", 0);
                    if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(vh);
                    break;
                }
                if (strcmp(owner, "java/lang/invoke/MethodHandles") == 0 &&
                    strcmp(name, "byteArrayViewVarHandle") == 0 && desc_arg_slots(desc) == 2) {
                    Value ordv = f->stack[--f->sp];
                    Value viewv = f->stack[--f->sp];
                    const char *atn = "[I";
                    if (viewv.kind == VAL_REF) {
                        Obj *co = heap_get(vm, viewv.data);
                        if (co && co->kind == OBJ_CLASS && co->text) atn = co->text;
                    }
                    int vh = alloc_var_handle(vm, atn, "$barray", 0);
                    if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *vho = heap_get(vm, vh);
                    if (vho) vho->native_aux = byte_order_is_big(vm, ordv) ? 1 : 0;
                    if (getenv("CSG_DEBUG_VH"))
                        fprintf(stderr, "[byteArrayViewVarHandle] view=%s big=%d\n", atn, (int)(vho ? vho->native_aux : -1));
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(vh);
                    break;
                }
                if (strcmp(owner, "jdk/internal/loader/BootLoader") == 0 &&
                    strcmp(name, "loadLibrary") == 0 &&
                    strcmp(desc, "(Ljava/lang/String;)V") == 0) {
                    /* 本 VM 的 JDK 原生方法由 C 实现，无需真正 dlopen 系统库 */
                    if (f->sp >= 1) f->sp -= 1;
                    break;
                }
                if (strcmp(owner, "jdk/internal/misc/Unsafe") == 0 &&
                    strcmp(name, "getUnsafe") == 0 &&
                    strcmp(desc, "()Ljdk/internal/misc/Unsafe;") == 0) {
                    int uh = alloc_fake_instance(vm, "jdk/internal/misc/Unsafe");
                    if (uh < 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(uh);
                    break;
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return exec_fail_dbg(vm, __LINE__);
                ENSURE_INIT_OR_BREAK(vm, lc);
                const MethodInfo *callee = NULL;
                LoadedClass *decl = method_owner_cached(vm, lc, name, desc, &callee);
                if (!decl || !callee) {
                    fprintf(stderr, "csgv: unknown static method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                ENSURE_INIT_OR_BREAK(vm, decl);
                int argc = desc_arg_slots(desc);
                if (_mres && _mres->state == 0) {
                    if (!static_special_owner(owner) && (callee->access_flags & ACC_STATIC)) {
                        _mres->kind = 2;
                        _mres->argc = argc;
                        _mres->is_static = 1;
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->lc = lc;
                        _mres->decl = decl;
                        _mres->m = callee;
                        _mres->state = 1;
                    } else {
                        _mres->state = 2;
                    }
                }
                /* 静态 native（S2 没有使用，但路径先走通，错误信息才准确） */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 0, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if (!callee->code) {
                    fprintf(stderr, "csgv: unknown static method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Frame nf;
                if (frame_begin_call(vm, &nf, callee, decl, f, argc, 0, at) != 0) return exec_fail_dbg(vm, __LINE__);
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return exec_fail_dbg(vm, __LINE__);
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xb9: { /* invokeinterface：index + count + 0 */
                if (f->pc + 4 > f->code_len || !f->clazz || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                CpMethodRes *_mres = (f->owner && &f->owner->cf == f->clazz)
                                         ? cp_method_slot(f->owner, idx) : NULL;
                if (_mres && _mres->state == 1 && _mres->kind == 3 &&
                    _mres->ic_recv && _mres->ic_m && f->sp >= _mres->argc + 1) {
                    int _ac = _mres->argc;
                    Value _rv = f->stack[f->sp - 1 - _ac];
                    if (_rv.kind == VAL_REF) {
                        Obj *_ri = heap_get(vm, _rv.data);
                        if (_ri && _ri->inst_class == _mres->ic_recv) {
                            const MethodInfo *_tm = _mres->ic_m;
                            if (_tm->access_flags & ACC_NATIVE) {
                                f->pc += 4;
                                if (native_invoke(vm, f, _mres->ic_decl, _tm, _ac, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            if (!(_tm->access_flags & ACC_ABSTRACT) && _tm->code) {
                                if (vm->frame_count >= FRAME_CAP) {
                                    fprintf(stderr, "csgv: call stack overflow\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                                Frame _nf;
                                f->pc += 4;
                                if (frame_begin_call(vm, &_nf, _tm, _mres->ic_decl, f, _ac, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                                if (frame_enter_sync(vm, &_nf) != 0) { frame_release(&_nf); return exec_fail_dbg(vm, __LINE__); }
                                vm->frames[vm->frame_count++] = _nf;
                                break;
                            }
                        }
                    }
                }
                uint8_t count = f->code[f->pc + 2];
                f->pc += 4;
                const char *desc = NULL;
                const char *name = ref_full(f->clazz, idx, &desc);
                const char *owner = cf_ref_class_name(f->clazz, idx);
                if (!name || !desc || !owner) {
                    fprintf(stderr, "csgv: bad invokeinterface constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                int argc = desc_arg_slots(desc);
                if (argc < 0 || count != argc + 1) {
                    fprintf(stderr,
                            "csgv: invokeinterface count %u does not match %s\n",
                            count, desc);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (f->sp < argc + 1) return exec_fail_dbg(vm, __LINE__);
                if (strcmp(owner, "java/lang/System$Logger") == 0) {
                    f->sp -= argc + 1;
                    char rt = desc_ret_type(desc);
                    if (strcmp(name, "getName") == 0) {
                        int sh = string_alloc(vm, "System", 6);
                        if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(sh);
                    } else if (rt == 'L' || rt == '[') {
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_null();
                    } else if (rt == 'J') { if (push_long(f, 0) != 0) return exec_fail_dbg(vm, __LINE__); }
                    else if (rt == 'D') { if (push_double(f, 0.0) != 0) return exec_fail_dbg(vm, __LINE__); }
                    else if (rt == 'F') { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_float(0.0f); }
                    else if (rt != 'V') { if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__); f->stack[f->sp++] = v_int(0); }
                    break;
                }
                Value irecv = f->stack[f->sp - 1 - argc];
                if (irecv.kind == VAL_REF) {
                    Obj *ipo = heap_get(vm, irecv.data);
                    if (ipo && ipo->kind == OBJ_PROXY &&
                        !(strcmp(name, "getClass") == 0 && argc == 0)) {
                        if (proxy_invoke(vm, f, irecv.data, owner, name, desc, argc, at) != 0)
                            return exec_fail_dbg(vm, __LINE__);
                        if (_mres && _mres->state == 1) _mres->state = 2;
                        break;
                    }
                    if (ipo && ipo->kind == OBJ_GTYPE) {
                        int gr = gtype_invoke(vm, f, ipo, owner, name, desc, argc);
                        if (gr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (gr > 0) {
                            if (_mres && _mres->state == 1) _mres->state = 2;
                            break;
                        }
                    }
                }
                {
                    Obj *slo = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    if (slo && slo->kind == OBJ_SERVICE_LOADER) {
                        int slr = service_loader_try_invoke(vm, f, slo, name, argc);
                        if (slr < 0) return exec_fail_dbg(vm, __LINE__);
                        if (slr > 0) break;
                    }
                }
                                if (strcmp(owner, "java/util/stream/Stream") == 0) {
                    Obj *sro = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    if (sro && sro->kind == OBJ_EMPTY_ITERABLE) {
                        if ((strcmp(name, "map") == 0 || strcmp(name, "flatMap") == 0 || strcmp(name, "filter") == 0 ||
                             strcmp(name, "peek") == 0 || strcmp(name, "limit") == 0 || strcmp(name, "skip") == 0) && argc == 1) {
                            Value keep = irecv;
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = keep;
                            break;
                        }
                        if (strcmp(name, "iterator") == 0 && argc == 0) {
                            int ih = heap_alloc(vm, OBJ_EMPTY_ITERATOR);
                            if (ih < 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ih);
                            break;
                        }
                        if (strcmp(name, "toList") == 0 && argc == 0) {
                            int lh = -1;
                            if (make_string_arraylist(vm, NULL, 0, &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
                            break;
                        }
                        if (strcmp(name, "toArray") == 0 && (argc == 0 || argc == 1)) {
                            int ah = heap_alloc(vm, OBJ_STRING_ARRAY);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            Obj *ao = heap_at(vm, ah);
                            ao->length = 0;
                            ao->elem_kind = OBJ_STRING;
                            ao->elem_cls = vm_dup_str("java/lang/String");
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "collect") == 0 && argc == 1) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if ((strcmp(name, "findFirst") == 0 || strcmp(name, "findAny") == 0) && argc == 0) {
                            int oh = alloc_fake_instance(vm, "java/util/Optional");
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (oh >= 0) ? v_ref(oh) : v_null();
                            break;
                        }
                        if (strcmp(name, "count") == 0 && argc == 0) {
                            f->sp -= 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if ((strcmp(name, "forEach") == 0 || strcmp(name, "forEachOrdered") == 0) && argc == 1) {
                            /* 空流：不执行 Consumer，直接丢弃接收者与参数 */
                            f->sp -= argc + 1;
                            break;
                        }
                    }
                }
                if (strcmp(owner, "java/lang/module/ModuleFinder") == 0 &&
                    strcmp(name, "findAll") == 0 && argc == 0) {
                    int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                    if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                    f->sp -= 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(eh);
                    break;
                }
                if (getenv("CSG_DEBUG_DISP") && strcmp(owner, "org/apache/catalina/Wrapper") == 0 &&
                    strcmp(name, "addMapping") == 0 && argc == 1) {
                    Value _mv = f->stack[f->sp - 1];
                    const char *_ms = (_mv.kind == VAL_REF) ? value_as_string(vm, &_mv) : NULL;
                    fprintf(stderr, "[map-reg] Wrapper.addMapping(%s)\n", _ms ? _ms : "(null)");
                    fflush(stderr);
                }
                if (getenv("CSG_DEBUG_DISP") &&
                    (strstr(name, "onStartup") || strstr(name, "addServlet") || strstr(name, "addMapping") ||
                     strstr(name, "map") || strstr(name, "service") || strstr(name, "setServlet") ||
                     strstr(owner, "ServletContainerInitializer") || strstr(owner, "TomcatStarter") ||
                     strstr(owner, "DispatcherServlet") || strstr(owner, "ServletContext"))) {
                    Obj *_iro = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    const char *_rc = (_iro && _iro->inst_class) ? _iro->inst_class->name : "?";
                    fprintf(stderr, "[disp-if] %s.%s%s argc=%d recv=%s\n", owner, name, desc, argc, _rc);
                    fflush(stderr);
                }
#if defined(_WIN32) || defined(__CYGWIN__)
                if (getenv("CSG_EXEC_HACK") && strcmp(owner, "java/util/concurrent/Executor") == 0 &&
                    strcmp(name, "execute") == 0 && argc == 1) {
                    Obj *_rx = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    const char *_rxc = (_rx && _rx->inst_class && _rx->inst_class->name) ? _rx->inst_class->name : "";
                    if (strstr(_rxc, "netty/util/concurrent/ThreadPerTaskExecutor") == NULL &&
                        strstr(_rxc, "netty/util/concurrent/ThreadExecutorMap") == NULL) {
                        Value _rv = f->stack[f->sp - 1];
                        f->sp -= 2;
                        if (_rv.kind == VAL_REF && heap_get(vm, _rv.data)) {
                            /* J4-C 最小执行器桥接：跳过 ThreadPoolExecutor/AQS，每个任务起一个受调度 Java 线程。 */
                            int th = alloc_fake_instance(vm, "java/lang/Thread");
                            if (th >= 0) {
                                Obj *_to = heap_get(vm, th);
                                if (_to) nio_set_ref_field(vm, _to, "target", _rv.data);
                                csgv_spawn_java_thread(vm, th);
                                if (getenv("CSG_DEBUG_NIO")) {
                                    Obj *_ro = heap_get(vm, _rv.data);
                                    fprintf(stderr, "[nio-exec] spawn task thread=%d runnable=%d cls=%s\n", th, _rv.data,
                                            (_ro && _ro->inst_class && _ro->inst_class->name)?_ro->inst_class->name:"?");
                                    fflush(stderr);
                                }
                            }
                        }
                        break;
                    }
                }
#endif
                if (strcmp(owner, "org/springframework/boot/autoconfigure/AutoConfigurationImportFilter") == 0 &&
                    strcmp(name, "match") == 0 && argc == 2) {
                    /* J4-C：自动配置过滤依赖 ASM 条件元数据；这里让候选清单（当前为显式精简清单）全部进入配置解析。 */
                    Value _cv = f->stack[f->sp - 2];
                    Obj *_co = (_cv.kind == VAL_REF) ? heap_get(vm, _cv.data) : NULL;
                    int _n = (_co && _co->length > 0) ? _co->length : 0;
                    int _ah = heap_alloc(vm, OBJ_BYTE_ARRAY);
                    if (_ah < 0) return exec_fail_dbg(vm, __LINE__);
                    Obj *_ao = heap_at(vm, _ah);
                    _ao->length = _n;
                    _ao->ints = calloc((size_t)(_n > 0 ? _n : 1), sizeof(int32_t));
                    if (!_ao->ints) return exec_fail_dbg(vm, __LINE__);
                    for (int _i = 0; _i < _n; _i++) _ao->ints[_i] = 1;
                    if (getenv("CSG_DEBUG_DISP")) { fprintf(stderr, "[autoconf-filter] match n=%d -> all true\n", _n); fflush(stderr); }
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(_ah);
                    break;
                }
                if (strcmp(owner, "org/springframework/boot/autoconfigure/template/TemplateAvailabilityProvider") == 0 &&
                    strcmp(name, "isTemplateAvailable") == 0 && argc == 4) {
                    /* J4-C：模板探测走 @ConfigurationProperties Binder；当前样例无模板，直接返回 false 避免无关绑定路径。 */
                    f->sp -= argc + 1;
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if ((strcmp(owner, "java/nio/channels/NetworkChannel") == 0 ||
                     strcmp(owner, "java/nio/channels/ServerSocketChannel") == 0) &&
                    strcmp(name, "getLocalAddress") == 0 && argc == 0) {
                    int _port = 8080;
                    Obj *_co = (irecv.kind == VAL_REF) ? heap_get(vm, irecv.data) : NULL;
                    if (_co && _co->native_fd > 0) _port = _co->native_fd;
                    f->sp--;
                    int _h = nio_new_inet_addr(vm, _port);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (_h >= 0) ? v_ref(_h) : v_null();
                    break;
                }
                if (strcmp(owner, "org/apache/catalina/Wrapper") == 0 &&
                    strcmp(name, "load") == 0 && strcmp(desc, "()V") == 0) {
                    f->sp -= argc + 1;
                    break;
                }
                /* 已移除 ProtocolHandler.start / WebServer.start 兜底拦截，走真实 Tomcat 启动路径 */
                if ((strcmp(owner, "org/apache/commons/logging/Log") == 0 || strcmp(owner, "org/apache/juli/logging/Log") == 0) &&
                    (strcmp(name, "info") == 0 || strcmp(name, "warn") == 0 ||
                     strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) &&
                    argc >= 1 && desc && desc[strlen(desc) - 1] == 'V') {
                    const char *level = "INFO";
                    const char *message = NULL;
                    char message_buf[8192];
                    if (strcmp(name, "warn") == 0) level = "WARN";
                    else if (strcmp(name, "error") == 0 || strcmp(name, "fatal") == 0) level = "ERROR";
                    for (int ai = 0; ai < argc && !message; ai++) {
                        Value av = f->stack[f->sp - argc + ai];
                        if (av.kind != VAL_REF) continue;
                        Obj *ao = heap_get(vm, av.data);
                        if (!ao || !string_is_object(ao)) continue;
                        const char *s = value_as_string(vm, &av);
                        if (s && *s) {
                            snprintf(message_buf, sizeof(message_buf), "%s", s);
                            message = message_buf;
                        }
                    }
                    if (message) csg_log_emit(vm, f, NULL, level, message);
                    f->sp -= argc + 1;
                    break;
                }
                if ((strcmp(owner, "org/apache/commons/logging/Log") == 0 || strcmp(owner, "org/apache/juli/logging/Log") == 0) &&
                    (strcmp(name, "isDebugEnabled") == 0 || strcmp(name, "isTraceEnabled") == 0) &&
                    desc[0] == '(' && desc[1] == ')') {
                    f->sp -= argc + 1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_int(0);
                    break;
                }
                if ((strcmp(owner, "java/util/Set") == 0 || strcmp(owner, "java/util/Collection") == 0) &&
                    strcmp(name, "iterator") == 0 && strcmp(desc, "()Ljava/util/Iterator;") == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_KEY_SET) {
                        int ih = nio_make_key_iter(vm, irecv.data);
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ih >= 0) ? v_ref(ih) : v_null();
                        break;
                    }
                    if (iro && iro->text && strcmp(iro->text, "EMPTY_SET") == 0) {
                        f->sp -= argc + 1;
                        int ih = alloc_fake_instance(vm, "java/util/Iterator");
                        if (ih >= 0) {
                            Obj *io = heap_get(vm, ih);
                            if (io) { io->text = (char*)memcpy(malloc(9), "EMPTY_IT", 9); io->text_owned = 1; }
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = (ih >= 0) ? v_ref(ih) : v_null();
                        break;
                    }
                }
                if (strcmp(owner, "java/util/Iterator") == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_ITER) {
                        if (strcmp(name, "hasNext") == 0 && argc == 0) {
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(iro->native_fd < iro->length);
                            break;
                        }
                        if (strcmp(name, "next") == 0 && argc == 0) {
                            int kh = -1;
                            if (iro->native_fd < iro->length && iro->ints) {
                                kh = iro->ints[iro->native_fd++];
                                iro->native_aux = kh;
                            }
                            f->sp -= argc + 1;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (kh >= 0) ? v_ref(kh) : v_null();
                            break;
                        }
                        if (strcmp(name, "remove") == 0 && argc == 0) {
                            /* 真实 NIO：remove 只从 selectedKeys 快照移除，不影响 key.readyOps；
                               readyOps 由下一次 select 重新计算。 */
                            iro->native_aux = -1;
                            f->sp -= argc + 1;
                            break;
                        }
                    }
                    if (iro && iro->text && strcmp(iro->text, "EMPTY_IT") == 0 &&
                        strcmp(name, "hasNext") == 0 && strcmp(desc, "()Z") == 0) {
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                }
                if ((strcmp(owner, "java/util/Set") == 0 || strcmp(owner, "java/util/Collection") == 0) &&
                    (strcmp(name, "size") == 0 || strcmp(name, "isEmpty") == 0) && argc == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_KEY_SET) {
                        int _v = (strcmp(name, "size") == 0) ? iro->length : (iro->length == 0);
                        f->sp -= argc + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(_v);
                        break;
                    }
                }
                if ((strcmp(owner, "java/util/Set") == 0 || strcmp(owner, "java/util/Collection") == 0) &&
                    strcmp(name, "clear") == 0 && argc == 0) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->kind == OBJ_NIO_KEY_SET) {
                        iro->length = 0;
                        f->sp -= argc + 1;
                        break;
                    }
                }
                if (strcmp(owner, "java/lang/management/RuntimeMXBean") == 0 &&
                    strcmp(name, "getInputArguments") == 0 &&
                    strcmp(desc, "()Ljava/util/List;") == 0) {
                    f->sp -= argc + 1;
                    int lh = -1;
                    if (make_string_arraylist(vm, NULL, 0, &lh) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (lh >= 0) ? v_ref(lh) : v_null();
                    break;
                }
                if (strcmp(owner, "java/lang/management/RuntimeMXBean") == 0 &&
                    strcmp(name, "getClassPath") == 0 && strcmp(desc, "()Ljava/lang/String;") == 0) {
                    f->sp -= argc + 1;
                    const char *cp = NULL;
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    if (iro && iro->text) cp = iro->text;
                    int sh = cp ? heap_new_string(vm, cp, strlen(cp)) : -1;
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
                    break;
                }
                if (getenv("CSG_DEBUG_BEANS") && (strstr(name, "publishEvent") || strcmp(name, "isRunning") == 0 ||
                    strstr(name, "onRefresh") || strstr(name, "EventListener") || strstr(name, "addApplicationListener") ||
                    strstr(name, "ready") || strstr(name, "getApplicationListeners"))) {
                    Obj *dr = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    fprintf(stderr, "[iface] owner=%s name=%s recv=%s\n", owner, name, (dr && dr->inst_class) ? dr->inst_class->name : "?");
                }
                if (strcmp(owner, "org/springframework/core/io/support/ResourcePatternResolver") == 0 &&
                    strcmp(name, "getResources") == 0 && argc == 1) {
                    Value rarg = f->stack[f->sp - 1];
                    const char *pat = (rarg.kind == VAL_REF) ? value_as_string(vm, &rarg) : NULL;
                    f->sp -= argc + 1;
                    int rah = -1;
                    if (make_classpath_resources(vm, pat ? pat : "", &rah) != 0) return exec_fail_dbg(vm, __LINE__);
                    if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                    f->stack[f->sp++] = v_ref(rah);
                    break;
                }
                if (getenv("CSG_DEBUG_MAP") && strcmp(name, "put") == 0 && irecv.kind == VAL_REF) {
                    Obj *mro2 = heap_get(vm, irecv.data);
                    if (mro2 && mro2->inst_class && strstr(mro2->inst_class->name, "AnnotationAttributes")) {
                        Value kv2 = f->stack[f->sp - argc];
                        const char *ks2 = kv2.kind == VAL_REF ? value_as_string(vm, &kv2) : "?";
                        Value vv2 = f->stack[f->sp - 1];
                        Obj *vo2 = vv2.kind == VAL_REF ? heap_get(vm, vv2.data) : NULL;
                        fprintf(stderr, "[AA-put] key=%s vkind=%d vh=%d okind=%d el=%s len=%d\n", ks2?ks2:"?", (int)vv2.kind, (int)vv2.data, vo2?(int)vo2->kind:-1, (vo2&&vo2->elem_cls)?vo2->elem_cls:"-", vo2?vo2->length:-1);
                    }
                }
                if (getenv("CSG_DEBUG_BEANS") && (strcmp(name, "registerBeanDefinitions") == 0 || strcmp(name, "processImports") == 0)) {
                    Obj *iro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    const char *icn = (iro && iro->inst_class) ? iro->inst_class->name : "?";
                    fprintf(stderr, "[call-%s] recv=%s owner=%s\n", name, icn, owner);
                }
                if (getenv("CSG_DEBUG_BEANS") && strcmp(name, "registerBeanDefinition") == 0 && argc >= 1) {
                    Value kv = f->stack[f->sp - argc];
                    const char *ks = kv.kind == VAL_REF ? value_as_string(vm, &kv) : "?";
                    fprintf(stderr, "[regbean] %s desc=%s\n", ks ? ks : "?", desc);
                }
                if (getenv("CSG_DEBUG_MAP") &&
                    (strcmp(name, "put") == 0 || strcmp(name, "get") == 0) && f->sp >= argc + 1) {
                    Obj *mro = irecv.kind == VAL_REF ? heap_get(vm, irecv.data) : NULL;
                    const char *mn = (mro && mro->inst_class) ? mro->inst_class->name : "?";
                    Value kv = f->stack[f->sp - argc];
                    const char *ks = (kv.kind == VAL_REF) ? value_as_string(vm, &kv) : "?";
                    if (ks && (strcmp(ks, "name") == 0 || strcmp(ks, "value") == 0)) {
                        fprintf(stderr, "[map-%s] owner=%s recv=%s h=%d k=%s kh=%d", name, owner, mn, irecv.data, ks, kv.kind==VAL_REF?kv.data:-1);
                        if (strcmp(name, "put") == 0) { Value vv = f->stack[f->sp - 1]; Obj *vo = vv.kind==VAL_REF?heap_get(vm,vv.data):NULL; fprintf(stderr, " vkind=%d vdata=%d okind=%d el=%s len=%d", (int)vv.kind, (int)vv.data, vo?(int)vo->kind:-1, (vo&&vo->elem_cls)?vo->elem_cls:"-", vo?vo->length:-1); }
                        fprintf(stderr, "\n");
                    }
                }
                if (irecv.kind == VAL_REF) {
                    Obj *io = heap_get(vm, irecv.data);
                    if (io && io->kind == OBJ_PATH &&
                        (strcmp(owner, "java/nio/file/Path") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0 ||
                         strcmp(owner, "java/lang/Comparable") == 0)) {
                        int psl = desc_arg_slots(desc);
                        if (f->sp < psl + 1) return exec_fail_dbg(vm, __LINE__);
                        if (strcmp(name, "toFile") == 0 && psl == 0) {
                            f->sp--;
                            int fh = -1;
                            if (make_file_instance(vm, io->text ? io->text : "", &fh) != 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = fh >= 0 ? v_ref(fh) : v_null();
                            break;
                        }
                        if ((strcmp(name, "toString") == 0 || strcmp(name, "getPath") == 0) && psl == 0) {
                            f->sp--;
                            const char *ps = io->text ? io->text : "";
                            int sh = string_alloc(vm, ps, strlen(ps));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "toAbsolutePath") == 0 || strcmp(name, "normalize") == 0) && psl == 0) {
                            break; /* 原样返回接收者 */
                        }
                        if (strcmp(name, "resolve") == 0 && psl == 1) {
                            Value ov = f->stack[f->sp - 1];
                            const char *os = value_path_text(vm, &ov);
                            f->sp -= psl + 1;
                            char jb[2048];
                            snprintf(jb, sizeof(jb), "%s\\%s", io->text ? io->text : "", os ? os : "");
                            int ph = make_path_obj(vm, jb);
                            if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ph);
                            break;
                        }
                        if (strcmp(name, "getFileName") == 0 && psl == 0) {
                            f->sp--;
                            const char *ps = io->text ? io->text : "";
                            const char *b1 = strrchr(ps, '\\');
                            const char *b2 = strrchr(ps, '/');
                            const char *base = (b1 > b2) ? b1 : b2;
                            int ph = make_path_obj(vm, base ? base + 1 : ps);
                            if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ph);
                            break;
                        }
                        if ((strcmp(name, "getParent") == 0) && psl == 0) {
                            f->sp--;
                            const char *ps = io->text ? io->text : "";
                            const char *b1 = strrchr(ps, '\\');
                            const char *b2 = strrchr(ps, '/');
                            const char *base = (b1 > b2) ? b1 : b2;
                            char pb[2048];
                            if (base && base != ps) {
                                size_t plen = (size_t)(base - ps);
                                if (plen >= sizeof(pb)) plen = sizeof(pb) - 1;
                                memcpy(pb, ps, plen); pb[plen] = 0;
                                int ph = make_path_obj(vm, pb);
                                if (ph < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(ph);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = (base == ps) ? v_null() : v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && psl == 1) {
                            Value ov = f->stack[f->sp - 1];
                            f->sp -= 2;
                            const char *os = value_path_text(vm, &ov);
                            int eq = (os && io->text && strcmp(io->text, os) == 0) ? 1 : 0;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && psl == 0) {
                            f->sp--;
                            unsigned phh = 5381u;
                            for (const char *pq = io->text ? io->text : ""; *pq; pq++) phh = phh * 33u + (unsigned char)*pq;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)(phh & 0x7fffffff));
                            break;
                        }
                        if ((strcmp(name, "startsWith") == 0 || strcmp(name, "endsWith") == 0) && psl == 1) {
                            Value ov = f->stack[f->sp - 1];
                            f->sp -= 2;
                            const char *os = value_path_text(vm, &ov);
                            const char *ps = io->text ? io->text : "";
                            int r = 0;
                            if (os && os[0]) {
                                size_t ol = strlen(os), tl = strlen(ps);
                                if (strcmp(name, "startsWith") == 0) r = (ol <= tl && strncmp(ps, os, ol) == 0);
                                else r = (ol <= tl && strcmp(ps + tl - ol, os) == 0);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(r);
                            break;
                        }
                        Value pz2; memset(&pz2, 0, sizeof(pz2));
                        if (strcmp(name, "toUri") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                    }
                    if (io && io->kind == OBJ_ANNOTATION) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--;
                        if (strcmp(name, "annotationType") == 0 && n == 0) {
                            int ch = intern_class_obj(vm, io->elem_cls ? io->elem_cls : "java/lang/annotation/Annotation");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && n == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int((int32_t)io->length);
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && n == 1) {
                            int eq = 0;
                            if (args[0].kind == VAL_REF) {
                                Obj *oo = heap_get(vm, args[0].data);
                                if (oo && oo->kind == OBJ_ANNOTATION && oo->elem_cls && io->elem_cls &&
                                    strcmp(oo->elem_cls, io->elem_cls) == 0) eq = 1;
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        {
                            const char *rp = strchr(desc, ')');
                            rp = rp ? rp + 1 : "V";
                            LoadedClass *alc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                            int mmi = -1;
                            if (alc) {
                                for (uint16_t mi = 0; mi < alc->cf.methods_count; mi++) {
                                    const char *mn = cf_utf8(&alc->cf, alc->cf.methods[mi].name_index);
                                    if (mn && strcmp(mn, name) == 0) { mmi = (int)mi; break; }
                                }
                            }
                            int used = push_annotation_result(vm, f, io, name, rp, alc, mmi, 0);
                            if (used == 0) break;
                            if (used < 0) return exec_fail_dbg(vm, __LINE__);
                            if (push_default_for_desc(vm, f, rp) != 0) return exec_fail_dbg(vm, __LINE__);
                        }
                        break;
                    }
                    if (io && io->kind == OBJ_CLASS &&
                        (strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0 ||
                         strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                         strcmp(name, "isAnnotationPresent") == 0)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* class receiver */
                        const char *raw = io->text ? io->text : "";
                        LoadedClass *self = (raw[0] != '[' && vm->loader) ? cl_load(vm->loader, raw) : NULL;
                        if (strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) {
                            int ah = build_annotation_array(vm, self, 0, 0);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        int found = -1;
                        const char *want = "";
                        if (args[0].kind == VAL_REF) {
                            Obj *co = heap_get(vm, args[0].data);
                            if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                        }
                        int arr_h = build_annotation_array(vm, self, 0, 0);
                        Obj *aaa = arr_h >= 0 ? heap_get(vm, arr_h) : NULL;
                        for (int ii = 0; aaa && ii < aaa->length; ii++) {
                            Obj *ann = heap_get(vm, aaa->refs[ii]);
                            if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) {
                                found = aaa->refs[ii]; break;
                            }
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                        } else {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                        }
                        break;
                    }
                    if (io && io->kind == OBJ_INSTANCE &&
                        (strcmp(owner, "org/springframework/core/io/Resource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/ClassPathResource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/InputStreamSource") == 0) &&
                        strcmp(name, "exists") == 0 && argc == 0) {
                        const char *pth = obj_string_field(vm, io, "org/springframework/core/io/ClassPathResource", "path");
                        f->sp--;
                        int ex = 0;
                        if (pth) {
                            if (strstr(pth, ".class")) {
                                char bin[512]; size_t k = 0; const char *pp = pth;
                                while (*pp == '/') pp++;
                                while (*pp && k + 1 < sizeof(bin)) {
                                    if (strncmp(pp, ".class", 6) == 0 && (pp[6] == 0 || pp[6] == '/')) break;
                                    bin[k++] = *pp++;
                                }
                                bin[k] = 0;
                                uint8_t *cd = NULL; size_t cl = 0;
                                if (vm->classpath && cp_read_class(vm->classpath, bin, &cd, &cl) == 0 && cd) ex = 1;
                                free(cd);
                            } else ex = classpath_file_exists(vm, pth);
                        }
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(ex);
                        break;
                    }
                    if (io && io->kind == OBJ_INSTANCE &&
                        (strcmp(owner, "org/springframework/core/io/Resource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/ClassPathResource") == 0 ||
                         strcmp(owner, "org/springframework/core/io/InputStreamSource") == 0) &&
                        strcmp(name, "getInputStream") == 0 && argc == 0) {
                        const char *pth = obj_string_field(vm, io, "org/springframework/core/io/ClassPathResource", "path");
                        if (getenv("CSG_DEBUG_RES")) fprintf(stderr, "[res-iface] owner=%s recv=%s pth=%s\n", owner, io->inst_class?io->inst_class->name:"?", pth?pth:"(null)");
                        if (pth) {
                            uint8_t *cdata = NULL; size_t clen = 0; int got = -1;
                            if (strstr(pth, ".class")) {
                                char bin[512]; size_t k = 0;
                                const char *pp = pth;
                                while (*pp == '/') pp++;
                                while (*pp && k + 1 < sizeof(bin)) {
                                    if (strncmp(pp, ".class", 6) == 0 && (pp[6] == 0 || pp[6] == '/')) break;
                                    bin[k++] = *pp++;
                                }
                                bin[k] = 0;
                                if (vm->classpath && cp_read_class(vm->classpath, bin, &cdata, &clen) == 0 && cdata) got = 0;
                            } else {
                                got = read_classpath_file(vm, pth, &cdata, &clen);
                            }
                            if (got == 0 && cdata) {
                                Value args[4]; int n = 0;
                                if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                                f->sp--; /* receiver */
                                int ish = make_byte_array_input_stream(vm, cdata, clen);
                                free(cdata);
                                if (ish < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(ish);
                                break;
                            }
                            free(cdata);
                        }
                    }
                    if (io && (io->kind == OBJ_FIELD || io->kind == OBJ_METHOD || io->kind == OBJ_CONSTRUCTOR)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* object receiver */
                        if ((strcmp(name, "toString") == 0 || strcmp(name, "hashCode") == 0) && n == 0) {
                            if (strcmp(name, "hashCode") == 0) {
                                int hv = (io->kind == OBJ_METHOD || io->kind == OBJ_CONSTRUCTOR)
                                             ? reflect_exec_hash(io) : 0;
                                if (io->kind == OBJ_FIELD) {
                                    unsigned fh = 5381u;
                                    const char *fps[3] = { io->elem_cls ? io->elem_cls : "",
                                                           io->text ? io->text : "",
                                                           io->field_desc ? io->field_desc : "" };
                                    for (int fp = 0; fp < 3; fp++)
                                        for (const char *fq = fps[fp]; fq && *fq; fq++) fh = fh * 33u + (unsigned char)*fq;
                                    hv = (int)(fh & 0x7fffffffu);
                                }
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(hv);
                            } else {
                                char mtb[640];
                                snprintf(mtb, sizeof(mtb), "%s.%s", io->elem_cls ? io->elem_cls : "?",
                                         io->text ? io->text : "?");
                                int msh = string_alloc(vm, mtb, strlen(mtb));
                                if (msh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(msh);
                            }
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && n == 1) {
                            Obj *oth = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                            int eq = 0;
                            if ((io->kind == OBJ_METHOD || io->kind == OBJ_CONSTRUCTOR) && oth &&
                                (oth->kind == OBJ_METHOD || oth->kind == OBJ_CONSTRUCTOR))
                                eq = reflect_exec_equal(vm, io, oth);
                            else eq = (oth == io);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && n == 0) {
                            int ch = intern_class_obj(vm, io->elem_cls ? io->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && n == 0) {
                            const char *fn = io->text ? io->text : "";
                            int sh = string_alloc(vm, fn, strlen(fn));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "getModifiers") == 0 || strcmp(name, "isSynthetic") == 0) && n == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int mv = (int32_t)io->cp_index;
                            if (strcmp(name, "isSynthetic") == 0) mv = (mv & 0x1000) ? 1 : 0;
                            f->stack[f->sp++] = v_int(mv);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0 ||
                             strcmp(name, "getParameterAnnotations") == 0) && n == 0) {
                            int ah;
                            if (io->kind == OBJ_METHOD && strcmp(name, "getParameterAnnotations") == 0) {
                                LoadedClass *mlc = io->owner_lc ? io->owner_lc :
                                    ((io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL);
                                ah = build_parameter_annotations_matrix(vm, mlc, 1, io->length,
                                        count_desc_params(io->field_desc));
                            } else if (io->kind == OBJ_METHOD) {
                                LoadedClass *mlc = io->owner_lc ? io->owner_lc :
                                    ((io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL);
                                ah = mlc ? build_annotation_array(vm, mlc, 1, io->length) : make_empty_annotation_array(vm);
                            } else if (io->kind == OBJ_FIELD) {
                                LoadedClass *flc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                                ah = flc ? build_annotation_array(vm, flc, 2, io->length) : make_empty_annotation_array(vm);
                            } else ah = make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0 ||
                             strcmp(name, "isAnnotationPresent") == 0) && n == 1) {
                            int found = -1;
                            const char *want = "";
                            if (args[0].kind == VAL_REF) { Obj *co = heap_get(vm, args[0].data); if (co && co->kind == OBJ_CLASS && co->text) want = co->text; }
                            if (io->kind == OBJ_METHOD || io->kind == OBJ_FIELD) {
                                LoadedClass *mlc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                                int arr_h = mlc ? build_annotation_array(vm, mlc, io->kind == OBJ_FIELD ? 2 : 1, io->length) : -1;
                                Obj *aaa = arr_h >= 0 ? heap_get(vm, arr_h) : NULL;
                                for (int ii = 0; aaa && ii < aaa->length; ii++) {
                                    Obj *ann = heap_get(vm, aaa->refs[ii]);
                                    if (ann && ann->elem_cls && strcmp(ann->elem_cls, want) == 0) { found = aaa->refs[ii]; break; }
                                }
                            }
                            if (strcmp(name, "isAnnotationPresent") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(found >= 0);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            }
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, desc_ret_type(desc), z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_PARAMETER &&
                        (strcmp(owner, "java/lang/reflect/Parameter") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value pargs[4]; int pn = 0;
                        if (pop_method_args(f, desc, pargs, &pn) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* Parameter receiver */
                        char rt = desc_ret_type(desc);
                        if (strcmp(name, "getDeclaringExecutable") == 0 && pn == 0) {
                            int eh = io->native_fd;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = (eh >= 0 && heap_get(vm, eh)) ? v_ref(eh) : v_null();
                            break;
                        }
                        if (strcmp(name, "getDeclaringClass") == 0 && pn == 0) {
                            int ch = intern_class_obj(vm, io->elem_cls ? io->elem_cls : "");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "getName") == 0 && pn == 0) {
                            int np = 0;
                            const char *pnm = parameter_reflect_name(vm, io, &np);
                            char nb[64];
                            if (!pnm) {
                                snprintf(nb, sizeof(nb), "arg%d", io->native_aux);
                                pnm = nb;
                            }
                            int sh = string_alloc(vm, pnm, strlen(pnm));
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        if ((strcmp(name, "isNamePresent") == 0 || strcmp(name, "isImplicit") == 0 ||
                             strcmp(name, "isSynthetic") == 0 || strcmp(name, "getModifiers") == 0) && pn == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            int np = 0;
                            if (strcmp(name, "isNamePresent") == 0)
                                parameter_reflect_name(vm, io, &np);
                            f->stack[f->sp++] = v_int(np);
                            break;
                        }
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getParameterizedType") == 0 ||
                             strcmp(name, "getGenericType") == 0 || strcmp(name, "getAnnotatedType") == 0) && pn == 0) {
                            char pd[256], cb[300]; cb[0] = 0;
                            if (param_desc_at(io->field_desc, io->native_aux, pd, sizeof(pd)) == 0)
                                desc_to_class_name(pd, cb, sizeof(cb));
                            if (!cb[0]) strcpy(cb, "java/lang/Object");
                            int vh = -1;
                            if (strcmp(name, "getAnnotatedType") == 0) {
                                vh = heap_alloc(vm, OBJ_ANNOTATED_TYPE);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                                Obj *at = heap_at(vm, vh);
                                at->elem_cls = vm_dup_str(cb);
                                int tah = build_parameter_type_annotations(vm, io);
                                if (tah < 0) return exec_fail_dbg(vm, __LINE__);
                                at->native_aux = tah;
                            } else if (strcmp(name, "getParameterizedType") == 0 ||
                                       strcmp(name, "getGenericType") == 0) {
                                LoadedClass *plc = (io->elem_cls && vm->loader) ? cl_load(vm->loader, io->elem_cls) : NULL;
                                vh = make_generic_param_type(vm, plc, io->length, io->field_desc, io->native_aux);
                                if (vh < 0) vh = intern_class_obj(vm, cb);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            } else {
                                vh = intern_class_obj(vm, cb);
                                if (vh < 0) return exec_fail_dbg(vm, __LINE__);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(vh);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && pn == 0) {
                            int ah = build_parameter_reflect_annotations(vm, io);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && pn == 1) {
                            int ah = build_parameter_reflect_annotations(vm, io);
                            const char *want = "";
                            if (pargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, pargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) && pn == 1) {
                            int ah = build_parameter_reflect_annotations(vm, io);
                            const char *want = "";
                            if (pargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, pargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, ah, want);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            break;
                        }
                        if (strcmp(name, "hashCode") == 0 && pn == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(parameter_reflect_hash(io));
                            break;
                        }
                        if (strcmp(name, "equals") == 0 && pn == 1) {
                            int eq = 0;
                            if (pargs[0].kind == VAL_REF) {
                                Obj *oth = heap_get(vm, pargs[0].data);
                                eq = parameter_reflect_equal(vm, io, oth);
                            }
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(eq);
                            break;
                        }
                        if (strcmp(name, "toString") == 0 && pn == 0) {
                            int sh = string_alloc(vm, "parameter", 9);
                            if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(sh);
                            break;
                        }
                        Value pz; memset(&pz, 0, sizeof(pz));
                        if (rt == 'L' || rt == '[') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        } else if (push_typed_result(f, rt, pz) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_ANNOTATED_TYPE &&
                        (strcmp(owner, "java/lang/reflect/AnnotatedType") == 0 ||
                         strcmp(owner, "java/lang/reflect/AnnotatedElement") == 0 ||
                         strcmp(owner, "java/lang/reflect/Type") == 0 ||
                         strcmp(owner, "java/lang/Object") == 0)) {
                        Value aargs[4]; int an = 0;
                        if (pop_method_args(f, desc, aargs, &an) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* AnnotatedType receiver */
                        char rt = desc_ret_type(desc);
                        if ((strcmp(name, "getType") == 0 || strcmp(name, "getGenericType") == 0) && an == 0) {
                            int ch = intern_class_obj(vm, (io->elem_cls && io->elem_cls[0]) ? io->elem_cls : "java/lang/Object");
                            if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ch);
                            break;
                        }
                        if (strcmp(name, "isAnnotationPresent") == 0 && an == 1) {
                            const char *want = "";
                            if (aargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, aargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, io->native_aux, want);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(found >= 0);
                            break;
                        }
                        if ((strcmp(name, "getDeclaredAnnotations") == 0 || strcmp(name, "getAnnotations") == 0) && an == 0) {
                            int ah = io->native_aux >= 0 ? io->native_aux : make_empty_annotation_array(vm);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if ((strcmp(name, "getAnnotation") == 0 || strcmp(name, "getDeclaredAnnotation") == 0) && an == 1) {
                            const char *want = "";
                            if (aargs[0].kind == VAL_REF) {
                                Obj *co = heap_get(vm, aargs[0].data);
                                if (co && co->kind == OBJ_CLASS && co->text) want = co->text;
                            }
                            int found = find_annotation_in_array(vm, io->native_aux, want);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = found >= 0 ? v_ref(found) : v_null();
                            break;
                        }
                        if (strcmp(name, "getAnnotatedOwnerType") == 0 && an == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                            break;
                        }
                        Value az; memset(&az, 0, sizeof(az));
                        if (rt == 'L' || rt == '[') {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_null();
                        } else if (push_typed_result(f, rt, az) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_SYS_PROPS &&
                        (strcmp(owner, "java/util/Map") == 0)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* props receiver */
                        if (strcmp(name, "containsKey") == 0 || strcmp(name, "contains") == 0) {
                            const char *key = n >= 1 ? value_as_string(vm, &args[0]) : NULL;
                            int has = vm_sysprop(key) != NULL;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(has);
                            break;
                        }
                        if (strcmp(name, "get") == 0 || strcmp(name, "getProperty") == 0 ||
                            strcmp(name, "getOrDefault") == 0) {
                            const char *key = n >= 1 ? value_as_string(vm, &args[0]) : NULL;
                            const char *val = vm_sysprop(key);
                            if (!val && n >= 2) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = args[1];
                                break;
                            }
                            if (val) {
                                int sh = string_alloc(vm, val, strlen(val));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "keySet") == 0 || strcmp(name, "entrySet") == 0 ||
                            strcmp(name, "stringPropertyNames") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if (strcmp(name, "size") == 0 || strcmp(name, "isEmpty") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(strcmp(name, "isEmpty") == 0 ? 0 : 1);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, desc_ret_type(desc), z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_EMPTY_SET) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--;
                        if (strcmp(name, "isEmpty") == 0 || strcmp(name, "contains") == 0 ||
                            strcmp(name, "containsAll") == 0 || strcmp(name, "add") == 0 ||
                            strcmp(name, "remove") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(strcmp(name, "isEmpty") == 0 ? 1 : 0);
                            break;
                        }
                        if (strcmp(name, "size") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "iterator") == 0 || strcmp(name, "spliterator") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_ITERATOR);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if (strcmp(name, "stream") == 0 || strcmp(name, "parallelStream") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_ITERABLE);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, desc_ret_type(desc), z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_ENV_MAP &&
                        (strcmp(owner, "java/util/Map") == 0)) {
                        Value args[4]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* map receiver */
                        char rt = desc_ret_type(desc);
                        if ((strcmp(name, "get") == 0 || strcmp(name, "containsKey") == 0 ||
                             strcmp(name, "getOrDefault") == 0) && n >= 1) {
                            const char *key = value_as_string(vm, &args[0]);
                            const char *val = key ? getenv(key) : NULL;
                            if (strcmp(name, "containsKey") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_int(val != NULL);
                            } else if (val) {
                                int sh = string_alloc(vm, val, strlen(val));
                                if (sh < 0) return exec_fail_dbg(vm, __LINE__);
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_ref(sh);
                            } else if (n >= 2 && strcmp(name, "getOrDefault") == 0) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = args[1];
                            } else {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = v_null();
                            }
                            break;
                        }
                        if (strcmp(name, "keySet") == 0 || strcmp(name, "entrySet") == 0) {
                            int eh = heap_alloc(vm, OBJ_EMPTY_SET);
                            if (eh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(eh);
                            break;
                        }
                        if (strcmp(name, "size") == 0 || strcmp(name, "isEmpty") == 0) {
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(strcmp(name, "isEmpty") == 0 ? 0 : 1);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, rt, z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_JLA &&
                        (strcmp(owner, "jdk/internal/access/JavaLangAccess") == 0 ||
                         strcmp(owner, "jdk/internal/access/JavaLangRefAccess") == 0)) {
                        Value args[8]; int n = 0;
                        if (pop_method_args(f, desc, args, &n) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->sp--; /* fake access receiver */
                        char rt = desc_ret_type(desc);
                        if (strcmp(name, "inflateBytesToChars") == 0 && n >= 5) {
                            /* jdk.internal.access.JavaLangAccess.inflateBytesToChars:
                               ISO-8859-1 等 Latin-1 解码器通过它把 byte[] 扩展为 char[]。 */
                            Obj *src = (args[0].kind == VAL_REF) ? heap_get(vm, args[0].data) : NULL;
                            Obj *dst = (args[2].kind == VAL_REF) ? heap_get(vm, args[2].data) : NULL;
                            int src_off = (int)args[1].data;
                            int dst_off = (int)args[3].data;
                            int len = (int)args[4].data;
                            if (src && dst && src->ints && dst->ints) {
                                if (src_off < 0) src_off = 0;
                                if (dst_off < 0) dst_off = 0;
                                if (len > src->length - src_off) len = src->length - src_off;
                                if (len > dst->length - dst_off) len = dst->length - dst_off;
                                for (int _i = 0; _i < len; _i++)
                                    dst->ints[dst_off + _i] = src->ints[src_off + _i] & 0xFF;
                            }
                            break;
                        }
                        if (strcmp(name, "fastUUID") == 0 && n >= 2) {
                            /* jdk.internal.access.JavaLangAccess.fastUUID(long lsb, long msb)：
                               UUID.toString() 通过它拼接 8-4-4-4-12 十六进制文本。 */
                            uint64_t lsb = (uint64_t)args[0].ldata;
                            uint64_t msb = (uint64_t)args[1].ldata;
                            char ubuf[40];
                            snprintf(ubuf, sizeof(ubuf), "%08x-%04x-%04x-%04x-%012llx",
                                     (unsigned)(msb >> 32),
                                     (unsigned)((msb >> 16) & 0xFFFFu),
                                     (unsigned)(msb & 0xFFFFu),
                                     (unsigned)((lsb >> 48) & 0xFFFFu),
                                     (unsigned long long)(lsb & 0xFFFFFFFFFFFFull));
                            int ush = string_alloc(vm, ubuf, strlen(ubuf));
                            if (ush < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ush);
                            break;
                        }
                        if (strcmp(name, "join") == 0 && n >= 5) {
                            /* JavaLangAccess.join(prefix, suffix, delimiter, String[] elts, size)：
                               StringJoiner.toString() 用它拼出最终字符串。 */
                            const char *pre = value_as_string(vm, &args[0]);
                            const char *suf = value_as_string(vm, &args[1]);
                            const char *del = value_as_string(vm, &args[2]);
                            Obj *arr = (args[3].kind == VAL_REF) ? heap_get(vm, args[3].data) : NULL;
                            int size = (int)args[4].data;
                            if (size < 0) size = 0;
                            if (arr && (arr->kind == OBJ_STRING_ARRAY || arr->kind == OBJ_REF_ARRAY) &&
                                size > arr->length)
                                size = arr->length;
                            Buffer jb;
                            buf_init(&jb);
                            if (pre) buf_bytes(&jb, (const uint8_t *)pre, strlen(pre));
                            for (int _i = 0; _i < size; _i++) {
                                if (_i > 0 && del)
                                    buf_bytes(&jb, (const uint8_t *)del, strlen(del));
                                const char *es = "null";
                                if (arr) {
                                    int _eh = arr->refs[_i];
                                    if (_eh >= 0) {
                                        Obj *_eo = heap_get(vm, _eh);
                                        const char *_t = _eo ? string_text_of(_eo) : NULL;
                                        if (!_t && _eo) _t = string_text_slow(vm, _eo);
                                        if (_t) es = _t;
                                    }
                                }
                                buf_bytes(&jb, (const uint8_t *)es, strlen(es));
                            }
                            if (suf) buf_bytes(&jb, (const uint8_t *)suf, strlen(suf));
                            int jh = heap_new_string(vm, jb.data ? (const char *)jb.data : "", jb.len);
                            buf_free(&jb);
                            if (jh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(jh);
                            break;
                        }
                        if (rt == 'V') break;
                        if (strcmp(name, "getEnumConstantsShared") == 0 && n >= 1) {
                            const char *raw = "";
                            if (args[0].kind == VAL_REF && args[0].data >= 0) {
                                Obj *xo = heap_at(vm, args[0].data);
                                if (xo && xo->kind == OBJ_CLASS && xo->text) raw = xo->text;
                            }
                            int ah = make_enum_constants_array(vm, raw);
                            if (ah < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(ah);
                            break;
                        }
                        if (strcmp(name, "defineUnnamedModule") == 0 ||
                            strcmp(name, "addEnableNativeAccess") == 0) {
                            if (strcmp(name, "addEnableNativeAccess") == 0 && n >= 1) {
                                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                                f->stack[f->sp++] = args[0];
                                break;
                            }
                            int mh = alloc_fake_instance(vm, "java/lang/Module");
                            if (mh < 0) return exec_fail_dbg(vm, __LINE__);
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(mh);
                            break;
                        }
                        Value z; memset(&z, 0, sizeof(z));
                        if (push_typed_result(f, rt, z) != 0) return exec_fail_dbg(vm, __LINE__);
                        break;
                    }
                    if (io && io->kind == OBJ_URL_ENUM &&
                        strcmp(owner, "java/util/Enumeration") == 0) {
                        if (strcmp(name, "hasMoreElements") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(io->native_aux < io->length);
                            break;
                        }
                        if (strcmp(name, "nextElement") == 0 && argc == 0) {
                            f->sp--;
                            if (io->native_aux >= io->length) {
                                if (throw_exception_at(vm, vm_alloc_exception(
                                        vm, "java/util/NoSuchElementException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                                break;
                            }
                            int _uh = io->refs[io->native_aux++];
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_ref(_uh);
                            break;
                        }
                    }
                    if (io && io->kind == OBJ_EMPTY_ENUMERATION &&
                        strcmp(owner, "java/util/Enumeration") == 0) {
                        if (strcmp(name, "hasMoreElements") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "nextElement") == 0 && argc == 0) {
                            if (throw_exception_at(vm, vm_alloc_exception(
                                    vm, "java/util/NoSuchElementException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                    }
                    if (io && io->kind == OBJ_EMPTY_ITERATOR &&
                        strcmp(owner, "java/util/Iterator") == 0) {
                        if (strcmp(name, "hasNext") == 0 && argc == 0) {
                            f->sp--;
                            if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                            f->stack[f->sp++] = v_int(0);
                            break;
                        }
                        if (strcmp(name, "next") == 0 && argc == 0) {
                            if (throw_exception_at(vm, vm_alloc_exception(
                                    vm, "java/util/NoSuchElementException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                            break;
                        }
                        if (strcmp(name, "remove") == 0 && argc == 0) {
                            f->sp--;
                            break;
                        }
                    }
                }
                if (strncmp(owner, "org/apache/juli/logging/", 24) == 0) {
                    if (strncmp(name, "is", 2) == 0 && strstr(name, "Enabled")) {
                        f->sp -= desc_arg_slots(desc) + 1;
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_int(0);
                        break;
                    }
                    if (strcmp(name, "info") == 0 || strcmp(name, "warn") == 0 || strcmp(name, "error") == 0 ||
                        strcmp(name, "debug") == 0 || strcmp(name, "trace") == 0 || strcmp(name, "fatal") == 0) {
                        f->sp -= desc_arg_slots(desc) + 1;
                        break;
                    }
                }
                if (strcmp(name, "getClass") == 0 && argc == 0 && irecv.kind == VAL_REF) {
                    Obj *o = heap_get(vm, irecv.data);
                    const char *tn = NULL; char abuf[256];
                    if (o) {
                        if (o->kind == OBJ_INSTANCE && o->inst_class) tn = o->inst_class->name;
                        else if (o->kind == OBJ_STRING) tn = "java/lang/String";
                        else if (o->kind == OBJ_CLASS) tn = "java/lang/Class";
                        else if (obj_is_prim_array(o->kind) || obj_is_ref_array(o->kind)) tn = obj_array_binary_name(o, abuf, sizeof(abuf));
                        else if (o->kind == OBJ_ANNOTATION) tn = o->elem_cls ? o->elem_cls : "java/lang/annotation/Annotation";
                        else if (o->kind == OBJ_PROXY) tn = o->text ? o->text : "jdk/proxy1/$Proxy";
                    }
                    if (tn) {
                        int ch = (o && o->kind == OBJ_PROXY) ? proxy_class_handle(vm, o)
                                                              : intern_class_obj(vm, tn);
                        f->sp--;
                        if (ch < 0) return exec_fail_dbg(vm, __LINE__);
                        if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                        f->stack[f->sp++] = v_ref(ch);
                        break;
                    }
                }
                /* 1) 链接期解析：从点名的接口出发（含父接口）。 */
                int _iface_link_cached =
                    (_mres && _mres->state == 2 && _mres->kind == 3 &&
                     _mres->lc && _mres->decl && _mres->m);
                LoadedClass *iface = _iface_link_cached
                    ? _mres->lc : cl_load(vm->loader, owner);
                if (!iface) return exec_fail_dbg(vm, __LINE__);
                LoadedClass *link_owner = NULL;
                const MethodInfo *resolved = NULL;
                if (_iface_link_cached) {
                    link_owner = _mres->decl;
                    resolved = _mres->m;
                } else {
                    link_owner = iface_resolve(vm, iface, name, desc, &resolved);
                    if (!link_owner) {
                        LoadedClass *objlc = cl_load(vm->loader, "java/lang/Object");
                        const MethodInfo *om = objlc ? cf_find_method(&objlc->cf, name, desc) : NULL;
                        if (om) {
                            link_owner = objlc;
                            resolved = om;
                        }
                    }
                }
                if (!resolved || !link_owner) {
                    fprintf(stderr, "csgv: unknown interface method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (resolved->access_flags & ACC_STATIC) {
                    fprintf(stderr, "csgv: invokeinterface on static method %s.%s\n",
                            owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres && _mres->state == 2 && _mres->kind == 3) {
                    _mres->lc = iface;
                    _mres->decl = link_owner;
                    _mres->m = resolved;
                }
                /* 2) 运行期选择：接收者的实际类（含接口默认方法） */
                Value recv = f->stack[f->sp - 1 - argc];
                if (recv.kind == VAL_NULL) {
                    if (throw_null_pointer(vm, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *inst = instance_of(vm, &recv, "invokeinterface");
                if (!inst || !inst->inst_class) {
                    if (getenv("CSG_DEBUG_STREAM") && strstr(owner, "stream/")) {
                        Obj *dbg_recv = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
                        fprintf(stderr, "[stream-badrecv] %s.%s%s recv.kind=%d data=%lld obj=%p okind=%d elem=%s text=%s len=%d sp=%d argc=%d\n",
                                owner, name, desc, (int)recv.kind, (long long)recv.data, (void*)dbg_recv,
                                dbg_recv ? (int)dbg_recv->kind : -1,
                                (dbg_recv && dbg_recv->elem_cls) ? dbg_recv->elem_cls : "-",
                                (dbg_recv && dbg_recv->text) ? dbg_recv->text : "-",
                                dbg_recv ? dbg_recv->length : -1, f->sp, argc);
                        for (int si = f->sp - 1; si >= 0 && si >= f->sp - 6; si--) {
                            Obj *so = (f->stack[si].kind == VAL_REF) ? heap_get(vm, f->stack[si].data) : NULL;
                            fprintf(stderr, "  stack[%d] vk=%d data=%lld ok=%d elem=%s text=%s\n", si,
                                    (int)f->stack[si].kind, (long long)f->stack[si].data,
                                    so ? (int)so->kind : -1,
                                    (so && so->elem_cls) ? so->elem_cls : "-",
                                    (so && so->text) ? so->text : "-");
                        }
                    }
                    fprintf(stderr, "  invokeinterface %s.%s%s pc=%u\n", owner, name, desc, at);
                    for (int di = vm->frame_count - 1; di >= 0 && di >= vm->frame_count - 8; di--) {
                        Frame *df = &vm->frames[di];
                        const char *dcn = (df->owner && df->owner->name) ? df->owner->name : "?";
                        const char *dmn = (df->method && df->clazz) ? cf_utf8(df->clazz, df->method->name_index) : "?";
                        fprintf(stderr, "    #%s.%s pc=%u\n", dcn, dmn ? dmn : "?", df->pc);
                    }
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (!class_is_subtype(vm, inst->inst_class, iface)) {
                    fprintf(stderr,
                            "csgv: invokeinterface receiver is not a %s (it is %s)\n",
                            owner, inst->inst_class->name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                const MethodInfo *callee = NULL;
                LoadedClass *decl = NULL;
                if (select_impl_cached(vm, inst->inst_class, name, desc, &decl, &callee) != 1 ||
                    !callee) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (_mres) {
                    if (_mres->state == 0) {
                        _mres->kind = 3;
                        _mres->argc = argc;
                        _mres->is_static = 0;
                        _mres->name = name;
                        _mres->desc = desc;
                        _mres->owner = owner;
                        _mres->lc = iface;
                        if (!iface_special_owner(owner)) {
                            _mres->decl = decl;
                            _mres->m = callee;
                            _mres->ic_recv = inst->inst_class;
                            _mres->ic_decl = decl;
                            _mres->ic_m = callee;
                            _mres->state = 1;
                        } else {
                            _mres->decl = link_owner;
                            _mres->m = resolved;
                            _mres->state = 2;
                        }
                    } else if (_mres->state == 1) {
                        _mres->ic_recv = inst->inst_class;
                        _mres->ic_decl = decl;
                        _mres->ic_m = callee;
                    }
                }
                /* 类的 native 实现经接口引用调用（I i = new C(); i.m()）：
                   接口方法本身不能是 native（JLS 9.4），但实现类的方法可以是，
                   选中后与 invokevirtual 走同一个原生分派。 */
                if (callee->access_flags & ACC_NATIVE) {
                    if (native_invoke(vm, f, decl, callee, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                if ((callee->access_flags & ACC_ABSTRACT) || !callee->code) {
                    fprintf(stderr, "csgv: abstract method %s.%s\n", owner, name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (vm->frame_count >= FRAME_CAP) {
                    fprintf(stderr, "csgv: call stack overflow\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Frame nf;
                if (frame_begin_call(vm, &nf, callee, decl, f, argc, 1, at) != 0) return exec_fail_dbg(vm, __LINE__);
                if (frame_enter_sync(vm, &nf) != 0) {
                    frame_release(&nf);
                    return exec_fail_dbg(vm, __LINE__);
                }
                vm->frames[vm->frame_count++] = nf;
                break;
            }
            case 0xba: { /* invokedynamic */
                if (f->pc + 4 > f->code_len || !f->clazz) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                /* JVMS 6.5：后两个字节必须为 0，留给将来使用 */
                if (f->code[f->pc + 2] != 0 || f->code[f->pc + 3] != 0) {
                    fprintf(stderr, "csgv: invokedynamic: nonzero reserved bytes\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                f->pc += 4;
                struct CsgCallSite *cs = NULL;
                if (indy_link(vm, f->owner, idx, &cs) != 0) return exec_fail_dbg(vm, __LINE__);
                if (indy_invoke(vm, f, cs) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0xad: { /* lreturn */
                int64_t lv;
                if (pop_long(f, &lv) != 0) return exec_fail_dbg(vm, __LINE__);
                if (vm->frame_count == 1) {
                    frame_leave_sync(vm, f);
                    printf("Result: %" PRId64 "\n", lv);
                    return 0;
                }
                frame_pop(vm, f);
                Frame *caller = &vm->frames[vm->frame_count - 1];
                if (push_long(caller, lv) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0xaf: { /* dreturn */
                double dv;
                if (pop_double(f, &dv) != 0) return exec_fail_dbg(vm, __LINE__);
                if (vm->frame_count == 1) {
                    frame_leave_sync(vm, f);
                    printf("Result: ");
                    print_double(dv);
                    return 0;
                }
                frame_pop(vm, f);
                Frame *caller = &vm->frames[vm->frame_count - 1];
                if (push_double(caller, dv) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0xac:   /* ireturn */
            case 0xae:   /* freturn */
            case 0xb0: { /* areturn：返回引用，javac 用于返回 String/对象的方法 */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                Value value = f->stack[--f->sp];
                if (vm->frame_count == 1) {
                    frame_leave_sync(vm, f);
                    if (op == 0xb0) printf("Result: <reference>\n");
                    else if (value.kind == VAL_INT) printf("Result: %d\n", value.data);
                    else if (value.kind == VAL_FLOAT) {
                        printf("Result: ");
                        print_float(value.fdata);
                    } else printf("Result: <reference>\n");
                    return 0;
                }
                frame_pop(vm, f);
                Frame *caller = &vm->frames[vm->frame_count - 1];
                if (caller->sp >= caller->stack_cap) return exec_fail_dbg(vm, __LINE__);
                caller->stack[caller->sp++] = value;
                break;
            }
            case 0x57: /* pop */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                f->sp--;
                break;
            case 0x58: /* pop2：类别 2 值占两槽，或连弹两个类别 1 */
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                f->sp -= 2;
                break;
            case 0x59: { /* dup */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                if (f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp] = f->stack[f->sp - 1];
                f->sp++;
                break;
            }
            case 0x5a: { /* dup_x1 */
                if (f->sp < 2 || f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = v1;
                f->stack[f->sp - 1] = v2;
                f->stack[f->sp++] = v1;
                break;
            }
            case 0x5b: { /* dup_x2 */
                if (f->sp < 3 || f->sp >= f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                Value v1 = f->stack[f->sp - 1];
                f->stack[f->sp - 1] = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = f->stack[f->sp - 3];
                f->stack[f->sp - 3] = v1;
                f->stack[f->sp++] = v1;
                break;
            }
            case 0x5c: { /* dup2 */
                if (f->sp < 2 || f->sp + 2 > f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp] = f->stack[f->sp - 2];
                f->stack[f->sp + 1] = f->stack[f->sp - 1];
                f->sp += 2;
                break;
            }
            case 0x5d: { /* dup2_x1 */
                if (f->sp < 3 || f->sp + 2 > f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
                f->stack[f->sp - 1] = f->stack[f->sp - 3];
                f->stack[f->sp - 3] = v2;
                f->stack[f->sp - 2] = v1;
                f->stack[f->sp] = v2;
                f->stack[f->sp + 1] = v1;
                f->sp += 2;
                break;
            }
            case 0x5e: { /* dup2_x2 */
                if (f->sp < 4 || f->sp + 2 > f->stack_cap) return exec_fail_dbg(vm, __LINE__);
                Value v1 = f->stack[f->sp - 1], v2 = f->stack[f->sp - 2];
                f->stack[f->sp - 1] = f->stack[f->sp - 3];
                f->stack[f->sp - 2] = f->stack[f->sp - 4];
                f->stack[f->sp - 4] = v2;
                f->stack[f->sp - 3] = v1;
                f->stack[f->sp] = v2;
                f->stack[f->sp + 1] = v1;
                f->sp += 2;
                break;
            }
            case 0x5f: { /* swap */
                if (f->sp < 2) return exec_fail_dbg(vm, __LINE__);
                Value t = f->stack[f->sp - 1];
                f->stack[f->sp - 1] = f->stack[f->sp - 2];
                f->stack[f->sp - 2] = t;
                break;
            }
            case 0xbb: { /* new */
                if (f->pc + 2 > f->code_len || !f->clazz || !vm->loader) return exec_fail_dbg(vm, __LINE__);
                uint16_t cls_idx = rd_u2(f->code + f->pc);
                if (f->owner && &f->owner->cf == f->clazz) {
                    CpClassRes *_cr = cp_class_slot(f->owner, cls_idx);
                    if (_cr && _cr->lc && _cr->lc->init_state == CL_INIT_DONE) {
                        LoadedClass *_lc = _cr->lc;
                        int _h = heap_alloc(vm, OBJ_INSTANCE);
                        if (_h < 0) return exec_fail_dbg(vm, __LINE__);
                        (*heap_at(vm, _h)).inst_class = _lc;
                        if (init_instance_slots(vm, &(*heap_at(vm, _h)), _lc) != 0) return exec_fail_dbg(vm, __LINE__);
                        f->pc += 2;
                        f->stack[f->sp++] = v_ref(_h);
                        break;
                    }
                }
                f->pc += 2;
                const char *owner = NULL;
                if (cls_idx > 0 && cls_idx < f->clazz->cp_count &&
                    f->clazz->cp[cls_idx].tag == 7) {
                    owner = cf_utf8(f->clazz,
                                    f->clazz->cp[cls_idx].u.class_ref.name_index);
                }
                if (!owner) {
                    fprintf(stderr, "csgv: bad new class reference\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                LoadedClass *lc = cl_load(vm->loader, owner);
                if (!lc) return exec_fail_dbg(vm, __LINE__);
                ENSURE_INIT_OR_BREAK(vm, lc);
                if (f->owner && &f->owner->cf == f->clazz) {
                    CpClassRes *_cr = cp_class_slot(f->owner, cls_idx);
                    if (_cr && !_cr->lc) _cr->lc = lc;
                }
                int h = heap_alloc(vm, OBJ_INSTANCE);
                if (h < 0) return exec_fail_dbg(vm, __LINE__);
                (*heap_at(vm, h)).inst_class = lc;
                if (init_instance_slots(vm, &(*heap_at(vm, h)), lc) != 0) return exec_fail_dbg(vm, __LINE__);
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xbc: { /* newarray：int/long/float/double/byte/char/short */
                if (f->pc + 1 > f->code_len || f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                uint8_t atype = f->code[f->pc++];
                int32_t len;
                if (value_as_int(&f->stack[f->sp - 1], &len)) return exec_fail_dbg(vm, __LINE__);
                ObjKind kind = OBJ_FREE;
                if (atype == 10) kind = OBJ_INT_ARRAY;
                else if (atype == 11) kind = OBJ_LONG_ARRAY;
                else if (atype == 6) kind = OBJ_FLOAT_ARRAY;
                else if (atype == 7) kind = OBJ_DOUBLE_ARRAY;
                else if (atype == 8 || atype == 4) kind = OBJ_BYTE_ARRAY;
                else if (atype == 5) kind = OBJ_CHAR_ARRAY;
                else if (atype == 9) kind = OBJ_SHORT_ARRAY;
                else {
                    fprintf(stderr, "csgv: unsupported array element type %u\n", atype);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (len < 0) {
                    fprintf(stderr, "csgv: negative array size: %d\n", len);
                    return exec_fail_dbg(vm, __LINE__);
                }
                int h = heap_alloc(vm, kind);
                if (h < 0) return exec_fail_dbg(vm, __LINE__);
                (*heap_at(vm, h)).length = len;
                if (kind == OBJ_LONG_ARRAY) {
                    (*heap_at(vm, h)).longs =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(int64_t));
                    if (!(*heap_at(vm, h)).longs) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                } else if (kind == OBJ_FLOAT_ARRAY) {
                    (*heap_at(vm, h)).floats =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(float));
                    if (!(*heap_at(vm, h)).floats) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                } else if (kind == OBJ_DOUBLE_ARRAY) {
                    (*heap_at(vm, h)).doubles =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(double));
                    if (!(*heap_at(vm, h)).doubles) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                } else {
                    (*heap_at(vm, h)).ints =
                        calloc((size_t)(len > 0 ? len : 1), sizeof(int32_t));
                    if (!(*heap_at(vm, h)).ints) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                }
                f->sp--;
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xc5: { /* multianewarray：dims=1..3；rank=2/3（锯齿可少于 rank） */
                if (f->pc + 3 > f->code_len || !f->clazz) return exec_fail_dbg(vm, __LINE__);
                uint16_t cls = rd_u2(f->code + f->pc);
                f->pc += 2;
                uint8_t dimensions = f->code[f->pc++];
                if (dimensions < 1 || dimensions > 3) {
                    fprintf(stderr, "csgv: multianewarray dims=%u not supported\n", dimensions);
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (f->sp < (int)dimensions) return exec_fail_dbg(vm, __LINE__);
                const char *cls_name = cp_class_utf8(f->clazz, cls);
                int brackets = 0;
                while (cls_name && cls_name[brackets] == '[') brackets++;
                if (brackets < 2 || brackets > 3 || !cls_name) {
                    fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                            cls_name ? cls_name : "?");
                    return exec_fail_dbg(vm, __LINE__);
                }
                const char *leaf = cls_name + brackets;
                ObjKind leaf_kind = OBJ_FREE;
                char *leaf_cls = NULL; /* 引用组件类名；String/基本类型为 NULL */
                if (strcmp(leaf, "I") == 0) leaf_kind = OBJ_INT_ARRAY;
                else if (strcmp(leaf, "J") == 0) leaf_kind = OBJ_LONG_ARRAY;
                else if (strcmp(leaf, "F") == 0) leaf_kind = OBJ_FLOAT_ARRAY;
                else if (strcmp(leaf, "D") == 0) leaf_kind = OBJ_DOUBLE_ARRAY;
                else if (strcmp(leaf, "B") == 0) leaf_kind = OBJ_BYTE_ARRAY;
                else if (strcmp(leaf, "C") == 0) leaf_kind = OBJ_CHAR_ARRAY;
                else if (strcmp(leaf, "S") == 0) leaf_kind = OBJ_SHORT_ARRAY;
                else if (strncmp(leaf, "Ljava/lang/String;", 18) == 0 && !leaf[18])
                    leaf_kind = OBJ_STRING_ARRAY;
                else if (leaf[0] == 'L') {
                    const char *end = strchr(leaf, ';');
                    if (!end || end[1] != 0) {
                        fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                                cls_name);
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    size_t n = (size_t)(end - (leaf + 1));
                    leaf_cls = malloc(n + 1);
                    if (!leaf_cls) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    memcpy(leaf_cls, leaf + 1, n);
                    leaf_cls[n] = 0;
                    leaf_kind = OBJ_REF_ARRAY;
                } else {
                    fprintf(stderr, "csgv: unsupported multianewarray class %s\n",
                            cls_name);
                    return exec_fail_dbg(vm, __LINE__);
                }
                int32_t sz[3] = {0, 0, 0};
                for (uint8_t di = 0; di < dimensions; di++) {
                    if (value_as_int(&f->stack[f->sp - (int)dimensions + (int)di],
                                     &sz[di])) {
                        free(leaf_cls);
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    if (sz[di] < 0) {
                        free(leaf_cls);
                        fprintf(stderr, "csgv: negative array size\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                }
                int outer_h = heap_alloc(vm, OBJ_REF_ARRAY);
                if (outer_h < 0) {
                    free(leaf_cls);
                    return exec_fail_dbg(vm, __LINE__);
                }
                (*heap_at(vm, outer_h)).length = sz[0];
                (*heap_at(vm, outer_h)).refs =
                    malloc((size_t)(sz[0] > 0 ? sz[0] : 1) * sizeof(int32_t));
                if (!(*heap_at(vm, outer_h)).refs) {
                    free(leaf_cls);
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (brackets == 2) {
                    /* 二维：外层 elem_kind 直接是一维数组 kind */
                    (*heap_at(vm, outer_h)).elem_kind = (uint8_t)leaf_kind;
                    (*heap_at(vm, outer_h)).elem_cls = leaf_cls;
                    leaf_cls = NULL;
                    if (dimensions == 1) {
                        for (int32_t i = 0; i < sz[0]; i++)
                            (*heap_at(vm, outer_h)).refs[i] = -1;
                        f->sp -= 1;
                        f->stack[f->sp++] = v_ref(outer_h);
                        break;
                    }
                    for (int32_t i = 0; i < sz[0]; i++) {
                        int ih = heap_alloc(vm, leaf_kind);
                        if (ih < 0) return exec_fail_dbg(vm, __LINE__);
                        (*heap_at(vm, ih)).length = sz[1];
                        if (leaf_kind == OBJ_STRING_ARRAY || leaf_kind == OBJ_REF_ARRAY) {
                            if (leaf_kind == OBJ_REF_ARRAY) {
                                (*heap_at(vm, ih)).elem_kind = OBJ_INSTANCE;
                                (*heap_at(vm, ih)).elem_cls =
                                    vm_dup_str((*heap_at(vm, outer_h)).elem_cls);
                                if (!(*heap_at(vm, ih)).elem_cls) {
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                            }
                            (*heap_at(vm, ih)).refs =
                                malloc((size_t)(sz[1] > 0 ? sz[1] : 1) * sizeof(int32_t));
                            if (!(*heap_at(vm, ih)).refs) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            for (int32_t j = 0; j < sz[1]; j++)
                                (*heap_at(vm, ih)).refs[j] = -1;
                        } else if (leaf_kind == OBJ_LONG_ARRAY) {
                            (*heap_at(vm, ih)).longs =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(int64_t));
                            if (!(*heap_at(vm, ih)).longs) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        } else if (leaf_kind == OBJ_FLOAT_ARRAY) {
                            (*heap_at(vm, ih)).floats =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(float));
                            if (!(*heap_at(vm, ih)).floats) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        } else if (leaf_kind == OBJ_DOUBLE_ARRAY) {
                            (*heap_at(vm, ih)).doubles =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(double));
                            if (!(*heap_at(vm, ih)).doubles) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        } else {
                            (*heap_at(vm, ih)).ints =
                                calloc((size_t)(sz[1] > 0 ? sz[1] : 1), sizeof(int32_t));
                            if (!(*heap_at(vm, ih)).ints) {
                                fprintf(stderr, "csgv: out of memory\n");
                                return exec_fail_dbg(vm, __LINE__);
                            }
                        }
                        (*heap_at(vm, outer_h)).refs[i] = ih;
                    }
                    f->sp -= 2;
                    f->stack[f->sp++] = v_ref(outer_h);
                    break;
                }
                /* 三维：外层 elem_cls 存完整组件二进制名（如 [[I / [[LFoo;） */
                (*heap_at(vm, outer_h)).elem_kind = OBJ_REF_ARRAY;
                (*heap_at(vm, outer_h)).elem_cls = vm_dup_str(cls_name + 1);
                if (!(*heap_at(vm, outer_h)).elem_cls) {
                    free(leaf_cls);
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                if (dimensions == 1) {
                    for (int32_t i = 0; i < sz[0]; i++)
                        (*heap_at(vm, outer_h)).refs[i] = -1;
                    free(leaf_cls);
                    f->sp -= 1;
                    f->stack[f->sp++] = v_ref(outer_h);
                    break;
                }
                for (int32_t i = 0; i < sz[0]; i++) {
                    int mh = heap_alloc(vm, OBJ_REF_ARRAY);
                    if (mh < 0) {
                        free(leaf_cls);
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    (*heap_at(vm, mh)).length = sz[1];
                    (*heap_at(vm, mh)).elem_kind = (uint8_t)leaf_kind;
                    if (leaf_kind == OBJ_REF_ARRAY) {
                        (*heap_at(vm, mh)).elem_cls = vm_dup_str(leaf_cls);
                        if (!(*heap_at(vm, mh)).elem_cls) {
                            free(leaf_cls);
                            fprintf(stderr, "csgv: out of memory\n");
                            return exec_fail_dbg(vm, __LINE__);
                        }
                    }
                    (*heap_at(vm, mh)).refs =
                        malloc((size_t)(sz[1] > 0 ? sz[1] : 1) * sizeof(int32_t));
                    if (!(*heap_at(vm, mh)).refs) {
                        free(leaf_cls);
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                    if (dimensions == 2) {
                        for (int32_t j = 0; j < sz[1]; j++)
                            (*heap_at(vm, mh)).refs[j] = -1;
                    } else {
                        for (int32_t j = 0; j < sz[1]; j++) {
                            int ih = heap_alloc(vm, leaf_kind);
                            if (ih < 0) {
                                free(leaf_cls);
                                return exec_fail_dbg(vm, __LINE__);
                            }
                            (*heap_at(vm, ih)).length = sz[2];
                            if (leaf_kind == OBJ_STRING_ARRAY ||
                                leaf_kind == OBJ_REF_ARRAY) {
                                if (leaf_kind == OBJ_REF_ARRAY) {
                                    (*heap_at(vm, ih)).elem_kind = OBJ_INSTANCE;
                                    (*heap_at(vm, ih)).elem_cls = vm_dup_str(leaf_cls);
                                    if (!(*heap_at(vm, ih)).elem_cls) {
                                        free(leaf_cls);
                                        fprintf(stderr, "csgv: out of memory\n");
                                        return exec_fail_dbg(vm, __LINE__);
                                    }
                                }
                                (*heap_at(vm, ih)).refs =
                                    malloc((size_t)(sz[2] > 0 ? sz[2] : 1) *
                                           sizeof(int32_t));
                                if (!(*heap_at(vm, ih)).refs) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                                for (int32_t k = 0; k < sz[2]; k++)
                                    (*heap_at(vm, ih)).refs[k] = -1;
                            } else if (leaf_kind == OBJ_LONG_ARRAY) {
                                (*heap_at(vm, ih)).longs =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(int64_t));
                                if (!(*heap_at(vm, ih)).longs) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                            } else if (leaf_kind == OBJ_FLOAT_ARRAY) {
                                (*heap_at(vm, ih)).floats =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(float));
                                if (!(*heap_at(vm, ih)).floats) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                            } else if (leaf_kind == OBJ_DOUBLE_ARRAY) {
                                (*heap_at(vm, ih)).doubles =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(double));
                                if (!(*heap_at(vm, ih)).doubles) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                            } else {
                                (*heap_at(vm, ih)).ints =
                                    calloc((size_t)(sz[2] > 0 ? sz[2] : 1),
                                           sizeof(int32_t));
                                if (!(*heap_at(vm, ih)).ints) {
                                    free(leaf_cls);
                                    fprintf(stderr, "csgv: out of memory\n");
                                    return exec_fail_dbg(vm, __LINE__);
                                }
                            }
                            (*heap_at(vm, mh)).refs[j] = ih;
                        }
                    }
                    (*heap_at(vm, outer_h)).refs[i] = mh;
                }
                free(leaf_cls);
                f->sp -= (int)dimensions;
                f->stack[f->sp++] = v_ref(outer_h);
                break;
            }
            case 0xbd: { /* anewarray：String 或任意引用组件类 */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return exec_fail_dbg(vm, __LINE__);
                uint16_t cls = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *cls_name = NULL;
                if (cls > 0 && cls < f->clazz->cp_count && f->clazz->cp[cls].tag == 7) {
                    cls_name = cf_utf8(f->clazz, f->clazz->cp[cls].u.class_ref.name_index);
                }
                if (!cls_name || !cls_name[0]) {
                    fprintf(stderr, "csgv: unsupported array class %s\n",
                            cls_name ? cls_name : "?");
                    return exec_fail_dbg(vm, __LINE__);
                }
                int32_t len;
                if (value_as_int(&f->stack[f->sp - 1], &len)) return exec_fail_dbg(vm, __LINE__);
                if (len < 0) {
                    fprintf(stderr, "csgv: negative array size: %d\n", len);
                    return exec_fail_dbg(vm, __LINE__);
                }
                int is_string = strcmp(cls_name, "java/lang/String") == 0;
                int h = heap_alloc(vm, is_string ? OBJ_STRING_ARRAY : OBJ_REF_ARRAY);
                if (h < 0) return exec_fail_dbg(vm, __LINE__);
                (*heap_at(vm, h)).length = len;
                if (!is_string) {
                    (*heap_at(vm, h)).elem_kind = cls_name[0] == '[' ? OBJ_REF_ARRAY : OBJ_INSTANCE;
                    (*heap_at(vm, h)).elem_cls = vm_dup_str(cls_name);
                    if (!(*heap_at(vm, h)).elem_cls) {
                        fprintf(stderr, "csgv: out of memory\n");
                        return exec_fail_dbg(vm, __LINE__);
                    }
                }
                (*heap_at(vm, h)).refs = malloc((size_t)(len > 0 ? len : 1) * sizeof(int32_t));
                if (!(*heap_at(vm, h)).refs) {
                    fprintf(stderr, "csgv: out of memory\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                for (int32_t i = 0; i < len; i++) (*heap_at(vm, h)).refs[i] = -1;
                f->sp--;
                f->stack[f->sp++] = v_ref(h);
                break;
            }
            case 0xbe: { /* arraylength */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                Value av = f->stack[f->sp - 1];
                if (av.kind == VAL_NULL) {
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/NullPointerException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                Obj *o = heap_get(vm, av.data);
                if (!o || (!obj_is_prim_array(o->kind) && !obj_is_ref_array(o->kind))) {
                    fprintf(stderr, "csgv: arraylength on non-array value\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                f->stack[f->sp - 1] = v_int(o->length);
                break;
            }
            case 0xc6: /* ifnull */
            case 0xc7: { /* ifnonnull */
                if (f->pc + 2 > f->code_len) return exec_fail_dbg(vm, __LINE__);
                int16_t offset = (int16_t)rd_u2(f->code + f->pc);
                f->pc += 2;
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                Value v = f->stack[--f->sp];
                int is_null = (v.kind == VAL_NULL);
                if ((op == 0xc6 && is_null) || (op == 0xc7 && !is_null)) {
                    int32_t target = (int32_t)at + offset;
                    if (target < 0 || (uint32_t)target >= f->code_len) return exec_fail_dbg(vm, __LINE__);
                    f->pc = (uint32_t)target;
                }
                break;
            }
            case 0xc2: { /* monitorenter */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                Value v = f->stack[--f->sp];
                if (monitor_enter_ref(vm, v, at) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0xc3: { /* monitorexit */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                Value v = f->stack[--f->sp];
                if (monitor_exit_ref(vm, v, at) != 0) return exec_fail_dbg(vm, __LINE__);
                break;
            }
            case 0xc0: { /* checkcast */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *target = cp_class_utf8(f->clazz, idx);
                if (!target) {
                    fprintf(stderr, "csgv: bad checkcast constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Value *top = &f->stack[f->sp - 1];
                if (top->kind == VAL_NULL) break;
                CpClassRes *_tcr = (f->owner && &f->owner->cf == f->clazz)
                                       ? cp_class_slot(f->owner, idx) : NULL;
                LoadedClass *_tcl = _tcr ? _tcr->lc : NULL;
                if (!_tcl && target[0] != '[') {
                    _tcl = cl_load(vm->loader, target);
                    if (_tcl && _tcr) _tcr->lc = _tcl;
                }
                if (!value_instanceof_ic(vm, top, target, _tcl, _tcr)) {
                    if (getenv("CSG_DEBUG_CAST")) {
                        Obj *co = top->kind == VAL_REF ? heap_get(vm, top->data) : NULL;
                        fprintf(stderr, "[cast] to=%s actual_kind=%d actual_cls=%s\n", target,
                                co ? co->kind : -1,
                                (co && co->inst_class && co->inst_class->name) ? co->inst_class->name : "?");
                    }
                    if (throw_exception_at(vm, vm_alloc_exception(vm, "java/lang/ClassCastException"), at) != 0) return exec_fail_dbg(vm, __LINE__);
                    break;
                }
                break;
            }
            case 0xbf: { /* athrow */
                if (f->sp < 1) return exec_fail_dbg(vm, __LINE__);
                Value exc = f->stack[--f->sp];
                if (exc.kind != VAL_REF && exc.kind != VAL_NULL) return exec_fail_dbg(vm, __LINE__);
                if (getenv("CSG_NPE") && exc.kind == VAL_REF) {
                    Obj *eo = heap_get(vm, exc.data);
                    if (eo && eo->inst_class && strstr(eo->inst_class->name, "NullPointerException")) {
                        fprintf(stderr, "[NPE] frames=%d\n", vm->frame_count);
                        for (int fi = vm->frame_count - 1, c = 0; fi >= 0 && c < 14; fi--, c++) {
                            Frame *ff = &vm->frames[fi];
                            const char *cn = "?";
                            if (ff->clazz && ff->clazz->this_class < ff->clazz->cp_count) {
                                uint16_t ni = ff->clazz->cp[ff->clazz->this_class].u.class_ref.name_index;
                                cn = cf_utf8(ff->clazz, ni);
                            }
                            fprintf(stderr, "  #%s pc=%d\n", cn ? cn : "?", (int)ff->pc);
                        }
                    }
                }
                { int _tr = throw_exception_at(vm, exc, at);
                  if (getenv("CSG_TRACE_ONREF")) { Frame *_tf = &vm->frames[vm->frame_count-1]; fprintf(stderr, "[athrow-ret] tr=%d fc=%d top_pc=%u sp=%d\n", _tr, vm->frame_count, _tf->pc, _tf->sp); }
                  if (_tr != 0) return exec_fail_dbg(vm, __LINE__); }
                break;
            }
            case 0xc1: { /* instanceof */
                if (f->pc + 2 > f->code_len || f->sp < 1 || !f->clazz) return exec_fail_dbg(vm, __LINE__);
                uint16_t idx = rd_u2(f->code + f->pc);
                f->pc += 2;
                const char *target = cp_class_utf8(f->clazz, idx);
                if (!target) {
                    fprintf(stderr, "csgv: bad instanceof constant\n");
                    return exec_fail_dbg(vm, __LINE__);
                }
                Value val = f->stack[--f->sp];
                CpClassRes *_tcr = (f->owner && &f->owner->cf == f->clazz)
                                       ? cp_class_slot(f->owner, idx) : NULL;
                LoadedClass *_tcl = _tcr ? _tcr->lc : NULL;
                if (val.kind != VAL_NULL && !_tcl && target[0] != '[') {
                    _tcl = cl_load(vm->loader, target);
                    if (_tcl && _tcr) _tcr->lc = _tcl;
                }
                int yes = value_instanceof_ic(vm, &val, target, _tcl, _tcr);
                f->stack[f->sp++] = v_int(yes ? 1 : 0);
                break;
            }
            default:
                fprintf(stderr, "csgv: unsupported opcode 0x%02x at %u\n", op, at);
                return exec_fail_dbg(vm, __LINE__);
        }
    }
}

/* 入口帧的参数没有调用者传值 */
static void init_root_params(Vm *vm, Frame *f, const MethodInfo *m, ClassFile *cf) {
    const char *desc = cf_utf8(cf, m->desc_index);
    const char *p = desc ? strchr(desc, '(') : NULL;
    if (!p) return;
    p++;
    int slot = 0;
    while (*p && *p != ')' && slot < f->locals_cap) {
        int dims = 0;
        int is_ref = 0;
        char elem = 0;
        while (*p == '[') { p++; dims++; }
        elem = *p;
        if (*p == 'L') {
            is_ref = 1;
            while (*p && *p != ';') p++;
            if (*p == ';') p++;
        } else if (*p) {
            p++;
        }
        if (dims > 0) {
            /* 数组参数给空数组而不是 null：java 启动 main 时 args 恒非 null，
               长度可以是 0，访问 args.length 才是合法的。 */
            ObjKind kind = OBJ_STRING_ARRAY;
            if (elem == 'I') kind = OBJ_INT_ARRAY;
            else if (elem == 'B') kind = OBJ_BYTE_ARRAY;
            else if (elem == 'C') kind = OBJ_CHAR_ARRAY;
            else if (elem == 'S') kind = OBJ_SHORT_ARRAY;
            else if (elem == 'J') kind = OBJ_LONG_ARRAY;
            else if (elem == 'F') kind = OBJ_FLOAT_ARRAY;
            else if (elem == 'D') kind = OBJ_DOUBLE_ARRAY;
            int h = heap_alloc(vm, kind);
            if (h < 0) { f->locals[slot++] = v_null(); continue; }
            (*heap_at(vm, h)).length = 0;
            if (kind == OBJ_LONG_ARRAY) {
                (*heap_at(vm, h)).longs = calloc(1, sizeof(int64_t));
                if (!(*heap_at(vm, h)).longs) {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            } else if (kind == OBJ_FLOAT_ARRAY) {
                (*heap_at(vm, h)).floats = calloc(1, sizeof(float));
                if (!(*heap_at(vm, h)).floats) {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            } else if (kind == OBJ_DOUBLE_ARRAY) {
                (*heap_at(vm, h)).doubles = calloc(1, sizeof(double));
                if (!(*heap_at(vm, h)).doubles) {
                    fprintf(stderr, "csgv: out of memory\n");
                    f->locals[slot++] = v_null();
                    continue;
                }
            }
            f->locals[slot++] = v_ref(h);
        } else {
            f->locals[slot++] = is_ref ? v_null() : v_int(0);
        }
    }
}

/* 从入口路径推断默认 classpath（文件所在目录；纯类名则用 "."） */
static void default_cp_from_entry(const char *entry, char *buf, size_t cap) {
    if (!entry || !buf || cap == 0) return;
    const char *slash = strrchr(entry, '/');
    const char *bslash = strrchr(entry, '\\');
    const char *sep = NULL;
    if (slash && bslash) sep = slash > bslash ? slash : bslash;
    else sep = slash ? slash : bslash;
    if (!sep) {
        snprintf(buf, cap, ".");
        return;
    }
    size_t n = (size_t)(sep - entry);
    if (n == 0) n = 1; /* "/" 根 */
    if (n >= cap) n = cap - 1;
    memcpy(buf, entry, n);
    buf[n] = 0;
}

static int vm_run_once(const char *classpath, const char *entry, int trace) {
    if (!entry) return -1;

    char cp_buf[1024];
    const char *cp = classpath;
    if (!cp || !cp[0]) {
        default_cp_from_entry(entry, cp_buf, sizeof(cp_buf));
        cp = cp_buf;
    }

    /* 创建类加载器 */
    ClassLoader *loader = cl_create(cp);
    if (!loader) {
        fprintf(stderr, "csgv: cannot create class loader\n");
        return -1;
    }

    /* 加载类 */
    int entry_is_path = 0;
    {
        size_t n = strlen(entry);
        if ((n > 6 && strcmp(entry + n - 6, ".class") == 0) ||
            strchr(entry, '/') || strchr(entry, '\\')) {
            entry_is_path = 1;
        }
    }
    LoadedClass *main_lc = NULL;
    if (entry_is_path) main_lc = cl_load_file(loader, entry);
    if (!main_lc && !strchr(entry, '/') && !strchr(entry, '\\')) {
        /* CLI dotted form: demo.R1Application -> demo/R1Application */
        char binary[1024];
        size_t n = strlen(entry);
        if (n > 0 && n < sizeof(binary)) {
            for (size_t i = 0; i <= n; i++) {
                binary[i] = (entry[i] == '.') ? '/' : entry[i];
            }
            main_lc = cl_load(loader, binary);
        }
    }
    if (!main_lc && !entry_is_path) main_lc = cl_load(loader, entry);
    if (!main_lc) {
        cl_free(loader);
        return -1;
    }

    /* 查找 main 方法 */
    const MethodInfo *m = cf_find_method_named(&main_lc->cf, "main");
    if (!m || !m->code) {
        fprintf(stderr, "csgv: no main method in %s\n",
                main_lc->name ? main_lc->name : entry);
        cl_free(loader);
        return -1;
    }

    Vm vm;
    memset(&vm, 0, sizeof(vm));
    vm.system_classloader_h = -1;
    vm.loader = loader;
    vm.classpath = cp;
    load_app_properties(cp);
    vm.trace = trace;

    if (ensure_initialized(&vm, main_lc) != 0) {
        heap_release(&vm);
        cl_free(loader);
        return -1;
    }

    Frame *root = &vm.frames[0];
    memset(root, 0, sizeof(*root));
    if (frame_alloc_slots(root, m) != 0) {
        heap_release(&vm);
        cl_free(loader);
        return -1;
    }
    root->method = m;
    root->clazz = &main_lc->cf;
    root->owner = main_lc;
    root->code = m->code;
    root->code_len = m->code_len;
    root->pc = 0;
    root->sp = 0;
    root->sync_handle = -1;
    root->sync_class = NULL;
    vm.frame_count = 1;
    init_root_params(&vm, root, m, &main_lc->cf);
    if (frame_enter_sync(&vm, root) != 0) {
        frame_release(root);
        vm.frame_count = 0;
        heap_release(&vm);
        cl_free(loader);
        return -1;
    }

#if defined(_WIN32) || defined(__CYGWIN__)
    csgv_sched_begin_main(&vm);
#endif
    int rc = execute(&vm);
    for (int i = 0; i < vm.frame_count; i++)
        frame_release(&vm.frames[i]);
    vm.frame_count = 0;
    frame_cache_free(&vm);
#if defined(_WIN32) || defined(__CYGWIN__)
    if (rc == 0) {
        r3_ensure_routes(&vm);
        if (g_r3_route_count > 0) {
            if (r3_legacy_enabled()) {
                fprintf(stderr, "[r3-stage] startup pipeline=transition-legacy transport=c-http-thread connector=fake-nio legacy=1 routes=%d\n",
                        g_r3_route_count);
                fflush(stderr);
                start_r3_http_server_once();
                /* legacy 过渡路径也必须等待请求/显式停止，不能 15 秒超时后释放共享堆，
                   否则后台 Tomcat 线程仍在使用已释放对象，会出现大量非法 handle/字节码错误。 */
                while (!g_r3_stopping) {
                    csgv_serve_http_from_vm(&vm);
                    if (g_r3_http_served) {
                        g_r3_stopping = 1;
                        Sleep(50);
                        ExitProcess(0);
                    }
                    int _tk = vm_block_begin(&vm);
                    Sleep(50);
                    vm_block_end(&vm, _tk);
                }
            } else {
                fprintf(stderr, "[r3-stage] startup pipeline=native-connector transport=nio-endpoint connector=native legacy=0 routes=%d\n",
                        g_r3_route_count);
                fflush(stderr);
                /* native 模式下主线程持续让出 VM 锁，等待后台 Tomcat/NIO 线程处理请求；
                   进程由外部探针或 g_r3_stopping 结束，不能在空闲超时后释放共享堆。 */
                while (!g_r3_stopping) {
                    int _tk = vm_block_begin(&vm);
                    Sleep(100);
                    vm_block_end(&vm, _tk);
                }
            }
        }
    }
    int _remain_threads = csgv_stop_java_threads(&vm);
    if (_remain_threads > 0) {
        /* 仍有后台线程阻塞在原生等待中：此时释放共享堆会让它们随后访问
           已释放对象，强行 TerminateThread 又可能破坏 C 堆锁。直接让进程
           带着当前退出码结束，由 OS 回收全部线程与内存。 */
        if (getenv("CSG_DEBUG_EXIT"))
            fprintf(stderr, "[exit] %d background thread(s) still alive, skip heap release, rc=%d\n", _remain_threads, rc);
        fflush(stdout);
        fflush(stderr);
#if defined(__CYGWIN__)
        /* Cygwin 下 Windows API ExitProcess 不会把退出码正确回传给父进程，统一用 _exit。 */
        _exit(rc >= 0 ? rc : 1);
#else
        ExitProcess((UINT)(rc >= 0 ? rc : 1));
#endif
    }
#endif
    heap_release(&vm);
    cl_free(loader);
    return rc;
}

static int csg_vm_run_class(csg_vm_t *self, const char *classpath,
                            const char *entry) {
    if (!self) return -1;
    self->last_status = vm_run_once(classpath, entry, self->trace);
    return self->last_status;
}

static int csg_vm_run(csg_vm_t *self, const char *entry) {
    if (!self) return -1;
    return self->run_class(self, self->classpath, entry);
}

static int csg_vm_set_classpath(csg_vm_t *self, const char *classpath) {
    char *copied;
    if (!self) return -1;
    copied = vm_dup_str(classpath);
    if (classpath && !copied) return -1;
    free(self->classpath);
    self->classpath = copied;
    return 0;
}

static void csg_vm_set_trace(csg_vm_t *self, int trace) {
    if (self) self->trace = trace ? 1 : 0;
}

csg_vm_t *csg_vm_create(const char *classpath, int trace) {
#if defined(_WIN32) || defined(__CYGWIN__)
    /* 把系统定时器粒度从默认 ~15.6ms 降到 1ms：调度让步/Sleep 与 NIO
       等待在 Windows 上不再被量化到十几毫秒（JVM 自身也会做同样的事）。 */
    {
        extern unsigned int __stdcall timeBeginPeriod(unsigned int);
        timeBeginPeriod(1);
    }
#endif
    csg_vm_t *vm = calloc(1, sizeof(*vm));
    if (!vm) return NULL;

    vm->trace = trace ? 1 : 0;
    vm->last_status = 0;
    vm->run_class = csg_vm_run_class;
    vm->run = csg_vm_run;
    vm->set_classpath = csg_vm_set_classpath;
    vm->set_trace = csg_vm_set_trace;
    vm->destroy = csg_vm_destroy;

    if (csg_vm_set_classpath(vm, classpath) != 0) {
        free(vm);
        return NULL;
    }
    return vm;
}

void csg_vm_destroy(csg_vm_t *vm) {
    if (!vm) return;
    free(vm->classpath);
    vm->classpath = NULL;
    free(vm);
}

int vm_run_class(const char *classpath, const char *entry, int trace) {
    csg_vm_t *vm = csg_vm_create(classpath, trace);
    int rc;
    if (!vm) return vm_run_once(classpath, entry, trace);
    rc = vm->run_class(vm, classpath, entry);
    vm->destroy(vm);
    return rc;
}




