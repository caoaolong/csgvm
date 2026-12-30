#ifndef VM_OBJECT_H
#define VM_OBJECT_H

#include "classfile.h"
#include "loaded_class.h"
#include "class_loader.h"
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#ifndef CSG_FORCE_INLINE
#define CSG_FORCE_INLINE __attribute__((always_inline)) inline
#endif
#else
#ifndef CSG_FORCE_INLINE
#define CSG_FORCE_INLINE inline
#endif
#endif

struct CsgvThreadState;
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

typedef struct Vm {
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
    /* OOP 方法 */
    void *(*arena_alloc)(struct Vm *self, size_t bytes);
    void *(*arena_calloc)(struct Vm *self, size_t bytes);
    char *(*arena_dup_str)(struct Vm *self, const char *s);
    int (*heap_alloc)(struct Vm *self, ObjKind kind);
    int (*heap_new_string)(struct Vm *self, const char *text, size_t len);
    void (*heap_release)(struct Vm *self);
    Value (*alloc_exception)(struct Vm *self, const char *class_name);
    int (*throw_exception)(struct Vm *self, Value exc, uint32_t throw_pc);
    int (*throw_null_pointer)(struct Vm *self, uint32_t at);
    int (*intern_class_obj)(struct Vm *self, const char *binary_name);
    int (*class_link)(struct Vm *self, LoadedClass *lc);
    int (*ensure_prepared)(struct Vm *self, LoadedClass *lc);
    int (*ensure_initialized)(struct Vm *self, LoadedClass *lc);
    int (*system_classloader_handle)(struct Vm *self);
    int (*find_main_class_obj)(struct Vm *self);
    int (*execute)(struct Vm *self);
} Vm;

/* 初始化栈上/内嵌 Vm 对象并绑定对象方法（等价于其他对象的 *_init）。 */
void vm_object_init(Vm *vm);
Vm *vm_object_create(void);
void vm_object_destroy(Vm *vm);

#endif