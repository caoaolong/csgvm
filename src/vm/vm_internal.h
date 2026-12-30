#ifndef VM_INTERNAL_H
#define VM_INTERNAL_H

#include "vm.h"
#include "classfile.h"
#include "csg.h"
#include "loader.h"
#include "classpath.h"
#include "prof.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#if defined(__GNUC__) || defined(__clang__)
#define CSG_FORCE_INLINE __attribute__((always_inline)) inline
#else
#define CSG_FORCE_INLINE inline
#endif
#include <dirent.h>
#include <sys/stat.h>
#if defined(_WIN32) || defined(__CYGWIN__)
#include <winsock2.h>
#include <windows.h>
#if defined(__CYGWIN__)
#include <unistd.h>
#endif
#endif
#if !defined(_WIN32)
#include <sys/mman.h>
#endif

char *csg_getenv_cached(const char *name);
/* 调试开关散布在解释器热路径上：字面量键按调用点缓存，命中后只剩一次分支；
   "" name "" 强制键为字符串字面量，动态键须直接调用 csg_getenv_cached。 */
#define getenv(name) (__extension__({                                          \
    static char *_csg_env_v;                                                   \
    static volatile int _csg_env_ready;                                        \
    if (__builtin_expect(!_csg_env_ready, 0)) {                                \
        _csg_env_v = csg_getenv_cached("" name "");                            \
        __atomic_store_n(&_csg_env_ready, 1, __ATOMIC_RELEASE);                \
    }                                                                          \
    _csg_env_v;                                                                \
}))

#define FRAME_CAP 512
#define HEAP_BLOCK_SIZE 65536

typedef struct VmArenaChunk {
    struct VmArenaChunk *next;
    size_t used;
    size_t cap;
    uint64_t data[];
} VmArenaChunk;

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

static inline Value v_int(int32_t x) {
    Value v;
    v.kind = VAL_INT;
    v.data = x;
    return v;
}

static inline Value v_long(int64_t x) {
    Value v;
    v.kind = VAL_LONG;
    v.ldata = x;
    return v;
}

static inline Value v_float(float x) {
    Value v;
    v.kind = VAL_FLOAT;
    v.fdata = x;
    return v;
}

static inline Value v_double(double x) {
    Value v;
    v.kind = VAL_DOUBLE;
    v.ddata = x;
    return v;
}

static inline Value v_top(void) {
    Value v;
    v.kind = VAL_TOP;
    v.data = 0;
    return v;
}

static inline Value v_ref(int32_t handle) {
    Value v;
    v.kind = VAL_REF;
    v.data = handle;
    return v;
}

static inline Value v_null(void) {
    Value v;
    v.kind = VAL_NULL;
    v.data = 0;
    return v;
}

static CSG_FORCE_INLINE void value_copy_n(Value *dst, const Value *src, int n) {
    for (int i = 0; i < n; i++) dst[i] = src[i];
}

static CSG_FORCE_INLINE void value_zero_n(Value *dst, int n) {
    if (n <= 0) return;
    if (n > 16) {
        memset(dst, 0, (size_t)n * sizeof(Value));
        return;
    }
    uint64_t *p = (uint64_t *)dst;
    switch (n) {
        case 16: p[31] = 0; p[30] = 0; /* fallthrough */
        case 15: p[29] = 0; p[28] = 0; /* fallthrough */
        case 14: p[27] = 0; p[26] = 0; /* fallthrough */
        case 13: p[25] = 0; p[24] = 0; /* fallthrough */
        case 12: p[23] = 0; p[22] = 0; /* fallthrough */
        case 11: p[21] = 0; p[20] = 0; /* fallthrough */
        case 10: p[19] = 0; p[18] = 0; /* fallthrough */
        case 9:  p[17] = 0; p[16] = 0; /* fallthrough */
        case 8:  p[15] = 0; p[14] = 0; /* fallthrough */
        case 7:  p[13] = 0; p[12] = 0; /* fallthrough */
        case 6:  p[11] = 0; p[10] = 0; /* fallthrough */
        case 5:  p[9] = 0;  p[8] = 0;  /* fallthrough */
        case 4:  p[7] = 0;  p[6] = 0;  /* fallthrough */
        case 3:  p[5] = 0;  p[4] = 0;  /* fallthrough */
        case 2:  p[3] = 0;  p[2] = 0;  /* fallthrough */
        case 1:  p[1] = 0;  p[0] = 0;  break;
        default: break;
    }
}

static CSG_FORCE_INLINE void clvalue_copy_n(ClValue *dst, const ClValue *src, int n) {
    for (int i = 0; i < n; i++) dst[i] = src[i];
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
    int pooled;                /* 槽位来自按调用深度复用的 frame_depth，pop 时不得 free */
} Frame;

typedef struct FrameDepthSlots {
    Value *locals;
    Value *stack;
    int locals_cap;
    int stack_cap;
} FrameDepthSlots;

static inline int push_long(Frame *f, int64_t x) {
    if (f->sp + 2 > f->stack_cap) return -1;
    f->stack[f->sp++] = v_long(x);
    f->stack[f->sp++] = v_top();
    return 0;
}

static inline int pop_long(Frame *f, int64_t *out) {
    if (f->sp < 2) return -1;
    Value top = f->stack[--f->sp];
    Value v = f->stack[--f->sp];
    if (top.kind != VAL_TOP || v.kind != VAL_LONG) return -1;
    if (out) *out = v.ldata;
    return 0;
}

static inline int store_long_local(Frame *f, int slot, int64_t x) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    f->locals[slot] = v_long(x);
    f->locals[slot + 1] = v_top();
    return 0;
}

static inline int load_long_local(Frame *f, int slot) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    if (f->locals[slot].kind != VAL_LONG) return -1;
    return push_long(f, f->locals[slot].ldata);
}

static inline int push_double(Frame *f, double x) {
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

static inline int pop_double(Frame *f, double *out) {
    if (f->sp < 2) return -1;
    Value top = f->stack[--f->sp];
    Value v = f->stack[--f->sp];
    if (top.kind != VAL_TOP || v.kind != VAL_DOUBLE) return -1;
    if (out) *out = v.ddata;
    return 0;
}

static inline int store_double_local(Frame *f, int slot, double x) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    f->locals[slot] = v_double(x);
    f->locals[slot + 1] = v_top();
    return 0;
}

static inline int load_double_local(Frame *f, int slot) {
    if (slot < 0 || slot + 1 >= f->locals_cap) return -1;
    if (f->locals[slot].kind != VAL_DOUBLE) return -1;
    return push_double(f, f->locals[slot].ddata);
}

static inline int value_as_float(const Value *v, float *out) {
    if (!v || v->kind != VAL_FLOAT) return -1;
    if (out) *out = v->fdata;
    return 0;
}

/* 教学运行时的浮点排版：常见有限值与 Java String.valueOf 对齐。
   完整的最短十进制/科学计数法选择尚未实现；非整数仍沿用 %.9g。 */
static inline int fcmp_result(float a, float b, int nan_pos) {
    if (isnan(a) || isnan(b)) return nan_pos ? 1 : -1;
    if (a > b) return 1;
    if (a < b) return -1;
    return 0;
}

static inline int dcmp_result(double a, double b, int nan_pos) {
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
    OBJ_GTYPE,            /* VM 轻量泛型反射 Type：native_aux 1=ParameterizedType 2=GenericArrayType 3=WildcardType 4=TypeVariable */
    OBJ_DIR_STREAM        /* JCE：Files.newDirectoryStream 轻量目录流/迭代器：refs=条目 Path 句柄，native_aux=游标 */
} ObjKind;

static inline int obj_is_prim_array(uint8_t kind) {
    return kind == OBJ_INT_ARRAY || kind == OBJ_BYTE_ARRAY ||
           kind == OBJ_CHAR_ARRAY || kind == OBJ_SHORT_ARRAY ||
           kind == OBJ_LONG_ARRAY || kind == OBJ_FLOAT_ARRAY ||
           kind == OBJ_DOUBLE_ARRAY;
}

static inline int obj_is_ref_array(uint8_t kind) {
    return kind == OBJ_STRING_ARRAY || kind == OBJ_REF_ARRAY;
}

typedef struct ObjAnno {
    char **keys;
    uint8_t *tags;
    int32_t *refs;
    int64_t *ints;
    double *dbls;
    int n;
} ObjAnno;

typedef struct {
    /* 热字段集中到首个 64 字节缓存行：实例 kind/inst_class/slot_count/monitor/slots、
       数组 kind/length/ints/elem_cls、字符串 kind/text/slots 均在 line0；原生句柄字段
       native_fd/native_aux/native_handle 连续放在 line1 且 heap_alloc 只触碰 line0/line1。 */
    uint8_t kind;
    uint8_t is_fake;      /* 1 表示由 alloc_fake_instance 创建的轻量占位实例 */
    uint8_t elem_kind;    /* OBJ_REF_ARRAY：子元素期望的 ObjKind（二维外层/一维引用） */
    uint8_t text_owned;   /* 位标志：1=text 为 malloc，2=元素缓冲来自 arena，4=elem_cls 来自 arena */
    uint16_t cp_index;    /* OBJ_STRING 的常量池下标，用于去重 */
#define OBJ_FLAG_TEXT_MALLOC 1u
#define OBJ_FLAG_DATA_ARENA  2u
#define OBJ_FLAG_ELEM_ARENA  4u
#define OBJ_FLAG_STR_ASCII   8u  /* 紧凑 OBJ_STRING：text 为纯 ASCII，length=字节数=UTF-16 长度 */
    int32_t length;       /* 数组长度 */
    const char *text;     /* OBJ_STRING 的文本 */
    union {
        int32_t *ints;    /* 基本类型数组元素（int/byte/char/short，窄类型按槽存扩展值） */
        int64_t *longs;   /* OBJ_LONG_ARRAY */
        float *floats;    /* OBJ_FLOAT_ARRAY */
        double *doubles;  /* OBJ_DOUBLE_ARRAY */
        int32_t *refs;    /* OBJ_STRING_ARRAY / OBJ_REF_ARRAY：句柄，-1 表示 null */
    };
    LoadedClass *inst_class; /* OBJ_INSTANCE 所属类 */
    int slot_count;
    int monitor_count;    /* synchronized 单线程可重入计数 */
    char *elem_cls;       /* 引用组件类二进制名；1D Object[]/Foo[] 或 2D Foo[][] */
    union {
        uint64_t *slots;  /* OBJ_INSTANCE 非 static 字段槽：无标签 8 字节，类型见 inst_class->inst_slot_kinds */
        ObjAnno *anno;    /* OBJ_ANNOTATION 注解属性表（按需 malloc） */
    };
    LoadedClass *owner_lc;   /* OBJ_METHOD / OBJ_CONSTRUCTOR 的声明类 */
    const char *field_desc; /* OBJ_FIELD 字段描述符 */
    int native_fd;        /* 原生资源句柄：-1 表示无（NIO SocketChannel/ServerSocketChannel 等）；
                             OBJ_STRING（紧凑串）复用该字段缓存 String.hashCode，0=未计算 */
    int native_aux;       /* J4-B：NIO 迭代器等辅助游标；紧凑 OBJ_STRING 复用为 coder(0=LATIN1,1=UTF16) */
    intptr_t native_handle; /* J4-B：真实 SOCKET 句柄（-1 表示无效） */
    void *native_ptr;     /* J4-B：NIO Selector / SelectionKey 原生状态 */
    uint64_t inline_slots[4]; /* 小对象（<=4 槽）随对象头同一次分配，由 slots 指向此处 */
} Obj;

/* ===== 无标签 8 字节实例字段槽 =====
 * 槽位类型唯一由 LoadedClass.inst_slot_kinds[slot] 决定；引用槽存 handle+1，0 表示 null，
 * 从而无需每槽保存 16 字节 (kind,payload)。 */
#define INST_SLOT_NULL_REF 0xFFFFFFFFu
static CSG_FORCE_INLINE uint64_t inst_slot_ref_bits(int handle) {
    return handle < 0 ? (uint64_t)INST_SLOT_NULL_REF : (uint64_t)(uint32_t)handle;
}
static CSG_FORCE_INLINE int inst_slot_ref_handle(uint64_t bits) {
    uint32_t h = (uint32_t)bits;
    return (h == INST_SLOT_NULL_REF) ? -1 : (int)h;
}
static CSG_FORCE_INLINE uint8_t inst_slot_kind(const Obj *o, int si) {
    if (!o || !o->inst_class || !o->inst_class->inst_slot_kinds ||
        si < 0 || si >= o->slot_count) return VAL_TOP;
    return o->inst_class->inst_slot_kinds[si];
}
static CSG_FORCE_INLINE Value inst_slot_load(const Obj *o, int si) {
    Value v;
    uint8_t k = inst_slot_kind(o, si);
    uint64_t bits = (o && o->slots && si >= 0 && si < o->slot_count) ? o->slots[si] : 0u;
    v.kind = k;
    v.ldata = 0;
    if (k == VAL_LONG) v.ldata = (int64_t)bits;
    else if (k == VAL_DOUBLE) { double d; memcpy(&d, &bits, 8); v.ddata = d; }
    else if (k == VAL_FLOAT) { float f; uint32_t lo = (uint32_t)bits; memcpy(&f, &lo, 4); v.fdata = f; }
    else if (k == VAL_REF) {
        int h = inst_slot_ref_handle(bits);
        if (h < 0) { v.kind = VAL_NULL; v.data = 0; }
        else v.data = h;
    } else if (k == VAL_INT) v.data = (int32_t)(uint32_t)bits;
    else if (k == VAL_TOP) v.kind = VAL_TOP;
    return v;
}
static CSG_FORCE_INLINE void inst_slot_store(Obj *o, int si, const Value *v) {
    if (!o || !o->slots || si < 0 || si >= o->slot_count) return;
    uint64_t bits = 0;
    if (!v) { o->slots[si] = 0; return; }
    if (v->kind == VAL_LONG) bits = (uint64_t)v->ldata;
    else if (v->kind == VAL_DOUBLE) { double d = v->ddata; memcpy(&bits, &d, 8); }
    else if (v->kind == VAL_FLOAT) { float f = v->fdata; uint32_t lo = 0; memcpy(&lo, &f, 4); bits = lo; }
    else if (v->kind == VAL_REF) bits = inst_slot_ref_bits(v->data);
    else if (v->kind == VAL_NULL) bits = (uint64_t)INST_SLOT_NULL_REF;
    else if (v->kind == VAL_INT) bits = (uint64_t)(uint32_t)v->data;
    o->slots[si] = bits;
}
static CSG_FORCE_INLINE int32_t inst_slot_int(const Obj *o, int si) {
    return (o && o->slots && si >= 0 && si < o->slot_count) ? (int32_t)(uint32_t)o->slots[si] : 0;
}
static CSG_FORCE_INLINE int inst_slot_ref(const Obj *o, int si) {
    return (o && o->slots && si >= 0 && si < o->slot_count) ? inst_slot_ref_handle(o->slots[si]) : -1;
}
static CSG_FORCE_INLINE void inst_slot_set_int(Obj *o, int si, int32_t x) {
    if (o && o->slots && si >= 0 && si < o->slot_count) o->slots[si] = (uint64_t)(uint32_t)x;
}
static CSG_FORCE_INLINE void inst_slot_set_ref(Obj *o, int si, int h) {
    if (o && o->slots && si >= 0 && si < o->slot_count) o->slots[si] = inst_slot_ref_bits(h);
}
static CSG_FORCE_INLINE void inst_slot_set_long(Obj *o, int si, int64_t x) {
    if (o && o->slots && si >= 0 && si < o->slot_count) o->slots[si] = (uint64_t)x;
}
static CSG_FORCE_INLINE void inst_slot_set_double(Obj *o, int si, double d) {
    if (o && o->slots && si >= 0 && si < o->slot_count) { uint64_t b; memcpy(&b, &d, 8); o->slots[si] = b; }
}
static CSG_FORCE_INLINE void inst_slot_set_float(Obj *o, int si, float f) {
    if (o && o->slots && si >= 0 && si < o->slot_count) { uint32_t b; memcpy(&b, &f, 4); o->slots[si] = b; }
}
enum { GT_PARAM = 1, GT_ARRAY = 2, GT_WILDCARD = 3, GT_VAR = 4 };

typedef struct {
    ClassLoader *loader;       /* 应用类加载器 */
    const char *classpath;     /* 运行期应用 classpath（仅生命周期内借用） */
    Frame frames[FRAME_CAP];   /* 调用栈 */
    int frame_count;           /* 当前有效帧数 */
    int trace;                 /* 非 0 时打印字节码执行踪迹 */
    volatile int stopping;     /* VM 退出清理阶段：通知后台 Java 线程停止 */
    int system_classloader_h;  /* 稳定的默认应用 ClassLoader Java 句柄，-1 表示尚未分配 */
    int heap_count;            /* 已分配堆对象数量（调试/统计用） */
    /* 直接引用堆：预留一段连续虚拟地址，Obj* = heap_base + handle*sizeof(Obj)，
       heap_get 不再经过块表两级查找。 */
    Obj *heap_base;
    uint32_t heap_used;        /* 已分配对象数（即下一个对象下标） */
    uint32_t heap_committed;   /* 已提交对象容量（字节数 / sizeof(Obj)） */
    uint32_t heap_reserve;     /* 预留对象容量 */
    uint32_t heap_committed_bytes; /* 已提交字节数 */
    VmArenaChunk *arena_head;  /* 实例槽位线性分配池（4MB 分块，随 VM 一次性释放） */
    int *intern_cls_tab;       /* 类对象驻留哈希表：存句柄 */
    int intern_cls_cap;
    int intern_cls_n;
    int *intern_str_tab;       /* 字符串驻留哈希表：存句柄 */
    int intern_str_cap;
    int intern_str_n;
    uint32_t cur_at;           /* 当前正在执行的字节码偏移 */
    int pending_clinit_exc;
    Value pending_exc;

    /* 按调用深度复用的帧槽位缓冲：同一深度同一时刻只有一个活跃帧，
       建帧直接复用该深度上次的 locals/stack（容量只增不减），退帧无需归还。
       多线程共享同一 vm->frames（切换时保存/恢复），故槽位缓冲必须按线程隔离：
       frame_depth 指向当前持锁线程 ts->frame_depth；调度启动前使用一次性 fallback。 */
    FrameDepthSlots *frame_depth;
    FrameDepthSlots *frame_depth_fallback;
    /* 持 VM 锁的当前 Java 线程状态。热路径直接从这里读异常序号/CSIT 深度，
       避免每次 invoke 都调用 TlsGetValue。 */
    struct CsgvThreadState *active_ts;
} Vm;

/* ===== 栈帧槽位缓存与建帧/退帧热路径（内联进 CSIT 调用辅助函数） ===== */
int frame_alloc_slots(Frame *f, const MethodInfo *m);
void frame_release(Frame *f);
void frame_leave_sync(Vm *vm, Frame *f);
int frame_enter_sync(Vm *vm, Frame *nf);

static CSG_FORCE_INLINE int frame_slot_need_round(int n) {
    if (n <= 8) return 8;
    if (n <= 16) return 16;
    if (n <= 32) return 32;
    if (n <= 64) return 64;
    if (n <= 128) return 128;
    return n;
}

static CSG_FORCE_INLINE void frame_pop(Vm *vm, Frame *f) {
    if (__builtin_expect(f->sync_class != NULL || f->sync_handle >= 0, 0))
        frame_leave_sync(vm, f);
    vm->frame_count--;
}

/* 从调用者栈弹参并建帧。has_this=1 时 locals[0]=this、参数从 1 起。
   locals/stack 取自当前调用深度 vm->frame_count 的复用缓冲，pop 时无需归还。 */
static CSG_FORCE_INLINE int frame_begin_call(Vm *vm, Frame *nf, const MethodInfo *callee,
                            LoadedClass *decl, Frame *caller, int argc,
                            int has_this, uint32_t caller_at) {
    const int locals_need = (int)callee->max_locals;
    const int stack_need = (int)callee->max_stack;
    const int need = argc + (has_this ? 1 : 0);
    int depth = vm->frame_count;
    if (__builtin_expect(depth <= 0 || depth >= FRAME_CAP, 0)) {
        nf->locals = NULL; nf->stack = NULL; nf->locals_cap = 0; nf->stack_cap = 0; nf->pooled = 0;
        return -1;
    }
    FrameDepthSlots *fds = vm->frame_depth;
    if (__builtin_expect(!fds, 0)) {
        if (!vm->frame_depth_fallback) {
            vm->frame_depth_fallback = (FrameDepthSlots *)calloc(FRAME_CAP, sizeof(FrameDepthSlots));
            if (!vm->frame_depth_fallback) {
                nf->locals = NULL; nf->stack = NULL; nf->locals_cap = 0; nf->stack_cap = 0; nf->pooled = 0;
                return -1;
            }
        }
        vm->frame_depth = vm->frame_depth_fallback;
        fds = vm->frame_depth;
    }
    FrameDepthSlots *ds = &fds[depth];
    if (__builtin_expect(ds->locals_cap < locals_need, 0)) {
        int cap = frame_slot_need_round(locals_need);
        Value *nb = (Value *)realloc(ds->locals, (size_t)cap * sizeof(Value));
        if (!nb) {
            fprintf(stderr, "csgv: out of memory allocating frame locals\n");
            nf->locals = NULL; nf->stack = NULL; nf->locals_cap = 0; nf->stack_cap = 0; nf->pooled = 0;
            return -1;
        }
        ds->locals = nb;
        ds->locals_cap = cap;
    }
    if (__builtin_expect(ds->stack_cap < stack_need, 0)) {
        int cap = frame_slot_need_round(stack_need);
        Value *nb = (Value *)realloc(ds->stack, (size_t)cap * sizeof(Value));
        if (!nb) {
            fprintf(stderr, "csgv: out of memory allocating frame stack\n");
            nf->locals = NULL; nf->stack = NULL; nf->locals_cap = 0; nf->stack_cap = 0; nf->pooled = 0;
            return -1;
        }
        ds->stack = nb;
        ds->stack_cap = cap;
    }
    nf->locals = ds->locals;
    nf->locals_cap = ds->locals_cap;
    nf->stack = ds->stack;
    nf->stack_cap = ds->stack_cap;
    nf->pooled = 1;
    if (__builtin_expect(need > nf->locals_cap, 0)) {
        fprintf(stderr, "csgv: max_locals=%d too small for %d arg slots\n",
                nf->locals_cap, need);
        nf->locals = NULL; nf->stack = NULL; nf->locals_cap = 0; nf->stack_cap = 0; nf->pooled = 0;
        return -1;
    }
    if (__builtin_expect(!caller || caller->sp < need, 0)) {
        nf->locals = NULL; nf->stack = NULL; nf->locals_cap = 0; nf->stack_cap = 0; nf->pooled = 0;
        return -1;
    }
    if (locals_need > need)
        value_zero_n(nf->locals + need, locals_need - need);
    if (need > 0) {
        value_copy_n(nf->locals, caller->stack + (caller->sp - need), need);
        caller->sp -= need;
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
    nf->is_clinit = 0;
    return 0;
}

/* ===== 常量池级解析缓存（CP resolve cache）=====
   同一个常量池项在一次运行里永远解析到同一个类/字段/方法（类只增不减，
   字段槽位在类链接后固定），因此把解析结果按 cp 下标缓存在 LoadedClass 上。
   失败/特判路径不写缓存，仍走原解释路径（语义完全不变）。
   结构体定义位于 loader.h（loader 释放时需遍历懒分配的多态 PIC）。 */

/* CsitMethod 的首字段是入口函数指针；调用点缓存直接保存它，热路径无需再解引用 csit_meta。 */
static inline void *cp_csit_entry(const MethodInfo *m) {
    if (m && m->csit_state == 1 && m->csit_meta)
        return *(void *const *)m->csit_meta;
    return NULL;
}

static inline void cp_ic_set(CpMethodRes *r, LoadedClass *recv,
                             LoadedClass *decl, const MethodInfo *m) {
    r->ic_recv = recv;
    r->ic_decl = decl;
    r->ic_m = m;
    r->ic_entry = cp_csit_entry(m);
}

/* 在调用点内联缓存中按接收者实际类查找已选中的实现（命中扩展项时前移至首项）。 */
static inline int cp_pic_lookup(CpMethodRes *r, const LoadedClass *recv,
                                LoadedClass **decl, const MethodInfo **m) {
    if (r->ic_recv == recv && r->ic_m) { *decl = r->ic_decl; *m = r->ic_m; return 1; }
    CpMethodPic *p = r->pic;
    if (!p) return 0;
    for (int i = 0; i < CP_PIC_EXTRA; i++) {
        if (p->recv[i] == recv && p->m[i]) {
            LoadedClass *hr = p->recv[i], *hd = p->decl[i];
            const MethodInfo *hm = p->m[i];
            void *he = p->entry[i];
            p->recv[i] = r->ic_recv; p->decl[i] = r->ic_decl; p->m[i] = r->ic_m; p->entry[i] = r->ic_entry;
            r->ic_recv = hr; r->ic_decl = hd; r->ic_m = hm; r->ic_entry = he;
            *decl = hd; *m = hm;
            return 1;
        }
    }
    return 0;
}

/* 记录一次慢路径选中的实现：已存在则更新，否则写入空位，满了按轮转替换扩展项。 */
static inline void cp_pic_record(CpMethodRes *r, LoadedClass *recv,
                                 LoadedClass *decl, const MethodInfo *m) {
    if (!r->ic_recv || r->ic_recv == recv) {
        cp_ic_set(r, recv, decl, m);
        return;
    }
    CpMethodPic *p = r->pic;
    if (!p) {
        p = (CpMethodPic *)calloc(1, sizeof(*p));
        if (!p) return;
        r->pic = p;
    }
    for (int i = 0; i < CP_PIC_EXTRA; i++) {
        if (p->recv[i] == recv || !p->recv[i]) {
            p->recv[i] = recv; p->decl[i] = decl; p->m[i] = m; p->entry[i] = cp_csit_entry(m);
            return;
        }
    }
    int k = p->next++ % CP_PIC_EXTRA;
    p->recv[k] = recv; p->decl[k] = decl; p->m[k] = m; p->entry[k] = cp_csit_entry(m);
}

int cp_res_ensure(LoadedClass *lc, uint32_t need);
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
    /* 异常分派序号 / 最近一次处理器帧下标：按线程隔离。
       全局 VM 锁会在阻塞点被其它线程占用，若共用全局计数，别的线程分派一次异常后
       本线程恢复执行会误判“我调用的方法把异常交给了外层处理器”（invoke_method_sync 返回 2），
       从而跳过返回值压栈，紧接着 areturn 因栈空失败。 */
    unsigned long exc_dispatch_seq;
    int last_exc_handler_idx;
    int csit_depth;            /* 当前线程原生 CSIT 嵌套深度（原 emutls，改为状态字段） */
    uint32_t saved_cur_at;
    /* LockSupport.park/unpark：许可位 + 自动复位事件（持 VM 锁时惰性创建） */
    volatile LONG park_permit;
    HANDLE park_event;
    Frame frames[CSGV_THREAD_SNAP_CAP];
    FrameDepthSlots frame_depth[FRAME_CAP];
} CsgvThreadState;
#else
typedef struct CsgvThreadState { int unused; } CsgvThreadState;
#endif
static CSG_FORCE_INLINE Obj *heap_at(Vm *vm, int handle) {
    if (!vm || !vm->heap_base || (uint32_t)handle >= vm->heap_used) return NULL;
    return (Obj *)((char *)vm->heap_base + (uint64_t)(uint32_t)handle * sizeof(Obj));
}

static CSG_FORCE_INLINE Obj *heap_get(Vm *vm, int handle) {
    /* 句柄是连续对象下标：直接 base + index*sizeof(Obj) 返回 Obj*，
       不再经过块号/块内偏移两级块表。 */
    if (!vm || !vm->heap_base || (uint32_t)handle >= vm->heap_used) return NULL;
    return (Obj *)((char *)vm->heap_base + (uint64_t)(uint32_t)handle * sizeof(Obj));
}

/* S3 起字符串是 java/lang/String 的真实实例；OBJ_STRING 仅作为迁移期旧形态保留。 */
static inline int string_is_real(const Obj *o) {
    return o && o->kind == OBJ_INSTANCE && o->inst_class &&
           o->inst_class->is_string_class;
}

static inline int string_is_object(const Obj *o) {
    return o && (o->kind == OBJ_STRING || string_is_real(o));
}

static inline const char *string_text_of(const Obj *o) {
    if (!string_is_object(o)) return NULL;
    if (o->text) return o->text;
    /* 真实 java/lang/String 可能只有 value[]/coder，文本缓存尚未解码；
       返回 NULL 让调用方回退 string_text_slow，不能把“未解码”当成空串。 */
    return o->kind == OBJ_STRING ? "" : NULL;
}

static inline const char *ref_full(ClassFile *cf, uint16_t index, const char **desc_out) {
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

static inline const char *ref_name(ClassFile *cf, uint16_t index) {
    return ref_full(cf, index, NULL);
}

/* 取 Methodref/Fieldref/InterfaceMethodref 的声明类二进制名（class 常量里的 UTF-8）。 */
static inline const char *ref_owner_name(ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[index];
    if (e->tag != 9 && e->tag != 10 && e->tag != 11) return NULL;
    uint16_t ci = e->u.ref.class_index;
    if (ci == 0 || ci >= cf->cp_count) return NULL;
    CpEntry *ce = &cf->cp[ci];
    if (ce->tag != 7) return NULL;
    return cf_utf8(cf, ce->u.class_ref.name_index);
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
static inline const char *cp_class_utf8(const ClassFile *cf, uint16_t index) {
    if (!cf || index == 0 || index >= cf->cp_count) return NULL;
    CpEntry *e = &cf->cp[index];
    if (e->tag != 7) return NULL;
    return cf_utf8(cf, e->u.class_ref.name_index);
}

static inline char *vm_dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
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

#endif
static inline Value slot_to_value(const ClValue *cv) {
    switch (cv->kind) {
        case VAL_REF: return v_ref(cv->data);
        case VAL_NULL: return v_null();
        case VAL_LONG: return v_long(cv->ldata);
        case VAL_DOUBLE: return v_double(cv->ddata);
        case VAL_FLOAT: return v_float(cv->fdata);
        default: return v_int(cv->data);
    }
}

static inline void value_to_slot(ClValue *cv, const Value *v) {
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

#endif
typedef struct { uint8_t tag; int ref; int64_t iv; double dv; } AnnVal;

/* ---- 跨子模块共享状态 ---- */
extern int g_prof_on;
extern double g_prof_last_mark_ms;
extern CsgvThreadState *g_threads;
extern volatile int g_r3_stopping;
extern int g_fake_main_thread;
#if defined(_WIN32) || defined(__CYGWIN__)
extern volatile LONG g_r3_http_served;
extern volatile LONG g_vm_waiters;
extern volatile LONG g_vm_lock_gen;
extern int g_nio_server_bound;
extern int g_r3_route_count;
#endif

/* ---- 跨子模块内部函数原型 ---- */
int alloc_fake_instance(Vm *vm, const char *class_name);
int alloc_lookup_obj(Vm *vm, const char *lookup_class);
int alloc_var_handle(Vm *vm, const char *owner, const char *field, int is_static);
Obj *array_of(Vm *vm, const Value *v, ObjKind want, const char *what);
int binary_int(Vm *vm, Frame *f, uint8_t op, uint32_t at);
int box_primitive_value(Vm *vm, char t, int64_t iv, double dv);
int branch_cond(uint8_t op, int32_t a, int32_t b);
int build_annotation_array(Vm *vm, LoadedClass *lc, int is_method, int mi);
int build_parameter_annotations_matrix(Vm *vm, LoadedClass *lc, int is_method, int mi, int param_count);
int build_parameter_reflect_annotations(Vm *vm, Obj *po);
int build_parameter_type_annotations(Vm *vm, Obj *po);
int byte_order_is_big(Vm *vm, Value ordv);
int class_is_or_extends(Vm *vm, LoadedClass *lc, const char *target);
int class_is_subtype(Vm *vm, LoadedClass *sub, LoadedClass *sup);
int class_obj_classloader_handle(Vm *vm, Value recv);
int classpath_file_exists(Vm *vm, const char *path);
int count_desc_params(const char *desc);
void cp_field_fill(LoadedClass *lc, uint16_t idx, LoadedClass *decl, int slot, int is_static, char kind);
int cp_name_in(const char *s, const char *const *list, size_t n);
int cp_owner_risky_prefix(const char *o);
int cp_res_ensure(LoadedClass *lc, uint32_t need);
int create_and_invoke_ctor(Vm *vm, LoadedClass *lc, int mi, Value *args, int nargs, int *obj_h);
void csg_log_emit(Vm *vm, Frame *f, const char *logger_hint, const char *level, const char *msg);
unsigned long csg_log_pid(void);
void csg_log_source_location(Vm *vm, char *out, size_t n);
void csg_log_working_dir(char *out, size_t n);
int desc_arg_slots(const char *d);
int desc_arg_types(const char *desc, char *types, int max);
int desc_is_wide(const char *desc);
char desc_ret_type(const char *desc);
int desc_return_to_class_name(const char *desc, char *buf, size_t cap);
int desc_slot_width(const char *desc);
int desc_to_class_name(const char *desc, char *buf, size_t cap);
int ensure_initialized(Vm *vm, LoadedClass *lc);
int ensure_prepared(Vm *vm, LoadedClass *lc);
LoadedClass *ensure_super(Vm *vm, LoadedClass *lc);
unsigned long exc_dispatch_seq_get(void);
int exc_last_handler_idx_get(void);
extern unsigned long csg_exc_dispatch_seq_global;
extern int csg_last_exc_handler_idx_global;
#if defined(_WIN32) || defined(__CYGWIN__)
static CSG_FORCE_INLINE unsigned long vm_exc_dispatch_seq(Vm *vm) {
    CsgvThreadState *ts = vm ? vm->active_ts : NULL;
    return (ts && ts->vm) ? ts->exc_dispatch_seq : csg_exc_dispatch_seq_global;
}
static CSG_FORCE_INLINE int vm_last_exc_handler_idx(Vm *vm) {
    CsgvThreadState *ts = vm ? vm->active_ts : NULL;
    return (ts && ts->vm) ? ts->last_exc_handler_idx : csg_last_exc_handler_idx_global;
}
static CSG_FORCE_INLINE int *vm_csit_depth_ptr(Vm *vm) {
    static int fallback_depth = 0;
    CsgvThreadState *ts = vm ? vm->active_ts : NULL;
    return ts ? &ts->csit_depth : &fallback_depth;
}
#else
static CSG_FORCE_INLINE unsigned long vm_exc_dispatch_seq(Vm *vm) {
    (void)vm; return exc_dispatch_seq_get();
}
static CSG_FORCE_INLINE int vm_last_exc_handler_idx(Vm *vm) {
    (void)vm; return exc_last_handler_idx_get();
}
static CSG_FORCE_INLINE int *vm_csit_depth_ptr(Vm *vm) {
    (void)vm;
    static int fallback_depth = 0;
    return &fallback_depth;
}
#endif
int exec_fail_dbg(Vm *vm, int line);
int exec_loop(Vm *vm, int min_frames);
int execute(Vm *vm);
int fake_main_thread_handle(Vm *vm);
int field_find_by_name(Vm *vm, LoadedClass *lc, const char *name, int public_only, int include_super, LoadedClass **out_owner, int *out_fi);
int field_find_chain(Vm *vm, LoadedClass *lc, const char *name, LoadedClass **owner, int *index);
int field_is_static(const ClassFile *cf, int field_index);
int field_updater_invoke(Vm *vm, Frame *f, const char *name, const char *desc, int argc);
int filter_annotation_array_by_type(Vm *vm, int src_h, const char *want);
int find_annotation_in_array(Vm *vm, int arr_h, const char *want);
LoadedClass *find_concrete_method(Vm *vm, LoadedClass *lc, const char *name, const char *desc, const MethodInfo **out);
int find_ctor_method_index(LoadedClass *lc, const char *desc);
int find_field_index(const ClassFile *cf, const char *name);
int find_reflect_method(Vm *vm, LoadedClass *self, const char *mname, int want_n, Obj *pva, int pub, LoadedClass **out_lc);
void format_finite_float(char *buf, size_t n, double x);
int frame_alloc_slots(Frame *f, const MethodInfo *m);
int frame_begin_call(Vm *vm, Frame *nf, const MethodInfo *callee, LoadedClass *decl, Frame *caller, int argc, int has_this, uint32_t caller_at);
int frame_enter_sync(Vm *vm, Frame *nf);
void frame_leave_sync(Vm *vm, Frame *f);
void frame_pop(Vm *vm, Frame *f);
void frame_release(Frame *f);
int get_static_ref_field(Vm *vm, const char *cls, const char *fld, Value *out);
int gtype_invoke(Vm *vm, Frame *f, Obj *o, const char *owner, const char *name, const char *desc, int argc);
int gtype_make_type_array(Vm *vm, const int *hs, int n);
void *vm_arena_alloc(Vm *vm, size_t bytes);
void *vm_arena_calloc(Vm *vm, size_t bytes);
char *vm_arena_dup_str(Vm *vm, const char *s);
int heap_alloc(Vm *vm, ObjKind kind);
int heap_new_string(Vm *vm, const char *text, size_t len);
void heap_release(Vm *vm);
int iface_implements(Vm *vm, LoadedClass *lc, LoadedClass *sup, int depth);
LoadedClass *iface_resolve(Vm *vm, LoadedClass *iface, const char *name, const char *desc, const MethodInfo **out);
int indy_invoke(Vm *vm, Frame *f, struct CsgCallSite *cs);
int indy_link(Vm *vm, LoadedClass *lc, uint16_t cp_index, struct CsgCallSite **out);
int inet_invoke_try(Vm *vm, Frame *f, const char *owner, const char *name, const char *desc, int argc, int has_recv);
int init_instance_slots(Vm *vm, Obj *o, LoadedClass *lc);
int instance_base(Vm *vm, LoadedClass *lc);
Obj *instance_of(Vm *vm, const Value *v, const char *opname);
int instance_slot_index(const ClassFile *cf, int field_index);
int intern_class_obj(Vm *vm, const char *binary_name);
int intern_string(Vm *vm, ClassFile *cf, uint16_t cp_index);
int intern_string_text(Vm *vm, const char *text);
int intern_tab_insert(Vm *vm, int **tab, int *cap, int *count, const char *text, int handle, int cls_mode);
int intern_tab_insert_h(Vm *vm, int **tab, int *cap, int *count, const char *text, int handle, int cls_mode, uint32_t hv);
int intern_tab_lookup(Vm *vm, int *tab, int cap, int cls_mode, const char *text);
int intern_tab_lookup_h(Vm *vm, int *tab, int cap, int cls_mode, const char *text, uint32_t hv);
uint32_t intern_str_hash(const char *s);
int invoke_ctor_sync(Vm *vm, LoadedClass *lc, const MethodInfo *m, int obj_h, Value *args, int nargs);
int invoke_method_sync(Vm *vm, LoadedClass *lc, const MethodInfo *m, int obj_h, Value *args, int nargs, Value *ret_out);
void load_app_properties(const char *classpath);
int load_method_annotation_default(Vm *vm, LoadedClass *lc, int mi, AnnVal *out);
int make_annotated_param_types_array(Vm *vm, LoadedClass *lc, int mi, const char *desc);
int make_annotated_type_obj(Vm *vm, const char *class_name);
int make_byte_array_input_stream(Vm *vm, const uint8_t *data, size_t len);
int make_classpath_resources(Vm *vm, const char *pattern, int *out_h);
int make_ctor_array(Vm *vm, LoadedClass *lc, int public_only);
int make_ctor_obj(Vm *vm, LoadedClass *lc, int mi);
int make_declared_classes_array(Vm *vm, LoadedClass *lc);
int make_dir_stream(Vm *vm, const char *dir, const char *glob, int *out_h);
int make_empty_annotation_array(Vm *vm);
int make_empty_ref_array(Vm *vm, const char *elem_cls);
int make_enum_constant_by_name(Vm *vm, const char *tn, const char *want, Value *out);
int make_enum_constants_array(Vm *vm, const char *raw);
int make_factories_map(Vm *vm, const char *resource, int *out_h);
int make_field_array(Vm *vm, LoadedClass *lc, int public_only, int include_super);
int make_field_obj(Vm *vm, LoadedClass *lc, int fi);
int make_file_instance(Vm *vm, const char *path, int *out_h);
int make_generic_field_type(Vm *vm, const char *cls_name, int fi, const char *desc);
int make_generic_interfaces_array(Vm *vm, LoadedClass *self);
int make_generic_param_type(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc, int idx);
int make_generic_param_types_array(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc);
int make_generic_return_type(Vm *vm, LoadedClass *owner_lc, int mi, const char *desc);
int make_generic_superclass(Vm *vm, LoadedClass *self);
int make_instance_noarg(Vm *vm, const char *cls, int *out_h);
int make_method_array(Vm *vm, LoadedClass *lc, int public_only, int include_super);
int make_method_obj(Vm *vm, LoadedClass *lc, int mi);
int make_param_types_array(Vm *vm, const char *desc);
int refl_shallow_clone_array(Vm *vm, int proto_h);
int make_parameter_array(Vm *vm, int parent_h);
int make_path_obj(Vm *vm, const char *path);
int make_service_loader(Vm *vm, const char *iface_name, int *out_h);
int make_string_arraylist(Vm *vm, const char **items, int n, int *out_h);
int make_synthesized_annotation(Vm *vm, Value handler_v, int *out_h);
int make_url_connection(Vm *vm, const char *url_text);
int make_url_enum(Vm *vm, const char *name, int single_root, int *out_h);
int make_url_obj(Vm *vm, int root_idx, const char *name);
int make_url_hit_obj(Vm *vm, int root_idx, int occurrence, const char *name);
int make_url_stream(Vm *vm, const char *url_text);
LoadedClass *method_owner_cached(Vm *vm, LoadedClass *lc, const char *name, const char *desc, const MethodInfo **out);
LoadedClass *method_owner_uncached(Vm *vm, LoadedClass *lc, const char *name, const char *desc, const MethodInfo **out);
int method_type_ctor_descriptor(Vm *vm, Value mtv, char *out, size_t cap);
int method_type_full_descriptor(Vm *vm, Value mtv, char *out, size_t cap);
int monitor_enter_ref(Vm *vm, Value v, uint32_t at);
int monitor_exit_ref(Vm *vm, Value v, uint32_t at);
int native_bignum(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_invoke(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, int has_receiver, uint32_t call_pc);
int native_printstream(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_char_at(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_concat(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_equals(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_get_bytes(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_hash_code(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_index_of(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_index_of_from(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_intern(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_length(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_substring(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int native_string_substring_range(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
const char *obj_array_binary_name(const Obj *o, char *buf, size_t cap);
int obj_field_access(Vm *vm, const Value *objv, const char *field_name, Obj **out_obj, int *out_si, const char **out_desc);
Value obj_field_value_any(Vm *vm, Obj *o, const char *fld);
LoadedClass *obj_meta_class(Vm *vm, Obj *o);
const char *obj_string_field(Vm *vm, Obj *o, const char *clsname, const char *fld);
int object_clone(Vm *vm, Value recv);
int param_desc_at(const char *desc, int idx, char *out, size_t cap);
int param_type_name_matches(const char *desc_type, const char *cls_text);
int parameter_reflect_equal(Vm *vm, Obj *a, Obj *b);
int parameter_reflect_hash(Obj *p);
const char *parameter_reflect_name(Vm *vm, Obj *po, int *present);
int parse_csgv_url(const char *t, int *root_idx, char *name_out, size_t name_cap);
int parse_csgv_url_hit(const char *t, int *root_idx, int *occurrence,
                       char *name_out, size_t name_cap);
int pop_method_args(Frame *f, const char *desc, Value *args, int *out_n);
int primitive_class_binary_name(const char *name);
const char *primitive_wrapper_internal(char desc);
void print_double(double x);
void print_float(float x);
int printstream_invoke(Vm *vm, Frame *f, const char *name, const char *desc, int argc);
int proxy_class_handle(Vm *vm, Obj *po);
int proxy_implements(Vm *vm, Obj *po, const char *target, LoadedClass *target_lc);
int proxy_invoke(Vm *vm, Frame *f, int proxy_h, const char *owner, const char *name, const char *desc, int argc, uint32_t at);
int proxy_invoke_reflect(Vm *vm, int proxy_h, const char *owner, const char *name, const char *desc, Value *args, int nargs, Value *ret_out);
int push_ann_val(Vm *vm, Frame *f, AnnVal *av, const char *rp);
int push_annotation_result(Vm *vm, Frame *f, Obj *ao, const char *mname, const char *rp, LoadedClass *dlc, int mi, int boxed);
int push_clvalue_for_desc(Frame *f, const char *desc, const ClValue *cv, int vm_kind, int data);
int push_default_for_desc(Vm *vm, Frame *f, const char *rp);
int push_ldc(Vm *vm, Frame *f, uint16_t idx);
int push_typed_result(Frame *f, char t, Value v);
int read_classpath_file(Vm *vm, const char *path, uint8_t **out, size_t *out_len);
int reflect_exec_equal(Vm *vm, Obj *a, Obj *b);
int reflect_exec_hash(Obj *p);
int reflect_new_array(Vm *vm, const char *cls_name, int32_t len);
int reflect_new_multi_array(Vm *vm, const char *cls_name, const int32_t *dims, int ndims);
/* StackMapTable 驱动的类加载期类型化结果：无帧/检查失败的方法保持 verify_state=-1，
   解释器与 CSIT 继续走原有动态 kind/栈检查；verify_state=1 的方法可省略可证明的检查。
   每 pc 类型数组用 ValueKind 编码（VAL_*），0xFF 表示未知/未到达。 */
typedef struct {
    uint32_t len;
    uint16_t max_locals;
    uint16_t max_stack;
    uint8_t *ltypes;   /* len * max_locals */
    uint8_t *stypes;   /* len * max_stack */
    int16_t *sdepth;   /* len，-1 表示未知 */
} VmTypeMap;
int vm_verify_ensure(LoadedClass *owner, MethodInfo *m);
int vm_verify_collect(LoadedClass *owner, MethodInfo *m, VmTypeMap *out);
void vm_typemap_free(VmTypeMap *tm);

int select_impl(Vm *vm, LoadedClass *cls, const char *name, const char *desc, LoadedClass **owner_out, const MethodInfo **out);
int select_impl_cached(Vm *vm, LoadedClass *cls, const char *name, const char *desc, LoadedClass **owner_out, const MethodInfo **out);
int class_link(Vm *vm, LoadedClass *lc);
int field_instance_slot(Vm *vm, LoadedClass *decl, int fi);
int field_static_slot(LoadedClass *decl, int fi);
int service_loader_try_invoke(Vm *vm, Frame *f, Obj *lo, const char *name, int argc);
void start_r3_http_server_once(void);
int static_ref_field_value(Vm *vm, const char *cls, const char *fld);
int static_slot_index(const ClassFile *cf, int field_index);
int string_alloc(Vm *vm, const char *text, size_t len);
int string_layout_export(Vm *vm, int *value_si, int *coder_si, int *hash_si);
int string_static_builtin(Vm *vm, Frame *f, const char *owner, const char *name, const char *desc, int argc, uint16_t *tagp);
const char *string_text_slow(Vm *vm, Obj *o);
/* 紧凑字符串（OBJ_STRING）在需要真实 java/lang/String 字段/反射/未内建方法时
   原地物化为完整 OBJ_INSTANCE（分配 value 字段并写回槽），句柄不变。 */
int string_materialize_real(Vm *vm, int handle);
#define SV_TAG_DEAD 0xFFFFu
#define SV_OWNER_STRING 1
#define SV_OWNER_OBJECT 2
#define SV_OWNER_CHARSEQ 3
#define SV_OWNER_COMPARABLE 4
uint16_t string_virtual_classify(const char *owner, const char *name, const char *desc);
int string_virtual_builtin(Vm *vm, Frame *f, const char *owner, const char *name, const char *desc, int argc, uint32_t call_pc, uint16_t sv_tag);
int system_static_invoke(Vm *vm, Frame *f, const char *name, const char *desc, int argc, uint32_t at, uint8_t *tagp);
int throw_exception_at(Vm *vm, Value exc, uint32_t throw_pc);
int throw_null_pointer(Vm *vm, uint32_t at);
int try_bind_string_convert(Vm *vm, Value val, Value rt, Value *out_val);
int base64_encode_block_fast(Vm *vm, Frame *f);
int unsafe_classify_fast(const char *name, const char *desc);
int unsafe_invoke(Vm *vm, Frame *f, const char *name, const char *desc, int argc);
int unsafe_invoke_fast(Vm *vm, Frame *f, CpMethodRes *mr, uint32_t at);
int value_as_int(const Value *v, int32_t *out);
const char *value_as_string(Vm *vm, const Value *v);
int value_instanceof(Vm *vm, const Value *val, const char *target);
int value_instanceof_ic(Vm *vm, const Value *val, const char *target, LoadedClass *target_lc, CpClassRes *cr);
const char *value_path_text(Vm *vm, const Value *v);
int var_handle_invoke(Vm *vm, Frame *f, const char *name, const char *desc, int argc);
Value vm_alloc_exception(Vm *vm, const char *class_name);
int vm_block_begin(Vm *vm);
void vm_block_end(Vm *vm, int token);
int vm_find_main_class_obj(Vm *vm);
int vm_sched_quantum_expired(Vm *vm);
const char *vm_sysprop(const char *key);
int vm_system_classloader_handle(Vm *vm);
int wrapper_field_to_value(Vm *vm, Obj *w, char want, Value *out);
#if defined(_WIN32) || defined(__CYGWIN__)
int csgv_current_thread_obj(Vm *vm);
CsgvThreadState *csgv_find_thread_state(int thread_obj);
void csgv_sched_begin_main(Vm *vm);
void csgv_serve_http_from_vm(Vm *vm);
int csgv_spawn_java_thread(Vm *vm, int thread_obj);
int csgv_stop_java_threads(Vm *vm);
int csgv_thread_is_alive(int thread_obj);
int csgv_thread_join_obj(Vm *vm, int thread_obj, long timeout_ms);
CsgvThreadState *csgv_tls_get(void);
void csgv_tomcat_temp_path(char *out, size_t cap, const char *prefix);
int native_plain_socket(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m, int argc, uint32_t call_pc);
int nio_bb_commit_pos(Vm *vm, int buf_h, int pos);
int nio_bb_view(Vm *vm, int buf_h, NioByteView *bv);
CsgvNioKeyState *nio_find_key_for(Vm *vm, int sel_h, int chan_h);
CsgvNioKeyState *nio_key_state(Vm *vm, int key_h);
int nio_make_key_iter(Vm *vm, int set_h);
int nio_make_key_set(Vm *vm, int sel_h, int selected_only);
int nio_new_client_socket_channel(Vm *vm);
int nio_new_inet_addr(Vm *vm, int port);
int nio_new_selector(Vm *vm);
int nio_new_server_channel(Vm *vm);
int nio_obj_valid_fd(Vm *vm, int h, SOCKET *out);
int nio_real_enabled(void);
int nio_selector_register(Vm *vm, int sel_h, int chan_h, int ops, int att_h);
int nio_selector_select(Vm *vm, int sel_h, long timeout_ms, int is_now);
CsgvSelectorState *nio_selector_state(Vm *vm, int sel_h);
int nio_server_accept(Vm *vm, int ch_h, int block);
int nio_server_bind(Vm *vm, int ch_h, int port, int backlog, int *out_port);
void nio_set_fd(Vm *vm, int h, SOCKET s);
int nio_set_ref_field(Vm *vm, Obj *o, const char *fld, int ref_h);
int nio_socket_connect(Vm *vm, int ch_h, int addr_h, uint32_t call_pc);
int nio_socket_read_bb(Vm *vm, int ch_h, int buf_h);
long long nio_socket_read_bb_array(Vm *vm, int ch_h, int arr_h, int start, int len);
int nio_socket_write_bb(Vm *vm, int ch_h, int buf_h);
long long nio_socket_write_bb_array(Vm *vm, int ch_h, int arr_h, int start, int len);
void r3_ensure_routes(Vm *vm);
int r3_legacy_enabled(void);
#endif

/* 方法调用指令慢路径（见 vm_invoke_virt.c / vm_invoke.c） */
int vm_invokevirtual_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at);
int virt_fast_builtin(Vm *vm, Frame *f, CpMethodRes *mr);
int static_fast_builtin(Vm *vm, Frame *f, CpMethodRes *mr, uint32_t at);
int vm_invokespecial_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at);
int vm_invokestatic_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at);
int vm_invokeinterface_slow(Vm *vm, Frame *f, uint16_t idx, CpMethodRes *_mres, uint32_t at);

#define ENSURE_INIT_OR_BREAK(vm_, lc_) { \
    int _eir = ensure_initialized((vm_), (lc_)); \
    if (_eir != 0) {  if (_eir == 2) break; return -1; } \
}

/* 剖析模式下的低开销计数：每 4096 次才加锁提交一次（计数会有至多 4095 的尾差）。 */
#define PROF_COUNT(label) do {                                              \
        if (g_prof_on > 0) {                                                \
            static int _pc_slot = -2; static long _pc_n = 0;                \
            if (++_pc_n >= 4096) {                                          \
                if (_pc_slot == -2) _pc_slot = prof_slot(label);            \
                prof_add(_pc_slot, 0.0, _pc_n); _pc_n = 0;                  \
            }                                                               \
        }                                                                   \
    } while (0)


static inline uint16_t vm_u2(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t vm_u4(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* 零栈帧微方法内联：空方法、单指令常量返回、单字段 Getter/Setter。
   字节码形态在第一次调用时分类并缓存在 MethodInfo.trivial_kind/trivial_slot，
   之后每次调用只做一次分支即可命中，不再重复解析字节码与常量池字段。 */
static CSG_FORCE_INLINE int vm_try_trivial_call(Frame *f, const MethodInfo *tm,
                                      LoadedClass *td, Obj *recv_inst,
                                      int argc, int has_this) {
    int pop_slots = argc + (has_this ? 1 : 0);
    int8_t tk = tm->trivial_kind;
    if (__builtin_expect(tk == 0, 0)) {
        MethodInfo *mt = (MethodInfo *)tm;
        if ((tm->access_flags & (ACC_SYNCHRONIZED | ACC_NATIVE | ACC_ABSTRACT)) || !tm->code) {
            mt->trivial_kind = -1;
            return 0;
        }
        const uint8_t *c = tm->code;
        uint32_t clen = tm->code_len;
        if (clen == 1 && c[0] == 0xb1) {
            tk = 1;
        } else if (clen == 2 && c[0] == 0x01 && c[1] == 0xb0) {
            tk = 2;
        } else if (clen == 2 && c[0] >= 0x02 && c[0] <= 0x08 && c[1] == 0xac) {
            tk = (int8_t)(3 + (c[0] - 0x02));
        } else if (clen == 2 &&
                   ((c[0] >= 0x1a && c[0] <= 0x1d && c[1] == 0xac) ||
                    (c[0] >= 0x2a && c[0] <= 0x2d && c[1] == 0xb0))) {
            mt->trivial_slot = (int)(c[0] <= 0x1d ? c[0] - 0x1a : c[0] - 0x2a);
            tk = 12;
        } else if (clen == 4 && c[0] >= 0x1a && c[0] <= 0x1d &&
                   c[1] >= 0x1a && c[1] <= 0x1d && c[3] == 0xac &&
                   (c[2] == 0x60 || c[2] == 0x64 || c[2] == 0x68 ||
                    (c[2] >= 0x78 && c[2] <= 0x82 && (c[2] & 1u) == 0))) {
            mt->trivial_slot = (int32_t)((c[0] - 0x1a) | ((c[1] - 0x1a) << 2) | ((int32_t)c[2] << 4));
            tk = 13;
        } else if ((clen == 3 && c[0] == 0x10 && c[2] == 0xac) ||
                   (clen == 4 && c[0] == 0x11 && c[3] == 0xac)) {
            mt->trivial_slot = (clen == 3) ? (int32_t)(int8_t)c[1]
                                           : (int32_t)(int16_t)(((uint16_t)c[1] << 8) | c[2]);
            tk = 14;
        } else if (clen == 5 && c[0] == 0x2a && c[1] == 0xb4 &&
                   c[4] >= 0xac && c[4] <= 0xb0 && td) {
            uint16_t fidx = vm_u2(c + 2);
            if (td->cp_res_cap > (int)fidx && td->cp_field_res) {
                const CpFieldRes *fr = &((const CpFieldRes *)td->cp_field_res)[fidx];
                if (fr->state == 1 && !fr->is_static && fr->slot >= 0) {
                    mt->trivial_slot = fr->slot;
                    tk = 10;
                }
            }
            if (tk == 0) return 0; /* 字段解析尚未就绪：暂不缓存分类，下次重试 */
        } else if (clen == 6 && c[0] == 0x2a &&
                   (c[1] == 0x1b || c[1] == 0x23 || c[1] == 0x2b) &&
                   c[2] == 0xb5 && c[5] == 0xb1 && td) {
            uint16_t fidx = vm_u2(c + 3);
            if (td->cp_res_cap > (int)fidx && td->cp_field_res) {
                const CpFieldRes *fr = &((const CpFieldRes *)td->cp_field_res)[fidx];
                if (fr->state == 1 && !fr->is_static && fr->kind != 'J' && fr->kind != 'D' &&
                    fr->slot >= 0) {
                    mt->trivial_slot = fr->slot;
                    tk = 11;
                }
            }
            if (tk == 0) return 0;
        } else {
            tk = -1;
        }
        mt->trivial_kind = tk;
        if (tk < 0) return 0;
    }
    if (tk >= 1 && tk <= 9) {
        if (tk == 1) { /* return void */
            f->sp -= pop_slots;
            return 1;
        }
        if (tk == 2) {
            f->sp -= pop_slots;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_null();
            return 1;
        }
        f->sp -= pop_slots;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int((int32_t)tk - 4);
        return 1;
    }
    if (tk == 10) {
        if (!has_this || argc != 0 || !recv_inst) return 0;
        int slot = tm->trivial_slot;
        if (slot < 0 || slot >= recv_inst->slot_count || !recv_inst->slots) return 0;
        f->sp -= 1;
        Value sv = inst_slot_load(recv_inst, slot);
        if (sv.kind == VAL_LONG) { if (push_long(f, sv.ldata) != 0) return -1; }
        else if (sv.kind == VAL_DOUBLE) { if (push_double(f, sv.ddata) != 0) return -1; }
        else f->stack[f->sp++] = sv;
        return 1;
    }
    if (tk == 11) {
        if (!has_this || argc != 1 || !recv_inst) return 0;
        int slot = tm->trivial_slot;
        if (slot < 0 || slot >= recv_inst->slot_count || !recv_inst->slots) return 0;
        Value val = f->stack[f->sp - 1];
        inst_slot_store(recv_inst, slot, &val);
        f->sp -= 2;
        return 1;
    }
    if (tk == 12) {
        /* 局部槽 0..3 对应形参区：this 在实例调用时占槽 0，其后为实参 */
        int slot = tm->trivial_slot;
        if (slot < 0 || slot >= pop_slots || f->sp < pop_slots) return 0;
        Value v = f->stack[f->sp - pop_slots + slot];
        f->sp -= pop_slots;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v;
        return 1;
    }
    if (tk == 13) {
        uint32_t p = (uint32_t)tm->trivial_slot;
        int sa = (int)(p & 3u), sb = (int)((p >> 2) & 3u);
        uint8_t op = (uint8_t)(p >> 4);
        if (sa >= pop_slots || sb >= pop_slots || f->sp < pop_slots) return 0;
        Value va = f->stack[f->sp - pop_slots + sa];
        Value vb = f->stack[f->sp - pop_slots + sb];
        if (va.kind != VAL_INT || vb.kind != VAL_INT) return 0;
        int32_t a = va.data, b = vb.data, r;
        switch (op) {
            case 0x60: r = (int32_t)((uint32_t)a + (uint32_t)b); break;
            case 0x64: r = (int32_t)((uint32_t)a - (uint32_t)b); break;
            case 0x68: r = (int32_t)((uint32_t)a * (uint32_t)b); break;
            case 0x78: r = (int32_t)((uint32_t)a << (b & 31)); break;
            case 0x7a: r = a >> (b & 31); break;
            case 0x7c: r = (int32_t)((uint32_t)a >> (b & 31)); break;
            case 0x7e: r = a & b; break;
            case 0x80: r = a | b; break;
            case 0x82: r = a ^ b; break;
            default: return 0;
        }
        f->sp -= pop_slots;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(r);
        return 1;
    }
    if (tk == 14) {
        f->sp -= pop_slots;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(tm->trivial_slot);
        return 1;
    }
    return 0;
}

#define CSGV_URL_PREFIX "csgvcp://"

#endif /* VM_INTERNAL_H */
